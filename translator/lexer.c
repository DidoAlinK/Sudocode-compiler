#include "lexer.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Token kind names                                                    */
/* ------------------------------------------------------------------ */

#define X(name) #name,
static const char *const KIND_NAMES[] = { TOKEN_KINDS(X) };
#undef X

const char *token_kind_name(TokenKind kind) {
    return KIND_NAMES[kind];
}

/* ------------------------------------------------------------------ */
/* Keyword table (stored lowercase; lookup ignores case)               */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *word;
    TokenKind kind;
} Keyword;

static const Keyword KEYWORDS[] = {
    {"algo", K_ALGO}, {"variables", K_VARIABLES}, {"begin", K_BEGIN},
    {"type", K_TYPE}, {"record", K_RECORD}, {"array", K_ARRAY}, {"of", K_OF},
    {"boolean", K_BOOLEAN}, {"integer", K_INTEGER},
    {"character", K_CHARACTER}, {"real", K_REAL},
    {"for", K_FOR}, {"to", K_TO}, {"step", K_STEP}, {"do", K_DO},
    {"end", K_END}, {"while", K_WHILE},
    {"if", K_IF}, {"then", K_THEN}, {"else", K_ELSE},
    {"repeat", K_REPEAT}, {"until", K_UNTIL},
    {"switch", K_SWITCH}, {"case", K_CASE},
    {"read", K_READ}, {"write", K_WRITE},
    {"and", K_AND}, {"or", K_OR}, {"mod", K_MOD}, {"div", K_DIV},
};

static bool equals_ignore_case(const char *s, int len, const char *lower) {
    if ((int)strlen(lower) != len) return false;
    for (int i = 0; i < len; i++) {
        if (tolower((unsigned char)s[i]) != lower[i]) return false;
    }
    return true;
}

static TokenKind keyword_lookup(const char *s, int len) {
    size_t n = sizeof KEYWORDS / sizeof KEYWORDS[0];
    for (size_t i = 0; i < n; i++) {
        if (equals_ignore_case(s, len, KEYWORDS[i].word)) return KEYWORDS[i].kind;
    }
    return T_ID;
}

/* ------------------------------------------------------------------ */
/* Lexer state and helpers                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *filename;
    const char *cur;
    int line;
    int col;
} Lexer;

static char peek(const Lexer *lx) {
    return *lx->cur;
}

static char peek_next(const Lexer *lx) {
    return lx->cur[0] ? lx->cur[1] : '\0';
}

/* Never call at end of input. */
static char advance(Lexer *lx) {
    char c = *lx->cur++;
    if (c == '\n') {
        lx->line++;
        lx->col = 1;
    } else {
        lx->col++;
    }
    return c;
}

static bool lex_error(const Lexer *lx, int line, int col, const char *fmt, ...) {
    va_list args;
    fprintf(stderr, "%s:%d:%d: lexical error: ", lx->filename, line, col);
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    return false;
}

static Token make_token(TokenKind kind, const char *start, int len, int line, int col) {
    Token t;
    memset(&t, 0, sizeof t);
    t.kind = kind;
    t.start = start;
    t.len = len;
    t.line = line;
    t.col = col;
    return t;
}

static void skip_whitespace(Lexer *lx) {
    while (peek(lx) == ' ' || peek(lx) == '\t' || peek(lx) == '\r' || peek(lx) == '\n') {
        advance(lx);
    }
}

/* ------------------------------------------------------------------ */
/* Scanners, one per token class                                       */
/* ------------------------------------------------------------------ */

static Token lex_word(Lexer *lx, int line, int col) {
    const char *start = lx->cur;
    while (isalnum((unsigned char)peek(lx)) || peek(lx) == '_') advance(lx);
    int len = (int)(lx->cur - start);
    return make_token(keyword_lookup(start, len), start, len, line, col);
}

static bool lex_number(Lexer *lx, int line, int col, Token *tok) {
    const char *start = lx->cur;
    bool is_real = false;

    while (isdigit((unsigned char)peek(lx))) advance(lx);

    /* A '.' belongs to the number only if a digit follows (so "T.x" and "1." stay separate). */
    if (peek(lx) == '.' && isdigit((unsigned char)peek_next(lx))) {
        is_real = true;
        advance(lx);
        while (isdigit((unsigned char)peek(lx))) advance(lx);
    }

    if (isalpha((unsigned char)peek(lx)) || peek(lx) == '_') {
        return lex_error(lx, line, col, "malformed number");
    }

    int len = (int)(lx->cur - start);
    char buf[64];
    if (len >= (int)sizeof buf) {
        return lex_error(lx, line, col, "numeric literal too long");
    }
    memcpy(buf, start, (size_t)len);
    buf[len] = '\0';

    *tok = make_token(is_real ? T_REAL : T_INT, start, len, line, col);
    if (is_real) {
        tok->rval = strtod(buf, NULL);
    } else {
        errno = 0;
        tok->ival = strtoll(buf, NULL, 10);
        if (errno == ERANGE) {
            return lex_error(lx, line, col, "integer literal out of range");
        }
    }
    return true;
}

