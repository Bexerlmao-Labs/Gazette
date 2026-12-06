# EMQX 部署与运维（NAS）

MQTT Broker，独立编排（基础设施级，与 postgres 同级，不随 gazette CI 发布重启）。

## 位置与组成

| 位置 | 文件/目录 | 说明 |
|---|---|---|
| NAS | `/vol1/1000/application/emqx/` | docker-compose.yml + .env + data/ + log/ |
| NAS | `/vol1/1000/application/nginx/conf/emqx.conf` | Dashboard / MQTT-WS 反代（host 网络 nginx） |
| 仓库 | `deploy/emqx/docker-compose.yml` | 编排源文件（部署时 scp 到 NAS 同名路径） |
| 仓库 | `deploy/nginx/emqx.conf` | NAS nginx 反代源文件 |
| 仓库 | `deploy/nginx/tencent-cloud/emqx.bexerlmao.cc.conf` | VPS 反代（80 占位版，已部署） |
| 仓库 | `deploy/nginx/tencent-cloud/emqx.bexerlmao.cc.ssl.conf` | VPS 反代（443 完整版，证书签发后替换） |
| 仓库 | `deploy/nginx/tencent-cloud/tcp/emqx-mqtt.conf` | VPS stream 层 8883 → 1883 |

## 端口约定（全部本机绑定，缩小暴露面）

| 端口 | 绑定 | 用途 |
|---|---|---|
| 1883 | `192.168.0.243` | 局域网下位机 / NAS 本机进程（本机测试用 192.168.0.243，**127.0.0.1 未绑定**） |
| 1883 | `10.8.0.2` | WireGuard → 腾讯云 stream 反代（公网 mqtts 8883） |
| 8083 | `127.0.0.1` | MQTT over WS，nas-nginx 反代 `/mqtt` |
| 18083 | `127.0.0.1` | Dashboard，nas-nginx 反代 `/` |
| 8883/8084 | 不开启 | TLS 统一由腾讯云 nginx 终结，本机只听明文 |

## 访问入口

- Dashboard：https://emqx.bexerlmao.cc（证书就绪前走 http，经 VPS/WG 链路）
  登录 `admin`，密码在 NAS `/vol1/1000/application/emqx/.env`（`DASHBOARD_PASSWORD`）
- 局域网设备：`mqtt://192.168.0.243:1883`
- 公网设备：`mqtts://emqx.bexerlmao.cc:8883`（TLS 在 VPS 终结）或备用
  `wss://emqx.bexerlmao.cc/mqtt`（MQTT over WebSocket，443 标准端口）

## 链路

```
公网设备 ──8883/TLS──▶ VPS nginx(stream) ──WG 10.8.0.2:1883──▶ EMQX
公网设备 ──443/WSS───▶ VPS nginx(443) ──▶ NAS nginx(:80 /mqtt) ──▶ EMQX:8083
局域网设备 ──1883────────────────────────────────────────────▶ EMQX
浏览器 ────443────────▶ VPS nginx(443) ──▶ NAS nginx(:80 /) ────▶ Dashboard:18083
```

## 部署 / 更新

```bash
scp deploy/emqx/docker-compose.yml nas:/vol1/1000/application/emqx/
ssh nas "cd /vol1/1000/application/emqx && docker compose up -d"
```

冒烟测试（一次性容器，不污染环境）：

```bash
ssh nas "docker run --rm --network host docker.m.daocloud.io/eclipse-mosquitto:2 \
  mosquitto_pub -h 192.168.0.243 -p 1883 -t smoke/test -m hello -r && \
  docker run --rm --network host docker.m.daocloud.io/eclipse-mosquitto:2 \
  mosquitto_sub -h 192.168.0.243 -p 1883 -t smoke/test -C 1 -W 5"
```

## TODO（公网 TLS 通道启用，等 DNS 记录生效）

1. DNSPod 添加 A 记录：`emqx.bexerlmao.cc → 43.139.156.228`
2. VPS 签发证书（webroot 复用 xcto 目录，well-known lua 会从 document_root 读取）：

   ```bash
   # VPS 上（acme.sh 未装时先安装）
   curl https://get.acme.sh | sh -s email=<你的邮箱>
   ~/.acme.sh/acme.sh --issue -d emqx.bexerlmao.cc --webroot /www/wwwroot/xcto.bexerlmao.cc --server letsencrypt
   ~/.acme.sh/acme.sh --install-cert -d emqx.bexerlmao.cc \
     --fullchain-file /www/server/panel/vhost/cert/emqx.bexerlmao.cc/fullchain.pem \
     --key-file /www/server/panel/vhost/cert/emqx.bexerlmao.cc/privkey.pem \
     --reloadcmd "nginx -s reload"
   ```
3. 替换 vhost 为 443 完整版，并部署 stream 配置、放行腾讯云安全组 TCP 8883：

   ```bash
   scp deploy/nginx/tencent-cloud/emqx.bexerlmao.cc.ssl.conf \
     tencent-cloud:/www/server/panel/vhost/nginx/emqx.bexerlmao.cc.conf
   scp deploy/nginx/tencent-cloud/tcp/emqx-mqtt.conf \
     tencent-cloud:/www/server/panel/vhost/nginx/tcp/emqx-mqtt.conf
   ssh tencent-cloud "nginx -t && nginx -s reload"
   ```

## 后续事项

- gazette-backend 已接入 MQTT（`DeviceMqttService`），compose 环境变量 `MQTT_ENABLED=true`
  （默认 true）经宿主机 `192.168.0.243:1883` 连接；下次 CI 部署后生效
- 设备接入灰度期允许匿名；正式迁移时在 Dashboard 启用认证（内建数据库或 HTTP 认证器回调
  gazette-backend）并关闭 anonymous，方案见 `docs/mqtt-migration-plan.md`
