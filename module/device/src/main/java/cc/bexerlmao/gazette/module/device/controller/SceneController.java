package cc.bexerlmao.gazette.module.device.controller;

import cc.bexerlmao.gazette.common.web.R;
import cc.bexerlmao.gazette.module.device.dto.SceneSaveRequest;
import cc.bexerlmao.gazette.module.device.entity.Scene;
import cc.bexerlmao.gazette.module.device.service.DeviceMqttService;
import cc.bexerlmao.gazette.module.device.service.SceneService;
import jakarta.validation.Valid;
import lombok.RequiredArgsConstructor;
import org.springframework.http.CacheControl;
import org.springframework.http.MediaType;
import org.springframework.http.ResponseEntity;
import org.springframework.web.bind.annotation.*;

import java.util.List;
import java.util.Map;

/** 场景管理接口 */
@RestController
@RequestMapping("/api/scene")
@RequiredArgsConstructor
public class SceneController {

    private final SceneService sceneService;
    private final DeviceMqttService mqttService;

    @GetMapping("/list")
    public R<List<Scene>> list() {
        return R.ok(sceneService.list());
    }

    @GetMapping("/{id}")
    public R<Scene> detail(@PathVariable Long id) {
        return R.ok(sceneService.get(id));
    }

    @PostMapping
    public R<Scene> save(@Valid @RequestBody SceneSaveRequest req) {
        Scene scene = sceneService.save(req);
        // 场景内容变化后推送所有绑定该场景的设备（未启用 MQTT 时为 no-op）
        mqttService.onSceneChanged(scene.getId());
        return R.ok(scene);
    }

    @DeleteMapping("/{id}")
    public R<Void> delete(@PathVariable Long id) {
        sceneService.delete(id);
        return R.ok();
    }

    /** 渲染预览：body 为变量数据集（可空）。即时渲染、不落库，响应禁止缓存 */
    @PostMapping(value = "/{id}/preview", consumes = MediaType.ALL_VALUE)
    public ResponseEntity<byte[]> preview(@PathVariable Long id,
                                          @RequestBody(required = false) Map<String, Object> data) {
        return ResponseEntity.ok()
                .contentType(MediaType.IMAGE_PNG)
                .cacheControl(CacheControl.noStore())
                .body(sceneService.preview(id, data));
    }
}
