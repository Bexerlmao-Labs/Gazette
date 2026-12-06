//
// 页面拉取客户端(page_client)实现
// 流程: 拼 URL(sn/key/hash) → HTTP GET → 栈上提取字段 → image 原地 base64 解码
//       → 按格式(bpp{N}-{msb|lsb})展开成双平面帧缓冲 → 刷屏 → BLE 事件上报
//
// 内存预算(无 PSRAM): HTTP 响应缓冲 48KB 一路用到最后 ——
// 小字段复制到栈, image 的 base64 直接在响应缓冲内原地解码(峰值 ~48KB),
// 解码出的位图展开到静态双平面 30KB。不引入 cJSON 整包解析:
// 它会镜像 ~40KB 的 image 字符串, 峰值 ~90KB 在共存堆上分配失败。
//
// 创建于 2026/11/20
//

#include "../include/page_client.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "cJSON.h"
#include "mbedtls/base64.h"

#include "http_service.h"
#include "despi_c02.h"
#include "bluetooth.h"
#include "bt_config.h"

static const char *TAG = "page_client";

/* ============================ 常量 ============================ */

#define HTTP_BUF_LEN        (48 * 1024)   /* /api/device/display 响应体上限 */
#define MAX_BITMAP_BYTES    (36 * 1024)   /* 解码后位图上限(双平面共 30000B) */

/* 错误码(与协议文档 §4/§8 一致) */
#define ERR_NO_SERVER   "ERR_NO_SERVER"   /* 未配置后端地址(server_set) */
#define ERR_NO_AUTH     "ERR_NO_AUTH"     /* 未配置设备密钥(server_set token) */
#define ERR_HTTP_FAIL   "ERR_HTTP_FAIL"   /* 传输层失败(超时/DNS) */
#define ERR_HTTP_STATUS "ERR_HTTP_STATUS" /* HTTP 状态码 >= 400 */
#define ERR_HTTP_PARSE  "ERR_HTTP_PARSE"  /* 响应 JSON / 位图不合法 */

/* 页面哈希(NVS 持久化, 与 server url 同 namespace) */
#define PAGE_HASH_NVS_NS   "srv_cfg"
#define PAGE_HASH_NVS_KEY  "hash"
#define PAGE_HASH_LEN      64

/* ============================ 内部状态 ============================ */

/* 双平面输出缓冲(静态 BSS, 30KB): B/W 平面 + Red 平面 */
static uint8_t s_plane_bw[DESPI_C02_WIDTH * DESPI_C02_HEIGHT / 8];
static uint8_t s_plane_red[DESPI_C02_WIDTH * DESPI_C02_HEIGHT / 8];

/* 上次成功拉取的页面哈希(RAM + NVS) */
static char s_last_hash[PAGE_HASH_LEN + 1] = "";
static bool s_hash_loaded = false;

/* 页面事件接收器(MQTT 转发), bt_config 初始化时注册 */
static page_event_sink_fn_t s_event_sink = NULL;

void page_client_set_event_sink(page_event_sink_fn_t sink)
{
    s_event_sink = sink;
}

/* ============================ 事件上报 ============================ */

static void send_event(const char *event, const char *code, const char *msg,
                       const char *hash)
{
    cJSON *e = cJSON_CreateObject();
    if (!e) return;
    cJSON_AddNumberToObject(e, "v", 1);
    cJSON_AddStringToObject(e, "status", "event");
    cJSON_AddStringToObject(e, "event", event);
    if (code) cJSON_AddStringToObject(e, "code", code);
    if (msg) cJSON_AddStringToObject(e, "msg", msg);
    if (hash) cJSON_AddStringToObject(e, "hash", hash);

    char *str = cJSON_PrintUnformatted(e);
    if (str) {
        if (strlen(str) > BT_MAX_DATA_LEN) {
            ESP_LOGE(TAG, "event too long, dropped");
        } else {
            bt_send_string(str);   /* 蓝牙未连接时内部仅记日志, 不影响流程 */
        }
        /* MQTT 转发(sink 内部 publish 为入 outbox 拷贝, 可同步调用) */
        if (s_event_sink) {
            s_event_sink(str);
        }
        cJSON_free(str);
    }
    cJSON_Delete(e);
    ESP_LOGI(TAG, "event: %s code=%s msg=%s", event, code ? code : "-",
             msg ? msg : "-");
}

/* ============================ NVS 哈希缓存 ============================ */

