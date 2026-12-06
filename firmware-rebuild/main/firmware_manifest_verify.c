#include "firmware_manifest_verify.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>

#define TAG "ota_sig"
#define OTA_SEC_NVS_NS "p4_ota_sec"

static portMUX_TYPE sec_lock = portMUX_INITIALIZER_UNLOCKED;
static char pub_pem[1024];
static firmware_manifest_sec_t sec_state = {
    .key_provisioned = false,
    .signature_checked = false,
    .signature_valid = false,
    .madrid_supported = false,
    .madrid_preinstalled = false,
    .madrid_state = "unprovisioned",
};

void firmware_manifest_verify_init(void)
{
    nvs_handle_t h;
    if (nvs_open(OTA_SEC_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(pub_pem);
        if (nvs_get_str(h, "pub_pem", pub_pem, &len) == ESP_OK && len > 32) {
            sec_state.key_provisioned = true;
        }
        uint8_t m_pre = 0;
        if (nvs_get_u8(h, "madrid_pre", &m_pre) == ESP_OK) {
            sec_state.madrid_preinstalled = (m_pre != 0);
            if (m_pre != 0) {
                snprintf(sec_state.madrid_state, sizeof(sec_state.madrid_state), "preinstalled");
            }
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "OTA manifest security init (key_provisioned=%s)",
             sec_state.key_provisioned ? "true" : "false");
}

bool firmware_manifest_verify_signature(const uint8_t *payload, size_t payload_len,
                                        const char *sig_b64, bool *sig_checked_out)
{
    if (sig_checked_out != NULL) {
        *sig_checked_out = false;
    }
    if (payload == NULL || payload_len == 0) {
        return false;
    }

    taskENTER_CRITICAL(&sec_lock);
    bool has_key = sec_state.key_provisioned;
    taskEXIT_CRITICAL(&sec_lock);

    if (!has_key) {
        return true;  // No public key provisioned; caller relies on TLS + SHA-256 checks
    }
    if (sig_b64 == NULL || sig_b64[0] == '\0') {
        if (sig_checked_out != NULL) *sig_checked_out = true;
        taskENTER_CRITICAL(&sec_lock);
        sec_state.signature_checked = true;
        sec_state.signature_valid = false;
        taskEXIT_CRITICAL(&sec_lock);
        return false;
    }

    uint8_t sig_raw[512];
    size_t sig_len = 0;
    if (mbedtls_base64_decode(sig_raw, sizeof(sig_raw), &sig_len,
                              (const unsigned char *)sig_b64, strlen(sig_b64)) != 0 || sig_len == 0) {
        if (sig_checked_out != NULL) *sig_checked_out = true;
        return false;
    }

    uint8_t digest[32];
    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md_info == NULL || mbedtls_md(md_info, payload, payload_len, digest) != 0) {
        return false;
    }

    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    bool ok = false;
    if (mbedtls_pk_parse_public_key(&pk, (const unsigned char *)pub_pem, strlen(pub_pem) + 1) == 0) {
        ok = (mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, digest, sizeof(digest), sig_raw, sig_len) == 0);
    }
    mbedtls_pk_free(&pk);

    if (sig_checked_out != NULL) *sig_checked_out = true;
    taskENTER_CRITICAL(&sec_lock);
    sec_state.signature_checked = true;
    sec_state.signature_valid = ok;
    taskEXIT_CRITICAL(&sec_lock);
    return ok;
}

void firmware_manifest_set_madrid_state(bool supported, bool preinstalled, const char *state)
{
    taskENTER_CRITICAL(&sec_lock);
    sec_state.madrid_supported = supported;
    sec_state.madrid_preinstalled = preinstalled;
    if (state != NULL) {
        snprintf(sec_state.madrid_state, sizeof(sec_state.madrid_state), "%s", state);
    }
    taskEXIT_CRITICAL(&sec_lock);
}

firmware_manifest_sec_t firmware_manifest_sec_snapshot(void)
{
    firmware_manifest_sec_t snap;
    taskENTER_CRITICAL(&sec_lock);
    snap = sec_state;
    taskEXIT_CRITICAL(&sec_lock);
    return snap;
}
