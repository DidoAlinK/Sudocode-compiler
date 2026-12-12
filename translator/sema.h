#ifndef SEMA_H
#define SEMA_H

#include <stdbool.h>
#include <stddef.h>

#include "ast.h"

/* Resolved types: what the type names in the source actually mean. */
typedef enum {
    TYK_ERROR,       /* result of an earlier error; absorbs further errors */
    TYK_BOOLEAN, TYK_INTEGER, TYK_CHARACTER, TYK_REAL,
    TYK_ARRAY,       /* dims are flattened: array of 2*3 array of 5 T == [2][3][5] */
    TYK_RECORD
} TypeTag;

typedef struct RecordField {
    const char *name;
    struct Type *type;
    struct RecordField *next;
} RecordField;

typedef struct Type {
    TypeTag tag;

    /* TYK_ARRAY */
    int ndims;
    const long long *dims;
    struct Type *elem;       /* never an array */

    /* TYK_RECORD */
    const char *name;
    RecordField *fields;
    TypeDecl *decl;
    int build_state;         /* internal: 0 new, 1 in progress, 2 done */
} Type;

/* The scalar types are singletons: compare them with ==. */
extern Type ty_error, ty_boolean, ty_integer, ty_character, ty_real;

bool type_is_numeric(const Type *t);   /* integer or Real */
bool type_is_scalar(const Type *t);    /* boolean, integer, Character, Real */

/* Writes a readable name ("integer", "array[3][4] of Real", "Point") into buf. */
void type_str(const Type *t, char *buf, size_t n);

/* Same, via a static buffer; for ast_dump_typed(). Not reentrant. */
const char *type_label(const Type *t);

/* Checks the whole program. On success every Expr, Decl and TypeDecl has its
 * resolved type, and prog->types is reordered so that a record always comes
 * after the records it contains (C needs that order).
 * Prints every error as "file:line:col: semantic error: ..." and returns false
 * if there were any. `arena` is used for the resolved types. */
bool sema_check(Program *prog, const char *filename, Arena *arena);

#endif
