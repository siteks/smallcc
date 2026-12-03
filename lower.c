/*
 * lower.c — static data: the layout of every object with static storage
 * (globals here, static locals from braun.c) and the string-literal table.
 * Function bodies are compiled directly to SSA by braun.c.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "lower.h"
#include "smallcc.h"
#include "const.h"
#include "cpu4/fpu_model.h"

// ============================================================
// String literals
// ============================================================
//
// One table for the whole compile: identical literals share a label across
// functions and TUs. A literal's id is its index, and its label is "_l<id>".
// Entries from g_strlit_emitted on have not been written to the data section.

typedef struct { const char *data; int len; } StrLit;
static StrLit *g_strlits;
static int     g_nstrlits, g_strlit_cap;
static int     g_strlit_emitted;

const char *strlit_label(const char *data, int len) {
    int id = 0;
    while (id < g_nstrlits &&
           !(g_strlits[id].len == len && memcmp(g_strlits[id].data, data, len) == 0))
        id++;
    if (id == g_nstrlits) {
        if (g_nstrlits >= g_strlit_cap) {
            int nc = g_strlit_cap ? g_strlit_cap * 2 : 16;
            StrLit *nb = arena_alloc(nc * sizeof(StrLit));
            memcpy(nb, g_strlits, g_nstrlits * sizeof(StrLit));
            g_strlits    = nb;
            g_strlit_cap = nc;
        }
        g_strlits[g_nstrlits].data = data;
        g_strlits[g_nstrlits].len  = len;
        g_nstrlits++;
    }
    char buf[32]; snprintf(buf, sizeof(buf), "_l%d", id);
    return arena_strdup(buf);
}

int  strlit_pending_first(void) { return g_strlit_emitted; }
int  strlit_count(void)         { return g_nstrlits; }
void strlit_get(int id, const char **data, int *len) {
    *data = g_strlits[id].data;
    *len  = g_strlits[id].len;
}
void strlit_mark_emitted(void)  { g_strlit_emitted = g_nstrlits; }

// ============================================================
// Static data layout
// ============================================================
//
// One walk, driven by the object's Type (array elements, struct fields, the
// first member of a union), lays out every static initialiser. Values come
// from const_eval; anything it cannot evaluate is a compile error, never a
// zero (docs/issues/0004).

typedef struct {
    StaticObj *obj;
    int        cap;
    int        off;          // bytes laid out so far
} Layout;

static void push_item(Layout *L, int size, int val, const char *label) {
    StaticObj *o = L->obj;
    if (o->nitems >= L->cap) {
        int nc = L->cap ? L->cap * 2 : 8;
        StaticItem *nb = arena_alloc(nc * sizeof(StaticItem));
        memcpy(nb, o->items, o->nitems * sizeof(StaticItem));
        o->items = nb;
        L->cap   = nc;
    }
    o->items[o->nitems++] = (StaticItem){ size, val, label };
}

// Place one item at `off`, padding the gap since the last one.
static void lay_item(Layout *L, int off, int size, int val, const char *label) {
    if (off > L->off) push_item(L, 0, off - L->off, NULL);
    push_item(L, size, val, label);
    L->off = off + size;
}

static bool is_aggregate(Type *t) {
    return t && (t->base == TB_ARRAY || t->base == TB_STRUCT);
}

static Node *strip_casts(Node *n) {
    while (n && n->kind == ND_CAST) n = n->ch[1];
    return n;
}

// A string literal initialising a char array (possibly braced: {"abc"}).
static Node *char_array_string(Type *t, Node *init) {
    if (!t || t->base != TB_ARRAY || !t->u.arr.elem || t->u.arr.elem->size != 1) return NULL;
    Node *n = init;
    if (n && n->kind == ND_INITLIST && n->ch[0] && !n->ch[0]->next) n = n->ch[0];
    n = strip_casts(n);
    return (n && n->kind == ND_LITERAL && n->u.literal.strval) ? n : NULL;
}

static uint32_t uint_to_fbits(uint32_t u) {
    float f = (float)u; uint32_t b; memcpy(&b, &f, 4); return b;
}

static void lay_scalar(Layout *L, Type *t, int off, Node *e) {
    if (e && e->kind == ND_INITLIST) {                   // int x = { 5 };
        if (e->ch[0] && e->ch[0]->next)
            src_error(e->line, e->col, "too many initialisers for a scalar");
        e = e->ch[0];
        if (!e) return;
    }
    CVal v;
    if (!const_eval(e, &v, strlit_label))
        src_error(e->line, e->col, "initialiser is not a constant expression");
    int size = t->size;
    bool fp = (t->base == TB_FLOAT || t->base == TB_DOUBLE);
    if (v.kind == CV_ADDR) {
        if (fp || size != PTR_SIZE)
            src_error(e->line, e->col, "an address does not fit a %d-byte initialiser", size);
        if (v.i != 0)
            src_error(e->line, e->col, "address-plus-offset initialisers are not supported");
        lay_item(L, off, PTR_SIZE, 0, v.label);
        return;
    }
    uint32_t bits;
    if (fp) {
        if (v.kind == CV_INT)
            bits = v.uns ? uint_to_fbits((uint32_t)v.i) : cpu4_itof((uint32_t)v.i);
        else
            bits = v.fbits;
    } else {
        bits = (v.kind == CV_FLT) ? cpu4_ftoi(v.fbits) : (uint32_t)v.i;
    }
    int32_t val = (int32_t)bits;
    if (size == 1) val = (int8_t)val;                    // the directive masks; keep the
    else if (size == 2) val = (int16_t)val;              // printed value in range
    lay_item(L, off, size, val, NULL);
}

static void lay_object(Layout *L, Type *t, int off, Node *init);

// Fill aggregate t from a run of initialisers (the contents of a brace list,
// or, under brace elision, the continuation of the enclosing one).
static void lay_members(Layout *L, Type *t, int off, Node **cur) {
    if (t->base == TB_ARRAY) {
        Type *et = t->u.arr.elem;
        int n = et && et->size ? t->size / et->size : 0;
        for (int i = 0; i < n && *cur; i++) {
            Node *e = *cur;
            if (is_aggregate(et) && e->kind != ND_INITLIST && !char_array_string(et, e))
                lay_members(L, et, off + i * et->size, cur);       // brace elision
            else { lay_object(L, et, off + i * et->size, e); *cur = e->next; }
        }
        return;
    }
    for (Field *f = t->u.composite.members; f && *cur; f = f->next) {
        Node *e = *cur;
        if (is_aggregate(f->type) && e->kind != ND_INITLIST && !char_array_string(f->type, e))
            lay_members(L, f->type, off + f->offset, cur);
        else { lay_object(L, f->type, off + f->offset, e); *cur = e->next; }
        if (t->u.composite.is_union) break;              // only the first member
    }
}

static void lay_object(Layout *L, Type *t, int off, Node *init) {
    if (!init) return;
    Node *s = char_array_string(t, init);
    if (s) {
        int n = s->u.literal.strval_len + 1;
        if (n > t->size) n = t->size;                    // char c[3] = "abc": no NUL
        for (int j = 0; j < n; j++) {
            int b = j < s->u.literal.strval_len ? (unsigned char)s->u.literal.strval[j] : 0;
            lay_item(L, off + j, 1, b, NULL);
        }
        return;
    }
    if (is_aggregate(t)) {
        if (init->kind != ND_INITLIST)
            src_error(init->line, init->col, "an aggregate needs a brace-enclosed initialiser");
        Node *cur = init->ch[0];
        lay_members(L, t, off, &cur);
        if (cur)
            src_error(cur->line, cur->col, "too many initialisers");
        return;
    }
    lay_scalar(L, t, off, init);
}

StaticObj *lower_static_data(const char *label, Type *ty, Node *init) {
    StaticObj *o = arena_alloc(sizeof(StaticObj));
    o->label = label;
    o->size  = ty ? ty->size : INT_SIZE;
    o->bss   = true;
    if (!init) return o;                                 // zero-filled

    Layout L = { o, 0, 0 };
    lay_object(&L, ty, 0, init);
    // A scalar initialised to integer zero still goes to BSS; an aggregate
    // with an initialiser never does, even when every byte is zero. (Bytes
    // after the last item are zero; emission pads them.)
    o->bss = !is_aggregate(ty) && o->nitems == 1 && !o->items[0].label &&
             o->items[0].size == o->size && o->items[0].val == 0;
    return o;
}

// ============================================================
// lower_globals — the globals of one TU, in declaration order
// ============================================================

StaticObj *lower_globals(Node *root) {
    if (!root) return NULL;
    StaticObj *head = NULL, **tail = &head;

    Node *decls = (root->kind == ND_PROGRAM) ? root->ch[0] : root;
    for (Node *d = decls; d; d = d->next) {
        if (d->kind != ND_DECLARATION) continue;
        if (d->u.declaration.is_func_defn) continue;  // handled by braun_function()
        if (d->u.declaration.sclass == SC_TYPEDEF) continue;

        for (Node *decl = d->ch[1]; decl; decl = decl->next) {
            if (decl->kind != ND_DECLARATOR) continue;
            Symbol *sym = decl->symbol;
            if (!sym) continue;
            if (sym->kind == SYM_EXTERN || sym->kind == SYM_ENUM_CONST) continue;
            if (istype_function(sym->type)) continue;

            // The declarator that initialises sym (a tentative definition may
            // be followed by an initialised one in the same declaration).
            Node *init = NULL;
            for (Node *i = d->ch[1]; i; i = i->next)
                if (i->kind == ND_DECLARATOR && i->symbol == sym && i->ch[1]) { init = i->ch[1]; break; }

            *tail = lower_static_data(sym_label(sym), sym->type, init);
            tail  = &(*tail)->next;
        }
    }
    return head;
}
