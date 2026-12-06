//
// 蓝牙配网服务(bt_config)实现
// 协议: 单行 JSON, 详见 docs/bluetooth-communication-protocol.md
//   请求: {"v":1,"id":42,"cmd":"wifi_set","ssid":"...","pwd":"..."}
//   响应: {"v":1,"id":42,"cmd":"wifi_set","status":"ok"}
//   事件: {"v":1,"status":"event","event":"wifi_connected","ip":"...","rssi":-58}
//
// 注意: bt_on_receive 回调运行于 NimBLE host 任务上下文,
//       这里只做 JSON 解析(快); wifi_connect 等耗时操作投递到独立工作任务。
//
// 创建于 2026/11/19
//

#include "../include/bt_config.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "nvs.h"
#include "cJSON.h"

#include "bluetooth.h"
#include "wifi_service.h"
#include "page_client.h"
#include "mqtt_service.h"
#include "despi_c02.h"

static const char *TAG = "bt_config";

/* ============================ 协议常量 ============================ */

#define BT_CFG_PROTO_VERSION   1
#define BT_CFG_DEVICE_MODEL    "GDEY042Z98"      /* 屏幕型号(与 despi_c02 面板一致) */

/* 参数长度限制(与 wifi_service / 协议文档一致) */
#define BT_CFG_MAX_SSID_LEN    32
#define BT_CFG_MAX_PWD_LEN     64

/* 后端服务地址(拉取画面内容的来源)持久化: NVS namespace 与键名 */
#define BT_CFG_SERVER_NVS_NS    "srv_cfg"
#define BT_CFG_SERVER_NVS_KEY   "url"
#define BT_CFG_MAX_URL_LEN      128

/* 设备密钥(server_set 的 token 字段, 后端拉取鉴权用)与长度上限 */
#define BT_CFG_SERVER_KEY_NVS   "token"
#define BT_CFG_MAX_KEY_LEN      128

/* MQTT broker 地址(mqtt_set 命令写入, 空串 = 未启用 MQTT 推送) */
#define BT_CFG_MQTT_NVS_KEY     "mqtt_url"

/* 工作任务 */
#define BT_CFG_WORK_STACK      20480   /* page_client_pull 在此任务做 HTTPS TLS 握手(mbedtls 峰值 ~12-16KB), 8KB 会栈溢出 panic 重启 */
#define BT_CFG_WORK_PRIO       4
#define BT_CFG_QUEUE_LEN       4

/* 定时自动拉取云端画面周期: 5 分钟 */
#define BT_CFG_AUTO_PULL_PERIOD_US  (5LL * 60 * 1000000)

/* 错误码(协议文档 §4, 固定字符串枚举, 只增不改) */
#define ERR_BAD_JSON     "ERR_BAD_JSON"
#define ERR_UNKNOWN_CMD  "ERR_UNKNOWN_CMD"
#define ERR_MISSING_ARG  "ERR_MISSING_ARG"
#define ERR_INVALID_ARG  "ERR_INVALID_ARG"
#define ERR_TOO_LONG     "ERR_TOO_LONG"
#define ERR_NO_CRED      "ERR_NO_CRED"
#define ERR_NVS          "ERR_NVS"
#define ERR_WIFI_TIMEOUT "ERR_WIFI_TIMEOUT"
#define ERR_WIFI_FAIL    "ERR_WIFI_FAIL"
#define ERR_BUSY         "ERR_BUSY"
#define ERR_NO_SERVER    "ERR_NO_SERVER"
#define ERR_NO_AUTH      "ERR_NO_AUTH"
#define ERR_BLE_ONLY     "ERR_BLE_ONLY"   /* WiFi 配网类指令仅支持蓝牙(收到自 MQTT cmd 时) */

/* ============================ 内部状态 ============================ */

/* 需要在工作任务中串行执行的耗时操作 */
typedef enum {
    WORK_CMD_CONNECT = 1,        /* wifi_service_connect() (阻塞至拿到 IP 或超时) */
    WORK_CMD_PULL,               /* page_client_pull() (HTTP 拉取 + 刷屏) */
    WORK_CMD_FRAME_REFRESH,      /* 蓝牙 FRAME 帧接收完毕, 刷屏 */
    WORK_CMD_MQTT_PAGE,          /* MQTT 推送页面就绪, page_client_apply() 解码刷屏 */
    WORK_CMD_MQTT_CMD,           /* MQTT 下发指令, dispatch() 处理(响应走 resp topic) */
} work_cmd_t;

/** 工作队列条目(MQTT 页面/指令需要携带缓冲, 缓冲所有权随队列移交, 处理方 free) */
typedef struct {
    work_cmd_t cmd;
    char  *page_buf;             /* WORK_CMD_MQTT_PAGE/MQTT_CMD: 页面/指令 JSON(NUL 结尾) */
    size_t page_len;
} work_item_t;

static bool s_initialized = false;
static QueueHandle_t s_work_queue = NULL;
static volatile bool s_connecting = false;   /* 仅工作任务与分发线程读写, 且只做一次置位 */
static volatile bool s_pulling = false;      /* pull_now/定时拉取防重入 */

/* 定时自动拉取画面(esp_timer 周期回调, 只投递队列不做耗时操作) */
static esp_timer_handle_t s_auto_pull_timer = NULL;

