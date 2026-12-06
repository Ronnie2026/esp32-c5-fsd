#include "station_uplink.h"

#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "wifi_scan.h"
#include "wifi_provisioning.h"
#include "management_network.h"

static const char *const TAG = "station_uplink";
ESP_EVENT_DEFINE_BASE(STATION_RETRY_EVENT);

static portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;
static station_uplink_status_t status;
static uint64_t next_retry_ms;
static esp_timer_handle_t retry_timer;
static bool events_registered;
static bool apply_requested;
static bool apply_in_progress;
static uint64_t wait_disconnect_until_ms;

static uint64_t uptime_ms(void)
{
    return (uint64_t)esp_timer_get_time() / 1000;
}

static esp_err_t read_station_config(wifi_config_t *config, bool *enabled)
{
    wifi_credentials_t credentials = {0};
    esp_err_t error = wifi_credentials_load(&credentials, enabled);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (error != ESP_OK || !*enabled) {
        return error;
    }
    *config = (wifi_config_t){0};
    memcpy(config->sta.ssid, credentials.ssid, strlen(credentials.ssid));
    memcpy(config->sta.password, credentials.password, strlen(credentials.password));
    config->sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    return ESP_OK;
}

bool station_uplink_load(wifi_config_t *config)
{
    bool enabled = false;
    return read_station_config(config, &enabled) == ESP_OK && enabled;
}

static void schedule_retry(bool disconnected, uint8_t reason)
{
    uint64_t now = uptime_ms();
    portENTER_CRITICAL(&status_lock);
    if (!status.enabled) {
        portEXIT_CRITICAL(&status_lock);
        return;
    }
    status.ip.addr = 0;
    status.associated = false;
    status.connecting = false;
    if (status.failure_streak < UINT32_MAX) {
        status.failure_streak++;
    }
    if (disconnected) {
        status.last_disconnect_ms = now;
        status.last_disconnect_reason = reason;
    }
    uint32_t seconds = status.failure_streak >= 6 ? 60 : 1U << status.failure_streak;
    next_retry_ms = now + (uint64_t)seconds * 1000;
    portEXIT_CRITICAL(&status_lock);
}

static void connect_station(void)
{
    portENTER_CRITICAL(&status_lock);
    if (!status.enabled || status.connecting || status.associated || apply_requested) {
        portEXIT_CRITICAL(&status_lock);
        return;
    }
    status.connecting = true;
    if (status.connect_attempts != UINT32_MAX) ++status.connect_attempts;
    next_retry_ms = 0;
    portEXIT_CRITICAL(&status_lock);

    esp_err_t error = esp_wifi_connect();
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "STA connect failed: %s", esp_err_to_name(error));
        schedule_retry(false, 0);
    }
}

static bool retry_due(void)
{
    if (wifi_scan_active() || management_network_ap_update_pending()) {
        return false;
    }
    uint64_t now = uptime_ms();
    portENTER_CRITICAL(&status_lock);
    bool due = events_registered &&
        ((apply_requested && now >= wait_disconnect_until_ms) ||
         (!apply_requested && status.enabled && next_retry_ms != 0 && now >= next_retry_ms));
    portEXIT_CRITICAL(&status_lock);
    return due;
}

bool station_uplink_request_apply(void)
{
    portENTER_CRITICAL(&status_lock);
    bool accepted = events_registered;
    if (accepted) {
        apply_requested = true;
        status.apply_failed = false;
    }
    portEXIT_CRITICAL(&status_lock);
    return accepted;
}

static bool apply_station_settings(void)
{
    uint64_t now = uptime_ms();
    portENTER_CRITICAL(&status_lock);
    if (!apply_requested) {
        portEXIT_CRITICAL(&status_lock);
        return false;
    }
    bool disconnect = status.connecting || status.associated;
    status.enabled = false;
    status.ip.addr = 0;
    status.connecting = false;
    status.associated = false;
    status.failure_streak = 0;
    next_retry_ms = 0;
    if (disconnect) {
        wait_disconnect_until_ms = now + 2000;
    } else {
        apply_requested = false;
        apply_in_progress = true;
        wait_disconnect_until_ms = 0;
    }
    portEXIT_CRITICAL(&status_lock);
    if (disconnect) {
        esp_wifi_disconnect();
        return true;
    }

    wifi_config_t config;
    bool enabled = false;
    bool applied = read_station_config(&config, &enabled) == ESP_OK &&
        (!enabled || esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK);
    portENTER_CRITICAL(&status_lock);
    status.enabled = applied && enabled;
    apply_in_progress = false;
    status.apply_failed = !applied && !apply_requested;
    bool connect = status.enabled && !apply_requested;
    portEXIT_CRITICAL(&status_lock);
    if (connect) {
        connect_station();
    } else if (!applied) {
        ESP_LOGW(TAG, "STA settings saved but could not be applied");
    }
    return true;
}

