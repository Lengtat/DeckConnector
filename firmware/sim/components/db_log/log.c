#include <stdarg.h>
#include <stdio.h>

#include "db_log.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"

/* The FreeRTOS Linux port switches tasks from a timer signal. A task switched out while it held stdout's lock
 * or IDF's log mutex stopped every task that logged after it, for good (#152): logging runs with the signal
 * blocked. */
static portMUX_TYPE log_mux = portMUX_INITIALIZER_UNLOCKED;

void __wrap_esp_log(esp_log_config_t config, const char *tag, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    portENTER_CRITICAL(&log_mux);
    esp_log_va(config, tag, format, ap);
    portEXIT_CRITICAL(&log_mux);
    va_end(ap);
}

int __wrap_esp_rom_printf(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    portENTER_CRITICAL(&log_mux);
    int n = esp_rom_vprintf(format, ap);
    portEXIT_CRITICAL(&log_mux);
    va_end(ap);
    return n;
}

void __real_esp_log_level_set(const char *tag, esp_log_level_t level);

void __wrap_esp_log_level_set(const char *tag, esp_log_level_t level)
{
    portENTER_CRITICAL(&log_mux);
    __real_esp_log_level_set(tag, level);
    portEXIT_CRITICAL(&log_mux);
}

uint64_t db_log_end(void)
{
    return sizeof("simulator\n") - 1;
}

size_t db_log_read(char *buf, size_t cap)
{
    return (size_t)snprintf(buf, cap, "simulator\n");
}

size_t db_log_since(uint64_t *pos, char *buf, size_t cap)
{
    size_t n = *pos ? 0 : db_log_read(buf, cap);
    *pos += n;
    return n;
}

size_t db_log_prev(char *buf, size_t cap)
{
    return 0;
}

/* metrics.c reads task and image statistics the host does not have: same keys, no samples, no image. */
void metrics_start(void)
{
}

esp_err_t get_metrics(httpd_req_t *req)
{
    nvs_stats_t nvs = {0};
    nvs_get_stats(NULL, &nvs);
    char body[192];
    snprintf(
        body, sizeof(body),
        "{\"every_s\":5,\"cpu\":[],\"heap\":[],\"psram\":[],\"flash\":{\"firmware\":{\"used\":0,\"size\":%d},"
        "\"settings\":{\"used\":%u,\"size\":%u}}}",
        0x400000, (unsigned)nvs.used_entries * 32, (unsigned)nvs.total_entries * 32);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

esp_err_t get_profile(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"routes\":[]}");
}

/* no chip to profile */
esp_err_t get_trace(httpd_req_t *req)
{
    return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no trace in the simulator");
}

esp_err_t post_trace(httpd_req_t *req)
{
    return get_trace(req);
}

esp_err_t post_bench(httpd_req_t *req)
{
    return get_trace(req);
}

void db_log_start(void)
{
}

void db_log_mark(db_mark_t mark)
{
}

int64_t db_log_mark_ms(db_mark_t mark)
{
    return 0;
}

const char *db_log_mark_name(db_mark_t mark)
{
    return "";
}
