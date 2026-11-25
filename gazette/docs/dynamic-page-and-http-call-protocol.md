# 动态页面渲染 与 HTTP 回调指令 协议设计（草案 v0，未实现）

> 起草于 2026-11-19。本文是 **设计文档**，用于评审定稿后再编码。
> 目标：解决两个需求——
> ① 蓝牙下发「HTTP 调用配置」存入单片机，之后一条指令即可触发调用（内置智谱 token 获取方案）；
> ② 页面内容动态化：蓝牙传"静态模板"，数据来自 HTTP 调用结果，并支持折线图/饼图等图表部件，可控制显示位置。
> 现有基础：BLE-NUS 单行 JSON 协议（`docs/bluetooth-communication-protocol.md`，`proto=1`）、
> `http_service`（GET / POST-JSON 已实现）、`despi_c02` 帧缓冲 API（`fb_set_pixel` 双平面 BWR）。

---

## 0. 总体思路（一句话版）

设备端维护三层东西，全部持久化在 NVS：

```
变量表 (vars)      ← http_call 的结果抽取后存这里，如 zhipu_token、day_usage[7]
回调槽 (slots)     ← 蓝牙下发并存储的 HTTP 调用配置：method/url/headers/param/抽取路径
页面 (page+widget) ← 蓝牙下发的静态模板(含 {{占位符}}) + 图表部件(带 x,y,w,h 坐标)
```

蓝牙侧的完整生命周期：

```
配网 → auth_set(存智谱key) → http_set(定义回调槽) → http_call(触发,结果存入vars)
    → page_set(传模板+部件) → page_show(渲染上屏)
之后随时：http_call → page_show 即可"取新数据→刷新屏幕"
```

---

## 1. 动态内容上屏：三种方案对比（核心决策）

### 方案 A：整机位图直传

App 端把整页 400×300 渲染成位图（双平面 30KB，压缩后仍约几 KB）经蓝牙传入，设备只负责写帧缓冲。

- ✅ 前端自由度最大，什么图都能画
- ❌ 30KB 远超 BLE 单包 512B，需分包+CRC+重传，慢且易错
- ❌ "动态"无从谈起：每次数据变化都要整页重传
- ❌ 设备端沦为哑屏，断网断蓝牙后无任何自主能力

**结论：否决**（可作为将来"自定义 logo/图片"的独立指令，见 §10 预留）。

### 方案 B：行内占位符（你的想法 2：在文本流里夹特殊字符）

蓝牙传的文本里嵌入占位符，设备渲染时用变量值替换：

```
今日token用量
输入: {{in_tok}}
输出: {{out_tok}}
余额: {{balance}} 元
```

- ✅ 实现极简：模板存 NVS，渲染时字符串替换 + 现有 5×7 字体逐行绘制
- ✅ BLE 传输量小，纯文本无需坐标，设备自动按行排版
- ✅ 完全满足"文本型动态数据"（token 数、余额、天气、时间…）
- ❌ **表达不了图形**：折线图、饼图没法靠文本流描述
- ❌ 特殊字符方案（如用 `@#$` 等表示图形）一旦被正文用到就产生歧义，且可读性差、难调试

**结论：保留，作为文本动态化的载体**。占位符语法见 §4。

### 方案 C：模板 + 图表部件 + 前端传坐标（你的想法 1）

静态文本仍走方案 B；图形部分作为独立"部件（widget）"下发，每个部件带
`类型 + x,y 坐标 + 宽高 + 数据绑定`，设备端内置几种渲染器。

- ✅ 坐标由前端（App）计算并下发——**位置控制的答案就是显式 x,y,w,h**：
  设备屏幕固定 400×300，前端是"排版设计者"，设备只做"渲染执行者"并做边界校验
- ✅ 图表数据来自变量表，刷新时只重算图形，模板不重传
- ✅ 部件可增量增删改，不用整页重传
- ❌ 设备端要实现图表渲染器（折线/柱状/环形），有一次性开发量
- ❌ 前端需要知道屏幕尺寸来做排版（协议里用 `info` 命令下发屏宽高即可）

**结论：采纳，作为图形动态化的载体**。

### 最终推荐：B + C 混合

> **文本走行内占位符，图形走坐标部件，二者在同一页面上共存。**
> 这正好覆盖你两个想法：占位符方案没白想（管文本），坐标方案负责图表（管图形），
> 且两者共用同一张变量表，数据链路完全一致。

---

