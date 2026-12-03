# Documentation Index

This directory contains the authoritative technical documentation for smallcc.

## Getting Started

- **Compiler users**: See [architecture.md](architecture.md) for how the compiler works, then [../CLAUDE.md](../CLAUDE.md) for quick build/test commands.
- **Backend developers**: See [compiler-pipeline.md](compiler-pipeline.md) for the nanopass backend and [optimization-passes.md](optimization-passes.md) for the pass catalog.
- **ISA reference**: See [isa/cpu4.md](isa/cpu4.md) for CPU4, and [isa/cpu5-encoding.md](isa/cpu5-encoding.md) for the CPU5 draft. Both ISAs are defined by `<arch>/isa.py`; the format and the tools generated from it are in [../isatool/README.md](../isatool/README.md).

## Documentation Files

| File | Purpose |
|---|---|
| [architecture.md](architecture.md) | Compiler frontend and middle-end: preprocessor, tokeniser, parser, type system, per-TU compilation |
| [compiler-pipeline.md](compiler-pipeline.md) | Nanopass backend (CPU4 and CPU5): lowering, Braun SSA, out-of-SSA, legalize, IRC register allocation, emission |
| [optimization-passes.md](optimization-passes.md) | Pass catalog, bitmask system, per-target tuning parameters, emission peepholes |
| [compiler-overview.md](compiler-overview.md) | Technical overview of the compiler and a guide to porting it to another ISA |
| [abi.md](abi.md) | Calling convention, frame layout, type sizes, symbol naming, the MMIO registers `sim_c` models |
| [c89-status.md](c89-status.md) | C89 compliance status: what's implemented, deliberate deviations, limitations |
| [testing.md](testing.md) | Test systems, simulators, rig, fuzzer, profilers, debugging tips |
| [isa/cpu4.md](isa/cpu4.md) | CPU4 instruction set: registers, formats, semantics in prose, where an instruction is defined |
| [isa/cpu4-encoding.md](isa/cpu4-encoding.md), [isa/cpu5-encoding.md](isa/cpu5-encoding.md) | Encoding and semantics tables generated from `cpu4/isa.py` and `cpu5/isa.py` (`make isa`; do not edit) |
| [multicore-sim.md](multicore-sim.md) | `sim_c -cores N`: the multi-core model, its MMIO registers and output format |
| [csp-channels.md](csp-channels.md) | CSP-style channels: research and design sketch (not implemented) |
| [32bit-data-pointers.md](32bit-data-pointers.md) | Superseded scoping note for 4-byte pointers; the project adopted ILP32 instead. Kept for reference |
| [issues/](issues/) | Numbered bug write-ups (`NNNN-*.md`), referenced by `XFAIL` tags and regression tests in the corpus |
| [handoffs/](handoffs/) | Historical cross-repo handoff notes from when the hardware was a separate repo |
| [review-2026-09.md](review-2026-09.md), [review-2026-11.md](review-2026-11.md), [review-2026-12.md](review-2026-12.md) | Dated codebase reviews (historical snapshots, not maintained) |

The contract with the processor monorepo that consumes this repo as a submodule is [../coordination.md](../coordination.md).

## Architecture Overview

```
Frontend:     preprocessor → tokeniser → parser → AST
Type system:  resolve_symbols → derive_types → insert_coercions
Backend:      lower_globals + braun_function (Node* → SSA)
              → pre-OOS opts → out_of_ssa → post-OOS opts
              → legalize → irc_allocate → emit_function
```

The CPU3 stack-machine backend and its documentation were removed; the
nanopass pipeline is the compiler's sole backend and targets CPU4 and CPU5
(`-arch`, `target.c`). See git history for the
CPU3-era material.
