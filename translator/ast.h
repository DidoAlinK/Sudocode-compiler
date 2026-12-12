#ifndef AST_H
#define AST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* Arena: every AST node lives here and is released with one call.     */
/* Initialize with `Arena a = {0};`. Memory is zero-initialized.       */
/* ------------------------------------------------------------------ */

typedef struct ArenaChunk ArenaChunk;
typedef struct { ArenaChunk *head; } Arena;

void *arena_alloc(Arena *a, size_t size);
char *arena_strndup(Arena *a, const char *s, size_t len);
void arena_free(Arena *a);

/* ------------------------------------------------------------------ */
/* Types as written in the source (resolved later by semantic analysis) */
/* ------------------------------------------------------------------ */

#define MAX_ARRAY_DIMS 16

struct Type;   /* resolved types, defined in sema.h */

typedef enum {
    TY_BOOLEAN, TY_INTEGER, TY_CHARACTER, TY_REAL,
    TY_ARRAY,   /* array of d1 * d2 * ... elem */
    TY_NAMED    /* record type referenced by name */
} TypeKind;

typedef struct TypeNode {
    TypeKind kind;
    int line, col;
    int ndims;                /* TY_ARRAY */
    long long *dims;          /* TY_ARRAY: ndims sizes, as written */
    struct TypeNode *elem;    /* TY_ARRAY */
    char *name;               /* TY_NAMED */
} TypeNode;

/* ------------------------------------------------------------------ */
/* Expressions (an lvalue is just an E_VAR / E_INDEX / E_FIELD chain)  */
/* ------------------------------------------------------------------ */

typedef enum {
    OP_ADD, OP_SUB, OP_MUL,
    OP_RDIV,                  /* '/'   real division */
    OP_DIV, OP_MOD,           /* 'div' 'mod' integer */
    OP_EQ, OP_NE, OP_LT, OP_GT, OP_LE, OP_GE,
    OP_AND, OP_OR
} BinOp;

typedef enum {
    E_INT, E_REAL, E_CHAR,
    E_VAR,                    /* name */
    E_INDEX,                  /* base[idx]; T[i][j] is two nested nodes */
    E_FIELD,                  /* base.field */
    E_NEG,                    /* unary minus */
    E_BINARY
} ExprKind;

typedef struct Expr {
    ExprKind kind;
    int line, col;
    int depth;                /* height of this expression tree (set by the parser) */
    struct Type *type;        /* filled in by semantic analysis */
    union {
        long long ival;                                   /* E_INT, E_CHAR */
        double rval;                                      /* E_REAL */
        char *name;                                       /* E_VAR */
        struct { BinOp op; struct Expr *lhs, *rhs; } binary;
        struct Expr *operand;                             /* E_NEG */
        struct { struct Expr *base, *idx; } index;
        struct { struct Expr *base; char *field; } field;
    } as;
} Expr;

/* ------------------------------------------------------------------ */
/* Statements                                                          */
/* ------------------------------------------------------------------ */

typedef enum {
    S_ASSIGN, S_FOR, S_WHILE, S_IF, S_DOWHILE, S_REPEAT, S_SWITCH,
    S_READ, S_WRITE
} StmtKind;

typedef struct ExprList {
    Expr *expr;
    struct ExprList *next;
} ExprList;

typedef struct WriteItem {
    char *text;               /* non-NULL: string literal (raw, no quotes) */
    Expr *expr;               /* otherwise an expression */
    struct WriteItem *next;
} WriteItem;

typedef struct IfBranch {
    Expr *cond;
    struct Stmt *body;
    struct IfBranch *next;    /* If, then each Else If, in order */
} IfBranch;

typedef struct CaseClause {
    Expr *value;              /* E_INT or E_CHAR (a leading '-' is folded in) */
    int line, col;
    struct Stmt *body;
    struct CaseClause *next;
} CaseClause;

typedef struct Stmt {
    StmtKind kind;
    int line, col;
    struct Stmt *next;        /* statement lists are linked */
    union {
        struct { Expr *target, *value; } assign;
        struct { Expr *var, *from, *to, *step; struct Stmt *body; } for_;  /* step may be NULL */
        struct { Expr *cond; struct Stmt *body; } loop;                    /* While, Do-While, Repeat */
        struct { IfBranch *branches; bool has_else; struct Stmt *else_body; } if_;
        struct { Expr *subject; CaseClause *cases; } switch_;
        ExprList *read;
        WriteItem *write;
    } as;
} Stmt;

/* ------------------------------------------------------------------ */
/* Program                                                             */
/* ------------------------------------------------------------------ */

typedef struct Decl {         /* a variable or a record field */
    char *name;
    TypeNode *type;
    struct Type *resolved;    /* filled in by semantic analysis */
    int line, col;
    struct Decl *next;
} Decl;

typedef struct TypeDecl {     /* type Name = record: fields End Record */
    char *name;
    Decl *fields;
    struct Type *resolved;    /* filled in by semantic analysis */
    int line, col;
    struct TypeDecl *next;
} TypeDecl;

typedef struct {
    char *name;
    Decl *vars;
    TypeDecl *types;
    Stmt *body;
    int line, col;
} Program;

/* Prints an indented tree (expressions fully parenthesized). For debugging and tests. */
void ast_dump(FILE *out, const Program *prog);

/* Same, but every expression is followed by ":<label>" using its resolved type. */
void ast_dump_typed(FILE *out, const Program *prog, const char *(*label)(const struct Type *));

const char *binop_text(BinOp op);

#endif
