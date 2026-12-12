#include <stdio.h>
#include <stdlib.h>

#include "ast.h"
#include "lexer.h"
#include "parser.h"
#include "util.h"

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s file.algo\n", argv[0]);
        return 2;
    }

    char *src = read_file(argv[1]);
    if (!src) {
        fprintf(stderr, "cannot read '%s'\n", argv[1]);
        return 2;
    }

    TokenList tokens;
    if (!lex(src, argv[1], &tokens)) {
        free(src);
        return 1;
    }

    Arena arena = {0};
    Program *prog = parse_program(&tokens, argv[1], &arena);
    if (prog) ast_dump(stdout, prog);

    arena_free(&arena);
    token_list_free(&tokens);
    free(src);
    return prog ? 0 : 1;
}
