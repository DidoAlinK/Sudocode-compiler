#include "ast.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Arena: a linked list of big chunks with bump allocation.            */
/* Chunks never move, so pointers into the arena stay valid.           */
/* ------------------------------------------------------------------ */

struct ArenaChunk {
    ArenaChunk *next;
    size_t used;
    size_t cap;
    unsigned char data[];
};

#define CHUNK_SIZE (64u * 1024u)
#define ALIGNMENT 8u

void *arena_alloc(Arena *a, size_t size) {
    size = (size + (ALIGNMENT - 1)) & ~(size_t)(ALIGNMENT - 1);
    if (size == 0) size = ALIGNMENT;

    ArenaChunk *c = a->head;
    if (c == NULL || c->cap - c->used < size) {
        size_t cap = size > CHUNK_SIZE ? size : CHUNK_SIZE;
        c = calloc(1, sizeof *c + cap);   /* calloc: memory starts zeroed */
        if (c == NULL) {
            fprintf(stderr, "out of memory\n");
            exit(1);
        }
        c->cap = cap;
        c->next = a->head;
        a->head = c;
    }

    void *p = c->data + c->used;
    c->used += size;
    return p;
}

char *arena_strndup(Arena *a, const char *s, size_t len) {
    char *copy = arena_alloc(a, len + 1);
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

void arena_free(Arena *a) {
    ArenaChunk *c = a->head;
    while (c != NULL) {
        ArenaChunk *next = c->next;
        free(c);
        c = next;
    }
    a->head = NULL;
}

/* ------------------------------------------------------------------ */
/* Dump                                                                */
/* ------------------------------------------------------------------ */

const char *binop_text(BinOp op) {
    switch (op) {
    case OP_ADD:  return "+";
    case OP_SUB:  return "-";
    case OP_MUL:  return "*";
    case OP_RDIV: return "/";
    case OP_DIV:  return "div";
    case OP_MOD:  return "mod";
    case OP_EQ:   return "=";
    case OP_NE:   return "<>";
    case OP_LT:   return "<";
    case OP_GT:   return ">";
    case OP_LE:   return "<=";
    case OP_GE:   return ">=";
    case OP_AND:  return "AND";
    case OP_OR:   return "OR";
    }
    return "?";
}

static void dump_real(FILE *out, double v) {
    char buf[64];
    snprintf(buf, sizeof buf, "%g", v);
    fputs(buf, out);
    if (!strpbrk(buf, ".en")) fputs(".0", out);   /* keep 2.0 distinguishable from 2 */
}

static const char *(*g_label)(const struct Type *) = NULL;

static void dump_expr(FILE *out, const Expr *e);

static void dump_expr_inner(FILE *out, const Expr *e) {
    switch (e->kind) {
    case E_INT:  fprintf(out, "%lld", e->as.ival); break;
    case E_REAL: dump_real(out, e->as.rval); break;
    case E_CHAR: fprintf(out, "'%c'", (char)e->as.ival); break;
    case E_VAR:  fputs(e->as.name, out); break;
    case E_INDEX:
        dump_expr(out, e->as.index.base);
        fputc('[', out);
        dump_expr(out, e->as.index.idx);
        fputc(']', out);
        break;
    case E_FIELD:
        dump_expr(out, e->as.field.base);
        fprintf(out, ".%s", e->as.field.field);
        break;
    case E_NEG:
        fputs("(-", out);
        dump_expr(out, e->as.operand);
        fputc(')', out);
        break;
    case E_BINARY:
        fputc('(', out);
        dump_expr(out, e->as.binary.lhs);
        fprintf(out, " %s ", binop_text(e->as.binary.op));
        dump_expr(out, e->as.binary.rhs);
        fputc(')', out);
        break;
    }
}

static void dump_expr(FILE *out, const Expr *e) {
    dump_expr_inner(out, e);
    if (g_label && e->type) fprintf(out, ":%s", g_label(e->type));
}

static void dump_type(FILE *out, const TypeNode *t) {
    switch (t->kind) {
    case TY_BOOLEAN:   fputs("boolean", out); break;
    case TY_INTEGER:   fputs("integer", out); break;
    case TY_CHARACTER: fputs("Character", out); break;
    case TY_REAL:      fputs("Real", out); break;
    case TY_NAMED:     fputs(t->name, out); break;
    case TY_ARRAY:
        fputs("array", out);
        for (int i = 0; i < t->ndims; i++) fprintf(out, "[%lld]", t->dims[i]);
        fputs(" of ", out);
        dump_type(out, t->elem);
        break;
    }
}

static void indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("  ", out);
}

