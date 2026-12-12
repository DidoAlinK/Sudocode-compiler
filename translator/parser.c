#include "parser.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define NORETURN __attribute__((noreturn))
#else
#define NORETURN
#endif

/* Guards against inputs that would overflow the stack of the recursive phases. */
#define MAX_NESTING 200       /* nested statements, parentheses, brackets, array types */
#define MAX_EXPR_DEPTH 1000   /* height of one expression tree (long a+b+c+... chains) */

typedef struct {
    const Token *toks;      /* ends with T_EOF, and we never advance past it */
    int pos;
    int depth;              /* current nesting level, see MAX_NESTING */
    const char *filename;
    Arena *arena;
    jmp_buf on_error;       /* the first syntax error jumps back to parse_program */
} Parser;

static Stmt *parse_block(Parser *p, bool in_do_body);
static Expr *parse_expr(Parser *p);
static TypeNode *parse_type(Parser *p);

/* ------------------------------------------------------------------ */
/* Token access                                                        */
/* ------------------------------------------------------------------ */

static const Token *cur(const Parser *p) {
    return &p->toks[p->pos];
}

/* The token after the current one (stays on EOF at the end). */
static const Token *peek1(const Parser *p) {
    return cur(p)->kind == T_EOF ? cur(p) : &p->toks[p->pos + 1];
}

static const Token *advance(Parser *p) {
    const Token *t = cur(p);
    if (t->kind != T_EOF) p->pos++;
    return t;
}

static bool check(const Parser *p, TokenKind k) {
    return cur(p)->kind == k;
}

static bool match(Parser *p, TokenKind k) {
    if (!check(p, k)) return false;
    advance(p);
    return true;
}

/* ------------------------------------------------------------------ */
/* Errors                                                              */
/* ------------------------------------------------------------------ */

static NORETURN void fail_at(Parser *p, const Token *t, const char *fmt, ...) {
    va_list args;
    fprintf(stderr, "%s:%d:%d: syntax error: ", p->filename, t->line, t->col);
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    longjmp(p->on_error, 1);
}

static void describe(const Token *t, char *buf, size_t n) {
    switch (t->kind) {
    case T_EOF:    snprintf(buf, n, "end of file"); break;
    case T_STRING: snprintf(buf, n, "string \"%.*s\"", t->len, t->start); break;
    default:       snprintf(buf, n, "'%.*s'", t->len, t->start); break;
    }
}

static const char *kind_text(TokenKind k) {
    switch (k) {
    case T_ID:        return "an identifier";
    case T_INT:       return "an integer";
    case T_EOF:       return "end of file";
    case T_COLON:     return "':'";
    case T_COMMA:     return "','";
    case T_LPAREN:    return "'('";
    case T_RPAREN:    return "')'";
    case T_RBRACK:    return "']'";
    case T_ASSIGN:    return "'<-'";
    case T_EQ:        return "'='";
    case K_ALGO:      return "'Algo'";
    case K_VARIABLES: return "'Variables'";
    case K_BEGIN:     return "'Begin'";
    case K_OF:        return "'of'";
    case K_RECORD:    return "'record'";
    case K_TO:        return "'To'";
    case K_DO:        return "'Do'";
    case K_THEN:      return "'Then'";
    case K_UNTIL:     return "'Until'";
    default:          return token_kind_name(k);
    }
}

static const Token *expect(Parser *p, TokenKind k) {
    if (!check(p, k)) {
        char found[96];
        describe(cur(p), found, sizeof found);
        fail_at(p, cur(p), "expected %s, found %s", kind_text(k), found);
    }
    return advance(p);
}

static void enter_nesting(Parser *p) {
    if (++p->depth > MAX_NESTING) {
        fail_at(p, cur(p), "nesting too deep (more than %d levels)", MAX_NESTING);
    }
}

static void leave_nesting(Parser *p) {
    p->depth--;
}

/* ------------------------------------------------------------------ */
/* Casing rules for structure keywords                                 */
/*   opener: first letter capital, rest lowercase ("For")              */
/*   closer: "End" starts with a capital E; the word after it is free  */
/* ------------------------------------------------------------------ */

static void check_opener(Parser *p, const Token *t, const char *spelling) {
    if (!token_is_capitalized(t)) {
        fail_at(p, t, "keyword '%.*s' must be written '%s'", t->len, t->start, spelling);
    }
}

