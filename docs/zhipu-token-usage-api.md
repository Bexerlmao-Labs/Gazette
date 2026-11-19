# 智谱平台 Token 用量查询 API（逆向笔记）

> 逆向自 `https://bigmodel.cn` 控制台前端（webpack chunk），记录于 2026-11-19。
>
> ⭐ **最终结论（已实测验证）：控制台查询接口可直接用 API key 鉴权，无需登录/JWT！**
> `Authorization: <API key>` 即可访问财务与账单接口，设备可无人值守调用。
> 此为未文档化行为，若将来失效，回退到 JWT 方案（见第 4 节）。

## 0. 最简方案：API key 直接查（推荐）

无需任何登录，用现有 API key（即 `zai-coding-cn` 的 key）即可：

### 查余额/财务总览

```bash
curl -s "https://bigmodel.cn/api/biz/account/query-customer-account-report" \
  -H "Authorization: <API_KEY>"
# 返回 balance(余额)、totalSpendAmount(累计消费)、rechargeAmount(充值) 等
```

### 查 token 用量明细（按日汇总）⭐

```bash
curl -s "https://bigmodel.cn/api/finance/expenseBill/expenseBillListByDay?billingMonth=2026-11&viewMode=day&pageNum=1&pageSize=500" \
  -H "Authorization: <API_KEY>"
# rows[] 每条: billingDate 日期 / modelCode 模型 / tokenType(输入·输出·缓存命中)
#             / usageCount tokens数 / settlementAmount 费用 / apiUsage 调用次数
```

实测（2026-11-19）：`query-customer-account-report`、`finance-overview`、
`expenseBillListByDay`、`expenseBillList`、`monitor/token-usage/activity`、
`monitor/usage/model-performance-day` 均 200。
`monitor/usage/quota/limit` 返回"不存在coding plan"（账号本身无套餐，与鉴权无关）。

> ⚠️ 注意：此用法未在官方文档中承诺，接口变更时请重新逆向或回退 JWT 方案。

## 1. 鉴权机制

控制台 API 的 baseURL 为 `https://bigmodel.cn/api`，支持两种鉴权：

| 鉴权方式 | 请求头 | 说明 |
|---|---|---|
| **API key（推荐）** | `Authorization: <API key>` | 实测可直接访问财务/账单/monitor 接口，无需登录 |
| 控制台 JWT（备用） | `Authorization: <Cookie bigmodel_token_production 的值>` | 登录 JWT（HS512），**有效期默认 10080 分钟 = 7 天**（前端常量 `DEFAULT_TOKEN_EXPIRES_MINUTES`） |

可选请求头 `Bigmodel-Organization: <customer_id>`：仅组织维度接口（type=2/3）需要，
个人维度可省略。

JWT payload 示例（base64 解码第二段）：`{"user_type":"PERSONAL","user_channel":"WECHAT_OPEN","user_id":11725083,"customer_id":"35841788328744516",...}`

## 2. 可用接口清单

### 2.1 账户总览（无需额外参数）

```
GET https://bigmodel.cn/api/biz/account/query-customer-account-report
```
返回：`balance`（余额）、`rechargeAmount`（充值）、`totalSpendAmount`（累计消费）等。

```
GET https://bigmodel.cn/api/biz/account/finance-overview
```
返回账户列表与可用/冻结余额。

### 2.2 按月/按日/按模型的计费明细（最实用）✅

```
GET https://bigmodel.cn/api/finance/expenseBill/expenseBillListByDay
```

| 参数 | 说明 |
|---|---|
| `billingMonth` | **必填**，格式 `YYYY-MM`，如 `2026-11` |
| `viewMode` | `day`（按日汇总）或 `month` |
| `pageNum` / `pageSize` | 分页，pageSize 实测支持 500 |

返回 `rows[]`，每条包含：
- `billingDate`（日期）、`apiKey`、`modelCode`、`tokenType`（输入/输出/缓存命中/不区分输入输出）
- `usageCount`（**该条 token 数**，`usageUnit`="token"）
- `settlementAmount`（结算金额 ¥）、`costPrice`（千 token 单价）、`apiUsage`（调用次数）

```
GET https://bigmodel.cn/api/finance/expenseBill/expenseBillList
```
参数同上（`billingMonth` 必填），返回**逐笔流水**（每分钟一条的计费记录），`total` 是总条数，需要分页拉全。

