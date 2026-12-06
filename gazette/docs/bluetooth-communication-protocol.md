# 蓝牙通信协议约定（BLE-NUS 配网协议）

> 约定于 2026-11-19。约束固件（`components/bluetooth` + `components/wifi_service`）
> 与手机 App / 小程序 / 调试工具之间的 BLE 通信格式。
> ✅ **已实现**（2026-11-19）：命令解析在 `components/bt_config/`，NVS 持久化在 `wifi_service`。

## 0. 快速总结

- 传输层：BLE，Nordic UART Service（NUS），数据以 **UTF-8 字符串** 收发，单条消息 ≤ 512 字节。
- 消息格式：**单行 JSON**，一条消息 = 一个 JSON 对象（建议以 `\n` 结尾，固件容忍无结尾符）。
- 配网流程：`wifi_set`（写入账号密码，持久化 NVS）→ `wifi_connect`（连接）→ 收 `wifi_status` 异步事件确认结果。

## 1. 传输层（GATT 层约定）

以下均与 `components/bluetooth/include/bluetooth.h` 中的常量一一对应：

| 项目 | 值 | 说明 |
|------|-----|------|
| 广播设备名 | `gazette` | `BT_DEVICE_NAME` |
| Service UUID | `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` | NUS，`BT_NUS_SERVICE_UUID` |
| RX 特征（App → 设备，写） | `6E400002-...` | Write / Write Without Response，`BT_NUS_RX_CHAR_UUID` |
| TX 特征（设备 → App，Notify） | `6E400003-...` | Notify，需先订阅 CCCD，`BT_NUS_TX_CHAR_UUID` |

规则：

1. **App 必须先订阅 TX 特征（写 CCCD）再发命令**，否则收不到任何回复。
2. 单次写入数据 ≤ **512 字节**（`BT_MAX_DATA_LEN`），超出部分被截断丢弃并回 `ERR_TOO_LONG`。
3. 一条命令 = 一次完整 JSON 对象；若 App 分多次写入（长写/分包），固件按 mbuf 链自动拼接，
   但 **不建议** 依赖分包，尽量在 MTU 内一次写完。
4. 数据为 UTF-8 文本；WiFi 名称/密码中若含非 ASCII 字符直接用 UTF-8 编码即可，无需转义。
5. 设备同一时间只维持一个连接；已被占用时新连接会把旧连接挤掉（默认 NimBLE 行为）。

## 2. 消息格式

### 2.1 App → 设备（请求）

```json
{"v":1, "id":42, "cmd":"<命令名>", ...参数...}
```

| 字段 | 类型 | 必填 | 说明 |
|------|------|:----:|------|
| `v`   | int    | 否 | 协议版本，当前固定 `1`，缺省按 `1` 处理 |
| `id`  | int    | 否 | 请求序号（1~65535），回复原样带回；用于匹配请求/响应，缺省为 `0` |
| `cmd` | string | 是 | 命令名，见 §3 |
| 其余  | —      | —  | 各命令自己的参数字段 |

未知字段一律忽略；未知 `cmd` 回 `ERR_UNKNOWN_CMD`。

### 2.2 设备 → App（响应 + 事件）

**响应**（对应某条请求，带相同 `id`）：

```json
{"v":1, "id":42, "cmd":"wifi_set", "status":"ok"}
{"v":1, "id":43, "cmd":"wifi_connect", "status":"err", "code":"ERR_WIFI_FAIL", "msg":"password wrong"}
```

**事件**（设备主动上报，无 `id`，`status` 恒为 `"event"`）：

```json
{"v":1, "status":"event", "event":"wifi_connected", "ip":"192.168.1.23", "rssi":-58}
```

| 字段 | 说明 |
|------|------|
| `status` | `"ok"` / `"err"` / `"event"` |
| `code`   | 仅 `err` 时出现，见 §4 错误码 |
| `msg`    | 可选的人类可读说明，App 不应解析其内容 |

