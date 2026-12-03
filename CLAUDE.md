# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository. It is deliberately short: the detail lives in `docs/`, which is read on demand (see "Read before you change" below). Only `coordination.md` is imported into every session.

## Cross-Repo Coordination

smallcc is a self-contained repo: the C compiler, the reference simulators (`sim_c`, `irsim`, `cpu4/cpu.py`), the CPU4 ISA and ABI specs, the test corpus, the fuzzer and the CoreMark bench all live here and work with no hardware. It is also consumed as a git submodule (`toolchain/smallcc`) by the CPU4 sea-of-processors project, whose RTL, boards, runtime libraries and applications live in the parent monorepo when this checkout is that submodule (`../..` from here). Read **@coordination.md** before making changes that touch the ISA, the ABI, or anything visible across that boundary. Short version: the spec and `sim_c` are canonical and live here; an ISA/ABI change is one commit here that updates spec, simulators, compiler and a corpus test together, followed by a downstream commit that updates the RTL and bumps the submodule.

## Read before you change

These docs are not loaded automatically. Read the relevant one before working in its area; do not rely on memory of the ISA, ABI or pass order.

| Before you... | Read |
|---|---|
| add or change an instruction, an encoding or its semantics | "Where an instruction is defined" in `docs/isa/cpu4.md` (the ordered checklist), and `isatool/README.md` for the `isa.py` format |
| write or read assembly, or need an opcode, format or immediate range | `docs/isa/cpu4.md`; generated tables in `docs/isa/cpu4-encoding.md`, `docs/isa/cpu5-encoding.md` |
| touch calls, frames, argument passing, struct passing/return, symbol naming or MMIO | `docs/abi.md` |
| change `braun.c`, `oos.c`, `legalize.c`, `alloc.c` or `emit.c` | `docs/compiler-pipeline.md` (IR structs, legalize passes A–H, IRC, instruction selection, peepholes) |
| add, reorder or tune an optimisation pass, or change a `Tune` parameter | `docs/optimization-passes.md` (pass order, dependencies, bitmask, cost model, volatile rule) |
| change the preprocessor, tokeniser, parser, type system or per-TU handling | `docs/architecture.md` |
| wonder whether a C feature is supported | `docs/c89-status.md` |
| write a test, or use rig, the fuzzer, `isaprof`/`srcprof` or the `sim_c` flags | `docs/testing.md` |
| want the overall picture, or port the compiler to a new ISA | `docs/compiler-overview.md` |

`docs/README.md` indexes the rest (reviews, issues, multi-core simulation, CSP channels).

## Debugging Rule

**Always debug test failures at the earliest point in the pipeline.** For CPU4 pipeline failures, check and fix the issue in the IR (OOS IR via `-oos` dump) before looking at final CPU4 assembly output. The pipeline is: Braun SSA → OOS → legalize → IRC → emission. Fix the problem at the first stage where it appears. `-runoos` right and `-runirc` wrong means legalize/IRC; both right and `sim_c` wrong means emission or the assembler.

## Build & Test

```bash
make smallcc        # Build the compiler
make sim_c          # Build the simulator
make isa            # Regenerate tables, executors and encoding docs from <arch>/isa.py
make test           # Run all pytest test cases (quiet), for cpu4 and cpu5; includes isa-check and rig-quick
make test_v         # Run all pytest test cases (verbose)
make test_p         # Run pytest cases in parallel (requires pytest-xdist)
make test_irsim     # Run the corpus through the IR interpreter (-runoos/-runirc)
make rig            # Random instruction streams, sim_c vs the Python simulator in lockstep
make fuzz           # Differential fuzzing with random C programs
make clean          # Remove binaries and temp files
```

Run the compiler directly:
```bash
echo 'int main(){return 5+3;}' > t.c
./smallcc -arch cpu4 -o out.s t.c && ./sim_c -arch cpu4 out.s  # compile and run
./smallcc -arch cpu5 -o out.s t.c && ./sim_c -arch cpu5 out.s  # the same for the CPU5 draft
./smallcc -o out.s t.c && ./sim_c -arch cpu4 out.s             # -arch cpu4 is the default
./smallcc -o out.s file1.c file2.c && ./sim_c -arch cpu4 out.s # multi-TU
./smallcc -ann -o out.s t.c                                    # annotate assembly with source comments
./smallcc -arch cpu4 -ssa t.ssa -o out.s t.c                   # dump Braun SSA IR to t.ssa
./smallcc -arch cpu4 -oos t.oos -o out.s t.c                   # dump post-OOS IR to t.oos
./smallcc -arch cpu4 -irc t.irc -o out.s t.c                   # dump post-IRC IR to t.irc
DUMP_IR=1 ./smallcc -arch cpu4 -o out.s t.c                    # dump post-OOS and post-IRC IR to stderr
IR_VERIFY=1 ./smallcc -arch cpu4 -o out.s t.c                  # run the IR verifier after every pass group (verify.c)
```

Tests are pytest-collected `.c` files under `tests/cases/` with `EXPECT_R0`/`EXPECT_STDOUT`/`EXPECT_COMPILE_FAIL` magic comments (harness: `tests/conftest.py`). `make test` runs them against `sim_c`; `make test_irsim` runs the same corpus through the in-process IR interpreter, giving a three-way differential oracle. Tests under `tests/cases/hw/` exercise sim_c's MMIO device model and are skipped in irsim mode.

