package cc.bexerlmao.gazette.module.device.service;

import cn.hutool.http.HttpRequest;
import cn.hutool.http.HttpResponse;
import cn.hutool.json.JSONArray;
import cn.hutool.json.JSONObject;
import cn.hutool.json.JSONUtil;
import cc.bexerlmao.gazette.module.device.entity.AiKey;
import cc.bexerlmao.gazette.module.device.mapper.AiKeyMapper;
import com.baomidou.mybatisplus.core.conditions.query.LambdaQueryWrapper;
import lombok.RequiredArgsConstructor;
import lombok.extern.slf4j.Slf4j;
import org.springframework.beans.factory.annotation.Value;
import org.springframework.stereotype.Service;

import java.time.LocalDate;
import java.time.LocalDateTime;
import java.time.YearMonth;
import java.time.format.DateTimeFormatter;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentHashMap;

/**
 * AI 用量数据源（GLM 智谱开放平台 / DeepSeek），见 docs/dynamic-content-design.md §4.1。
 *
 * GLM 与 DeepSeek 【完全分开】两个命名空间（glm.* / deepseek.*），
 * 不再提供融合 ai.*：两家各自出总览文本、折线图与饼图，互不掺和。
 *
 * 用量数据一律【不落库】：渲染时实时向平台拉取，仅 60s 内存缓存防频控。
 *
 * 饼图口径 = 【平台侧各 API Key 的用量分布】（一个账号下多个 Key 各自的消耗，
 * 与本系统注册了几个 Key 无关）：优先解析平台按 Key 拆分的接口响应，
 * 平台未提供按 Key 数据时变量缺失，饼图显示"无数据"。
 *
 * 凭证存 t_ai_key（每 Key/凭据一行，可多 Key、可启停）。
 *
 * DeepSeek 用量来源（按 auth_type）：
 *   api_key           仅余额（官方无用量汇总接口，已实测 /dashboard/billing/usage 等均 404）
 *   platform_cookie   平台登录态 Cookie（推荐）：用户浏览器登录 platform.deepseek.com/usage
 *                     后复制 Cookie 粘贴，AES 加密存储，不碰账号密码
 *   platform_password 账号密码：⚠️ 加密存储在服务端数据库，自动登录可能被 WAF/验证码拦截
 *
 * 变量一览（点分路径，供 DSL {变量} 占位）见 VARIABLES。
 * 空缺处理：月度序列固定近 12 个月档位，未使用月份填 0，month_labels 标注月份。
 */
@Slf4j
@Service
@RequiredArgsConstructor
public class TokenUsageService {

    public record VariableInfo(String name, String desc, String type) {}

    /** 变量注册表：前端编辑器据此展示可用变量 */
    public static final List<VariableInfo> VARIABLES = List.of(
            /* ---- GLM ---- */
            new VariableInfo("glm.usage.total_tokens", "GLM 近 7 天累计 token 用量", "scalar"),
            new VariableInfo("glm.usage.requests", "GLM 近 7 天调用次数", "scalar"),
            new VariableInfo("glm.usage.seq", "GLM 近 7 天每日用量序列", "series"),
            new VariableInfo("glm.usage.seq_labels", "GLM 近 7 天日期标签", "labels"),
            new VariableInfo("glm.usage.month_seq", "GLM 近 12 个月用量（空缺月=0）", "series"),
            new VariableInfo("glm.usage.month_labels", "GLM 近 12 个月月份标签", "labels"),
            new VariableInfo("glm.keys.pie_seq", "GLM 平台各 API Key 用量构成（饼图）", "series"),
            new VariableInfo("glm.keys.labels", "GLM 各 Key 标签（平台返回的 Key 标识）", "labels"),
            /* ---- DeepSeek ---- */
            new VariableInfo("deepseek.balance.total", "DeepSeek 账户总余额（元）", "scalar"),
            new VariableInfo("deepseek.balance.granted", "DeepSeek 赠送余额（元）", "scalar"),
            new VariableInfo("deepseek.balance.topped_up", "DeepSeek 充值余额（元）", "scalar"),
            new VariableInfo("deepseek.balance.pie_seq", "DeepSeek 余额构成 [赠送, 充值]（饼图）", "series"),
            new VariableInfo("deepseek.usage.total_tokens", "DeepSeek 累计 token（平台登录态实时查询）", "scalar"),
            new VariableInfo("deepseek.usage.month_seq", "DeepSeek 近 12 个月用量（空缺月=0）", "series"),
            new VariableInfo("deepseek.usage.month_labels", "DeepSeek 月份标签", "labels"),
            new VariableInfo("deepseek.keys.pie_seq", "DeepSeek 平台各 API Key 用量构成（饼图）", "series"),
            new VariableInfo("deepseek.keys.labels", "DeepSeek 各 Key 标签（平台返回的 Key 标识）", "labels")
    );

