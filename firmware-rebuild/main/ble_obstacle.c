#include "ble_obstacle.h"

#include "audio_prompt.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#define TAG "ble_obs"
#define BLE_OBS_STALE_US 3000000LL
#define BLE_OBS_ALERT_DIST_CM 120u
#define BLE_OBS_ALERT_RSSI_DBM (-72)

static portMUX_TYPE ble_lock = portMUX_INITIALIZER_UNLOCKED;
static ble_obstacle_status_t bstate;

void ble_obstacle_init(void)
{
    taskENTER_CRITICAL(&ble_lock);
    memset(&bstate, 0, sizeof(bstate));
    taskEXIT_CRITICAL(&ble_lock);
    ESP_LOGI(TAG, "BLE obstacle monitor initialized");
}

void ble_obstacle_set_enabled(bool enabled)
{
    taskENTER_CRITICAL(&ble_lock);
    bstate.enabled = enabled;
    if (!enabled) {
        bstate.alert_active = false;
    }
    taskEXIT_CRITICAL(&ble_lock);
}

void ble_obstacle_ingest_beacon(int8_t rssi_dbm, uint16_t distance_cm, int64_t ts_us)
{
    bool trigger_audio = false;
    taskENTER_CRITICAL(&ble_lock);
    if (bstate.enabled) {
        bstate.detect_count++;
        bstate.last_rssi_dbm = rssi_dbm;
        bstate.min_distance_cm = distance_cm;
        bstate.last_seen_us = ts_us;
        bool near = (distance_cm > 0u && distance_cm <= BLE_OBS_ALERT_DIST_CM) ||
                    (rssi_dbm >= BLE_OBS_ALERT_RSSI_DBM);
        if (near && !bstate.alert_active) {
            bstate.alert_count++;
            trigger_audio = true;
        }
        bstate.alert_active = near;
    }
    taskEXIT_CRITICAL(&ble_lock);

    if (trigger_audio) {
        audio_prompt_play_tone(AUDIO_TONE_OBSTACLE_ALERT);
    }
}

ble_obstacle_status_t ble_obstacle_snapshot(int64_t now_us)
{
    ble_obstacle_status_t snap;
    taskENTER_CRITICAL(&ble_lock);
    snap = bstate;
    if (snap.alert_active && (now_us - snap.last_seen_us) > BLE_OBS_STALE_US) {
        snap.alert_active = false;
    }
    taskEXIT_CRITICAL(&ble_lock);
    return snap;
}
