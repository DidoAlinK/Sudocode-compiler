#ifndef CODEGEN_H
#define CODEGEN_H

#include <stdio.h>

#include "ast.h"

/* Writes the C translation of a program that passed sema_check(). */
void codegen_program(FILE *out, const Program *prog);

#endif
