# `smallcc` Technical Overview & ISA Porting Guide

This document explains how `smallcc` is structured, how its compilation pipeline works from C source to machine assembly, and what is involved in targeting a new ISA—both for CPU4-family variants (like `cpu5`) and for genuinely different architectures.

---

## 1. High-Level Architecture

`smallcc` is a self-contained C89 (plus selected C99 extensions) compiler written in ~24,200 lines of C11 with no external libraries beyond `-lm`. It compiles one or more translation units in memory, links them directly into a single assembly output stream (no `.o` files or external linker), and ships with its own ISA generator (`isatool/`), C and Python simulators, and an in-process IR interpreter.

```
  C source files (+ auto-selected lib/*.c TUs)
        │
        ▼
  ┌─────────────────────────────────────────────────────────────────────┐
  │ FRONTEND (per TU, arena-allocated)                                  │
  │  preprocess.c → tokeniser.c → parser.c → types.c → const.c          │
  │  AST (Node*) with resolved symbols, interned types, coercions       │
  └───────────────────┬─────────────────────────────┬───────────────────┘
                      │ globals & static data       │ function ASTs
                      ▼                             ▼
             lower.c (StaticObj)             braun.c (Node* → SSA)
             (data section)                  + AST inlining + folding
                      │                             │
                      │                             ▼
                      │              Pre-OOS SSA Pipeline (dom.c, opt.c)
                      │              CFG cleanup, SRA, simplify, GVN,
                      │              load CSE, loop opts (promote/IV/LSR/dbnz)
                      │                             │
                      │                             ▼
                      │                  oos.c (Boissinot Out-of-SSA)
                      │                             │
                      │                             ▼
                      │              Post-OOS Pipeline (opt.c, legalize.c)
                      │              const mat, copy prop, CSE, LICM,
                      │              jump thread, unroll, Legalize A–H
                      │                             │
                      │                             ▼
                      │              alloc.c (Appel & George IRC + IPRA)
                      │              physical reg assignment, spills, DCE
                      │                             │
                      ▼                             ▼
             emit_static_data()              emit_function()  [emit.c]
             (RODATA + BSS)                  peepholes, fusion, layout fixpoint
                      └──────────────┬──────────────┘
                                     ▼
                         Assembly output (.s)
                        (assembled & run by sim_c)
```

### Module Map

| Layer | Files | Responsibility |
|---|---|---|
| **Driver & memory** | `smallcc.c`, `smallcc.h` | CLI flags, chunked bump-pointer arena, header-driven library TU discovery, per-TU compilation loop, cross-TU `harvest_globals()`, IPRA internal-function scan |
| **Frontend** | `preprocess.c`, `tokeniser.c`, `parser.c`, `types.c`, `const.c` | Macro expansion & `#include`, lexing, recursive-descent parsing, symbol/type tables, structural type interning, implicit coercions, unified constant-expression evaluation |
| **Data lowering** | `lower.c` | Type-directed static initializer layout into `StaticObj` lists (globals and static locals) and the one string-literal table (`strlit_label`), consumed by `emit_static_data`/`emit_pending_strlits` and `irsim_populate_globals` |
| **SSA IR & verifier** | `ssa.h`, `ssa.c`, `verify.c`, `dom.c` | IR structs (`Function`, `Block`, `Inst`, `Value`), IR printer, phase-aware invariant verifier (`IR_VERIFY=1`), Cooper dominator tree & loop depth |
| **SSA construction** | `braun.c` | Direct AST → SSA construction (Braun et al. 2013), AST-level inlining, local algebraic folding, switch jump-table policy, parameter landing |
| **Middle-end** | `opt.c`, `opt.h`, `oos.c` | Pre-OOS and post-OOS optimization passes, Boissinot out-of-SSA φ-elimination |
| **Backend** | `legalize.c`, `alloc.c`, `emit.c` | ABI pre-coloring & op lowering, IRC register allocation with IPRA & spill-slot coalescing, peepholes & measure/commit assembly emission |
| **Target & ISA** | `target.h`, `target.c`, `isatool/*`, `cpu4/*`, `cpu5/*` | `Target` & `Tune` descriptors, table-driven encoding queries (`isa_has`, `isa_bytes`, `isa_imm_fits`), ISA code generator |
| **Verification & tools** | `irsim.c`, `sim_c.c`, `tools/*` | In-process IR interpreter (`-runoos`/`-runirc`), C assembler/simulator, lockstep RIG (`rig.py`), C fuzzer (`fuzz.py`), profilers (`isaprof.py`, `srcprof.py`), budget tuner (`tune.py`) |

