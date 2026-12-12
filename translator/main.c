#include <stdio.h>
#include <stdlib.h>

#include "ast.h"
#include "codegen.h"
#include "lexer.h"
#include "parser.h"
#include "sema.h"
#include "util.h"

/* Exit codes: 0 success, 1 the program has errors, 2 usage or I/O problem. */

static int usage(const char *prog) {
    fprintf(stderr,
            "usage: %s <input.algo> [output.c]\n"
            "  Writes the generated C to output.c, or to stdout if it is omitted.\n"
            "  Errors go to stderr as file:line:col: message.\n",
            prog);
    return 2;
}

static int write_output(const Program *prog, const char *out_path) {
    FILE *out = stdout;
    if (out_path != NULL) {
        out = fopen(out_path, "w");
        if (out == NULL) {
            perror(out_path);
            return 2;
        }
    }

    codegen_program(out, prog);

    int bad = fflush(out) != 0 || ferror(out);
    if (out_path != NULL && fclose(out) != 0) bad = 1;
    if (bad) {
        fprintf(stderr, "error while writing the output\n");
        return 2;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) return usage(argv[0]);

    const char *in_path = argv[1];
    const char *out_path = argc == 3 ? argv[2] : NULL;

    char *src = read_file(in_path);
    if (src == NULL) {
        fprintf(stderr, "%s: cannot read file\n", in_path);
        return 2;
    }

    int status = 1;
    TokenList tokens;
    Arena arena = {0};

    if (lex(src, in_path, &tokens)) {
        Program *prog = parse_program(&tokens, in_path, &arena);
        token_list_free(&tokens);

        /* Nothing is written unless every phase succeeded. */
        if (prog != NULL && sema_check(prog, in_path, &arena)) {
            status = write_output(prog, out_path);
        }
    }

    arena_free(&arena);
    free(src);
    return status;
}
