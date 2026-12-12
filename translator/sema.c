#include "sema.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Type singletons and helpers                                         */
/* ------------------------------------------------------------------ */

Type ty_error     = { .tag = TYK_ERROR };
Type ty_boolean   = { .tag = TYK_BOOLEAN };
Type ty_integer   = { .tag = TYK_INTEGER };
Type ty_character = { .tag = TYK_CHARACTER };
Type ty_real      = { .tag = TYK_REAL };

bool type_is_numeric(const Type *t) {
    return t->tag == TYK_INTEGER || t->tag == TYK_REAL;
}

bool type_is_scalar(const Type *t) {
    return type_is_numeric(t) || t->tag == TYK_BOOLEAN || t->tag == TYK_CHARACTER;
}

void type_str(const Type *t, char *buf, size_t n) {
    switch (t->tag) {
    case TYK_ERROR:     snprintf(buf, n, "<error>"); break;
    case TYK_BOOLEAN:   snprintf(buf, n, "boolean"); break;
    case TYK_INTEGER:   snprintf(buf, n, "integer"); break;
    case TYK_CHARACTER: snprintf(buf, n, "Character"); break;
    case TYK_REAL:      snprintf(buf, n, "Real"); break;
    case TYK_RECORD:    snprintf(buf, n, "%s", t->name); break;
    case TYK_ARRAY: {
        size_t off = (size_t)snprintf(buf, n, "array");
        for (int i = 0; i < t->ndims && off < n; i++) {
            off += (size_t)snprintf(buf + off, n - off, "[%lld]", t->dims[i]);
        }
        if (off < n) off += (size_t)snprintf(buf + off, n - off, " of ");
        if (off < n) type_str(t->elem, buf + off, n - off);
        break;
    }
    }
}

const char *type_label(const Type *t) {
    static char buf[128];
    type_str(t, buf, sizeof buf);
    return buf;
}

/* ------------------------------------------------------------------ */
/* Analyzer state and symbol table (one flat scope: hash with chaining) */
/* ------------------------------------------------------------------ */

#define NBUCKETS 64

typedef enum { SYM_VAR, SYM_TYPE } SymKind;

typedef struct Sym {
    const char *name;
    SymKind kind;
    Type *type;
    int line, col;
    struct Sym *next;
} Sym;

typedef struct {
    Arena *arena;
    const char *filename;
    int errors;
    Sym *buckets[NBUCKETS];
} Sema;

static unsigned hash_name(const char *s) {
    unsigned h = 5381;
    while (*s) h = h * 33u + (unsigned char)*s++;
    return h % NBUCKETS;
}

static Sym *lookup(Sema *S, const char *name) {
    for (Sym *s = S->buckets[hash_name(name)]; s != NULL; s = s->next) {
        if (strcmp(s->name, name) == 0) return s;
    }
    return NULL;
}

static void error_at(Sema *S, int line, int col, const char *fmt, ...) {
    va_list args;
    fprintf(stderr, "%s:%d:%d: semantic error: ", S->filename, line, col);
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    S->errors++;
}

/* Names that would produce broken C (C keywords, and identifiers the generated
 * program itself relies on). */
static const char *const C_RESERVED[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do",
    "double", "else", "enum", "extern", "float", "for", "goto", "if", "inline",
    "int", "long", "register", "restrict", "return", "short", "signed",
    "sizeof", "static", "struct", "switch", "typedef", "union", "unsigned",
    "void", "volatile", "while", "_Bool", "bool", "true", "false",
    "main", "printf", "scanf", "NULL", "EOF"
};

static void check_reserved(Sema *S, const char *name, int line, int col) {
    size_t n = sizeof C_RESERVED / sizeof C_RESERVED[0];
    for (size_t i = 0; i < n; i++) {
        if (strcmp(name, C_RESERVED[i]) == 0) {
            error_at(S, line, col, "'%s' is reserved in the generated C code and cannot be used as a name", name);
            return;
        }
    }
}

