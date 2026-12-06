#include "management_network.h"

#include <stdatomic.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "esp_check.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "firmware_upload.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "station_uplink.h"
#include "wifi_scan.h"
#include "json_text.h"
#include "wifi_provisioning.h"

static const char *const TAG = "management_network";
static atomic_bool ap_running;
static atomic_bool ap_update_pending;
static atomic_int ap_update_result;
static char pending_ap_password[64];
static const unsigned management_channel = 1;
static const int64_t ap_idle_us = 300000000;
static const int64_t ap_retry_us = 5000000;
static atomic_bool ap_client_joined;
static atomic_bool ap_check_queued;
// The HTTP server task owns these fields after the routes are registered.
static bool ap_auto_off_available;
static bool ap_auto_off_enabled;
static bool ap_disabled_automatically;
static int64_t ap_disable_at_us;
static int64_t ap_restore_at_us;
static uint64_t ap_last_sta_disconnect_ms;
static const char *ap_auto_off_error;

enum { AP_UPDATE_OK, AP_UPDATE_ROLLED_BACK, AP_UPDATE_ROLLBACK_FAILED };

static esp_err_t persist_ap_password(const char *password)
{
    nvs_handle_t settings;
    esp_err_t error = nvs_open("p4_mgmt", NVS_READWRITE, &settings);
    if (error != ESP_OK) return error;
    error = nvs_set_str(settings, "ap_password", password);
    if (error == ESP_OK) error = nvs_commit(settings);
    nvs_close(settings);
    return error;
}

static void apply_ap_password(void *argument)
{
    vTaskDelay(pdMS_TO_TICKS(750));
    wifi_config_t previous;
    esp_err_t error = esp_wifi_get_config(WIFI_IF_AP, &previous);
    int result = AP_UPDATE_ROLLED_BACK;
    if (error == ESP_OK) {
        wifi_config_t next = previous;
        memset(next.ap.password, 0, sizeof(next.ap.password));
        memcpy(next.ap.password, pending_ap_password, strlen(pending_ap_password));
        next.ap.authmode = WIFI_AUTH_WPA2_PSK;
        error = esp_wifi_set_config(WIFI_IF_AP, &next);
        if (error == ESP_OK) {
            error = persist_ap_password(pending_ap_password);
            if (error == ESP_OK) {
                result = AP_UPDATE_OK;
                esp_wifi_deauth_sta(0);
            } else if (esp_wifi_set_config(WIFI_IF_AP, &previous) != ESP_OK) {
                result = AP_UPDATE_ROLLBACK_FAILED;
            }
        }
    }
    memset(pending_ap_password, 0, sizeof(pending_ap_password));
    atomic_store(&ap_update_result, result);
    atomic_store(&ap_update_pending, false);
    vTaskDelete(NULL);
}