规则：每条请求 **必有且只有一个** 响应（即使参数非法也回 `err`）；
事件随时可能出现，App 需按 `status == "event"` 区分。

## 3. 命令定义

### 3.1 `ping` — 连通性测试

```json
→ {"cmd":"ping"}
← {"cmd":"ping","status":"ok","msg":"pong"}
```

### 3.2 `wifi_set` — 配置 WiFi 账号密码 ⭐

```json
→ {"cmd":"wifi_set", "ssid":"MyHome-WiFi", "pwd":"12345678"}
← {"cmd":"wifi_set","status":"ok"}
```

| 参数 | 类型 | 必填 | 限制 |
|------|------|:----:|------|
| `ssid` | string | 是 | 1~32 字节（UTF-8），与 `wifi_service_set_credentials` 上限一致 |
| `pwd`  | string | 是 | 0~64 字节；**开放网络传 `""`**；字段可省略，省略等同 `""` |

行为约定：

1. 合法性校验通过后，先 **写入 NVS 持久化**（namespace `"wifi_cfg"`，键 `"ssid"` / `"pwd"`），再回复 `ok`；
   NVS 写入失败回 `ERR_NVS`（此时不视为配置成功）。
2. `wifi_set` **只保存、不连接**；连接由 `wifi_connect` 显式触发（避免 e-paper 场景下被动耗电）。
3. 重复调用直接覆盖旧配置。
4. 若设备已连网，收到新的 `wifi_set` 后 **不断开**，新配置下次 `wifi_connect` 时生效。
   （App 若要立即切换，先发 `wifi_disconnect` 再 `wifi_connect`。）

> ✅ 实现说明：持久化由 `wifi_service_set_credentials()` 直接完成（namespace `"wifi_cfg"`，
> 键 `"ssid"` / `"pwd"`），`wifi_service_init()` 启动时自动加载历史配置。

### 3.3 `wifi_connect` — 发起连接

```json
→ {"cmd":"wifi_connect"}
← {"cmd":"wifi_connect","status":"ok"}      ← 仅表示"已开始连接"
... (异步，连接结果由事件上报)
← {"status":"event","event":"wifi_connected","ip":"192.168.1.23","rssi":-58}
← {"status":"event","event":"wifi_failed","code":"ERR_WIFI_FAIL","msg":"no ap found"}
```

行为约定：

1. 回复 `ok` 仅表示连接任务已启动，**不代表连上了**；结果以 `wifi_connected` / `wifi_failed` 事件为准。
2. 若未配置过 ssid（NVN 中无记录），回 `ERR_NO_CRED` 且不启动连接。
3. 已连接时再次调用：直接回 `ok` 并立即上报一次 `wifi_connected` 事件（含当前 IP/RSSI）。
4. 事件间隔：连接超时上限 15 秒（`wifi_service_connect` 默认超时），超时上报 `wifi_failed` + `ERR_WIFI_TIMEOUT`。

### 3.4 `wifi_disconnect` — 断开连接

```json
→ {"cmd":"wifi_disconnect"}
← {"cmd":"wifi_disconnect","status":"ok"}
← {"status":"event","event":"wifi_disconnected"}
```

未连接时调用同样回 `ok`（幂等），但不发事件。

### 3.5 `wifi_status` — 查询当前状态

```json
→ {"cmd":"wifi_status"}
← {"cmd":"wifi_status","status":"ok",
   "connected":true, "ip":"192.168.1.23", "rssi":-58,
   "ssid":"MyHome-WiFi", "has_cred":true, "url":"http://192.168.1.5:8080"}
```

| 字段 | 说明 |
|------|------|
| `connected` | 是否已拿到 IP |
| `ip` / `rssi` | 未连接时为 `null` |
| `ssid` | 当前 NVS 中保存的 ssid；从未配置过为 `null` |
| `has_cred` | 是否已通过 `wifi_set` 配置过 |
| `url` | 后端服务地址（§3.8），未配置为 `null` |