/* Variables and record types share one namespace (as they do in C). */
static void declare(Sema *S, const char *name, SymKind kind, Type *type, int line, int col) {
    Sym *prev = lookup(S, name);
    if (prev != NULL) {
        error_at(S, line, col, "'%s' is already declared at line %d", name, prev->line);
        return;
    }
    Sym *s = arena_alloc(S->arena, sizeof *s);
    s->name = name;
    s->kind = kind;
    s->type = type;
    s->line = line;
    s->col = col;
    unsigned h = hash_name(name);
    s->next = S->buckets[h];
    S->buckets[h] = s;
}

/* ------------------------------------------------------------------ */
/* Pass A: resolve declared types                                      */
/* ------------------------------------------------------------------ */

static Type *resolve_type(Sema *S, const TypeNode *tn) {
    switch (tn->kind) {
    case TY_BOOLEAN:   return &ty_boolean;
    case TY_INTEGER:   return &ty_integer;
    case TY_CHARACTER: return &ty_character;
    case TY_REAL:      return &ty_real;

    case TY_NAMED: {
        Sym *s = lookup(S, tn->name);
        if (s == NULL) {
            error_at(S, tn->line, tn->col, "unknown type '%s'", tn->name);
            return &ty_error;
        }
        if (s->kind != SYM_TYPE) {
            error_at(S, tn->line, tn->col, "'%s' is a variable, not a type", tn->name);
            return &ty_error;
        }
        return s->type;
    }

    case TY_ARRAY: {
        Type *elem = resolve_type(S, tn->elem);
        bool bad = false;
        for (int i = 0; i < tn->ndims; i++) {
            if (tn->dims[i] < 1) {
                error_at(S, tn->line, tn->col, "array dimension must be at least 1 (got %lld)", tn->dims[i]);
                bad = true;
            }
        }
        if (bad || elem->tag == TYK_ERROR) return &ty_error;

        if (elem->tag == TYK_ARRAY && tn->ndims + elem->ndims > MAX_ARRAY_DIMS) {
            error_at(S, tn->line, tn->col, "array has too many dimensions (maximum %d)", MAX_ARRAY_DIMS);
            return &ty_error;
        }

        Type *t = arena_alloc(S->arena, sizeof *t);
        t->tag = TYK_ARRAY;
        if (elem->tag == TYK_ARRAY) {
            /* array of 2*3 array of 5 T  ->  one array with dims [2][3][5] */
            int n = tn->ndims + elem->ndims;
            long long *dims = arena_alloc(S->arena, (size_t)n * sizeof *dims);
            memcpy(dims, tn->dims, (size_t)tn->ndims * sizeof *dims);
            memcpy(dims + tn->ndims, elem->dims, (size_t)elem->ndims * sizeof *dims);
            t->ndims = n;
            t->dims = dims;
            t->elem = elem->elem;
        } else {
            t->ndims = tn->ndims;
            t->dims = tn->dims;
            t->elem = elem;
        }
        return t;
    }
    }
    return &ty_error;
}

/* The record a type directly embeds, if any (the type itself or an array's element). */
static Type *record_dependency(Type *t) {
    if (t->tag == TYK_RECORD) return t;
    if (t->tag == TYK_ARRAY && t->elem->tag == TYK_RECORD) return t->elem;
    return NULL;
}

/* Depth-first: complete the records a record contains before the record itself,
 * and append finished records to the output list. This both detects containment
 * cycles and produces the order in which C needs the struct definitions. */
static void complete_record(Sema *S, Type *rec, TypeDecl ***out_tail) {
    if (rec->build_state == 2) return;
    rec->build_state = 1;

    TypeDecl *td = rec->decl;
    RecordField **ftail = &rec->fields;

    for (Decl *f = td->fields; f != NULL; f = f->next) {
        for (RecordField *prev = rec->fields; prev != NULL; prev = prev->next) {
            if (strcmp(prev->name, f->name) == 0) {
                error_at(S, f->line, f->col, "duplicate field '%s' in record '%s'", f->name, rec->name);
                break;
            }
        }
        check_reserved(S, f->name, f->line, f->col);

        Type *ft = resolve_type(S, f->type);
        Type *dep = record_dependency(ft);
        if (dep != NULL) {
            if (dep->build_state == 1) {
                error_at(S, f->line, f->col,
                         "record '%s' cannot contain itself (field '%s' has type '%s')",
                         rec->name, f->name, dep->name);
                ft = &ty_error;
            } else {
                complete_record(S, dep, out_tail);
            }
        }

        f->resolved = ft;
        RecordField *rf = arena_alloc(S->arena, sizeof *rf);
        rf->name = f->name;
        rf->type = ft;
        *ftail = rf;
        ftail = &rf->next;
    }

    rec->build_state = 2;
    td->next = NULL;
    **out_tail = td;
    *out_tail = &td->next;
}

