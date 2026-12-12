#ifndef PARSER_H
#define PARSER_H

#include "ast.h"
#include "lexer.h"

/* Parses a token list (which ends with T_EOF) into an AST allocated in `arena`.
 * On the first syntax error, prints "file:line:col: syntax error: ..." to
 * stderr and returns NULL. The caller owns the arena and calls arena_free()
 * on it in both cases. */
Program *parse_program(const TokenList *tokens, const char *filename, Arena *arena);

#endif
