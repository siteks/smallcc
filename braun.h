#ifndef BRAUN_H
#define BRAUN_H

#include <stdio.h>
#include "ssa.h"
#include "lower.h"
#include "smallcc.h"

/*
 * braun.h — Braun SSA construction directly from Node* AST
 *
 * braun_function(func_decl) compiles one function definition (an
 * ND_DECLARATION with is_func_defn). String literals in the body are
 * interned in lower.c's table; static locals are laid out as they are met
 * and handed over by braun_take_static_locals(), which empties the list.
 */

Function  *braun_function(Node *func_decl);
StaticObj *braun_take_static_locals(void);
void       braun_register_inline_candidate(Node *func_decl);

#endif // BRAUN_H