static void resolve_declarations(Sema *S, Program *prog) {
    /* A1: register every record type name first, so a variable (or another
     *     record) may use a record declared later in the file. */
    int ntypes = 0;
    for (TypeDecl *td = prog->types; td != NULL; td = td->next) ntypes++;

    TypeDecl **all = arena_alloc(S->arena, (size_t)(ntypes + 1) * sizeof *all);
    int i = 0;
    for (TypeDecl *td = prog->types; td != NULL; td = td->next) {
        Type *rt = arena_alloc(S->arena, sizeof *rt);
        rt->tag = TYK_RECORD;
        rt->name = td->name;
        rt->decl = td;
        td->resolved = rt;
        check_reserved(S, td->name, td->line, td->col);
        declare(S, td->name, SYM_TYPE, rt, td->line, td->col);
        all[i++] = td;
    }

    /* A2: resolve fields, in dependency order. We iterate over a saved array
     *     because completing a record relinks the list. */
    TypeDecl *ordered = NULL;
    TypeDecl **tail = &ordered;
    for (i = 0; i < ntypes; i++) complete_record(S, all[i]->resolved, &tail);
    *tail = NULL;
    prog->types = ordered;

    /* A3: variables. */
    for (Decl *d = prog->vars; d != NULL; d = d->next) {
        d->resolved = resolve_type(S, d->type);
        check_reserved(S, d->name, d->line, d->col);
        declare(S, d->name, SYM_VAR, d->resolved, d->line, d->col);
    }
}

/* ------------------------------------------------------------------ */
/* Pass B: expressions (types are computed bottom-up)                  */
/* ------------------------------------------------------------------ */

static Type *set_type(Expr *e, Type *t) {
    e->type = t;
    return t;
}

static bool const_int(const Expr *e, long long *out) {
    if (e->kind == E_INT) { *out = e->as.ival; return true; }
    if (e->kind == E_NEG && e->as.operand->kind == E_INT) { *out = -e->as.operand->as.ival; return true; }
    return false;
}

static bool is_literal_zero(const Expr *e) {
    long long v;
    if (const_int(e, &v)) return v == 0;
    return e->kind == E_REAL && e->as.rval == 0.0;
}

/* The type left after applying one [index] to an array. */
static Type *array_slice(Sema *S, const Type *arr) {
    if (arr->ndims == 1) return arr->elem;
    Type *t = arena_alloc(S->arena, sizeof *t);
    t->tag = TYK_ARRAY;
    t->ndims = arr->ndims - 1;
    t->dims = arr->dims + 1;
    t->elem = arr->elem;
    return t;
}

static bool result_is_boolean(BinOp op) {
    switch (op) {
    case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
    case OP_AND: case OP_OR:
        return true;
    default:
        return false;
    }
}

static Type *check_expr(Sema *S, Expr *e);

