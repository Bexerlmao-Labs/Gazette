package cc.bexerlmao.gazette.module.device.controller;

import cc.bexerlmao.gazette.common.web.BizException;
import cc.bexerlmao.gazette.common.web.R;
import cc.bexerlmao.gazette.module.device.entity.AiKey;
import cc.bexerlmao.gazette.module.device.service.TokenUsageService;
import lombok.Data;
import lombok.RequiredArgsConstructor;
import org.springframework.web.bind.annotation.*;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * AI 用量数据源接口（前端编辑器用）：
 * GET    /api/token-usage/variables      变量注册表（编辑器展示可用 {变量}）
 * GET    /api/token-usage/keys           各平台凭据列表（每 Key 一行，分开存储）
 * POST   /api/token-usage/keys           新增/更新凭据（id=null 新增；否则只更新填写字段）
 * DELETE /api/token-usage/keys/{id}      删除凭据
 * GET    /api/token-usage/usage?provider 实时拉取数据集片段（联调/测试用）
 */
@RestController
@RequestMapping("/api/token-usage")
@RequiredArgsConstructor
public class TokenUsageController {

    private final TokenUsageService tokenUsageService;

    @Data
    public static class SaveKeyRequest {
        /** null=新增；否则更新该凭据（只更新填写的字段） */
        private Long id;
        private String provider;
        /** 备注名（如"主账号"） */
        private String label;
        /** api_key / platform_cookie / platform_password */
        private String authType;
        private String apiKey;
        private String account;
        private String password;
        private String cookie;
        /** 启停（更新时可只传此字段实现停用/启用） */
        private Boolean enabled;
    }

    @GetMapping("/variables")
    public R<List<TokenUsageService.VariableInfo>> variables() {
        return R.ok(TokenUsageService.VARIABLES);
    }

    /** 各平台凭据列表：[{id, label, authType, keyTail, enabled, configured}] */
    @GetMapping("/keys")
    public R<Map<String, Object>> keys() {
        Map<String, Object> out = new LinkedHashMap<>();
        for (String provider : TokenUsageService.PROVIDERS) {
            List<Map<String, Object>> list = new ArrayList<>();
            for (AiKey key : tokenUsageService.keys(provider)) {
                Map<String, Object> item = new LinkedHashMap<>();
                item.put("id", key.getId());
                item.put("label", key.getLabel());
                item.put("authType", key.getAuthType());
                item.put("keyTail", tokenUsageService.keyTail(key));
                item.put("enabled", Boolean.TRUE.equals(key.getEnabled()));
                item.put("hasAccount", key.getAccount() != null && !key.getAccount().isBlank());
                item.put("hasCookie", key.getCookieEnc() != null && !key.getCookieEnc().isBlank());
                list.add(item);
            }
            out.put(provider, Map.of("configured", tokenUsageService.isConfigured(provider), "keys", list));
        }
        return R.ok(out);
    }

    @PostMapping("/keys")
    public R<Map<String, Object>> saveKey(@RequestBody SaveKeyRequest req) {
        if (req.getId() == null) {
            if (req.getProvider() == null || !TokenUsageService.PROVIDERS.contains(req.getProvider())) {
                throw new BizException("不支持的数据源: " + req.getProvider());
            }
            if (req.getApiKey() == null && req.getAccount() == null
                    && req.getPassword() == null && req.getCookie() == null) {
                throw new BizException("没有要保存的配置");
            }
            if ("platform_password".equals(req.getAuthType())
                    && (req.getAccount() == null || req.getPassword() == null)) {
                throw new BizException("账号密码方式需要同时填写账号与密码");
            }
        } else if (req.getApiKey() == null && req.getAccount() == null && req.getPassword() == null
                && req.getCookie() == null && req.getLabel() == null && req.getEnabled() == null) {
            throw new BizException("没有要保存的配置");
        }
        Long id = tokenUsageService.saveKey(req.getId(), req.getProvider(), req.getLabel(),
                req.getAuthType(), req.getApiKey(), req.getAccount(), req.getPassword(),
                req.getCookie(), req.getEnabled());
        return R.ok(Map.of("id", id));
    }

    @DeleteMapping("/keys/{id}")
    public R<Void> deleteKey(@PathVariable Long id) {
        tokenUsageService.deleteKey(id);
        return R.ok();
    }

    @GetMapping("/usage")
    public R<Map<String, Object>> usage(@RequestParam String provider) {
        if (!TokenUsageService.PROVIDERS.contains(provider)) {
            throw new BizException("不支持的数据源: " + provider);
        }
        return R.ok(tokenUsageService.usage(provider));
    }
}
