# Testing and Simulation

## Overview

The test corpus is a set of standalone `.c` files under `tests/cases/`, each
carrying its expectations in magic comments. One pytest harness
(`tests/conftest.py`) runs the corpus in two independent execution modes:

- **`make test`** — compile with `smallcc`, assemble and execute with `sim_c`
  (the C simulator), check the value left in `r0` and any `putchar` output.
- **`make test_irsim`** — compile with `smallcc -runoos` and `-runirc`, which
  interpret the post-OOS and post-IRC IR in-process (`irsim.c`) without ever
  generating assembly.

Together these form a **three-stage differential oracle**: a divergence
between `-runoos` and `-runirc` localizes a bug to a post-OOS pass, legalize
or IRC (`-runoos` stops right after `out_of_ssa`); a divergence
between `-runirc` and `sim_c` localizes it to emission or the assembler.

Tests under `tests/cases/hw/` exercise `sim_c`'s MMIO device model
(framebuffer, `DISP_MODE`, the SDRAM keyhole) and are skipped in irsim mode —
the IR interpreter has no device model.

---

## The C Simulator (`sim_c`)

`sim_c` is a native C binary that assembles and runs assembly for every ISA
defined by an `<arch>/isa.py` (`-arch`, default `cpu4`). It is the de-facto
executable ISA spec (see `coordination.md`).

### Build

```bash
make sim_c
```

This compiles `sim_c.c` (self-contained) against the system libc with `-lm`.

### Usage

```
./sim_c [options] file.s
  -trace FILE        per-instruction execution trace
  -arch NAME         ISA (default cpu4; any <arch>/isa.py present)
  -maxsteps N        override the instruction-step cap (64-bit)
  -load ADDR FILE    copy FILE into SDRAM at ADDR (>= 0x10000) before running; repeatable
  -dump FILE         assemble + write bytecode dump; no execution
  -dumpfb            dump the 80x30 text framebuffer at 0xF000 after running
  -fb FILE           dump the bitmap framebuffer to FILE.ppm (honors DISP_MODE)
  -cores N           N cores, each with a private 64 KB BRAM (docs/multicore-sim.md)
  -soc               model the KU5P tile: 8 contexts per core sharing its BRAM
  -profile           per-source-line execution profile, printed to stderr
  -pccount FILE      execution count per pc
  -imap FILE         address, length and mnemonic of each assembled instruction
  -retire FILE       one line per retired instruction (see tools/rig.py below)
  -linemap FILE      assemble + write PC->source JSON map; no execution
  -hex FILE          assemble + write hex bytes; no execution
```

### Output format

After the program halts, `sim_c` prints one line to **stdout**:

```
r0:0000002a r1:.. r2:.. r3:.. r4:.. r5:.. r6:.. r7:.. sp:f000 bp:0000 lr:0006 pc:0007 H:1 cycles:N
```

All values are hex. `H:1` means halted normally. `putchar` output goes to
**stderr**, keeping stdout clean for register parsing.

### Debug facilities

| Feature | Description |
|---|---|
| Register dump | Always printed on halt (see above) |
| `-trace FILE` | Writes every instruction as it executes |
| Write watchpoints | Writes to addresses below `0x5000` print to stderr — useful for catching stray stores into the code/data area |
| Crash trace | On unknown opcode, dumps the last 32 executed instructions |
| Immediate range checks | The assembler rejects out-of-range immediates (e.g. F2 imm7) instead of silently masking them |
| Data alignment checks | The assembler rejects a `long` directive at a non-4-aligned address or a `word` directive at an odd address, naming the preceding label (docs/issues/0001) |
| MMIO cycle counter | 32-bit read-only counter at `0xFF00`, incremented once per instruction |

### Memory model

64 KB BRAM (`sp`/`bp`/`pc` are 16-bit) plus a lazily allocated 32 MB SDRAM
for data addresses ≥ `0x10000`, reached through ordinary C pointers under the
ILP32 model. `irsim.c` mirrors this model.

---

## The IR Interpreter (`irsim.c`)

