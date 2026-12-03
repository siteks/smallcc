#ifndef OOS_H
#define OOS_H

#include "ssa.h"

/* Split every critical edge into a block that has a phi; returns how many.
   Run after braun_function() and again just before out_of_ssa(), since
   passes in between can add phis. */
int split_critical_edges(Function *f);

/* Out-of-SSA: insert parallel copies for phi nodes, then remove all phis */
void out_of_ssa(Function *f);

#endif // OOS_H