## 2. 变量表（vars）—— 动态数据的中转站

- 存储位置：NVS namespace `"vars"`，键值均为字符串（数值以十进制字符串保存）。
- 写入来源只有两个：① `http_call` 结果抽取（§3）；② 蓝牙 `var_set` 直接写入（调试/固定值用）。
- 容量约束：单值 ≤ 256 字节，总数 ≤ 32 个（NVS 分区余量有限，先按此收紧，后续可调）。

新增命令：

```json
→ {"cmd":"var_set","name":"room","value":"301 教室"}
← {"cmd":"var_set","status":"ok"}
→ {"cmd":"var_get","name":"room"}
← {"cmd":"var_get","status":"ok","value":"301 教室"}
→ {"cmd":"var_list"}
← {"cmd":"var_list","status":"ok","vars":{"room":"301 教室","zhipu_token":"..."}}
→ {"cmd":"var_del","name":"room"}
← {"cmd":"var_del","status":"ok"}
```

> `var_get` 对 token 类敏感值是否回传明文？约定：以 `$` 开头的变量名视为敏感，
> `var_get`/`var_list` 对其返回 `null`，仅设备内部使用（如 `zhipu_token` 存为 `$zhipu_token`）。

## 3. HTTP 回调槽（slots）—— 你的需求 ①

### 3.1 概念

一个"槽" = 一条完整 HTTP 调用的配置 + 结果抽取规则。蓝牙下发后存入 NVS
（namespace `"slots"`，序列化为 JSON 字符串），之后 `http_call` 一条指令即可执行。

### 3.2 定义命令 `http_set`

```json
{"cmd":"http_set",
 "slot":"zhipu_usage",
 "method":"GET",
 "url":"https://bigmodel.cn/api/finance/expenseBill/expenseBillListByDay?billingMonth=2026-11&viewMode=day&pageNum=1&pageSize=500",
 "headers":{"Authorization":"{{zhipu_key}}"},
 "param":{},
 "extract":[{"path":"rows.0.usageCount","var":"tok_day1"},
            {"path":"rows.1.usageCount","var":"tok_day2"}],
 "save_raw":"usage_raw",          // 可选：原始响应体(截断)也存入变量
 "on_done":"page_show"            // 可选：成功后自动刷新页面
}
← {"cmd":"http_set","status":"ok"}
```

| 字段 | 必填 | 说明 |
|------|:----:|------|
| `slot`   | 是 | 槽名，1~16 字节，`[a-z0-9_]`；重名覆盖 |
| `method` | 是 | `GET` / `POST`（POST body 固定 `application/json`，由 `param` 组装） |
| `url`    | 是 | ≤ 256 字节；**值中可嵌 `{{变量}}`**，执行时先替换再请求（如 url 里带月份） |
| `headers`| 否 | 键值对，值可嵌 `{{变量}}`；总数 ≤ 4 个 |
| `param`  | 否 | GET→拼 query string（追加到 url，`?`/`&` 自动处理）；POST→作为 JSON body |
| `extract`| 否 | 数组，每项 `{"path":"a.b.0.c","var":"名"}`：用 JSON 路径从响应抽值存入变量表 |
| `save_raw` | 否 | 把响应体前 N 字节存入指定变量（N=256），供 `var_get` 调试 |
| `on_done`| 否 | `page_show`：调用成功后自动触发一次页面刷新（e-paper 刷新 15~22s，慎用，见 §7） |

- `path` 语法：`.` 分隔取成员，数字下标取数组，如 `rows.0.usageCount`。
  抽取失败（路径不存在）**不报错**，该变量不写入，并在事件里附 `missing` 列表。
- 抽到的值统一转字符串存储；对象/数组类型抽不了，报 `ERR_INVALID_ARG`（定义时校验不了，执行时报）。

其它槽管理命令：

```json
{"cmd":"http_del","slot":"zhipu_usage"}        // 删除槽
{"cmd":"http_list"}                             // 列出槽名与URL（不回传headers，防泄露key）
```

### 3.3 执行命令 `http_call`

```json
→ {"cmd":"http_call","slot":"zhipu_usage"}
← {"cmd":"http_call","status":"ok"}        // 仅表示任务已启动
   （异步执行，结果走事件）
← {"status":"event","event":"http_done","slot":"zhipu_usage",
   "http_status":200,"vars":["tok_day1","tok_day2"]}
← {"status":"event","event":"http_failed","slot":"zhipu_usage",
   "code":"ERR_HTTP_FAIL","msg":"timeout"}
```