> 安全约定：`wifi_status` **不回传密码**，任何命令都不回传 `pwd`。

### 3.6 `wifi_reset` — 清除已保存的配网信息

```json
→ {"cmd":"wifi_reset"}
← {"cmd":"wifi_reset","status":"ok"}
```

擦除 NVS 中的 `ssid`/`pwd`；若当前在线则先断开。用于换绑路由器/清除隐私数据。

### 3.7 `info` — 查询设备信息（App 判断协议版本用）

```json
→ {"cmd":"info"}
← {"cmd":"info","status":"ok",
   "name":"gazette","sn":"GAZETTE0001","proto":1,
   "fw":"0.1.0","model":"GDEY042Z98",
   "width":400,"height":300}
```

| 字段 | 说明 |
|------|------|
| `proto` | 本文档协议版本号，App 据此做兼容判断 |
| `sn`    | 设备序列号（硬编码在固件 `bt_config.h` 的 `BT_CFG_DEVICE_SN`，App 优先采用） |
| `fw`    | 固件版本字符串（`esp_app_get_description()`） |
| `model` | 屏幕型号常量 |
| `width` / `height` | 屏幕像素尺寸，App 连接后据此自动同步画布尺寸 |

### 3.8 `server_set` / `server_get` — 配置后端服务地址 ⭐

设备后续从后端拉取画面（位图）内容，`server_set` 把后端的 base 地址写入 NVS
（namespace `"srv_cfg"`，键 `"url"`，≤128 字节，重启后保留）。
前端编辑器（gazzette-desk）通过此命令把「从哪里取画面」告诉设备。

```json
→ {"cmd":"server_set", "url":"http://192.168.1.5:8080", "token":"<设备密钥，可选>"}
← {"cmd":"server_set","status":"ok"}
→ {"cmd":"server_get"}
← {"cmd":"server_get","status":"ok","url":"http://192.168.1.5:8080","has_token":true}
← {"cmd":"server_get","status":"ok","url":null,"has_token":false}      ← 未配置过
```

行为约定：

1. `url` 必须以 `http://` 或 `https://` 开头（完整 base 地址，含端口，不以 `/` 结尾也可，设备拼接路径时自动处理）；
2. `token` 可选：后端设备密钥（`deviceKey`），拉取画面接口鉴权用，写入 NVS
   （namespace `"srv_cfg"`，键 `"token"`），**任何命令不回传明文**，只回 `has_token`；
3. 校验通过后先写 NVS 再回 `ok`，失败回 `ERR_NVS`；过长回 `ERR_TOO_LONG`，格式错误回 `ERR_INVALID_ARG`；
4. `wifi_status` 响应中的 `url` 字段同样可查询当前值，`has_token` 表示密钥是否已配置。

### 3.9 `pull_now` — 立即从云端拉取画面 ⭐

设备向 `{server}/api/device/display?sn=&key=&hash=` 发起 GET，按后端返回的位图
（`format: bpp{N}-{msb|lsb}`，像素编码 0=白 1=黑 2=红）展开双平面帧缓冲并刷屏。

```json
→ {"cmd":"pull_now"}
← {"cmd":"pull_now","status":"ok"}       ← 仅表示任务已启动
（异步执行，结果走事件）
← {"status":"event","event":"page_updated","hash":"ab12.."}
← {"status":"event","event":"page_unchanged","hash":"ab12.."}      ← 后端 hash 未变化
← {"status":"event","event":"pull_failed","code":"ERR_NO_SERVER","msg":"..."}
```

行为约定：

