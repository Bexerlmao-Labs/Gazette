/**
 * 画布组件库 —— 左侧组件库的数据与渲染核心。
 *
 * 组件的使用方式：
 *  - 点击 → 预览（ComponentPreviewModal 用 renderToCells 渲染）
 *  - 拖拽/放置 → 成为画布上的「放置组件」图层，随时可拖动、拖角改大小、编辑文本，
 *    内容实时叠加渲染到画布，导出/推送时合并进像素数据；没有落定步骤。
 *
 * 自定义组件由开发者以插件方式注册（plugins.ts 里调 registerComponent），不提供用户侧创建入口。
 */

import { useDisplayStore } from '@/stores/display'
import { ensureFontLoaded, textToBuffer } from './font'
import { compactNum, microToBuffer } from './micro-font'
import { resolveTemplate } from './variables'

export type LibKind = 'text' | 'datetime' | 'icon' | 'qr' | 'line' | 'rect' | 'chart' | 'pie'

export interface LibComponent {
  /** 内置组件为固定 id；插件组件建议 `plugin:<名>` */
  id: string
  name: string
  desc: string
  /** PixelIcon 名称 */
  icon: string
  /** 组件初始尺寸（画布像素），放置后可拖拽调整 */
  w: number
  h: number
  kind: LibKind
  /** 文本模板，支持 {变量} 占位（展示时用虚拟示例内容） */
  template?: string
  attrs: Record<string, string>
  /** 插件组件子目录名：组件库按此折叠分组（如「GLM Token 用量」） */
  group?: string
  /** 需要在编辑时填入数据源 API Key（如 GLM/DeepSeek token 组件） */
  needsApiKey?: boolean
}

/** 放置在画布上的组件实例（图层，可随时移动/缩放/编辑，内容实时叠加到画布） */
export interface PlacedComponent {
  uid: string
  /** 组件定义快照（编辑文本直接改这里的 template/attrs） */
  comp: LibComponent
  x: number
  y: number
  w: number
  h: number
}

/* ------------------------------------------------------------- 内置组件 */
/** strftime 子集：%H %M %S %d %m %Y */
function strftime(fmt: string, d: Date): string {
  const p = (n: number) => String(n).padStart(2, '0')
  return fmt
    .replace(/%H/g, p(d.getHours()))
    .replace(/%M/g, p(d.getMinutes()))
    .replace(/%S/g, p(d.getSeconds()))
    .replace(/%d/g, p(d.getDate()))
    .replace(/%m/g, p(d.getMonth() + 1))
    .replace(/%Y/g, String(d.getFullYear()))
}

/* ------------------------------------------------------------- 内置组件 */

export const BUILTIN_COMPONENTS: LibComponent[] = [
  {
    id: 'text',
    name: '文本',
    desc: '文本，放置后可编辑内容',
    icon: 'pen',
    w: 110,
    h: 16,
    kind: 'text',
    template: '你好',
    attrs: {},
  },
  {
    id: 'datetime',
    name: '时间日期',
    desc: '当前时间，%H:%M 等格式；放置后可编辑格式',
    icon: 'spark',
    w: 56,
    h: 16,
    kind: 'datetime',
    attrs: { format: '%H:%M' },
  },
  {
    id: 'icon',
    name: '图标',
    desc: '天气图标占位；云端渲染时按 {weather.icon} 从图标集取图',
    icon: 'image',
    w: 12,
    h: 12,
    kind: 'icon',
    attrs: {},
  },
  {
    id: 'qr',
    name: '二维码',
    desc: '二维码（画布上为示意图案，云端渲染为真实码点）；放置后可编辑链接',
    icon: 'code',
    w: 20,
    h: 20,
    kind: 'qr',
    template: 'https://bexerlmao.cc',
    attrs: {},
  },
  {
    id: 'line',
    name: '直线',
    desc: '装饰 / 分隔线',
    icon: 'rect',
    w: 40,
    h: 2,
    kind: 'line',
    attrs: { thickness: '1' },
  },
  {
    id: 'rect',
    name: '矩形',
    desc: '矩形 / 色块，可描边或实心',
    icon: 'rect',
    w: 24,
    h: 12,
    kind: 'rect',
    attrs: { fill: '0' },
  },
  {
    id: 'chart',
    name: '折线图',
    desc: '序列数据图（画布上为样例曲线，云端按数据集栅格化；标题/轴含义/点标注可配）',
    icon: 'screen',
    w: 120,
    h: 72,
    kind: 'chart',
    attrs: {
      title: '折线图',
      'title-pos': 'top',
      'x-label': '月份',
      'y-label': 'tokens',
      'x-ticks': '1',
      'point-labels': '3',
    },
  },
]

