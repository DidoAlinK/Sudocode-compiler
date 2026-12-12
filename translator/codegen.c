#include "codegen.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "sema.h"

#define INDENT_WIDTH 4

/* printf conversion used by write() for Real values. */
#define REAL_WRITE_FORMAT "%g"

typedef struct {
    FILE *out;
    int depth;
} Gen;

static void indent(Gen *g) {
    for (int i = 0; i < g->depth * INDENT_WIDTH; i++) fputc(' ', g->out);
}

/* ------------------------------------------------------------------ */
/* Literals                                                            */
/* ------------------------------------------------------------------ */

/* Writes bytes so they are valid inside a C string/char literal. `quote` is the
 * delimiter that must be escaped; `percent` doubles '%' for printf formats. */
static void put_escaped(FILE *out, const char *s, size_t len, char quote, bool percent) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\\')                 fputs("\\\\", out);
        else if (c == (unsigned char)quote) { fputc('\\', out); fputc(c, out); }
        else if (c == '%' && percent)  fputs("%%", out);
        else if (c >= 0x80 || isprint(c)) fputc(c, out);   /* UTF-8 bytes pass through */
        else if (c == '\t')            fputs("\\t", out);
        else if (c == '\r')            fputs("\\r", out);
        else if (c == '\n')            fputs("\\n", out);
        else                           fprintf(out, "\\%03o", c);
    }
}

static void emit_char_literal(Gen *g, long long code) {
    char c = (char)code;
    fputc('\'', g->out);
    put_escaped(g->out, &c, 1, '\'', false);
    fputc('\'', g->out);
}

/* Shortest decimal text that reads back as exactly the same double. */
static void emit_real(Gen *g, double v) {
    char buf[40];
    for (int prec = 15; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*g", prec, v);
        if (strtod(buf, NULL) == v) break;
    }
    fputs(buf, g->out);
    if (!strpbrk(buf, ".en")) fputs(".0", g->out);   /* keep it a double literal */
}

/* ------------------------------------------------------------------ */
/* Expressions                                                         */
/* ------------------------------------------------------------------ */

/* C precedence levels (higher binds tighter). */
enum {
    PREC_NONE = 0, PREC_OR = 1, PREC_AND = 2, PREC_EQ = 3, PREC_REL = 4,
    PREC_ADD = 5, PREC_MUL = 6, PREC_UNARY = 7, PREC_POSTFIX = 8
};

static int binop_prec(BinOp op) {
    switch (op) {
    case OP_OR:  return PREC_OR;
    case OP_AND: return PREC_AND;
    case OP_EQ: case OP_NE: return PREC_EQ;
    case OP_LT: case OP_GT: case OP_LE: case OP_GE: return PREC_REL;
    case OP_ADD: case OP_SUB: return PREC_ADD;
    default: return PREC_MUL;
    }
}

static const char *c_binop(BinOp op) {
    switch (op) {
    case OP_ADD: return "+";
    case OP_SUB: return "-";
    case OP_MUL: return "*";
    case OP_RDIV: case OP_DIV: return "/";
    case OP_MOD: return "%";
    case OP_EQ:  return "==";
    case OP_NE:  return "!=";
    case OP_LT:  return "<";
    case OP_GT:  return ">";
    case OP_LE:  return "<=";
    case OP_GE:  return ">=";
    case OP_AND: return "&&";
    case OP_OR:  return "||";
    }
    return "?";
}

static bool is_comparison(const Expr *e) {
    if (e->kind != E_BINARY) return false;
    switch (e->as.binary.op) {
    case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE: return true;
    default: return false;
    }
}

static bool is_binop(const Expr *e, BinOp op) {
    return e->kind == E_BINARY && e->as.binary.op == op;
}

static bool const_int(const Expr *e, long long *out) {
    if (e->kind == E_INT) { *out = e->as.ival; return true; }
    if (e->kind == E_NEG && e->as.operand->kind == E_INT) { *out = -e->as.operand->as.ival; return true; }
    return false;
}

static void emit_expr(Gen *g, const Expr *e, int min_prec);

/* Emits a binary operand. Parentheses are added when the child binds looser than
 * the context needs, and also (force) where C compilers warn about mixing
 * operators without them (&& inside ||, a comparison inside a comparison). */