    public static final List<String> PROVIDERS = List.of("glm", "deepseek");

    private static final String BROWSER_UA =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

    private final AiKeyMapper aiKeyMapper;

    @Value("${gazette.token-usage.glm.url:https://open.bigmodel.cn/api/paas/v4/dashboard/billing/usage}")
    private String glmUrl;

    /** GLM 平台按 API Key 拆分的用量接口（平台若调整路径可用此配置覆盖） */
    @Value("${gazette.token-usage.glm.keys-url:https://open.bigmodel.cn/api/paas/v4/dashboard/billing/usage/keys}")
    private String glmKeysUrl;

    @Value("${gazette.token-usage.deepseek.url:https://api.deepseek.com/user/balance}")
    private String deepseekUrl;

    /** DeepSeek 平台用量接口：浏览器 F12 看 /usage 页面的 XHR 后可覆盖 */
    @Value("${gazette.token-usage.deepseek.platform-url:https://platform.deepseek.com/api/v0/users/current/usage}")
    private String dsPlatformUsageUrl;

    /** DeepSeek 平台登录接口（账号密码方式，尽力而为） */
    @Value("${gazette.token-usage.deepseek.platform-login-url:https://platform.deepseek.com/auth-api/v1/users/login}")
    private String dsPlatformLoginUrl;

    /** 敏感字段加密密钥（生产必须更换） */
    @Value("${gazette.security.secret:" + DataSourceCrypto.DEFAULT_SECRET + "}")
    private String cryptoSecret;

    /** 内存缓存：防止设备高频轮询打爆上游；仅内存，重启失效，非持久化 */
    private static final long CACHE_TTL_MS = 60_000L;

    private final Map<String, Cached> cache = new ConcurrentHashMap<>();

    private record Cached(long at, Map<String, Object> data) {}

    /* ============================================================ 公共入口 */

    /** 返回数据集片段 {"glm"/"deepseek": {...}}；未配置/失败返回空 Map（元素按缺失跳过） */
    public Map<String, Object> usage(String provider) {
        Cached c = cache.get(provider);
        if (c != null && System.currentTimeMillis() - c.at < CACHE_TTL_MS) {
            return c.data();
        }
        try {
            Map<String, Object> data = switch (provider) {
                case "glm" -> Map.of("glm", glmDataset());
                case "deepseek" -> Map.of("deepseek", deepseekDataset());
                default -> Map.of();
            };
            if (!data.isEmpty()) {
                cache.put(provider, new Cached(System.currentTimeMillis(), data));
            }
            return data;
        } catch (Exception e) {
            log.warn("token usage fetch failed: provider={} {}", provider, e.getMessage());
            return Map.of();
        }
    }

    /* ============================================================ Key 管理（每 Key 一行，分开存储） */

    /** 某平台全部凭据（含停用），按 id 升序 */
    public List<AiKey> keys(String provider) {
        return aiKeyMapper.selectList(new LambdaQueryWrapper<AiKey>()
                .eq(AiKey::getProvider, provider)
                .orderByAsc(AiKey::getId));
    }

    /** 某平台启用的凭据 */
    public List<AiKey> enabledKeys(String provider) {
        return aiKeyMapper.selectList(new LambdaQueryWrapper<AiKey>()
                .eq(AiKey::getProvider, provider)
                .eq(AiKey::getEnabled, true)
                .orderByAsc(AiKey::getId));
    }

