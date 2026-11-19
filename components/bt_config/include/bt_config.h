//
// 蓝牙配网服务(bt_config): 按约定协议解析 BLE 收到的 JSON 命令并控制 WiFi
// 协议文档: docs/bluetooth-communication-protocol.md
// 创建于 2026/11/19
//

#ifndef PAPERDISPLAY_BT_CONFIG_H
#define PAPERDISPLAY_BT_CONFIG_H

#include "esp_err.h"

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

#ifdef __cplusplus
}
#endif

#endif // PAPERDISPLAY_BT_CONFIG_H
