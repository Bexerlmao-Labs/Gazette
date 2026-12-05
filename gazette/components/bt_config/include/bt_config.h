//
// 蓝牙配网服务(bt_config): 按约定协议解析 BLE 收到的 JSON 命令并控制 WiFi
// 协议文档: docs/bluetooth-communication-protocol.md
// 创建于 2026/11/19
//

#ifndef GAZETTE_BT_CONFIG_H
#define GAZETTE_BT_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

/** 屏幕尺寸(info 命令回传给前端, 与 despi_c02 面板 GDEY042Z98 一致) */
#define BT_CFG_SCREEN_WIDTH     400
#define BT_CFG_SCREEN_HEIGHT    300

/** 设备序列号(死在代码里, info 命令回传 + 后端拉取画面鉴权用) */
#define BT_CFG_DEVICE_SN        "GAZETTE0001"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化蓝牙配网服务(幂等,重复调用返回 ESP_OK)
 *
 * 依次完成:
 *   1. wifi_service_init()         —— WiFi 子系统 + 从 NVS 加载历史配网信息
 *   2. bt_module_init()            —— NimBLE 协议栈 + NUS 广播
 *   3. 创建工作队列/任务            —— 耗时操作(wifi_connect)不阻塞 NimBLE host 任务
 *   4. 注册 BT 接收钩子             —— JSON 命令解析与响应
 *
 * 初始化完成后即可用手机 App(或 nRF Connect)按协议文档配网。
 * @return ESP_OK 成功; 其他错误码见日志
 */
esp_err_t bt_config_init(void);

/**
 * @brief 反初始化(删除工作任务,反初始化蓝牙;WiFi 子系统保持不动)
 */
esp_err_t bt_config_deinit(void);

/**
 * @brief 是否正在执行 wifi_connect(等待 IP / 重试中)
 */
bool bt_config_is_connecting(void);

/**
 * @brief 读取后端服务地址(NVS 持久化, 由 BLE server_set 命令写入)
 *
 * @param buf     输出缓冲区(未配置时写入空串)
 * @param buf_len 缓冲区大小
 * @return true 已配置且写入成功; false 未配置
 */
bool bt_config_get_server_url(char *buf, size_t buf_len);

/**
 * @brief 读取设备序列号(固定值 BT_CFG_DEVICE_SN)
 */
void bt_config_get_device_sn(char *buf, size_t buf_len);

/**
 * @brief 读取设备密钥(server_set 命令的 token 字段写入, NVS 持久化)
 * @return true 已配置且写入成功; false 未配置
 */
bool bt_config_get_device_key(char *buf, size_t buf_len);

#ifdef __cplusplus
}
#endif

#endif // GAZETTE_BT_CONFIG_H
