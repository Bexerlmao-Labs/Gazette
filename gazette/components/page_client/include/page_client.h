//
// 页面拉取客户端(page_client): 从后端拉取渲染好的位图并上屏
// 后端接口: GET {server}/api/device/display?sn=xx&key=xx&hash=旧哈希
//   响应(R 包装): {"code":0,"data":{"changed":true,"hash":"..","width":400,
//                 "height":300,"format":"bpp2-msb","image":"<base64>"}}
// 位图格式: 每像素 bits 位(1-4), 行优先紧缩, 行宽补齐到整字节, msb/lsb 位序;
//   像素编码约定(GxEPD2 风格): 0=白 1=黑 2=红, 其余按白色处理。
// 事件(经 BLE NUS 上报):
//   {"status":"event","event":"page_updated","hash":".."}
//   {"status":"event","event":"page_unchanged","hash":".."}
//   {"status":"event","event":"pull_failed","code":"..","msg":".."}
// 创建于 2026/11/20
//

#ifndef GAZETTE_PAGE_CLIENT_H
#define GAZETTE_PAGE_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 页面事件接收器: send_event() 产生事件时在产生事件的任务上下文同步调用,
 * 实现方应只做快速投递(如 MQTT publish 入 outbox / 入队列), 不做耗时操作。
 */
typedef void (*page_event_sink_fn_t)(const char *json);

/**
 * @brief 注册事件接收器(MQTT 事件转发用; NULL 取消); BLE 上报始终保留
 */
void page_client_set_event_sink(page_event_sink_fn_t sink);

/**
 * @brief 同步执行一次拉取 + 解码 + 上屏(阻塞, 含 15s 刷屏)
 *
 * 由 bt_config 工作任务调用(pull_now 命令 / wifi_connected 后自动触发)。
 * 后端地址/设备密钥未配置时上报 pull_failed 事件, 不视为致命错误。
 * @return ESP_OK 拉取流程完整走完(包括 changed=false); 其它 = 传输层异常
 */
esp_err_t page_client_pull(void);

/**
 * @brief 处理一条完整页面 JSON(R 包装, 同 /api/device/display 响应体)并上屏
 *
 * MQTT 推送通道由 mqtt_service 攒包完成后调用(建议在 bt_config 工作任务执行,
 * 与 HTTP 路径相同的栈需求与 SPI 串行化保障)。
 * @param json 缓冲所有权移交本函数, 成功或失败路径都会 free(json)
 * @return ESP_OK 处理流程完整走完(包括 changed=false); 其它 = 解码/刷屏异常
 */
esp_err_t page_client_apply(char *json, size_t len);

/**
 * @brief 读取上次成功拉取的页面哈希(用于后端条件请求, changed=false 免传输)
 */
bool page_client_get_last_hash(char *buf, size_t buf_len);

#ifdef __cplusplus
}
#endif

#endif // GAZETTE_PAGE_CLIENT_H
