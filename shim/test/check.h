// CHECK and the summary line for the shim's C tests (each test is one translation unit that includes the shim).
#ifndef SHIM_TEST_CHECK_H
#define SHIM_TEST_CHECK_H
#include <stdio.h>

static int fails;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        int ok_ = (c);                                                                                                 \
        printf("%s: ", ok_ ? "PASS" : "FAIL");                                                                         \
        printf(__VA_ARGS__);                                                                                           \
        printf("\n");                                                                                                  \
        fails += !ok_;                                                                                                 \
    } while (0)
// Prints the summary; returns the exit status
static int check_done(const char *test) {
    if (fails) printf("%s: %d FAILED\n", test, fails);
    else printf("%s passed\n", test);
    return fails != 0;
}
#endif