esp_err_t management_network_queue_ap_password(const char *password)
{
    size_t length = strnlen(password, sizeof(pending_ap_password));
    if (length < 8 || length >= sizeof(pending_ap_password)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!atomic_load(&ap_running) || wifi_scan_active() ||
        atomic_exchange(&ap_update_pending, true)) {
        return ESP_ERR_INVALID_STATE;
    }
    memcpy(pending_ap_password, password, length + 1);
    atomic_store(&ap_update_result, AP_UPDATE_OK);
    if (xTaskCreate(apply_ap_password, "ap_password", 4608, NULL, 3, NULL) != pdPASS) {
        memset(pending_ap_password, 0, sizeof(pending_ap_password));
        atomic_store(&ap_update_pending, false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool management_network_ap_update_pending(void)
{
    return atomic_load(&ap_update_pending);
}

bool management_network_ap_is_running(void)
{
    return atomic_load(&ap_running);
}

static void handle_ap_event(void *context, esp_event_base_t base, int32_t event_id, void *payload)
{
    if (event_id == WIFI_EVENT_AP_START || event_id == WIFI_EVENT_AP_STOP) {
        atomic_store(&ap_running, event_id == WIFI_EVENT_AP_START);
    } else if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        atomic_store(&ap_client_joined, true);
    }
}

static void check_ap_auto_off(void *argument)
{
    atomic_store(&ap_check_queued, false);
    if (!ap_auto_off_enabled && !ap_disabled_automatically) return;

    station_uplink_status_t sta = station_uplink_status();
    bool online = sta.enabled && sta.associated && sta.ip.addr != 0 && !sta.apply_pending;
    int64_t now = esp_timer_get_time();
    if (ap_disabled_automatically) {
        if ((ap_auto_off_enabled && online) || now < ap_restore_at_us) return;
        if (esp_wifi_set_mode(WIFI_MODE_APSTA) == ESP_OK) {
            ap_disabled_automatically = false;
            ap_restore_at_us = 0;
            ap_auto_off_error = NULL;
        } else {
            ap_restore_at_us = now + ap_retry_us;
            ap_auto_off_error = "ap_restore_failed";
        }
        return;
    }

    if (!online || !management_network_ap_is_running() || wifi_scan_active() ||
        management_network_ap_update_pending() || firmware_upload_busy()) {
        ap_disable_at_us = 0;
        return;
    }
    wifi_sta_list_t clients;
    bool joined = atomic_exchange(&ap_client_joined, false);
    if (esp_wifi_ap_get_sta_list(&clients) != ESP_OK || clients.num != 0) {
        ap_disable_at_us = 0;
        return;
    }
    if (joined || ap_disable_at_us == 0 || sta.last_disconnect_ms != ap_last_sta_disconnect_ms) {
        ap_disable_at_us = now + ap_idle_us;
        ap_last_sta_disconnect_ms = sta.last_disconnect_ms;
    }
    if (now < ap_disable_at_us) return;

    // Recheck the uplink and AP join event after the radio query.
    sta = station_uplink_status();
    if (!sta.enabled || !sta.associated || sta.ip.addr == 0 || sta.apply_pending ||
        sta.last_disconnect_ms != ap_last_sta_disconnect_ms || atomic_load(&ap_client_joined)) {
        ap_disable_at_us = 0;
        return;
    }
    if (esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK) {
        ap_disabled_automatically = true;
        ap_disable_at_us = 0;
        ap_auto_off_error = NULL;
    } else {
        ap_disable_at_us = now + ap_retry_us;
        ap_auto_off_error = "ap_disable_failed";
    }
}

static void queue_ap_check(void *server)
{
    if (!atomic_exchange(&ap_check_queued, true) &&
        httpd_queue_work(server, check_ap_auto_off, NULL) != ESP_OK) {
        atomic_store(&ap_check_queued, false);
    }
}

void management_network_start_ap_auto_off(httpd_handle_t server)
{
    nvs_handle_t settings;
    uint8_t enabled = 0;
    if (nvs_open("p4_mgmt", NVS_READONLY, &settings) == ESP_OK) {
        if (nvs_get_u8(settings, "ap_auto_off", &enabled) != ESP_OK) enabled = 0;
        nvs_close(settings);
    }
    ap_auto_off_enabled = enabled == 1;
    ap_auto_off_available = true;
    esp_timer_handle_t timer;
    const esp_timer_create_args_t args = {
        .callback = queue_ap_check, .arg = server,
        .name = "ap_auto_off", .skip_unhandled_events = true,
    };
    esp_err_t error = esp_timer_create(&args, &timer);
    if (error == ESP_OK) {
        error = esp_timer_start_periodic(timer, 1000000);
        if (error != ESP_OK) esp_timer_delete(timer);
    }
    if (error != ESP_OK) {
        ap_auto_off_enabled = false;
        ap_auto_off_available = false;
        ESP_LOGW(TAG, "AP auto-off unavailable: %s", esp_err_to_name(error));
    }
}

esp_err_t management_network_set_ap_auto_off(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Unexpected origin");
    }
    if (!ap_auto_off_available || firmware_upload_busy()) {
        esp_err_t error = httpd_resp_set_status(request, "503 Service Unavailable");
        return error == ESP_OK ? httpd_resp_sendstr(request, "AP setting unavailable") : error;
    }
    char body[sizeof("enabled=0") - 1];
    if (request->content_len != sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected enabled=0 or enabled=1");
    }
    size_t received = 0;
    while (received < sizeof(body)) {
        int count = httpd_req_recv(request, body + received, sizeof(body) - received);
        if (count <= 0) return ESP_FAIL;
        received += count;
    }
    char value = body[sizeof(body) - 1];
    if (memcmp(body, "enabled=", sizeof(body) - 1) != 0 || (value != '0' && value != '1')) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected enabled=0 or enabled=1");
    }

    bool enabled = value == '1';
    nvs_handle_t settings;
    esp_err_t error = nvs_open("p4_mgmt", NVS_READWRITE, &settings);
    if (error == ESP_OK) {
        error = nvs_set_u8(settings, "ap_auto_off", enabled);
        if (error == ESP_OK) error = nvs_commit(settings);
        nvs_close(settings);
    }
    if (error != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Unable to save settings");
    }
    ap_auto_off_enabled = enabled;
    ap_disable_at_us = 0;
    ap_restore_at_us = 0;
    ap_auto_off_error = NULL;
    error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, enabled ?
        "{\"ok\":true,\"apAutoOffEnabled\":true}" : "{\"ok\":true,\"apAutoOffEnabled\":false}") : error;
}

