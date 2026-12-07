#include "can_tx_encoder.h"

#include "can_bus.h"
#include <string.h>

static uint8_t sum_0xc0_7bytes(const uint8_t *data)
{
    uint8_t sum = 0xC0u;
    for (int i = 0; i < 7; ++i) {
        sum = (uint8_t)(sum + data[i]);
    }
    return sum;
}

bool can_tx_rewrite_frame(const can_tx_frame_t *in, can_tx_frame_t *out, uint8_t action_mask)
{
    if (in == NULL || out == NULL) {
        return false;
    }
    if (in->dlc != 8u || action_mask < 1u || action_mask > 7u) {
        return false;
    }

    *out = *in;

    // FUN_ram_48074f78 bus tag 1 -> 0-based bus 0
    if (in->bus != 1u) {
        if ((action_mask & CAN_TX_ACTION_PRIMARY) == 0u) {
            return false;
        }
        if (in->bus != 0u) {
            return false;
        }
        if (in->id != 0x350u && in->id != 0x439u && in->id != 0x43Au) {
            return false;
        }
        out->data[2] = (uint8_t)(out->data[2] & 0xFBu);
        return memcmp(out->data, in->data, 8) != 0;
    }

    // FUN_ram_48074f78 bus tag 2 -> 0-based bus 1
    if (in->id == 0x3C2u) {
        if ((in->data[0] & 0x01u) != 0u) {
            return false;
        }
        if ((action_mask & CAN_TX_ACTION_PRIMARY) != 0u) {
            out->data[6] = (uint8_t)((out->data[6] & 0xFCu) | 0x02u);
        }
        if ((action_mask & CAN_TX_ACTION_SECONDARY) != 0u) {
            out->data[6] = (uint8_t)((out->data[6] & 0xF3u) | 0x08u);
        }
    } else if (in->id == 0x102u) {
        if ((action_mask & CAN_TX_ACTION_TERTIARY) == 0u) {
            return false;
        }
        out->data[0] = (uint8_t)((in->data[0] & 0xF0u) | 0x02u);
        out->data[1] = (uint8_t)((in->data[1] & 0x3Fu) | 0x80u);
        out->data[2] = (uint8_t)(out->data[2] & 0xFCu);
    } else if (in->id == 0x36Bu) {
        if ((action_mask & CAN_TX_ACTION_PRIMARY) == 0u) {
            return false;
        }
        out->data[6] = (uint8_t)(out->data[6] & 0xF7u);
    } else if (in->id == 0x3A1u) {
        if ((in->data[0] & 0x01u) != 0u) {
            return false;
        }
        if (in->data[7] != sum_0xc0_7bytes(in->data)) {
            return false;
        }
        if ((action_mask & CAN_TX_ACTION_SECONDARY) != 0u) {
            out->data[0] = (uint8_t)(out->data[0] | 0x80u);
        }
        if ((action_mask & CAN_TX_ACTION_PRIMARY) != 0u) {
            out->data[3] = (uint8_t)(out->data[3] | 0x40u);
            out->data[4] = (uint8_t)(out->data[4] & 0xFCu);
        }
        if ((action_mask & CAN_TX_ACTION_TERTIARY) != 0u) {
            out->data[3] = (uint8_t)(out->data[3] | 0x80u);
        }
        if (memcmp(out->data, in->data, 6) == 0) {
            return false;
        }
        out->data[6] = (uint8_t)((uint8_t)((in->data[6] + 0x10u) & 0xF0u) | (in->data[6] & 0x0Fu));
        out->data[7] = sum_0xc0_7bytes(out->data);
    } else {
        return false;
    }

    return memcmp(out->data, in->data, 8) != 0;
}

esp_err_t can_tx_submit_rewritten(const can_tx_frame_t *in, uint8_t action_mask, int timeout_ms)
{
    can_tx_frame_t out;
    if (!can_tx_rewrite_frame(in, &out, action_mask)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!can_bus_tx_allowed()) {
        return ESP_ERR_INVALID_STATE;
    }
    return can_bus_transmit(out.bus, out.id, false, out.data, out.dlc, timeout_ms);
}

static uint8_t sum_seed_7bytes(uint8_t seed, const uint8_t *d)
{
    uint8_t sum = seed;
    for (uint8_t i = 0; i < 7u; ++i) {
        sum = (uint8_t)(sum + d[i]);
    }
    return sum;
}

bool can_tx_rewrite_0x293_autopark(const can_tx_frame_t *in, can_tx_frame_t *out)
{
    if (in == NULL || out == NULL || in->bus != 0u || in->id != 0x293u || in->dlc != 8u) {
        return false;
    }
    if (in->data[7] != sum_seed_7bytes(0x95u, in->data)) {
        return false;
    }
    *out = *in;
    out->data[3] = (uint8_t)((in->data[3] & 0xFCu) | 0x01u);
    out->data[6] = (uint8_t)(((uint8_t)(in->data[6] + 0x10u) & 0xF0u) | (in->data[6] & 0x0Fu));
    out->data[7] = sum_seed_7bytes(0x95u, out->data);
    return memcmp(out->data, in->data, 8u) != 0;
}

bool can_tx_rewrite_0x30a_seatbelt(const can_tx_frame_t *in, can_tx_frame_t *out)
{
    if (in == NULL || out == NULL || in->bus != 2u || in->id != 0x30Au || in->dlc != 8u) {
        return false;
    }
    if (in->data[7] != sum_seed_7bytes(0x0Du, in->data)) {
        return false;
    }
    uint8_t occ = (uint8_t)(in->data[0] & 0x07u);
    uint8_t buckle = (uint8_t)((in->data[0] >> 3) & 0x03u);
    if (occ == 1u && buckle == 1u) {
        return false;
    }
    *out = *in;
    out->data[0] = (uint8_t)((in->data[0] & 0xE0u) | 0x09u);
    out->data[6] = (uint8_t)(((uint8_t)(in->data[6] + 0x10u) & 0xF0u) | (in->data[6] & 0x0Fu));
    out->data[7] = sum_seed_7bytes(0x0Du, out->data);
    return memcmp(out->data, in->data, 8u) != 0;
}