`smallcc -runoos file.c` and `smallcc -runirc file.c` interpret the IR
directly (post-OOS and post-IRC respectively) and print the same
`r0:XXXXXXXX` line as `sim_c`. Because the same `run_function` handles both
forms (values are indexed by id, not phys_reg), this checks the pipeline's
semantics independently of emission, the assembler, and the peepholes.

```bash
make test_irsim     # whole corpus through -runoos and -runirc
make test_irsim_p   # same, parallel
```

---

## Encoding consistency (`make isa-check`)

`cpu4/isa.py` is the single definition of the instruction set, in the format
of `isatool/README.md`. `isatool/gen.py` (`make isa`) writes, for it and every
other `<arch>/isa.py`, the C table (`<arch>/isa_table_c.h`), both executors
(`<arch>/exec_gen.h`, `<arch>/exec_gen.py`) and `docs/isa/<arch>-encoding.md`;
`make isa-check`, run by `make test`, fails when any of them is stale. The
Python assembler reads the definition directly through `isatool/model.py`, and
so do the hardware's `scripts/imm_range_check.py` (immediate ranges) and
`scripts/check_decode.py` (`make -C hw isa-check`, `rtl/decode.v`'s case
labels).

This checks encodings only. Whether an instruction is *executed*, and
executed the same way, by `sim_c`, the Python simulator, the IR interpreter
and the RTL is what the corpus and rig establish (`make test`, `make
test_irsim`, `make -C hw test-sim`, below).

## Random instruction testing (`tools/rig.py`)

The corpus checks programs; the random instruction generator checks
instructions. It builds constrained-random programs from an ISA definition
(every instruction with semantics, random registers, edge operand values such
as 0, -1, `INT_MIN`, float specials; forward branches, bounded `dbnz` loops,
calls to generated leaf functions, balanced `pushr`/`popr` and `adjw`; memory
accesses, bp-relative, register-based or absolute, confined to initialised
data windows) and runs each on `sim_c -arch
A` and on the Python simulator (`isatool/pysim.py --arch A`), comparing them
after every instruction. It names no instructions: each is grouped by what its
semantics line reads and writes and by its operand shapes
(`python3 tools/rig.py --show`), so a new ISA is covered as soon as its
definition exists.

Both simulators execute code generated from the same semantics lines, through
different back ends (C and Python) and different float implementations
(`fpu_model.h` and its port `fpu_model.py`), so agreement checks the
generators, the float port and the two state and memory models against each
other.

The comparison is the retirement trace, `sim_c -retire FILE` and
`isatool/pysim.py --retire FILE` (`cpu4/sim.py --retire FILE` for CPU4): one
line per retired instruction with its pc, bytes, every register and memory
change, and the next pc. A retirement port
on the RTL bench is meant to produce the same lines, so the RTL can join the
lockstep comparison.

```bash
make rig-quick                                  # 100 cpu4 programs, 30 per other ISA (part of make test)
make rig                                        # 1000 programs, fresh seed
make rig-long                                   # 10000 programs, failures saved to rig_failures/
python3 tools/rig.py -n 500 -seed 3 --keep out  # a specific seed, failures saved
python3 tools/rig.py --arch cpu5 -n 100         # another ISA
```

It reports how many of the ISA's instructions with semantics it executed,
which for CPU4 is all 123 on any run of a hundred programs or more, and lists
the instructions that have no semantics yet.

## The shared harness (`tools/harness.py`)

`tests/conftest.py` and the tools (`tune.py`, `isaprof.py`, `srcprof.py`,
`fuzz.py`, `rig.py`) compile, run and read results through one module:

| Function | What it does |
|---|---|
| `parse_meta(path)` | The leading `// KEY: value` comments of a corpus case (a key without a value is `True`) |
| `case_fields(path, meta)` | `(files, cflags, target, sim_args)` of a case; `{dir}` in `SIM_ARGS` becomes the case's directory |
| `corpus(...)` | Every case under `tests/cases` that has one of the required keys (default `EXPECT_R0`), with the skip rules as arguments: compile-fail cases, `XFAIL`, `SIM_ARGS`, `TARGET: hw`, named files |
| `compile(arch, files, out, ...)` | `smallcc -arch ARCH [-target T] FLAGS -o OUT FILES` |
| `run_sim(arch, asm, ...)` | `sim_c`; returns `Result(r0, cycles, stdout, stderr, returncode)`, `r0` signed, `r0` and `cycles` `None` when no register line was printed |
| `run_irsim(arch, mode, files, ...)` | `smallcc -runoos` / `-runirc`; the same `Result`, without cycles |
| `workloads()` | The standard single-program workloads: CoreMark, the ray tracer, the NanoJPEG decode, each with its step cap |
| `read_pccount`, `read_imap` | Readers for `sim_c -pccount` / `-imap` files |

