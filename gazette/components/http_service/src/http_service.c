#include <string.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "http_service.h"

static const char *TAG = "http_service";

/* 每次收到数据时拼接进缓冲区 */
static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    char **out_buf = (char **)evt->user_data; /* 约定: user_data 指向 [buf指针, 游标] */

    switch (evt->event_id) {
    case HTTP_EVENT_ON_DATA:
        if (out_buf && out_buf[0] && out_buf[1]) {
            char *buf = out_buf[0];
            /* user_data[1] 存的是指向 offset 变量的指针, 取槽的【值】而非槽地址 */
            size_t *offset = (size_t *)out_buf[1];
            size_t cap = (size_t)(uintptr_t)out_buf[2];
            size_t copy = evt->data_len;
            if (*offset + copy >= cap) {
                copy = (cap > *offset + 1) ? (cap - *offset - 1) : 0;
            }
            if (copy > 0) {
                memcpy(buf + *offset, evt->data, copy);
                *offset += copy;
                buf[*offset] = '\0';
            }
        }
        break;
    default:
        break;
    }
    return ESP_OK;
}

static esp_err_t http_request(esp_http_client_method_t method,
                              const char *url,
                              const char *body,
                              const char *content_type,
                              char *response_buf, size_t buf_len,
                              int *status_code)
{
    /* 事件处理器需要一个 [buf指针][游标][容量] 三元组 */
    void *user_data[3] = { (void *)response_buf, NULL, (void *)(uintptr_t)buf_len };
    size_t offset = 0;
    user_data[1] = (void *)&offset;

    esp_http_client_config_t config = {
        .url = url,
        .method = method,
        .event_handler = http_event_handler,
        .user_data = user_data,
        .timeout_ms = 10000,
        .buffer_size_tx = 2048,
        /* HTTPS: 挂全局证书包(Mozilla 根证书)，否则 TLS 握手报 "No CA cert set" 直接失败 */
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to init HTTP client");
        return ESP_FAIL;
    }

    if (body) {
        esp_http_client_set_header(client, "Content-Type", content_type);
        esp_http_client_set_post_field(client, body, strlen(body));
    }

    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK) {
        int code = esp_http_client_get_status_code(client);
        ESP_LOGI(TAG, "HTTP %s %s -> %d, received %d bytes",
                 method == HTTP_METHOD_GET ? "GET" : "POST",
                 url, code,
                 esp_http_client_get_content_length(client));
        if (status_code) {
            *status_code = code;
        }
    } else {
        ESP_LOGE(TAG, "HTTP request failed: %s (wifi connected? %s)",
                 esp_err_to_name(err),
                 "check with wifi_service_is_connected()");
    }

    esp_http_client_cleanup(client);
    return err;
}

esp_err_t http_service_get(const char *url,
                           char *response_buf, size_t buf_len,
                           size_t *response_len, int *status_code)
{
    if (response_buf && buf_len > 0) {
        response_buf[0] = '\0';
    }
    esp_err_t err = http_request(HTTP_METHOD_GET, url, NULL, NULL,
                                 response_buf, buf_len, status_code);
    if (err == ESP_OK && response_len) {
        *response_len = response_buf ? strlen(response_buf) : 0;
    }
    return err;
}

esp_err_t http_service_post_json(const char *url, const char *json_body,
                                 char *response_buf, size_t buf_len,
                                 int *status_code)
{
    if (response_buf && buf_len > 0) {
        response_buf[0] = '\0';
    }
    return http_request(HTTP_METHOD_POST, url, json_body, "application/json",
                        response_buf, buf_len, status_code);
}
