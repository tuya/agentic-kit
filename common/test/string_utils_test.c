#include "string_utils.h"

#include <stdio.h>

#define CHECK(expression) \
    do { \
        if (!(expression)) { \
            fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expression); \
            return 1; \
        } \
    } while (0)

static int test_null_empty_and_zero_capacity(void)
{
    CHECK(!ak_string_is_nonempty_bounded(NULL, 1));
    CHECK(!ak_string_is_nonempty_bounded("", 1));
    CHECK(!ak_string_is_nonempty_bounded("text", 0));
    return 0;
}

static int test_termination_within_capacity(void)
{
    const char text[] = "text";
    CHECK(ak_string_is_nonempty_bounded(text, sizeof(text)));
    CHECK(ak_string_is_nonempty_bounded(text, sizeof(text) + 8));
    return 0;
}

static int test_unterminated_buffer(void)
{
    const char text[] = {'t', 'e', 'x', 't'};
    CHECK(!ak_string_is_nonempty_bounded(text, sizeof(text)));
    return 0;
}

int main(void)
{
    int (*tests[])(void) = {
        test_null_empty_and_zero_capacity,
        test_termination_within_capacity,
        test_unterminated_buffer,
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) {
        failed += tests[i]();
    }
    printf("string-utils: %zu cases, %d failed\n",
           sizeof(tests) / sizeof(tests[0]), failed);
    return failed ? 1 : 0;
}