static void load_last_hash(void)
{
    if (s_hash_loaded) return;
    nvs_handle_t h;
    if (nvs_open(PAGE_HASH_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_last_hash);
        nvs_get_str(h, PAGE_HASH_NVS_KEY, s_last_hash, &len);
        nvs_close(h);
    }
    s_hash_loaded = true;
}

static void save_last_hash(const char *hash)
{
    strlcpy(s_last_hash, hash, sizeof(s_last_hash));
    nvs_handle_t h;
    if (nvs_open(PAGE_HASH_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, PAGE_HASH_NVS_KEY, hash);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool page_client_get_last_hash(char *buf, size_t buf_len)
{
    if (!buf || buf_len == 0) return false;
    load_last_hash();
    if (s_last_hash[0] == '\0') {
        buf[0] = '\0';
        return false;
    }
    strlcpy(buf, s_last_hash, buf_len);
    return true;
}

/* ============================ 位图展开 ============================ */

/**
 * 提取第 (x,y) 像素的颜色编码: bits 位/像素, 行宽补齐整字节
 * 约定: 0=白 1=黑 2=红, 其余按白色处理
 */
static inline int get_code(const uint8_t *bm, size_t total, int stride,
                           int x, int y, int bits, bool lsb)
{
    int bo = x * bits;                       /* 位偏移(行内) */
    const uint8_t *row = bm + (size_t)y * stride;
    int k = bo / 8;
    int off = bo & 7;
    unsigned mask = (1u << bits) - 1u;

    if (lsb) {
        unsigned v = row[k] >> off;
        if (off + bits > 8 && (size_t)(k + 1) < total) {
            v |= (unsigned)row[k + 1] << (8 - off);
        }
        return (int)(v & mask);
    }
    unsigned v = (unsigned)(row[k] << off);
    if (off + bits > 8 && (size_t)(k + 1) < total) {
        v |= (unsigned)row[k + 1] >> (8 - off);
    }
    return (int)((v >> (8 - bits)) & mask);
}

/** 紧缩位图 → 双平面帧缓冲(尺寸必须为整屏) */
static void unpack_to_planes(const uint8_t *bm, size_t total, int bits, bool lsb)
{
    const int w = DESPI_C02_WIDTH;
    const int h = DESPI_C02_HEIGHT;
    const int stride = (w * bits + 7) / 8;

    /* 默认全白(B/W=1, Red=0), 展开时只改需要的像素 */
    memset(s_plane_bw, 0xFF, sizeof(s_plane_bw));
    memset(s_plane_red, 0x00, sizeof(s_plane_red));

    for (int y = 0; y < h; y++) {
        uint8_t *bw_row = s_plane_bw + (size_t)y * (w / 8);
        uint8_t *red_row = s_plane_red + (size_t)y * (w / 8);
        for (int x = 0; x < w; x++) {
            uint8_t mask = (uint8_t)(0x80 >> (x & 7));
            int code = get_code(bm, total, stride, x, y, bits, lsb);
            if (code == 1) {                 /* 黑: B/W=0 */
                bw_row[x / 8] &= (uint8_t)~mask;
            } else if (code == 2) {          /* 红: B/W=1 + Red=1 */
                red_row[x / 8] |= mask;
            }
            /* 白(0 及其它编码): B/W=1 保持默认 */
        }
    }
}

/* 解析 "bpp{N}-{msb|lsb}" 格式标识 */
static bool parse_format(const char *fmt, int *bits, bool *lsb)
{
    if (!fmt) return false;
    int b = 0;
    char order[8] = { 0 };
    if (sscanf(fmt, "bpp%d-%7s", &b, order) != 2) return false;
    if (b < 1 || b > 4) return false;
    *bits = b;
    *lsb = (strcmp(order, "lsb") == 0);
    return true;
}

/* ============================ JSON 字段提取 ============================ */

/* R 包装由本方后端生成(字段值无转义、无同名嵌套), 平面提取足够可靠。
 * 刻意不用 cJSON 整包解析: 它会镜像 ~40KB 的 image 字符串,
 * 在 WiFi/TLS/BLE 共存的堆上峰值内存分配失败 → "invalid json"。 */

/** 定位 "key":"..." 的字符串值(不修改缓冲), 返回值起点与长度 */
static bool json_locate_string(const char *json, const char *key,
                               const char **val, size_t *val_len)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        p += strlen(pat);
        while (*p == ' ' || *p == '\t') p++;
        if (*p != ':') continue;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '"') continue;
        p++;
        const char *end = strchr(p, '"');
        if (end == NULL) return false;
        *val = p;
        *val_len = (size_t)(end - p);
        return true;
    }
    return false;
}