1. 未联网回 `ERR_WIFI_FAIL`；未配后端地址回 `ERR_NO_SERVER`；未配密钥回 `ERR_NO_AUTH`；
2. 拉取执行中重复调用回 `ERR_BUSY`；结果由 `page_updated` / `page_unchanged` / `pull_failed` 事件上报；
3. 拉取成功后设备记 NVS 保存 hash，下次请求自动带上，后端未变化时免传输；
4. 设备在 `wifi_connected` 事件后会自动触发一次拉取（无需 App 发 `pull_now`）。

### 3.10 `mqtt_set` / `mqtt_get` — 配置 MQTT 推送通道 ⭐

配置后设备改为订阅云端 MQTT 推送获取画面（页面更新从“设备轮询”变为“服务端推送”），
同时设备事件除 BLE 外同步上报到 MQTT。**未配置时自动回落 HTTP 轮询，两者互不影响。**

```json
→ {"cmd":"mqtt_set", "url":"mqtt://192.168.0.243:1883"}
← {"cmd":"mqtt_set","status":"ok"}
→ {"cmd":"mqtt_set", "url":""}                    ← 清除配置（停用 MQTT）
← {"cmd":"mqtt_set","status":"ok"}
→ {"cmd":"mqtt_get"}
← {"cmd":"mqtt_get","status":"ok","url":"mqtt://192.168.0.243:1883","running":true}
← {"cmd":"mqtt_get","status":"ok","url":null,"running":false}      ← 未配置过
```

行为约定：

1. `url` 支持 `mqtt://` `mqtts://`（TLS）`ws://` `wss://` 四种 scheme，≤128 字节；
   空串或 `null` 表示清除配置；写入 NVS（namespace `"srv_cfg"`，键 `"mqtt_url"`），重启后保留；
2. MQTT 用户名 = 设备 SN，密码 = 设备密钥（`server_set` 的 `token`），无需另行配置；
3. Topic 约定（与后端 `DeviceMqttService` 一致，见 `docs/mqtt-migration-plan.md`）：
   - `gazette/{sn}/page`（订阅）页面推送，payload 与 HTTP 响应体完全相同，retain 兜底；
   - `gazette/{sn}/cmd`（订阅）云端下发指令，格式与 BLE 命令一致（`{"v":1,"id":x,"cmd":...}`）；
     **WiFi 配网类指令（wifi_set/wifi_connect/wifi_disconnect/wifi_reset/wifi_status）仅支持
     蓝牙**，走 cmd 通道回 `ERR_BLE_ONLY`（配网发生在设备尚未联网阶段，只能蓝牙近场配置）；
   - `gazette/{sn}/resp`（发布）指令响应，与 BLE 响应 JSON 相同（含请求 id）；
   - `gazette/{sn}/event`（发布）设备事件，与 BLE 事件 JSON 相同；
   - `gazette/{sn}/status`（发布，retain）`online` / `offline`（offline 由 LWT 自动发布）；
4. WiFi 连接成功后若已配置 MQTT 则自动启动；`mqtt_set` 时若已联网则立即生效；
5. MQTT 生效期间，5 分钟周期的 HTTP 自动轮询停用（`pull_now` 手动拉取仍可用，
   经 MQTT cmd 通道或蓝牙均可触发）；
6. broker 不可达时 esp-mqtt 自动重连，不阻塞 BLE 配网与 HTTP 回落。

### 3.11 预留（暂不实现，App 请勿依赖）

- `wifi_scan` — 扫描周围 AP 列表（e-paper 低功耗场景下收益低，暂缓）。
- `ota_begin` / `ota_data` / `ota_end` — 蓝牙 OTA 升级，另行文档约定。

## 4. 错误码

固定字符串枚举，只增不改：

| code | 说明 |
|---|---|
| `ERR_BLE_ONLY` | WiFi 配网类指令仅支持蓝牙（收到自 MQTT cmd 通道时回） |

