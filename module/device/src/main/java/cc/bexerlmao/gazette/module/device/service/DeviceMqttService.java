package cc.bexerlmao.gazette.module.device.service;

import cc.bexerlmao.gazette.common.web.R;
import cc.bexerlmao.gazette.module.device.entity.Device;
import cc.bexerlmao.gazette.module.device.mapper.DeviceMapper;
import com.baomidou.mybatisplus.core.conditions.query.LambdaQueryWrapper;
import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import com.hivemq.client.mqtt.mqtt3.Mqtt3AsyncClient;
import com.hivemq.client.mqtt.mqtt3.message.publish.Mqtt3Publish;
import com.hivemq.client.mqtt.MqttClient;
import com.hivemq.client.mqtt.datatypes.MqttQos;
import jakarta.annotation.PostConstruct;
import jakarta.annotation.PreDestroy;
import lombok.RequiredArgsConstructor;
import lombok.extern.slf4j.Slf4j;
import org.springframework.scheduling.annotation.Scheduled;
import org.springframework.stereotype.Service;

import java.nio.charset.StandardCharsets;
import java.time.LocalDateTime;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

/**
 * 设备 MQTT 网关：画面推送（gazette/{sn}/page，retain）与事件/状态接收（event/status）。
 * 对接 NAS 上的 EMQX；未启用（app.mqtt.enabled=false）时全部方法为 no-op，
 * 设备仍走 HTTP 轮询。Topic 与消息格式约定见 docs/mqtt-migration-plan.md。
 */
@Slf4j
@Service
@RequiredArgsConstructor
public class DeviceMqttService {

    private final GazetteMqttProperties props;
    private final DevicePageService pageService;
    private final DeviceMapper deviceMapper;
    private final ObjectMapper objectMapper;

    private Mqtt3AsyncClient client;
    /** MQTT 指令请求-响应配对：cmdId → future（resp topic 回包完成） */
    private final ConcurrentHashMap<Integer, CompletableFuture<JsonNode>> pendingCmds =
            new ConcurrentHashMap<>();
    private final java.util.concurrent.atomic.AtomicInteger cmdSeq =
            new java.util.concurrent.atomic.AtomicInteger(0);
    /** 首次连接失败时的定时重试（自动重连只覆盖"连上后断开"的场景） */
    private final ScheduledExecutorService retryExecutor =
            Executors.newSingleThreadScheduledExecutor(r -> {
                Thread t = new Thread(r, "mqtt-reconnect");
                t.setDaemon(true);
                return t;
            });
    private volatile boolean connected = false;

    /* ============================ 生命周期 ============================ */

    @PostConstruct
    public void start() {
        if (!props.isEnabled()) {
            log.info("[mqtt] 未启用（app.mqtt.enabled=false），设备画面仅 HTTP 轮询");
            return;
        }
        connect();
    }

    @PreDestroy
    public void stop() {
        retryExecutor.shutdownNow();
        connected = false;
        pendingCmds.forEach((id, f) -> f.cancel(false));
        pendingCmds.clear();
        if (client != null) {
            try {
                client.disconnect().get(5, TimeUnit.SECONDS);
            } catch (Exception e) {
                log.warn("[mqtt] 断开异常: {}", e.getMessage());
            }
        }
    }

    private void connect() {
        try {
            client = MqttClient.builder()
                    .useMqttVersion3()
                    .identifier(props.getClientId())
                    .serverHost(props.getHost())
                    .serverPort(props.getPort())
                    .automaticReconnectWithDefaultConfig()
                    .buildAsync();
        } catch (Exception e) {
            log.error("[mqtt] 客户端构建失败: {}", e.getMessage());
            return;
        }
        client.connect().whenComplete((connAck, throwable) -> {
            if (throwable != null) {
                log.warn("[mqtt] 连接 {}:{} 失败（{}），30s 后重试",
                        props.getHost(), props.getPort(), throwable.getMessage());
                retryExecutor.schedule(this::reconnect, 30, TimeUnit.SECONDS);
                return;
            }
            log.info("[mqtt] 已连接 {}:{}", props.getHost(), props.getPort());
            connected = true;
            subscribe();
            // 连接建立（含断线重连）后把所有在线设备的当前画面重推一遍（retain 兜底离线期间的更新）
            publishAllOnline();
        });
    }

    private void reconnect() {
        try {
            client.disconnect().get(5, TimeUnit.SECONDS);
        } catch (Exception ignored) {
        }
        connect();
    }

    /* ============================ 接收：事件 / 状态 ============================ */