### Simulators

`sim_c` (`sim_c.c`) assembles and executes assembly for any ISA defined by an `<arch>/isa.py` (`-arch`, default `cpu4`). It prints one line on halt (`r0:xxxxxxxx ... H:x cycles:N`); `putchar` output goes to stderr. The Python simulator is `isatool/pysim.py` (`--arch`); `cpu4/cpu.py` and `cpu4/sim.py` are it bound to CPU4.

```
./sim_c [-trace FILE] [-retire FILE] [-arch cpu4|<arch>] [-maxsteps N] [-load ADDR FILE] file.s
```

An ISA is a directory with an `isa.py` of pure data (encoding, state, one line of semantics per instruction). Everything else is generated from it by `isatool/` with `make isa`: `<arch>/isa_table_c.h`, `<arch>/exec_gen.h`, `<arch>/exec_gen.py`, `docs/isa/<arch>-encoding.md`. Never edit the generated files; edit `isa.py` and regenerate. Float arithmetic is `cpu4/fpu_model.h`, ported to `cpu4/fpu_model.py`.

### CoreMark

```bash
./smallcc -arch cpu4 -o bench/coremark/coremark.s bench/coremark/coremark_single.c
./sim_c -arch cpu4 -maxsteps 4000000 bench/coremark/coremark.s
# "Errors detected" is ONLY the 10-second minimum-runtime check failing on a
# 1-iteration run and is immaterial. The correctness signal is the CRC set:
# seedcrc 0xe9f5, crclist/crcfinal 0xe714, crcmatrix 0x1fd7, crcstate 0x8e3a.
```

Add `-profile` to `sim_c` for an execution profile. Provenance: `bench/coremark/README.md`.

## Compiler map

C89 subset compiler; one or more `.c` files in, one assembly stream out. `lib/*.c` are compiled automatically as the first TUs; headers are in `include/`.

| Stage | Files |
|---|---|
| Driver, flags, per-TU loop | `smallcc.c`, `smallcc.h` (shared structs and prototypes) |
| Front end | `preprocess.c`, `tokeniser.c`, `parser.c` (AST, `resolve_symbols`, `derive_types`, `insert_coercions`), `types.c`, `const.c` (the one constant evaluator) |
| Static data | `lower.c` (static initialisers laid out by type into `StaticObj` lists; the one string-literal table) |
| SSA construction | `braun.c` (Node* → SSA directly; inlining; construction-time folding), `ssa.c` (IR types, printer) |
| Middle end | `dom.c`, `opt.c` (pre- and post-OOS passes), `oos.c` |
| Back end | `legalize.c` (ABI pre-colouring, lowering, slot folding), `alloc.c` (liveness, IRC, spills), `emit.c` (assembly, peepholes) |
| Target description | `target.c` / `target.h` (registers, conventions, `Tune`, encoding queries; CPU4 and CPU5) |
| Checking | `verify.c` (`IR_VERIFY=1`), `irsim.c` (`-runoos`, `-runirc`) |
| Simulators and ISA tools | `sim_c.c`, `isatool/`, `<arch>/isa.py`, `tools/` (rig, fuzz, isaprof, srcprof, tune, wb2isa) |

### Key Target Facts

- **ILP32 type model.** `char` is 1 byte, `short` is 2 bytes, `int`/`long`/`float`/`double`/pointer are all **4 bytes**. Stack and code addresses still live in the low 64 KB (`sp`, `bp`, `pc` are 16-bit), but pointers are stored as 4-byte values so user code can address the 32 MB SDRAM behind the pbus through ordinary C pointers. The high half of compiler-emitted addresses is zero; `lea` masks its result to 16 bits to guarantee that.
- CPU4 has 8 general registers (r0 return, r1–r3 arguments and caller-saved, r4–r7 callee-saved); CPU5 has 16 (r0–r7 caller-saved, r8–r15 callee-saved).
- **The metric is dynamic instruction count.** The hardware is a barrel processor with no branch penalty; a transform pays only if it removes executed instructions.
- `new_node()` initializes `node->type = t_void` (not NULL) — type-propagation guards use `== t_void`
- Type singletons (`t_int`, `t_void`, etc.) are interned — use pointer equality for comparison
- Stack starts at `sp = 0xF000`; grows downward; `enter N` saves `(lr<<16)|bp` into one 4-byte slot and allocates N bytes; the first stack-passed param is at `bp+4` (not `bp+8`).
- 16- and 32-bit accesses must be naturally aligned; `sim_c` stops on a misaligned access, the CPU4 RTL does not.
- A load or store marked `is_volatile` must never be moved, merged, narrowed or deleted by any pass. Ask `inst_is_pure()` (ssa.h) before treating an instruction as removable; do not write another list of side-effecting kinds.
- `-O0` runs none of the optional passes (construction-time folding in `braun.c` and the correctness passes of `legalize.c` remain), which is what makes it an independent oracle for the fuzzer. A new pass must be gated by an `OPT_*` bit (opt.h).
- Output-neutral refactors are checked by diffing the assembly of the whole corpus, CoreMark, the ray tracer and JPEG on both ISAs before and after; cycle counts alone are too coarse.
