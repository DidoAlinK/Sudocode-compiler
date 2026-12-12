CC      ?= gcc
CFLAGS  ?= -std=c99 -Wall -Wextra -pedantic -O2

SRCS := main.c lexer.c parser.c ast.c sema.c codegen.c util.c
HDRS := $(wildcard *.h)

algo2c: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

# Translate every program in tests/, compile the generated C and compare its output.
test: algo2c
	bash tests/run_tests.sh ./algo2c

clean:
	rm -f algo2c

.PHONY: test clean
