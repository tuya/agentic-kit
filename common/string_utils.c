#include "string_utils.h"

bool ak_string_is_nonempty_bounded(const char *text, size_t capacity)
{
    if (!text || !capacity || !text[0]) {
        return false;
    }
    for (size_t i = 1U; i < capacity; ++i) {
        if (text[i] == '\0') {
            return true;
        }
    }
    return false;
}