static Type *check_binary(Sema *S, Expr *e) {
    BinOp op = e->as.binary.op;
    Expr *lhs = e->as.binary.lhs;
    Expr *rhs = e->as.binary.rhs;
    Type *l = check_expr(S, lhs);
    Type *r = check_expr(S, rhs);

    /* An operand already failed: stay quiet. A bad comparison still yields boolean
     * so the surrounding condition does not report a second error. */
    if (l->tag == TYK_ERROR || r->tag == TYK_ERROR) {
        return set_type(e, result_is_boolean(op) ? &ty_boolean : &ty_error);
    }

    char ls[128], rs[128];
    type_str(l, ls, sizeof ls);
    type_str(r, rs, sizeof rs);

    switch (op) {
    case OP_ADD: case OP_SUB: case OP_MUL:
        if (!type_is_numeric(l) || !type_is_numeric(r)) {
            error_at(S, e->line, e->col, "operator '%s' needs numeric operands, got %s and %s",
                     binop_text(op), ls, rs);
            return set_type(e, &ty_error);
        }
        return set_type(e, (l->tag == TYK_REAL || r->tag == TYK_REAL) ? &ty_real : &ty_integer);

    case OP_RDIV:
        if (!type_is_numeric(l) || !type_is_numeric(r)) {
            error_at(S, e->line, e->col, "operator '/' needs numeric operands, got %s and %s", ls, rs);
            return set_type(e, &ty_error);
        }
        if (is_literal_zero(rhs)) error_at(S, rhs->line, rhs->col, "division by zero");
        return set_type(e, &ty_real);   /* '/' is always real division; 'div' is the integer one */

    case OP_DIV: case OP_MOD:
        if (l->tag != TYK_INTEGER || r->tag != TYK_INTEGER) {
            error_at(S, e->line, e->col, "operator '%s' needs integer operands, got %s and %s",
                     binop_text(op), ls, rs);
            return set_type(e, &ty_error);
        }
        if (is_literal_zero(rhs)) error_at(S, rhs->line, rhs->col, "division by zero");
        return set_type(e, &ty_integer);

    case OP_EQ: case OP_NE:
        if ((type_is_numeric(l) && type_is_numeric(r)) ||
            (l == r && (l->tag == TYK_CHARACTER || l->tag == TYK_BOOLEAN))) {
            return set_type(e, &ty_boolean);
        }
        error_at(S, e->line, e->col, "cannot compare %s with %s using '%s'", ls, rs, binop_text(op));
        return set_type(e, &ty_boolean);

    case OP_LT: case OP_GT: case OP_LE: case OP_GE:
        if ((type_is_numeric(l) && type_is_numeric(r)) ||
            (l->tag == TYK_CHARACTER && r->tag == TYK_CHARACTER)) {
            return set_type(e, &ty_boolean);
        }
        error_at(S, e->line, e->col, "cannot order %s and %s using '%s' (numbers or Characters only)",
                 ls, rs, binop_text(op));
        return set_type(e, &ty_boolean);

    case OP_AND: case OP_OR:
        if (l->tag != TYK_BOOLEAN || r->tag != TYK_BOOLEAN) {
            error_at(S, e->line, e->col, "operator '%s' needs boolean operands, got %s and %s",
                     binop_text(op), ls, rs);
        }
        return set_type(e, &ty_boolean);
    }
    return set_type(e, &ty_error);
}