The ray tracer source is not in this repo: it is
`../../sw/raytracer/src/raytracer.c` in the processor monorepo. Set
`SMALLCC_RAYTRACER` to use another path. When the file is missing,
`workloads()` leaves the ray tracer out and prints a one-line note, so
`tune.py` and `isaprof.py` run in a standalone clone with the other workloads.

## ISA profiling (`tools/isaprof.py`)

For ISA design rather than testing: compiles the corpus, CoreMark, the ray
tracer (optional, `SMALLCC_RAYTRACER`; see the harness above) and the NanoJPEG decode for an ISA, runs them on `sim_c` and decodes
their code through the ISA definition, then reports per mnemonic and per
format (static count and bytes, dynamic share per workload), how many bits
every immediate field's values need (cumulative, up to the field width, with
absolute jump targets also measured as PC-relative displacements), how often
register operands stay below `r8`, the two-address fit, and 32-bit constants.
`--json` writes the numbers. It uses two `sim_c` options: `-pccount FILE`
(execution count per pc) and `-imap FILE` (the assembler's instruction
boundaries, exact even with data between instructions).

```bash
python3 tools/isaprof.py --arch cpu5                     # all workloads, markdown
python3 tools/isaprof.py --arch cpu4 --only coremark     # one workload
python3 tools/isaprof.py --arch cpu5 --json p.json prog.c
```

## Source profiles (`tools/srcprof.py`)

Executed instructions per source line, for finding where a program's time
goes after inlining has merged everything into a few functions. It
compiles with `smallcc -g` and runs `sim_c -pccount -imap`. Each `; @src
FILE LINE` directive that `-g` writes also lists the inline call chain,
innermost first: `; @src FILE LINE @ FILE LINE ...`. `sim_c` and the line
map read only the first location. Each executed instruction counts as:

- **self** for the line it was written on;
- **inclusive** for that line and every call site it was inlined through;
- real calls (`jl`) share the callee's inclusive cost among their call
  sites by call count, as gprof does.

The kernel table lists every function with its invocations (inlined
expansions and real calls alike) and instructions per invocation, which is
what sizing an offload block needs.

```bash
python3 tools/srcprof.py --arch cpu5 prog.c                                   # annotated source to stdout
python3 tools/srcprof.py --arch cpu5 --per 76800 --per-name pixel --html p.html prog.c   # heatmap page
```

Function extents come from a brace scan of the unpreprocessed source
(multi-line macros count as `#NAME`), so a function whose header is split
across `#if` branches shows as `?`.

## Floating-point conformance (`tests/cases/floats/fpu_vectors.c`)

Generated by `tests/gen_fpu_vectors.py` from the Python FPU model
(`cpu4/fpu_model.py`, a port of `cpu4/fpu_model.h`, re-exported by `cpu4/cpu.py`): 92 operand pairs covering
rounding ties, cancellation, overflow, underflow, denormals, infinities,
signed zeros and random bit patterns, run through every float op and folded
into a hash. The same program passes on `sim_c`, the IR interpreter and the
RTL bench (`make -C hw test-sim`), which is what "the RTL is bit-exact with
the spec" means operationally. Regenerate after any change to the float
semantics; the model itself is checked against IEEE single arithmetic on
random normal operands (see the perf doc, §9, for the validation run).

## Differential fuzzing (`tools/fuzz.py`)