    /** 新增/更新凭据：id=null 新增；否则只更新填写的字段（null=不修改） */
    public Long saveKey(Long id, String provider, String label, String authType, String apiKey,
                        String account, String password, String cookie, Boolean enabled) {
        boolean insert = id == null;
        AiKey key = insert ? new AiKey() : aiKeyMapper.selectById(id);
        if (key == null) {
            throw new IllegalArgumentException("凭据不存在: " + id);
        }
        if (insert) {
            key.setProvider(provider);
            key.setEnabled(enabled == null || enabled);
            key.setCreatedAt(LocalDateTime.now());
        } else if (enabled != null) {
            key.setEnabled(enabled);
        }
        if (label != null) {
            key.setLabel(label.isBlank() ? null : label.trim());
        }
        if (authType != null && !authType.isBlank()) {
            key.setAuthType(authType);
        }
        if (key.getAuthType() == null || key.getAuthType().isBlank()) {
            key.setAuthType("api_key");
        }
        if (apiKey != null && !apiKey.isBlank()) {
            key.setApiKey(DataSourceCrypto.encrypt(apiKey, cryptoSecret));
        }
        if (account != null) {
            key.setAccount(account.isBlank() ? null : account.trim());
        }
        if (password != null) {
            key.setSecretEnc(password.isBlank() ? null : DataSourceCrypto.encrypt(password, cryptoSecret));
        }
        if (cookie != null) {
            key.setCookieEnc(cookie.isBlank() ? null : DataSourceCrypto.encrypt(cookie, cryptoSecret));
        }
        key.setUpdatedAt(LocalDateTime.now());
        if (insert) {
            aiKeyMapper.insert(key);
        } else {
            aiKeyMapper.updateById(key);
        }
        cache.remove(provider);
        return key.getId();
    }

    public void deleteKey(Long id) {
        AiKey key = aiKeyMapper.selectById(id);
        aiKeyMapper.deleteById(id);
        if (key != null) {
            cache.remove(key.getProvider());
        }
    }

    public boolean isConfigured(String provider) {
        for (AiKey key : enabledKeys(provider)) {
            if ((key.getApiKey() != null && !key.getApiKey().isBlank())
                    || (key.getCookieEnc() != null && !key.getCookieEnc().isBlank())) {
                return true;
            }
        }
        return false;
    }

    /** AI 代理上游 Key：该平台第一个启用且配置了 API Key 的凭据 */
    public String chatKey(String provider) {
        for (AiKey key : enabledKeys(provider)) {
            String secret = DataSourceCrypto.decrypt(key.getApiKey(), cryptoSecret);
            if (secret != null && !secret.isBlank()) {
                return secret;
            }
        }
        return null;
    }

    /** 供前端识别的 Key 尾号（解密后取末 4 位；无 Key 返回 null） */
    public String keyTail(AiKey key) {
        String secret = DataSourceCrypto.decrypt(key.getApiKey(), cryptoSecret);
        if (secret == null || secret.isBlank()) {
            return null;
        }
        return secret.length() <= 4 ? secret : secret.substring(secret.length() - 4);
    }

    /* ============================================================ GLM */

