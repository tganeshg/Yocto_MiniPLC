/* Tiny check helpers for the Screens host tests. */
#ifndef SCREENS_CHECK_H
#define SCREENS_CHECK_H
#include <stdio.h>
static int g_pass, g_fail;
#define CHECK(cond, ...) do { if (cond) g_pass++; else { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define DONE(name) (printf("%s: %d passed, %d failed\n", name, g_pass, g_fail), g_fail ? 1 : 0)
#endif
