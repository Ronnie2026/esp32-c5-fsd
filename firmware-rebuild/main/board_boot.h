#pragma once

#include <stddef.h>

void board_boot_start(void);
const char *board_boot_session_id(void);
int board_boot_format_json(char *output, size_t capacity);