/* ------------------------------------------------------------- 插件注册 */

const pluginComponents: LibComponent[] = []

/**
 * 插件式注册自定义组件（开发者在 plugins.ts 中调用，不出现在用户界面）。
 * id 冲突时忽略后注册的。
 */
export function registerComponent(def: LibComponent) {
  const exists = [...BUILTIN_COMPONENTS, ...pluginComponents].some((c) => c.id === def.id)
  if (exists) {
    console.warn(`[组件库] 组件 id 已存在，忽略注册: ${def.id}`)
    return
  }
  pluginComponents.push({ ...def, attrs: { ...def.attrs } })
}

export function listComponents(): LibComponent[] {
  return [...BUILTIN_COMPONENTS, ...pluginComponents]
}

export function getLibComponent(id: string): LibComponent | undefined {
  return listComponents().find((c) => c.id === id)
}

/* ------------------------------------------------------------- 渲染 */

/** 在离屏 canvas 上按组件种类绘制（1 canvas 像素 = 1 画布格子） */
function drawComponent(ctx: CanvasRenderingContext2D, comp: LibComponent) {
  const w = comp.w
  const h = comp.h
  ctx.fillStyle = '#000000'
  ctx.strokeStyle = '#000000'
  ctx.lineWidth = 1

  /**
   * 点阵文字：按「完全容纳」进组件框的整数倍放大（1x/2x/3x…），
   * 小于 1x 时按目标像素覆盖率面积采样缩小 —— 任意尺寸下笔画都保持锐利。
   */
  /**
   * 点阵文字：按「完全容纳」进目标框的整数倍放大（1x/2x/3x…），
   * 小于 1x 时按目标像素覆盖率面积采样缩小 —— 任意尺寸下笔画都保持锐利。
   * 可传入子区域（标题栏等局部绘制）。
   */
  const drawText = (text: string, ox0 = 0, oy0 = 0, tw = w, th = h) => {
    const buf = textToBuffer(text)
    if (!buf.width || !buf.height) return
    const raw = Math.min(tw / buf.width, th / buf.height)
    const s = raw >= 1 ? Math.floor(raw) : raw
    if (s <= 0) return
    const ox = ox0 + Math.round((tw - buf.width * s) / 2)
    const oy = oy0 + Math.round((th - buf.height * s) / 2)

    for (let y = Math.max(0, Math.floor(oy0)); y < Math.min(h, oy0 + th); y++) {
      const sy0 = (y - oy) / s
      const sy1 = sy0 + 1 / s
      const row0 = Math.max(0, Math.floor(sy0))
      const row1 = Math.min(buf.height, Math.ceil(sy1))
      if (row0 >= buf.height) break
      for (let x = Math.max(0, Math.floor(ox0)); x < Math.min(w, ox0 + tw); x++) {
        const sx0 = (x - ox) / s
        const sx1 = sx0 + 1 / s
        const col0 = Math.max(0, Math.floor(sx0))
        const col1 = Math.min(buf.width, Math.ceil(sx1))
        if (col0 >= buf.width) break

        // 目标像素覆盖的源格区域面积加权采样
        let cov = 0
        let area = 0
        for (let sy = row0; sy < row1; sy++) {
          const ovh = Math.min(sy1, sy + 1) - Math.max(sy0, sy)
          if (ovh <= 0) continue
          const row = buf.rows[sy]
          for (let sx = col0; sx < col1; sx++) {
            const ovw = Math.min(sx1, sx + 1) - Math.max(sx0, sx)
            if (ovw <= 0) continue
            area += ovw * ovh
            if (row[sx] === '#') cov += ovw * ovh
          }
        }
        if (area > 0 && cov / area > 0.5) ctx.fillRect(x, y, 1, 1)
      }
    }
  }

  /**
   * 主字库 1x 点阵绘制（不缩放，align：L 左对齐 / R 右对齐；ox 为左/右端，oy 为顶端）。
   * 图表文字只用 1x，预览与云端渲染完全一致，任何尺寸不发糊。
   */
  const drawPx = (text: string, ox: number, oy: number, align: 'L' | 'R') => {
    const buf = textToBuffer(text)
    if (!buf.width || !buf.height) return
    const px = align === 'R' ? ox - buf.width : ox
    for (let y = 0; y < buf.height; y++) {
      const row = buf.rows[y]
      for (let x = 0; x < buf.width; x++) {
        if (row[x] === '#') ctx.fillRect(px + x, oy + y, 1, 1)
      }
    }
  }

  /** 3x5 微字库数字绘制（align：L / R / C 居中） */
  const drawMicro = (text: string, ox: number, oy: number, align: 'L' | 'R' | 'C') => {
    const buf = microToBuffer(text)
    if (!buf.width) return
    const px =
      align === 'R' ? ox - buf.width : align === 'C' ? ox - Math.floor(buf.width / 2) : ox
    for (let y = 0; y < buf.height; y++) {
      const row = buf.rows[y]
      for (let x = 0; x < buf.width; x++) {
        if (row[x] === '#') ctx.fillRect(px + x, oy + y, 1, 1)
      }
    }
  }

  switch (comp.kind) {
    case 'text':
      // {变量} 在设计视图展示为虚拟示例内容，编辑态保留变量写法
      drawText(resolveTemplate(comp.template ?? comp.name))
      break
    case 'datetime':
      drawText(strftime(comp.attrs.format || '%H:%M', new Date()))
      break
    case 'line':
      ctx.fillRect(0, 0, w, Math.max(1, Math.min(h, Number(comp.attrs.thickness) || 1)))
      break
    case 'rect': {
      if (comp.attrs.fill === '1') {
        ctx.fillRect(0, 0, w, h)
      } else {
        ctx.fillRect(0, 0, w, 1)
        ctx.fillRect(0, h - 1, w, 1)
        ctx.fillRect(0, 0, 1, h)
        ctx.fillRect(w - 1, 0, 1, h)
      }
      break
    }
    case 'icon': {
      // 天气图标占位：太阳（圆 + 光芒）
      const cx = w / 2
      const cy = h / 2
      const r = Math.min(w, h) / 4
      ctx.beginPath()
      ctx.arc(cx, cy, r, 0, Math.PI * 2)
      ctx.stroke()
      for (let i = 0; i < 8; i++) {
        const a = (Math.PI / 4) * i
        ctx.beginPath()
        ctx.moveTo(cx + Math.cos(a) * (r + 1), cy + Math.sin(a) * (r + 1))
        ctx.lineTo(cx + Math.cos(a) * (r + 2.5), cy + Math.sin(a) * (r + 2.5))
        ctx.stroke()
      }
      break
    }
    case 'chart': {
      // 折线图（云端按数据集真实渲染，两端同一版式；文字一律 1x 点阵，预览=设备效果且不发糊）：
      // - 顶行：标题(左，主字库) + y 轴含义(右，主字库) + y 上限(右端，3x5 微字库)；
      // - 绘图区：虚线网格 + 实线基线 + 折线 + 2x2 数据点；点标注按 point-labels 画 token 用量；
      // - 底行：x 轴含义(左，主字库) + 刻度(微字库，对齐数据点；标明含义后去「月」) + y 下限(右端)；
      // - 标题位置 title-pos=top/bottom（用户可选，bottom 时画在底行下方）；
      // - 太矮/太窄时自动降级：去标题 → 去轴含义/刻度 → 只留上下限 → 纯图形。
      const ink = comp.attrs.color === 'red' ? '#e4574c' : '#000000'
      const series = [3, 5, 4, 7, 6, 9, 8, 11, 10, 13]
      const yMax = Math.max(...series)
      const yMin = Math.min(...series)
      const yMaxS = compactNum(yMax)
      const yMinS = compactNum(yMin)

      const titleRaw = comp.attrs.title ? String(comp.attrs.title) : null
      const hasXLabel = !!comp.attrs['x-label']
      const titleBottom = comp.attrs['title-pos'] === 'bottom'
      const MH = 5

      let titleBuf = titleRaw ? textToBuffer(titleRaw) : null
      let xlBuf = hasXLabel ? textToBuffer(String(comp.attrs['x-label'])) : null
      let ylBuf = comp.attrs['y-label'] ? textToBuffer(String(comp.attrs['y-label'])) : null

      // 标题太宽放不下 → 去标题（绝不缩小，避免发糊）
      if (titleBuf && !titleBottom) {
        const rightW = microToBuffer(yMaxS).width + 2 + (ylBuf?.width ?? 0)
        if (titleBuf.width > w - rightW - 4) titleBuf = null
      }
      const titleH = titleBuf?.height ?? 0
      let topBand = Math.max(titleBottom ? 0 : titleH, ylBuf?.height ?? 0, MH)
      let bottomBand = Math.max(xlBuf?.height ?? 0, MH)
      let titleBottomH = titleBottom && titleBuf ? titleH : 0
      let plotTop = topBand + 1
      let plotBottom = h - 1 - bottomBand - titleBottomH
      if (plotBottom - plotTop < 4) {
        // 太矮：去标题/轴含义，仅保留上下限（微字库）；再不够则纯图形
        titleBuf = null
        xlBuf = null
        ylBuf = null
        topBand = MH
        bottomBand = MH
        titleBottomH = 0
        plotTop = topBand + 1
        plotBottom = h - 1 - bottomBand
        if (plotBottom - plotTop < 4) {
          topBand = 0
          bottomBand = 0
          plotTop = 1
          plotBottom = h - 1
        }
      }
      const plotH = plotBottom - plotTop

      // 顶行：标题(左) + y 轴含义与上限(右，底线对齐)
      if (!titleBottom && titleBuf) drawPx(titleRaw!, 0, topBand - titleH, 'L')
      if (ylBuf)
        drawPx(
          String(comp.attrs['y-label']),
          w - microToBuffer(yMaxS).width - 2 - ylBuf.width,
          topBand - ylBuf.height,
          'L',
        )
      drawMicro(yMaxS, w, topBand - MH, 'R')

      // 水平虚线网格 + 底部实线基线
      const fr = plotH >= 16 ? [0.25, 0.5, 0.75] : [0.5]
      for (const f of fr) {
        const gy = plotTop + Math.round(plotH * f)
        for (let px = 0; px < w; px += 2) ctx.fillRect(px, gy, 1, 1)
      }
      ctx.fillRect(0, plotBottom, w, 1)

      // 折线 + 2x2 数据点
      const pad = 2
      const span = Math.max(1, yMax - yMin)
      const px_ = (i: number) => pad + (i * (w - pad * 2)) / (series.length - 1)
      const py_ = (v: number) => plotTop + (1 - (v - yMin) / span) * (plotH - 2)
      ctx.strokeStyle = ink
      ctx.fillStyle = ink
      ctx.beginPath()
      series.forEach((v, i) => {
        const x_ = px_(i)
        const y_ = py_(v)
        if (i === 0) ctx.moveTo(x_, y_)
        else ctx.lineTo(x_, y_)
      })
      ctx.stroke()
      series.forEach((v, i) => ctx.fillRect(Math.round(px_(i)) - 1, Math.round(py_(v)) - 1, 2, 2))

      // 点标注（token 用量）：none / 每 3 个点 / 每个点；过密自动抽稀
      const pl = comp.attrs['point-labels'] ?? 'none'
      if (pl !== 'none') {
        const step0 = pl === 'all' ? 1 : 3
        const need = microToBuffer(yMaxS).width + 3
        const gap = (w - pad * 2) / (series.length - 1)
        let step = step0
        while (step * gap < need && step + step0 <= series.length) step += step0
        for (let i = 0; i < series.length; i += step) {
          drawMicro(
            compactNum(series[i]),
            Math.round(px_(i)),
            Math.round(py_(series[i])) - MH - 2,
            'C',
          )
        }
      }

      // 底行：x 轴含义(左) + 刻度(微字库，对齐数据点，避开两端) + y 下限(右)
      const bandTop = plotBottom + 2
      if (xlBuf) drawPx(String(comp.attrs['x-label']), 0, bandTop + bottomBand - xlBuf.height, 'L')
      const hasTicks = !!comp.attrs['x-ticks']
      const ticks = hasTicks ? (hasXLabel ? ['1', '6', '12'] : ['1月', '6月', '12月']) : []
      if (ticks.length) {
        const leftEdge = xlBuf ? xlBuf.width + 4 : 0
        const rightEdge = w - microToBuffer(yMinS).width - 4
        if (rightEdge - leftEdge > 10) {
          ticks.forEach((t, i) => {
            const idx = Math.round((i * (series.length - 1)) / (ticks.length - 1))
            const bx = Math.round(px_(idx))
            const tW = microToBuffer(t).width
            const lx = Math.max(leftEdge + tW / 2, Math.min(bx, rightEdge - tW / 2))
            drawMicro(t, Math.round(lx), bandTop + bottomBand - MH, 'C')
          })
        }
      }
      drawMicro(yMinS, w, bandTop + bottomBand - MH, 'R')

      // 标题在下：单独一行
      if (titleBottom && titleBuf) drawPx(titleRaw!, 0, h - titleH, 'L')
      break
    }
    case 'pie': {
      // 饼图（云端按数据集真实渲染，两端同一版式；文字一律 1x 点阵 → 不发糊）：
      // - 标题固定顶部：主字库 1x + 下划线（放不下自动去标题，绝不分数缩放）；
      // - 圆环设计：扇区填充 + 内圈挖空，扇区间 2° 白隙；
      // - 占比 ≥12% 的扇区在圆外用微字库标百分比：左右分侧 + 垂直错开 + 引线连到扇区，
      //   字不重叠、不压进扇区；
      // - 组件太小放不下标注 → 只画圆环；全零/空缺 → 外圈 + 「无数据」。
      const ink = comp.attrs.color === 'red' ? '#e4574c' : '#000000'
      const values = [6, 3, 2]
      const total = values.reduce((a, b) => a + b, 0)

      const titleRaw = comp.attrs.title ? String(comp.attrs.title) : null
      let titleBuf = titleRaw ? textToBuffer(titleRaw) : null
      if (titleBuf && titleBuf.width > w) titleBuf = null // 太宽 → 去标题
      let cy0 = 0
      if (titleBuf && titleRaw) {
        drawPx(titleRaw, 0, 0, 'L')
        ctx.fillRect(0, titleBuf.height, w, 1) // 下划线
        cy0 = titleBuf.height + 1
      }
      const areaH = h - cy0
      const MARGIN = microToBuffer('100%').width + 10
      // 半径：左右需留标注边距，上下只需 2px（标注沿左右两侧分布）
      let r = Math.max(4, Math.min(Math.floor(w / 2) - MARGIN, Math.floor(areaH / 2) - 2))
      const labelsOn = r >= 8
      if (!labelsOn) r = Math.max(2, Math.floor(Math.min(w, areaH) / 2) - 1)
      const cx = w / 2
      const cy = cy0 + areaH / 2
      const ring = Math.max(3, Math.round(r / 3))
      const r0 = Math.max(1, r - ring)

      // 扇区：从 12 点方向顺时针，2° 白隙（与云端 fillArc 同一方向）
      ctx.fillStyle = ink
      let ang = 0
      for (const v of values) {
        const sweep = (v / total) * 360
        if (sweep >= 3) {
          ctx.beginPath()
          ctx.moveTo(cx, cy)
          ctx.arc(
            cx,
            cy,
            r,
            ((ang - 90 + 1) * Math.PI) / 180,
            ((ang - 90 + sweep - 1) * Math.PI) / 180,
          )
          ctx.closePath()
          ctx.fill()
        }
        ang += sweep
      }
      // 内圈挖空成环（白 = 透明格，设备上即白底）+ 内外圈描边
      ctx.fillStyle = '#ffffff'
      ctx.beginPath()
      ctx.arc(cx, cy, r0, 0, Math.PI * 2)
      ctx.fill()
      ctx.strokeStyle = ink
      ctx.lineWidth = 1
      ctx.beginPath()
      ctx.arc(cx, cy, r, 0, Math.PI * 2)
      ctx.stroke()
      ctx.beginPath()
      ctx.arc(cx, cy, r0, 0, Math.PI * 2)
      ctx.stroke()

      if (!labelsOn) break

      // 圆外百分比标注（微字库）：左右分侧 + 同侧垂直错开，引线连到扇区中点
      const labeled: { mid: number; text: string }[] = []
      ang = 0
      for (const v of values) {
        const sweep = (v / total) * 360
        if (v / total >= 0.12) {
          labeled.push({
            mid: ((ang + sweep / 2) * Math.PI) / 180,
            text: Math.round((v / total) * 100) + '%',
          })
        }
        ang += sweep
      }
      const lineH = 5 + 2
      const side: number[] = labeled.map((l) => (Math.sin(l.mid) >= 0 ? 1 : 0))
      const prefY = labeled.map(
        (l) => cy - Math.cos(l.mid) * (r + 3) - lineH / 2,
      )
      for (const s of [1, 0]) {
        const list = labeled.map((_, i) => i).filter((i) => side[i] === s)
        list.sort((a, b) => prefY[a] - prefY[b])
        let prevBottom = cy0 - 1
        for (const i of list) {
          let top = Math.max(prefY[i], prevBottom + 1)
          top = Math.min(top, cy0 + areaH - lineH)
          prefY[i] = top
          prevBottom = top + lineH - 1
        }
      }
      labeled.forEach((l, i) => {
        const yc = prefY[i] + Math.floor(5 / 2)
        const ex = side[i] ? cx + r + 2 : cx - r - 2
        const x0 = Math.round(cx + Math.sin(l.mid) * r)
        const y0 = Math.round(cy - Math.cos(l.mid) * r)
        ctx.fillStyle = ink // 内圈挖空后 fillStyle 变白，引线前恢复墨水色
        // 引线：逐点描画（避免 canvas 抗锯齿灰阶）
        const steps = Math.max(Math.abs(ex - x0), Math.abs(yc - y0), 1)
        for (let t = 0; t <= steps; t++) {
          ctx.fillRect(
            Math.round(x0 + ((ex - x0) * t) / steps),
            Math.round(y0 + ((yc - y0) * t) / steps),
            1,
            1,
          )
        }
        drawMicro(l.text, side[i] ? ex + 3 : ex - 3, prefY[i], side[i] ? 'L' : 'R')
      })
      break
    }
    case 'qr': {
      // 示意二维码：三个定位角 + 由模板决定的伪随机模块
      const m = Math.min(w, h)
      const modules = Math.max(8, Math.floor(m / 2))
      const cell = m / modules
      const inFinder = (mx: number, my: number) =>
        (mx < 4 && my < 4) || (mx >= modules - 4 && my < 4) || (mx < 4 && my >= modules - 4)
      const drawFinder = (gx: number, gy: number) => {
        ctx.fillRect(gx * cell, gy * cell, cell * 3, cell * 3)
        ctx.save()
        ctx.fillStyle = '#ffffff'
        ctx.fillRect((gx + 1) * cell, (gy + 1) * cell, cell, cell)
        ctx.restore()
        ctx.fillStyle = '#000000'
      }
      drawFinder(0, 0)
      drawFinder(modules - 3, 0)
      drawFinder(0, modules - 3)

      // 简单种子伪随机
      let seed = 0
      for (const ch of comp.template ?? comp.id) seed = (seed * 31 + ch.charCodeAt(0)) | 0
      const rand = () => {
        seed = (seed * 1103515245 + 12345) | 0
        return ((seed >>> 16) & 0xffff) / 0xffff
      }
      for (let my = 0; my < modules; my++) {
        for (let mx = 0; mx < modules; mx++) {
          if (inFinder(mx, my) || rand() < 0.5) continue
          ctx.fillRect(mx * cell, my * cell, Math.ceil(cell), Math.ceil(cell))
        }
      }
      break
    }
  }
}