static const char *thing_name(TokenKind k) {
    switch (k) {
    case K_FOR:    return "For";
    case K_WHILE:  return "While";
    case K_IF:     return "If";
    case K_SWITCH: return "Switch";
    case K_RECORD: return "Record";
    default:       return "?";
    }
}

static void expect_end(Parser *p, TokenKind what) {
    const Token *end = cur(p);
    char found[96];

    if (end->kind != K_END) {
        describe(end, found, sizeof found);
        fail_at(p, end, "expected 'End %s', found %s", thing_name(what), found);
    }
    if (!token_starts_upper(end)) {
        fail_at(p, end, "'End' must start with a capital E");
    }
    advance(p);

    if (!check(p, what)) {
        describe(cur(p), found, sizeof found);
        fail_at(p, cur(p), "expected '%s' after 'End', found %s", thing_name(what), found);
    }
    advance(p);
}

/* ------------------------------------------------------------------ */
/* Node construction helpers                                           */
/* ------------------------------------------------------------------ */

static char *copy_lexeme(Parser *p, const Token *t) {
    return arena_strndup(p->arena, t->start, (size_t)t->len);
}

static Expr *new_expr(Parser *p, ExprKind kind, const Token *at) {
    Expr *e = arena_alloc(p->arena, sizeof *e);
    e->kind = kind;
    e->line = at->line;
    e->col = at->col;
    e->depth = 1;
    return e;
}

/* Records the height of e's tree; rejects trees too tall for the recursive phases. */
static void set_depth(Parser *p, Expr *e, const Expr *a, const Expr *b) {
    int d = a->depth;
    if (b != NULL && b->depth > d) d = b->depth;
    e->depth = d + 1;
    if (e->depth > MAX_EXPR_DEPTH) {
        fail_at(p, cur(p), "expression too complex (more than %d nested operations)", MAX_EXPR_DEPTH);
    }
}

static Expr *make_binary(Parser *p, BinOp op, const Token *at, Expr *lhs, Expr *rhs) {
    Expr *e = new_expr(p, E_BINARY, at);
    e->as.binary.op = op;
    e->as.binary.lhs = lhs;
    e->as.binary.rhs = rhs;
    set_depth(p, e, lhs, rhs);
    return e;
}

static Stmt *new_stmt(Parser *p, StmtKind kind, const Token *at) {
    Stmt *s = arena_alloc(p->arena, sizeof *s);
    s->kind = kind;
    s->line = at->line;
    s->col = at->col;
    return s;
}

/* ------------------------------------------------------------------ */
/* Expressions: one function per precedence level, lowest first        */
/*   expr = and { OR and }                                             */
/*   and  = cmp { AND cmp }                                            */
/*   cmp  = add [ relop add ]                                          */
/*   add  = mul { (+|-) mul }                                          */
/*   mul  = unary { (*|/|mod|div) unary }                              */
/* ------------------------------------------------------------------ */

static Expr *parse_lvalue(Parser *p) {
    const Token *id = expect(p, T_ID);
    Expr *e = new_expr(p, E_VAR, id);
    e->as.name = copy_lexeme(p, id);

    for (;;) {
        if (match(p, T_LBRACK)) {
            Expr *idx = parse_expr(p);
            expect(p, T_RBRACK);
            Expr *n = new_expr(p, E_INDEX, id);
            n->as.index.base = e;
            n->as.index.idx = idx;
            set_depth(p, n, e, idx);
            e = n;
        } else if (match(p, T_DOT)) {
            const Token *field = expect(p, T_ID);
            Expr *n = new_expr(p, E_FIELD, id);
            n->as.field.base = e;
            n->as.field.field = copy_lexeme(p, field);
            set_depth(p, n, e, NULL);
            e = n;
        } else {
            return e;
        }
    }
}

static Expr *parse_primary(Parser *p) {
    const Token *t = cur(p);
    Expr *e;

    switch (t->kind) {
    case T_INT:
        advance(p);
        e = new_expr(p, E_INT, t);
        e->as.ival = t->ival;
        return e;
    case T_REAL:
        advance(p);
        e = new_expr(p, E_REAL, t);
        e->as.rval = t->rval;
        return e;
    case T_CHAR:
        advance(p);
        e = new_expr(p, E_CHAR, t);
        e->as.ival = t->ival;
        return e;
    case T_ID:
        return parse_lvalue(p);
    case T_LPAREN:
        advance(p);
        e = parse_expr(p);
        expect(p, T_RPAREN);
        return e;
    default: {
        char found[96];
        describe(t, found, sizeof found);
        fail_at(p, t, "expected an expression, found %s", found);
    }
    }
}

