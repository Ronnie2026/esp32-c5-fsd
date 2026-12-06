#ifndef BLE_OBSTACLE_H
#define BLE_OBSTACLE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool enabled;
    bool alert_active;
    int8_t last_rssi_dbm;
    uint16_t min_distance_cm;
    uint32_t detect_count;
    uint32_t alert_count;
    int64_t last_seen_us;
} ble_obstacle_status_t;

void ble_obstacle_init(void);
void ble_obstacle_set_enabled(bool enabled);
void ble_obstacle_ingest_beacon(int8_t rssi_dbm, uint16_t distance_cm, int64_t ts_us);
ble_obstacle_status_t ble_obstacle_snapshot(int64_t now_us);

#ifdef __cplusplus
}
#endif

#endif