static void check_retry_timer(void *argument)
{
    if (retry_due()) {
        esp_event_post(STATION_RETRY_EVENT, 0, NULL, 0, 0);
    }
}

static void handle_station_event(void *context, esp_event_base_t base, int32_t event, void *data)
{
    if (base == STATION_RETRY_EVENT) {
        if (retry_due() && !apply_station_settings()) {
            connect_station();
        }
    } else if (base == WIFI_EVENT && event == WIFI_EVENT_STA_START) {
        connect_station();
    } else if (base == WIFI_EVENT && event == WIFI_EVENT_STA_DISCONNECTED) {
        portENTER_CRITICAL(&status_lock);
        wait_disconnect_until_ms = 0;
        if (status.disconnect_events != UINT32_MAX) ++status.disconnect_events;
        portEXIT_CRITICAL(&status_lock);
        const wifi_event_sta_disconnected_t *disconnected = data;
        schedule_retry(true, disconnected != NULL ? disconnected->reason : 0);
    } else if (base == WIFI_EVENT && event == WIFI_EVENT_STA_CONNECTED) {
        portENTER_CRITICAL(&status_lock);
        status.connecting = false;
        status.associated = status.enabled;
        if (status.associated) ++status.connection_generation;
        next_retry_ms = 0;
        portEXIT_CRITICAL(&status_lock);
    } else if (base == WIFI_EVENT && event == WIFI_EVENT_STA_STOP) {
        portENTER_CRITICAL(&status_lock);
        status.ip.addr = 0;
        status.connecting = false;
        status.associated = false;
        next_retry_ms = 0;
        portEXIT_CRITICAL(&status_lock);
    } else if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP && data != NULL) {
        const ip_event_got_ip_t *got_ip = data;
        portENTER_CRITICAL(&status_lock);
        if (status.enabled && status.associated) {
            status.ip = got_ip->ip_info.ip;
            status.failure_streak = 0;
        }
        portEXIT_CRITICAL(&status_lock);
    } else if (base == IP_EVENT && event == IP_EVENT_STA_LOST_IP) {
        portENTER_CRITICAL(&status_lock);
        status.ip.addr = 0;
        portEXIT_CRITICAL(&status_lock);
    }
}

esp_err_t station_uplink_register_events(bool configured)
{
    esp_err_t error = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  handle_station_event, NULL);
    if (error != ESP_OK) {
        return error;
    }
    error = esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, handle_station_event, NULL);
    if (error != ESP_OK) {
        esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, handle_station_event);
        return error;
    }
    error = esp_event_handler_register(STATION_RETRY_EVENT, 0, handle_station_event, NULL);
    if (error != ESP_OK) {
        esp_event_handler_unregister(IP_EVENT, ESP_EVENT_ANY_ID, handle_station_event);
        esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, handle_station_event);
        return error;
    }
    const esp_timer_create_args_t timer_config = {
        .callback = check_retry_timer,
        .name = "sta_retry",
        .skip_unhandled_events = true,
    };
    error = esp_timer_create(&timer_config, &retry_timer);
    if (error == ESP_OK) {
        error = esp_timer_start_periodic(retry_timer, 500000);
    }
    if (error != ESP_OK) {
        station_uplink_unregister_events();
        return error;
    }
    portENTER_CRITICAL(&status_lock);
    events_registered = true;
    status.enabled = configured;
    portEXIT_CRITICAL(&status_lock);
    return error;
}

void station_uplink_unregister_events(void)
{
    portENTER_CRITICAL(&status_lock);
    status = (station_uplink_status_t){0};
    next_retry_ms = 0;
    events_registered = false;
    apply_requested = false;
    apply_in_progress = false;
    wait_disconnect_until_ms = 0;
    portEXIT_CRITICAL(&status_lock);
    if (retry_timer != NULL) {
        esp_timer_stop(retry_timer);
        esp_timer_delete(retry_timer);
        retry_timer = NULL;
    }
    esp_event_handler_unregister(STATION_RETRY_EVENT, 0, handle_station_event);
    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, handle_station_event);
    esp_event_handler_unregister(IP_EVENT, ESP_EVENT_ANY_ID, handle_station_event);
}

station_uplink_status_t station_uplink_status(void)
{
    uint64_t now = uptime_ms();
    portENTER_CRITICAL(&status_lock);
    station_uplink_status_t snapshot = status;
    snapshot.retry_pending = next_retry_ms != 0;
    snapshot.apply_pending = apply_requested || apply_in_progress;
    if (next_retry_ms > now) {
        snapshot.retry_in_sec = (uint32_t)((next_retry_ms - now + 999) / 1000);
    }
    portEXIT_CRITICAL(&status_lock);
    return snapshot;
}
