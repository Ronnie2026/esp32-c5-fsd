#include "json_text.h"

#include <stdio.h>
#include <string.h>

static unsigned utf8_width(const uint8_t *p, size_t available)
{
    unsigned width = p[0] >= 0xc2 && p[0] <= 0xdf ? 2 :
                     p[0] >= 0xe0 && p[0] <= 0xef ? 3 :
                     p[0] >= 0xf0 && p[0] <= 0xf4 ? 4 : 0;
    if (width == 0 || available < width) {
        return 0;
    }
    for (unsigned i = 1; i < width; i++) {
        if ((p[i] & 0xc0) != 0x80) {
            return 0;
        }
    }
    if ((p[0] == 0xe0 && p[1] < 0xa0) || (p[0] == 0xed && p[1] >= 0xa0) ||
        (p[0] == 0xf0 && p[1] < 0x90) || (p[0] == 0xf4 && p[1] >= 0x90)) {
        return 0;
    }
    return width;
}

void json_escape_text32(const uint8_t *ssid, char output[JSON_TEXT32_CAPACITY])
{
    size_t length = strnlen((const char *)ssid, 32);
    char *out = output;
    for (size_t i = 0; i < length;) {
        uint8_t byte = ssid[i];
        if (byte >= 0x80) {
            unsigned width = utf8_width(ssid + i, length - i);
            if (width != 0) {
                memcpy(out, ssid + i, width);
                out += width;
                i += width;
                continue;
            }
        }
        if (byte < 0x20 || byte >= 0x80) {
            snprintf(out, 7, "\\u%04x", (unsigned)byte);
            out += 6;
        } else {
            if (byte == '"' || byte == '\\') {
                *out++ = '\\';
            }
            *out++ = byte;
        }
        i++;
    }
    *out = '\0';
}
