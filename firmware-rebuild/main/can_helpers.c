#include "can_helpers.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#define HELPER_WINDOW_US 2500000LL

static portMUX_TYPE helpers_lock = portMUX_INITIALIZER_UNLOCKED;
static can_helpers_state_t hstate;

static int64_t ts_limit_a_us = 0;
static uint8_t raw_limit_a = 0;
static int64_t ts_limit_b_us = 0;
static uint8_t raw_limit_b = 0;

static bool deb_346_seen = false;
static uint8_t deb_346_cand = 0xFFu;
static uint8_t deb_346_streak = 0u;
static int64_t deb_346_last_us = 0;

static uint8_t map_346_state(uint8_t raw)
{
    switch (raw) {
        case 0u: return 1u;
        case 1u: return 2u;
        case 2u: return 3u;
        case 3u: return 4u;
        case 4u: return 2u;
        default: return 1u;
    }
}

void can_helpers_init(void)
{
    taskENTER_CRITICAL(&helpers_lock);
    memset(&hstate, 0, sizeof(hstate));
    ts_limit_a_us = 0;
    raw_limit_a = 0;
    ts_limit_b_us = 0;
    raw_limit_b = 0;
    deb_346_seen = false;
    deb_346_cand = 0xFFu;
    deb_346_streak = 0u;
    deb_346_last_us = 0;
    taskEXIT_CRITICAL(&helpers_lock);
}

bool can_helper_3ee_process(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data,
                            int64_t ts_us, bool target_active, uint8_t target_kph,
                            can_tx_frame_t *tx_out)
{
    if (bus != 0u || data == NULL || dlc > 8u) {
        return false;
    }

    if (id == 0x257u && dlc >= 3u) {
        uint16_t raw12 = (uint16_t)(((uint16_t)data[2] << 4) | ((uint16_t)data[1] >> 4));
        int16_t signed_val = (int16_t)(raw12 - 500u);
        taskENTER_CRITICAL(&helpers_lock);
        hstate.val_257_valid = true;
        hstate.val_257_scaled = (int32_t)signed_val * 8;
        hstate.ts_257_us = ts_us;
        taskEXIT_CRITICAL(&helpers_lock);
        return false;
    }

    taskENTER_CRITICAL(&helpers_lock);
    if (id == 0x2F8u && dlc >= 7u) {
        raw_limit_a = (uint8_t)(data[6] & 0x1Fu);
        ts_limit_a_us = ts_us;
    } else if ((id == 0x39Bu && dlc >= 7u) || (id == 0x399u && dlc >= 2u)) {
        raw_limit_b = (uint8_t)(data[1] & 0x1Fu);
        ts_limit_b_us = ts_us;
    } else if (id == 0x045u && dlc >= 2u) {
        uint8_t nib = (uint8_t)(data[1] >> 5);
        hstate.lever_state_045 = (nib < 2u) ? 2u : ((nib == 2u) ? 1u : 0u);
    }

    bool a_ok = (ts_limit_a_us > 0) && ((ts_us - ts_limit_a_us) <= HELPER_WINDOW_US) &&
                (raw_limit_a >= 1u && raw_limit_a <= 30u);
    bool b_ok = (ts_limit_b_us > 0) && ((ts_us - ts_limit_b_us) <= HELPER_WINDOW_US) &&
                (raw_limit_b >= 1u && raw_limit_b <= 30u);
    if (a_ok) {
        hstate.speed_limit_valid = true;
        hstate.speed_limit_kph = (uint16_t)raw_limit_a * 5u;
    } else if (b_ok) {
        hstate.speed_limit_valid = true;
        hstate.speed_limit_kph = (uint16_t)raw_limit_b * 5u;
    } else if (id == 0x2F8u || id == 0x39Bu || id == 0x399u) {
        hstate.speed_limit_valid = false;
        hstate.speed_limit_kph = 0u;
    }
    uint16_t limit_kph = hstate.speed_limit_kph;
    bool limit_valid = hstate.speed_limit_valid;
    taskEXIT_CRITICAL(&helpers_lock);

    if (tx_out == NULL || !target_active) {
        return false;
    }

    if (id == 0x3EEu && dlc == 8u && (data[0] & 0x07u) == 0u) {
        if (!limit_valid && (data[4] & 0x40u) == 0u) {
            return false;
        }
        tx_out->id = 0x3EEu;
        tx_out->dlc = 8u;
        tx_out->bus = 0u;
        memcpy(tx_out->data, data, 8);

        uint8_t mode_bits = 1u;
        tx_out->data[6] = (uint8_t)((mode_bits << 1) | (data[6] & 0xF9u));
        tx_out->data[5] = (uint8_t)(data[5] | 0x40u);

        if (target_kph > 0u && limit_valid) {
            uint16_t diff = (limit_kph > target_kph) ? (uint16_t)(limit_kph - target_kph) : 0u;
            if (diff > 0x21u) {
                diff = 0x21u;
            }
            // Per FUN_ram_480fd3d8 (uStack_f0 |= 0x00400080, little-endian data[3..6]):
            // bit7 of data[3] (0x80) and bit6 of data[5] (0x40) are set; data[4] is preserved untouched.
            tx_out->data[3] = (uint8_t)((((uint8_t)diff + 0x1Eu) * 2u) | (data[3] & 0x01u) | 0x80u);
            tx_out->data[5] = (uint8_t)((data[5] & 0xFCu) | 0x01u | 0x40u);
            uint16_t ratio = (uint16_t)((diff * 100u + (target_kph - 1u)) / target_kph);
            if (ratio > 0x3Fu) {
                ratio = 0x3Fu;
            }
            tx_out->data[7] = (uint8_t)((uint8_t)ratio | (data[7] & 0xC0u));
        }
        return memcmp(tx_out->data, data, 8) != 0;
    }

    if (id == 0x3E8u && dlc >= 5u && dlc <= 8u) {
        tx_out->id = 0x3E8u;
        tx_out->dlc = dlc;
        tx_out->bus = 0u;
        memcpy(tx_out->data, data, dlc);
        if (dlc < 8u) {
            memset(tx_out->data + dlc, 0, 8u - dlc);
        }
        tx_out->data[4] = (uint8_t)(data[4] | 0x80u);
        return tx_out->data[4] != data[4];
    }

    return false;
}

