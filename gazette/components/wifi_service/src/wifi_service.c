#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_check.h"
#include "wifi_service.h"

static const char *TAG = "wifi_service";

#define WIFI_MAX_SSID_LEN    32
#define WIFI_MAX_PASS_LEN    64

/** 配网信息持久化: NVS namespace 与键名 (协议约定见 docs/bluetooth-communication-protocol.md) */
#define WIFI_NVS_NAMESPACE   "wifi_cfg"
#define WIFI_NVS_KEY_SSID    "ssid"
#define WIFI_NVS_KEY_PWD     "pwd"

/* 事件位 */
#define WIFI_CONNECTED_BIT   BIT0
#define WIFI_FAIL_BIT        BIT1

typedef struct {
    char ssid[WIFI_MAX_SSID_LEN + 1];
    char password[WIFI_MAX_PASS_LEN + 1];
} wifi_credentials_t;

static wifi_credentials_t s_credentials = {
    .ssid = CONFIG_WIFI_SERVICE_DEFAULT_SSID,
    .password = CONFIG_WIFI_SERVICE_DEFAULT_PASSWORD,
};

static EventGroupHandle_t s_event_group = NULL;
static esp_netif_t *s_sta_netif = NULL;
static bool s_initialized = false;
static bool s_wifi_started = false;   /* esp_wifi_start() 是否已调用过 */
static bool s_has_cred = false;       /* 是否已通过 set_credentials / NVS 配置过 */
static int s_retry_count = 0;
static int s_connect_status = 0; /* 0=进行中 1=成功 -1=失败 */

/* ------------------------------------------------------------------ */
/* 事件处理                                                            */
/* ------------------------------------------------------------------ */

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT) {
        switch (event_id) {
        case WIFI_EVENT_STA_START:
            ESP_LOGI(TAG, "STA started, connecting to \"%s\" ...", s_credentials.ssid);
            esp_wifi_connect();
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            ESP_LOGW(TAG, "Disconnected from AP");
            if (s_connect_status == 0) {
                /* 连接阶段：自动重试 */
                s_retry_count++;
                if (s_retry_count <= CONFIG_WIFI_SERVICE_MAX_RETRY) {
                    ESP_LOGI(TAG, "Retry %d/%d ...",
                             s_retry_count, CONFIG_WIFI_SERVICE_MAX_RETRY);
                    esp_wifi_connect();
                } else {
                    ESP_LOGE(TAG, "Connect failed (check SSID/password)");
                    s_connect_status = -1;
                    xEventGroupSetBits(s_event_group, WIFI_FAIL_BIT);
                }
            }
            xEventGroupClearBits(s_event_group, WIFI_CONNECTED_BIT);
            break;
        default:
            break;
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_count = 0;
        s_connect_status = 1;
        xEventGroupSetBits(s_event_group, WIFI_CONNECTED_BIT);
    }
}

/* ------------------------------------------------------------------ */
/* NVS 持久化                                                          */
/* ------------------------------------------------------------------ */

