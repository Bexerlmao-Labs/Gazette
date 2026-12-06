package cc.bexerlmao.gazette.module.device.controller;

import cc.bexerlmao.gazette.common.web.R;
import cc.bexerlmao.gazette.module.device.entity.Device;
import cc.bexerlmao.gazette.module.device.service.DevicePageService;
import cc.bexerlmao.gazette.module.device.service.DeviceService;
import lombok.RequiredArgsConstructor;
import lombok.extern.slf4j.Slf4j;
import org.springframework.web.bind.annotation.*;

import java.time.LocalDateTime;

/**
 * 固件拉取接口（设备端调用，不走登录鉴权）：
 * GET /api/device/display?sn=xx&key=xx&hash=旧哈希[&battery=95]
 * 哈希一致返回 changed=false；不一致返回新位图（Base64 编码，按场景位图定义方案转换后的字节）。
 * 页面渲染统一走 DevicePageService（与 MQTT 推送通道共用同一渲染出口）。
 */
@Slf4j
@RestController
@RequestMapping("/api/device")
@RequiredArgsConstructor
public class DeviceGatewayController {

    private final DeviceService deviceService;
    private final DevicePageService pageService;

    @GetMapping("/display")
    public R<DevicePageService.PagePayload> display(@RequestParam String sn,
                                                    @RequestParam String key,
                                                    @RequestParam(required = false) String hash,
                                                    @RequestParam(required = false) Integer battery) {
        Device device = deviceService.verify(sn, key);

        // 上报在线状态与电量
        device.setStatus(1);
        device.setLastOnlineAt(LocalDateTime.now());
        if (battery != null) {
            device.setBattery(Math.max(0, Math.min(100, battery)));
        }

        DevicePageService.PagePayload resp = pageService.render(device, hash);
        if (resp.isChanged()) {
            device.setCurrentHash(resp.getHash());
        }
        deviceService.saveDevice(device);
        return R.ok(resp);
    }
}