static int format_station_radio(char *output, size_t capacity, station_uplink_status_t *sta)
{
    // The management HTTP task is the only reader and writer of the radio sample.
    static wifi_ap_record_t radio;
    static uint32_t radio_generation;
    static int64_t sampled_us = -1;
    static bool valid;
    if (!sta->associated || sta->apply_pending || wifi_scan_active()) {
        sampled_us = -1;
    } else {
        int64_t now = esp_timer_get_time();
        if (sampled_us < 0 || now - sampled_us >= 2000000 || radio_generation != sta->connection_generation) {
            radio_generation = sta->connection_generation;
            valid = esp_wifi_sta_get_ap_info(&radio) == ESP_OK;
            sampled_us = esp_timer_get_time();
            *sta = station_uplink_status();
            if (!sta->associated || sta->apply_pending || radio_generation != sta->connection_generation) {
                sampled_us = -1;
            }
        }
    }
    if (sampled_us < 0 || !valid) {
        return snprintf(output, capacity, "\"connectedSsid\":\"\",\"staBssid\":null,\"staChannel\":null,"
                        "\"staBand\":null,\"rssi\":null,\"radioSampleAgeMs\":null");
    }

    char ssid[JSON_TEXT32_CAPACITY];
    json_escape_text32(radio.ssid, ssid);
    unsigned channel = radio.primary;
    char channel_field[8] = "null";
    const char *band = "null";
    if ((channel >= 1 && channel <= 14) || channel >= 36) {
        band = channel <= 14 ? "\"2g\"" : "\"5g\"";
        snprintf(channel_field, sizeof(channel_field), "%u", channel);
    }
    return snprintf(output, capacity,
        "\"connectedSsid\":\"%s\",\"staBssid\":\"%02x:%02x:%02x:%02x:%02x:%02x\","
        "\"staChannel\":%s,\"staBand\":%s,\"rssi\":%d,\"radioSampleAgeMs\":%" PRIu64,
        ssid, (unsigned)radio.bssid[0], (unsigned)radio.bssid[1], (unsigned)radio.bssid[2],
        (unsigned)radio.bssid[3], (unsigned)radio.bssid[4], (unsigned)radio.bssid[5],
        channel_field, band, (int)radio.rssi, (uint64_t)(esp_timer_get_time() - sampled_us) / 1000);
}

