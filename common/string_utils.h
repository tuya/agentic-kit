#ifndef AGENTIC_KIT_STRING_UTILS_H
#define AGENTIC_KIT_STRING_UTILS_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Check that a fixed-capacity character buffer contains a nonempty C string.
 *
 * The caller must provide a buffer readable for capacity bytes. This function
 * returns false for NULL, zero capacity, an empty string, or a buffer with no
 * NUL terminator within capacity bytes.
 */
bool ak_string_is_nonempty_bounded(const char *text, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif /* AGENTIC_KIT_STRING_UTILS_H */
