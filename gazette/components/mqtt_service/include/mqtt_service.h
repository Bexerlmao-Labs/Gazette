//
// MQTT 服务(mqtt_service): 订阅云端推送画面 + 上报事件/在线状态
// 依赖 managed component: espressif/mqtt (IDF v6 起 esp-mqtt 移出 IDF, 见 idf_component.yml)
//
// Topic 约定(与 docs/mqtt-migration-plan.md / 后端 DeviceMqttService 一致):
//   gazette/{sn}/page    (订阅, QoS1) 服务端推送页面, payload 与 HTTP /api/device/display
//                        响应体完全相同(R 包装 JSON, 含 base64 位图), retain 兜底
//   gazette/{sn}/cmd     (订阅, QoS1) 服务端下发指令(与 BLE 协议同名: pull_now/server_set/...),
//                        WiFi 配网类指令仅支持 BLE, 走 cmd 会被 ERR_BLE_ONLY 拒绝
//   gazette/{sn}/resp    (发布, QoS1) 指令响应, 与 BLE 响应 JSON 相同(含请求 id)
//   gazette/{sn}/event   (发布, QoS1) 设备事件, payload 与 BLE 上报的事件 JSON 相同
//   gazette/{sn}/status  (发布, QoS1, retain) online/offline, offline 由 LWT 自动发布
//
// 大消息(页面 JSON ~48KB)超过内部接收缓冲时 esp-mqtt 会分片投递,
// 这里负责攒包, 完整后移交 on_page 回调(缓冲所有权一并移交, 回调方负责 free)。
//
// 创建于 2026/12/06
//

#ifndef GAZETTE_MQTT_SERVICE_H
#define GAZETTE_MQTT_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 页面 JSON 缓冲上限(与 page_client 的 HTTP 响应缓冲同量级) */
#define MQTT_SERVICE_PAGE_BUF_MAX (56 * 1024)

/**
 * 页面回调: 收到完整 gazette/{sn}/page 消息时在 esp-mqtt 任务上下文同步调用。
 * @param json 完整页面 JSON(R 包装), 缓冲所有权移交回调方, 回调方负责 free()
 * @param len  JSON 长度
 * @note 回调应只做快速投递(如入队列), 耗时处理放到工作任务
 */
typedef void (*mqtt_service_page_cb_t)(char *json, size_t len);

/**
 * 指令回调: 收到完整 gazette/{sn}/cmd 消息时在 esp-mqtt 任务上下文同步调用。
 * @param json 单条指令 JSON(与 BLE 协议格式一致, NUL 结尾), 缓冲所有权移交回调方, 回调方负责 free()
 * @param len  JSON 长度
 * @note 回调应只做快速投递(如入队列); 响应由 bt_config 经 mqtt_service_publish_resp() 回到 resp topic
 */
typedef void (*mqtt_service_cmd_cb_t)(char *json, size_t len);

typedef struct {
    const char *broker_url;   /* mqtt://host:port / mqtts://host:8883 / ws(s)://host/mqtt */
    const char *device_sn;    /* 用作 Topic 前缀下的设备标识 + MQTT username + client id */
    const char *device_key;   /* 设备密钥, 用作 MQTT password(认证启用后生效, 未启用可空串) */
    mqtt_service_page_cb_t on_page; /* 页面回调, 必填 */
    mqtt_service_cmd_cb_t on_cmd;   /* 指令回调, 可为 NULL(不下发指令) */
} mqtt_service_config_t;

/**
 * @brief 启动 MQTT 服务(连接 broker, 订阅页面, 发布 online 状态)
 *
 * 断线由 esp-mqtt 自动重连(重连成功后自动重新订阅并发布 online)。
 * 已在运行时重复调用返回 ESP_OK。
 */
esp_err_t mqtt_service_start(const mqtt_service_config_t *cfg);

/** @brief 停止 MQTT 服务(已投递到 on_page 的缓冲不受影响) */
esp_err_t mqtt_service_stop(void);

/** @brief 服务是否在运行 */
bool mqtt_service_is_running(void);

/**
 * @brief 发布设备事件到 gazette/{sn}/event(QoS1, 非阻塞入 outbox)
 * @param json 单行事件 JSON(与 BLE 上报格式一致)
 */
esp_err_t mqtt_service_publish_event(const char *json);

/**
 * @brief 发布指令响应到 gazette/{sn}/resp(QoS1, 非阻塞入 outbox)
 * @param json 单行响应 JSON(与 BLE 响应格式一致, 含请求 id)
 */
esp_err_t mqtt_service_publish_resp(const char *json);

#ifdef __cplusplus
}
#endif

#endif // GAZETTE_MQTT_SERVICE_H