esp_err_t management_network_status_handler(httpd_req_t *request)
{
    bool running = management_network_ap_is_running();
    unsigned clients = 0;
    uint8_t channel = 0;
    if (running) {
        wifi_sta_list_t list;
        if (esp_wifi_ap_get_sta_list(&list) == ESP_OK) {
            clients = (unsigned)list.num;
        }
        wifi_second_chan_t secondary;
        esp_wifi_get_channel(&channel, &secondary);
    }
    char ssid[JSON_TEXT32_CAPACITY];
    json_escape_text32((const uint8_t *)CONFIG_P4_MANAGEMENT_AP_SSID, ssid);
    wifi_configuration_status_t configuration = wifi_provisioning_status();
    char saved_ssid[JSON_TEXT32_CAPACITY];
    json_escape_text32((const uint8_t *)configuration.saved_ssid, saved_ssid);
    station_uplink_status_t sta = station_uplink_status();
    char radio_json[384];
    int radio_length = format_station_radio(radio_json, sizeof(radio_json), &sta);
    if (radio_length < 0 || (size_t)radio_length >= sizeof(radio_json)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Wi-Fi status unavailable");
    }
    bool online = sta.associated && sta.ip.addr != 0;
    char ip[16] = {0};
    if (online) {
        esp_ip4addr_ntoa(&sta.ip, ip, sizeof(ip));
    }
    const char *phase = "disabled";
    if (sta.enabled) {
        phase = sta.retry_pending ? "backoff" : "idle";
    }
    if (sta.connecting) {
        phase = "connecting";
    }
    if (sta.associated) {
        phase = online ? "online" : "associated";
    }
    if (sta.apply_pending) {
        phase = sta.associated ? "disconnecting" : "queued";
    }
    int64_t remaining_us = ap_disable_at_us - esp_timer_get_time();
    unsigned remaining_sec = remaining_us > 0 ? (unsigned)((remaining_us + 999999) / 1000000) : 0;
    char body[1536];
    int length = snprintf(body, sizeof(body),
        "{\"connected\":%s,\"connecting\":%s,\"enabled\":%s,\"ip\":\"%s\","
        "\"connectionState\":\"%s\",\"apRunning\":%s,\"apClients\":%u,"
        "\"configurationState\":\"%s\",\"configurationGeneration\":%" PRIu32 ","
        "\"configurationGenerationScope\":\"boot_session\","
        "\"applyPending\":%s,\"applyFailed\":%s,\"apRestartPending\":%s,"
        "\"apDefaultPasswordAvailable\":%s,"
        "\"apAutoOffAvailable\":%s,\"apAutoOffEnabled\":%s,\"apDisableInSec\":%u,"
        "\"retryInSec\":%" PRIu32 ",\"failureStreak\":%" PRIu32 ","
        "\"connectAttempts\":%" PRIu32 ",\"disconnectEvents\":%" PRIu32 ",\"connectionGeneration\":%" PRIu32 ","
        "\"lastDisconnectAtMs\":%" PRIu64 ",\"lastDisconnectReason\":%u,"
        "\"savedSsid\":\"%s\",\"apSsid\":\"%s\",\"apBand\":\"%s\",\"apChannel\":%u,\"dualBand\":true,%s",
        online ? "true" : "false", sta.connecting ? "true" : "false",
        sta.enabled ? "true" : "false", ip, phase,
        running ? "true" : "false", clients,
        configuration.state, configuration.generation,
        sta.apply_pending ? "true" : "false", sta.apply_failed ? "true" : "false",
        atomic_load(&ap_update_pending) ? "true" : "false",
        wifi_provisioning_has_default_ap_password() ? "true" : "false",
        ap_auto_off_available ? "true" : "false", ap_auto_off_enabled ? "true" : "false", remaining_sec,
        sta.retry_in_sec, sta.failure_streak, sta.connect_attempts, sta.disconnect_events,
        sta.connection_generation, sta.last_disconnect_ms,
        (unsigned)sta.last_disconnect_reason, saved_ssid, ssid,
        channel == 0 ? "" : (channel <= 14 ? "2g" : "5g"), (unsigned)channel, radio_json);
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Wi-Fi status unavailable");
    }
    ESP_RETURN_ON_ERROR(httpd_resp_set_type(request, "application/json"), TAG, "Set response type");
    ESP_RETURN_ON_ERROR(httpd_resp_send_chunk(request, body, length), TAG, "Send Wi-Fi status");
    int update_result = atomic_load(&ap_update_result);
    const char *update_error = update_result == AP_UPDATE_ROLLBACK_FAILED ? "ap_rollback_failed" :
        update_result == AP_UPDATE_ROLLED_BACK ? "ap_config_rolled_back" : ap_auto_off_error;
    return wifi_scan_send_status(request, update_error);
}

static esp_err_t read_provisioned_password(char *password, size_t capacity)
{
    ESP_RETURN_ON_ERROR(nvs_flash_init(), TAG, "Initialize NVS");
    nvs_handle_t settings;
    esp_err_t error = nvs_open("p4_mgmt", NVS_READONLY, &settings);
    if (error != ESP_OK) {
        return error;
    }
    error = nvs_get_str(settings, "ap_password", password, &capacity);
    nvs_close(settings);
    return error;
}

static esp_err_t set_management_ip(esp_netif_t *interface)
{
    esp_err_t error = esp_netif_dhcps_stop(interface);
    if (error != ESP_OK && error != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        return error;
    }
    esp_netif_ip_info_t address;
    esp_netif_set_ip4_addr(&address.ip, 100, 100, 1, 1);
    address.gw = address.ip;
    esp_netif_set_ip4_addr(&address.netmask, 255, 255, 255, 0);
    ESP_RETURN_ON_ERROR(esp_netif_set_ip_info(interface, &address), TAG, "Set AP IP");
    return esp_netif_dhcps_start(interface);
}