    /** GLM 数据集：逐 Key 拉 12 个月账单聚合（近 7 天/12 个月），另拉平台各 Key 用量分布 */
    private Map<String, Object> glmDataset() {
        List<AiKey> keys = enabledKeys("glm").stream()
                .filter(k -> k.getApiKey() != null && !k.getApiKey().isBlank())
                .toList();
        if (keys.isEmpty()) {
            return Map.of();
        }
        LocalDate today = LocalDate.now();
        LocalDate start = today.minusMonths(11).withDayOfMonth(1);

        // 账号级日用量（多个 Key 跨账号聚合）
        TreeMap<LocalDate, Double> daily = new TreeMap<>();
        long requests = 0;
        // 平台各 API Key 用量分布（饼图）：label → 用量
        Map<String, Double> keyUsage = new LinkedHashMap<>();

        for (AiKey k : keys) {
            String secret = DataSourceCrypto.decrypt(k.getApiKey(), cryptoSecret);
            if (secret == null || secret.isBlank()) {
                continue;
            }
            /* ---- 账单日用量 ---- */
            try {
                String body = HttpRequest.get(glmUrl)
                        .header("Authorization", "Bearer " + secret)
                        .form("start_date", start.toString())
                        .form("end_date", today.toString())
                        .timeout(15_000)
                        .execute()
                        .body();
                log.debug("glm usage response: {}", body);
                JSONArray arr = JSONUtil.parseObj(body).getJSONArray("data");
                if (arr != null) {
                    for (Object o : arr) {
                        JSONObject day = (JSONObject) o;
                        LocalDate d = parseFlexibleDate(day.getStr("date"));
                        if (d == null) {
                            continue;
                        }
                        Double v = firstNumber(day, "aggregation_usage", "total_usage", "total_tokens", "usage");
                        if (v != null) {
                            daily.merge(d, v, Double::sum);
                        }
                        Double cnt = firstNumber(day, "requests", "request_count", "aggregation_requests");
                        if (cnt != null) {
                            requests += cnt.longValue();
                        }
                    }
                }
            } catch (Exception e) {
                log.warn("glm usage fetch failed (key {}): {}", keyTail(k), e.getMessage());
            }
            /* ---- 平台各 Key 用量分布（饼图） ---- */
            try {
                mergePlatformKeyUsage(keyUsage, secret, start, today);
            } catch (Exception e) {
                log.warn("glm per-key usage fetch failed (key {}): {}", keyTail(k), e.getMessage());
            }        }

        List<Double> seq7 = new ArrayList<>();
        List<String> seq7Labels = new ArrayList<>();
        double total7 = 0;
        for (int i = 6; i >= 0; i--) {
            LocalDate d = today.minusDays(i);
            double v = daily.getOrDefault(d, 0.0);
            seq7.add(v);
            seq7Labels.add(d.format(DateTimeFormatter.ofPattern("MM-dd")));
            total7 += v;
        }
        List<Double> monthSeq = new ArrayList<>();
        List<String> monthLabels = new ArrayList<>();
        YearMonth m0 = YearMonth.from(start);
        Map<YearMonth, Double> monthly = new HashMap<>();
        daily.forEach((d, v) -> monthly.merge(YearMonth.from(d), v, Double::sum));
        for (int i = 0; i < 12; i++) {
            YearMonth m = m0.plusMonths(i);
            monthSeq.add(monthly.getOrDefault(m, 0.0));
            monthLabels.add(m.toString());
        }

        Map<String, Object> usage = new HashMap<>();
        usage.put("total_tokens", Math.round(total7));
        usage.put("seq", seq7);
        usage.put("seq_labels", seq7Labels);
        usage.put("month_seq", monthSeq);
        usage.put("month_labels", monthLabels);
        if (requests > 0) {
            usage.put("requests", requests);
        }
        Map<String, Object> ns = new HashMap<>();
        ns.put("usage", usage);
        Map<String, Object> keysNs = platformKeysNs(keyUsage);
        if (keysNs != null) {
            ns.put("keys", keysNs);
        }
        return ns;
    }

    /** 调平台"各 API Key 用量"接口并把 (Key 标识, 用量) 并入 keyUsage（多 Key 跨账号合并） */
    private void mergePlatformKeyUsage(Map<String, Double> keyUsage, String secret,
                                       LocalDate start, LocalDate end) {
        String body = HttpRequest.get(glmKeysUrl)
                .header("Authorization", "Bearer " + secret)
                .form("start_date", start.toString())
                .form("end_date", end.toString())
                .timeout(15_000)
                .execute()
                .body();
        log.debug("glm per-key usage response: {}", body);
        mergeKeyUsage(keyUsage, extractKeyValues(JSONUtil.parseObj(body)));
    }

    /** (Key 标识, 用量) 合并：同标识累加 */
    private void mergeKeyUsage(Map<String, Double> target, Map<String, Double> src) {
        src.forEach((label, value) -> target.merge(label, value, Double::sum));
    }

    /* ============================================================ DeepSeek */

