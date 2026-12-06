#ifndef SYSTEM_STATUS_H
#define SYSTEM_STATUS_H

#include <stddef.h>
#include <stdint.h>

#define REBUILT_FIRMWARE_VERSION "P2.3.0.3"

int system_status_json(char *buffer, size_t capacity, uint64_t uptime_seconds);

#endif
