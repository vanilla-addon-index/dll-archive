/* Forced into lmem.c for test_strbuf: counts Lua heap growth. */
#include <stddef.h>
void *dp_test_realloc(void *b, size_t os, size_t s);