`make fuzz` (or `python3 tools/fuzz.py -n N -seed S`) generates random C89
programs inside the supported subset and runs each through four oracles —
`-O2`→sim_c, `-O0`→sim_c, `-runoos`, `-runirc` — plus an `IR_VERIFY=1`
compile. `-O0` runs none of the optional passes (the `scalar` and `loop`
groups included, see docs/optimization-passes.md), so it is a genuinely
unoptimised oracle. Any r0 disagreement, crash, compile timeout, or verifier failure
saves the program to `fuzz_failures/` for reduction into a `tests/cases/`
reproducer. The generator stays inside target-defined behavior (unsigned
arithmetic, `|1`-guarded divisors, masked shift amounts) so the oracles must
agree. Its first session found a sim_c ISA-semantics bug (`rdivli`/`rmodli`
executed signed) and a compiler hang (unbounded copy-chain walk in legalize
Pass E).

---

## Compiler debug flags

| Mechanism | What it shows |
|---|---|
| `IR_VERIFY=1` | Runs the IR verifier (`verify.c`) after every pass group: pred/succ symmetry, terminator discipline, phi arity, dead-def uses, use_count exactness (post-OOS), phys_reg assignment (post-IRC). On violation it prints all findings plus an IR dump and exits — the failing stage name localizes the broken pass |
| `-ssa file` / `-oos file` / `-irc file` | Per-function IR dump after Braun / OOS / IRC |
| `DUMP_IR=1` | Post-IRC IR to stderr |
| `-ann` | Annotate emitted assembly with source lines |
| `OPT_STATS=1` | Per-pass fire counters |
| `CSE_DEBUG` / `LICM_DEBUG` / `LSR_DEBUG` / `DOWNCOUNT_DEBUG` / `DBG_IRC` | Per-pass tracing to stderr (`DBG_IRC` also prints each function's call-clobber mask) |
| `FP_DEBUG` | `opt_frame_promote`: each candidate frame slot (bp offset and size) and whether it was promoted or kept |
| `LEG_DEBUG` | Legalize Pass H: the escaped frame ranges, each address use that makes a slot escape, each forwarded load and each store kept or deleted |
| `LEG_H_ONLY=NAME` | **Changes the generated code:** Pass H (slot forwarding) runs only in functions whose name contains `NAME`. For bisecting a Pass H miscompile, not for normal builds |
| `IPRA_DEBUG` | Per function: how many registers it writes and whether it takes its own convention (docs/abi.md §2) |
| `SLOT_DEBUG` | Spill-slot coalescing: candidates, copy-related pairs and slots merged per function |
| `DUMP_PRE_IRC` | IR after legalize, before register allocation, to stderr |
| `SMALLCC_DEBUG_IR` | IR as `emit_function` receives it (post-IRC), to stderr; unlike `DUMP_IR` it is not printed in `-runirc` mode |
| `LIVE_REGS` | Appends a `; live:` comment to each emitted instruction: one bit per register (highest first), 1 = live |

**Debugging rule:** debug failures at the earliest pipeline stage where they
appear (Braun SSA → OOS → legalize → IRC → emission). The irsim modes are the
fastest way to bisect: if `-runoos` is right and `-runirc` is wrong, the bug
is in a post-OOS pass, legalize or IRC; if both are right and `sim_c` is wrong, it's in emission
or the assembler.

---

## pytest Test Cases (`tests/cases/`)

### Setup (one time)

```bash
pip install pytest pytest-xdist
```

### Running

```bash
pytest tests/cases/             # all tests (sim_c mode)
pytest tests/cases/ -n8         # parallel, 8 workers
pytest tests/cases/ --irsim     # irsim modes (-runoos / -runirc)
pytest tests/cases/ops/         # one subdirectory
pytest -k "multifile or error"  # filter by name
pytest -v tests/cases/          # verbose output
```

### Writing a test

A test is a `.c` file placed anywhere under `tests/cases/`. Metadata lives in
`//` comments at the very top of the file — before any non-comment line. The
presence of at least one `EXPECT_*` key makes pytest pick up the file.
A case that compiles must also run cleanly: the harness fails it when
`sim_c` (or the IR interpreter) exits non-zero, whatever `r0` holds.

#### Check a return value

```c
// EXPECT_R0: 42
int main() { return 42; }
```

`EXPECT_R0` is a signed decimal integer. The 32-bit `r0` value is
sign-extended before comparison, so negative expected values work:

```c
// EXPECT_R0: -1
int main() { int x = -1; return x; }
```

#### Check that compilation fails

```c
// EXPECT_COMPILE_FAIL
int main() { return 1 }   // missing semicolon
```

`smallcc` must exit non-zero. The test passes if it does. Useful for parser
error-recovery tests and deliberate unsupported-syntax checks.

#### Check putchar output

```c
// EXPECT_R0: 0
// EXPECT_STDOUT: Hello
int main() {
    putchar('H'); putchar('e'); putchar('l'); putchar('l'); putchar('o');
    return 0;
}
```

`EXPECT_STDOUT` is matched against the exact string written by `putchar`
calls. The string is compared literally — no trailing newline is added by
`sim_c`. `EXPECT_R0` and `EXPECT_STDOUT` can be combined freely.

#### Multi-TU tests

Use `FILES` to list two or more source files to compile together. Paths are
relative to the directory of the file containing the `FILES` key.

```
tests/cases/multifile/
    lib.c          ← no EXPECT_ key; just a helper
    main.c         ← has EXPECT_R0 + FILES
```

`main.c`:
```c
// EXPECT_R0: 7
// FILES: lib.c main.c
extern int add(int, int);
int main() { return add(3, 4); }
```

`lib.c`:
```c
int add(int a, int b) { return a + b; }
```

The `FILES` list is compiled as a single `smallcc` invocation. Only the file
containing `FILES` needs `EXPECT_*` keys.

### Metadata reference

| Key | Value | Meaning |
|---|---|---|
| `EXPECT_R0` | signed decimal integer | Expected value of `r0` after execution |
| `EXPECT_COMPILE_FAIL` | (no value) | `smallcc` must exit non-zero |
| `EXPECT_STDOUT` | string | Exact string expected from `putchar` calls |
| `FILES` | space-separated filenames | Multi-TU: compile all listed files (relative to this file's directory) |
| `TARGET` | `sim` (default) or `hw` | Selects the crt0 variant; `hw` tests are skipped in irsim mode |
| `CFLAGS` | verbatim compiler flags | Appended to the `smallcc` command line (e.g. `-O0`, `-Ono-pass=licm`) |
| `SIM_ARGS` | verbatim `sim_c` flags | Appended to the `sim_c` command line (e.g. `-cores 4`, `-maxsteps 200000`); `{dir}` stands for the test file's directory (`-load 0x20000 {dir}/data.bin`); such a case is skipped in irsim mode and on the RTL bench |
| `XFAIL` | `issue NNNN (reason)` | The case reproduces a known bug in `docs/issues/NNNN-*.md` and is expected to fail. Strict in sim_c mode: when the fix lands the case passes, pytest reports XPASS as a failure, and the tag is removed in the same commit. Not strict in irsim mode, which cannot observe every bug (no alignment checks, no devices) |
| `TIMEOUT` | simulation time units | Read by the hardware harness only (`hw/test/conftest.py`); `sim_c`'s step cap is set with `SIM_ARGS: -maxsteps N` |

Multiple keys can appear in any order. All that are present are checked.

### Directory layout

```
tests/
  cases/
    ops/           ← operator and expression tests
    struct/        ← struct/union tests
    multifile/     ← cross-TU linkage tests
    errors/        ← compile-failure tests
    io/            ← putchar / stdout tests
    hw/            ← MMIO device-model tests (sim_c only)
    coremark/      ← CoreMark-derived reproducers
    jpeg/          ← NanoJPEG decode (SDRAM pointers, static tables)
  conftest.py      ← pytest plugin
```

New tests can go in any subdirectory under `tests/cases/`. Subdirectory names
are just organisation — pytest discovers all `.c` files recursively. The
corpus is also the cross-repo bug-exchange format (see `coordination.md`):
the hardware repo consumes the same files.

### How discovery works

`tests/conftest.py` (built on `tools/harness.py`, above) registers a `pytest_collect_file` hook. When pytest
visits a `.c` file, the hook reads the leading `//` comments. If any key
starts with `EXPECT`, the file becomes a test item — once per execution mode.
Files without `EXPECT_*` keys (like `lib.c` in a multi-TU test) are silently
ignored.