    /** DeepSeek 数据集：余额逐 Key 汇总；用量按认证方式（Cookie/密码）实时查询 + 各 Key 分布 */
    private Map<String, Object> deepseekDataset() {
        List<AiKey> keys = enabledKeys("deepseek");
        if (keys.isEmpty()) {
            return Map.of();
        }

        Map<String, Object> ns = new HashMap<>();
        double granted = 0;
        double toppedUp = 0;
        double balanceTotal = 0;
        boolean hasBalance = false;

        Map<YearMonth, Double> monthly = new HashMap<>();
        double usageTotal = 0;
        boolean hasUsage = false;
        Map<String, Double> keyUsage = new LinkedHashMap<>();

        for (AiKey k : keys) {
            String apiKey = DataSourceCrypto.decrypt(k.getApiKey(), cryptoSecret);
            /* ---- 余额（官方接口，逐 Key 累加） ---- */
            if (apiKey != null && !apiKey.isBlank()) {
                try {
                    String body = HttpRequest.get(deepseekUrl)
                            .header("Authorization", "Bearer " + apiKey)
                            .timeout(10_000)
                            .execute()
                            .body();
                    log.debug("deepseek balance response: {}", body);
                    JSONObject info = firstBalanceInfo(JSONUtil.parseObj(body));
                    if (info != null) {
                        balanceTotal += parseDecimal(info.getStr("total_balance"));
                        granted += parseDecimal(info.getStr("granted_balance"));
                        toppedUp += parseDecimal(info.getStr("topped_up_balance"));
                        hasBalance = true;
                    }
                } catch (Exception e) {
                    log.warn("deepseek balance fetch failed (key {}): {}", keyTail(k), e.getMessage());
                }
            }
            /* ---- 用量（平台登录态，逐凭据） ---- */
            Map<String, Object> usage = null;
            if ("platform_cookie".equals(k.getAuthType())) {
                usage = tryFetchDsPlatformUsage(DataSourceCrypto.decrypt(k.getCookieEnc(), cryptoSecret));
            } else if ("platform_password".equals(k.getAuthType())) {
                String cookie = loginForCookie(k);
                if (cookie != null) {
                    usage = tryFetchDsPlatformUsage(cookie);
                }
            }
            if (usage != null) {
                hasUsage = true;
                usageTotal += ((Number) usage.get("total_tokens")).doubleValue();
                mergeMonthly(monthly, usage.get("month_seq"));
                mergeKeyUsage(keyUsage, keyUsageOf(usage));
            }
        }

        if (hasBalance) {
            Map<String, Object> balance = new HashMap<>();
            balance.put("currency", "CNY");
            balance.put("total", Math.round(balanceTotal * 100) / 100.0);
            balance.put("granted", granted);
            balance.put("topped_up", toppedUp);
            balance.put("pie_seq", List.of(granted, toppedUp));
            ns.put("balance", balance);
        }
        if (hasUsage) {
            Map<String, Object> usage = new LinkedHashMap<>();
            usage.put("total_tokens", Math.round(usageTotal));
            usage.put("month_seq", monthSeqOf(monthly));
            usage.put("month_labels", monthLabelsOf());
            ns.put("usage", usage);
        }
        Map<String, Object> keysNs = platformKeysNs(keyUsage);
        if (keysNs != null) {
            ns.put("keys", keysNs);
        }
        return ns;
    }

    private JSONObject firstBalanceInfo(JSONObject json) {
        JSONArray infos = json.getJSONArray("balance_infos");
        return infos == null || infos.isEmpty() ? null : infos.getJSONObject(0);
    }

    /** 从 usage 命名空间里取出各 Key 分布（buildUsageNs 若解析到则放进 keys 子空间） */
    @SuppressWarnings("unchecked")
    private Map<String, Double> keyUsageOf(Map<String, Object> usage) {
        Object keys = usage.get("keys");
        if (keys instanceof Map<?, ?> m && m.get("pie_seq") instanceof List<?> seq) {
            Map<String, Double> out = new LinkedHashMap<>();
            List<?> labels = m.get("labels") instanceof List<?> l ? l : List.of();
            for (int i = 0; i < seq.size(); i++) {
                Object label = i < labels.size() ? labels.get(i) : "key-" + (i + 1);
                if (seq.get(i) instanceof Number n) {
                    out.merge(String.valueOf(label), n.doubleValue(), Double::sum);
                }
            }
            return out;
        }
        return Map.of();
    }

    private void mergeMonthly(Map<YearMonth, Double> monthly, Object monthSeq) {
        if (!(monthSeq instanceof List<?> seq)) {
            return;
        }
        YearMonth m0 = YearMonth.from(LocalDate.now().minusMonths(11));
        for (int i = 0; i < seq.size() && i < 12; i++) {
            if (seq.get(i) instanceof Number n) {
                monthly.merge(m0.plusMonths(i), n.doubleValue(), Double::sum);
            }
        }
    }

    private List<Double> monthSeqOf(Map<YearMonth, Double> monthly) {
        List<Double> out = new ArrayList<>();
        YearMonth m0 = YearMonth.from(LocalDate.now().minusMonths(11));
        for (int i = 0; i < 12; i++) {
            out.add(monthly.getOrDefault(m0.plusMonths(i), 0.0));
        }
        return out;
    }

