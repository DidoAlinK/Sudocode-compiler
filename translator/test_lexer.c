#include <stdio.h>
#include <stdlib.h>

#include "lexer.h"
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

    for (int i = 0; i < tokens.count; i++) {
        const Token *t = &tokens.items[i];
        printf("%4d:%-3d %-12s %.*s\n", t->line, t->col,
               token_kind_name(t->kind), t->len, t->start);
    }

    token_list_free(&tokens);
    free(src);
    return 0;
}
