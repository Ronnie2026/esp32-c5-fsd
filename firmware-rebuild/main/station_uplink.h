#ifndef STATION_UPLINK_H
#define STATION_UPLINK_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_netif.h"
#include "esp_wifi.h"

typedef struct {
    bool enabled;
    bool connecting;
    bool associated;
    bool retry_pending;
    bool apply_pending;
    bool apply_failed;
    esp_ip4_addr_t ip;
    uint32_t retry_in_sec;
    uint32_t failure_streak;
    uint32_t connect_attempts;
    uint32_t disconnect_events;
    uint32_t connection_generation;
    uint64_t last_disconnect_ms;
    uint8_t last_disconnect_reason;
} station_uplink_status_t;

bool station_uplink_load(wifi_config_t *config);
esp_err_t station_uplink_register_events(bool configured);
void station_uplink_unregister_events(void);
bool station_uplink_request_apply(void);
station_uplink_status_t station_uplink_status(void);

#endif
