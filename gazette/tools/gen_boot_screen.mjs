// 生成墨水屏开机「未激活」提示位图 → gazette/main/boot_screen.h
// 用法: node gazette/tools/gen_boot_screen.mjs  (在仓库任意目录执行)
// 字库: gazzette-desk/src/assets/pixel-font.json (16px 点阵, '#'=墨点)
// 输出: 每像素一字节, 0=黑 1=白 2=红, 行优先, 与 despi_c02_draw_image 一致

import { readFileSync, writeFileSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { dirname, resolve } from 'node:path'

const here = dirname(fileURLToPath(import.meta.url))
const font = JSON.parse(
  readFileSync(resolve(here, '../../gazzette-desk/src/assets/pixel-font.json'), 'utf8'),
)

const BLACK = 0
const WHITE = 1
const RED = 2

/** 渲染一行文字为像素矩阵 (rows[y][x], 值为颜色枚举) */
function renderText(text, scale, color) {
  const glyphs = [...text].map((ch) => {
    const g = font.glyphs[ch]
    if (!g) throw new Error(`字库缺少字形: ${ch}`)
    return g
  })
  const gap = 2 * scale // 字间距
  const w = glyphs.reduce((n, g) => n + g[0].length * scale, 0) + gap * (glyphs.length - 1)
  const h = font.size * scale
  const rows = Array.from({ length: h }, () => new Array(w).fill(WHITE))

  let ox = 0
  for (const g of glyphs) {
    const gw = g[0].length
    for (let y = 0; y < g.length && y < font.size; y++) {
      for (let x = 0; x < gw; x++) {
        if (g[y][x] !== '#') continue
        for (let sy = 0; sy < scale; sy++) {
          for (let sx = 0; sx < scale; sx++) {
            rows[y * scale + sy][ox + x * scale + sx] = color
          }
        }
      }
    }
    ox += gw * scale + gap
  }
  return { rows, w, h }
}

function toCArray(name, { rows, w, h }) {
  const lines = rows.map(
    (row) => '    ' + row.join(',') + ',',
  )
  return [
    `#define ${name}_W ${w}`,
    `#define ${name}_H ${h}`,
    `/* ${w}x${h}, 每像素一字节: 0=黑 1=白 2=红 */`,
    `static const uint8_t ${name}[${name}_W * ${name}_H] = {`,
    ...lines,
    '};',
  ].join('\n')
}

const title = renderText('设备未激活', 2, RED)
const subtitle = renderText('请连接蓝牙进行激活配置', 1, BLACK)

const header = `//
// 开机「未激活」提示位图 (自动生成, 勿手改)
// 生成: node gazette/tools/gen_boot_screen.mjs
// 字库: gazzette-desk/src/assets/pixel-font.json (缝合像素字体, SIL OFL 1.1)
//

#ifndef GAZETTE_BOOT_SCREEN_H
#define GAZETTE_BOOT_SCREEN_H

${toCArray('boot_title', title)}

${toCArray('boot_subtitle', subtitle)}

#endif // GAZETTE_BOOT_SCREEN_H
`

const out = resolve(here, '../main/boot_screen.h')
writeFileSync(out, header)
console.log(`written: ${out}`)
console.log(`title ${title.w}x${title.h}, subtitle ${subtitle.w}x${subtitle.h}`)
