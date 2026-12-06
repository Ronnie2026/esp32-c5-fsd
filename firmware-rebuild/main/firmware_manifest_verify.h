#ifndef FIRMWARE_MANIFEST_VERIFY_H
#define FIRMWARE_MANIFEST_VERIFY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool key_provisioned;
    bool signature_checked;
    bool signature_valid;
    bool madrid_supported;
    bool madrid_preinstalled;
    char madrid_state[24];
} firmware_manifest_sec_t;

void firmware_manifest_verify_init(void);
bool firmware_manifest_verify_signature(const uint8_t *payload, size_t payload_len,
                                        const char *sig_b64_or_hex, bool *sig_checked_out);
void firmware_manifest_set_madrid_state(bool supported, bool preinstalled, const char *state);
firmware_manifest_sec_t firmware_manifest_sec_snapshot(void);

#ifdef __cplusplus
}
#endif

#endif
