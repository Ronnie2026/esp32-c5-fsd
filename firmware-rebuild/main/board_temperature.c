#include "board_temperature.h"

#include <math.h>
#include "driver/temperature_sensor.h"

static temperature_sensor_handle_t sensor;
static esp_err_t sensor_status = ESP_ERR_INVALID_STATE;
static bool have_sample;
static board_temperature_sample_t range;

void board_temperature_init(void)
{
    const temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    sensor_status = temperature_sensor_install(&config, &sensor);
    if (sensor_status == ESP_OK) {
        sensor_status = temperature_sensor_enable(sensor);
        if (sensor_status != ESP_OK) {
            temperature_sensor_uninstall(sensor);
        }
    }
}

esp_err_t board_temperature_read(board_temperature_sample_t *sample)
{
    if (sensor_status != ESP_OK) {
        return sensor_status;
    }
    float celsius;
    esp_err_t error = temperature_sensor_get_celsius(sensor, &celsius);
    if (error != ESP_OK) {
        return error;
    }
    if (!isfinite(celsius)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    int tenths = (int)lroundf(celsius * 10);
    if (!have_sample || tenths < range.minimum_tenths) {
        range.minimum_tenths = tenths;
    }
    if (!have_sample || tenths > range.maximum_tenths) {
        range.maximum_tenths = tenths;
    }
    have_sample = true;
    range.current_tenths = tenths;
    *sample = range;
    return ESP_OK;
}