相关导出接口（前端有，未实测）：
```
GET /api/wd-report/report/costDetail/download         # 消费明细导出
GET /api/wd-report/report/costDetailByDay/download    # 按日消费导出
```

### 2.3 Coding 套餐用量（monitor 组）

```
GET /api/monitor/token-usage/activity        # 参数: type=1(个人)/2(组织)/3(?,需org头), startTime, endTime
GET /api/monitor/token-usage/usage-detail    # 参数: type, startTime, endTime (格式 "YYYY-MM-DD HH:mm:ss")
GET /api/monitor/usage/quota/limit           # 套餐额度（无套餐返回"当前用户不存在coding plan"）
GET /api/monitor/usage/model-performance-day # 性能监控, 最多30天
```
- `startTime`/`endTime` 格式必须为 `YYYY-MM-DD HH:mm:ss`
- ⚠️ `token-usage/*` 统计的是 **Coding 套餐（claude-usage 页）的用量**，与后付费 API 账单是两套体系。本账号无套餐，该组接口返回全 0。

## 3. 实战脚本（Node，纯 HTTP）

```js
const https = require('https');

const TOK = '<控制台JWT>';            // cookie bigmodel_token_production 的值
const CID = '<customer_id>';          // JWT 解码可得，或请求头里带上保险

const H = {
  Authorization: TOK,
  Accept: 'application/json',
  'User-Agent': 'Mozilla/5.0',
  Referer: 'https://bigmodel.cn/',
  'Bigmodel-Organization': CID,
};

function get(url) {
  return new Promise((res, rej) =>
    https.get(url, { headers: H }, r => {
      let d = '';
      r.on('data', c => d += c);
      r.on('end', () => res(JSON.parse(d)));
    }).on('error', rej));
}

(async () => {
  const byDay = {}, byModel = {};
  let tokens = 0, cost = 0;
  for (const m of ['2026-09', '2026-10', '2026-11']) {
    const j = await get(`https://bigmodel.cn/api/finance/expenseBill/expenseBillListByDay` +
                       `?billingMonth=${m}&viewMode=day&pageNum=1&pageSize=500`);
    if (j.code !== 200) { console.error(m, j.msg); continue; }
    for (const r of j.rows) {
      tokens += +r.usageCount; cost += +r.settlementAmount;
      byDay[r.billingDate] = (byDay[r.billingDate] || 0) + +r.usageCount;
      byModel[r.modelCode] = (byModel[r.modelCode] || 0) + +r.usageCount;
    }
  }
  console.log('总 tokens:', tokens.toLocaleString(), ' 总费用: ¥' + cost.toFixed(4));
  console.log(byDay, byModel);
})();
```

curl 快速验证：

```bash
curl -s "https://bigmodel.cn/api/finance/expenseBill/expenseBillListByDay?billingMonth=2026-11&viewMode=day&pageNum=1&pageSize=500" \
  -H "Authorization: <JWT>" -H "Bigmodel-Organization: <customer_id>"
```

## 4. Token 的获取方式对比

### 方式 A：浏览器复制（当前采用的，最简单可靠）
1. 登录 `https://bigmodel.cn/console/overview`
2. F12 → Application → Cookies → 复制 `bigmodel_token_production` 的值
3. （可选）F12 → Network → 任意用量请求 → Copy as cURL

### 方式 B：账号密码 + 纯 HTTP 登录 → ⚠️ 可行，但每次要过腾讯滑块验证码

登录页有「账号密码」tab（`pwdTab: "password"`，用户名/邮箱 + 密码），完整流程已逆向确认：

1. **先过腾讯滑块验证码**：加载 `https://turing.captcha.qcloud.com/TJCaptcha.js`，
   `new TencentCaptcha("196026326", callback, {mode:"bind", type:"popup"})` → 人工/自动化通过后回调返回 `{ticket, randstr}`
2. **再调登录接口**：

```
POST https://bigmodel.cn/api/auth/login
Content-Type: application/json

{
  "username": "<账号或邮箱>",
  "password": "<密码>",
  "loginType": "password",
  "grantType": "customer",
  "userType": "PERSONAL",
  "captchaTicket": "<滑块ticket>",     ← 必填，一次性
  "captchaRandstr": "<randstr>",
  "appId": "",
  "noLoading": true
}
```