- 与 `wifi_connect` 相同模式：回调运行在 NimBLE 任务里不能阻塞，`http_call` 投递到
  `bt_cfg_work` 工作任务执行，先回 `ok` 再异步上报事件。
- 执行前做变量替换（url/headers/param 里的 `{{xxx}}`），缺失变量 → `ERR_VAR_MISSING`。
- 响应体缓冲 2KB（复用 `http_service` 现有实现），超出截断——`extract` 按 JSON 解析，
  截断会导致解析失败 → `ERR_HTTP_PARSE`。**约束：被 extract 的接口响应须 ≤ 2KB**，
  大响应靠 url 参数（如 pageSize）裁剪。

### 3.4 内置智谱 token 方案（零配置，一条指令可用）

结合 `docs/zhipu-token-usage-api.md` 的逆向结论，固件内置两条"预置槽"，不占用户槽位：

**① 内置行为：`zhipu_token` 变量 = API key 本身（推荐先用）**

已实测：bigmodel.cn 控制台接口直接 `Authorization: <API key>` 即可，无需换取 JWT。
所以"获取 token"的第一版实现是 **本地签名式**：

```json
→ {"cmd":"auth_set","key":"<智谱API_key>.<secret>"}   // 存入变量 $zhipu_key（敏感）
← {"cmd":"auth_set","status":"ok"}
→ {"cmd":"http_call","slot":"zhipu_token"}             // 内置槽：本地生成JWT
← {"cmd":"http_call","status":"ok"}
← {"status":"event","event":"http_done","slot":"zhipu_token","vars":["$zhipu_token"]}
```

内置槽 `zhipu_token` 的行为：用 `$zhipu_key` 以 HMAC-SHA256（mbedTLS，ESP-IDF 自带）
本地签出智谱 open API 的 JWT（`{"alg":"HS256","sign_type":"SIGN"}` /
`{"api_key":...,"exp":now+3600,"timestamp":now}`，base64url 编码），写入变量 `$zhipu_token`。
**不发起网络请求**，秒级完成，过期前重复调用会直接复用缓存（按 `exp` 判断）。
后续任何槽的 headers 里写 `{{zhipu_token}}`（敏感变量在替换时允许引用，只是不允许回传）即可鉴权。

> 备选：若将来智谱要求真·换取式 token（HTTP 换 token），把内置槽改成一条普通
> `http_set` 预置即可，协议不变。

**② 内置槽：`zhipu_usage`（查 token 日用量，开箱即用）**

```json
→ {"cmd":"http_call","slot":"zhipu_usage","month":"2026-11"}   // month 可省，默认当月
```

等价于 §3.2 示例的那条 URL，抽取前 7 天 `usageCount` 到 `tok_d1..tok_d7`、
余额到 `balance`——直接喂给 §5 的折线图示例。`month` 作为**槽参数**：
执行时以 `{{arg_month}}` 形式参与变量替换（内置槽约定，自定义槽不支持参数，保持简单）。

### 3.5 安全与约束

- API key 存 NVS（`$zhipu_key`），BLE 明文链路下与 WiFi 密码同级风险，接受（同现有协议 §7）。
- `http_list` / `var_get` 不回传 `$` 开头的敏感值。
- URL 强制 `https`（`http_service` 已支持 TLS）；设备只做客户端，**不开服务端**，
  不接受入站 HTTP（安全面为零暴露）。

## 4. 页面模板与行内占位符 —— 文本动态化（方案 B）

### 4.1 模板格式

纯文本 + 占位符，`\n` 分行，设备按 5×7 字体自动排版：

```
今日Token用量
输入: {{in_tok}}  输出: {{out_tok}}
账户余额: {{balance}} 元
{{room}} 教室大屏
```

### 4.2 占位符语法（回答"加特殊字符"的疑问）

| 写法 | 含义 |
|------|------|
| `{{name}}` | 替换为变量 `name` 的当前值；变量不存在则渲染为空（并打日志） |
| `{{name:>6}}` | 右对齐宽度 6（可选，第一版不实现，语法先占位） |
| `{{name:#red}}` | 该占位符用红色渲染（占用 red 平面，简单可行，建议第一版就做） |
| `\{\{` | 转义：正文真要显示 `{{` 时用 |

> 不采用"单个特殊字符"（如 `@1@`）方案：单字符标记与正文冲突概率高、
> 无法表达参数、可读性差。`{{...}}` 语法自描述、易解析（状态机即可）、与 JSON 无冲突。