    private void subscribe() {
        client.subscribeWith()
                .topicFilter(props.getTopicPrefix() + "/+/event")
                .qos(MqttQos.AT_LEAST_ONCE)
                .callback(this::onEventMessage)
                .send();
        client.subscribeWith()
                .topicFilter(props.getTopicPrefix() + "/+/status")
                .qos(MqttQos.AT_LEAST_ONCE)
                .callback(this::onStatusMessage)
                .send();
        client.subscribeWith()
                .topicFilter(props.getTopicPrefix() + "/+/resp")
                .qos(MqttQos.AT_LEAST_ONCE)
                .callback(this::onRespMessage)
                .send();
    }

    /** gazette/{sn}/resp：固件对 gazette/{sn}/cmd 指令的响应，按 id 配对完成 pending future */
    private void onRespMessage(Mqtt3Publish publish) {
        try {
            JsonNode node = objectMapper.readTree(publish.getPayloadAsBytes());
            int id = node.path("id").asInt(0);
            CompletableFuture<JsonNode> waiter = id > 0 ? pendingCmds.remove(id) : null;
            if (waiter != null) {
                waiter.complete(node);
            } else {
                log.info("[mqtt] 设备响应(无等待方) id={} payload={}", id,
                        new String(publish.getPayloadAsBytes(), StandardCharsets.UTF_8));
            }
        } catch (Exception e) {
            log.warn("[mqtt] 响应解析失败: {}", e.getMessage());
        }
    }

    /** gazette/{sn}/event：固件页面事件（page_updated / pull_failed 等），JSON 与 BLE 上报一致 */
    private void onEventMessage(Mqtt3Publish publish) {
        String sn = extractSn(publish.getTopic().toString());
        if (sn == null) {
            return;
        }
        try {
            JsonNode node = objectMapper.readTree(publish.getPayloadAsBytes());
            log.info("[mqtt] 设备事件 sn={} event={} code={} msg={} hash={}",
                    sn,
                    textOrNull(node, "event"),
                    textOrNull(node, "code"),
                    textOrNull(node, "msg"),
                    textOrNull(node, "hash"));
            touchOnline(sn);
        } catch (Exception e) {
            log.warn("[mqtt] 事件解析失败 sn={}: {}", sn, e.getMessage());
        }
    }

    /** gazette/{sn}/status：在线状态（online / offline，offline 由固件 LWT 自动发布） */
    private void onStatusMessage(Mqtt3Publish publish) {
        String sn = extractSn(publish.getTopic().toString());
        if (sn == null) {
            return;
        }
        String payload = new String(publish.getPayloadAsBytes(), StandardCharsets.UTF_8);
        Device device = deviceMapper.selectOne(new LambdaQueryWrapper<Device>()
                .eq(Device::getDeviceSn, sn));
        if (device == null) {
            log.warn("[mqtt] 状态上报但设备不存在 sn={} status={}", sn, payload);
            return;
        }
        if ("online".equals(payload)) {
            device.setStatus(1);
            device.setLastOnlineAt(LocalDateTime.now());
        } else if ("offline".equals(payload)) {
            device.setStatus(0);
        } else {
            log.warn("[mqtt] 未知状态 payload={} sn={}", payload, sn);
            return;
        }
        device.setUpdatedAt(LocalDateTime.now());
        deviceMapper.updateById(device);
        log.info("[mqtt] 设备状态 sn={} status={}", sn, payload);
    }

    /** 事件上报视为存活：刷新在线状态与最近在线时间 */
    private void touchOnline(String sn) {
        Device device = deviceMapper.selectOne(new LambdaQueryWrapper<Device>()
                .eq(Device::getDeviceSn, sn));
        if (device == null) {
            return;
        }
        device.setStatus(1);
        device.setLastOnlineAt(LocalDateTime.now());
        device.setUpdatedAt(LocalDateTime.now());
        deviceMapper.updateById(device);
    }

    /* ============================ 发送：指令下发 ============================ */