/** 复制 "key":"..." 的字符串值到栈缓冲 */
static bool json_copy_string(const char *json, const char *key,
                             char *out, size_t out_len)
{
    const char *v = NULL;
    size_t n = 0;
    if (!json_locate_string(json, key, &v, &n)) return false;
    if (n >= out_len) n = out_len - 1;
    memcpy(out, v, n);
    out[n] = '\0';
    return true;
}

/** 解析 "key":数字 */
static bool json_int_value(const char *json, const char *key, int *out)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (p == NULL) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p < '0' || *p > '9') return false;
    *out = (int)strtol(p, NULL, 10);
    return true;
}

/** 解析 "key":true/false, *found 表示字段是否存在 */
static bool json_bool_value(const char *json, const char *key,
                            bool *out, bool *found)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    *found = false;
    const char *p = strstr(json, pat);
    if (p == NULL) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "true", 4) == 0)  { *out = true;  *found = true; return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; *found = true; return true; }
    return false;
}

/* ============================ 拉取主流程 ============================ */

esp_err_t page_client_pull(void)
{
    char url[320];
    char hash[PAGE_HASH_LEN + 1];
    bool has_hash = page_client_get_last_hash(hash, sizeof(hash));

    /* ---- 0. 配置检查 ---- */
    char server[129];
    if (!bt_config_get_server_url(server, sizeof(server))) {
        send_event("pull_failed", ERR_NO_SERVER,
                   "no server url, send server_set first", NULL);
        return ESP_ERR_INVALID_STATE;
    }
    char key[129];
    if (!bt_config_get_device_key(key, sizeof(key))) {
        send_event("pull_failed", ERR_NO_AUTH,
                   "no device key, send server_set with token", NULL);
        return ESP_ERR_INVALID_STATE;
    }

    /* ---- 1. 拼 URL: {server}/api/device/display?sn=&key=[&hash=] ---- */
    char sn[33];
    bt_config_get_device_sn(sn, sizeof(sn));
    int n = snprintf(url, sizeof(url),
                     "%s/api/device/display?sn=%s&key=%s",
                     server, sn, key);
    if (has_hash) {
        snprintf(url + n, sizeof(url) - (size_t)n, "&hash=%s", hash);
    }
    ESP_LOGI(TAG, "pull: %s", url);

    /* ---- 2. HTTP GET ---- */
    char *resp = malloc(HTTP_BUF_LEN);
    if (!resp) {
        send_event("pull_failed", ERR_HTTP_FAIL, "oom for response buffer", NULL);
        return ESP_ERR_NO_MEM;
    }
    size_t resp_len = 0;
    int status = 0;
    esp_err_t err = http_service_get(url, resp, HTTP_BUF_LEN, &resp_len, &status);
    if (err != ESP_OK) {
        free(resp);
        send_event("pull_failed", ERR_HTTP_FAIL, esp_err_to_name(err), NULL);
        return err;
    }
    if (status >= 400) {
        free(resp);
        char msg[48];
        snprintf(msg, sizeof(msg), "http status %d", status);
        send_event("pull_failed", ERR_HTTP_STATUS, msg, NULL);
        return ESP_FAIL;
    }

    /* 解析/刷屏与 MQTT 推送通道共用 page_client_apply */
    return page_client_apply(resp, resp_len);
}

/**
 * 页面 JSON 解析 + base64 原地解码 + 刷屏(MQTT 通道入口, HTTP 通道经 pull 调入)。
 * json 缓冲所有权移交本函数, 所有路径都会 free(json);
 * 调用方保证 json 为 NUL 结尾(mqtt_service 攒包时补 '\0')。
 */