---

## 2. How the Compiler Works

### 2.1 Memory Management and Multi-TU Linkage

All long-lived compiler structures (AST nodes, types, symbols, IR) are allocated from a single chunked bump-pointer arena (`Arena` in `smallcc.h`), pre-zeroed via `calloc`. There is no fine-grained `free()` during compilation.

Multi-file compilation works in-process:
1. `collect_needed_libs()` scans user files for `#include <stdio.h>`, `<stdlib.h>`, `<string.h>`, `<math.h>` and prepends the corresponding `lib/*.c` TUs (plus target runtime files like `_putc.c`).
2. Each TU is preprocessed, parsed, typed, and compiled to assembly in order.
3. After each TU, `harvest_globals()` carries global symbols and function declarations forward to subsequent TUs while `reset_tu()` resets per-TU parser/preprocessor state.
4. Initialized static data (`RODATA`) and zero-initialized data (`BSS`) are buffered into two temporary files (`init_buf`, `bss_buf`) and flushed after all functions under `_globals_start` / `_bss_start` / `_bss_end` so hardware `crt0` can zero-fill BSS without clobbering string literals or initialized globals.

### 2.2 Frontend (`preprocess.c`, `tokeniser.c`, `parser.c`, `types.c`, `const.c`)

- **Type system:** ILP32 (`char` = 1, `short` = 2, `int`/`long`/`float`/`double`/pointer = 4 bytes). Types are structurally interned (`t_int`, `t_void`, etc.), so type identity is pointer equality across TUs. `volatile` is tracked on types (`get_qualified_type`) and propagated to IR loads/stores (`Inst.is_volatile`).
- **AST passes:** `program()` builds a `Node*` tree; `resolve_symbols()` binds identifiers; `derive_types()` propagates types bottom-up (using `node->type == t_void` as the unresolved sentinel); `insert_coercions()` inserts explicit casts and pointer stride scaling; `finalize_local_offsets()` assigns frame offsets.
- **Constant evaluation:** `const.c` provides the single constant-expression evaluator (`const_eval` / `const_int`) used for array bounds, enum values, `case` labels, and static initializers—folding floats using the target's exact `fpu_model.h`.

### 2.3 SSA IR (`ssa.h`, `ssa.c`)

Once past the frontend, the AST and C `Type*` system are mostly discarded. Only two type concepts survive:
- **`ValType`**: `VT_VOID`, `VT_I8`, `VT_I16`, `VT_I32`, `VT_U8`, `VT_U16`, `VT_U32`, `VT_PTR`, `VT_F32`.
- **`CallDesc`**: attached to `IK_CALL`/`IK_ICALL`; it holds one fact, whether the callee is variadic.

Every instruction (`Inst`) lives in a doubly-linked list inside a `Block`, produces at most one `Value` (`dst`), and takes a dynamic array of `Value*` operands (`ops[0..nops-1]`). `Value` carries:
- `kind`: `VAL_CONST`, `VAL_INST`, or `VAL_UNDEF`
- `alias`: trivial-phi / copy-prop forwarding chain (resolved via `val_resolve()`)
- `phys_reg`: `-1` until pre-colored by `legalize.c` or assigned by `alloc.c`
- `spill_slot`: `-1` unless spilled by `alloc.c`
- `use_count`: maintained and checked by `verify.c`
- `Inst.line`: interned `(file, line, parent_call_loc)` ID for `-g` inline-aware profiling (`tools/srcprof.py`).

### 2.4 Direct SSA Construction (`braun.c`)

