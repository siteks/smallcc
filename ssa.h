#ifndef SSA_H
#define SSA_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "smallcc.h"  // Symbol, Type

// ============================================================
// SSA IR — Regime 2 data structures
// ============================================================

// ValType: the types that survive through the SSA IR.
typedef enum {
    VT_VOID,
    VT_I8,
    VT_I16,
    VT_I32,
    VT_U8,
    VT_U16,
    VT_U32,
    VT_PTR,
    VT_F32,
} ValType;

// Convert a C Type* to the corresponding ValType
ValType type_to_valtype(Type *t);

// CallDesc: what the back end needs to know about a call's callee type;
// attached to IK_CALL / IK_ICALL. A variadic call passes every argument on
// the stack.
typedef struct {
    bool   is_variadic;
} CallDesc;

// Instruction kinds (prefix IK_ to avoid collision with stack-IR IR_ names)
typedef enum {
    // Values
    IK_CONST,   // dst = iconst
    IK_COPY,    // dst = ops[0]
    IK_PHI,     // dst = phi(ops...)
    IK_PARAM,   // dst = param[param_idx]  (entry block only)
    // Integer ALU
    IK_ADD, IK_SUB, IK_MUL,
    IK_DIV, IK_UDIV,
    IK_MOD, IK_UMOD,
    IK_SHL, IK_SHR, IK_USHR,
    IK_AND, IK_OR, IK_XOR,
    IK_NEG, IK_NOT,
    // Integer compare (0 or 1)
    IK_LT, IK_ULT,
    IK_LE, IK_ULE,
    IK_EQ, IK_NE,
    // Float ALU
    IK_FADD, IK_FSUB, IK_FMUL, IK_FDIV,
    // Float compare
    IK_FLT, IK_FLE, IK_FEQ, IK_FNE,
    // Conversions
    IK_ITOF,
    IK_FRECIP,  // dst = frecip seed of ops[0]
    IK_FRSQRT,  // dst = frsqrt seed of ops[0]
    IK_FTOI,
    IK_SEXT8,
    IK_SEXT16,
    IK_TRUNC,
    // Memory
    IK_LOAD,    // dst = mem[ops[0] + imm], size bytes
    IK_STORE,   // mem[ops[0] + imm] = ops[1], size bytes
    IK_ADDR,    // dst = &local_slot[imm]  (frame-relative)
    IK_GADDR,   // dst = &global "fname"
    IK_MEMCPY,  // memcpy(ops[0], ops[1], imm bytes)
    // Calls
    IK_CALL,    // dst = call fname(ops...)
    IK_ICALL,   // dst = *ops[0](ops[1]...)
    IK_PUTCHAR, // putchar(ops[0])
    // Control flow (terminators)
    IK_BR,      // if ops[0] goto target else target2
    IK_JMP,     // goto target
    IK_RET,     // return ops[0]  (or void: nops==0)
    IK_SWITCH,  // switch ops[0]: jump table dispatch
} InstKind;

typedef enum { VAL_CONST, VAL_INST, VAL_UNDEF } ValKind;

typedef struct Value Value;
typedef struct Inst  Inst;
typedef struct Block Block;
typedef struct Function Function;

struct Value {
    ValKind  kind;
    int      id;            // unique within Function
    int      iconst;        // VAL_CONST: the constant value
    Inst    *def;           // VAL_INST: defining instruction
    Value   *alias;         // trivial-phi forwarding
    ValType  vtype;
    int      phys_reg;      // -1 until IRC assigns
    int      spill_slot;    // -1 unless spilled
    int      use_count;
    int      is_spill_tmp;  // reload/remat temp created by rewrite_spills;
                            // never a spill candidate itself (livelock guard)
};

struct Inst {
    InstKind  kind;
    Value    *dst;          // NULL if no result
    Value   **ops;          // operands (dynamic array)
    int       nops;
    int       imm;          // load/store offset; IK_CONST value
    int       size;         // load/store/memcpy bytes
    int       param_idx;    // IK_PARAM
    Block    *target;       // IK_BR true / IK_JMP
    Block    *target2;      // IK_BR false
    char     *fname;        // IK_CALL / IK_GADDR
    CallDesc *calldesc;
    // IK_SWITCH fields
    Block   **switch_targets;  // per-case target blocks
    int      *switch_vals;     // per-case integer values
    int       switch_ncase;    // number of cases
    Block    *switch_default;  // default target block
    Inst     *prev, *next;
    Block    *block;
    int       is_dead;
    int       is_volatile;  // IK_LOAD/IK_STORE through a volatile lvalue: never moved, merged, narrowed or deleted
    int       line;         // source location id (src_loc; 0 = unknown): file, line and
                            // the inline call site; passes copy it from a neighbour
};

