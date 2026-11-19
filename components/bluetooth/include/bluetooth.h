//
// 蓝牙模块(单例)公开 API 与钩子定义
// 创建于 2026/11/19
//

#ifndef PAPERDISPLAY_BLUETOOTH_H
#define PAPERDISPLAY_BLUETOOTH_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================ 配置常量 ============================ */

/** GAP 广播设备名 */
#define BT_DEVICE_NAME       "PaperDisplay"

/** 单次回调/发送的最大数据长度(字节, 含'\0') */
#define BT_MAX_DATA_LEN      512

/* Nordic UART Service (NUS) UUID, 便于用 nRF Connect / WebBLE 调试 */
#define BT_NUS_SERVICE_UUID  "6E400001-B5A3-F393-E0A9-E50E24DCCA9E" /* Service      */
#define BT_NUS_RX_CHAR_UUID  "6E400002-B5A3-F393-E0A9-E50E24DCCA9E" /* 接收(写)   */
#define BT_NUS_TX_CHAR_UUID  "6E400003-B5A3-F393-E0A9-E50E24DCCA9E" /* 发送(notify)*/

/* ============================ 钩子类型 ============================ */

/**
 * 连接钩子:中心设备建立连接时触发
 * @param conn_handle 连接句柄
 * @param user_arg    注册时传入的用户参数
 */
typedef void (*bt_on_connect_fn_t)(uint16_t conn_handle, void *user_arg);

/**
 * 断开钩子:连接断开时触发
 * @param conn_handle 连接句柄
 * @param reason      断开原因 (BLE 错误码)
 * @param user_arg    注册时传入的用户参数
 */
typedef void (*bt_on_disconnect_fn_t)(uint16_t conn_handle, int reason, void *user_arg);

/**
 * 接收钩子:中心设备写入 RX 特征时触发,数据以 String 形式传入
 * 注意:回调运行于 NimBLE host 任务上下文,请勿在其中做耗时操作;
 *       data 在回调返回后失效,需要保留请自行拷贝。
 * @param data      接收到的字符串(以 '\0' 结尾)
 * @param len       有效字节数(不含 '\0')
 * @param user_arg  注册时传入的用户参数
 */
typedef void (*bt_on_receive_fn_t)(const char *data, size_t len, void *user_arg);

/**
 * 发送钩子:每次调用 bt_send_string / bt_send_data 后触发
 * @param data      本次发送的数据指针
 * @param len       数据长度
 * @param status    发送结果 (0 = 成功, 其他为 BLE 错误码 / esp_err_t)
 * @param user_arg  注册时传入的用户参数
 */
typedef void (*bt_on_send_fn_t)(const char *data, size_t len, int status, void *user_arg);

/* ============================ 单例 API ============================ */

/**
 * 初始化蓝牙单例(幂等,重复调用返回 ESP_OK)
 * 内部完成:NVS 初始化、NimBLE 协议栈启动、GAP/GATT 服务注册、开始广播
 * @return ESP_OK 成功
 */
esp_err_t bt_module_init(void);

/**
 * 反初始化蓝牙单例(停止广播、断开连接、停止协议栈)
 * @return ESP_OK 成功
 */
esp_err_t bt_module_deinit(void);

/**
 * 当前是否有中心设备已连接
 */
bool bt_module_is_connected(void);

/* ========================== 钩子注册 API ========================== */
/* 由蓝牙模块(单例)持有回调函数与用户参数, 同一类钩子重复注册覆盖旧值;
 * 传入 NULL 表示取消注册。均可在 init 之前或之后调用。 */

esp_err_t bt_register_on_connect(bt_on_connect_fn_t cb, void *user_arg);
esp_err_t bt_register_on_disconnect(bt_on_disconnect_fn_t cb, void *user_arg);
esp_err_t bt_register_on_receive(bt_on_receive_fn_t cb, void *user_arg);
esp_err_t bt_register_on_send(bt_on_send_fn_t cb, void *user_arg);

/* ============================ 发送 API ============================ */

/**
 * 以字符串形式发送数据(通过 NUS TX 特征 notify)
 * @param str 以 '\0' 结尾的字符串(不含结尾符本身被发送)
 * @return ESP_OK 成功; ESP_ERR_INVALID_STATE 未连接或对端未订阅; 其他错误码
 */
esp_err_t bt_send_string(const char *str);

/**
 * 以二进制形式发送数据(通过 NUS TX 特征 notify)
 * @param data 数据缓冲区
 * @param len  长度
 * @return 同 bt_send_string
 */
esp_err_t bt_send_data(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif //PAPERDISPLAY_BLUETOOTH_H