`braun_function()` converts each function's `Node*` AST directly into SSA form using Braun et al. (2013):
- Per-block open-addressing maps (`BraunDefs`: `Symbol* → Value*`) track the current reaching definition of each scalar local.
- Unsealed blocks (loop headers) create incomplete `IK_PHI` instructions that are populated and trivially simplified when the block is sealed.
- Address-taken locals, structs, arrays, and `volatile` locals live in stack frame slots accessed via `IK_ADDR` + `IK_LOAD`/`IK_STORE` (though non-escaping 4-byte struct fields can later be promoted back to SSA by `opt_frame_promote`).
- **Inlining:** Small functions (and, when `g_tune.inline_cf_nodes > 0`, functions with control flow up to that AST node budget) are registered in `braun_register_inline_candidate()` and expanded directly during SSA construction.
- **Jump tables:** Dense `switch` statements meeting `g_tune.jt_min_cases` and `g_tune.jt_density` emit `IK_SWITCH` instead of a comparison chain.

### 2.5 Pre-OOS SSA Optimization Pipeline (`dom.c`, `opt.c`)

Immediately after `braun_function()`:
1. `split_critical_edges()` + `recount_uses()` establish clean CFG and exact use counts. (`split_critical_edges()` runs again just before `out_of_ssa()`, since frame and scalar promotion add phis.)
2. **CFG cleanup:** `opt_fold_branches` (constant `IK_BR` → `IK_JMP`) and `opt_remove_dead_blocks`.
3. **Scalar replacement (`opt_frame_promote`):** Promotes 4-byte fields of non-escaping local structs/aggregates into SSA values.
4. **Dominators (`compute_dominators`):** Cooper-Harvey-Kennedy iterative dominator tree + DFS pre/post numbers for O(1) dominance queries + loop depth.
5. **Local/pattern simplification:**
   - `opt_redundant_bool`: `NE(cmp, 0) → cmp`
   - `opt_narrow_loads`: `AND(LOAD, mask)` → narrower `LOAD`
   - `opt_known_bits`: forward known-0/known-1 bit analysis eliminating redundant masks/casts and folding `pred ? 1 : 0` phis
   - `opt_sext_idiom`: recognizes sign-extension bit/branch idioms
   - `opt_bitwise_dist`: `OP(AND(a,c), AND(b,c)) → AND(OP(a,b), c)`
   - `opt_range_check`: `AND(LE(a,x), LE(x,b)) → ULE(SUB(x,a), b-a)`
   - Second CFG cleanup + dominator recomputation.
6. **Redundancy elimination:** `opt_pre_oos_cse` (dominator-tree GVN) and `opt_load_cse` (dominating redundant load elimination across store/call-free paths, respecting `is_volatile`).
7. **Loop optimizations (all using natural loop bodies via `find_loops`):**
   - `opt_narrow_wrap_range`: drops redundant unsigned narrow wraps proven safe by dominating loop bounds
   - `opt_scalar_promote`: hoists load-modify-store on a provably non-aliasing loop-invariant address into a register φ accumulator
   - `opt_addr_iv`: replaces repeated address arithmetic in loops with incrementing pointer IVs
   - `opt_lsr`: strength-reduces `iv * invariant` into additive IVs (budgeted by `g_tune.lsr_reserve`)
   - `opt_downcount`: converts trip-count-only loops into countdown loops (`c = phi(bound, c-1); exit if c==0`) so `emit.c` can fuse the back edge into `dbnz`.

### 2.6 Out-of-SSA (`oos.c`)

`out_of_ssa()` converts SSA back into virtual-register form using Boissinot et al. (2009):
- Inserts parallel `IK_COPY` instructions at the end of predecessor blocks for each `IK_PHI`.
- Detects and breaks copy cycles (swaps) using a fresh temporary `Value`.
- Requires that no predecessor of a phi block has a second successor (`split_critical_edges`); it stops with an internal error otherwise.
- Eliminates all `IK_PHI` nodes. After this point, a `Value` may have multiple defining `IK_COPY` sites (a web), and the pipeline enters the post-OOS regime.

### 2.7 Post-OOS Pipeline & Legalization (`opt.c`, `legalize.c`)

