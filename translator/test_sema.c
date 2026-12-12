#include <stdio.h>
#include <stdlib.h>

#include "ast.h"
#include "lexer.h"
#include "parser.h"
#include "sema.h"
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

    int status = 1;
    TokenList tokens;
    Arena arena = {0};

    if (lex(src, argv[1], &tokens)) {
        Program *prog = parse_program(&tokens, argv[1], &arena);
        if (prog && sema_check(prog, argv[1], &arena)) {
            ast_dump_typed(stdout, prog, type_label);
            status = 0;
        }
        token_list_free(&tokens);
    }

    arena_free(&arena);
    free(src);
    return status;
}
