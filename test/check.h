// The tests' one check: a failed CHECK prints where and why, and the test program exits 1.
#ifndef SPT_TEST_CHECK_H
#define SPT_TEST_CHECK_H

#include <stdio.h>

static int check_failures;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            (void)fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #condition);                       \
            check_failures++;                                                                                          \
        }                                                                                                              \
    } while (0)

[[maybe_unused]] static int check_end(const char *name) {
    if (check_failures > 0) {
        (void)fprintf(stderr, "%s: %d check%s failed\n", name, check_failures, check_failures == 1 ? "" : "s");
        return 1;
    }
    (void)printf("%s: passed\n", name);
    return 0;
}

#endif