static Type *check_expr(Sema *S, Expr *e) {
    char buf[128];

    switch (e->kind) {
    case E_INT:  return set_type(e, &ty_integer);
    case E_REAL: return set_type(e, &ty_real);
    case E_CHAR: return set_type(e, &ty_character);

    case E_VAR: {
        Sym *s = lookup(S, e->as.name);
        if (s == NULL) {
            error_at(S, e->line, e->col, "undeclared variable '%s'", e->as.name);
            return set_type(e, &ty_error);
        }
        if (s->kind != SYM_VAR) {
            error_at(S, e->line, e->col, "'%s' is a type, not a variable", e->as.name);
            return set_type(e, &ty_error);
        }
        return set_type(e, s->type);
    }

    case E_INDEX: {
        Type *bt = check_expr(S, e->as.index.base);
        Expr *idx = e->as.index.idx;
        Type *it = check_expr(S, idx);

        if (it->tag != TYK_ERROR && it->tag != TYK_INTEGER) {
            type_str(it, buf, sizeof buf);
            error_at(S, idx->line, idx->col, "array index must be integer, got %s", buf);
        }
        if (bt->tag == TYK_ERROR) return set_type(e, &ty_error);
        if (bt->tag != TYK_ARRAY) {
            type_str(bt, buf, sizeof buf);
            error_at(S, e->line, e->col, "cannot index a value of type %s (too many indices?)", buf);
            return set_type(e, &ty_error);
        }
        long long v;
        if (const_int(idx, &v) && (v < 0 || v >= bt->dims[0])) {
            error_at(S, idx->line, idx->col, "index %lld is out of range (valid: 0..%lld)", v, bt->dims[0] - 1);
        }
        return set_type(e, array_slice(S, bt));
    }

    case E_FIELD: {
        Type *bt = check_expr(S, e->as.field.base);
        if (bt->tag == TYK_ERROR) return set_type(e, &ty_error);
        if (bt->tag != TYK_RECORD) {
            type_str(bt, buf, sizeof buf);
            error_at(S, e->line, e->col, "cannot access field '%s' of a value of type %s",
                     e->as.field.field, buf);
            return set_type(e, &ty_error);
        }
        for (RecordField *f = bt->fields; f != NULL; f = f->next) {
            if (strcmp(f->name, e->as.field.field) == 0) return set_type(e, f->type);
        }
        error_at(S, e->line, e->col, "record '%s' has no field '%s'", bt->name, e->as.field.field);
        return set_type(e, &ty_error);
    }

    case E_NEG: {
        Type *t = check_expr(S, e->as.operand);
        if (t->tag == TYK_ERROR) return set_type(e, &ty_error);
        if (!type_is_numeric(t)) {
            type_str(t, buf, sizeof buf);
            error_at(S, e->line, e->col, "unary '-' needs a numeric operand, got %s", buf);
            return set_type(e, &ty_error);
        }
        return set_type(e, t);
    }

    case E_BINARY:
        return check_binary(S, e);
    }
    return set_type(e, &ty_error);
}

/* ------------------------------------------------------------------ */
/* Pass B: statements                                                  */
/* ------------------------------------------------------------------ */

static void check_stmts(Sema *S, Stmt *s);

static void check_condition(Sema *S, Expr *cond, const char *what) {
    Type *t = check_expr(S, cond);
    if (t->tag != TYK_ERROR && t->tag != TYK_BOOLEAN) {
        char buf[128];
        type_str(t, buf, sizeof buf);
        error_at(S, cond->line, cond->col, "%s condition must be boolean, got %s", what, buf);
    }
}

static void check_integer(Sema *S, Expr *e, const char *what) {
    Type *t = check_expr(S, e);
    if (t->tag != TYK_ERROR && t->tag != TYK_INTEGER) {
        char buf[128];
        type_str(t, buf, sizeof buf);
        error_at(S, e->line, e->col, "%s must be integer, got %s", what, buf);
    }
}

static void check_assign(Sema *S, Stmt *s) {
    Type *tt = check_expr(S, s->as.assign.target);
    Type *vt = check_expr(S, s->as.assign.value);
    if (tt->tag == TYK_ERROR || vt->tag == TYK_ERROR) return;

    char ts[128], vs[128];
    type_str(tt, ts, sizeof ts);
    type_str(vt, vs, sizeof vs);

    if (!type_is_scalar(tt)) {
        error_at(S, s->line, s->col,
                 "cannot assign to a whole %s (%s); assign its elements or fields one by one",
                 tt->tag == TYK_ARRAY ? "array" : "record", ts);
        return;
    }
    if (tt == vt || (tt->tag == TYK_REAL && vt->tag == TYK_INTEGER)) return;

    if (tt->tag == TYK_INTEGER && vt->tag == TYK_REAL) {
        error_at(S, s->line, s->col, "cannot assign Real to integer (it would lose the fraction)");
    } else {
        error_at(S, s->line, s->col, "cannot assign %s to a variable of type %s", vs, ts);
    }
}

static void check_for(Sema *S, Stmt *s) {
    Expr *var = s->as.for_.var;
    check_integer(S, var, "For counter");
    check_integer(S, s->as.for_.from, "For start value");
    check_integer(S, s->as.for_.to, "For end value");
    if (s->as.for_.step != NULL) {
        check_integer(S, s->as.for_.step, "For step");
        if (is_literal_zero(s->as.for_.step)) {
            error_at(S, s->as.for_.step->line, s->as.for_.step->col,
                     "For step cannot be 0 (the loop would never end)");
        }
    }
    check_stmts(S, s->as.for_.body);
}

