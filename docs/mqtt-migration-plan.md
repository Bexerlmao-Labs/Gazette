# Gazette 下位机数据获取迁移方案：HTTP 轮询 → MQTT

> 状态：**方案已实现，待烧录灰度**（2026-12-06）。
> 已落地：后端 `DeviceMqttService`（HiveMQ client，画面推送/事件接收）+ 固件
> `components/mqtt_service`（esp-mqtt）+ BLE `mqtt_set`/`mqtt_get` 命令；
> 未启用 MQTT 或未配置 broker 地址时自动回落 HTTP 轮询，行为与改造前完全一致。
> 固件为 `gazette/`（ESP32 + ESP-IDF，墨水屏，无 PSRAM），
> 现行为：HTTP 轮询 `GET {server}/api/device/display?sn=xx&key=xx&hash=旧哈希`，
> 服务端按 hash 判断内容是否变化，设备本地 48KB 响应缓冲内解析 + base64 原地解码刷屏；
> 事件经 BLE 上报（`bt_send_string`）；服务器地址与密钥由 BLE 配置写入 NVS（`srv_cfg`）。

## 1. 目标与非目标

目标：
- 内容更新从"设备轮询"变为"服务端推送"，降低无效请求与功耗（墨水屏设备可睡更久）
- 为后续传感器上报、双向指令等场景预留通道（MQTT 天然支持）
- 复用现有设备身份体系（sn/key），不引入第二套账号

非目标（本期不做）：
- OTA、固件升级走 MQTT
- 其他项目接入（仅保证 broker 独立、ACL 预留命名空间）

## 2. 基础设施（已就绪 / 待办）

| 接入点 | 地址 | 场景 |
|---|---|---|
| 局域网 | `mqtt://192.168.0.243:1883` | 设备在家 WiFi，直连 NAS |
| 公网 TCP+TLS | `mqtts://emqx.bexerlmao.cc:8883` | 设备外网（TLS 在 VPS stream 层终结）【待 DNS+证书】 |
| 公网 WebSocket | `wss://emqx.bexerlmao.cc/mqtt` | 443 标准端口的备用通道（esp-mqtt 原生支持 ws/wss） |

EMQX 部署与链路详见 `deploy/emqx/README.md`。

## 3. Topic 设计（命名空间 `gazette/`，其他项目用各自前缀隔离）

| Topic | 方向 | QoS | retain | Payload |
|---|---|---|---|---|
| `gazette/{sn}/page` | 服务端→设备 | 1 | **是** | 与现有 `/api/device/display` 响应体完全相同的 JSON（含 image base64、hash） |
| `gazette/{sn}/cmd` | 服务端→设备 | 1 | 否 | 指令 JSON（与 BLE 协议同名：`pull_now`/`server_set`/`mqtt_set`/`info`/`ping`） |
| `gazette/{sn}/resp` | 设备→服务端 | 1 | 否 | 指令响应 JSON（与 BLE 响应相同，含请求 id；后端按 id 配对等待） |
| `gazette/{sn}/event` | 设备→服务端 | 1 | 否 | 与现在 BLE 上报的事件 JSON 完全相同（v/status/event/code/msg/hash） |
| `gazette/{sn}/status` | 设备→服务端 | 1 | 是 | `online` / `offline`（offline 由 LWT 自动发布） |

**WiFi 配网类指令（wifi_set/wifi_connect/wifi_disconnect/wifi_reset/wifi_status）仅支持蓝牙**，
走 cmd 通道设备回 `ERR_BLE_ONLY`（配网发生在设备尚未联网阶段，只能蓝牙近场配置）；
其余指令全部可经 MQTT 下发，后端 HTTP 接口 `POST /api/device/{sn}/cmd` 供网页端调用。

设计要点：
- **payload 不发明新格式**：下行直接复用现有 JSON，固件解析逻辑零改动，后端"渲染→发布"与
  "渲染→HTTP 响应"共用同一段序列化代码
- **retain 替代轮询**：服务端发布页面时置 retain，设备上线即自动收到当前页面，无需先轮询；
  hash 比对逻辑保留（收到与 `s_last_hash` 相同则不刷屏），防 broker 重发旧消息导致重复刷新
- **LWT**：设备连接时设 will 到 status topic，掉线可感知；后端可据此标记设备离线
- **QoS1 + 48KB 消息**：EMQX 默认 max packet 1MB，无压力；固件端需注意缓冲（见 §6）

## 4. 认证与 ACL（正式迁移时启用）

推荐 **HTTP 认证器**（EMQX → gazette-backend 回调），权限数据源仍在数据库设备表，EMQX 无状态：

- 认证：`POST /api/device/mqtt/auth`，`{username: "<sn>", password: "<key>"}` → 后端校验
  sn/key（与现有 HTTP 接口同一套 key），返回 allow/deny
