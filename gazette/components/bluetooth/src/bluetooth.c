//
// 蓝牙模块(单例)实现
// 基于 NimBLE 的 BLE UART 风格服务(NUS)
// 创建于 2026/11/19
//

#include "../include/bluetooth.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_att.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "bt_module";

/* 前向声明 */
static int bt_gap_event_cb(struct ble_gap_event *event, void *arg);
static void bt_start_advertising(void);

/* ==================================================================
 * 单例内部状态
 * ================================================================== */

typedef struct {
    bool                    initialized;

    /* 互斥保护:钩子表 + 连接状态 + 发送操作 */
    SemaphoreHandle_t       lock;

    /* 连接状态 */
    volatile uint16_t       conn_handle;     /* 无连接时为 BLE_HS_CONN_HANDLE_NONE */
    volatile bool           tx_subscribed;   /* 对端是否已订阅 TX 特征(notify) */

    /* 钩子表(由模块持有回调与用户参数) */
    bt_on_connect_fn_t      on_connect;      void *on_connect_arg;
    bt_on_disconnect_fn_t   on_disconnect;   void *on_disconnect_arg;
    bt_on_receive_fn_t      on_receive;      void *on_receive_arg;
    bt_on_send_fn_t         on_send;         void *on_send_arg;
} bt_module_t;

static bt_module_t s_bt = {
    .initialized   = false,
    .lock          = NULL,
    .conn_handle   = BLE_HS_CONN_HANDLE_NONE,
    .tx_subscribed = false,
};

/* ==================================================================
 * GATT 服务定义: Nordic UART Service (NUS)
 * ================================================================== */

/* UUID 以小端字节序书写 */
static const ble_uuid128_t nus_svc_uuid = BLE_UUID128_INIT(
        0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
        0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);

static const ble_uuid128_t nus_rx_chr_uuid = BLE_UUID128_INIT(  /* 中心设备写 -> 本机接收 */
        0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
        0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);

static const ble_uuid128_t nus_tx_chr_uuid = BLE_UUID128_INIT(  /* 本机 notify -> 中心设备 */
        0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
        0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

/* 注册完成后由 NimBLE 填写的 TX 特征属性句柄 */
static uint16_t nus_tx_chr_handle;

/* 接收缓冲区:回调时拷贝一份并补 '\0',以 String 形式交给钩子 */
static char s_rx_buf[BT_MAX_DATA_LEN + 1];

/* 取出当前钩子(线程安全快照),避免在持锁状态下调用用户回调 */
#define BT_SNAPSHOT(field)                            \
    ({                                                \
        __typeof__(s_bt.field) cb_;                   \
        xSemaphoreTake(s_bt.lock, portMAX_DELAY);     \
        cb_ = s_bt.field;                             \
        void *arg_ = s_bt.field##_arg;                \
        xSemaphoreGive(s_bt.lock);                    \
        s_bt.field##_arg = arg_;                      \
        cb_;                                          \
    })

static int
nus_rx_chr_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                     struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint16_t total = 0;

    /* 拼接可能的长写分包 */
    for (struct os_mbuf *m = ctxt->om; m != NULL; m = SLIST_NEXT(m, om_next)) {
        uint16_t avail = (uint16_t)(sizeof(s_rx_buf) - 1 - total);
        if (avail == 0) {
            ESP_LOGW(TAG, "RX truncated to %u bytes", (unsigned)total);
            break;
        }
        uint16_t n = (uint16_t)OS_MBUF_PKTLEN(m);
        if (n > avail) {
            n = avail;
        }
        if (os_mbuf_copydata(m, 0, n, s_rx_buf + total) != 0) {
            return BLE_ATT_ERR_UNLIKELY;
        }
        total += n;
    }
    s_rx_buf[total] = '\0';

    ESP_LOGD(TAG, "RX %u bytes", (unsigned)total);

    bt_on_receive_fn_t cb;
    void *cb_arg;
    xSemaphoreTake(s_bt.lock, portMAX_DELAY);
    cb = s_bt.on_receive;
    cb_arg = s_bt.on_receive_arg;
    xSemaphoreGive(s_bt.lock);

    if (cb) {
        cb(s_rx_buf, total, cb_arg);      /* 以 String 格式原样传入 */
    }
    return 0;
}

static int
nus_tx_chr_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                     struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    /* TX 特征为 notify-only,仅 CCCD 访问由协议栈自动处理,不应到达这里 */
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