static void check_switch(Sema *S, Stmt *s) {
    Type *st = check_expr(S, s->as.switch_.subject);
    bool usable = st->tag == TYK_INTEGER || st->tag == TYK_CHARACTER;
    if (!usable && st->tag != TYK_ERROR) {
        char buf[128];
        type_str(st, buf, sizeof buf);
        error_at(S, s->as.switch_.subject->line, s->as.switch_.subject->col,
                 "Switch needs an integer or Character expression, got %s", buf);
    }

    for (CaseClause *c = s->as.switch_.cases; c != NULL; c = c->next) {
        Type *ct = check_expr(S, c->value);
        if (usable && ct != st) {
            char cs[128], ss[128];
            type_str(ct, cs, sizeof cs);
            type_str(st, ss, sizeof ss);
            error_at(S, c->line, c->col, "case value of type %s does not match the Switch type %s", cs, ss);
        } else if (usable) {
            for (CaseClause *p = s->as.switch_.cases; p != c; p = p->next) {
                if (p->value->type == ct && p->value->as.ival == c->value->as.ival) {
                    error_at(S, c->line, c->col, "duplicate case value (first used at line %d)", p->line);
                    break;
                }
            }
        }
        check_stmts(S, c->body);
    }
}

static void check_read(Sema *S, Stmt *s) {
    for (ExprList *l = s->as.read; l != NULL; l = l->next) {
        Type *t = check_expr(S, l->expr);
        if (t->tag == TYK_ERROR) continue;
        if (t->tag != TYK_INTEGER && t->tag != TYK_REAL && t->tag != TYK_CHARACTER) {
            char buf[128];
            type_str(t, buf, sizeof buf);
            error_at(S, l->expr->line, l->expr->col,
                     "cannot Read into a value of type %s (only integer, Real and Character)", buf);
        }
    }
}

static void check_write(Sema *S, Stmt *s) {
    for (WriteItem *w = s->as.write; w != NULL; w = w->next) {
        if (w->text != NULL) continue;
        Type *t = check_expr(S, w->expr);
        if (t->tag == TYK_ERROR) continue;
        if (t->tag != TYK_INTEGER && t->tag != TYK_REAL && t->tag != TYK_CHARACTER) {
            char buf[128];
            type_str(t, buf, sizeof buf);
            error_at(S, w->expr->line, w->expr->col,
                     "cannot write a value of type %s (only integer, Real, Character and string literals)", buf);
        }
    }
}

static void check_stmt(Sema *S, Stmt *s) {
    switch (s->kind) {
    case S_ASSIGN:  check_assign(S, s); break;
    case S_FOR:     check_for(S, s); break;

    case S_WHILE:
        check_condition(S, s->as.loop.cond, "While");
        check_stmts(S, s->as.loop.body);
        break;
    case S_DOWHILE:
        check_stmts(S, s->as.loop.body);
        check_condition(S, s->as.loop.cond, "Do-While");
        break;
    case S_REPEAT:
        check_stmts(S, s->as.loop.body);
        check_condition(S, s->as.loop.cond, "Until");
        break;

    case S_IF:
        for (IfBranch *b = s->as.if_.branches; b != NULL; b = b->next) {
            check_condition(S, b->cond, "If");
            check_stmts(S, b->body);
        }
        if (s->as.if_.has_else) check_stmts(S, s->as.if_.else_body);
        break;

    case S_SWITCH: check_switch(S, s); break;
    case S_READ:   check_read(S, s); break;
    case S_WRITE:  check_write(S, s); break;
    }
}

static void check_stmts(Sema *S, Stmt *s) {
    for (; s != NULL; s = s->next) check_stmt(S, s);
}

/* ------------------------------------------------------------------ */
/* Entry point                                                         */
/* ------------------------------------------------------------------ */

bool sema_check(Program *prog, const char *filename, Arena *arena) {
    Sema S = { .arena = arena, .filename = filename };
    resolve_declarations(&S, prog);
    check_stmts(&S, prog->body);
    return S.errors == 0;
}
