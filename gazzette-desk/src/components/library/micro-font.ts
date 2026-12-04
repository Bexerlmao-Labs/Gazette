/**
 * 3x5 微型数字字库：图表刻度 / y 轴上下限 / 点标注 / 饼图百分比等数字专用，
 * 比 16px 主字库（font.ts）小一号，1:1 绘制即可读，任何尺寸不发糊。
 * 仅覆盖数字与常用符号（. % - + : k M），文本类内容仍走主字库。
 * 与后端 render/PixelText.java 的 MICRO 字表保持一致（前端为预览真源）。
 */

const MICRO_GLYPHS: Record<string, string[]> = {
  '0': ['###', '#.#', '#.#', '#.#', '###'],
  '1': ['.#.', '##.', '.#.', '.#.', '###'],
  '2': ['###', '..#', '###', '#..', '###'],
  '3': ['###', '..#', '.##', '..#', '###'],
  '4': ['#.#', '#.#', '###', '..#', '..#'],
  '5': ['###', '#..', '###', '..#', '###'],
  '6': ['###', '#..', '###', '#.#', '###'],
  '7': ['###', '..#', '..#', '.#.', '.#.'],
  '8': ['###', '#.#', '###', '#.#', '###'],
  '9': ['###', '#.#', '###', '..#', '###'],
  '.': ['.', '.', '.', '.', '#'],
  '%': ['#.#', '..#', '.#.', '#..', '#.#'],
  '-': ['...', '...', '###', '...', '...'],
  '+': ['...', '.#.', '###', '.#.', '...'],
  ':': ['.', '#', '.', '#', '.'],
  k: ['#.#', '#.#', '##.', '#.#', '#.#'],
  M: ['#.#', '###', '#.#', '#.#', '#.#'],
}

export interface MicroBuffer {
  /** 行宽（点数，含 1 点字间距） */
  width: number
  /** 固定 5 行 */
  height: number
  /** '#'/'.' 组成的行文本 */
  rows: string[]
}

/** 数字文本 → 5 行高的 3x5 点阵（缺失字形跳过） */
export function microToBuffer(text: string): MicroBuffer {
  const lines: string[] = Array.from({ length: 5 }, () => '')
  let width = 0
  for (const ch of text) {
    const glyph = MICRO_GLYPHS[ch]
    if (!glyph) continue
    const gw = glyph[0].length
    for (let y = 0; y < 5; y++) lines[y] += glyph[y] + '.'
    width += gw + 1
  }
  if (!width) return { width: 0, height: 5, rows: Array.from({ length: 5 }, () => '') }
  return { width, height: 5, rows: lines }
}

/** 紧凑数字：1234567 → 1.2M，12345 → 12.3k（与后端 compact() 一致） */
export function compactNum(v: number): string {
  const a = Math.abs(v)
  if (a >= 1_000_000) return (v / 1_000_000).toFixed(1) + 'M'
  if (a >= 1_000) return (v / 1_000).toFixed(1) + 'k'
  return String(Math.round(v))
}