`run_post_oos_pipeline()` runs:
1. **`legalize_materialize_consts` (Pass F):** Splits `VAL_CONST` operands that cannot fit an immediate encoding (and constant `IK_STORE` values) into explicit `IK_CONST` instructions so CSE and LICM can deduplicate and hoist them.
2. **Post-OOS passes:** `opt_copy_prop`, `opt_cse`, `opt_licm_const`, `opt_licm` (all pressure-budgeted via `g_tune`), `opt_jump_thread`, `opt_unroll_loops` (modulo variable expansion for copy-rotation self-loops), and a final `opt_copy_prop`.
3. **`legalize_function`:** Prepares IR for IRC and emission:
   - **Pass A:** Pre-colors `IK_PARAM` landing values to `g_target->arg_regs[0..n_arg_regs-1]`.
   - **Pass B:** Inserts pre-colored `IK_COPY` instructions for non-variadic call arguments (and `g_target->ret_reg` for `IK_ICALL` targets).
   - **Pass B2:** Attaches a scratch `dst` value to `IK_MEMCPY` so IRC allocates its data-move register.
   - **Pass C:** Lowers float `IK_NEG` (`0.0f - x`) and `IK_NOT` (`x == 0`). Integer `IK_NEG` is kept for the native `neg` instruction.
   - **Pass D:** Lowers `IK_TRUNC` into an `IK_AND` with a mask constant.
   - **Pass E:** Folds `AND`-chains with constants.
   - **Pass G:** Folds `IK_ADDR` + `IK_LOAD`/`IK_STORE` into direct `bp`-relative accesses (and, when the target has `ldl`/`stl`, direct global loads/stores).
   - **Pass H:** Store-to-load forwarding and dead private store elimination on non-escaping frame slots.

### 2.8 Register Allocation (`alloc.c`)

`irc_allocate()` implements Appel & George (1996) Iterated Register Coalescing:
- **Liveness:** Bitvector dataflow (`live_in` / `live_out` per block).
- **Interference graph:** `K = g_target->nregs` (8 on CPU4, 16 on CPU5), using `uint32_t` (`regmask_t`) masks.
- **ABI via phantom nodes:** Pre-colored values (`phys_reg >= 0`) and call clobber masks are modeled directly as interference edges against physical-register nodes.
- **Interprocedural register allocation (IPRA):** `mark_internal_functions()` in `smallcc.c` identifies `static` functions that are non-recursive, never address-taken, and defined before all their callers. Because functions compile in source order, `alloc.c` records the exact register clobber mask of every compiled function; internal functions need not save callee-saved registers, and their callers only interfere with the registers they actually touch.
- **Coalescing & hints:** George/Briggs coalescing eliminates redundant `IK_COPY` instructions, plus preference hints for two-address in-place forms.
- **Spilling & rematerialization:** Cheap constants (`IK_CONST`) and frame addresses (`IK_ADDR`) are rematerialized at use sites instead of spilled to stack slots. Real spills insert reload/store temporaries marked `is_spill_tmp = 1` (preventing spill livelock) and loop back to re-color.
- **Post-allocation cleanup:** `dce_pass()` removes dead instructions, and `coalesce_spill_slots()` merges copy-related spill slots with non-overlapping lifetimes to shrink stack frames.

### 2.9 Code Emission (`emit.c`)

`emit_function()` turns physical-register IR into assembly text:
- **Pre-emission passes:** `remap_single_use_values`, `sink_consts`, `reorder_blocks` (trace layout for fall-through), `mark_dead_consts`, `detect_bitex_fusions` (P16: `AND(SHR(x, s), m) → bitex`).
- **Instruction selection & peepholes (P1–P21):** `emit_inst()` selects compact encodings (`inc`/`dec`, `addi`/`addli`, `andi`/`andli`, `zxb`/`zxw`/`zxwor`, `mulli`, `shli`/`shlli`/`shrsi`/`shrsli`/`shrli`, F0b immediate ALU, `lui`/`ldl`/`stl` when available).
- **Measure/commit layout fixpoint:** Emits the function into a memory buffer (`open_memstream`), measures block byte offsets (`parse_block_offsets`), and iterates `detect_branch_fusions` (fusing `cmp + br` into single-instruction compare-and-branch) and `detect_dbnz` (fusing countdown loops into `dbnz`), verifying exact PC-relative branch reach via `isa_pcrel_range()` and backing off any fusion that overflows reach before committing the final assembly to `out`.

### 2.10 ISA Tooling & Verification (`isatool/`, `sim_c.c`, `irsim.c`, `verify.c`)