static const struct ble_gatt_svc_def nus_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = (ble_uuid_t *)&nus_svc_uuid,
        .characteristics = (struct ble_gatt_chr_def[]) {
            { /* RX: 中心设备 -> 本机, Write / WriteNoRsp */
              .uuid = (ble_uuid_t *)&nus_rx_chr_uuid,
              .access_cb = nus_rx_chr_access_cb,
              .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            { /* TX: 本机 -> 中心设备, Notify (CCCD 由协议栈自动添加) */
              .uuid = (ble_uuid_t *)&nus_tx_chr_uuid,
              .access_cb = nus_tx_chr_access_cb,
              .flags = BLE_GATT_CHR_F_NOTIFY,
              .val_handle = &nus_tx_chr_handle,
            },
            { 0 }, /* 结束 */
        },
    },
    { 0 }, /* 结束 */
};

/* ==================================================================
 * GAP 广播
 * ================================================================== */

static void
bt_start_advertising(void)
{
    struct ble_gap_adv_params adv_params = { 0 };
    struct ble_hs_adv_fields fields = { 0 };

    /* 广播包:标志 + 完整设备名 */
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    const char *name = ble_svc_gap_device_name();
    fields.name = (uint8_t *)name;
    fields.name_len = (uint8_t)strlen(name);
    fields.name_is_complete = 1;
    if (ble_gap_adv_set_fields(&fields) != 0) {
        ESP_LOGE(TAG, "failed to set adv fields");
        return;
    }

    /* 扫描响应:完整 128-bit NUS Service UUID */
    struct ble_hs_adv_fields rsp = { 0 };
    rsp.uuids128 = (ble_uuid128_t *)&nus_svc_uuid;
    rsp.num_uuids128 = 1;
    rsp.uuids128_is_complete = 1;
    if (ble_gap_adv_rsp_set_fields(&rsp) != 0) {
        ESP_LOGE(TAG, "failed to set adv rsp fields");
        return;
    }

    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = BLE_GAP_ADV_ITVL_MS(50);
    adv_params.itvl_max = BLE_GAP_ADV_ITVL_MS(100);

    if (ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                          &adv_params, bt_gap_event_cb, NULL) != 0) {
        ESP_LOGE(TAG, "failed to start advertising");
        return;
    }
    ESP_LOGI(TAG, "advertising as \"%s\"", name);
}

static int
bt_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        if (event->connect.status == 0) {
            s_bt.conn_handle = event->connect.conn_handle;
            s_bt.tx_subscribed = false;
            ESP_LOGI(TAG, "connected, conn_handle=%u", event->connect.conn_handle);

            bt_on_connect_fn_t cb;
            void *cb_arg;
            xSemaphoreTake(s_bt.lock, portMAX_DELAY);
            cb = s_bt.on_connect;
            cb_arg = s_bt.on_connect_arg;
            xSemaphoreGive(s_bt.lock);
            if (cb) {
                cb(event->connect.conn_handle, cb_arg);
            }
        } else {
            /* 连接失败,重新广播 */
            bt_start_advertising();
        }
        break;
    }

    case BLE_GAP_EVENT_DISCONNECT: {
        uint16_t handle = event->disconnect.conn.conn_handle;
        int reason = event->disconnect.reason;
        ESP_LOGI(TAG, "disconnected, conn_handle=%u reason=0x%02x", handle, reason);

        s_bt.conn_handle = BLE_HS_CONN_HANDLE_NONE;
        s_bt.tx_subscribed = false;

        bt_on_disconnect_fn_t cb;
        void *cb_arg;
        xSemaphoreTake(s_bt.lock, portMAX_DELAY);
        cb = s_bt.on_disconnect;
        cb_arg = s_bt.on_disconnect_arg;
        xSemaphoreGive(s_bt.lock);
        if (cb) {
            cb(handle, reason, cb_arg);
        }

        bt_start_advertising();   /* 断开后自动重新广播 */
        break;
    }

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU updated: %u", event->mtu.value);
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        /* 系统级配对后 Windows 会请求加密; 记录结果便于排查 */
        ESP_LOGI(TAG, "encryption change, conn=%u status=%d",
                 event->enc_change.conn_handle, event->enc_change.status);
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* 同一设备重复配对(密钥不匹配): 删除旧绑定并重试 */
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ESP_LOGW(TAG, "repeat pairing, dropping old bond for peer");
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    case BLE_GAP_EVENT_SUBSCRIBE: {
        if (event->subscribe.attr_handle == nus_tx_chr_handle) {
            s_bt.tx_subscribed = (event->subscribe.cur_notify != 0);
            ESP_LOGI(TAG, "TX notify %s by conn %u",
                     s_bt.tx_subscribed ? "subscribed" : "unsubscribed",
                     event->subscribe.conn_handle);
        }
        return 0;
    }

    default:
        break;
    }
    return 0;
}

