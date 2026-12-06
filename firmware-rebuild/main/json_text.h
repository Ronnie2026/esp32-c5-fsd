#ifndef JSON_TEXT_H
#define JSON_TEXT_H

#include <stdint.h>

#define JSON_TEXT32_CAPACITY (32 * 6 + 1)

void json_escape_text32(const uint8_t *text, char output[JSON_TEXT32_CAPACITY]);

#endif