void can_helper_255_process(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data, int64_t ts_us)
{
    (void)ts_us;
    if (data == NULL || dlc != 4u) {
        return;
    }
    taskENTER_CRITICAL(&helpers_lock);
    if (id == 0x255u && (bus == 1u || bus == 2u)) {
        memcpy(hstate.payload_255, data, 4);
        hstate.payload_255_valid = true;
        hstate.seq_255 = (hstate.seq_255 + 1u == 0u) ? 1u : (hstate.seq_255 + 1u);
    } else if (id == 0x12Bu && bus == 2u) {
        memcpy(hstate.payload_12b, data, 4);
        hstate.payload_12b_valid = true;
        hstate.seq_12b = (hstate.seq_12b + 1u == 0u) ? 1u : (hstate.seq_12b + 1u);
    }
    taskEXIT_CRITICAL(&helpers_lock);
}

void can_helper_346_process(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data, int64_t ts_us)
{
    if (bus != 0u || id != 0x346u || dlc != 8u || data == NULL) {
        return;
    }
    uint8_t sample = (uint8_t)((data[0] >> 4) & 0x07u);
    if (sample > 4u) {
        return;
    }

    taskENTER_CRITICAL(&helpers_lock);
    if (deb_346_seen && ((ts_us - deb_346_last_us) > HELPER_WINDOW_US)) {
        if (!hstate.state_346_confirmed || deb_346_cand != hstate.state_346_raw || deb_346_streak != 3u) {
            deb_346_cand = 0xFFu;
            deb_346_streak = 0u;
        }
    }

    deb_346_last_us = ts_us;
    deb_346_seen = true;

    if (deb_346_cand == sample) {
        if (deb_346_streak < 3u) {
            deb_346_streak++;
        }
        if (deb_346_streak == 3u) {
            if (!hstate.state_346_confirmed || hstate.state_346_raw != sample) {
                hstate.state_346_raw = sample;
                hstate.state_346_mapped = map_346_state(sample);
                hstate.state_346_confirmed = true;
                hstate.state_346_changes++;
            }
        }
    } else {
        deb_346_cand = sample;
        deb_346_streak = 1u;
        hstate.state_346_changes++;
    }
    taskEXIT_CRITICAL(&helpers_lock);
}

can_helpers_state_t can_helpers_snapshot(void)
{
    can_helpers_state_t snap;
    taskENTER_CRITICAL(&helpers_lock);
    snap = hstate;
    taskEXIT_CRITICAL(&helpers_lock);
    return snap;
}
