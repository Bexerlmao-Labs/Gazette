package cc.bexerlmao.gazette.module.device.controller;

import cc.bexerlmao.gazette.common.web.BizException;
import cc.bexerlmao.gazette.common.web.R;
import cc.bexerlmao.gazette.module.device.dto.DeviceCreateRequest;
import cc.bexerlmao.gazette.module.device.dto.DeviceRegisterRequest;
import cc.bexerlmao.gazette.module.device.dto.DeviceUpdateRequest;
import cc.bexerlmao.gazette.module.device.entity.Device;
import cc.bexerlmao.gazette.module.device.mapper.DeviceMapper;
import cc.bexerlmao.gazette.module.device.service.DeviceMqttService;
import cc.bexerlmao.gazette.module.device.service.DeviceService;
import com.baomidou.mybatisplus.core.conditions.query.LambdaQueryWrapper;
import com.fasterxml.jackson.databind.JsonNode;
import jakarta.validation.Valid;
import lombok.Data;
import lombok.RequiredArgsConstructor;
import org.springframework.web.bind.annotation.*;

import java.util.List;
import java.util.Map;

/** 设备管理接口 */
@RestController
@RequestMapping("/api/device")
@RequiredArgsConstructor
public class DeviceController {

    private final DeviceService deviceService;
    private final DeviceMqttService mqttService;
    private final DeviceMapper deviceMapper;

    @GetMapping("/list")
    public R<List<Device>> list() {
        return R.ok(deviceService.list());
    }

    @PostMapping
    public R<Device> create(@Valid @RequestBody DeviceCreateRequest req) {
        return R.ok(deviceService.create(req));
    }

    /** 蓝牙连接后自动注册（网页端调用）：SN 已存在时返回 409，前端提示只能离线模式 */
    @PostMapping("/register")
    public R<Device> register(@Valid @RequestBody DeviceRegisterRequest req) {
        return R.ok(deviceService.register(req));
    }

    @PutMapping("/{id}")
    public R<Device> update(@PathVariable Long id, @Valid @RequestBody DeviceUpdateRequest req) {
        Device device = deviceService.update(id, req);
        // 场景绑定变化后立即走 MQTT 推送新画面（未启用 MQTT 时为 no-op，设备仍靠轮询拉取）
        if (Boolean.TRUE.equals(req.getBindScene())) {
            mqttService.publishDevicePage(device);
        }
        return R.ok(device);
    }

    @DeleteMapping("/{id}")
    public R<Void> delete(@PathVariable Long id) {
        deviceService.delete(id);
        return R.ok();
    }

    /** MQTT 指令下发请求体 */
    @Data
    public static class DeviceCommandRequest {
        /** 指令名（与 BLE 协议同名：pull_now / server_set / mqtt_set / info / ping） */
        private String cmd;
        /** 指令参数 */
        private Map<String, Object> params;
        /** 等待设备响应超时（ms），缺省 8000；WiFi 配网类指令仅支持 BLE */
        private Long timeoutMs;
    }

    /**
     * MQTT 指令下发（网页端调用）：gazette/{sn}/cmd → 设备 → gazette/{sn}/resp。
     * WiFi 配网类指令（wifi_set/wifi_connect/...）仅支持蓝牙，走此接口会被设备拒绝（ERR_BLE_ONLY）。
     */
    @PostMapping("/{sn}/cmd")
    public R<JsonNode> command(@PathVariable String sn,
                               @Valid @RequestBody DeviceCommandRequest req) {
        Device device = deviceMapper.selectOne(new LambdaQueryWrapper<Device>()
                .eq(Device::getDeviceSn, sn));
        if (device == null) {
            throw new BizException(404, "设备不存在");
        }
        if (req.getCmd() == null || req.getCmd().isBlank()) {
            throw new BizException(400, "cmd 不能为空");
        }
        long timeout = req.getTimeoutMs() == null || req.getTimeoutMs() <= 0
                ? 8000 : Math.min(req.getTimeoutMs(), 60000);
        try {
            JsonNode resp = mqttService.sendCommand(sn, req.getCmd(), req.getParams(), timeout);
            return R.ok(resp);
        } catch (java.util.concurrent.TimeoutException e) {
            throw new BizException(504, "设备响应超时（设备可能离线或未接入 MQTT）");
        } catch (IllegalStateException e) {
            throw new BizException(503, e.getMessage());
        } catch (Exception e) {
            throw new BizException(502, "指令下发失败: " + e.getMessage());
        }
    }
}