static Expr *parse_unary(Parser *p) {
    if (check(p, T_MINUS)) {
        const Token *minus = advance(p);
        Expr *e = new_expr(p, E_NEG, minus);
        e->as.operand = parse_primary(p);
        set_depth(p, e, e->as.operand, NULL);
        return e;
    }
    return parse_primary(p);
}

static bool mul_op(TokenKind k, BinOp *op) {
    switch (k) {
    case T_STAR:  *op = OP_MUL;  return true;
    case T_SLASH: *op = OP_RDIV; return true;
    case K_DIV:   *op = OP_DIV;  return true;
    case K_MOD:   *op = OP_MOD;  return true;
    default:      return false;
    }
}

static Expr *parse_mul(Parser *p) {
    Expr *lhs = parse_unary(p);
    BinOp op;
    while (mul_op(cur(p)->kind, &op)) {
        const Token *t = advance(p);
        Expr *rhs = parse_unary(p);
        lhs = make_binary(p, op, t, lhs, rhs);
    }
    return lhs;
}

static Expr *parse_add(Parser *p) {
    Expr *lhs = parse_mul(p);
    while (check(p, T_PLUS) || check(p, T_MINUS)) {
        const Token *t = advance(p);
        Expr *rhs = parse_mul(p);
        lhs = make_binary(p, t->kind == T_PLUS ? OP_ADD : OP_SUB, t, lhs, rhs);
    }
    return lhs;
}

static bool rel_op(TokenKind k, BinOp *op) {
    switch (k) {
    case T_EQ: *op = OP_EQ; return true;
    case T_NE: *op = OP_NE; return true;
    case T_LT: *op = OP_LT; return true;
    case T_GT: *op = OP_GT; return true;
    case T_LE: *op = OP_LE; return true;
    case T_GE: *op = OP_GE; return true;
    default:   return false;
    }
}

static Expr *parse_cmp(Parser *p) {
    Expr *lhs = parse_add(p);
    BinOp op;
    if (rel_op(cur(p)->kind, &op)) {
        const Token *t = advance(p);
        Expr *rhs = parse_add(p);
        lhs = make_binary(p, op, t, lhs, rhs);
        if (rel_op(cur(p)->kind, &op)) {
            fail_at(p, cur(p), "comparison operators cannot be chained; combine them with AND / OR");
        }
    }
    return lhs;
}

static Expr *parse_and(Parser *p) {
    Expr *lhs = parse_cmp(p);
    while (check(p, K_AND)) {
        const Token *t = advance(p);
        Expr *rhs = parse_cmp(p);
        lhs = make_binary(p, OP_AND, t, lhs, rhs);
    }
    return lhs;
}

static Expr *parse_or(Parser *p) {
    Expr *lhs = parse_and(p);
    while (check(p, K_OR)) {
        const Token *t = advance(p);
        Expr *rhs = parse_and(p);
        lhs = make_binary(p, OP_OR, t, lhs, rhs);
    }
    return lhs;
}

/* Entry point for a full expression; every nested one (parentheses, [index]) comes through here. */
static Expr *parse_expr(Parser *p) {
    enter_nesting(p);
    Expr *e = parse_or(p);
    leave_nesting(p);
    return e;
}

/* "(" expr ")" -- the parentheses are part of the statement syntax. */
static Expr *parse_paren_cond(Parser *p) {
    expect(p, T_LPAREN);
    Expr *e = parse_expr(p);
    expect(p, T_RPAREN);
    return e;
}

/* ------------------------------------------------------------------ */
/* Types and declarations                                              */
/* ------------------------------------------------------------------ */

static TypeNode *new_type(Parser *p, TypeKind kind, const Token *at) {
    TypeNode *t = arena_alloc(p->arena, sizeof *t);
    t->kind = kind;
    t->line = at->line;
    t->col = at->col;
    return t;
}