static bool lex_string(Lexer *lx, int line, int col, Token *tok) {
    advance(lx); /* opening quote */
    const char *start = lx->cur;
    while (peek(lx) != '"') {
        if (peek(lx) == '\0' || peek(lx) == '\n') {
            return lex_error(lx, line, col, "unterminated string literal");
        }
        advance(lx);
    }
    int len = (int)(lx->cur - start);
    advance(lx); /* closing quote */
    *tok = make_token(T_STRING, start, len, line, col);
    return true;
}

static bool lex_char(Lexer *lx, int line, int col, Token *tok) {
    advance(lx); /* opening quote */
    char c = peek(lx);
    if (c == '\0' || c == '\n' || c == '\'') {
        return lex_error(lx, line, col, "empty or unterminated character literal");
    }
    const char *start = lx->cur;
    advance(lx);
    if (peek(lx) != '\'') {
        return lex_error(lx, line, col, "character literal must contain exactly one character");
    }
    advance(lx); /* closing quote */
    *tok = make_token(T_CHAR, start, 1, line, col);
    tok->ival = (unsigned char)c;
    return true;
}

/* Maximal munch: "<-", "<>", "<=" and ">=" are single tokens, so "x<-1" is an assignment. */
static bool lex_operator(Lexer *lx, int line, int col, Token *tok) {
    const char *start = lx->cur;
    char c = advance(lx);
    TokenKind kind;

    switch (c) {
    case '<':
        if (peek(lx) == '-')      { advance(lx); kind = T_ASSIGN; }
        else if (peek(lx) == '>') { advance(lx); kind = T_NE; }
        else if (peek(lx) == '=') { advance(lx); kind = T_LE; }
        else                      { kind = T_LT; }
        break;
    case '>':
        if (peek(lx) == '=') { advance(lx); kind = T_GE; }
        else                 { kind = T_GT; }
        break;
    case '=': kind = T_EQ;     break;
    case '+': kind = T_PLUS;   break;
    case '-': kind = T_MINUS;  break;
    case '*': kind = T_STAR;   break;
    case '/': kind = T_SLASH;  break;
    case '(': kind = T_LPAREN; break;
    case ')': kind = T_RPAREN; break;
    case '[': kind = T_LBRACK; break;
    case ']': kind = T_RBRACK; break;
    case ':': kind = T_COLON;  break;
    case ',': kind = T_COMMA;  break;
    case '.': kind = T_DOT;    break;
    default:
        if (isprint((unsigned char)c)) {
            return lex_error(lx, line, col, "unexpected character '%c'", c);
        }
        return lex_error(lx, line, col, "unexpected byte 0x%02X", (unsigned char)c);
    }

    *tok = make_token(kind, start, (int)(lx->cur - start), line, col);
    return true;
}

/* ------------------------------------------------------------------ */
/* Driver                                                              */
/* ------------------------------------------------------------------ */

static bool next_token(Lexer *lx, Token *tok) {
    skip_whitespace(lx);
    int line = lx->line;
    int col = lx->col;
    char c = peek(lx);

    if (c == '\0') {
        *tok = make_token(T_EOF, lx->cur, 0, line, col);
        return true;
    }
    if (isalpha((unsigned char)c) || c == '_') {
        *tok = lex_word(lx, line, col);
        return true;
    }
    if (isdigit((unsigned char)c)) return lex_number(lx, line, col, tok);
    if (c == '"')                  return lex_string(lx, line, col, tok);
    if (c == '\'')                 return lex_char(lx, line, col, tok);
    return lex_operator(lx, line, col, tok);
}

static bool push_token(TokenList *list, Token tok) {
    if (list->count == list->cap) {
        int new_cap = list->cap ? list->cap * 2 : 256;
        Token *grown = realloc(list->items, (size_t)new_cap * sizeof *grown);
        if (!grown) {
            fprintf(stderr, "out of memory\n");
            return false;
        }
        list->items = grown;
        list->cap = new_cap;
    }
    list->items[list->count++] = tok;
    return true;
}

bool lex(const char *src, const char *filename, TokenList *out) {
    Lexer lx = { filename, src, 1, 1 };
    out->items = NULL;
    out->count = 0;
    out->cap = 0;

    for (;;) {
        Token tok = {0};
        if (!next_token(&lx, &tok) || !push_token(out, tok)) {
            token_list_free(out);
            return false;
        }
        if (tok.kind == T_EOF) return true;
    }
}

void token_list_free(TokenList *list) {
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

/* ------------------------------------------------------------------ */
/* Casing helpers (used by the parser)                                 */
/* ------------------------------------------------------------------ */

bool token_starts_upper(const Token *t) {
    return t->len > 0 && isupper((unsigned char)t->start[0]);
}

bool token_is_capitalized(const Token *t) {
    if (!token_starts_upper(t)) return false;
    for (int i = 1; i < t->len; i++) {
        if (!islower((unsigned char)t->start[i])) return false;
    }
    return true;
}
