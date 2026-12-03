"""
pytest plugin: discovers .c files in tests/cases/ as test items.

Each .c file may have magic // comments on its leading lines:
    // EXPECT_R0: 42
    // EXPECT_COMPILE_FAIL
    // EXPECT_STDOUT: hello
    // FILES: lib.c main.c   (multi-TU: all relative to the .c file's directory)

Default run: tests against cpu4 (via sim_c -arch cpu4; --arch cpu4,cpu5 for others),
producing items named e.g. recursive_factorial[cpu4].

With --irsim: tests against the built-in IR interpreter using -runoos and -runirc,
producing items named e.g. recursive_factorial[runoos] and recursive_factorial[runirc].
smallcc itself prints r0:XXXXXXXX to stdout and putchar output to stderr.

EXPECT_COMPILE_FAIL tests are arch-independent and always run as a single item.
"""

import pytest
import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import harness

IRSIM_MODES = ['runoos', 'runirc']


def pytest_addoption(parser):
    parser.addoption('--irsim', action='store_true', default=False,
                     help='Run tests via -runoos and -runirc instead of assembly+sim_c')
    parser.addoption('--arch', default='cpu4',
                     help='Comma-separated ISAs to compile and simulate for (smallcc/sim_c -arch)')


def pytest_collect_file(parent, file_path):
    if file_path.suffix == '.c':
        meta = harness.parse_meta(file_path)
        if any(k.startswith('EXPECT') for k in meta):
            f = CTestFile.from_parent(parent, path=file_path)
            f.meta = meta
            return f


class CTestFile(pytest.File):
    def collect(self):
        meta = self.meta
        irsim = self.config.getoption('--irsim')
        arches = [a for a in self.config.getoption('--arch').split(',') if a]
        if 'EXPECT_COMPILE_FAIL' in meta:
            # Compile errors are arch-independent; run once
            yield CTestItem.from_parent(self, name=self.path.stem,
                                        path=self.path, arch=arches[0], meta=meta)
        else:
            if irsim and (meta.get('TARGET') == 'hw'
                          or self.path.parent.name in ('hw', 'multicore')
                          or 'SIM_ARGS' in meta):
                # Hardware/MMIO device-model tests (framebuffer, SDRAM keyhole,
                # DISP_MODE, ...) and tests needing extra sim_c flags (e.g.
                # SIM_ARGS: -cores 4) exercise sim_c itself; the IR
                # interpreter has no devices/cores, so they cannot run there.
                return
            modes = IRSIM_MODES if irsim else arches
            for arch in modes:
                yield CTestItem.from_parent(self, name=arch,
                                            path=self.path, arch=arch, meta=meta)


class CTestItem(pytest.Item):
    def __init__(self, *, path, arch, meta, **kw):
        super().__init__(**kw)
        self.src_path = path
        self.arch = arch      # an ISA, or an irsim mode
        self.isa = arch if arch not in IRSIM_MODES else \
            [a for a in self.config.getoption('--arch').split(',') if a][0]
        self.meta = meta
        if 'XFAIL' in self.meta:
            # A reproducer for a known bug (// XFAIL: issue NNNN ...). Strict in sim_c
            # mode: once the bug is fixed the case passes, pytest reports XPASS as a
            # failure, and the XFAIL line must be removed with the fix. Not strict in
            # irsim mode, which is the weaker oracle (no alignment checks, no devices)
            # and may not observe the bug at all.
            self.add_marker(pytest.mark.xfail(reason=str(self.meta['XFAIL']),
                                              strict=arch not in IRSIM_MODES))

    def check(self, res, what):
        """EXPECT_R0 and EXPECT_STDOUT against a harness.Result (putchar output is on stderr)."""
        meta = self.meta
        if 'EXPECT_R0' in meta:
            assert res.r0 is not None, f"no r0 in {what} output: {res.stdout!r}"
            expected = int(meta['EXPECT_R0'])
            assert res.r0 == expected, \
                f"r0={res.r0} (0x{res.r0 & 0xffffffff:08x}), expected {expected}"
        if 'EXPECT_STDOUT' in meta:
            expected_out = meta['EXPECT_STDOUT'].replace('\\n', '\n').replace('\\t', '\t')
            assert res.stderr == expected_out, \
                f"putchar output {res.stderr!r}, expected {expected_out!r}"

    def runtest(self):
        meta = self.meta
        files, cflags, target, sim_args = harness.case_fields(self.src_path, meta)
        # SMALLCC_FLAGS: e.g. -Oparam=... for a whole run; CFLAGS: verbatim per-case compiler flags
        flags = os.environ.get('SMALLCC_FLAGS', '').split() + cflags

        if self.arch in IRSIM_MODES:
            # IR interpreter: smallcc -runoos/-runirc prints r0 to stdout,
            # putchar output to stderr; no separate simulator step needed.
            res = harness.run_irsim(self.isa, self.arch, files, flags)
            assert res.returncode == 0, \
                f"irsim failed (exit {res.returncode}):\n{res.stderr}"
            self.check(res, 'irsim')
            return

        if target not in ('sim', 'hw'):
            raise pytest.fail.Exception(f"invalid TARGET {target!r} (expected sim or hw)")

        with tempfile.TemporaryDirectory() as tmp:
            asm = os.path.join(tmp, 'out.s')
            proc = harness.compile(self.isa, files, asm, flags, target)

            if 'EXPECT_COMPILE_FAIL' in meta:
                assert proc.returncode != 0, \
                    f"expected compile failure but smallcc exited 0\nstderr:\n{proc.stderr}"
                return

            assert proc.returncode == 0, \
                f"compile failed (exit {proc.returncode}):\n{proc.stderr}"

            # For the hw target, request the framebuffer dump. SIM_ARGS passes extra
            # flags verbatim (e.g. // SIM_ARGS: -cores 4); {dir} is the test file's
            # directory (for -load ADDR {dir}/data).
            res = harness.run_sim(self.isa, asm, (['-dumpfb'] if target == 'hw' else []) + sim_args)
            assert res.returncode == 0, \
                f"sim_c failed (exit {res.returncode}):\n{res.stderr}"
            self.check(res, 'sim')

    def repr_failure(self, excinfo):
        return str(excinfo.value)

    def reportinfo(self):
        return self.src_path, None, f"c::{self.name}"