- **`<arch>/isa.py`** is the single source of truth for an ISA: instruction formats, opcodes, operand bitfields/scales, pseudo-ops, and one-line RTL `SEMANTICS`.
- **`isatool/gen.py`** (`make isa`) generates `<arch>/isa_table_c.h` (consumed by both `smallcc` and `sim_c`), `<arch>/exec_gen.h` (for `sim_c`), `<arch>/exec_gen.py` (for the Python simulator `isatool/pysim.py`), `isatool/arches.h`, and `docs/isa/<arch>-encoding.md`.
- **Verification stack:**
  - `IR_VERIFY=1` runs `verify.c` after every pass group.
  - `--irsim` runs the corpus through `irsim.c` at both `-runoos` and `-runirc`, giving a three-way oracle against `sim_c`.
  - `make rig-quick` / `make rig` runs constrained-random instruction streams in lockstep between `sim_c` and `isatool/pysim.py`.
  - `tools/fuzz.py` generates random C programs and cross-checks `-O0`, `-O2`, `-runoos`, and `-runirc`.

---

## 3. Current Target Abstraction (`target.h` / `target.c`)

Today, target variation is parameterized through two structs in `target.h`:

```c
typedef struct Target {
    const char *name;
    const void *instrs;        // generated IsaInstr table (<arch>/isa_table_c.h)
    const void *pseudos;       // generated IsaPseudo table
    int         nregs;         // allocatable GPRs (IRC's K, up to 32)
    regmask_t   caller_saved;  // bitmask of caller-saved registers
    regmask_t   callee_saved;  // bitmask of callee-saved registers
    int         ret_reg;       // return value & indirect-call register
    int         n_arg_regs;    // number of register-passed arguments (up to 4)
    int         arg_regs[4];   // argument register numbers, in order
    Tune        tune;          // per-target optimizer pressure & threshold budgets
} Target;
```

And six encoding query functions backed by the generated ISA table:
- `isa_has(mnem)` / `isa_real(mnem)` — whether a mnemonic exists (or is a real instruction vs pseudo-op)
- `isa_bytes(mnem)` — encoded byte length
- `isa_imm_range(mnem, k, &lo, &hi)` / `isa_imm_fits(mnem, k, v)` — source-unit immediate bounds and alignment scale
- `isa_pcrel_range(mnem, &lo, &hi)` — PC-relative branch displacement bounds

`emit.c` and `legalize.c` use these queries to adapt automatically to `cpu5` (e.g., `isa_real("mov")`, `isa_real("lui")`, `isa_real("ldl")`, `isa_imm_fits("addli", 0, k)`, `isa_imm_range("llw", 0, ...)`).

---

## 4. Implications for Porting Another ISA

### 4.1 Layer-by-Layer Portability Matrix

| Layer | Portability | What Is Target-Specific Today |
|---|---|---|
| **Frontend** (`preprocess`, `tokeniser`, `parser`, `const`) | ~95% neutral | `INT_SIZE`, `PTR_SIZE`, `FRAME_OVERHEAD` in `smallcc.h`; `double == float`; `cpu4/fpu_model.h` in `const.c` |
| **Type & frame layout** (`types.c`, `lower.c`) | ~85% neutral | ILP32 sizes/alignments; `bp+4` first stack param; `enter` 4-byte packed `(lr<<16)\|bp` frame overhead |
| **Braun SSA** (`braun.c`) | ~90% neutral | `cpu4/fpu_model.h` constant folding; `NREG_PARAMS` / variadic all-on-stack layout; `IK_FRECIP`/`IK_FRSQRT` builtins |
| **Dominators, SSA Opts & OOS** (`dom.c`, `opt.c`, `oos.c`) | ~95% neutral | Already uses `g_target->nregs` and `g_tune`; `opt_downcount` assumes a `dbnz`-like instruction is profitable |
| **Legalize** (`legalize.c`) | ~70% neutral | Uses `g_target` for ABI regs, but hardcodes CPU4-style `IK_NEG`/`IK_NOT` lowering, `ldl`/`stl` global folding, and CPU4 immediate mnemonics (`addli`, `andli`, etc.) in Pass F |
| **Register Allocator** (`alloc.c`) | ~90% neutral | Already parameterized by `g_target->nregs`, `caller_saved`, `callee_saved`, `ret_reg`, `regmask_t` (32-bit); remaining CPU4 assumptions: switch clobber mask (`r0, r1`), F2 spill offset range, `is_rematerializable` cost |
| **Emitter** (`emit.c`) | **CPU4-family specific** | Hardcodes CPU4/CPU5 mnemonics (~120 sites), `enter`/`leave`/`adjw` prologue/epilogue, `jlr`/`jl` calls, `ll`/`sl`/`llw`/`slw`/`llb`/`slb` memory ops, `dbnz`/fused compare-branches, `parse_block_offsets`, and assumes unlimited-range absolute jumps exist |
| **Runtime & headers** (`lib/`, `include/`) | CPU4-specific | `crt0_cpu4.s`, `_putc.c` MMIO addresses (`0xF000`, `0xFF00`), ILP32 `stdint.h`/`stddef.h` |