- ACL：`POST /api/device/mqtt/acl`，规则固定：
  - 允许订阅 `gazette/{sn}/page`、`gazette/{sn}/status`
  - 允许发布 `gazette/{sn}/event`、`gazette/{sn}/status`
  - 其余全部拒绝（设备之间完全隔离，防 sn 伪造后越权）
- 迁移期可先匿名跑通，灰度稳定后在 EMQX Dashboard 切换认证链、关闭 anonymous

## 5. 服务端改造（gazette-backend，Java）— ✅ 已实现

- 依赖：`com.hivemq:hivemq-mqtt-client:1.3.6`（纯客户端，不引 spring-integration 全家桶）
- 实现：`module/device/.../service/DeviceMqttService.java`（`app.mqtt.enabled=false` 时全部 no-op）
- 连接：NAS 宿主机 `192.168.0.243:1883`（docker-compose 环境变量 `MQTT_ENABLED/MQTT_HOST` 控制，
  见根目录 docker-compose.yml；容器内经宿主 LAN IP 直达 EMQX）
- 已实现行为：
  1. `DevicePageService`：渲染出口统一（HTTP /api/device/display 与 MQTT 推送共用，payload 完全一致）
  2. 场景保存（SceneController.save）→ 推送所有绑定该场景的设备
  3. 设备换绑场景（DeviceController.update bindScene）→ 立即推送
  4. `@Scheduled` 周期重渲染（`app.mqtt.refresh-interval-minutes`，默认 10 分钟，数据源变化驱动）
  5. 订阅 `gazette/+/event`（记日志 + 刷新在线状态/lastOnlineAt）与 `gazette/+/status`（online/offline → t_device.status）
  6. 连接建立（含断线重连）后重推所有在线设备画面（retain 兜底）
- **HTTP 接口完全不动**：`/api/device/display` 继续可用，双通道并行灰度

## 6. 固件改造（gazette/，ESP-IDF）— ✅ 已实现

- 新组件 `components/mqtt_service`（封装 esp-mqtt；IDF v6 起走 managed component
  `espressif/mqtt`，见组件内 `idf_component.yml`），无第三方手博依赖
- 页面处理复用：`page_client` 抽出 `page_client_apply(json, len)`（HTTP 与 MQTT 共用同一
  解析/base64 原地解码/刷屏路径）；48KB 响应缓冲思路不变，MQTT 大消息由 esp-mqtt
  分片投递后攒包（上限 56KB），完整后移交 bt_config 工作任务处理（与 HTTP 同栈、
  与蓝牙 FRAME 刷屏同队列串行化，避免 SPI 并发）
- BLE 配置扩展（`mqtt_set`/`mqtt_get`，协议见 `gazette/docs/bluetooth-communication-protocol.md` §3.10）：
  - `url` 支持 mqtt:// mqtts:// ws:// wss://，空串清除（回落 HTTP 轮询，**永不锁死**）
  - 用户名 = 设备 SN，密码 = server_set 的 token，无需另行配置
- 行为映射：
  - HTTP 5 分钟自动轮询 → MQTT 模式下停用（页面由 broker 推送 + retain）
  - `send_event` → BLE 保留，同时经 `page_client_set_event_sink` 转发 `gazette/{sn}/event`
  - clean session、keepalive 120s、LWT → `gazette/{sn}/status` offline（retain）、
    esp-mqtt 自动重连（重连后自动重订阅 + 上报 online）
  - WiFi 连接成功后自动启动 MQTT，并保留一次 HTTP 拉取作为引导（hash 去重防重复刷屏）
- 公网受限网络 → `mqtts://emqx.bexerlmao.cc:8883` 或备用 `wss://emqx.bexerlmao.cc/mqtt`

## 7. 迁移步骤与回滚

| 阶段 | 内容 | 回滚方式 |
|---|---|---|
| P0 基础设施 | EMQX + 反代（已完成；8883 TLS 待 DNS/证书） | 下线编排即可，无人依赖 |
| P1 服务端 | backend 接入 MQTT 发布/订阅，HTTP 不动 — **✅ 已实现** | compose 置 `MQTT_ENABLED=false` |
| P2 固件 | mqtt_service 组件 + BLE mqtt_set — **✅ 已实现，默认不配置即 HTTP** | 不下发 mqtt_set 配置即全员 HTTP |
| P3 灰度 | 少量设备 BLE 配 `mqtt_set`，观察事件上报/刷新成功率 | BLE 发空 url 清除即回落 HTTP |
| P4 全量 | 全部设备切 MQTT，观察 ≥2 周 | 同上 |
| P5 收尾 | 启用 EMQX 认证/ACL；HTTP 轮询接口进入弃用期（保留一个版本） | — |

监控信号：EMQX Dashboard 连接数/报文速率、`gazette/{sn}/event` 中的 ERR_* 事件率、
hash 相同导致的"零刷屏"占比（应接近 0，否则 retain/hash 逻辑有问题）。