/* 蓝牙 FRAME 帧接收状态(仅 NimBLE host 任务读写, 串行安全) */
static bool s_frame_mode = false;
static int  s_frame_row = 0;

/* 后端服务地址(RAM 缓存, 启动时从 NVS 加载; 写入走 server_set) */
static char s_server_url[BT_CFG_MAX_URL_LEN + 1] = "";

/* 设备密钥(RAM 缓存, 启动时从 NVS 加载; 写入走 server_set 的 token 字段) */
static char s_device_key[BT_CFG_MAX_KEY_LEN + 1] = "";

/* MQTT broker 地址(RAM 缓存, 启动时从 NVS 加载; 写入走 mqtt_set) */
static char s_mqtt_url[BT_CFG_MAX_URL_LEN + 1] = "";

/* 当前正处理的命令来自 MQTT cmd 通道时置位: 响应走 resp topic 而非 BLE */
static bool s_reply_via_mqtt = false;

/* ==================================================================
 * 发送辅助
 * ================================================================== */

/** 将 JSON 对象序列化为单行字符串并发送(失败仅记日志):
 *  BLE 命令 → NUS TX; MQTT cmd 通道的命令 → resp topic(响应路由) */
static void send_json(cJSON *obj)
{
    char *str = cJSON_PrintUnformatted(obj);
    if (str == NULL) {
        ESP_LOGE(TAG, "cJSON_PrintUnformatted failed");
        return;
    }
    if (s_reply_via_mqtt) {
        if (mqtt_service_is_running()) {
            esp_err_t err = mqtt_service_publish_resp(str);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "mqtt resp publish failed: %s", esp_err_to_name(err));
            }
        } else {
            ESP_LOGW(TAG, "mqtt stopped, resp dropped");
        }
    } else {
        /* 直接发堆上字符串, '\n' 由 bt_send_internal 统一追加 —— 不在 C 栈上
         * 放大缓冲: 本函数(命令回复)跑在 NimBLE host 任务上, 其栈只有数 KB */
        if (strlen(str) > BT_MAX_DATA_LEN) {
            ESP_LOGE(TAG, "reply too long (%u bytes), dropped", (unsigned)strlen(str));
        } else {
            esp_err_t err = bt_send_string(str);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "send failed: %s (对端可能未订阅 TX / 已断开)", esp_err_to_name(err));
            }
        }
    }
    cJSON_free(str);
}

static void reply_ok(int id, const char *cmd)
{
    cJSON *r = cJSON_CreateObject();
    if (!r) return;
    cJSON_AddNumberToObject(r, "v", BT_CFG_PROTO_VERSION);
    if (id > 0) cJSON_AddNumberToObject(r, "id", id);
    cJSON_AddStringToObject(r, "cmd", cmd);
    cJSON_AddStringToObject(r, "status", "ok");
    send_json(r);
    cJSON_Delete(r);
}

static void reply_err(int id, const char *cmd, const char *code, const char *msg)
{
    cJSON *r = cJSON_CreateObject();
    if (!r) return;
    cJSON_AddNumberToObject(r, "v", BT_CFG_PROTO_VERSION);
    if (id > 0) cJSON_AddNumberToObject(r, "id", id);
    cJSON_AddStringToObject(r, "cmd", cmd);
    cJSON_AddStringToObject(r, "status", "err");
    cJSON_AddStringToObject(r, "code", code);
    if (msg) cJSON_AddStringToObject(r, "msg", msg);
    send_json(r);
    cJSON_Delete(r);
}

/* ------------------------- 事件上报 ------------------------- */

static void send_event_wifi_connected(void)
{
    char ip[16] = { 0 };
    bool has_ip = (wifi_service_get_ip_str(ip, sizeof(ip)) == ESP_OK);
    int8_t rssi = wifi_service_get_rssi();

    cJSON *e = cJSON_CreateObject();
    if (!e) return;
    cJSON_AddNumberToObject(e, "v", BT_CFG_PROTO_VERSION);
    cJSON_AddStringToObject(e, "status", "event");
    cJSON_AddStringToObject(e, "event", "wifi_connected");
    cJSON_AddStringToObject(e, "ip", has_ip ? ip : "");
    cJSON_AddNumberToObject(e, "rssi", rssi);
    send_json(e);
    cJSON_Delete(e);
    ESP_LOGI(TAG, "event: wifi_connected ip=%s rssi=%d", ip, rssi);
}

static void send_event_wifi_failed(const char *code, const char *msg)
{
    cJSON *e = cJSON_CreateObject();
    if (!e) return;
    cJSON_AddNumberToObject(e, "v", BT_CFG_PROTO_VERSION);
    cJSON_AddStringToObject(e, "status", "event");
    cJSON_AddStringToObject(e, "event", "wifi_failed");
    cJSON_AddStringToObject(e, "code", code);
    if (msg) cJSON_AddStringToObject(e, "msg", msg);
    send_json(e);
    cJSON_Delete(e);
    ESP_LOGW(TAG, "event: wifi_failed code=%s", code);
}

