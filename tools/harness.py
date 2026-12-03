"""Compile with smallcc, run on sim_c, read the result: the one implementation
shared by tests/conftest.py and the tools (tune, isaprof, srcprof, fuzz, rig).

  parse_meta(path)            the leading `// KEY: value` comments of a corpus case
  case_fields(path, meta)     (files, cflags, target, sim_args) of a case
  corpus(...)                 every case under tests/cases, with explicit skip rules
  compile(arch, files, out)   smallcc -> assembly
  run_sim(arch, asm)          sim_c -> Result(r0, cycles, stdout, stderr, returncode)
  run_irsim(arch, mode, ...)  smallcc -runoos / -runirc -> Result
  workloads()                 CoreMark, the ray tracer (optional) and the JPEG decode
  read_pccount, read_imap     sim_c -pccount / -imap files
"""
import collections, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SMALLCC, SIM = os.path.join(ROOT, 'smallcc'), os.path.join(ROOT, 'sim_c')
CASES = os.path.join(ROOT, 'tests', 'cases')
JPEG = os.path.join(CASES, 'jpeg', 'jpeg_test.c')
# The ray tracer lives in the parent monorepo; absent in a standalone clone.
RAYTRACER = os.environ.get('SMALLCC_RAYTRACER') or \
    os.path.join(os.path.dirname(os.path.dirname(ROOT)), 'sw', 'raytracer', 'src', 'raytracer.c')

Result = collections.namedtuple('Result', 'r0 cycles stdout stderr returncode')
Workload = collections.namedtuple('Workload', 'name sources maxsteps')


def signed32(v):
    v &= 0xffffffff
    return v - (1 << 32) if v & 0x80000000 else v


# ---------------------------------------------------------------- corpus
def parse_meta(path):
    """{KEY: value, or True for a key without one} from the // comments at the top of a .c file."""
    meta = {}
    with open(path) as f:
        for line in f:
            stripped = line.strip()
            if not stripped.startswith('//'):
                break
            m = re.match(r'//\s*(\w+)(?::\s*(.*))?', stripped)
            if m:
                meta[m.group(1)] = m.group(2) if m.group(2) is not None else True
    return meta


def _words(meta, key):
    v = meta.get(key)
    return v.split() if isinstance(v, str) else []


def case_fields(path, meta):
    """(files, cflags, target, sim_args); {dir} in SIM_ARGS is the case's directory."""
    d = os.path.dirname(str(path))
    files = [os.path.join(d, f) for f in _words(meta, 'FILES')] or [str(path)]
    sim_args = [a.replace('{dir}', d) for a in _words(meta, 'SIM_ARGS')]
    return files, _words(meta, 'CFLAGS'), meta.get('TARGET', 'sim'), sim_args


def corpus(require=('EXPECT_R0',), skip_compile_fail=True, skip_xfail=True,
           skip_sim_args=False, skip_hw=False, exclude=()):
    """Yield (path, meta, files, cflags, target, sim_args) for the cases under
    tests/cases that have one of the `require` keys. `exclude` is file names."""
    for d, _, names in os.walk(CASES):
        for f in sorted(names):
            if not f.endswith('.c') or f in exclude:
                continue
            p = os.path.join(d, f)
            meta = parse_meta(p)
            if not any(k in meta for k in require):
                continue
            if skip_compile_fail and 'EXPECT_COMPILE_FAIL' in meta:
                continue
            if skip_xfail and 'XFAIL' in meta:
                continue
            if skip_sim_args and 'SIM_ARGS' in meta:
                continue
            if skip_hw and meta.get('TARGET') == 'hw':
                continue
            yield (p, meta) + case_fields(p, meta)


# ---------------------------------------------------------------- compile and run
def _run(cmd, timeout=None, env=None):
    try:
        return subprocess.run([str(c) for c in cmd], capture_output=True, text=True, errors='replace',
                              timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess(cmd, -1, '', 'TIMEOUT')


def _result(p):
    m = re.search(r'r0:([0-9a-f]{8})(?:.*cycles:(\d+))?', p.stdout)
    return Result(signed32(int(m.group(1), 16)) if m else None,
                  int(m.group(2)) if m and m.group(2) else None, p.stdout, p.stderr, p.returncode)


def compile(arch, files, out, flags=(), target=None, timeout=None, env=None):
    """smallcc -arch ARCH [-target T] FLAGS -o OUT FILES; returns the CompletedProcess
    (returncode -1 and stderr 'TIMEOUT' on a timeout)."""
    cmd = [SMALLCC, '-arch', arch] + (['-target', target] if target else []) + list(flags) + ['-o', out] + list(files)
    return _run(cmd, timeout, env)


def run_sim(arch, asm, sim_args=(), maxsteps=None, timeout=None):
    """sim_c -arch ARCH [-maxsteps N] SIM_ARGS ASM. r0 is signed; r0 and cycles are
    None when sim_c printed no register line. stderr carries putchar output."""
    cmd = [SIM, '-arch', arch] + (['-maxsteps', str(maxsteps)] if maxsteps is not None else []) + list(sim_args) + [asm]
    return _result(_run(cmd, timeout))


def run_irsim(arch, mode, files, flags=(), timeout=None):
    """smallcc -arch ARCH -MODE FLAGS FILES (mode: runoos or runirc); cycles is None."""
    return _result(_run([SMALLCC, '-arch', arch, '-' + mode] + list(flags) + list(files), timeout))


# ---------------------------------------------------------------- workloads
def workloads():
    """{name: Workload} of the standard single-program workloads. The ray tracer
    (SMALLCC_RAYTRACER, default ../../sw/raytracer/src/raytracer.c) is left out,
    with a note on stderr, when its source is missing."""
    w = collections.OrderedDict()
    w['coremark'] = Workload('coremark', [os.path.join(ROOT, 'bench', 'coremark', 'coremark_single.c')], 10_000_000)
    if os.path.exists(RAYTRACER):
        w['raytracer'] = Workload('raytracer', [RAYTRACER], 200_000_000)
    else:
        print(f'note: ray tracer workload skipped, {RAYTRACER} not found (set SMALLCC_RAYTRACER)', file=sys.stderr)
    w['jpeg'] = Workload('jpeg', [JPEG], 100_000_000)
    return w


# ---------------------------------------------------------------- sim_c profile files
def read_pccount(path):
    """{pc: execution count} from sim_c -pccount ({} if the file is missing)."""
    if not os.path.exists(path):
        return {}
    return {int(a, 16): int(c) for a, c in (l.split() for l in open(path))}


def read_imap(path):
    """[(address, length, mnemonic)] from sim_c -imap, in address order as written."""
    return [(int(a, 16), int(n), m) for a, n, m in (l.split() for l in open(path))]