/**
 * 渲染组件为格子图案：返回长度 w*h 的字符串，'#' = 墨水色像素，'.' = 透明。
 * 透明像素烙印到画布时不会覆盖已有内容。
 */
export function renderToCells(comp: LibComponent): string {
  const w = Math.max(1, Math.round(comp.w))
  const h = Math.max(1, Math.round(comp.h))
  const canvas = document.createElement('canvas')
  canvas.width = w
  canvas.height = h
  const ctx = canvas.getContext('2d', { willReadFrequently: true })
  if (!ctx) return '.'.repeat(w * h)

  ctx.fillStyle = '#ffffff'
  ctx.fillRect(0, 0, w, h)
  drawComponent(ctx, { ...comp, w, h })

  const data = ctx.getImageData(0, 0, w, h).data
  let out = ''
  for (let i = 0; i < w * h; i++) {
    const r = data[i * 4]
    const g = data[i * 4 + 1]
    const b = data[i * 4 + 2]
    // 红色像素（图表序列可配置彩色）：r 明显大于 g/b → 'R'
    if (r >= 120 && r > g + 40 && r > b + 40) {
      out += 'R'
    } else {
      const lum = 0.299 * r + 0.587 * g + 0.114 * b
      out += lum < 150 ? '#' : '.'
    }
  }
  return out
}

