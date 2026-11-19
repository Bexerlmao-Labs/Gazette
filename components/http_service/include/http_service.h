#ifndef HTTP_SERVICE_H
#define HTTP_SERVICE_H

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief HTTP GET 请求（简化版）
 *
 * @param url          完整 URL，如 "http://api.example.com/data"
 * @param response_buf 响应体输出缓冲区（可为 NULL，此时只看状态码）
 * @param buf_len      缓冲区大小
 * @param response_len [out] 实际收到的字节数（可为 NULL）
 * @param status_code  [out] HTTP 状态码（可为 NULL）
 * @return ESP_OK 请求完成（不论状态码）；其它值表示传输层错误
 */
esp_err_t http_service_get(const char *url,
                           char *response_buf, size_t buf_len,
                           size_t *response_len, int *status_code);

/**
 * @brief HTTP POST 请求（application/json）
 *
 * @param url          完整 URL
 * @param json_body    JSON 字符串
 * @param response_buf 响应体输出缓冲区（可为 NULL）
 * @param buf_len      缓冲区大小
 * @param status_code  [out] HTTP 状态码（可为 NULL）
 * @return ESP_OK 请求完成；其它值表示传输层错误
 */
esp_err_t http_service_post_json(const char *url, const char *json_body,
                                 char *response_buf, size_t buf_len,
                                 int *status_code);

#ifdef __cplusplus
}
#endif

#endif // HTTP_SERVICE_H