---

### 4.2 Scenario A: Porting a CPU4-Family ISA (Like `cpu5`)

If the new ISA keeps **ILP32**, **a unified GPR file (≤ 32 regs)**, **CPU4's stack-frame & calling convention**, and **compatible base mnemonics** (while changing register count, encodings, immediate widths, or adding instructions like `lui`, `ldl`, `mov`, FMA, etc.), porting is lightweight:

1. **Define `<arch>/isa.py`** (or generate it via `tools/wb2isa.py`) with formats, opcodes, pseudo-ops, and `SEMANTICS`.
2. **Run `make isa`** to generate `<arch>/isa_table_c.h`, `<arch>/exec_gen.h`, `<arch>/exec_gen.py`, `isatool/arches.h`, and `docs/isa/<arch>-encoding.md`.
3. **Add a `Target` struct in `target.c`** (`nregs`, `caller_saved`, `callee_saved`, `ret_reg`, `arg_regs`, initial `Tune`) and register it in `all_targets[]`.
4. **Add optional `isa_real(...)` fast paths** in `emit.c` / `legalize.c` for any new instructions the ISA introduces.
5. **Validate immediately:**
   - `make rig-quick` (lockstep `sim_c` vs Python simulator)
   - `python3 -m pytest tests/cases/ -n auto --arch <arch>` (full 379-test corpus)
   - `tools/tune.py` to tune `Tune` budgets against CoreMark and workload profiles.

---

### 4.3 Scenario B: Porting a Genuinely Different ISA (e.g., RISC-V, MIPS, ARM, or Clean-Sheet RISC)

Porting an ISA with different mnemonics, calling conventions, or hardware constraints is very feasible because **~80% of the compiler (frontend through IRC) is already reusable**, but it requires addressing seven concrete architectural seams:

1. **Emitter separation (`emit.c`):**
   `emit.c` currently embeds CPU4/CPU5 mnemonics directly. For a non-CPU4 ISA, either:
   - Introduce a second emitter file (`emit_<arch>.c`) behind a `Target` callback (`g_target->emit_function`, `emit_static_data`), reusing the target-neutral pre-passes (`reorder_blocks`, `sink_consts`), **or**
   - Refactor `emit.c` into a table-driven selector (`AluForm[]` / `BranchForm[]`) plus per-target hooks (`emit_const`, `emit_symaddr`, `emit_prologue`, `emit_epilogue`, `emit_call`, `emit_switch`, `emit_memcpy`).
   For a very different ISA (e.g. RISC-V RV32IM), a dedicated `emit_rv32.c` is usually cleaner and simpler than forcing two unrelated mnemonic families through one table.

2. **Branch relaxation (if no unlimited-range jump exists):**
   `emit.c`'s measure/commit fixpoint assumes every branch has an unlimited-range fallback (`j` / `jnz` absolute), so code size only *shrinks* during fusion. An ISA with only PC-relative branches (like RISC-V `beq`/`jal` or Thumb) needs a relaxation pass that can *grow* out-of-range branches into inverted-branch + long-jump sequences (or rely on an external assembler/linker to relax them).