static void send_event_wifi_disconnected(void)
{
    cJSON *e = cJSON_CreateObject();
    if (!e) return;
    cJSON_AddNumberToObject(e, "v", BT_CFG_PROTO_VERSION);
    cJSON_AddStringToObject(e, "status", "event");
    cJSON_AddStringToObject(e, "event", "wifi_disconnected");
    send_json(e);
    cJSON_Delete(e);
    ESP_LOGI(TAG, "event: wifi_disconnected");
}

/* ------------------------- MQTT 推送通道对接 ------------------------- */

static void handle_mqtt_cmd(char *json, size_t len);   /* 实现在命令处理段(需 dispatch/reply_err) */

/** mqtt_service 页面就绪回调: 投递到工作任务做解码刷屏(与 HTTP 拉取同栈同串行化) */
static void on_mqtt_page(char *json, size_t len)
{
    work_item_t item = { .cmd = WORK_CMD_MQTT_PAGE, .page_buf = json, .page_len = len };
    if (xQueueSend(s_work_queue, &item, 0) != pdTRUE) {
        ESP_LOGE(TAG, "work queue full, mqtt page dropped");
        free(json);   /* 队列满时缓冲所有权归本回调, 就地释放 */
    }
}

/** mqtt_service 指令回调: 投递到工作任务处理(不在 esp-mqtt 任务里碰 NVS/停止 client) */
static void on_mqtt_cmd(char *json, size_t len)
{
    work_item_t item = { .cmd = WORK_CMD_MQTT_CMD, .page_buf = json, .page_len = len };
    if (xQueueSend(s_work_queue, &item, 0) != pdTRUE) {
        ESP_LOGE(TAG, "work queue full, mqtt cmd dropped");
        free(json);
    }
}

/** page_client 事件 sink: MQTT 运行中则同步转发一份到 gazette/{sn}/event */
static void mqtt_event_sink(const char *json)
{
    if (mqtt_service_is_running()) {
        mqtt_service_publish_event(json);
    }
}

/** MQTT 已配置且 WiFi 已联网时启动 mqtt_service(重复调用安全) */
static void mqtt_start_if_configured(void)
{
    if (s_mqtt_url[0] == '\0' || !wifi_service_is_connected()) {
        return;
    }
    if (mqtt_service_is_running()) {
        return;
    }
    char sn[33];
    bt_config_get_device_sn(sn, sizeof(sn));
    mqtt_service_config_t cfg = {
        .broker_url = s_mqtt_url,
        .device_sn = sn,
        .device_key = s_device_key,
        .on_page = on_mqtt_page,
        .on_cmd = on_mqtt_cmd,
    };
    esp_err_t err = mqtt_service_start(&cfg);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "mqtt service started: %s", s_mqtt_url);
    } else {
        ESP_LOGE(TAG, "mqtt service start failed: %s", esp_err_to_name(err));
    }
}

/* ==================================================================
 * 工作任务: 串行执行耗时操作
 * ================================================================== */

/** 定时器回调: 每 5 分钟投递一次拉取命令(联网且已配后端时) */
static void auto_pull_timer_cb(void *arg)
{
    (void)arg;
    if (!wifi_service_is_connected() || s_pulling || s_server_url[0] == '\0') {
        return;
    }
    if (mqtt_service_is_running()) {
        return;   /* MQTT 推送模式下页面由 broker 推送, 不再 HTTP 轮询 */
    }
    s_pulling = true;
    work_item_t item = { .cmd = WORK_CMD_PULL };
    if (xQueueSend(s_work_queue, &item, 0) != pdTRUE) {
        s_pulling = false;
    }
}

