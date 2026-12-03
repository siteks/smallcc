#ifndef LOWER_H
#define LOWER_H

#include "smallcc.h"

/*
 * lower.h — static data: objects with static storage and string literals.
 *
 * lower.c lays each object out by its type; emit.c writes the list to the
 * data section and irsim.c loads it into the interpreter's memory.
 */

// One piece of an object's initial contents, in address order.
typedef struct {
    int         size;    // bytes: 1, 2 or 4 for a value, 0 for padding
    int         val;     // the value, or the number of padding bytes
    const char *label;   // non-NULL: the item is this label's address (PTR_SIZE bytes)
} StaticItem;

typedef struct StaticObj {
    const char *label;
    int         size;    // bytes of storage; bytes past the last item are zero
    bool        bss;     // all zero and placed in BSS (no items are written)
    StaticItem *items;
    int         nitems;
    struct StaticObj *next;
} StaticObj;

// The globals of one TU, in declaration order.
StaticObj *lower_globals(Node *root);

// One static object with initialiser `init` (NULL: zero-filled); braun.c
// uses it for static locals.
StaticObj *lower_static_data(const char *label, Type *ty, Node *init);

// String literals. strlit_label interns a literal and returns its label
// ("_lN"; identical literals share one across the whole compile). Literals
// interned since the last strlit_mark_emitted are pending: ids
// strlit_pending_first() .. strlit_count()-1, read with strlit_get.
const char *strlit_label(const char *data, int len);
int         strlit_pending_first(void);
int         strlit_count(void);
void        strlit_get(int id, const char **data, int *len);
void        strlit_mark_emitted(void);

#endif // LOWER_H
