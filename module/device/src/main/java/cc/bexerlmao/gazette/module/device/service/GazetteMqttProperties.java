package cc.bexerlmao.gazette.module.device.service;

import lombok.Data;
import org.springframework.boot.context.properties.ConfigurationProperties;

/**
 * MQTT 网关配置（app.mqtt.*，对接 NAS 上的 EMQX，见 docs/mqtt-migration-plan.md）。
 */
@Data
@ConfigurationProperties(prefix = "app.mqtt")
public class GazetteMqttProperties {

    /** 是否启用 MQTT 推送；未启用时本服务为 no-op，设备走 HTTP 轮询不受影响 */
    private boolean enabled = false;

    /** broker 地址：容器内经宿主机 LAN IP 访问 NAS 上的 EMQX（1883 绑定在宿主机 IP） */
    private String host = "127.0.0.1";

    private int port = 1883;

    private String clientId = "gazette-backend";

    /** Topic 前缀，与固件 mqtt_service 的约定一致（gazette/{sn}/page|event|status） */
    private String topicPrefix = "gazette";

    /** 周期重渲染间隔（分钟）：数据源（天气/Token 用量等）变化后重渲染并推送 */
    private int refreshIntervalMinutes = 10;
}