static void emit_operand(Gen *g, const Expr *child, int min_prec, bool force) {
    if (force) {
        fputc('(', g->out);
        emit_expr(g, child, PREC_NONE);
        fputc(')', g->out);
    } else {
        emit_expr(g, child, min_prec);
    }
}

static void emit_binary(Gen *g, const Expr *e, int min_prec) {
    BinOp op = e->as.binary.op;
    const Expr *l = e->as.binary.lhs;
    const Expr *r = e->as.binary.rhs;
    int prec = binop_prec(op);
    bool wrap = prec < min_prec;

    if (wrap) fputc('(', g->out);

    if (op == OP_RDIV && l->type->tag == TYK_INTEGER && r->type->tag == TYK_INTEGER) {
        /* integer / integer must be a real division in the pseudocode */
        fputs("(double)", g->out);
        emit_expr(g, l, PREC_UNARY);
        fputs(" / ", g->out);
        emit_expr(g, r, prec + 1);
    } else {
        bool force_l = false, force_r = false;
        if (op == OP_OR) {
            force_l = is_binop(l, OP_AND);
            force_r = is_binop(r, OP_AND);
        } else if (is_comparison(e)) {
            force_l = is_comparison(l);
            force_r = is_comparison(r);
        }
        emit_operand(g, l, prec, force_l);
        fprintf(g->out, " %s ", c_binop(op));
        emit_operand(g, r, prec + 1, force_r);
    }

    if (wrap) fputc(')', g->out);
}

