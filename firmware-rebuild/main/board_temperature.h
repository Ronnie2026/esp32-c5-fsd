#ifndef BOARD_TEMPERATURE_H
#define BOARD_TEMPERATURE_H

#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    int current_tenths;
    int minimum_tenths;
    int maximum_tenths;
} board_temperature_sample_t;

void board_temperature_init(void);
esp_err_t board_temperature_read(board_temperature_sample_t *sample);

#endif