// Braun variable maps (valid only during SSA construction)
// Open-addressing hash: Symbol* → Value*, lazily allocated on first insert.
typedef struct {
    int      cap;     // power of 2; 0 = unallocated
    int      nents;
    Symbol **keys;    // NULL slot = empty
    Value  **vals;
} BraunDefs;

struct Block {
    int     id;
    char   *label;          // NULL unless from a named label
    Inst   *head, *tail;
    Block **preds;  int npreds;
    Block **succs;  int nsuccs;
    int     sealed;         // all predecessors known
    int     filled;         // terminator emitted

    // Braun maps (valid during SSA construction)
    BraunDefs defs;                      // current def per Symbol
    Inst   **iphi_insts; int niphi; int iphi_cap;   // grow-by-2 dynamic array
    Symbol **iphi_syms;

    // Dominator analysis
    int     loop_depth;
    int     rpo_index;
    Block  *idom;
    Block **dom_children; int ndom_children;
    int     dom_pre, dom_post;

    // Liveness
    int      nwords;         // size of bitvector (nvalues/32 + 1)
    uint32_t *live_in;
    uint32_t *live_out;
};

struct Function {
    char    *name;
    const char *filename;   // source file the function was compiled from (for -g line map)
    int      decl_line;     // source line of the function declaration (for -g line map)
    Block  **blocks;    int nblocks;   int blk_cap;
    Value  **values;    int nvalues;   int val_cap;
    Value  **params;    int nparams;   int param_cap;
    int      next_val_id;
    int      next_blk_id;
    int      frame_size;
    bool     is_variadic;
};

// ============================================================
// Constructors
// ============================================================

Function *new_function(const char *name);
Block    *new_block(Function *f);
Value    *new_value(Function *f, ValKind kind, ValType vt);
Value    *new_const(Function *f, int ival, ValType vt);
Inst     *new_inst(Function *f, Block *b, InstKind kind, Value *dst);
void      inst_append(Block *b, Inst *inst);
void      inst_add_op(Inst *inst, Value *v);
void      block_add_succ(Block *from, Block *to);
void      block_add_pred(Block *to, Block *from);
void      block_remove_succ(Block *b, Block *succ);
void      block_remove_pred(Block *b, Block *pred);

// IR printer
void print_function(Function *f, FILE *out);
void print_inst(Inst *inst, FILE *out);

// Value resolution (follow alias chain)
static inline Value *val_resolve(Value *v) {
    while (v && v->alias) v = v->alias;
    return v;
}

// Return 1 and set *out if v is a compile-time integer constant
// (VAL_CONST or the result of an IK_CONST instruction).
static inline int get_iconst(Value *v, int *out) {
    if (!v) return 0;
    if (v->kind == VAL_CONST) { *out = v->iconst; return 1; }
    if (v->kind == VAL_INST && v->def && v->def->kind == IK_CONST) {
        *out = v->def->imm;
        return 1;
    }
    return 0;
}

// Pure: no effect beyond defining dst, so the instruction can go when dst is
// unused. A volatile load is an effect. Every pass that deletes, moves or
// ignores "dead" computation asks this one predicate.
static inline int inst_is_pure(const Inst *inst) {
    switch (inst->kind) {
    case IK_STORE: case IK_CALL: case IK_ICALL: case IK_BR: case IK_JMP:
    case IK_RET: case IK_SWITCH: case IK_PUTCHAR: case IK_MEMCPY:
        return 0;
    case IK_LOAD:
        return !inst->is_volatile && inst->dst != NULL;
    default:
        return inst->dst != NULL;
    }
}

// May write memory: a store, a block copy or a call.
static inline int inst_writes_memory(const Inst *inst) {
    return inst->kind == IK_STORE || inst->kind == IK_MEMCPY ||
           inst->kind == IK_CALL  || inst->kind == IK_ICALL;
}

// Fold kind(a, b) for the integer ALU and compare kinds into *result;
// 0 if kind is not one of them.
int fold_int_binop(InstKind kind, int32_t a, int32_t b, int32_t *result);

// Instruction insertion
void inst_insert_before(Inst *next, Inst *new_inst);
void inst_insert_after(Inst *prev, Inst *new_inst);
// Take inst out of b's list. inst keeps its own prev/next, so a loop that
// is standing on it can still step to the next instruction.
void inst_unlink(Block *b, Inst *inst);
// Unlink every instruction marked is_dead.
void unlink_dead_insts(Function *f);

// ValType size in bytes
int vtype_size(ValType vt);

// Source locations: an interned (file, line, parent) triple, where parent is
// the location of the call an inlined body was expanded at (0: none).
// Inst.line holds an id; emission turns it back into file and line.
int         src_loc(const char *file, int line, int parent);
const char *src_loc_file(int id);
int         src_loc_line(int id);
int         src_loc_parent(int id);

#endif // SSA_H
