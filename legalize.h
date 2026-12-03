#ifndef LEGALIZE_H
#define LEGALIZE_H

#include "ssa.h"

/*
 * legalize_function — ABI materialisation and IR normalisation pass.
 *
 * Runs between out_of_ssa() and irc_allocate() so IRC sees every
 * register constraint as an explicit pre-coloured virtual value.
 *
 * Passes, in order (docs/compiler-pipeline.md describes each):
 *   A   IK_PARAM -> pre-coloured to its ABI register
 *   B   call arguments (and the IK_ICALL target) -> pre-coloured IK_COPYs
 *   B2  IK_MEMCPY gets a scratch dst for IRC to allocate
 *   C   float IK_NEG and IK_NOT -> explicit IK_CONST(0) + IK_FSUB / IK_EQ
 *   D   IK_TRUNC narrower than 4 bytes -> IK_CONST(mask) + IK_AND
 *   E   AND(AND(x, c1), c2) -> AND(x, c1 & c2)
 *   F   constant operands with no immediate form -> IK_CONST
 *       (legalize_materialize_consts)
 *   G   frame-slot and pointer-offset accesses -> bp-relative / offset forms
 *   G2  4-byte accesses to a global -> absolute (ldl/stl), if the ISA has them
 *   G3  global array elements -> symbol in the scaled displacement, if it reaches
 *   H   frame-slot store->load forwarding; dead private stores
 */
void legalize_function(Function *f);
void legalize_materialize_consts(Function *f);   // Pass F, also run early in the post-OOS pipeline

#endif // LEGALIZE_H
