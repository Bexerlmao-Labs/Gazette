#ifndef WIFI_SERVICE_H
#define WIFI_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 配置 WiFi 账号密码（STA 模式）
 *
 * 可在 wifi_service_connect() 之前的任意时刻调用；
 * 不调用时使用 Kconfig 中的默认值（CONFIG_WIFI_SERVICE_DEFAULT_SSID 等）。
 *
 * @param ssid     WiFi 名称（最长 32 字节）
 * @param password WiFi 密码（最长 64 字节，开放网络传 ""）
 * @return ESP_OK 成功；ESP_ERR_INVALID_ARG 参数为空或超长
 */
esp_err_t wifi_service_set_credentials(const char *ssid, const char *password);

/**
 * @brief 初始化 WiFi 子系统（NVS + netif + 事件循环）
 *
 * 幂等：重复调用直接返回 ESP_OK。
 * 必须在 wifi_service_connect() 之前调用一次。
 */
esp_err_t wifi_service_init(void);

/**
 * @brief 连接 WiFi（阻塞，直到拿到 IP 或超时）
 *
 * @return ESP_OK 已连接并获取 IP
 *         ESP_ERR_TIMEOUT 连接超时
 *         ESP_FAIL 密码错误/AP 不存在（达到最大重试次数）
 */
esp_err_t wifi_service_connect(void);

/** 断开 WiFi 连接 */
esp_err_t wifi_service_disconnect(void);

/** 是否已连接（已拿到 IP） */
bool wifi_service_is_connected(void);

/**
 * @brief 阻塞等待连接成功
 * @param timeout_ms 超时毫秒
 * @return ESP_OK / ESP_ERR_TIMEOUT
 */
esp_err_t wifi_service_wait_connected(uint32_t timeout_ms);

/**
 * @brief 获取本机 IP 地址字符串
 * @param ip_buf 输出缓冲区，建议至少 16 字节
 * @return ESP_OK 成功；ESP_ERR_INVALID_STATE 未连接
 */
esp_err_t wifi_service_get_ip_str(char *ip_buf, size_t buf_len);

/** 获取 RSSI 信号强度（需已连接），失败返回 0 */
int8_t wifi_service_get_rssi(void);

#ifdef __cplusplus
}
#endif

#endif // WIFI_SERVICE_H