### 4.3 传输命令（解决 BLE 512 字节限制）

模板可能超 512B，采用三段式分块传输：

```json
{"cmd":"page_begin","size":1024,"crc16":"1A2B"}     // 声明总长与CRC
← {"cmd":"page_begin","status":"ok"}
{"cmd":"page_chunk","seq":0,"data":"今日Token用量\n输入: {{in_tok}}..."}   // data ≤ 400B(转义后)
← {"cmd":"page_chunk","status":"ok","seq":0}
{"cmd":"page_end"}
← {"cmd":"page_end","status":"ok"}                  // 校验长度+CRC，通过则存NVS("page")
```

- CRC16-CCITT，`crc16` 十六进制字符串（大小写不敏感）。
- 校验失败回 `ERR_BAD_CRC`，App 重发；**旧模板保留不动**（先收完整再替换，绝不出现半页）。
- `data` 是普通 JSON 字符串，`\n` 等由 JSON 转义承担，不需要额外编码。

### 4.4 布局规则

- 起始 (2,2)，行高 9px（7px 字高 + 2 行距），行宽超 400-4 自动截断打 `>`。
- 模板行数超 33 行（300/9）截断。
- 部件区域与文本 **不自动避让**——重叠由前端排版负责，设备只保证部件画在文本之上
  （部件后画，覆盖文本像素）。

## 5. 图表部件 —— 图形动态化（方案 C，含位置控制）

### 5.1 部件定义命令

```json
{"cmd":"widget_set",
 "id":"w1",
 "type":"line",            // line|bar|donut|text|progress
 "x":20,"y":180,"w":360,"h":110,   // 左上角坐标 + 宽高，px，设备校验 0≤x, x+w≤400 同理 y
 "var":"tok_d1",           // 数据源：变量名
 "count":7,                // 读取 var 前缀 tok_d1..tok_d7？——否，见下"数据源格式"
 "color":"black",          // black|red（red 只用于强调元素）
 "title":"近7日用量"}
← {"cmd":"widget_set","status":"ok"}
{"cmd":"widget_del","id":"w1"}
{"cmd":"widget_list"}      // 回传全部部件定义
```

### 5.2 数据源格式（重要设计点）

单值变量表达不了序列。约定：**序列型变量 = 逗号分隔的数值串**，
由 `http_set` 的 `extract` 抽出后拼接（内置槽 `zhipu_usage` 已按此产出），如：

```
tok_series = "1024,2333,890,4096,512,777,2048"
```

部件按 `var` 取该串，逗号切分、`atoi` 转数值，缺失/非法段按 0 处理。
`count` 表示最多取前 N 个点。

### 5.3 各类型渲染约定（设备端像素级定义，前端照此排版）

| type | 渲染方式 |
|------|----------|
| `line` | 数据归一化到 h 高度，相邻点直线连接（Bresenham，黑），末点画 3×3 实心块（红），基线 1px |
| `bar` | 等宽柱，柱间 2px，柱体黑、最高柱红；底部基线 |
| `donut` | 圆环（中点圆算法两圈），按数值占比分段，占比最大段红色，其余黑色；中心显示总值文本 |
| `text` | 单行文本，同占位符渲染（用于在任意坐标放一行字，弥补模板自动排版的不灵活） |
| `progress` | 外框 + 按百分比填充条；填充黑色，≥80% 时红色 |

坐标控制总结：**前端下发绝对像素坐标 x,y,w,h，设备负责边界校验与裁剪**
（越界部件整体拒绝，回 `ERR_INVALID_ARG`，不做部分渲染）。屏幕尺寸经 `info` 命令
扩展字段 `w`/`h` 下发给 App，前端据此排版。

## 6. 渲染与刷新策略

```
page_show 触发后：
 1. despi_c02_clear()           → 全白
 2. 逐行绘制模板（替换占位符）   → 黑/红
 3. 按 widget 定义逐个渲染       → 黑/红
 4. despi_c02_refresh()          → 15~22s 阻塞，期间 http_call/widget_set 回 ERR_BUSY
```

- `page_show` 本身也走工作任务：先回 `ok`，刷新完成后发
  `{"status":"event","event":"page_shown","elapsed_ms":18500}`。
