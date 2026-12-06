#include "system_status.h"

#include <inttypes.h>
#include <stdio.h>

int system_status_json(char *buffer, size_t capacity, uint64_t uptime_seconds)
{
    int length = snprintf(buffer, capacity,
                          "{\"firmwareVersion\":\"" REBUILT_FIRMWARE_VERSION "\",\"uptime\":%" PRIu64 "}",
                          uptime_seconds);
    if (length < 0 || (size_t)length >= capacity) {
        return -1;
    }
    return length;
}
