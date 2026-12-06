//
// MQTT 服务(mqtt_service)实现: esp-mqtt 封装, 见 include/mqtt_service.h
// 创建于 2026/12/06
//

#include "../include/mqtt_service.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "esp_log.h"
#include "mqtt_client.h"

static const char *TAG = "mqtt_service";

/* ============================ 常量 ============================ */

#define MQTT_TOPIC_PREFIX     "gazette"
#define MQTT_RECV_BUF_SIZE    2048    /* 接收缓冲: 页面消息(48KB)走分片攒包 */
#define MQTT_OUT_BUF_SIZE     1024    /* 发送缓冲: 事件/status 都很小 */
#define MQTT_TASK_STACK       16384   /* mqtts:// 时 TLS 握手在本任务(mbedtls 峰值 ~12-16KB) */
#define MQTT_KEEPALIVE_S      120

/* 状态 topic 的 payload */
#define MQTT_STATUS_ONLINE    "online"
#define MQTT_STATUS_OFFLINE   "offline"

/* ============================ 内部状态 ============================ */

typedef struct {
    char broker_url[128];
    char sn[33];
    char key[129];
    mqtt_service_page_cb_t on_page;
    mqtt_service_cmd_cb_t on_cmd;
} mqtt_state_t;

static mqtt_state_t s_state;
static esp_mqtt_client_handle_t s_client = NULL;
static volatile bool s_running = false;

/* Topic(按当前 sn 生成, start 时填充) */
static char s_topic_page[48];
static char s_topic_cmd[48];
static char s_topic_resp[48];
static char s_topic_event[48];
static char s_topic_status[48];

/* 分片攒包缓冲(MQTT_EVENT_DATA 之间复用) */
static uint8_t *s_page_buf = NULL;
static size_t   s_page_total = 0;

/* ============================ 页面攒包与投递 ============================ */

/** 完整页面就绪: 缓冲所有权移交 on_page 回调 */
static void deliver_page(void)
{
    char *buf = (char *)s_page_buf;
    size_t len = s_page_total;
    s_page_buf = NULL;
    s_page_total = 0;
    ESP_LOGI(TAG, "page complete: %u bytes, handing to callback", (unsigned)len);
    s_state.on_page(buf, len);
}

/** 丢弃当前攒包(超限/异常) */
static void drop_page(const char *reason)
{
    if (s_page_buf) {
        free(s_page_buf);
        s_page_buf = NULL;
        s_page_total = 0;
    }
    ESP_LOGW(TAG, "page dropped: %s", reason);
}

/* ============================ 事件处理 ============================ */

/** 页面 topic 数据处理: 单包直接移交, 分片攒包后移交(缓冲所有权一并移交) */
static void handle_page_data(esp_mqtt_event_handle_t event)
{
    if (event->current_data_offset == 0) {
        if (event->total_data_len == event->data_len) {
            /* 单包完整消息: malloc 拷贝后移交所有权(补 NUL, 页面解析依赖) */
            if (event->data_len > MQTT_SERVICE_PAGE_BUF_MAX) {
                ESP_LOGE(TAG, "page %d bytes > max %d, dropped",
                         event->data_len, MQTT_SERVICE_PAGE_BUF_MAX);
                return;
            }
            uint8_t *buf = malloc(event->data_len + 1);
            if (!buf) {
                ESP_LOGE(TAG, "oom for page (%d bytes)", event->data_len);
                return;
            }
            memcpy(buf, event->data, event->data_len);
            buf[event->data_len] = '\0';
            s_state.on_page((char *)buf, event->data_len);
            return;
        }
        /* 分片首包: total_data_len = 整条消息长度 */
        if (event->total_data_len > MQTT_SERVICE_PAGE_BUF_MAX) {
            ESP_LOGE(TAG, "page %d bytes > max %d, dropped",
                     event->total_data_len, MQTT_SERVICE_PAGE_BUF_MAX);
            return;
        }
        s_page_buf = malloc(event->total_data_len + 1);
        if (!s_page_buf) {
            ESP_LOGE(TAG, "oom for page (%d bytes)", event->total_data_len);
            return;
        }
        s_page_total = event->total_data_len;
        memcpy(s_page_buf, event->data, event->data_len);
        ESP_LOGI(TAG, "page assembling: 0/%u", (unsigned)s_page_total);
    } else {
        /* 后续分片 */
        if (!s_page_buf) {
            ESP_LOGW(TAG, "page fragment without assembly buffer, dropped");
            return;
        }
        if ((size_t)event->current_data_offset + event->data_len > s_page_total) {
            drop_page("fragment overflow");
            return;
        }
        memcpy(s_page_buf + event->current_data_offset, event->data, event->data_len);
        size_t done = event->current_data_offset + event->data_len;
        if (done >= s_page_total) {
            deliver_page();
        } else {
            ESP_LOGD(TAG, "page assembling: %u/%u", (unsigned)done, (unsigned)s_page_total);
        }
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = event_data;
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected, subscribe %s", s_topic_page);
        esp_mqtt_client_subscribe(s_client, s_topic_page, 1);
        if (s_state.on_cmd) {
            esp_mqtt_client_subscribe(s_client, s_topic_cmd, 1);
        }
        esp_mqtt_client_publish(s_client, s_topic_status, MQTT_STATUS_ONLINE,
                                0, 1, 1);
        break;

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "disconnected (auto reconnect enabled)");
        break;

    case MQTT_EVENT_DATA: {
        /* 页面 topic: 分片攒包后移交 on_page */
        if (event->topic_len == (int)strlen(s_topic_page) &&
            strncmp(event->topic, s_topic_page, event->topic_len) == 0) {
            handle_page_data(event);
            break;
        }
        /* 指令 topic: 指令都是小 JSON, 仅支持单包(分片直接丢弃) */
        if (s_state.on_cmd && event->topic_len == (int)strlen(s_topic_cmd) &&
            strncmp(event->topic, s_topic_cmd, event->topic_len) == 0) {
            if (event->total_data_len != event->data_len) {
                ESP_LOGW(TAG, "fragmented cmd (%d/%d bytes), dropped",
                         event->data_len, event->total_data_len);
                break;
            }
            char *buf = malloc(event->data_len + 1);
            if (!buf) {
                ESP_LOGE(TAG, "oom for cmd (%d bytes)", event->data_len);
                break;
            }
            memcpy(buf, event->data, event->data_len);
            buf[event->data_len] = '\0';
            ESP_LOGI(TAG, "cmd received: %.60s", buf);
            s_state.on_cmd(buf, event->data_len);
            break;
        }
        break;
    }
    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "mqtt error: type=%d",
                 event->error_handle ? event->error_handle->error_type : -1);
        break;

    default:
        break;
    }
}