static void bt_config_worker_task(void *arg)
{
    work_item_t item;
    (void)arg;

    for (;;) {
        if (xQueueReceive(s_work_queue, &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (item.cmd) {
        case WORK_CMD_CONNECT: {
            esp_err_t err = wifi_service_connect();   /* 阻塞至拿到 IP / 失败 / 超时 */
            if (err == ESP_OK) {
                send_event_wifi_connected();
                /* MQTT 已配置则先启动(broker 推送画面); HTTP 拉取一次作为引导,
                 * 两通道页面内容一致, 重复刷屏被 hash 比对自然去重 */
                mqtt_start_if_configured();
                page_client_pull();
            } else if (err == ESP_ERR_TIMEOUT) {
                send_event_wifi_failed(ERR_WIFI_TIMEOUT, "connect timeout");
            } else {
                send_event_wifi_failed(ERR_WIFI_FAIL,
                                       "password wrong or AP not found");
            }
            s_connecting = false;
            break;
        }
        case WORK_CMD_PULL:
            page_client_pull();                       /* 结果由 page_client 事件上报 */
            s_pulling = false;
            break;
        case WORK_CMD_FRAME_REFRESH:
            despi_c02_refresh();                      /* 蓝牙 FRAME 接收完毕, 刷屏 */
            break;
        case WORK_CMD_MQTT_PAGE:
            /* 结果由 page_client 事件上报(同 BLE + MQTT 转发); 缓冲所有权移交 apply */
            page_client_apply(item.page_buf, item.page_len);
            break;
        case WORK_CMD_MQTT_CMD:
            handle_mqtt_cmd(item.page_buf, item.page_len);
            break;
        default:
            break;
        }
        /* 栈水位(单位: 字): 剩余低于 ~500 说明逼近溢出, 需再调大 BT_CFG_WORK_STACK */
        ESP_LOGI(TAG, "work task stack high-water mark: %u bytes",
                 (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
    }
}

/* ==================================================================
 * 命令处理
 * ================================================================== */

static void handle_ping(int id)
{
    cJSON *r = cJSON_CreateObject();
    if (!r) return;
    cJSON_AddNumberToObject(r, "v", BT_CFG_PROTO_VERSION);
    if (id > 0) cJSON_AddNumberToObject(r, "id", id);
    cJSON_AddStringToObject(r, "cmd", "ping");
    cJSON_AddStringToObject(r, "status", "ok");
    cJSON_AddStringToObject(r, "msg", "pong");
    send_json(r);
    cJSON_Delete(r);
}

static void handle_info(int id)
{
    const esp_app_desc_t *app = esp_app_get_description();

    cJSON *r = cJSON_CreateObject();
    if (!r) return;
    cJSON_AddNumberToObject(r, "v", BT_CFG_PROTO_VERSION);
    if (id > 0) cJSON_AddNumberToObject(r, "id", id);
    cJSON_AddStringToObject(r, "cmd", "info");
    cJSON_AddStringToObject(r, "status", "ok");
    cJSON_AddStringToObject(r, "name", BT_DEVICE_NAME);
    cJSON_AddStringToObject(r, "sn", BT_CFG_DEVICE_SN);
    cJSON_AddNumberToObject(r, "proto", BT_CFG_PROTO_VERSION);
    cJSON_AddStringToObject(r, "fw", app->version);
    cJSON_AddStringToObject(r, "model", BT_CFG_DEVICE_MODEL);
    cJSON_AddNumberToObject(r, "width", BT_CFG_SCREEN_WIDTH);
    cJSON_AddNumberToObject(r, "height", BT_CFG_SCREEN_HEIGHT);
    send_json(r);
    cJSON_Delete(r);
}

static void handle_wifi_set(int id, cJSON *root)
{
    cJSON *ssid = cJSON_GetObjectItem(root, "ssid");
    if (!cJSON_IsString(ssid) || ssid->valuestring[0] == '\0') {
        reply_err(id, "wifi_set", ERR_MISSING_ARG, "ssid required");
        return;
    }
    cJSON *pwd = cJSON_GetObjectItem(root, "pwd");
    const char *pwd_str = cJSON_IsString(pwd) ? pwd->valuestring : "";

    /* 长度按字节校验(UTF-8) */
    if (strlen(ssid->valuestring) > BT_CFG_MAX_SSID_LEN ||
        strlen(pwd_str) > BT_CFG_MAX_PWD_LEN) {
        reply_err(id, "wifi_set", ERR_INVALID_ARG, "ssid/pwd too long");
        return;
    }

    esp_err_t err = wifi_service_set_credentials(ssid->valuestring, pwd_str);
    if (err == ESP_OK) {
        reply_ok(id, "wifi_set");          /* 只保存不连接, NVS 已持久化 */
    } else if (err == ESP_ERR_INVALID_ARG) {
        reply_err(id, "wifi_set", ERR_INVALID_ARG, "ssid/pwd invalid");
    } else {
        reply_err(id, "wifi_set", ERR_NVS, esp_err_to_name(err));
    }
}

static void handle_wifi_connect(int id)
{
    if (!wifi_service_has_credentials()) {
        reply_err(id, "wifi_connect", ERR_NO_CRED, "no credentials, send wifi_set first");
        return;
    }
    if (wifi_service_is_connected()) {
        /* 已在线: 立即回 ok 并补发一次 connected 事件 */
        reply_ok(id, "wifi_connect");
        send_event_wifi_connected();
        return;
    }
    if (s_connecting) {
        reply_err(id, "wifi_connect", ERR_BUSY, "connect in progress");
        return;
    }

    s_connecting = true;
    work_item_t item = { .cmd = WORK_CMD_CONNECT };
    if (xQueueSend(s_work_queue, &item, 0) != pdTRUE) {
        s_connecting = false;
        reply_err(id, "wifi_connect", ERR_BUSY, "work queue full");
        return;
    }
    reply_ok(id, "wifi_connect");          /* 仅表示已开始, 结果由事件上报 */
}

static void handle_wifi_disconnect(int id)
{
    bool was_connected = wifi_service_is_connected();
    wifi_service_disconnect();             /* 未连接时同样视为成功(幂等) */
    reply_ok(id, "wifi_disconnect");
    if (was_connected) {
        send_event_wifi_disconnected();
    }
}

static void handle_wifi_status(int id)
{
    bool connected = wifi_service_is_connected();
    char ip[16] = { 0 };
    bool has_ip = connected && (wifi_service_get_ip_str(ip, sizeof(ip)) == ESP_OK);
    const char *ssid = wifi_service_get_ssid();

    cJSON *r = cJSON_CreateObject();
    if (!r) return;
    cJSON_AddNumberToObject(r, "v", BT_CFG_PROTO_VERSION);
    if (id > 0) cJSON_AddNumberToObject(r, "id", id);
    cJSON_AddStringToObject(r, "cmd", "wifi_status");
    cJSON_AddStringToObject(r, "status", "ok");
    cJSON_AddBoolToObject(r, "connected", connected);
    if (has_ip) {
        cJSON_AddStringToObject(r, "ip", ip);
        cJSON_AddNumberToObject(r, "rssi", wifi_service_get_rssi());
    } else {
        cJSON_AddNullToObject(r, "ip");
        cJSON_AddNullToObject(r, "rssi");
    }
    if (ssid) {
        cJSON_AddStringToObject(r, "ssid", ssid);    /* 永不回传 pwd */
    } else {
        cJSON_AddNullToObject(r, "ssid");
    }
    cJSON_AddBoolToObject(r, "has_cred", wifi_service_has_credentials());
    /* 设备密钥是否已配置(永不回传明文) */
    cJSON_AddBoolToObject(r, "has_token", s_device_key[0] != '\0');
    /* 后端服务地址: 未配置为 null, App 可据此判断是否需要下发 server_set */
    if (s_server_url[0] != '\0') {
        cJSON_AddStringToObject(r, "url", s_server_url);
    } else {
        cJSON_AddNullToObject(r, "url");
    }
    send_json(r);
    cJSON_Delete(r);
}

static void handle_wifi_reset(int id)
{
    bool was_connected = wifi_service_is_connected();
    if (was_connected) {
        wifi_service_disconnect();
    }
    wifi_service_clear_credentials();      /* 擦除 NVS, RAM 恢复默认 */
    reply_ok(id, "wifi_reset");
    if (was_connected) {
        send_event_wifi_disconnected();
    }
}

/* ------------------------- 后端服务地址 ------------------------- */

static void handle_server_set(int id, cJSON *root)
{
    cJSON *url = cJSON_GetObjectItem(root, "url");
    if (!cJSON_IsString(url) || url->valuestring[0] == '\0') {
        reply_err(id, "server_set", ERR_MISSING_ARG, "url required");
        return;
    }
    const char *u = url->valuestring;
    if (strncmp(u, "http://", 7) != 0 && strncmp(u, "https://", 8) != 0) {
        reply_err(id, "server_set", ERR_INVALID_ARG,
                  "url must start with http:// or https://");
        return;
    }
    if (strlen(u) > BT_CFG_MAX_URL_LEN) {
        reply_err(id, "server_set", ERR_TOO_LONG, NULL);
        return;
    }

    /* token(设备密钥)可选: 后端拉取画面鉴权用, 只存不回传 */
    cJSON *token = cJSON_GetObjectItem(root, "token");
    const char *key_str = cJSON_IsString(token) ? token->valuestring : NULL;
    if (key_str && strlen(key_str) > BT_CFG_MAX_KEY_LEN) {
        reply_err(id, "server_set", ERR_TOO_LONG, "token too long");
        return;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(BT_CFG_SERVER_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, BT_CFG_SERVER_NVS_KEY, u);
        if (err == ESP_OK && key_str) {
            err = nvs_set_str(h, BT_CFG_SERVER_KEY_NVS, key_str);
        }
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err == ESP_OK) {
        strlcpy(s_server_url, u, sizeof(s_server_url));
        if (key_str) {
            strlcpy(s_device_key, key_str, sizeof(s_device_key));
        }
        ESP_LOGI(TAG, "server url saved: %s%s", s_server_url,
                 key_str ? " (token updated)" : "");
        reply_ok(id, "server_set");
    } else {
        reply_err(id, "server_set", ERR_NVS, esp_err_to_name(err));
    }
}

static void handle_server_get(int id)
{
    cJSON *r = cJSON_CreateObject();
    if (!r) return;
    cJSON_AddNumberToObject(r, "v", BT_CFG_PROTO_VERSION);
    if (id > 0) cJSON_AddNumberToObject(r, "id", id);
    cJSON_AddStringToObject(r, "cmd", "server_get");
    cJSON_AddStringToObject(r, "status", "ok");
    if (s_server_url[0] != '\0') {
        cJSON_AddStringToObject(r, "url", s_server_url);
    } else {
        cJSON_AddNullToObject(r, "url");
    }
    cJSON_AddBoolToObject(r, "has_token", s_device_key[0] != '\0');
    send_json(r);
    cJSON_Delete(r);
}

/** pull_now: 立即拉取一次云端画面, 结果由 page_updated / pull_failed 事件上报 */
static void handle_pull_now(int id)
{
    if (!wifi_service_is_connected()) {
        reply_err(id, "pull_now", ERR_WIFI_FAIL, "wifi not connected");
        return;
    }
    char url_check[129];
    if (!bt_config_get_server_url(url_check, sizeof(url_check))) {
        reply_err(id, "pull_now", ERR_NO_SERVER, "no server url, send server_set first");
        return;
    }
    if (s_pulling) {
        reply_err(id, "pull_now", ERR_BUSY, "pull in progress");
        return;
    }
    s_pulling = true;
    work_item_t item = { .cmd = WORK_CMD_PULL };
    if (xQueueSend(s_work_queue, &item, 0) != pdTRUE) {
        s_pulling = false;
        reply_err(id, "pull_now", ERR_BUSY, "work queue full");
        return;
    }
    reply_ok(id, "pull_now");
}

/* ------------------------- MQTT 推送配置 ------------------------- */

/**
 * mqtt_set: 配置/清除 MQTT broker 地址
 *   {"v":1,"id":x,"cmd":"mqtt_set","url":"mqtt://192.168.0.243:1883"}
 *   url 为空串或 null = 清除(停用 MQTT, 回落 HTTP 轮询)
 * 支持 mqtt:// mqtts:// ws:// wss:// 四种 scheme; 用户名/密码复用设备 SN 与 token。
 */
static void handle_mqtt_set(int id, cJSON *root)
{
    cJSON *url = cJSON_GetObjectItem(root, "url");
    const char *u = "";
    if (cJSON_IsString(url) && url->valuestring[0] != '\0') {
        u = url->valuestring;
        if (strncmp(u, "mqtt://", 7) != 0 && strncmp(u, "mqtts://", 8) != 0 &&
            strncmp(u, "ws://", 5) != 0 && strncmp(u, "wss://", 6) != 0) {
            reply_err(id, "mqtt_set", ERR_INVALID_ARG,
                      "url must start with mqtt:// mqtts:// ws:// or wss://");
            return;
        }
        if (strlen(u) > BT_CFG_MAX_URL_LEN) {
            reply_err(id, "mqtt_set", ERR_TOO_LONG, NULL);
            return;
        }
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(BT_CFG_SERVER_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = (u[0] == '\0')
              ? nvs_erase_key(h, BT_CFG_MQTT_NVS_KEY)   /* 未配置过时视为成功 */
              : nvs_set_str(h, BT_CFG_MQTT_NVS_KEY, u);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK && !(u[0] == '\0' && err == ESP_ERR_NVS_NOT_FOUND)) {
        reply_err(id, "mqtt_set", ERR_NVS, esp_err_to_name(err));
        return;
    }

    strlcpy(s_mqtt_url, u, sizeof(s_mqtt_url));
    /* 先回 ack 再应用变更: 经 MQTT 改 broker 地址时, 响应发出时 client 需仍在运行 */
    reply_ok(id, "mqtt_set");
    if (s_mqtt_url[0] == '\0') {
        mqtt_service_stop();   /* 幂等, 未运行时为 no-op */
        ESP_LOGI(TAG, "mqtt url cleared (fallback to http polling)");
    } else {
        /* 地址变更时先停旧连接再启动, 确保新地址生效 */
        mqtt_service_stop();
        mqtt_start_if_configured();
        ESP_LOGI(TAG, "mqtt url saved: %s", s_mqtt_url);
    }
}

/** mqtt_get: 查询 MQTT broker 地址与运行状态 */
static void handle_mqtt_get(int id)
{
    cJSON *r = cJSON_CreateObject();
    if (!r) return;
    cJSON_AddNumberToObject(r, "v", BT_CFG_PROTO_VERSION);
    if (id > 0) cJSON_AddNumberToObject(r, "id", id);
    cJSON_AddStringToObject(r, "cmd", "mqtt_get");
    cJSON_AddStringToObject(r, "status", "ok");
    if (s_mqtt_url[0] != '\0') {
        cJSON_AddStringToObject(r, "url", s_mqtt_url);
    } else {
        cJSON_AddNullToObject(r, "url");
    }
    cJSON_AddBoolToObject(r, "running", mqtt_service_is_running());
    send_json(r);
    cJSON_Delete(r);
}

/** 分发单条已解析的请求 */
static void dispatch(cJSON *root)
{
    int id = 0;
    cJSON *jid = cJSON_GetObjectItem(root, "id");
    if (cJSON_IsNumber(jid)) {
        int v = (int)jid->valuedouble;
        id = (v > 0 && v <= 65535) ? v : 0;
    }

    cJSON *jv = cJSON_GetObjectItem(root, "v");
    if (cJSON_IsNumber(jv) && (int)jv->valuedouble != BT_CFG_PROTO_VERSION) {
        reply_err(id, "", ERR_INVALID_ARG, "unsupported proto version");
        return;
    }

    const char *cmd = cJSON_GetStringValue(cJSON_GetObjectItem(root, "cmd"));
    if (cmd == NULL) {
        reply_err(id, "", ERR_BAD_JSON, "missing cmd");
        return;
    }

    if      (strcmp(cmd, "ping") == 0)           handle_ping(id);
    else if (strcmp(cmd, "info") == 0)           handle_info(id);
    else if (strcmp(cmd, "wifi_set") == 0)       handle_wifi_set(id, root);
    else if (strcmp(cmd, "wifi_connect") == 0)   handle_wifi_connect(id);
    else if (strcmp(cmd, "wifi_disconnect") == 0) handle_wifi_disconnect(id);
    else if (strcmp(cmd, "wifi_status") == 0)    handle_wifi_status(id);
    else if (strcmp(cmd, "wifi_reset") == 0)     handle_wifi_reset(id);
    else if (strcmp(cmd, "server_set") == 0)     handle_server_set(id, root);
    else if (strcmp(cmd, "server_get") == 0)     handle_server_get(id);
    else if (strcmp(cmd, "mqtt_set") == 0)       handle_mqtt_set(id, root);
    else if (strcmp(cmd, "mqtt_get") == 0)       handle_mqtt_get(id);
    else if (strcmp(cmd, "pull_now") == 0)       handle_pull_now(id);
    else reply_err(id, cmd, ERR_UNKNOWN_CMD, NULL);
}

/**
 * MQTT cmd 通道命令白名单: WiFi 配网类指令仅支持蓝牙(用户约定), 走 MQTT 回 ERR_BLE_ONLY。
 * 理由: 配网发生在设备尚未联网/未接入 MQTT 的阶段, 只能依赖蓝牙近场配置。
 */
static bool cmd_allowed_via_mqtt(const char *cmd)
{
    return strcmp(cmd, "ping") == 0 || strcmp(cmd, "info") == 0 ||
           strcmp(cmd, "server_set") == 0 || strcmp(cmd, "server_get") == 0 ||
           strcmp(cmd, "mqtt_set") == 0 || strcmp(cmd, "mqtt_get") == 0 ||
           strcmp(cmd, "pull_now") == 0;
}

/** MQTT cmd 通道命令处理(工作任务上下文): 复用 BLE 命令分发, 响应改走 resp topic */
static void handle_mqtt_cmd(char *json, size_t len)
{
    (void)len;
    cJSON *root = cJSON_Parse(json);
    free(json);   /* 缓冲所有权在本函数终结 */
    if (root == NULL) {
        ESP_LOGW(TAG, "mqtt cmd unparseable");
        return;
    }

    int id = 0;
    cJSON *jid = cJSON_GetObjectItem(root, "id");
    if (cJSON_IsNumber(jid)) {
        int v = (int)jid->valuedouble;
        id = (v > 0 && v <= 65535) ? v : 0;
    }
    const char *cmd = cJSON_GetStringValue(cJSON_GetObjectItem(root, "cmd"));
    if (cmd == NULL) {
        reply_err(id, "", ERR_BAD_JSON, "missing cmd");
        cJSON_Delete(root);
        return;
    }
    if (!cmd_allowed_via_mqtt(cmd)) {
        reply_err(id, cmd, ERR_BLE_ONLY, "wifi commands are bluetooth-only");
        cJSON_Delete(root);
        return;
    }

    s_reply_via_mqtt = true;
    dispatch(root);
    s_reply_via_mqtt = false;
    cJSON_Delete(root);
}

/* ==================================================================
 * BT 接收钩子(NimBLE host 任务上下文)
 * ================================================================== */

/* 跨回调行重组: 一行画面(400 字符)或一条 JSON 可能被对端蓝牙栈按 MTU
 * 拆成多次回调送达(Windows 等平台会自动分片 write-without-response),
 * 必须按 '\n' 重组出完整行再处理, 否则一行画面会被当成两行写入,
 * 导致屏幕内容纵向翻倍、行间混入右半行(上半部分被拉长)。 */
static char   s_rx_line[BT_MAX_DATA_LEN + 1];
static size_t s_rx_line_len = 0;
static bool   s_rx_overflow = false;

/** 处理一条完整行(不含 '\n') */
static void process_line(char *line)
{
    size_t l = strlen(line);
    while (l > 0 && (line[l - 1] == '\r' || line[l - 1] == ' ')) {
        line[--l] = '\0';
    }
    if (l == 0) {
        return;
    }

    /* ---- 蓝牙 FRAME 帧协议(旧版推送): FRAME → 每行一条像素行 → END ----
     * 每字符一个像素: '0'=白 '1'=黑 '2'=红, 其余按白处理(与后端位图约定一致)。
     * 逐像素直接写入 despi 帧缓冲, END 后投递工作任务刷屏(SPI 传输不在 host 任务做)。 */
    if (s_frame_mode && strcmp(line, "END") != 0 && line[0] != '{') {
        for (int x = 0; line[x] != '\0'; x++) {
            if (line[x] == '1') {
                despi_c02_draw_pixel(x, s_frame_row, DESPI_C02_BLACK);
            } else if (line[x] == '2') {
                despi_c02_draw_pixel(x, s_frame_row, DESPI_C02_RED);
            }
        }
        s_frame_row++;
        return;
    }
    if (strcmp(line, "END") == 0 && s_frame_mode) {
        s_frame_mode = false;
        ESP_LOGI(TAG, "FRAME received: %d rows, refresh queued", s_frame_row);
        work_item_t item = { .cmd = WORK_CMD_FRAME_REFRESH };
        xQueueSend(s_work_queue, &item, 0);
        return;
    }
    if (strcmp(line, "FRAME") == 0) {
        despi_c02_clear_color(DESPI_C02_WHITE);
        s_frame_row = 0;
        s_frame_mode = true;
        ESP_LOGI(TAG, "FRAME push started");
        return;
    }

    /* ---- JSON v1 协议 ---- */
    cJSON *root = cJSON_Parse(line);
    if (root == NULL) {
        /* 非 JSON 垃圾行(如杂散帧数据)只记日志不回复:
         * 逐条回复会洪泛 TX, 耗尽控制器 mbuf 导致掉线(MBUF alloc stuck)。 */
        ESP_LOGW(TAG, "RX unparseable line (%u bytes): \"%.100s\"",
                 (unsigned)l, line);
        return;
    }
    cJSON *jcmd = cJSON_GetObjectItem(root, "cmd");
    if (!cJSON_IsString(jcmd) || jcmd->valuestring[0] == '\0') {
        ESP_LOGW(TAG, "RX line missing cmd (%u bytes): \"%.100s\"",
                 (unsigned)l, line);
    }
    dispatch(root);
    cJSON_Delete(root);
}

static void bt_config_on_receive(const char *data, size_t len, void *user_arg)
{
    (void)user_arg;

    /* 逐字节喂入行缓冲, 遇 '\n' 重组出完整行交给 process_line; 超长行丢弃 */
    for (size_t i = 0; i < len; i++) {
        char c = data[i];
        if (c == '\n') {
            if (s_rx_overflow) {
                ESP_LOGW(TAG, "RX line overflow, dropped");
            } else {
                s_rx_line[s_rx_line_len] = '\0';
                process_line(s_rx_line);
            }
            s_rx_line_len = 0;
            s_rx_overflow = false;
            continue;
        }
        if (s_rx_line_len < BT_MAX_DATA_LEN) {
            s_rx_line[s_rx_line_len++] = c;
        } else {
            s_rx_overflow = true;
        }
    }
}

/* ==================================================================
 * 公开 API
 * ================================================================== */

esp_err_t bt_config_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    /* 0. 从 NVS 加载后端服务地址、设备密钥与 MQTT 地址(未配置则保持空串) */
    nvs_handle_t h;
    if (nvs_open(BT_CFG_SERVER_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_server_url);
        if (nvs_get_str(h, BT_CFG_SERVER_NVS_KEY, s_server_url, &len) == ESP_OK) {
            ESP_LOGI(TAG, "server url loaded from NVS: %s", s_server_url);
        }
        len = sizeof(s_device_key);
        nvs_get_str(h, BT_CFG_SERVER_KEY_NVS, s_device_key, &len);
        len = sizeof(s_mqtt_url);
        nvs_get_str(h, BT_CFG_MQTT_NVS_KEY, s_mqtt_url, &len);
        nvs_close(h);
    }

    /* 1. WiFi 子系统(内部会从 NVS 加载历史配网信息) */
    esp_err_t err = wifi_service_init();
    if (err != ESP_OK) {
        return err;
    }

    /* 2. 蓝牙协议栈 + NUS 广播 */
    err = bt_module_init();
    if (err != ESP_OK) {
        return err;
    }

    /* 3. 工作队列 + 任务 */
    if (s_work_queue == NULL) {
        s_work_queue = xQueueCreate(BT_CFG_QUEUE_LEN, sizeof(work_item_t));
        if (s_work_queue == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    static bool task_created = false;
    if (!task_created) {
        if (xTaskCreate(bt_config_worker_task, "bt_cfg_work",
                        BT_CFG_WORK_STACK, NULL, BT_CFG_WORK_PRIO, NULL) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
        task_created = true;
    }

    /* 4. 注册接收钩子(JSON 命令解析入口) */
    err = bt_register_on_receive(bt_config_on_receive, NULL);
    if (err != ESP_OK) {
        return err;
    }

    /* 4.2 注册页面事件 sink: MQTT 运行中把事件同步转发到 gazette/{sn}/event */
    page_client_set_event_sink(mqtt_event_sink);

    /* 4.5 定时自动拉取云端画面(5 分钟一次, 联网且已配后端时生效) */
    if (s_auto_pull_timer == NULL) {
        const esp_timer_create_args_t timer_args = {
            .callback = auto_pull_timer_cb,
            .name = "auto_pull",
        };
        if (esp_timer_create(&timer_args, &s_auto_pull_timer) == ESP_OK) {
            esp_timer_start_periodic(s_auto_pull_timer, BT_CFG_AUTO_PULL_PERIOD_US);
        } else {
            ESP_LOGE(TAG, "create auto pull timer failed");
        }
    }

    /* 5. NVS 有配网记录则上电自动连 WiFi → 联网后自动拉画面刷屏。
     *    独立设备形态: 上电即用, 无需网页/手机重新配网。 */
    if (wifi_service_has_credentials()) {
        s_connecting = true;
        work_item_t item = { .cmd = WORK_CMD_CONNECT };
        if (xQueueSend(s_work_queue, &item, 0) == pdTRUE) {
            ESP_LOGI(TAG, "credentials found in NVS, auto-connecting WiFi...");
        } else {
            s_connecting = false;
        }
    }

    s_initialized = true;
    ESP_LOGI(TAG, "bt_config ready: proto=v%d, adv as \"%s\", ssid %s",
             BT_CFG_PROTO_VERSION, BT_DEVICE_NAME,
             wifi_service_has_credentials() ? "loaded from NVS" : "not configured");
    return ESP_OK;
}

esp_err_t bt_config_deinit(void)
{
    if (!s_initialized) {
        return ESP_OK;
    }
    bt_module_deinit();
    s_initialized = false;
    s_connecting = false;
    return ESP_OK;
}

bool bt_config_is_connecting(void)
{
    return s_connecting;
}

bool bt_config_get_server_url(char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0) {
        return false;
    }
    if (s_server_url[0] == '\0') {
        buf[0] = '\0';
        return false;
    }
    strlcpy(buf, s_server_url, buf_len);
    return true;
}

void bt_config_get_device_sn(char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0) return;
    strlcpy(buf, BT_CFG_DEVICE_SN, buf_len);
}

bool bt_config_get_device_key(char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0) {
        return false;
    }
    if (s_device_key[0] == '\0') {
        buf[0] = '\0';
        return false;
    }
    strlcpy(buf, s_device_key, buf_len);
    return true;
}