- **刷新策略默认手动**：只有 `page_show`（或槽 `on_done:"page_show"`）才刷屏。
  e-paper 全刷 15~22s 且影响寿命，绝不做"数据一到就刷"；App 端自己编排
  `http_call → page_show` 的节奏（建议 ≥ 5 分钟一次）。
- 无模板无部件时 `page_show` 等价于清屏。

## 7. 存储布局汇总（NVS）

| namespace | 键 | 内容 | 大小上限 |
|-----------|----|------|---------|
| `vars`    | 变量名 | 字符串值（`$` 前缀=敏感） | 32 个 × 256B |
| `slots`   | 槽名 | 槽配置 JSON 串 | 8 个 × 512B |
| `page`    | `tpl` / `crc` | 模板文本 + CRC | 2KB |
| `page`    | `widget_<n>` | 部件定义 JSON 串 | 8 个 × 128B |

> 2MB flash、自定义分区表下 NVS 分区需确认 ≥ 8KB 余量；不够则加大 `nvs` 分区（partitions.csv）。

## 8. 错误码增补（追加到现有协议 §4）

| code | 含义 |
|------|------|
| `ERR_SLOT_NOT_FOUND` | 槽不存在 |
| `ERR_VAR_MISSING`    | 变量替换时引用了不存在的变量（`{{...}}` 落空且非可选项） |
| `ERR_HTTP_FAIL`      | HTTP 传输失败（超时/DNS/TLS） |
| `ERR_HTTP_STATUS`    | HTTP 状态码 ≥ 400（msg 带状态码） |
| `ERR_HTTP_PARSE`     | 响应不是合法 JSON 或 extract 路径整体失败 |
| `ERR_BAD_CRC`        | page 分块校验失败 |
| `ERR_PAGE_SEQ`       | page_chunk 序号不连续 |
| `ERR_NO_AUTH`        | 内置槽需要 `$zhipu_key` 但未 `auth_set` |

## 9. 端到端示例（大屏最终形态）

```
1. 配网（现有流程）wifi_set → wifi_connect
2. auth_set {"key":"id.secret"}
3. http_call {"slot":"zhipu_token"}           → $zhipu_token 就绪
4. page_begin/chunk/end 传模板：
     "智谱Token监控\n余额: {{balance}} 元\n"
5. widget_set line  w1 (20,180,360,110) var=tok_series count=7 title=近7日
   widget_set donut w2 (280,20,110,110) var=model_ratio        （预留）
6. http_call {"slot":"zhipu_usage"}            → balance/tok_series 就绪
7. page_show                                   → 事件 page_shown
此后每天定时：http_call zhipu_usage → page_show，两步完成数据+刷新
```

## 10. 预留（本文不定稿，列备忘）

- `img_set`：整图/局部位图直传（方案 A 残留价值：自定义 logo），需分包+CRC，另立文档。
- 部件动画/局部刷新：SSD1680 支持部分刷新，但当前控制器序列为全刷，暂不涉及。
- `time_set` / NTP：模板若要显示时间需本地时钟，另议。
- 多页面（page id 切换）：当前单页够用，协议字段已留 `page` 扩展位。

## 11. 实施顺序建议

| 阶段 | 内容 | 依赖 |
|------|------|------|
| P1 | vars + auth_set + 内置 zhipu_token + http_set/http_call（含 extract） | http_service（已有）、NVS |
| P2 | page 三段式传输 + 占位符渲染 + page_show | P1 |
| P3 | widget 五种渲染器 + widget_set/list/del | P2 |
| P4 | 内置 zhipu_usage、on_done 联动、文档定稿回写 bluetooth-communication-protocol.md | P3 |

P1+P2 即可演示"一条指令拉数据→上屏"；P3 才涉及图表像素工作量。

## 12. 待你确认的问题（文档评审清单）

1. 敏感值约定（`$` 前缀）是否接受？还是所有变量都可 `var_get`？
2. 模板 2KB / 部件 8 个 / 变量 32 个 的上限是否符合预期场景？
3. 图表首发五种（line/bar/donut/text/progress）够不够？饼图以 donut（环形）形式实现是否可接受
   （实心扇形填充在无多边形填充库的 1bpp 帧缓冲上代价高）？
4. `on_done` 自动刷屏保留还是砍掉（15~22s 阻塞 + 屏幕寿命）？
5. 位置控制最终确认：**前端传绝对像素坐标**（方案 C）——若你更想要"九宫格/网格槽位"
   这类简化排版，也可以改成 `col,row,cs,rs` 网格制，像素制更自由、网格制更省事，二选一。