/* ============================ 公开 API ============================ */

esp_err_t mqtt_service_start(const mqtt_service_config_t *cfg)
{
    if (s_running) {
        return ESP_OK;
    }
    if (!cfg || !cfg->broker_url || !cfg->device_sn || !cfg->on_page) {
        return ESP_ERR_INVALID_ARG;
    }

    strlcpy(s_state.broker_url, cfg->broker_url, sizeof(s_state.broker_url));
    strlcpy(s_state.sn, cfg->device_sn, sizeof(s_state.sn));
    if (cfg->device_key) {
        strlcpy(s_state.key, cfg->device_key, sizeof(s_state.key));
    } else {
        s_state.key[0] = '\0';
    }
    s_state.on_page = cfg->on_page;
    s_state.on_cmd = cfg->on_cmd;

    snprintf(s_topic_page, sizeof(s_topic_page), "%s/%s/page", MQTT_TOPIC_PREFIX, s_state.sn);
    snprintf(s_topic_cmd, sizeof(s_topic_cmd), "%s/%s/cmd", MQTT_TOPIC_PREFIX, s_state.sn);
    snprintf(s_topic_resp, sizeof(s_topic_resp), "%s/%s/resp", MQTT_TOPIC_PREFIX, s_state.sn);
    snprintf(s_topic_event, sizeof(s_topic_event), "%s/%s/event", MQTT_TOPIC_PREFIX, s_state.sn);
    snprintf(s_topic_status, sizeof(s_topic_status), "%s/%s/status", MQTT_TOPIC_PREFIX, s_state.sn);

    esp_mqtt_client_config_t c = {
        .broker.address.uri = s_state.broker_url,
        .credentials = {
            .client_id = s_state.sn,
            .username = s_state.sn,
            .authentication.password = s_state.key[0] ? s_state.key : NULL,
        },
        .session = {
            .keepalive = MQTT_KEEPALIVE_S,
            /* LWT: 异常掉线时 broker 自动发布 offline(retain), 服务端可感知 */
            .last_will = {
                .topic = s_topic_status,
                .msg = MQTT_STATUS_OFFLINE,
                .msg_len = strlen(MQTT_STATUS_OFFLINE),
                .qos = 1,
                .retain = 1,
            },
        },
        .task.stack_size = MQTT_TASK_STACK,
        .buffer.size = MQTT_RECV_BUF_SIZE,
        .buffer.out_size = MQTT_OUT_BUF_SIZE,
    };

    s_client = esp_mqtt_client_init(&c);
    if (!s_client) {
        return ESP_ERR_NO_MEM;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_err_t err = esp_mqtt_client_start(s_client);
    if (err != ESP_OK) {
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
        return err;
    }
    s_running = true;
    ESP_LOGI(TAG, "mqtt service started: %s (sn=%s)", s_state.broker_url, s_state.sn);
    return ESP_OK;
}

esp_err_t mqtt_service_stop(void)
{
    if (!s_running || !s_client) {
        return ESP_OK;
    }
    esp_mqtt_client_stop(s_client);
    esp_mqtt_client_destroy(s_client);
    s_client = NULL;
    s_running = false;
    drop_page("service stopped");
    ESP_LOGI(TAG, "mqtt service stopped");
    return ESP_OK;
}

bool mqtt_service_is_running(void)
{
    return s_running;
}

esp_err_t mqtt_service_publish_event(const char *json)
{
    if (!s_running || !s_client) {
        return ESP_ERR_INVALID_STATE;
    }
    /* QoS1: 失败会重传, esp-mqtt 内部拷贝进 outbox, 调用方缓冲可立即释放 */
    int msg_id = esp_mqtt_client_publish(s_client, s_topic_event, json, 0, 1, 0);
    return msg_id >= 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t mqtt_service_publish_resp(const char *json)
{
    if (!s_running || !s_client) {
        return ESP_ERR_INVALID_STATE;
    }
    int msg_id = esp_mqtt_client_publish(s_client, s_topic_resp, json, 0, 1, 0);
    return msg_id >= 0 ? ESP_OK : ESP_FAIL;
}