/* ------------------------------------------------------------- 放置组件 */

let placedSeq = 0

/** 文本类内容在 1x 点阵下的实际尺寸（画布像素；{变量} 按虚拟示例内容计算） */
export function textContentSize(comp: LibComponent): { w: number; h: number } | null {
  const text =
    comp.kind === 'datetime'
      ? strftime(comp.attrs.format || '%H:%M', new Date())
      : comp.kind === 'text'
        ? resolveTemplate(comp.template ?? '')
        : comp.template ?? ''
  const buf = textToBuffer(text)
  if (!buf.width || !buf.height) return null
  return { w: buf.width, h: buf.height }
}

/** 把组件放到画布上（成为可随时拖动/缩放/编辑的图层）；
 *  文本/时间按内容自适应：取能放进画布的最大整数倍（≤3x），保证点阵清晰可读；
 *  图表按 1x 设计稿放置（缩放时同样按整数倍限制，见 chartDesignSize） */
export async function placeComponent(comp: LibComponent, ox: number, oy: number) {
  await ensureFontLoaded()
  const store = useDisplayStore()
  let w = comp.w
  let h = comp.h
  if (comp.kind === 'text' || comp.kind === 'datetime') {
    const size = textContentSize(comp)
    if (size) {
      const s = Math.max(
        1,
        Math.min(3, Math.floor(Math.min(store.width / size.w, store.height / size.h))),
      )
      w = Math.min(size.w * s + 2, store.width)
      h = Math.min(size.h * s + 2, store.height)
    }
  } else if (comp.kind === 'chart' || comp.kind === 'pie') {
    const d = comp.kind === 'pie' ? pieDesignSize(comp) : chartDesignSize(comp)
    w = Math.min(Math.max(4, d.w), store.width)
    h = Math.min(Math.max(4, d.h), store.height)
  }
  w = Math.min(Math.max(4, Math.round(w)), store.width)
  h = Math.min(Math.max(4, Math.round(h)), store.height)
  const x = Math.max(0, Math.min(Math.round(ox), store.width - w))
  const y = Math.max(0, Math.min(Math.round(oy), store.height - h))
  store.addPlaced({
    uid: `pc-${Date.now().toString(36)}-${placedSeq++}`,
    comp: { ...comp, attrs: { ...comp.attrs } },
    x,
    y,
    w,
    h,
  })
}