static esp_err_t configure_station(wifi_config_t *config)
{
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), TAG, "Set AP/STA mode");
    if (config != NULL) {
        ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, config), TAG, "Set STA configuration");
    }
    return station_uplink_register_events(config != NULL);
}

esp_netif_t *management_network_start(void)
{
    const char *ssid = CONFIG_P4_MANAGEMENT_AP_SSID;
    const char *password = CONFIG_P4_MANAGEMENT_AP_PASSWORD;
    char provisioned_password[64];
    if (read_provisioned_password(provisioned_password, sizeof(provisioned_password)) == ESP_OK) {
        password = provisioned_password;
    }
    size_t ssid_length = strlen(ssid);
    size_t password_length = strlen(password);
    if (password_length == 0) {
        ESP_LOGI(TAG, "Access point disabled");
        return NULL;
    }
    wifi_config_t config = {
        .ap = {
            .channel = management_channel,
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    if (ssid_length == 0 || ssid_length > sizeof(config.ap.ssid) ||
        password_length < 8 || password_length >= sizeof(config.ap.password)) {
        ESP_LOGE(TAG, "Invalid access point SSID or passphrase length");
        return NULL;
    }
    memcpy(config.ap.ssid, ssid, ssid_length);
    config.ap.ssid_len = ssid_length;
    memcpy(config.ap.password, password, password_length);

    int link_result = esp_hosted_init();
    if (link_result != 0) {
        ESP_LOGE(TAG, "Cannot initialize Hosted transport: %d", link_result);
        return NULL;
    }
    link_result = esp_hosted_connect_to_slave();
    if (link_result != 0) {
        ESP_LOGE(TAG, "Cannot connect to C5: %d", link_result);
        esp_hosted_deinit();
        return NULL;
    }

    esp_netif_t *interface = esp_netif_create_default_wifi_ap();
    if (interface == NULL) {
        ESP_LOGE(TAG, "Cannot create access point interface");
        esp_hosted_deinit();
        return NULL;
    }
    bool wifi_initialized = false;
    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    init_config.nvs_enable = 0;
    esp_err_t error = esp_wifi_init(&init_config);
    if (error == ESP_OK) {
        wifi_initialized = true;
        error = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    }
    if (error == ESP_OK) {
        error = set_management_ip(interface);
    }
    if (error == ESP_OK) {
        error = esp_wifi_set_mode(WIFI_MODE_AP);
    }
    if (error == ESP_OK) {
        error = esp_wifi_set_config(WIFI_IF_AP, &config);
    }
    bool event_handler_registered = false;
    if (error == ESP_OK) {
        error = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, handle_ap_event, NULL);
        event_handler_registered = error == ESP_OK;
    }
    esp_netif_t *station = NULL;
    wifi_config_t station_config;
    if (error == ESP_OK) {
        bool have_station_config = station_uplink_load(&station_config);
        station = esp_netif_create_default_wifi_sta();
        if (station == NULL) {
            ESP_LOGW(TAG, "Cannot create STA interface, keeping the access point");
        } else if (configure_station(have_station_config ? &station_config : NULL) != ESP_OK) {
            esp_netif_destroy_default_wifi(station);
            station = NULL;
            error = esp_wifi_set_mode(WIFI_MODE_AP);
        }
    }
    if (error == ESP_OK) {
        error = esp_wifi_start();
        if (error != ESP_OK && station != NULL) {
            ESP_LOGW(TAG, "AP/STA startup failed, retrying with the access point only");
            station_uplink_unregister_events();
            esp_wifi_stop();
            esp_netif_destroy_default_wifi(station);
            station = NULL;
            error = esp_wifi_set_mode(WIFI_MODE_AP);
            if (error == ESP_OK) {
                error = esp_wifi_start();
            }
        }
    }
    if (error != ESP_OK) {
        if (event_handler_registered) {
            esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, handle_ap_event);
        }
        atomic_store(&ap_running, false);
        if (wifi_initialized) {
            esp_wifi_deinit();
        }
        if (station != NULL) {
            station_uplink_unregister_events();
            esp_netif_destroy_default_wifi(station);
        }
        esp_netif_destroy_default_wifi(interface);
        esp_hosted_deinit();
        ESP_LOGE(TAG, "Access point startup failed: %s", esp_err_to_name(error));
        return NULL;
    }
    ESP_LOGI(TAG, "Management access point %s at 100.100.1.1", ssid);
    return interface;
}