/* ==================================================================
 * NimBLE host 回调
 * ================================================================== */

static void
bt_on_stack_sync(void)
{
    /* 协议栈同步完成后推导地址并开始广播 */
    ble_addr_t addr = { 0 };
    int rc = ble_hs_id_infer_auto(0, addr.val);
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to infer address, rc=%d", rc);
        return;
    }
    ESP_LOGI(TAG, "device address: %02x:%02x:%02x:%02x:%02x:%02x",
             addr.val[5], addr.val[4], addr.val[3],
             addr.val[2], addr.val[1], addr.val[0]);
    bt_start_advertising();
}

static void
bt_on_stack_reset(int reason)
{
    ESP_LOGW(TAG, "host stack reset, reason=%d", reason);
}

static void
bt_host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();   /* 阻塞直到 nimble_port_stop() */
    nimble_port_freertos_deinit();
}

/* ==================================================================
 * 公开 API 实现
 * ================================================================== */

esp_err_t bt_module_init(void)
{
    esp_err_t err;

    if (s_bt.initialized) {
        return ESP_OK;               /* 幂等:单例已初始化 */
    }

    /* 互斥量(后续所有状态操作都依赖它) */
    if (s_bt.lock == NULL) {
        s_bt.lock = xSemaphoreCreateMutex();
        if (s_bt.lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    /* NVS(协议栈地址信息存储依赖) */
    err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* 启动 NimBLE controller + host */
    err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(err));
        return err;
    }

    ble_hs_cfg.sync_cb  = bt_on_stack_sync;
    ble_hs_cfg.reset_cb = bt_on_stack_reset;

    /* 安全配置: 支持 Just Works 配对/绑定(系统级配对可用, 不强制加密)。
     * 不配置的话 Windows 系统配对会在建连后因无法加密主动断开(reason=0x213),
     * 导致 Web Bluetooth 永远连不上。 */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm    = 0;   /* Just Works, 无 MITM 保护 */
    ble_hs_cfg.sm_sc      = 1;   /* LE Secure Connections */
    ble_hs_cfg.sm_io_cap  = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    /* 绑定密钥持久化到 NVS 由协议栈内部完成(IDF 6 已自动调用 store 初始化) */

    /* GAP / GATT 服务注册 */
    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(nus_svcs);
    rc |= ble_gatts_add_svcs(nus_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to register GATT services, rc=%d", rc);
        nimble_port_deinit();
        return ESP_FAIL;
    }

    rc = ble_svc_gap_device_name_set(BT_DEVICE_NAME);
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to set device name, rc=%d", rc);
        nimble_port_deinit();
        return ESP_FAIL;
    }

    /* 尽量大的 MTU,减小发送分包 */
    ble_att_set_preferred_mtu(512);

    xSemaphoreTake(s_bt.lock, portMAX_DELAY);
    s_bt.initialized = true;
    xSemaphoreGive(s_bt.lock);

    /* 启动 host 任务 (FreeRTOS) */
    nimble_port_freertos_init(bt_host_task);

    ESP_LOGI(TAG, "bluetooth module initialized, name=\"%s\"", BT_DEVICE_NAME);
    return ESP_OK;
}

