package cc.bexerlmao.gazette.module.device.service;

import cc.bexerlmao.gazette.module.device.entity.Device;
import cc.bexerlmao.gazette.module.device.entity.Scene;
import cc.bexerlmao.gazette.module.device.render.SceneRenderService;
import lombok.Data;
import lombok.RequiredArgsConstructor;
import org.springframework.stereotype.Service;

import java.util.Base64;

/**
 * 设备页面渲染服务：HTTP 轮询（固件拉取）与 MQTT 推送共用同一渲染出口，
 * 保证两条通道下发的页面 JSON 完全一致。
 */
@Service
@RequiredArgsConstructor
public class DevicePageService {

    private final SceneService sceneService;
    private final SceneRenderService renderService;
    private final DeviceDataProvider dataProvider;

    /** R 包装的 data 部分，字段名与固件 page_client 的解析约定一致（只能加不能改） */
    @Data
    public static class PagePayload {
        private boolean changed;
        private String hash;
        private Integer width;
        private Integer height;
        private String format; // 位图定义方案标识，如 bpp2-msb
        private String image;  // Base64 编码的位图，排布由 format 描述
    }

    /**
     * 渲染设备当前场景。
     *
     * @param device    设备（currentSceneId 指向当前场景）
     * @param knownHash 设备端已持有的哈希：HTTP 路径 = 请求参数 hash；
     *                  MQTT 路径 = 设备表 current_hash（上次推送的哈希）。
     *                  渲染哈希与其一致时 changed=false 且不携带位图。
     */
    public PagePayload render(Device device, String knownHash) {
        PagePayload resp = new PagePayload();
        Scene scene = device.getCurrentSceneId() == null
                ? null : sceneService.safeGet(device.getCurrentSceneId());
        if (scene == null) {
            resp.setChanged(false);
            resp.setHash(null);
            return resp;
        }

        SceneRenderService.Rendered rendered = renderService.render(
                scene, dataProvider.provide(device));
        resp.setHash(rendered.hash());
        if (rendered.hash().equals(knownHash)) {
            resp.setChanged(false);
            return resp;
        }

        resp.setChanged(true);
        resp.setWidth(rendered.width());
        resp.setHeight(rendered.height());
        resp.setFormat(rendered.format());
        resp.setImage(Base64.getEncoder().encodeToString(rendered.bitmap()));
        return resp;
    }
}