/** 放置组件的当前点阵图案（透明像素不覆盖下层内容） */
export function placedPattern(pc: PlacedComponent): string {
  return renderToCells({ ...pc.comp, w: pc.w, h: pc.h })
}

/** 文本类放置组件：内容在当前框内连 1x 都放不下时，把框扩大到刚好容纳（避免降采样发糊） */
export function fitPlacedText(pc: PlacedComponent) {
  const store = useDisplayStore()
  if (pc.comp.kind !== 'text' && pc.comp.kind !== 'datetime') return
  const size = textContentSize(pc.comp)
  if (!size) return
  const s = Math.floor(Math.min(pc.w / size.w, pc.h / size.h))
  if (s < 1) {
    pc.w = Math.min(Math.max(4, size.w + 2), store.width - pc.x)
    pc.h = Math.min(Math.max(4, size.h + 2), store.height - pc.y)
  }
}

/**
 * 折线图 1x 最小尺寸：顶行/底行文字（主字库 1x + 微字库数字）放得下 + 绘图区保底 CHART_PLOT_MIN。
 * 文字一律 1x 不缩放（预览=设备效果），框更小时自动降级（去标题/轴含义→纯图形）。
 */
const CHART_PLOT_MIN = 36

export function chartDesignSize(comp: LibComponent): { w: number; h: number } {
  const titleBuf = comp.attrs.title ? textToBuffer(String(comp.attrs.title)) : null
  const ylBuf = comp.attrs['y-label'] ? textToBuffer(String(comp.attrs['y-label'])) : null
  const xlBuf = comp.attrs['x-label'] ? textToBuffer(String(comp.attrs['x-label'])) : null
  const MH = 5
  const titleBottom = comp.attrs['title-pos'] === 'bottom'
  const yMaxW = microToBuffer('12.5k').width
  const topBand = Math.max(titleBottom ? 0 : (titleBuf?.height ?? 0), ylBuf?.height ?? 0, MH)
  const bottomBand = Math.max(xlBuf?.height ?? 0, MH)
  const titleBottomH = titleBottom && titleBuf ? titleBuf.height : 0
  const tickW = comp.attrs['x-ticks']
    ? microToBuffer('1').width + 4 + microToBuffer('6').width + 4 + microToBuffer('12').width
    : 0
  const wTop =
    (titleBottom ? 0 : (titleBuf?.width ?? 0)) +
    (ylBuf ? ylBuf.width + 2 + yMaxW : yMaxW) +
    8
  const wBottom = (xlBuf ? xlBuf.width + 4 : 0) + tickW + 4 + yMaxW
  return {
    w: Math.max(48, Math.ceil(wTop), Math.ceil(wBottom)),
    h: topBand + 1 + CHART_PLOT_MIN + 1 + bottomBand + titleBottomH,
  }
}