static TypeNode *parse_type_inner(Parser *p) {
    const Token *t = cur(p);
    TypeNode *ty;

    switch (t->kind) {
    case K_BOOLEAN:   advance(p); return new_type(p, TY_BOOLEAN, t);
    case K_INTEGER:   advance(p); return new_type(p, TY_INTEGER, t);
    case K_CHARACTER: advance(p); return new_type(p, TY_CHARACTER, t);
    case K_REAL:      advance(p); return new_type(p, TY_REAL, t);

    case T_ID:
        advance(p);
        ty = new_type(p, TY_NAMED, t);
        ty->name = copy_lexeme(p, t);
        return ty;

    case K_ARRAY: {
        long long dims[MAX_ARRAY_DIMS];
        int n = 0;

        advance(p);
        expect(p, K_OF);
        do {
            const Token *d = expect(p, T_INT);
            if (n == MAX_ARRAY_DIMS) {
                fail_at(p, d, "too many array dimensions (maximum %d)", MAX_ARRAY_DIMS);
            }
            dims[n++] = d->ival;
        } while (match(p, T_STAR));

        ty = new_type(p, TY_ARRAY, t);
        ty->ndims = n;
        ty->dims = arena_alloc(p->arena, (size_t)n * sizeof *ty->dims);
        memcpy(ty->dims, dims, (size_t)n * sizeof *ty->dims);
        ty->elem = parse_type(p);
        return ty;
    }

    default: {
        char found[96];
        describe(t, found, sizeof found);
        fail_at(p, t, "expected a type, found %s", found);
    }
    }
}

static TypeNode *parse_type(Parser *p) {
    enter_nesting(p);
    TypeNode *ty = parse_type_inner(p);
    leave_nesting(p);
    return ty;
}

static Decl *parse_decl(Parser *p) {
    const Token *id = expect(p, T_ID);
    expect(p, T_COLON);

    Decl *d = arena_alloc(p->arena, sizeof *d);
    d->name = copy_lexeme(p, id);
    d->line = id->line;
    d->col = id->col;
    d->type = parse_type(p);
    return d;
}

static TypeDecl *parse_typedecl(Parser *p) {
    const Token *kw = expect(p, K_TYPE);
    const Token *id = expect(p, T_ID);
    expect(p, T_EQ);
    expect(p, K_RECORD);
    expect(p, T_COLON);

    TypeDecl *td = arena_alloc(p->arena, sizeof *td);
    td->name = copy_lexeme(p, id);
    td->line = kw->line;
    td->col = kw->col;

    Decl **tail = &td->fields;
    while (check(p, T_ID)) {
        *tail = parse_decl(p);
        tail = &(*tail)->next;
    }
    expect_end(p, K_RECORD);
    return td;
}

/* ------------------------------------------------------------------ */
/* Statements                                                          */
/* ------------------------------------------------------------------ */

static bool starts_stmt(TokenKind k) {
    switch (k) {
    case T_ID: case K_FOR: case K_WHILE: case K_IF: case K_DO:
    case K_REPEAT: case K_SWITCH: case K_READ: case K_WRITE:
        return true;
    default:
        return false;
    }
}

/* Resolves the one non-LL(1) spot. Inside a Do-body, 'While' is either the
 * terminator of that Do-loop ("While (c)") or a nested loop ("While (c) Do").
 * Skip to the matching ')' and look at the next token:
 *   'Do'     -> a nested While loop header
 *   otherwise-> the terminator of the enclosing Do-loop
 * Called with the current token being K_WHILE. */
static bool while_starts_loop(const Parser *p) {
    int i = p->pos + 1;
    if (p->toks[i].kind != T_LPAREN) return true;   /* let parse_while report it */

    int depth = 0;
    for (; p->toks[i].kind != T_EOF; i++) {
        if (p->toks[i].kind == T_LPAREN) {
            depth++;
        } else if (p->toks[i].kind == T_RPAREN) {
            depth--;
            if (depth == 0) return p->toks[i + 1].kind == K_DO;
        }
    }
    return true;                                    /* unbalanced: parse_while will report it */
}

static Stmt *parse_stmt(Parser *p);

/* stmt-list: parse statements while the next token can start one. Tokens such
 * as End, Else, Case, Until and EOF end the list; the caller then expects its
 * own closer. `in_do_body` turns on the Do/While disambiguation above. */