static void dump_stmts(FILE *out, const Stmt *s, int depth);

static void dump_cond_line(FILE *out, int depth, const char *label, const Expr *cond) {
    indent(out, depth);
    fprintf(out, "%s ", label);
    dump_expr(out, cond);
    fputc('\n', out);
}

static void dump_stmt(FILE *out, const Stmt *s, int depth) {
    switch (s->kind) {
    case S_ASSIGN:
        indent(out, depth);
        fputs("Assign ", out);
        dump_expr(out, s->as.assign.target);
        fputs(" <- ", out);
        dump_expr(out, s->as.assign.value);
        fputc('\n', out);
        break;

    case S_FOR:
        indent(out, depth);
        fputs("For ", out);
        dump_expr(out, s->as.for_.var);
        fputs(" from ", out);
        dump_expr(out, s->as.for_.from);
        fputs(" to ", out);
        dump_expr(out, s->as.for_.to);
        if (s->as.for_.step) {
            fputs(" step ", out);
            dump_expr(out, s->as.for_.step);
        }
        fputc('\n', out);
        dump_stmts(out, s->as.for_.body, depth + 1);
        break;

    case S_WHILE:
        dump_cond_line(out, depth, "While", s->as.loop.cond);
        dump_stmts(out, s->as.loop.body, depth + 1);
        break;

    case S_DOWHILE:
        indent(out, depth);
        fputs("Do\n", out);
        dump_stmts(out, s->as.loop.body, depth + 1);
        dump_cond_line(out, depth, "while", s->as.loop.cond);
        break;

    case S_REPEAT:
        indent(out, depth);
        fputs("Repeat\n", out);
        dump_stmts(out, s->as.loop.body, depth + 1);
        dump_cond_line(out, depth, "until", s->as.loop.cond);
        break;

    case S_IF: {
        const IfBranch *b = s->as.if_.branches;
        dump_cond_line(out, depth, "If", b->cond);
        dump_stmts(out, b->body, depth + 1);
        for (b = b->next; b != NULL; b = b->next) {
            dump_cond_line(out, depth, "Else If", b->cond);
            dump_stmts(out, b->body, depth + 1);
        }
        if (s->as.if_.has_else) {
            indent(out, depth);
            fputs("Else\n", out);
            dump_stmts(out, s->as.if_.else_body, depth + 1);
        }
        break;
    }

    case S_SWITCH:
        dump_cond_line(out, depth, "Switch", s->as.switch_.subject);
        for (const CaseClause *c = s->as.switch_.cases; c != NULL; c = c->next) {
            dump_cond_line(out, depth + 1, "Case", c->value);
            dump_stmts(out, c->body, depth + 2);
        }
        break;

    case S_READ:
        indent(out, depth);
        fputs("Read ", out);
        for (const ExprList *l = s->as.read; l != NULL; l = l->next) {
            dump_expr(out, l->expr);
            if (l->next) fputs(", ", out);
        }
        fputc('\n', out);
        break;

    case S_WRITE:
        indent(out, depth);
        fputs("write ", out);
        for (const WriteItem *w = s->as.write; w != NULL; w = w->next) {
            if (w->text) fprintf(out, "\"%s\"", w->text);
            else dump_expr(out, w->expr);
            if (w->next) fputs(", ", out);
        }
        fputc('\n', out);
        break;
    }
}

static void dump_stmts(FILE *out, const Stmt *s, int depth) {
    for (; s != NULL; s = s->next) dump_stmt(out, s, depth);
}

static void dump_program(FILE *out, const Program *prog) {
    fprintf(out, "Program %s\n", prog->name);

    for (const Decl *d = prog->vars; d != NULL; d = d->next) {
        fprintf(out, "  Var %s : ", d->name);
        dump_type(out, d->type);
        fputc('\n', out);
    }
    for (const TypeDecl *t = prog->types; t != NULL; t = t->next) {
        fprintf(out, "  Type %s\n", t->name);
        for (const Decl *f = t->fields; f != NULL; f = f->next) {
            fprintf(out, "    Field %s : ", f->name);
            dump_type(out, f->type);
            fputc('\n', out);
        }
    }
    fputs("  Body\n", out);
    dump_stmts(out, prog->body, 2);
}

void ast_dump(FILE *out, const Program *prog) {
    g_label = NULL;
    dump_program(out, prog);
}

void ast_dump_typed(FILE *out, const Program *prog, const char *(*label)(const struct Type *)) {
    g_label = label;
    dump_program(out, prog);
    g_label = NULL;
}
