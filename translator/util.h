#ifndef UTIL_H
#define UTIL_H

/* Reads the whole file into a malloc'd, NUL-terminated buffer.
 * Returns NULL on failure. The caller frees the result. */
char *read_file(const char *path);

#endif