    private List<String> monthLabelsOf() {
        List<String> out = new ArrayList<>();
        YearMonth m0 = YearMonth.from(LocalDate.now().minusMonths(11));
        for (int i = 0; i < 12; i++) {
            out.add(m0.plusMonths(i).toString());
        }
        return out;
    }

    /** 平台登录态 Cookie 拉取用量；失败返回 null，由调用方降级 */
    private Map<String, Object> tryFetchDsPlatformUsage(String cookie) {
        if (cookie == null || cookie.isBlank()) {
            return null;
        }
        try {
            String body = HttpRequest.get(dsPlatformUsageUrl)
                    .header("Cookie", cookie)
                    .header("User-Agent", BROWSER_UA)
                    .header("Referer", "https://platform.deepseek.com/usage")
                    .header("Accept", "application/json")
                    .timeout(15_000)
                    .execute()
                    .body();
            log.debug("deepseek platform usage response: {}", body);
            JSONObject json = JSONUtil.parseObj(body);
            Map<String, Double> keyValues = extractKeyValues(json);
            List<DayValue> points = extractDayValues(json);
            if (points.isEmpty() && keyValues.isEmpty()) {
                log.warn("deepseek platform usage: no recognizable usage entries");
                return null;
            }
            Map<String, Object> usage = buildUsageNs(points, null);
            Map<String, Object> keysNs = platformKeysNs(keyValues);
            if (keysNs != null) {
                usage.put("keys", keysNs);
            }
            return usage;
        } catch (Exception e) {
            log.warn("deepseek platform usage fetch failed: {}", e.getMessage());
            return null;
        }
    }

    /** 账号密码自动登录换取 Cookie（尽力而为：WAF/验证码会拦截，失败提示改用 Cookie 方式） */
    private String loginForCookie(AiKey key) {
        String account = key.getAccount();
        String password = DataSourceCrypto.decrypt(key.getSecretEnc(), cryptoSecret);
        if (account == null || account.isBlank() || password == null || password.isBlank()) {
            log.warn("deepseek platform login skipped: account/password not set");
            return null;
        }
        try {
            HttpResponse resp = HttpRequest.post(dsPlatformLoginUrl)
                    .header("Content-Type", "application/json")
                    .header("User-Agent", BROWSER_UA)
                    .body(JSONUtil.toJsonStr(Map.of("mobile", account, "username", account,
                            "email", account, "password", password)))
                    .timeout(15_000)
                    .execute();
            List<java.net.HttpCookie> cookies = resp.getCookies();
            if (cookies == null || cookies.isEmpty()) {
                log.warn("deepseek platform login: no cookie returned (WAF/captcha likely), use cookie mode");
                return null;
            }
            StringBuilder sb = new StringBuilder();
            for (java.net.HttpCookie c : cookies) {
                if (sb.length() > 0) {
                    sb.append("; ");
                }
                sb.append(c.getName()).append('=').append(c.getValue());
            }
            return sb.toString();
        } catch (Exception e) {
            log.warn("deepseek platform login failed: {}", e.getMessage());
            return null;
        }
    }

    /* ============================================================ 平台各 Key 用量解析 */

    /**
     * 把平台响应解析成 (Key 标识, 用量) 分布：递归收集「同时带 Key 型标签字段和数值字段」的对象。
     * 兼容多种响应形态；平台未提供按 Key 数据时返回空 Map（上层跳过，饼图显示"无数据"）。
     */
    private Map<String, Double> extractKeyValues(Object node) {
        Map<String, Double> out = new LinkedHashMap<>();
        collectKeyValues(node, out, 0);
        return out;
    }

    private void collectKeyValues(Object node, Map<String, Double> out, int depth) {
        if (depth > 6 || node == null || out.size() >= 32) {
            return;
        }
        if (node instanceof JSONObject obj) {
            String label = firstKeyLabel(obj);
            Double value = firstNumber(obj,
                    "aggregation_usage", "total_usage", "total_tokens", "usage", "amount", "tokens");
            if (label != null && value != null) {
                out.merge(label, value, Double::sum);
                return;
            }
            for (String k : obj.keySet()) {
                collectKeyValues(obj.get(k), out, depth + 1);
            }
        } else if (node instanceof JSONArray arr) {
            for (Object o : arr) {
                collectKeyValues(o, out, depth + 1);
            }
        }
    }