3. **Immediate materialization & Pass F (`legalize.c`):**
   `legalize_materialize_consts()` currently queries CPU4 mnemonic names (`"addli"`, `"andli"`, `"mulli"`, etc.). Parameterizing this through a target hook (`g_target->imm_fits(InstKind, op_idx, val)`) decouples `legalize.c` from CPU4 mnemonic strings and lets Pass F and `alloc.c` hints match the new ISA's immediate widths (e.g. RISC-V 12-bit signed immediates, ARM rotated immediates).

4. **Separate register banks (if integer and float registers are disjoint):**
   CPU4/CPU5 have a unified GPR file holding both integers and `float`s, so `alloc.c` runs a single IRC graph over `0..nregs-1`. An ISA with separate FP registers (e.g., RISC-V `f0..f31`, ARM `s0..s31`) requires either:
   - Partitioning the IRC graph by `ValType` (`VT_F32` vs integer/ptr) and running IRC twice (cleanest—`alloc.c` is small enough to parameterize by register class), or
   - Masking allowable colors per `Value` during `select()`/`assign_colors()`.

5. **Calling convention, frame layout & variadics (`smallcc.h`, `types.c`, `braun.c`, `legalize.c`):**
   - `FRAME_OVERHEAD` (`4` for CPU4's packed `enter`), `bp+4` stack-param base, and downward-growing 4-byte stack slots are assumed in `smallcc.h`, `types.c`, and `braun.c`. Move these into `Target` fields (`frame_overhead`, `stack_slot`, `frame_align`, `first_stack_param_off`).
   - Variadic functions currently pass *all* parameters on the stack (including named ones). If targeting a standard ABI (e.g., SysV / RISC-V) where named variadic args travel in registers and get homed in the prologue, `braun.c` and `legalize.c` Pass B need a target flag or hook.
   - `alloc.c`'s `IK_SWITCH` clobber mask (`r0, r1`) and spill-slot offset reach should come from `Target`.

6. **Type model & word width (if not ILP32):**
   - **32-bit ILP32 targets** (e.g., RV32I, ARMv7) match `smallcc`'s existing `ValType` and `types.c` directly.
   - **64-bit targets** (LP64) or **true 64-bit `double` / `long long`** require adding `VT_I64`/`VT_U64`/`VT_F64` to `ssa.h`, updating `types.c` / `const.c` / `irsim.c`, and widening `Inst.imm` / `Value.iconst` from `int` to `int64_t`.
   - **16-bit targets** require updating `INT_SIZE`/`PTR_SIZE` and `include/stdint.h`/`stddef.h`.

7. **Floating-point model & runtime:**
   - `const.c`, `braun.c`, and `irsim.c` currently `#include "cpu4/fpu_model.h"`, where `fdiv` is defined as `fmul(a, frecip(b))`. For a standard IEEE-754 target (or soft-float target), swap in host IEEE-754 folding (or a per-target FPU header) and emit libcalls for soft-float ops if the ISA lacks an FPU.
   - Provide target startup (`lib/crt0_<arch>.s`), `_putc.c`, and either an `<arch>/isa.py` (to get `sim_c` + `pysim` + `rig` for free) or an external assembler/simulator runner in `tests/conftest.py`.

---

## 5. Summary Checklist for Adding a New Target

| Step | CPU4-family ISA | Non-CPU4 RISC ISA |
|---|---|---|
| Define ISA & simulator | `<arch>/isa.py` + `make isa` | `<arch>/isa.py` + `make isa` (or external asm/sim in `conftest.py`) |
| Register file & ABI | Add `Target` in `target.c` | Add `Target` + move `FRAME_OVERHEAD` / `switch_clobbers` / spill range into `Target` |
| Legalize Pass F | Automatic via `isa_imm_fits` | Add `g_target->imm_fits(kind, pos, val)` hook |
| Register allocator | Automatic (`nregs`, masks) | Automatic if unified GPRs; add reg-class split if separate FP bank |
| Code emission | Reuse `emit.c` (+ `isa_real` fast paths) | Add `emit_<arch>.c` behind `Target` emit hooks (+ branch relaxation if PC-rel only) |
| FPU & runtime | Reuse `cpu4/fpu_model.h` & `crt0` | Per-target FPU header / IEEE-754 fold + `crt0_<arch>.s` |
| Validation & tuning | `make test`, `rig-quick`, `tools/tune.py` | `make test`, `IR_VERIFY=1`, CoreMark, `tools/tune.py` |