esp_err_t bt_module_deinit(void)
{
    SemaphoreHandle_t lock;

    xSemaphoreTake(s_bt.lock, portMAX_DELAY);
    if (!s_bt.initialized) {
        xSemaphoreGive(s_bt.lock);
        return ESP_OK;
    }
    s_bt.initialized = false;
    s_bt.conn_handle = BLE_HS_CONN_HANDLE_NONE;
    s_bt.tx_subscribed = false;
    xSemaphoreGive(s_bt.lock);

    if (ble_gap_conn_active()) {
        ble_gap_terminate(s_bt.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    ble_gap_adv_stop();

    if (nimble_port_stop() == 0) {
        nimble_port_deinit();
    }

    lock = s_bt.lock;
    s_bt.lock = NULL;
    vSemaphoreDelete(lock);

    ESP_LOGI(TAG, "bluetooth module deinitialized");
    return ESP_OK;
}

bool bt_module_is_connected(void)
{
    return s_bt.conn_handle != BLE_HS_CONN_HANDLE_NONE;
}

/* ------------------------- 钩子注册 ------------------------- */

esp_err_t bt_register_on_connect(bt_on_connect_fn_t cb, void *user_arg)
{
    if (cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_bt.lock, portMAX_DELAY);
    s_bt.on_connect = cb;
    s_bt.on_connect_arg = user_arg;
    xSemaphoreGive(s_bt.lock);
    return ESP_OK;
}

esp_err_t bt_register_on_disconnect(bt_on_disconnect_fn_t cb, void *user_arg)
{
    xSemaphoreTake(s_bt.lock, portMAX_DELAY);
    s_bt.on_disconnect = cb;
    s_bt.on_disconnect_arg = user_arg;
    xSemaphoreGive(s_bt.lock);
    return ESP_OK;
}

esp_err_t bt_register_on_receive(bt_on_receive_fn_t cb, void *user_arg)
{
    if (cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_bt.lock, portMAX_DELAY);
    s_bt.on_receive = cb;
    s_bt.on_receive_arg = user_arg;
    xSemaphoreGive(s_bt.lock);
    return ESP_OK;
}

esp_err_t bt_register_on_send(bt_on_send_fn_t cb, void *user_arg)
{
    xSemaphoreTake(s_bt.lock, portMAX_DELAY);
    s_bt.on_send = cb;
    s_bt.on_send_arg = user_arg;
    xSemaphoreGive(s_bt.lock);
    return ESP_OK;
}

/* --------------------------- 发送 --------------------------- */

static esp_err_t
bt_send_internal(const uint8_t *data, size_t len)
{
    esp_err_t err;
    int status;
    uint16_t conn;
    bool connected;
    bool subscribed;
    bt_on_send_fn_t cb;
    void *cb_arg;

    if (data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len > BT_MAX_DATA_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    xSemaphoreTake(s_bt.lock, portMAX_DELAY);
    connected   = (s_bt.conn_handle != BLE_HS_CONN_HANDLE_NONE);
    subscribed  = s_bt.tx_subscribed;
    conn        = s_bt.conn_handle;
    cb          = s_bt.on_send;
    cb_arg      = s_bt.on_send_arg;
    xSemaphoreGive(s_bt.lock);

    if (!connected) {
        ESP_LOGW(TAG, "send failed: no connection");
        status = BLE_HS_ENOTCONN;
        err = ESP_ERR_INVALID_STATE;
    } else if (!subscribed) {
        ESP_LOGW(TAG, "send failed: peer not subscribed to TX");
        status = BLE_HS_ENOTCONN;
        err = ESP_ERR_INVALID_STATE;
    } else {
        /* 协议约定单行 JSON 以 '\n' 结尾: 对端按行切分, 缺结尾符会让对端无法解析。
         * 在此统一兜底(已有结尾符则原样发送), 避免每个调用方各自记得补。 */
        uint8_t send_buf[BT_MAX_DATA_LEN + 1];
        bool need_nl = (len > 0 && data[len - 1] != '\n');
        if (need_nl && len >= BT_MAX_DATA_LEN) {
            ESP_LOGW(TAG, "send failed: too long for newline (%u bytes)", (unsigned)len);
            status = BLE_HS_EBADDATA;
            err = ESP_ERR_INVALID_SIZE;
        } else {
            if (need_nl) {
                memcpy(send_buf, data, len);
                send_buf[len] = '\n';
                data = send_buf;
                len++;
            }
            struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
            if (om == NULL) {
                /* mbuf 耗尽: 高频写入(如画面帧)打满 msys 池, 稍后重试即可 */
                ESP_LOGW(TAG, "send failed: mbuf exhausted (ESP_ERR_NO_MEM)");
                status = BLE_HS_ENOMEM;
                err = ESP_ERR_NO_MEM;
            } else {
                status = ble_gatts_notify_custom(conn, nus_tx_chr_handle, om);
                err = (status == 0) ? ESP_OK : ESP_FAIL;
            }
        }
    }

    if (cb) {
        cb((const char *)data, len, status, cb_arg);   /* on_send 钩子 */
    }
    return err;
}

esp_err_t bt_send_string(const char *str)
{
    if (str == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return bt_send_internal((const uint8_t *)str, strlen(str));
}

esp_err_t bt_send_data(const uint8_t *data, size_t len)
{
    return bt_send_internal(data, len);
}