static Stmt *parse_block(Parser *p, bool in_do_body) {
    Stmt *head = NULL;
    Stmt **tail = &head;

    while (starts_stmt(cur(p)->kind)) {
        if (in_do_body && check(p, K_WHILE) && !while_starts_loop(p)) break;
        *tail = parse_stmt(p);
        tail = &(*tail)->next;
    }
    return head;
}

static Stmt *parse_assign(Parser *p) {
    Stmt *s = new_stmt(p, S_ASSIGN, cur(p));
    s->as.assign.target = parse_lvalue(p);
    expect(p, T_ASSIGN);
    s->as.assign.value = parse_expr(p);
    return s;
}

static Stmt *parse_for(Parser *p) {
    const Token *kw = advance(p);
    check_opener(p, kw, "For");
    Stmt *s = new_stmt(p, S_FOR, kw);

    const Token *id = expect(p, T_ID);
    Expr *var = new_expr(p, E_VAR, id);
    var->as.name = copy_lexeme(p, id);
    s->as.for_.var = var;

    expect(p, T_ASSIGN);
    s->as.for_.from = parse_expr(p);
    expect(p, K_TO);
    s->as.for_.to = parse_expr(p);
    if (match(p, K_STEP)) {
        expect(p, T_EQ);
        s->as.for_.step = parse_expr(p);
    }
    expect(p, K_DO);
    s->as.for_.body = parse_block(p, false);
    expect_end(p, K_FOR);
    return s;
}

static Stmt *parse_while(Parser *p) {
    const Token *kw = advance(p);
    check_opener(p, kw, "While");
    Stmt *s = new_stmt(p, S_WHILE, kw);

    s->as.loop.cond = parse_paren_cond(p);
    expect(p, K_DO);
    s->as.loop.body = parse_block(p, false);
    expect_end(p, K_WHILE);
    return s;
}

static Stmt *parse_if(Parser *p) {
    const Token *kw = advance(p);
    check_opener(p, kw, "If");
    Stmt *s = new_stmt(p, S_IF, kw);

    IfBranch **tail = &s->as.if_.branches;
    for (;;) {
        IfBranch *b = arena_alloc(p->arena, sizeof *b);
        b->cond = parse_paren_cond(p);
        expect(p, K_THEN);
        b->body = parse_block(p, false);
        *tail = b;
        tail = &b->next;

        /* "Else If" always continues the chain (see the limitation noted in the design). */
        if (check(p, K_ELSE) && peek1(p)->kind == K_IF) {
            advance(p);
            advance(p);
            continue;
        }
        break;
    }

    if (match(p, K_ELSE)) {
        s->as.if_.has_else = true;
        s->as.if_.else_body = parse_block(p, false);
    }
    expect_end(p, K_IF);
    return s;
}

static Stmt *parse_dowhile(Parser *p) {
    const Token *kw = advance(p);
    check_opener(p, kw, "Do");
    Stmt *s = new_stmt(p, S_DOWHILE, kw);

    s->as.loop.body = parse_block(p, true);
    if (!check(p, K_WHILE)) {
        char found[96];
        describe(cur(p), found, sizeof found);
        fail_at(p, cur(p), "expected 'While (condition)' to close the 'Do' at line %d, found %s",
                kw->line, found);
    }
    advance(p);
    s->as.loop.cond = parse_paren_cond(p);
    return s;
}

static Stmt *parse_repeat(Parser *p) {
    const Token *kw = advance(p);
    check_opener(p, kw, "Repeat");
    Stmt *s = new_stmt(p, S_REPEAT, kw);

    s->as.loop.body = parse_block(p, false);
    expect(p, K_UNTIL);
    s->as.loop.cond = parse_paren_cond(p);
    return s;
}

/* Case value: [ "-" ] INT | CHAR. A leading '-' is folded into the constant. */
static Expr *parse_case_value(Parser *p) {
    bool negative = match(p, T_MINUS);
    const Token *t = cur(p);
    Expr *e;

    if (t->kind == T_INT) {
        advance(p);
        e = new_expr(p, E_INT, t);
        e->as.ival = negative ? -t->ival : t->ival;
        return e;
    }
    if (t->kind == T_CHAR && !negative) {
        advance(p);
        e = new_expr(p, E_CHAR, t);
        e->as.ival = t->ival;
        return e;
    }
    fail_at(p, t, "expected an integer or character constant after 'Case'");
}

