#include "firmware_release.h"

#include <stdbool.h>
#include <stdint.h>

static bool parse_version(const char *text, uint32_t parts[4])
{
    if (*text == 'P') {
        ++text;
        if (*text < '1' || *text > '9') return false;
    }

    for (unsigned index = 0; index < 4; ++index) {
        if (*text < '0' || *text > '9') return false;
        uint32_t value = 0;
        do {
            uint32_t digit = (uint32_t)(*text++ - '0');
            if (value > (UINT32_MAX - digit) / 10) return false;
            value = value * 10 + digit;
        } while (*text >= '0' && *text <= '9');
        parts[index] = value;
        if (*text == '\0') return index >= 2;
        if (*text++ != '.') return false;
    }
    return false;
}

const char *firmware_release_relation(const char *candidate, const char *running, const char *equal_version_relation)
{
    uint32_t target[4] = {0}, current[4] = {0};
    if ((*candidate == 'P') != (*running == 'P') ||
        !parse_version(candidate, target) || !parse_version(running, current)) {
        return "unknown";
    }
    for (unsigned index = 0; index < 4; ++index) {
        if (target[index] > current[index]) return "newer";
        if (target[index] < current[index]) return "older";
    }
    return equal_version_relation;
}
