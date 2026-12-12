#ifndef LEXER_H
#define LEXER_H

#include <stdbool.h>

/* X-macro: one list drives both the enum and the debug names. */
#define TOKEN_KINDS(X) \
    X(T_EOF) \
    X(T_ID) X(T_INT) X(T_REAL) X(T_CHAR) X(T_STRING) \
    X(K_ALGO) X(K_VARIABLES) X(K_BEGIN) X(K_TYPE) X(K_RECORD) X(K_ARRAY) X(K_OF) \
    X(K_BOOLEAN) X(K_INTEGER) X(K_CHARACTER) X(K_REAL) \
    X(K_FOR) X(K_TO) X(K_STEP) X(K_DO) X(K_END) X(K_WHILE) \
    X(K_IF) X(K_THEN) X(K_ELSE) X(K_REPEAT) X(K_UNTIL) X(K_SWITCH) X(K_CASE) \
    X(K_READ) X(K_WRITE) X(K_AND) X(K_OR) X(K_MOD) X(K_DIV) \
    X(T_ASSIGN) X(T_EQ) X(T_NE) X(T_LT) X(T_GT) X(T_LE) X(T_GE) \
    X(T_PLUS) X(T_MINUS) X(T_STAR) X(T_SLASH) \
    X(T_LPAREN) X(T_RPAREN) X(T_LBRACK) X(T_RBRACK) \
    X(T_COLON) X(T_COMMA) X(T_DOT)

#define X(name) name,
typedef enum { TOKEN_KINDS(X) } TokenKind;
#undef X

typedef struct {
    TokenKind kind;
    const char *start;  /* points into the source buffer, NOT NUL-terminated */
    int len;            /* for T_STRING/T_CHAR: contents without the quotes   */
    int line;           /* 1-based */
    int col;            /* 1-based */
    long long ival;     /* T_INT value, or the character code for T_CHAR      */
    double rval;        /* T_REAL value                                       */
} Token;

typedef struct {
    Token *items;
    int count;
    int cap;
} TokenList;

/* Tokenizes the whole source. The list always ends with a T_EOF token.
 * Returns false (after printing "file:line:col: ..." to stderr) on the first
 * lexical error; the list is then freed and empty.
 * The token list borrows from `src`, which must outlive it. */
bool lex(const char *src, const char *filename, TokenList *out);

void token_list_free(TokenList *list);
const char *token_kind_name(TokenKind kind);

/* Casing helpers for the parser's rules on keywords:
 *   token_starts_upper    -> first letter capital ("End", "END", "EnD")
 *   token_is_capitalized  -> first letter capital, rest lowercase ("For") */
bool token_starts_upper(const Token *t);
bool token_is_capitalized(const Token *t);

#endif
