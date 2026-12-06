#include <stdint.h>
#include "dashboard.h"

extern const uint8_t dashboard_start[] asm("_binary_dashboard_html_start");
extern const uint8_t dashboard_end[] asm("_binary_dashboard_html_end");

esp_err_t dashboard_handler(httpd_req_t *request)
{
    esp_err_t error = httpd_resp_set_type(request, "text/html; charset=utf-8");
    if (error == ESP_OK) {
        error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    }
    if (error != ESP_OK) {
        return error;
    }

    size_t length = (uintptr_t)dashboard_end - (uintptr_t)dashboard_start;
    return httpd_resp_send(request, (const char *)dashboard_start, length);
}