    /** Key 型标签字段：api_key / apikey / key / key_name / name（值为非空字符串） */
    private String firstKeyLabel(JSONObject obj) {
        for (String k : List.of("api_key", "apikey", "key", "key_name", "name")) {
            Object v = obj.get(k);
            if (v instanceof String s && !s.isBlank() && parseFlexibleDate(s) == null) {
                return s;
            }
        }
        return null;
    }

    /** 各 Key 分布 → keys 命名空间（饼图序列 + 标签）；无数据返回 null（变量缺失） */
    private Map<String, Object> platformKeysNs(Map<String, Double> keyUsage) {
        if (keyUsage.isEmpty()) {
            return null;
        }
        double total = 0;
        for (double v : keyUsage.values()) {
            total += v;
        }
        if (total <= 0) {
            return null;
        }
        Map<String, Object> ns = new LinkedHashMap<>();
        ns.put("pie_seq", new ArrayList<>(keyUsage.values()));
        ns.put("labels", new ArrayList<>(keyUsage.keySet()));
        return ns;
    }

    /* ============================================================ 工具 */

    /** 通用解析：递归收集 (日期, 用量) 对，兼容平台接口的多种响应形态 */
    private List<DayValue> extractDayValues(Object node) {
        List<DayValue> out = new ArrayList<>();
        collectDayValues(node, out, 0);
        return out;
    }

    private void collectDayValues(Object node, List<DayValue> out, int depth) {
        if (depth > 6 || node == null) {
            return;
        }
        if (node instanceof JSONObject obj) {
            LocalDate date = null;
            for (String k : List.of("date", "day", "time", "created_at", "date_time")) {
                LocalDate d = parseFlexibleDate(obj.getStr(k));
                if (d != null) {
                    date = d;
                    break;
                }
            }
            if (date != null) {
                Double v = firstNumber(obj, "aggregation_usage", "total_tokens", "usage", "total", "amount");
                if (v != null) {
                    out.add(new DayValue(date, v));
                    return;
                }
            }
            for (String key : obj.keySet()) {
                collectDayValues(obj.get(key), out, depth + 1);
            }
        } else if (node instanceof JSONArray arr) {
            for (Object o : arr) {
                collectDayValues(o, out, depth + 1);
            }
        }
    }

    private record DayValue(LocalDate date, double value) {}

    /** 把 (日期, 值) 列表聚合成 usage 命名空间：total + 近 12 个月月度（空缺月=0） */
    private Map<String, Object> buildUsageNs(List<DayValue> points, Long totalOverride) {
        Map<YearMonth, Double> monthly = new HashMap<>();
        double total = 0;
        for (DayValue p : points) {
            monthly.merge(YearMonth.from(p.date()), p.value(), Double::sum);
            total += p.value();
        }
        Map<String, Object> usage = new LinkedHashMap<>();
        usage.put("total_tokens", totalOverride != null ? totalOverride : Math.round(total));
        usage.put("month_seq", monthSeqOf(monthly));
        usage.put("month_labels", monthLabelsOf());
        return usage;
    }

    /** 宽松解析日期：yyyy-MM-dd / yyyyMMdd / yyyy-MM/dd 等 */
    private LocalDate parseFlexibleDate(String s) {
        if (s == null || s.isBlank()) {
            return null;
        }
        String digits = s.replaceAll("[^0-9]", "");
        try {
            if (digits.length() == 8) {
                return LocalDate.parse(digits, DateTimeFormatter.BASIC_ISO_DATE);
            }
            return LocalDate.parse(s.substring(0, 10), DateTimeFormatter.ISO_LOCAL_DATE);
        } catch (Exception e) {
            return null;
        }
    }

    private Double firstNumber(JSONObject json, String... keys) {
        for (String key : keys) {
            Object v = json.get(key);
            if (v instanceof Number n) {
                return n.doubleValue();
            }
            if (v instanceof String s && !s.isBlank()) {
                try {
                    return Double.parseDouble(s);
                } catch (NumberFormatException ignored) {
                    // 继续尝试下一个键
                }
            }
        }
        return null;
    }

    private double parseDecimal(String s) {
        if (s == null || s.isBlank()) {
            return 0;
        }
        try {
            return Double.parseDouble(s);
        } catch (NumberFormatException e) {
            return 0;
        }
    }
}