static void emit_expr(Gen *g, const Expr *e, int min_prec) {
    switch (e->kind) {
    case E_INT:  fprintf(g->out, "%lld", e->as.ival); break;
    case E_REAL: emit_real(g, e->as.rval); break;
    case E_CHAR: emit_char_literal(g, e->as.ival); break;
    case E_VAR:  fputs(e->as.name, g->out); break;

    case E_INDEX:
        emit_expr(g, e->as.index.base, PREC_POSTFIX);
        fputc('[', g->out);
        emit_expr(g, e->as.index.idx, PREC_NONE);
        fputc(']', g->out);
        break;

    case E_FIELD:
        emit_expr(g, e->as.field.base, PREC_POSTFIX);
        fprintf(g->out, ".%s", e->as.field.field);
        break;

    case E_NEG: {
        bool wrap = PREC_UNARY < min_prec;
        if (wrap) fputc('(', g->out);
        fputc('-', g->out);
        /* "- -x" must not become the decrement operator "--x" */
        emit_expr(g, e->as.operand, e->as.operand->kind == E_NEG ? PREC_POSTFIX : PREC_UNARY);
        if (wrap) fputc(')', g->out);
        break;
    }

    case E_BINARY:
        emit_binary(g, e, min_prec);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Types and declarations                                              */
/* ------------------------------------------------------------------ */

static const char *c_base_name(const Type *t) {
    switch (t->tag) {
    case TYK_BOOLEAN:   return "bool";
    case TYK_INTEGER:   return "int";
    case TYK_CHARACTER: return "char";
    case TYK_REAL:      return "double";
    case TYK_RECORD:    return t->name;
    default:            return "int";   /* not reachable after a successful sema_check */
    }
}

/* "int x", "double grid[3][4]", "Point p" */
static void emit_declarator(Gen *g, const Type *t, const char *name) {
    if (t->tag == TYK_ARRAY) {
        fprintf(g->out, "%s %s", c_base_name(t->elem), name);
        for (int i = 0; i < t->ndims; i++) fprintf(g->out, "[%lld]", t->dims[i]);
    } else {
        fprintf(g->out, "%s %s", c_base_name(t), name);
    }
}

static void emit_record(Gen *g, const TypeDecl *td) {
    fputs("typedef struct {\n", g->out);
    g->depth++;
    for (const Decl *f = td->fields; f != NULL; f = f->next) {
        indent(g);
        emit_declarator(g, f->resolved, f->name);
        fputs(";\n", g->out);
    }
    g->depth--;
    fprintf(g->out, "} %s;\n\n", td->name);
}

/* ------------------------------------------------------------------ */
/* Statements                                                          */
/* ------------------------------------------------------------------ */

static void emit_stmts(Gen *g, const Stmt *s);

static void emit_block(Gen *g, const Stmt *body) {
    g->depth++;
    emit_stmts(g, body);
    g->depth--;
}

/* !(cond), without extra parentheses around a plain boolean value */
static void emit_negated(Gen *g, const Expr *c) {
    if (c->kind == E_VAR || c->kind == E_INDEX || c->kind == E_FIELD) {
        fputc('!', g->out);
        emit_expr(g, c, PREC_POSTFIX);
    } else {
        fputs("!(", g->out);
        emit_expr(g, c, PREC_NONE);
        fputc(')', g->out);
    }
}

static void emit_for(Gen *g, const Stmt *s) {
    const Expr *var = s->as.for_.var;
    const Expr *from = s->as.for_.from;
    const Expr *to = s->as.for_.to;
    const Expr *step = s->as.for_.step;

    long long k = 1;
    bool literal_step = step == NULL || const_int(step, &k);

    indent(g);
    fputs("for (", g->out);
    emit_expr(g, var, PREC_NONE);
    fputs(" = ", g->out);
    emit_expr(g, from, PREC_NONE);
    fputs("; ", g->out);

    if (literal_step) {
        /* direction is known now: pick the comparison at translation time */
        emit_expr(g, var, PREC_NONE);
        fputs(k > 0 ? " <= " : " >= ", g->out);
        emit_expr(g, to, PREC_ADD);
        fputs("; ", g->out);

        emit_expr(g, var, PREC_NONE);
        if (k == 1)       fputs("++", g->out);
        else if (k == -1) fputs("--", g->out);
        else if (k > 0)   fprintf(g->out, " += %lld", k);
        else              fprintf(g->out, " -= %lld", -k);
    } else {
        /* direction depends on a run-time value */
        emit_expr(g, step, PREC_REL);
        fputs(" > 0 ? ", g->out);
        emit_expr(g, var, PREC_NONE);
        fputs(" <= ", g->out);
        emit_expr(g, to, PREC_ADD);
        fputs(" : ", g->out);
        emit_expr(g, var, PREC_NONE);
        fputs(" >= ", g->out);
        emit_expr(g, to, PREC_ADD);
        fputs("; ", g->out);

        emit_expr(g, var, PREC_NONE);
        fputs(" += ", g->out);
        emit_expr(g, step, PREC_NONE);
    }
    fputs(") {\n", g->out);
    emit_block(g, s->as.for_.body);
    indent(g);
    fputs("}\n", g->out);
}

static void emit_if(Gen *g, const Stmt *s) {
    const IfBranch *b = s->as.if_.branches;

    indent(g);
    fputs("if (", g->out);
    emit_expr(g, b->cond, PREC_NONE);
    fputs(") {\n", g->out);
    emit_block(g, b->body);

    for (b = b->next; b != NULL; b = b->next) {
        indent(g);
        fputs("} else if (", g->out);
        emit_expr(g, b->cond, PREC_NONE);
        fputs(") {\n", g->out);
        emit_block(g, b->body);
    }
    if (s->as.if_.has_else) {
        indent(g);
        fputs("} else {\n", g->out);
        emit_block(g, s->as.if_.else_body);
    }
    indent(g);
    fputs("}\n", g->out);
}

static void emit_switch(Gen *g, const Stmt *s) {
    indent(g);
    fputs("switch (", g->out);
    emit_expr(g, s->as.switch_.subject, PREC_NONE);
    fputs(") {\n", g->out);

    g->depth++;
    for (const CaseClause *c = s->as.switch_.cases; c != NULL; c = c->next) {
        indent(g);
        fputs("case ", g->out);
        emit_expr(g, c->value, PREC_NONE);
        fputs(":\n", g->out);
        emit_block(g, c->body);
        g->depth++;
        indent(g);
        fputs("break;\n", g->out);   /* the pseudocode has no fall-through */
        g->depth--;
    }
    g->depth--;

    indent(g);
    fputs("}\n", g->out);
}

static void emit_read(Gen *g, const Stmt *s) {
    for (const ExprList *l = s->as.read; l != NULL; l = l->next) {
        const char *fmt = "%d";
        if (l->expr->type->tag == TYK_REAL)           fmt = "%lf";
        else if (l->expr->type->tag == TYK_CHARACTER) fmt = " %c";   /* leading space skips whitespace */

        indent(g);
        fprintf(g->out, "scanf(\"%s\", &", fmt);
        emit_expr(g, l->expr, PREC_POSTFIX);
        fputs(");\n", g->out);
    }
}

/* write(a, "text", b)  ->  printf("%d text %g\n", a, b);  (items separated by a space) */
static void emit_write(Gen *g, const Stmt *s) {
    indent(g);
    fputs("printf(\"", g->out);

    for (const WriteItem *w = s->as.write; w != NULL; w = w->next) {
        if (w->text != NULL) {
            put_escaped(g->out, w->text, strlen(w->text), '"', true);
        } else {
            switch (w->expr->type->tag) {
            case TYK_REAL:      fputs(REAL_WRITE_FORMAT, g->out); break;
            case TYK_CHARACTER: fputs("%c", g->out); break;
            default:            fputs("%d", g->out); break;
            }
        }
        if (w->next != NULL) fputc(' ', g->out);
    }
    fputs("\\n\"", g->out);

    for (const WriteItem *w = s->as.write; w != NULL; w = w->next) {
        if (w->text != NULL) continue;
        fputs(", ", g->out);
        emit_expr(g, w->expr, PREC_NONE);
    }
    fputs(");\n", g->out);
}

static void emit_stmt(Gen *g, const Stmt *s) {
    switch (s->kind) {
    case S_ASSIGN:
        indent(g);
        emit_expr(g, s->as.assign.target, PREC_NONE);
        fputs(" = ", g->out);
        emit_expr(g, s->as.assign.value, PREC_NONE);
        fputs(";\n", g->out);
        break;

    case S_FOR:
        emit_for(g, s);
        break;

    case S_WHILE:
        indent(g);
        fputs("while (", g->out);
        emit_expr(g, s->as.loop.cond, PREC_NONE);
        fputs(") {\n", g->out);
        emit_block(g, s->as.loop.body);
        indent(g);
        fputs("}\n", g->out);
        break;

    case S_DOWHILE:
        indent(g);
        fputs("do {\n", g->out);
        emit_block(g, s->as.loop.body);
        indent(g);
        fputs("} while (", g->out);
        emit_expr(g, s->as.loop.cond, PREC_NONE);
        fputs(");\n", g->out);
        break;

    case S_REPEAT:   /* Repeat ... Until (c)  ==  do { ... } while (!c); */
        indent(g);
        fputs("do {\n", g->out);
        emit_block(g, s->as.loop.body);
        indent(g);
        fputs("} while (", g->out);
        emit_negated(g, s->as.loop.cond);
        fputs(");\n", g->out);
        break;

    case S_IF:     emit_if(g, s); break;
    case S_SWITCH: emit_switch(g, s); break;
    case S_READ:   emit_read(g, s); break;
    case S_WRITE:  emit_write(g, s); break;
    }
}

static void emit_stmts(Gen *g, const Stmt *s) {
    for (; s != NULL; s = s->next) emit_stmt(g, s);
}

/* ------------------------------------------------------------------ */
/* Program                                                             */
/* ------------------------------------------------------------------ */

void codegen_program(FILE *out, const Program *prog) {
    Gen g = { out, 0 };

    fprintf(out, "/* Translated by algo2c from algorithm %s */\n", prog->name);
    fputs("#include <stdio.h>\n#include <stdbool.h>\n\n", out);

    /* sema_check already ordered the records so each one follows what it contains */
    for (const TypeDecl *td = prog->types; td != NULL; td = td->next) emit_record(&g, td);

    fputs("int main(void) {\n", out);
    g.depth = 1;

    for (const Decl *d = prog->vars; d != NULL; d = d->next) {
        indent(&g);
        emit_declarator(&g, d->resolved, d->name);
        fputs(";\n", out);
    }
    if (prog->vars != NULL && prog->body != NULL) fputc('\n', out);

    emit_stmts(&g, prog->body);

    if (prog->body != NULL) fputc('\n', out);
    indent(&g);
    fputs("return 0;\n}\n", out);
}