/** 饼图 1x 最小尺寸：标题行 + 圆环（左右留百分比标注 + 引线的边距） */
const PIE_R = 20

export function pieDesignSize(comp: LibComponent): { w: number; h: number } {
  const titleBuf = comp.attrs.title ? textToBuffer(String(comp.attrs.title)) : null
  const titleH = titleBuf ? titleBuf.height + 1 : 0
  const labelMargin = microToBuffer('100%').width + 10
  return { w: 2 * (PIE_R + labelMargin), h: titleH + 2 * (PIE_R + 2) }
}

/** 图表放置组件：框小于 1x 设计稿时扩大到 1x（避免文字降级发糊） */
export function fitPlacedChart(pc: PlacedComponent) {
  const store = useDisplayStore()
  if (pc.comp.kind !== 'chart' && pc.comp.kind !== 'pie') return
  const d = pc.comp.kind === 'pie' ? pieDesignSize(pc.comp) : chartDesignSize(pc.comp)
  if (pc.w < d.w || pc.h < d.h) {
    pc.w = Math.min(Math.max(4, d.w), store.width - pc.x)
    pc.h = Math.min(Math.max(4, d.h), store.height - pc.y)
  }
}

/** 把放置组件图层合并到底色网格上：返回叠加后的格子颜色数组（'R' 为红色序列像素） */
export function flattenPlaced(baseCells: string[], w: number, h: number): string[] {
  const out = baseCells.slice()
  const store = useDisplayStore()
  const ink = store.darkestColor.hex
  const red = store.palette.find((c) => c.name === '红')?.hex ?? '#e4574c'
  for (const pc of store.placedComponents) {
    const pattern = placedPattern(pc)
    for (let y = 0; y < pc.h; y++) {
      for (let x = 0; x < pc.w; x++) {
        const ch = pattern[y * pc.w + x]
        if (ch !== '#' && ch !== 'R') continue
        const gx = pc.x + x
        const gy = pc.y + y
        if (gx < 0 || gy < 0 || gx >= w || gy >= h) continue
        out[gy * w + gx] = ch === 'R' ? red : ink
      }
    }
  }
  return out
}