| code | 含义 | 典型场景 |
|------|------|----------|
| `ERR_BAD_JSON`     | 请求不是合法 JSON | JSON 语法错误 |
| `ERR_UNKNOWN_CMD`  | 未知命令名 | 命令拼写错误 / 版本不匹配 |
| `ERR_MISSING_ARG`  | 缺少必填参数 | `wifi_set` 未带 `ssid` |
| `ERR_INVALID_ARG`  | 参数非法（过长/过短） | ssid > 32 字节 |
| `ERR_TOO_LONG`     | 消息超长被截断 | > 512 字节 |
| `ERR_NO_CRED`      | 尚未配置 ssid/pwd | 未 `wifi_set` 就 `wifi_connect` |
| `ERR_NVS`          | NVS 读写失败 | flash 异常 |
| `ERR_WIFI_TIMEOUT` | 连接超时 | 密码错误重试后仍未连上 |
| `ERR_WIFI_FAIL`    | 连接失败（密码错/AP 不存在） | 见 `msg` |
| `ERR_BUSY`         | 设备忙（如正在刷新 e-paper / 正在连接中） | 稍后重试 |
| `ERR_NO_SERVER`    | 未配置后端服务地址 | 未 `server_set` 就 `pull_now` |
| `ERR_NO_AUTH`      | 未配置设备密钥 | `server_set` 未带 `token` 就 `pull_now` |

## 5. 标准配网交互流程

```
 App                                设备(gazette)
  │  1. 扫描 BLE，按名称 "gazette"     │
  │     （可再过滤 NUS Service UUID）过滤    │
  │ ──────────────── 连接 ──────────────→  │
  │  2. 订阅 TX 特征 (6E400003) 的 Notify   │
  │  3. {"cmd":"info"}                  →  │
  │                                     ←  {"cmd":"info",...,"proto":1}
  │  4. {"cmd":"wifi_set","ssid":"...","pwd":"..."}  →
  │                                     ←  {"cmd":"wifi_set","status":"ok"}   (已存 NVS)
  │  5. {"cmd":"wifi_connect"}          →  │
  │                                     ←  {"cmd":"wifi_connect","status":"ok"}
  │                                     ←  {"status":"event","event":"wifi_connected","ip":"...","rssi":-60}
  │  6. 断开 BLE（设备自动恢复广播）          │
```

失败分支：第 5 步后若收到 `wifi_failed`，App 提示用户重输密码，回到第 4 步。

## 6. 用 nRF Connect 手工调试

1. Connect → 找到 `gazette`。
2. 展开 NUS 服务，向 **RX (6E400002)** 写入（选 Text 格式）：
   `{"cmd":"wifi_set","ssid":"MyWiFi","pwd":"12345678"}`
3. 点击 **TX (6E400003)** 的三个向下箭头订阅 Notify，即可看到响应与事件。

注意：nRF Connect 默认写入方式为 Write，与协议兼容；建议勾选带 `\n` 结尾无必要，可不加。

## 7. 固件侧实现说明

- 命令解析位于 `components/bt_config/src/bt_config.c`：注册在 `bt_register_on_receive()` 的回调中
  → 拷贝数据 → 按 `\n` 切行 → cJSON 解析 → 分发处理 → `bt_send_string()` 回复。
- 回调运行于 NimBLE host 任务上下文，**回调内不阻塞**：
  `wifi_connect` 投递到独立工作任务 `bt_cfg_work`（队列），先回 `ok` 再异步上报事件。
- `wifi_connected` / `wifi_failed` / `wifi_disconnected` 事件由工作任务 / 命令处理直接构造发送。
- BLE 与 WiFi 共存：ESP32-S3 默认开启软件共存（`CONFIG_ESP_COEX_ENABLED`），
  若后续遇连接不稳，优先增大 BLE 广播/连接间隔。
- 安全性：BLE 链路默认 "Just Works"（无配对 PIN），密码为明文经空口传输；
  低风险场景可接受，若需加强后续启用 LE Secure Connections 配对（另行升级协议，`proto` 升 2）。