static Stmt *parse_switch(Parser *p) {
    const Token *kw = advance(p);
    check_opener(p, kw, "Switch");
    Stmt *s = new_stmt(p, S_SWITCH, kw);

    s->as.switch_.subject = parse_paren_cond(p);

    CaseClause **tail = &s->as.switch_.cases;
    while (check(p, K_CASE)) {
        const Token *ck = advance(p);
        CaseClause *c = arena_alloc(p->arena, sizeof *c);
        c->line = ck->line;
        c->col = ck->col;
        c->value = parse_case_value(p);
        expect(p, T_COLON);
        c->body = parse_block(p, false);
        *tail = c;
        tail = &c->next;
    }
    expect_end(p, K_SWITCH);
    return s;
}

static Stmt *parse_read(Parser *p) {
    Stmt *s = new_stmt(p, S_READ, advance(p));
    expect(p, T_LPAREN);

    ExprList **tail = &s->as.read;
    do {
        ExprList *node = arena_alloc(p->arena, sizeof *node);
        node->expr = parse_lvalue(p);
        *tail = node;
        tail = &node->next;
    } while (match(p, T_COMMA));

    expect(p, T_RPAREN);
    return s;
}

static Stmt *parse_write(Parser *p) {
    Stmt *s = new_stmt(p, S_WRITE, advance(p));
    expect(p, T_LPAREN);

    WriteItem **tail = &s->as.write;
    do {
        WriteItem *item = arena_alloc(p->arena, sizeof *item);
        if (check(p, T_STRING)) {
            item->text = copy_lexeme(p, advance(p));
        } else {
            item->expr = parse_expr(p);
        }
        *tail = item;
        tail = &item->next;
    } while (match(p, T_COMMA));

    expect(p, T_RPAREN);
    return s;
}

static Stmt *parse_stmt_inner(Parser *p) {
    switch (cur(p)->kind) {
    case T_ID:     return parse_assign(p);
    case K_FOR:    return parse_for(p);
    case K_WHILE:  return parse_while(p);
    case K_IF:     return parse_if(p);
    case K_DO:     return parse_dowhile(p);
    case K_REPEAT: return parse_repeat(p);
    case K_SWITCH: return parse_switch(p);
    case K_READ:   return parse_read(p);
    case K_WRITE:  return parse_write(p);
    default: {
        char found[96];
        describe(cur(p), found, sizeof found);
        fail_at(p, cur(p), "expected a statement, found %s", found);
    }
    }
}

static Stmt *parse_stmt(Parser *p) {
    enter_nesting(p);
    Stmt *s = parse_stmt_inner(p);
    leave_nesting(p);
    return s;
}

/* ------------------------------------------------------------------ */
/* Program                                                             */
/*   "Algo" ID "Variables" ":" { decl } { typedecl } "Begin" { stmt }  */
/* The program has no closing keyword: it ends at end of file.         */
/* ------------------------------------------------------------------ */

Program *parse_program(const TokenList *tokens, const char *filename, Arena *arena) {
    Parser p = { .toks = tokens->items, .pos = 0, .filename = filename, .arena = arena };

    if (setjmp(p.on_error)) return NULL;

    Program *prog = arena_alloc(arena, sizeof *prog);

    const Token *algo = expect(&p, K_ALGO);
    prog->line = algo->line;
    prog->col = algo->col;
    prog->name = copy_lexeme(&p, expect(&p, T_ID));
    expect(&p, K_VARIABLES);
    expect(&p, T_COLON);

    Decl **vars = &prog->vars;
    while (check(&p, T_ID)) {
        *vars = parse_decl(&p);
        vars = &(*vars)->next;
    }

    TypeDecl **types = &prog->types;
    while (check(&p, K_TYPE)) {
        *types = parse_typedecl(&p);
        types = &(*types)->next;
    }

    expect(&p, K_BEGIN);
    prog->body = parse_block(&p, false);

    if (check(&p, K_END)) {
        fail_at(&p, cur(&p), "unexpected 'End': there is no open construct to close");
    }
    if (!check(&p, T_EOF)) {
        char found[96];
        describe(cur(&p), found, sizeof found);
        fail_at(&p, cur(&p), "expected a statement or end of file, found %s", found);
    }
    return prog;
}