返回 200 后 `data` 中携带 token（即 JWT，前端写入 cookie `bigmodel_token_production`）。

**纯账号密码全自动的障碍就是这道滑块验证码**：
- ticket 一次性、绑场景，无法复用
- 自动化方案：打码平台（有封号风险）、无头浏览器过滑块（不稳定）
- 半自动方案：脚本里用 puppeteer 只弹出滑块让人点一下，拿到 ticket 后其余全部走 HTTP
- 手机号/邮箱验证码登录也一样要过滑块（`InputVerifyCode` 带 `isTencentVerifyCaptcha: true`）

### 方式 C：复用 JWT（推荐长期方案）
- JWT 有效期 **7 天**，拿到后存到本地文件（如 `~/.bigmodel_console_token`），脚本每次读取
- 过期前（或 401 时）重新用方式 A 换一次即可，一个月只需操作约 4 次
- ⚠️ 该 JWT 等同账号凭证，注意保管；用完可在控制台退出登录使其失效

## 5. 本次成功路径回顾（前端逆向过程，供以后更新接口时参考）

1. 控制台是 Vue SPA，脚本全部从 `https://static.bigmodel.cn/wd-paas-front/js/` 加载
2. `runtime.<hash>.js` 内含 chunk 名↔hash 映射：URL 规律 `js/<名字或id>.<hash>.js`
3. 页面路由→chunk 对应在 `app.<hash>.js`，如：
   - Coding 用量页 `/coding-plan/personal/usage` → chunk `9467` = `claude-usage`
   - 费用账单页 `/finance-center/bill/expensebill/list` → chunk `7803` = `expensebill-list` + `4647`
4. 在 chunk 里 grep `url:"..."` 即得接口清单；axios 封装在模块 `71001`（`baseURL:"/api"`、`withToken` 读 cookie `bigmodel_token_production`）
5. 请求参数同样在 chunk 里 grep 调用处得到（如 `billingMonth`、`type`、`startTime` 格式）

## 6. ESP32（本项目）接入方案

不改动现有代码的前提下，电子纸显示 token/余额只需在设备端用 `esp_http_client`
发两个 HTTPS GET 即可，无需登录、无 token 过期问题：

```
GET /api/biz/account/query-customer-account-report      → 余额（balance 字段）
GET /api/finance/expenseBill/expenseBillListByDay?...   → 按日 tokens/费用
```

要点：
1. **TLS**：`esp_tls` / `esp_http_client` 开启 `crt_bundle_attach =
   esp_crt_bundle_attach`（ESP-IDF 自带证书包，含 bigmodel.cn 的链），
   需在 menuconfig 开启 `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE`（默认已开）。
2. **内存**：响应 JSON 较大（pageSize=500 时几十 KB），建议：
   - 用 `pageSize=31`（只取当月）或逐页拉取；
   - 或在 ESP32 上只拉 `query-customer-account-report`（响应 <1KB）+
     用 `token-usage/activity?type=1`（带 startTime/endTime，当日 tokens）；
   - 用 cJSON 流式解析或先读 Content-Length 再分配。
3. **频率**：账单数据按小时/分钟更新，设备建议 10~30 分钟刷新一次，
   避免频繁请求触发风控。
4. **API key 保密**：key 写入 NVS 或 Kconfig 配置（`idf.py menuconfig` 自定义项），
   不要硬编码进源码提交仓库。

伪代码思路（供以后实现时参考）：

```c
esp_http_client_config_t cfg = {
    .url = "https://bigmodel.cn/api/biz/account/query-customer-account-report",
    .crt_bundle_attach = esp_crt_bundle_attach,
    .method = HTTP_METHOD_GET,
};
// headers: "Authorization: <API_KEY>"
// 响应 JSON: {"code":200, "data":{"balance":10.58, ...}}
// cJSON_GetObjectItem(data,"balance")->valuedouble → 显示到电子纸
```

## 7. 附：本次查询结果快照（2026-11-19）

- 余额 ¥11.77 / 累计消费 ¥138.23 / 充值 ¥150
- 总 tokens 441,227,871（输入 4025 万、输出 618 万、缓存命中 3.95 亿）
- 模型几乎全部为 glm-5.3-flash；主力 API key `dda94b...` 消费 3.35 亿 tokens / ¥106.04
- 高峰月 2026-10：3.17 亿 tokens / ¥99.31