    /**
     * 向设备下发指令并等待响应（gazette/{sn}/cmd → gazette/{sn}/resp 请求-响应）。
     * 仅 WiFi 配网类指令必须走 BLE，其余（server_set/mqtt_set/pull_now/info 等）都可走本通道。
     *
     * @param sn       设备序列号
     * @param cmd      指令名（与 BLE 协议同名，如 pull_now / server_set / mqtt_set）
     * @param params   指令参数（可为 null）
     * @param timeoutMs 等待设备响应超时
     * @return 设备响应 JSON（status: ok/err）；超时抛异常
     */
    public JsonNode sendCommand(String sn, String cmd, Map<String, Object> params, long timeoutMs)
            throws Exception {
        if (!active()) {
            throw new IllegalStateException("MQTT 未启用或未连接");
        }
        int id = cmdSeq.updateAndGet(v -> (v % 65535) + 1);
        CompletableFuture<JsonNode> waiter = new CompletableFuture<>();
        pendingCmds.put(id, waiter);
        try {
            ObjectNode body = objectMapper.createObjectNode();
            body.put("v", 1);
            body.put("id", id);
            body.put("cmd", cmd);
            if (params != null) {
                params.forEach((k, val) -> body.set(k, objectMapper.valueToTree(val)));
            }
            String topic = props.getTopicPrefix() + "/" + sn + "/cmd";
            byte[] payload = objectMapper.writeValueAsBytes(body);
            client.publishWith()
                    .topic(topic)
                    .payload(payload)
                    .qos(MqttQos.AT_LEAST_ONCE)
                    .send();
            log.info("[mqtt] 指令下发 sn={} id={} cmd={} bytes={}", sn, id, cmd, payload.length);
            return waiter.get(timeoutMs, TimeUnit.MILLISECONDS);
        } finally {
            pendingCmds.remove(id);
        }
    }

    /* ============================ 发送：画面推送 ============================ */

    /**
     * 渲染并推送单台设备画面（hash 未变化时不推）。
     * 由场景/设备变更钩子与周期任务调用；HTTP 轮询通道不受影响。
     */
    public void publishDevicePage(Device device) {
        if (!active() || device.getDeviceSn() == null || device.getCurrentSceneId() == null) {
            return;
        }
        try {
            DevicePageService.PagePayload payload = pageService.render(device, device.getCurrentHash());
            if (!payload.isChanged()) {
                return;
            }
            String json = objectMapper.writeValueAsString(R.ok(payload));
            String topic = props.getTopicPrefix() + "/" + device.getDeviceSn() + "/page";
            client.publishWith()
                    .topic(topic)
                    .payload(json.getBytes(StandardCharsets.UTF_8))
                    .qos(MqttQos.AT_LEAST_ONCE)
                    .retain(true)
                    .send()
                    .whenComplete((pub, throwable) -> {
                        if (throwable != null) {
                            log.error("[mqtt] 推送失败 sn={} topic={}: {}",
                                    device.getDeviceSn(), topic, throwable.getMessage());
                        }
                    });
            device.setCurrentHash(payload.getHash());
            device.setUpdatedAt(LocalDateTime.now());
            deviceMapper.updateById(device);
            log.info("[mqtt] 已推送画面 sn={} hash={} bytes={}",
                    device.getDeviceSn(), payload.getHash(), json.length());
        } catch (Exception e) {
            log.error("[mqtt] 推送异常 sn={}: {}", device.getDeviceSn(), e.getMessage(), e);
        }
    }

    /** 场景保存后推送所有绑定该场景的设备（SceneController 钩子） */
    public void onSceneChanged(Long sceneId) {
        if (!active() || sceneId == null) {
            return;
        }
        List<Device> devices = deviceMapper.selectList(new LambdaQueryWrapper<Device>()
                .eq(Device::getCurrentSceneId, sceneId));
        devices.forEach(this::publishDevicePage);
    }

    /** 重推所有在线设备画面（连接建立时调用，保留消息兜底离线期间的更新） */
    private void publishAllOnline() {
        List<Device> devices = deviceMapper.selectList(new LambdaQueryWrapper<Device>()
                .isNotNull(Device::getCurrentSceneId)
                .eq(Device::getStatus, 1));
        log.info("[mqtt] 重推在线设备画面，共 {} 台", devices.size());
        devices.forEach(this::publishDevicePage);
    }

    /** 周期重渲染：数据源（天气/Token 用量等）变化驱动推送 */
    @Scheduled(fixedDelayString = "#{${app.mqtt.refresh-interval-minutes:10} * 60000}")
    public void scheduledRefresh() {
        if (!active()) {
            return;
        }
        publishAllOnline();
    }

    /* ============================ 辅助 ============================ */

    private boolean active() {
        return props.isEnabled() && connected && client != null;
    }

    /** gazette/{sn}/xxx → sn；不匹配返回 null */
    private String extractSn(String topic) {
        String prefix = props.getTopicPrefix() + "/";
        String suffix = null;
        for (String leaf : new String[]{"/page", "/event", "/status"}) {
            if (topic.startsWith(prefix) && topic.endsWith(leaf)) {
                suffix = leaf;
                break;
            }
        }
        if (suffix == null) {
            return null;
        }
        String sn = topic.substring(prefix.length(), topic.length() - suffix.length());
        return sn.isEmpty() || sn.contains("/") ? null : sn;
    }

    private String textOrNull(JsonNode node, String field) {
        JsonNode n = node.get(field);
        return n == null || n.isNull() ? null : n.asText();
    }
}