static esp_err_t save_credentials_nvs(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, WIFI_NVS_KEY_SSID, s_credentials.ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(h, WIFI_NVS_KEY_PWD, s_credentials.password);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

bool wifi_service_load_credentials(void)
{
    nvs_handle_t h;
    if (nvs_open(WIFI_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len_ssid = sizeof(s_credentials.ssid);
    size_t len_pwd  = sizeof(s_credentials.password);
    esp_err_t e1 = nvs_get_str(h, WIFI_NVS_KEY_SSID, s_credentials.ssid, &len_ssid);
    esp_err_t e2 = nvs_get_str(h, WIFI_NVS_KEY_PWD,  s_credentials.password, &len_pwd);
    nvs_close(h);

    if (e1 == ESP_OK && e2 == ESP_OK && s_credentials.ssid[0] != '\0') {
        s_has_cred = true;
        ESP_LOGI(TAG, "Loaded credentials from NVS: ssid=\"%s\"", s_credentials.ssid);
        return true;
    }
    return false;
}

bool wifi_service_has_credentials(void)
{
    return s_has_cred;
}

const char *wifi_service_get_ssid(void)
{
    return s_has_cred ? s_credentials.ssid : NULL;
}

esp_err_t wifi_service_clear_credentials(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_erase_key(h, WIFI_NVS_KEY_SSID);
        nvs_erase_key(h, WIFI_NVS_KEY_PWD);
        nvs_commit(h);
        nvs_close(h);
    }

    strlcpy(s_credentials.ssid, CONFIG_WIFI_SERVICE_DEFAULT_SSID,
            sizeof(s_credentials.ssid));
    strlcpy(s_credentials.password, CONFIG_WIFI_SERVICE_DEFAULT_PASSWORD,
            sizeof(s_credentials.password));
    s_has_cred = false;
    ESP_LOGI(TAG, "Credentials cleared (reset to Kconfig defaults)");
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* 公共 API                                                            */
/* ------------------------------------------------------------------ */

esp_err_t wifi_service_set_credentials(const char *ssid, const char *password)
{
    if (ssid == NULL || ssid[0] == '\0' || strlen(ssid) > WIFI_MAX_SSID_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (password == NULL || strlen(password) > WIFI_MAX_PASS_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(s_credentials.ssid, ssid, sizeof(s_credentials.ssid));
    strlcpy(s_credentials.password, password, sizeof(s_credentials.password));
    s_has_cred = true;

    /* 持久化到 NVS，重启后依然生效；写入失败则本次配置不视为成功 */
    esp_err_t err = save_credentials_nvs();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to save credentials to NVS: %s", esp_err_to_name(err));
        return err;
    }

    /* 若已初始化，更新 esp_wifi 配置；不主动连接，连接由 wifi_service_connect() 触发 */
    if (s_initialized) {
        wifi_config_t cfg = { 0 };
        strlcpy((char *)cfg.sta.ssid, s_credentials.ssid, sizeof(cfg.sta.ssid));
        strlcpy((char *)cfg.sta.password, s_credentials.password, sizeof(cfg.sta.password));
        cfg.sta.threshold.authmode = WIFI_AUTH_OPEN; /* 兼容各种加密方式 */
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    }
    ESP_LOGI(TAG, "Credentials set & saved: ssid=\"%s\"", s_credentials.ssid);
    return ESP_OK;
}

esp_err_t wifi_service_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    /* NVS 存储 WiFi 校准数据，失败则擦除重试 */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    s_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               &wifi_event_handler, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    /* NVS 中有历史配网记录则覆盖 Kconfig 默认值 */
    wifi_service_load_credentials();

    wifi_config_t wifi_cfg = { 0 };
    strlcpy((char *)wifi_cfg.sta.ssid, s_credentials.ssid, sizeof(wifi_cfg.sta.ssid));
    strlcpy((char *)wifi_cfg.sta.password, s_credentials.password, sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));

    s_initialized = true;
    ESP_LOGI(TAG, "WiFi service initialized (ssid=\"%s\")", s_credentials.ssid);
    return ESP_OK;
}

esp_err_t wifi_service_connect(void)
{
    if (!s_initialized) {
        ESP_RETURN_ON_FALSE(false, ESP_ERR_INVALID_STATE, TAG,
                            "Call wifi_service_init() first");
    }

    /* 每次连接前都重新应用当前配置(set_credentials 可能已更新) */
    wifi_config_t cfg = { 0 };
    strlcpy((char *)cfg.sta.ssid, s_credentials.ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, s_credentials.password, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));

    s_retry_count = 0;
    s_connect_status = 0;
    xEventGroupClearBits(s_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);

    if (!s_wifi_started) {
        ESP_ERROR_CHECK(esp_wifi_start());      /* STA_START 事件里发起连接 */
        s_wifi_started = true;
    } else {
        esp_wifi_connect();                     /* 已启动过，直接发起连接 */
    }

    /* 阻塞等待：拿到 IP 或重试耗尽 */
    EventBits_t bits = xEventGroupWaitBits(s_event_group,
                                           WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(CONFIG_WIFI_SERVICE_CONNECT_TIMEOUT_MS));
    if (bits & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }
    if (bits & WIFI_FAIL_BIT) {
        return ESP_FAIL;
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t wifi_service_disconnect(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    s_connect_status = -1;
    return esp_wifi_disconnect();
}

bool wifi_service_is_connected(void)
{
    return s_event_group &&
           (xEventGroupGetBits(s_event_group) & WIFI_CONNECTED_BIT);
}

esp_err_t wifi_service_wait_connected(uint32_t timeout_ms)
{
    if (!s_event_group) {
        return ESP_ERR_INVALID_STATE;
    }
    EventBits_t bits = xEventGroupWaitBits(s_event_group, WIFI_CONNECTED_BIT,
                                           pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    return (bits & WIFI_CONNECTED_BIT) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t wifi_service_get_ip_str(char *ip_buf, size_t buf_len)
{
    if (!s_initialized || !wifi_service_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_netif_ip_info_t info;
    ESP_ERROR_CHECK(esp_netif_get_ip_info(s_sta_netif, &info));
    snprintf(ip_buf, buf_len, IPSTR, IP2STR(&info.ip));
    return ESP_OK;
}

int8_t wifi_service_get_rssi(void)
{
    if (!wifi_service_is_connected()) {
        return 0;
    }
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        return ap.rssi;
    }
    return 0;
}
