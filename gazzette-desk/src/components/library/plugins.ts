/**
 * 组件插件入口 —— 开发者在这里以代码方式注册自定义组件。
 *
 * 用法：调用 registerComponent 传入一个 LibComponent 定义，
 * 组件会出现在左侧组件库的「插件组件」分组，按 group 字段折叠成子目录
 * （点击预览 / 拖拽放置 / 放置后随时拖动缩放、编辑文本，图层实时叠加渲染）。
 *
 * kind 支持的渲染类型见 library.ts 的 LibKind：
 *   text     文本模板（支持 {变量} 占位，展示时用虚拟示例内容，放置后可编辑）
 *   chart    折线图（标题/轴标签/横轴刻度可配置，画布为虚拟样例，云端实时拉取数据栅格化）
 *   pie      饼图（占比标注、空缺数据显示"无数据"）
 *
 * AI 用量组件（GLM 与 DeepSeek 完全分开，组件库分组也按平台拆为「GLM 用量」与「DeepSeek 用量」）：
 *   - needsApiKey: true → 放置后需在「数据源设置」配置对应数据源（用什么配什么）
 *   - attrs.provider    → 依赖的数据源（glm / deepseek）
 *   - 用量饼图 = 平台侧各 API Key 的用量分布（keys.pie_seq），非模型对比
 *   - 用量数据不落库，服务端每次渲染实时向平台拉取（60s 内存缓存防频控）
 */
import { registerComponent } from './library'

/* ---------------------------------------------------- GLM 用量 */

registerComponent({
  id: 'plugin:glm-overview',
  group: 'GLM 用量',
  name: 'GLM 用量总览',
  desc: 'GLM 近 7 天 token + 调用次数（{glm.usage.total_tokens} / {glm.usage.requests}）',
  icon: 'pen',
  w: 150,
  h: 16,
  kind: 'text',
  template: 'GLM {glm.usage.total_tokens} tok · {glm.usage.requests} 次',
  needsApiKey: true,
  attrs: { provider: 'glm' },
})

registerComponent({
  id: 'plugin:glm-key-pie',
  group: 'GLM 用量',
  name: 'GLM 各 Key 用量饼图',
  desc: 'GLM 平台各 API Key 的用量占比（{glm.keys.pie_seq}，平台未提供按 Key 数据时显示"无数据"）',
  icon: 'screen',
  w: 90,
  h: 58,
  kind: 'pie',
  needsApiKey: true,
  attrs: { provider: 'glm', series: 'glm.keys.pie_seq', title: 'Key 用量' },
})

registerComponent({
  id: 'plugin:glm-line-month',
  group: 'GLM 用量',
  name: 'GLM 月度折线图',
  desc: '近 12 个月用量，未使用月份填 0（{glm.usage.month_seq}，横轴为月份标签）',
  icon: 'image',
  w: 150,
  h: 72,
  kind: 'chart',
  needsApiKey: true,
  attrs: {
    provider: 'glm',
    series: 'glm.usage.month_seq',
    'x-ticks': 'glm.usage.month_labels',
    title: 'GLM 月度用量',
    'y-label': 'tokens',
    'x-label': '月份',
    'point-labels': '3',
    points: '12',
  },
})

/* ---------------------------------------------------- DeepSeek 用量 */

registerComponent({
  id: 'plugin:ds-overview',
  group: 'DeepSeek 用量',
  name: 'DS 用量总览',
  desc: 'DeepSeek 账户余额（{deepseek.balance.total}，API Key 即可查询）',
  icon: 'pen',
  w: 130,
  h: 16,
  kind: 'text',
  template: 'DS 余额 {deepseek.balance.total} 元',
  needsApiKey: true,
  attrs: { provider: 'deepseek' },
})

registerComponent({
  id: 'plugin:ds-key-pie',
  group: 'DeepSeek 用量',
  name: 'DS 各 Key 用量饼图',
  desc: 'DeepSeek 平台各 API Key 的用量占比（{deepseek.keys.pie_seq}，需平台 Cookie/账号密码方式）',
  icon: 'screen',
  w: 90,
  h: 58,
  kind: 'pie',
  needsApiKey: true,
  attrs: { provider: 'deepseek', series: 'deepseek.keys.pie_seq', title: 'Key 用量' },
})

registerComponent({
  id: 'plugin:ds-line-month',
  group: 'DeepSeek 用量',
  name: 'DS 月度折线图',
  desc: '近 12 个月用量（需平台 Cookie/账号密码方式，实时查询平台用量）',
  icon: 'image',
  w: 150,
  h: 72,
  kind: 'chart',
  needsApiKey: true,
  attrs: {
    provider: 'deepseek',
    series: 'deepseek.usage.month_seq',
    'x-ticks': 'deepseek.usage.month_labels',
    title: 'DS 月度用量',
    'y-label': 'tokens',
    'x-label': '月份',
    'point-labels': '3',
    points: '12',
  },
})
