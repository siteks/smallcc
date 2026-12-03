#ifndef OPT_H
#define OPT_H

#include "ssa.h"

// ============================================================
// Optimization pass bitmask
// ============================================================
// Each optional pass is gated by a bit in opt_flags.
// Passes not listed here (split_critical_edges, compute_dominators,
// out_of_ssa, legalize Pass A/B, irc_allocate) are correctness
// requirements and always run.

// Post-OOS passes (opt.c)
#define OPT_FOLD_BR        (1u << 0)   // R2A: fold IK_BR(const) → IK_JMP
#define OPT_DEAD_BLOCKS    (1u << 1)   // R2B: remove zero-predecessor blocks
#define OPT_COPY_PROP      (1u << 2)   // R2D: collapse single-def copy chains
#define OPT_CSE            (1u << 3)   // R2E: same-block CSE of pure ops
#define OPT_REDUNDANT_BOOL (1u << 4)   // R2G: eliminate NE(cmp, 0)
#define OPT_NARROW_LOADS   (1u << 5)   // R2H: AND(LOAD, mask) → narrower LOAD
#define OPT_LICM           (1u << 6)   // R2F: LICM — hoist constants + invariant expressions
#define OPT_JUMP_THREAD    (1u << 7)   // R2I: thread jumps through thin blocks
#define OPT_UNROLL         (1u << 8)   // R2J: MVE self-loop unrolling

// Legalization passes E-F (legalize.c)
// Note: Passes C (NEG/NOT lowering) and D (TRUNC lowering) are correctness
// requirements and always run — emit.c has no fallback for un-lowered instructions.
#define OPT_LEG_E          (1u << 9)   // AND-chain constant folding
#define OPT_LEG_F          (1u << 10)  // materialize large VAL_CONST operands
#define OPT_LEG_G          (1u << 11)  // frame-slot IK_ADDR + load/store → bp-relative F2 form
#define OPT_LEG_H          (1u << 12)  // frame-slot store→load forwarding + dead private stores

// SSA-form passes with no finer switch (opt.c)
#define OPT_SCALAR         (1u << 13)  // frame promotion, known bits, sign-extension idiom,
                                       // bitwise distribution, range checks, wrap narrowing
#define OPT_LOOP           (1u << 14)  // scalar promotion, address IVs, strength reduction, down-counting

// Presets
#define OPT_ALL            0x7FFFu     // all 15 bits
#define OPT_NONE           0u
#define OPT_SAFE           (OPT_FOLD_BR | OPT_DEAD_BLOCKS | OPT_COPY_PROP)

// Global flags — set once at startup from CLI, read by pipeline
extern unsigned opt_flags;

// ============================================================
// Pass fire counters (permanent instrumentation)
// ============================================================
// Incremented at each fire site.  Callers reset to 0 before a pass,
// read after; OPT_STATS env var gates per-call logging in smallcc.c
// via the STAT macro.
extern int opt_stat_fold_br;      // IK_BR→IK_JMP rewrites in opt_fold_branches
extern int opt_stat_dead_blk;     // blocks removed in opt_remove_dead_blocks
extern int opt_stat_copy_alias;   // alias sets in opt_copy_prop
extern int opt_stat_cse_alias;    // alias sets in gvn_walk (opt_cse/opt_pre_oos_cse)
extern int opt_stat_kb_change;    // rewrites in opt_known_bits
extern int opt_stat_bd_change;    // rewrites in opt_bitwise_dist

// ============================================================
// Pass declarations
// ============================================================

// R2A: Replace IK_BR with a VAL_CONST condition by IK_JMP to the taken target.
void opt_fold_branches(Function *f);

// R2B: Remove blocks with no predecessors (except entry block).
void opt_remove_dead_blocks(Function *f);

// R2D: Collapse IK_COPY chains; rewrite operands to canonical values; recount use_count.
void opt_copy_prop(Function *f);

// R2E: Hash-based CSE; eliminates duplicate pure computations across dominating blocks.
void opt_cse(Function *f);

// Pre-OOS GVN: run CSE on true SSA form (before out_of_ssa) with relaxed cross-block policy.
void opt_pre_oos_cse(Function *f);

// R2G: Eliminate NE(cmp_result, 0) → cmp_result when input is a comparison.
void opt_redundant_bool(Function *f);

// R2H: Narrow AND(LOAD(addr, sz), mask) → LOAD(addr, smaller_sz) when possible.
void opt_narrow_loads(Function *f);

// R2K: Known-bits simplification: eliminate redundant AND/TRUNC using
// forward known-bits analysis + unwrap_for_mask.
void opt_known_bits(Function *f);
void opt_sext_idiom(Function *f);   // x | (x & 2^k ? -2^(k+1) : 0) and its if-form -> sign extension
extern int opt_stat_sext;

// Redundant load elimination: reuse an identical dominating load when all
// paths between are store/call-free (bounded region walk; skips constant
// addresses because volatile is not enforced).
void opt_load_cse(Function *f);

// Range-check fusion: AND(LE(a,x), LE(x,b)) → ULE(SUB(x,a), b-a) for
// constant bounds (the branchless isdigit idiom).
void opt_range_check(Function *f);

// R2L: Bitwise distribution: OP(AND(a,c),AND(b,c)) → AND(OP(a,b),c).
// Uses unwrap_for_mask to see through casts invisible to the mask.
void opt_bitwise_dist(Function *f);

// R2F: Hoist IK_CONST out of loop bodies into pre-headers.
void opt_licm_const(Function *f);

// R2K: General LICM — hoist loop-invariant pure instructions to pre-headers.
void opt_licm(Function *f);

// R2I: Thread IK_JMP→thin IK_BR blocks when condition is defined in jumping block.
void opt_jump_thread(Function *f);

// R2J: Unroll self-loop blocks with copy-rotation chains (modulo variable expansion).
void opt_unroll_loops(Function *f);

// Loop strength reduction: replace iv*invariant with an incrementing induction variable.
// Runs pre-OOS on true SSA form where phis are explicit.
void opt_lsr(Function *f);

// Down-count conversion: counted loops whose IV is trip-count-only become
// countdown loops (c = phi(bound, c-1); exit when c == 0) so emission can
// fuse the back edge into dbnz and no bound register is live in the loop.
void opt_downcount(Function *f);
void recount_uses(Function *f);            // rebuild every use_count from the live instructions
void opt_narrow_wrap_range(Function *f);   // drop an unsigned narrow wrap a dominating bound makes redundant

// Scalar promotion: hoist load-modify-store to loop-invariant address into a register
// accumulator phi.  Runs pre-OOS after GVN (so addresses are CSE'd).
void opt_scalar_promote(Function *f);

// Frame-slot promotion: 4-byte fields of locals that never escape become SSA
// values (scalar replacement of aggregates).  Runs first among the pre-OOS passes.
int opt_frame_promote(Function *f);

// Address induction variables: replace address recomputations inside loops with
// pointer IVs that increment each iteration.  Runs pre-OOS after scalar_promote.
void opt_addr_iv(Function *f);

#endif