esp_err_t page_client_apply(char *json, size_t len)
{
    char *resp = json;   /* 沿用原实现变量名 */
    (void)len;

    /* ---- 3. 提取 JSON 字段(全部复制到栈上; image 不复制, 稍后原地解码) ---- */
    ESP_LOGI(TAG, "apply parse: heap free=%u, largest block=%u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));

    int code = 0;
    if (!json_int_value(resp, "code", &code)) {
        free(resp);
        send_event("pull_failed", ERR_HTTP_PARSE, "missing code", NULL);
        return ESP_ERR_INVALID_STATE;
    }
    if (code != 0) {
        char message[96] = "biz error";
        json_copy_string(resp, "message", message, sizeof(message));
        free(resp);
        send_event("pull_failed", ERR_HTTP_STATUS, message, NULL);
        return ESP_ERR_INVALID_STATE;
    }

    char cur_hash[PAGE_HASH_LEN + 1] = "";
    json_copy_string(resp, "hash", cur_hash, sizeof(cur_hash));

    bool changed = false, has_changed = false;
    json_bool_value(resp, "changed", &changed, &has_changed);
    if (!has_changed) {
        free(resp);
        send_event("pull_failed", ERR_HTTP_PARSE, "missing data.changed", NULL);
        return ESP_ERR_INVALID_STATE;
    }

    /* ---- 4. 未变化: 上报后直接返回 ---- */
    if (!changed) {
        free(resp);
        send_event("page_unchanged", NULL, NULL, cur_hash);
        ESP_LOGI(TAG, "page unchanged (hash=%s)", cur_hash);
        return ESP_OK;
    }

    /* ---- 5. 校验尺寸 / 格式 ---- */
    char fmt[24] = "";
    int w = 0, h = 0;
    if (!json_copy_string(resp, "format", fmt, sizeof(fmt)) ||
        !json_int_value(resp, "width", &w) ||
        !json_int_value(resp, "height", &h)) {
        free(resp);
        send_event("pull_failed", ERR_HTTP_PARSE, "missing width/height/format", NULL);
        return ESP_ERR_INVALID_STATE;
    }
    if (w != DESPI_C02_WIDTH || h != DESPI_C02_HEIGHT) {
        char msg[64];
        snprintf(msg, sizeof(msg), "size %dx%d != panel %dx%d",
                 w, h, DESPI_C02_WIDTH, DESPI_C02_HEIGHT);
        free(resp);
        send_event("pull_failed", ERR_HTTP_PARSE, msg, NULL);
        return ESP_ERR_INVALID_STATE;
    }
    int bits = 0;
    bool lsb = false;
    if (!parse_format(fmt, &bits, &lsb)) {
        char msg[48];
        snprintf(msg, sizeof(msg), "unsupported format %s", fmt);
        free(resp);
        send_event("pull_failed", ERR_HTTP_PARSE, msg, NULL);
        return ESP_ERR_INVALID_STATE;
    }
    size_t expect = (size_t)(((DESPI_C02_WIDTH * bits + 7) / 8) * DESPI_C02_HEIGHT);
    if (expect == 0 || expect > MAX_BITMAP_BYTES) {
        char msg[64];
        snprintf(msg, sizeof(msg), "expect %u > max %u",
                 (unsigned)expect, (unsigned)MAX_BITMAP_BYTES);
        free(resp);
        send_event("pull_failed", ERR_HTTP_PARSE, msg, NULL);
        return ESP_ERR_INVALID_STATE;
    }

    /* ---- 6. image 原地 base64 解码(不为位图另开缓冲) ----
     * 解码输出(≤30KB)写在响应缓冲起始处; 源在目标之后且 4 进 3 出,
     * 写入位置永远落后读取位置, 前向覆盖安全 */
    const char *b64 = NULL;
    size_t b64_len = 0;
    if (!json_locate_string(resp, "image", &b64, &b64_len)) {
        free(resp);
        send_event("pull_failed", ERR_HTTP_PARSE, "missing image", NULL);
        return ESP_ERR_INVALID_STATE;
    }
    size_t raw_len = 0;
    if (mbedtls_base64_decode((unsigned char *)resp, expect, &raw_len,
                              (const unsigned char *)b64, b64_len) != 0 ||
        raw_len != expect) {
        char msg[64];
        snprintf(msg, sizeof(msg), "image len %u != expect %u",
                 (unsigned)raw_len, (unsigned)expect);
        free(resp);
        send_event("pull_failed", ERR_HTTP_PARSE, msg, NULL);
        return ESP_ERR_INVALID_STATE;
    }

    /* ---- 7. 展开双平面 → 写帧缓冲 → 刷屏 ---- */
    unpack_to_planes((const uint8_t *)resp, raw_len, bits, lsb);
    free(resp);

    /* 展开结果拷入 epaper 库帧缓冲: refresh() 刷的是库内部 fb,
     * 不拷贝的话屏上永远是旧内容 */
    despi_c02_write_planes(s_plane_bw, s_plane_red);

    esp_err_t rerr = despi_c02_refresh();
    if (rerr != ESP_OK) {
        send_event("pull_failed", ERR_HTTP_FAIL, "epaper refresh failed", NULL);
        return rerr;
    }
    despi_c02_partial_setup();

    if (cur_hash[0] != '\0') save_last_hash(cur_hash);
    send_event("page_updated", NULL, NULL, cur_hash);
    ESP_LOGI(TAG, "page updated: %dbpp %s, hash=%s", bits, lsb ? "lsb" : "msb",
             cur_hash);
    return ESP_OK;
}
