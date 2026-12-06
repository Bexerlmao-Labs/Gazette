import { computed, reactive, ref, shallowRef, watch } from 'vue'
import { defineStore } from 'pinia'
import { registerDevice, listDevices, saveScene, updateDevice, sendDeviceCommand } from '@/utils/cloud-api'
import type { CloudDevice } from '@/types/cloud'
import { useAppConfigStore } from '@/stores/app-config'
import { flattenPlaced, type PlacedComponent } from '@/components/library/library'
import { onFontLoaded } from '@/components/library/font'

export type Tool = 'pen' | 'eraser' | 'fill' | 'rect' | 'line'
export type PixelShape = 'square' | 'round'
export type ModalName = 'wifi' | 'export' | 'settings' | 'datasource' | null

export interface InkColor {
  hex: string
  name: string
  char: string
  /** 是否启用（是否出现在工具栏色板中） */
  enabled: boolean
}

/**
 * 墨水屏固定六色：白 / 黑 / 红 / 黄 / 蓝 / 绿。
 * 颜色本身不可增删改，只能在「墨水屏设置」中勾选启用并自定义位图填充符；
 * 白色为底色，始终启用；其余颜色默认启用黑/红，可在设置中勾选。
 */
export const DEFAULT_INK_COLORS: InkColor[] = [
  { hex: '#ffffff', name: '白', char: '0', enabled: true },
  { hex: '#1c1b18', name: '黑', char: '1', enabled: true },
  { hex: '#e4574c', name: '红', char: '2', enabled: true },
  { hex: '#f2c53d', name: '黄', char: '3', enabled: false },
  { hex: '#2e6fdf', name: '蓝', char: '4', enabled: false },
  { hex: '#35a35a', name: '绿', char: '5', enabled: false },
]

export const SCREEN_PRESETS = [
  { label: '8×8', w: 8, h: 8 },
  { label: '16×16', w: 16, h: 16 },
  { label: '32×8', w: 32, h: 8 },
  { label: '32×32', w: 32, h: 32 },
  { label: '64×32', w: 64, h: 32 },
  { label: '64×64', w: 64, h: 64 },
  { label: '400×300', w: 400, h: 300 },
] as const

const PALETTE_KEY = 'paper-web/palette'
const MIN_SIZE = 4
const MAX_SIZE = 1024

/** Nordic UART Service —— ESP32 BLE 透传常用服务 */
const BLE_SERVICE = '6e400001-b5a3-f393-e0a9-e50e24dcca9e'
/** RX 特征：网页 → 开发板（写） */
const BLE_CHAR_RX = '6e400002-b5a3-f393-e0a9-e50e24dcca9e'
/** TX 特征：开发板 → 网页（notify） */
const BLE_CHAR_TX = '6e400003-b5a3-f393-e0a9-e50e24dcca9e'

const BLE_CHUNK = 480   /* MTU 512 - 3 字节 ATT 头, 尽量减少包数 */
const BLE_CHUNK_DELAY = 15

/** 设备广播名前缀（固件 BT_DEVICE_NAME），弹窗只显示本设备 */
const DEVICE_NAME_PREFIX = 'gazette'

/** 固件未上报 SN 时的兑底 SN（固件里也硬编码为同值，见 bt_config.h） */
const FIXED_DEVICE_SN = 'GAZETTE0001'

/** Web Bluetooth 支持检测：区分「非安全上下文(HTTP)」与「浏览器不支持/未启用」 */
function detectBleSupport(): { supported: boolean; unsupportedReason: '' | 'insecure' | 'browser' } {
  if (typeof window !== 'undefined' && window.isSecureContext === false) {
    return { supported: false, unsupportedReason: 'insecure' }
  }
  if (typeof navigator === 'undefined' || !('bluetooth' in navigator)) {
    return { supported: false, unsupportedReason: 'browser' }
  }
  return { supported: true, unsupportedReason: '' }
}

function clamp(v: number, min: number, max: number) {
  return Math.min(max, Math.max(min, v))
}
function sleep(ms: number) {
  return new Promise<void>((resolve) => setTimeout(resolve, ms))
}

function isValidPalette(value: unknown): value is { hex: string; char: string; enabled?: boolean }[] {
  return (
    Array.isArray(value) &&
    value.length > 0 &&
    value.every((c) => typeof c?.hex === 'string' && typeof c?.char === 'string')
  )
}

/** 颜色集合固定为六色，本地只持久化每个颜色的填充符与启用状态 */
function loadPalette(): InkColor[] {
  const stored = new Map<string, { char: string; enabled: boolean }>()
  try {
    const raw = localStorage.getItem(PALETTE_KEY)
    if (raw) {
      const parsed: unknown = JSON.parse(raw)
      if (isValidPalette(parsed)) {
        for (const c of parsed) {
          stored.set(c.hex.toLowerCase(), { char: c.char, enabled: c.enabled !== false })
        }
      }
    }
  } catch {
    /* 忽略损坏的本地数据 */
  }
  return DEFAULT_INK_COLORS.map((c) => {
    const s = stored.get(c.hex)
    return s ? { ...c, char: s.char, enabled: s.enabled } : { ...c }
  })
}

interface Snapshot {
  w: number
  h: number
  cells: string[]
}

export const useDisplayStore = defineStore('display', () => {
  /* ------------------------------------------------------------- canvas */
  const width = ref(400)
  const height = ref(300)
  /** 大屏（如 400×300 = 12 万格）用浅响应：内容变更由 revision 统一触发 */
  const cells = shallowRef<string[]>(Array.from({ length: width.value * height.value }, () => '#ffffff'))
  const revision = ref(0)

  const tool = ref<Tool>('pen')
  const color = ref(DEFAULT_INK_COLORS[1]?.hex ?? '#1c1b18')
  const shape = ref<PixelShape>('square')
  const cursor = ref<{ x: number; y: number } | null>(null)
  /* 矩形工具选项 */
  const rectThickness = ref(1)
  const rectFilled = ref(false)
  /* 画笔/橡皮粗细 */
  const brushThickness = ref(1)

  /* --------------------------------------------------- 墨水颜色 / 占位符 */
  const palette = ref<InkColor[]>(loadPalette())

  watch(
    palette,
    (value) => {
      try {
        localStorage.setItem(PALETTE_KEY, JSON.stringify(value))
      } catch {
        /* 存储不可用时静默 */
      }
    },
    { deep: true },
  )

  /** 第一个颜色视为底色（白，固定启用），橡皮与清空都落到该颜色 */
  const bgColor = computed(() => palette.value[0]?.hex ?? '#ffffff')

  /** 当前启用的颜色（工具栏色板 / 照片转换均只用启用的颜色） */
  const activePalette = computed(() => palette.value.filter((c) => c.enabled))

  const luminance = (hex: string) => {
    const v = Number.parseInt(hex.slice(1), 16)
    return 0.299 * ((v >> 16) & 255) + 0.587 * ((v >> 8) & 255) + 0.114 * (v & 255)
  }
  const darkestColor = computed(() =>
    activePalette.value.reduce(
      (min, c) => (luminance(c.hex) < luminance(min.hex) ? c : min),
      palette.value[0] ?? DEFAULT_INK_COLORS[1]!,
    ),
  )

  const total = computed(() => width.value * height.value)

  // 当前颜色被取消启用时，回退到黑色（或第一个启用的颜色）
  watch(activePalette, (list) => {
    if (!list.some((c) => c.hex === color.value)) {
      color.value = (list.find((c) => c.hex !== bgColor.value) ?? list[0])?.hex ?? bgColor.value
    }
  })
  /** 已填充格数：大屏全量扫描贵，随 revision 防抖刷新 */
  const filled = ref(0)
  let filledTimer: ReturnType<typeof setTimeout> | undefined

  function recountFilled() {
    if (filledTimer) {
      clearTimeout(filledTimer)
      filledTimer = undefined
    }
    filled.value = cells.value.reduce((n, c) => n + (c !== bgColor.value ? 1 : 0), 0)
  }

  watch(revision, () => {
    if (filledTimer) return
    filledTimer = setTimeout(() => {
      filledTimer = undefined
      filled.value = cells.value.reduce((n, c) => n + (c !== bgColor.value ? 1 : 0), 0)
    }, 300)
  })
  // 底色变化会改变「非底色」的判定，立即重算
  watch(bgColor, recountFilled)
  recountFilled()

  function setCell(x: number, y: number, hex: string) {
    if (x < 0 || y < 0 || x >= width.value || y >= height.value) return
    const i = y * width.value + x
    if (cells.value[i] === hex) return
    cells.value[i] = hex
    revision.value++
  }

  function floodFill(sx: number, sy: number, hex: string) {
    const w = width.value
    const h = height.value
    const arr = cells.value
    const start = sy * w + sx
    const target = arr[start] ?? ''
    if (target === hex) return

    const seen = new Uint8Array(w * h)
    const stack: number[] = [start]
    while (stack.length) {
      const idx = stack.pop()
      if (idx === undefined || seen[idx]) continue
      seen[idx] = 1
      if ((arr[idx] ?? '') !== target) continue
      arr[idx] = hex
      const x = idx % w
      if (x > 0) stack.push(idx - 1)
      if (x < w - 1) stack.push(idx + 1)
      if (idx - w >= 0) stack.push(idx - w)
      if (idx + w < w * h) stack.push(idx + w)
    }
    revision.value++
  }

  /* ------------------------------------------------------------ history */
  const undoStack = ref<Snapshot[]>([])
  const redoStack = ref<Snapshot[]>([])
  const canUndo = computed(() => undoStack.value.length > 0)
  const canRedo = computed(() => redoStack.value.length > 0)

  function snapshot(): Snapshot {
    return { w: width.value, h: height.value, cells: cells.value.slice() }
  }

  function restore(s: Snapshot) {
    width.value = s.w
    height.value = s.h
    cells.value = s.cells.slice()
    cursor.value = null
    revision.value++
  }

  function pushUndo() {
    undoStack.value.push(snapshot())
    if (undoStack.value.length > 50) undoStack.value.shift()
    redoStack.value.length = 0
  }

  function undo() {
    const s = undoStack.value.pop()
    if (!s) return
    redoStack.value.push(snapshot())
    restore(s)
  }

  function redo() {
    const s = redoStack.value.pop()
    if (!s) return
    undoStack.value.push(snapshot())
    restore(s)
  }

  /* --------------------------------------------------------- operations */
  function clear() {
    pushUndo()
    cells.value = Array.from({ length: width.value * height.value }, () => bgColor.value)
    revision.value++
  }

  function invert() {
    pushUndo()
    const bg = bgColor.value
    const dark = darkestColor.value.hex
    cells.value = cells.value.map((c) => (c === bg ? dark : c === dark ? bg : c))
    revision.value++
  }

  function resize(w: number, h: number) {
    const nw = clamp(Math.round(w), MIN_SIZE, MAX_SIZE)
    const nh = clamp(Math.round(h), MIN_SIZE, MAX_SIZE)
    if (nw === width.value && nh === height.value) return

    pushUndo()
    const next: string[] = Array.from({ length: nw * nh }, () => bgColor.value)
    const copyW = Math.min(nw, width.value)
    const copyH = Math.min(nh, height.value)
    for (let y = 0; y < copyH; y++) {
      for (let x = 0; x < copyW; x++) {
        next[y * nw + x] = cells.value[y * width.value + x] ?? bgColor.value
      }
    }
    width.value = nw
    height.value = nh
    cells.value = next
    cursor.value = null
    revision.value++
  }

  function loadCells(next: string[], w = width.value, h = height.value) {
    pushUndo()
    width.value = w
    height.value = h
    cells.value = next.slice()
    cursor.value = null
    revision.value++
  }

  /* -------------------------------------------------------- 云端场景同步 */
  const cloudSaving = ref(false)
  /** 当前画布对应的云端场景：首次保存创建场景，之后每步编辑原地更新 */
  const cloudSceneId = ref<number | null>(null)
  const cloudSceneName = ref('')
  /** 当前蓝牙设备对应的云端设备 id（按 SN 缓存，避免每次同步都拉设备列表） */
  const boundDeviceId = ref<number | null>(null)
  const boundDeviceSn = ref('')

  /** 画布（含放置组件图层）渲染为 PNG dataURL，透明底填白 */
  function renderCanvasPngDataUrl(): string {
    const c = document.createElement('canvas')
    c.width = width.value
    c.height = height.value
    const ctx = c.getContext('2d')
    if (!ctx) throw new Error('canvas 2d 不可用')
    ctx.fillStyle = '#ffffff'
    ctx.fillRect(0, 0, c.width, c.height)
    const merged = flattenPlaced(cells.value, width.value, height.value)
    for (let y = 0; y < height.value; y++) {
      for (let x = 0; x < width.value; x++) {
        const color = merged[y * width.value + x]
        if (color) {
          ctx.fillStyle = color
          ctx.fillRect(x, y, 1, 1)
        }
      }
    }
    return c.toDataURL('image/png')
  }

  /**
   * 画布同步到云端：首次创建场景，之后更新同一场景并绑定到当前蓝牙设备。
   * 保存后【不】触发设备刷屏 —— 设备按固件 5 分钟定时轮询节奏拉取；
   * 需要立即更新屏幕时用「蓝牙推送」或网络页的「从云端拉取」。
   */
  async function saveSceneToCloud(manual = false) {
    if (cloudSaving.value) return
    if (!ble.connected) {
      if (manual) notify('请先连接蓝牙再同步到云端')
      return
    }
    cloudSaving.value = true
    try {
      if (!cloudSceneName.value) {
        cloudSceneName.value = `画布 ${new Date().toLocaleString('zh-CN', { hour12: false })}`
      }
      const scene = await saveScene({
        id: cloudSceneId.value ?? undefined,
        name: cloudSceneName.value,
        width: width.value,
        height: height.value,
        baseImageBase64: renderCanvasPngDataUrl(),
        // 设备端解码约定: bpp2-msb, 编码 0=白 1=黑 2=红（见 page_client get_code）
        bitmapEncoding: { bits: 2, bitOrder: 'msb', white: '0', black: '1', red: '2', yellow: '', blue: '', green: '' },
      })
      cloudSceneId.value = scene.id

      if (boundDeviceId.value == null || boundDeviceSn.value !== ble.sn) {
        const devices = await listDevices()
        const dev = devices.find((d) => d.deviceSn === ble.sn)
        if (!dev) throw new Error('云端未找到当前设备，请先连接蓝牙')
        boundDeviceId.value = dev.id
        boundDeviceSn.value = ble.sn
      }
      // 重新绑定场景（后端会清 currentHash，设备下次定时轮询即拉到新画面）
      await updateDevice(boundDeviceId.value, { bindScene: true, currentSceneId: scene.id })
      log(`< 画布已同步到云端 #${scene.id}（设备将在下次定时刷新时更新屏幕）`)
      if (manual) notify('画面已保存到云端并绑定设备')
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error)
      log(`! 云端同步失败: ${message}`)
      if (manual) notify(`保存到云端失败: ${message}`)
    } finally {
      cloudSaving.value = false
    }
  }

  /** 自动同步调度：编辑停止 1.5s 后推送云端；保存中有新编辑则完成后再排一次 */
  let autoSaveTimer: ReturnType<typeof setTimeout> | undefined
  let autoSavePending = false
  function scheduleCloudSync() {
    if (!ble.connected) return
    if (cloudSaving.value) {
      autoSavePending = true
      return
    }
    if (autoSaveTimer) clearTimeout(autoSaveTimer)
    autoSaveTimer = setTimeout(() => {
      void saveSceneToCloud(false).finally(() => {
        if (autoSavePending) {
          autoSavePending = false
          scheduleCloudSync()
        }
      })
    }, 1500)
  }

  /* ------------------------------------------------------------- export */
  const CHAR_OF = computed(() => {
    const map = new Map<string, string>()
    for (const c of palette.value) map.set(c.hex, c.char || '0')
    return map
  })

  /** 导出/推送用的格子：手绘像素 + 放置组件图层叠加（透明不覆盖下层）。
   *  fontTick：字库异步加载完成后重算（文字点阵在加载前后不同） */
  const fontTick = ref(0)
  onFontLoaded(() => {
    fontTick.value++
    revision.value++ // 触发画布重绘文字图层
  })
  const hexRows = computed(() => {
    void fontTick.value
    const merged = flattenPlaced(cells.value, width.value, height.value)
    const rows: string[] = []
    for (let y = 0; y < height.value; y++) {
      let row = ''
      for (let x = 0; x < width.value; x++) {
        const c = merged[y * width.value + x]
        row += CHAR_OF.value.get(c ?? '') ?? '0'
      }
      rows.push(row)
    }
    return rows
  })

  const hexText = computed(() => hexRows.value.join('\n'))
  const jsonText = computed(() =>
    JSON.stringify(
      {
        width: width.value,
        height: height.value,
        colors: palette.value
          .filter((c) => c.enabled)
          .map((c) => ({ name: c.name, hex: c.hex, char: c.char })),
        pixels: hexRows.value,
      },
      null,
      2,
    ),
  )
  const byteSize = computed(() => total.value)

  /* ------------------------------------------------------ 蓝牙 (Web BLE) */
  const bleSupport = detectBleSupport()
  const ble = reactive({
    supported: bleSupport.supported,
    /** 不支持时的原因: 'insecure' 非安全上下文 / 'browser' 浏览器未启用 */
    unsupportedReason: bleSupport.unsupportedReason,
    connected: false,
    connecting: false,
    deviceName: '',
    sizeReceived: false,
    pushing: false,
    /** 设备 SN（固件 info 回传，硬编码在固件 bt_config.h；未回传时用固定 SN） */
    sn: '',
    /** 云端下发的设备密钥（注册/设备列表取得，经 server_set token 写入固件） */
    deviceKey: '',
    /** 云端模式：'' 未注册 / 'cloud' 已注册 / 'offline' SN 冲突只能离线 */
    cloudMode: '' as '' | 'cloud' | 'offline',
    /** 云端拉取状态：'' 空闲 / 'pulling' 进行中 / 'updated' 'unchanged' 'failed' 结果 */
    pullState: '' as string,
    /** 云端画面当前哈希（page_updated 事件回填） */
    pageHash: '',
    logs: [] as string[],
  })

  let bleDevice: BluetoothDevice | null = null
  let rxChar: BluetoothRemoteGATTCharacteristic | null = null
  let txChar: BluetoothRemoteGATTCharacteristic | null = null
  let rxBuffer = ''

  /* ----------------------------------------- v1 JSON 协议（请求/响应/事件） */
  type JsonMsg = Record<string, unknown>
  let reqSeq = 0
  /** id → resolve：蓝牙响应与请求按 id 匹配 */
  const pending = new Map<number, { resolve: (m: JsonMsg) => void }>()

  function nextId() {
    reqSeq = (reqSeq % 65535) + 1
    return reqSeq
  }

  /** 发送一条 v1 JSON 命令并等待同 id 响应（超时抛错） */
  function sendCommand(
    cmd: string,
    params: Record<string, unknown> = {},
    timeoutMs = 3000,
  ): Promise<JsonMsg> {
    return new Promise((resolve, reject) => {
      if (!rxChar) {
        reject(new Error('蓝牙未连接'))
        return
      }
      const id = nextId()
      const timer = setTimeout(() => {
        pending.delete(id)
        reject(new Error(`${cmd} 响应超时`))
      }, timeoutMs)
      pending.set(id, {
        resolve: (m) => {
          clearTimeout(timer)
          resolve(m)
        },
      })
      // 命令用带响应的写：链路层 ACK + 重传，避免 BLE/WiFi 共存抢射频时
      // write-without-response 静默丢失（设备收不到命令 → 只能等超时）
      const t0 = Date.now()
      writeRaw(`${JSON.stringify({ v: 1, id, cmd, ...params })}\n`, true)
        .then(() => log(`> ${cmd} 写完成(${Date.now() - t0}ms) 等待回复…`))
        .catch((e) => {
          clearTimeout(timer)
          pending.delete(id)
          log(`! ${cmd} 写失败: ${e instanceof Error ? e.message : String(e)}`)
          reject(e)
        })
    })
  }

  /** 分发一条设备发来的 JSON 消息：事件 / 响应 */
  function handleJsonMessage(m: JsonMsg) {
    if (m.status === 'event') {
      const event = String(m.event ?? '')
      if (event === 'wifi_connected') {
        wifi.linkConnected = true
        wifi.ip = String(m.ip ?? '')
        wifi.rssi = Number(m.rssi ?? 0)
        log(`< wifi_connected ip=${wifi.ip} rssi=${wifi.rssi}`)
        notify(`WiFi 已连接（${wifi.ip}）`)
      } else if (event === 'wifi_failed') {
        wifi.linkConnected = false
        const code = String(m.code ?? '')
        log(`< wifi_failed ${code}`)
        notify(`WiFi 连接失败：${code}`)
      } else if (event === 'page_updated') {
        ble.pageHash = String(m.hash ?? '')
        ble.pullState = 'updated'
        log(`< page_updated ${ble.pageHash}`)
        notify('云端画面已更新到屏幕')
      } else if (event === 'page_unchanged') {
        ble.pullState = 'unchanged'
        log('< page_unchanged 云端画面无变化')
      } else if (event === 'pull_failed') {
        ble.pullState = 'failed'
        log(`< pull_failed ${m.code ?? ''} ${m.msg ?? ''}`)
        notify(`云端拉取失败：${m.code ?? '未知错误'}`)
      } else if (event === 'wifi_disconnected') {
        wifi.linkConnected = false
        wifi.ip = ''
        log('< wifi_disconnected')
      }
      return
    }

    const id = Number(m.id ?? 0)
    const waiter = id > 0 ? pending.get(id) : undefined
    if (waiter) {
      pending.delete(id)
      waiter.resolve(m)
      return
    }
    log(`< ${JSON.stringify(m)}`)
  }

  /** 响应错误转为可读信息 */
  function errText(m: JsonMsg): string {
    const code = String(m.code ?? '')
    const msg = String(m.msg ?? '')
    return msg ? `${code} ${msg}`.trim() : code || '未知错误'
  }

  function log(line: string) {
    const d = new Date()
    const t = [d.getHours(), d.getMinutes(), d.getSeconds()]
      .map((n) => String(n).padStart(2, '0'))
      .join(':')
    ble.logs.push(`${t}  ${line}`)
    if (ble.logs.length > 60) ble.logs.shift()
  }

  /** 全局 GATT 写队列：同一时刻只允许一个写在途。
   *  Chrome 不排队并发写，两个 writeValue 重叠会报 "GATT operation already in progress"；
   *  带响应写在设备忙(共存抢射频)时可能滞留数秒，排队后后续写自动等待而非报错。 */
  let writeChain: Promise<void> = Promise.resolve()

  async function writeRaw(text: string, reliable = false) {
    const run = async () => {
      if (!rxChar) return
      const chunks = text.match(new RegExp(`[\\s\\S]{1,${BLE_CHUNK}}`, 'g')) ?? []
      for (const chunk of chunks) {
        const bytes = new TextEncoder().encode(chunk)
        if (reliable && rxChar.properties.write) {
          // 带响应写：ACK + 链路层重传，丢包显式报错
          await rxChar.writeValueWithResponse(bytes)
        } else if (rxChar.properties.writeWithoutResponse) {
          await rxChar.writeValueWithoutResponse(bytes)
        } else {
          await rxChar.writeValue(bytes)
        }
        if (chunks.length > 1) await sleep(BLE_CHUNK_DELAY)
      }
    }
    const p = writeChain.then(run, run)
    writeChain = p.then(() => undefined, () => undefined)
    return p
  }

  /** 解析开发板发来的文本行：
   *  - 单行 JSON（v1 协议响应/事件，见 gazette/docs/bluetooth-communication-protocol.md）
   *  - 兼容旧固件 SIZE:w,h / SN:xxx 明文指令 */
  function handleLine(line: string) {
    const trimmed = line.trim()
    if (!trimmed) return
    if (trimmed.startsWith('{')) {
      try {
        handleJsonMessage(JSON.parse(trimmed) as Record<string, unknown>)
      } catch {
        log(`< ${trimmed}`)
      }
      return
    }
    const size = trimmed.match(/^SIZE[:=](\d+)\s*[x×,]\s*(\d+)/i)
    if (size) {
      const w = Number(size[1])
      const h = Number(size[2])
      if (w > 0 && h > 0) {
        resize(w, h)
        ble.sizeReceived = true
        log(`< SIZE ${w}x${h} · 屏幕尺寸已同步`)
        notify(`已读取屏幕尺寸 ${w} × ${h}`)
      }
      return
    }
    const sn = trimmed.match(/^SN[:=](.+)$/i)
    if (sn) {
      ble.sn = sn[1].trim()
      log(`< SN ${ble.sn}`)
      return
    }
    log(`< ${trimmed}`)
  }

  function onNotify(event: Event) {
    const target = event.target as BluetoothRemoteGATTCharacteristic
    const value = target.value
    if (!value) return
    rxBuffer += new TextDecoder().decode(value)
    let index = rxBuffer.indexOf('\n')
    while (index >= 0) {
      handleLine(rxBuffer.slice(0, index))
      rxBuffer = rxBuffer.slice(index + 1)
      index = rxBuffer.indexOf('\n')
    }
  }

  function cleanupBle() {
    rxChar = null
    txChar = null
    rxBuffer = ''
    if (bleDevice) {
      bleDevice.removeEventListener('gattserverdisconnected', onGattDisconnected)
      bleDevice = null
    }
    ble.connected = false
    ble.pushing = false
    ble.sizeReceived = false
    ble.sn = ''
    ble.deviceKey = ''
    ble.cloudMode = ''
    ble.pullState = ''
    ble.pageHash = ''
  }

  function onGattDisconnected() {
    const name = ble.deviceName
    cleanupBle()
    log(`! ${name || '设备'} 已断开连接`)
    notify('蓝牙已断开，请重新连接')
  }

  async function connectBluetooth() {
    if (!ble.supported) {
      notify('当前浏览器不支持 Web Bluetooth，请使用 Chrome / Edge')
      return
    }
    if (ble.connecting || ble.connected) return

    ble.connecting = true
    try {
      log('> 正在请求蓝牙设备…')
      // 只过滤广播名前缀为 gazette 的设备，弹窗中不会出现其他蓝牙设备
      const device = await navigator.bluetooth!.requestDevice({
        filters: [{ namePrefix: DEVICE_NAME_PREFIX }],
        optionalServices: [BLE_SERVICE],
      })
      await setupConnection(device)
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error)
      log(`! 连接失败 ${message}`)
      const hint = message.includes('NotFoundError')
        ? '浏览器未选到设备或设备不在广播中'
        : message.includes('NetworkError')
          ? '连接被系统踢断：若在系统蓝牙里配对过此设备，请删除配对记录后重试'
          : '请确认设备正在广播后重试'
      log(`! ${hint}`)
      notify(hint)
      cleanupBle()
    } finally {
      ble.connecting = false
    }
  }

  /** GATT 连接 + 订阅 + 握手（requestDevice 选定后与自动重连共用） */
  async function setupConnection(device: BluetoothDevice) {
    bleDevice = device
    device.addEventListener('gattserverdisconnected', onGattDisconnected)

    log('> 正在建立 GATT 连接…')
    const server = await device.gatt!.connect()
    const service = await server.getPrimaryService(BLE_SERVICE)
    txChar = await service.getCharacteristic(BLE_CHAR_TX)
    rxChar = await service.getCharacteristic(BLE_CHAR_RX)
    await txChar.startNotifications()
    txChar.addEventListener('characteristicvaluechanged', onNotify)

    ble.deviceName = device.name || DEVICE_NAME_PREFIX
    ble.connected = true
    log(`< 已连接 ${ble.deviceName}`)
    notify('蓝牙连接成功')

    // 向开发板握手：读取设备信息与当前网络状态（v1 JSON 协议）
    try {
      const info = await sendCommand('info')
      if (info.status === 'ok') {
        log(`< info fw=${info.fw} model=${info.model} proto=${info.proto}`)
        // 固件硬编码 SN（bt_config.h），优先采用
        if (typeof info.sn === 'string' && info.sn) {
          ble.sn = info.sn
          log(`< SN ${ble.sn}`)
        }
        // 设备回传屏幕尺寸则自动同步画布（缺省用当前画布尺寸）
        if (typeof info.width === 'number' && typeof info.height === 'number'
          && info.width > 0 && info.height > 0) {
          resize(info.width, info.height)
          log(`< SIZE ${info.width}x${info.height} · 屏幕尺寸已同步`)
          notify(`已读取屏幕尺寸 ${info.width} × ${info.height}`)
        }
      }
    } catch {
      log('! 设备未回复 info（旧固件？）')
    }
    await refreshWifiStatus().catch(() => {})
    await registerCloudDevice()
  }

  /** 页面加载后自动重连之前授权过的设备（getDevices 无需弹窗，实现"默认连接"） */
  async function tryAutoReconnect(): Promise<boolean> {
    if (!ble.supported || ble.connected || ble.connecting) return false
    const bt = navigator.bluetooth as Bluetooth & { getDevices?: () => Promise<BluetoothDevice[]> }
    if (typeof bt.getDevices !== 'function') return false
    try {
      const known = await bt.getDevices()
      if (!known.length) {
        log('· 尚无已授权设备，需要手动选择一次')
        return false
      }
      log(`· 发现已授权设备 ${known[0].name || DEVICE_NAME_PREFIX}，自动重连中…`)
      ble.connecting = true
      await setupConnection(known[0])
      return true
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error)
      log(`! 自动重连失败 ${message}（设备可能未开机广播，请手动连接）`)
      cleanupBle()
      return false
    } finally {
      ble.connecting = false
    }
  }

  function waitFor(predicate: () => boolean, timeoutMs: number) {
    return new Promise<void>((resolve) => {
      const start = Date.now()
      const timer = setInterval(() => {
        if (predicate() || Date.now() - start > timeoutMs) {
          clearInterval(timer)
          resolve()
        }
      }, 100)
    })
  }

  /** 蓝牙连接成功后自动向云端注册设备，并取得设备密钥（deviceKey）备用 */
  async function registerCloudDevice() {
    // SN: 固件 info 已回传（硬编码在固件 bt_config.h）；未回传时用固定 SN 兑底
    if (!ble.sn) ble.sn = FIXED_DEVICE_SN
    log(`> 使用设备 SN ${ble.sn}`)

    const apiBase = useAppConfigStore().backendUrl || '(同源 /api)'
    let device: CloudDevice | null = null
    try {
      device = await registerDevice({
        sn: ble.sn,
        name: ble.deviceName || '蓝牙墨水屏',
        width: width.value,
        height: height.value,
      })
      log('< 云端注册成功')
    } catch (e) {
      // SN 已注册过（后端 409）属正常，从设备列表取回（含 deviceKey）
      const message = e instanceof Error ? e.message : String(e)
      if (/409|已在云端注册/.test(message)) {
        log(`< 设备已在云端注册过（409），从设备列表取回密钥`)
      } else {
        log(`! 云端注册失败: ${message}（API: ${apiBase}/api/device/register）`)
        notify(`云端注册失败: ${message}，请检查「墨水屏设置」中的后端地址`)
      }
    }

    if (!device || !device.deviceKey) {
      try {
        const devices = await listDevices()
        device = devices.find((d) => d.deviceSn === ble.sn) ?? null
      } catch (e) {
        const message = e instanceof Error ? e.message : String(e)
        log(`! 云端设备列表拉取失败: ${message}（API: ${apiBase}/api/device/list）`)
      }
    }

    if (device?.deviceKey) {
      ble.deviceKey = device.deviceKey
      ble.cloudMode = 'cloud'
      cloud.deviceId = device.id
      cloud.status = typeof device.status === 'number' ? device.status : -1
      startCloudPoll()
      log('< 设备已在云端就绪（deviceKey 已取得）')
      // 已联网 + 已配置后端地址：自动把 url+token 写入固件并拉取一次画面
      const appConfig = useAppConfigStore()
      if (appConfig.backendUrl && wifi.linkConnected) {
        // syncBackendUrlToDevice 成功后内部会自动触发一次拉取
        await syncBackendUrlToDevice().catch(() => {})
      }
    } else {
      ble.cloudMode = 'offline'
      log('! 云端注册失败（不影响蓝牙推送与配网）')
      notify('云端注册失败，当前仅可使用离线模式（蓝牙推送）')
    }
  }

  function disconnectBluetooth() {
    if (!ble.connected) return
    bleDevice?.gatt?.disconnect()
    cleanupBle()
    notify('已断开蓝牙连接')
  }

  async function push() {
    if (!ble.connected) {
      notify('请先连接蓝牙再推送画面')
      return
    }
    if (ble.pushing) return
    ble.pushing = true
    try {
      log(`> FRAME ${width.value}x${height.value}`)
      await writeRaw('FRAME\n')
      const rows = hexRows.value
      const step = Math.max(1, Math.floor(rows.length / 4))
      for (let i = 0; i < rows.length; i++) {
        await writeRaw(`${rows[i]}\n`)
        if (i % step === 0 && i > 0) log(`> 已发送 ${i + 1}/${rows.length} 行`)
      }
      await writeRaw('END\n')
      log('< 画面推送完成')
      notify('画面已通过蓝牙推送到屏幕')
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error)
      log(`! 推送失败 ${message}`)
      notify('推送失败，请检查蓝牙连接')
    } finally {
      ble.pushing = false
    }
  }

  /* ---------------------------------------- 设备云端状态（MQTT 在线）与指令通道 */
  const cloud = reactive({
    /** 已注册设备 id（后端 t_device 主键，MQTT 指令下发用） */
    deviceId: 0,
    /** MQTT 在线状态: -1 未知 / 0 离线 / 1 在线 / 2 未激活（设备列表轮询回填） */
    status: -1,
    /** 最近在线时间 */
    lastOnlineAt: '',
  })
  let cloudPollTimer: ReturnType<typeof setInterval> | undefined

  /** 从设备列表刷新当前设备的云端在线状态 */
  async function refreshCloudDevice() {
    if (!ble.sn) return
    try {
      const devices = await listDevices()
      const d = devices.find((x) => x.deviceSn === ble.sn)
      if (d) {
        cloud.deviceId = d.id
        cloud.status = typeof d.status === 'number' ? d.status : -1
        cloud.lastOnlineAt = d.lastOnlineAt ?? ''
      }
    } catch {
      /* 后端不可用时静默，保留上次状态 */
    }
  }

  /** 注册成功后开启低频轮询（15s），页头据此与蓝牙状态并排展示设备在线状态 */
  function startCloudPoll() {
    if (cloudPollTimer) return
    refreshCloudDevice()
    cloudPollTimer = setInterval(refreshCloudDevice, 15000)
  }

  /** 经云端 MQTT 通道下发指令（后端 /api/device/{sn}/cmd，cmd/resp 请求-响应）。
   *  WiFi 配网类指令不支持走此通道（设备回 ERR_BLE_ONLY），配网请连蓝牙。 */
  async function mqttCommand(
    cmd: string,
    params: Record<string, unknown> = {},
    timeoutMs = 8000,
  ): Promise<JsonMsg> {
    if (!ble.sn) throw new Error('设备未注册（缺少 SN）')
    const resp = (await sendDeviceCommand(ble.sn, cmd, params, timeoutMs)) as JsonMsg
    log(`< mqtt ${cmd} status=${resp.status ?? '?'}`)
    if (resp.status !== 'ok') throw new Error(errText(resp))
    return resp
  }

  /** 设备当前是否经 MQTT 在线（决定指令走云端还是蓝牙） */
  function isCloudOnline(): boolean {
    return cloud.status === 1
  }

  /* ---------------------------------------- WiFi 配置（v1 JSON 协议，写入开发板） */
  const wifi = reactive({
    ssid: '',
    password: '',
    /** 开发板当前 WiFi 连接状态（事件/查询回填） */
    linkConnected: false,
    ip: '',
    rssi: 0,
    /** 开发板上已保存的后端地址（null = 未配置） */
    deviceUrl: null as string | null,
  })
  const wifiWriting = ref(false)

  /** 查询开发板当前 WiFi/后端地址状态（蓝牙连接后与配网页打开时调用） */
  async function refreshWifiStatus() {
    const r = await sendCommand('wifi_status')
    if (r.status !== 'ok') throw new Error(errText(r))
    wifi.linkConnected = r.connected === true
    wifi.ip = typeof r.ip === 'string' ? r.ip : ''
    wifi.rssi = typeof r.rssi === 'number' ? r.rssi : 0
    wifi.deviceUrl = typeof r.url === 'string' ? r.url : null
    if (typeof r.ssid === 'string' && !wifi.ssid) wifi.ssid = r.ssid
    log(`< wifi_status connected=${wifi.linkConnected} ip=${wifi.ip || '-'} url=${wifi.deviceUrl ?? '-'}`)
  }

  /** 通过蓝牙配网：wifi_set（保存 NVS）→ wifi_connect → 等待 connected/failed 事件 */
  async function writeWifiConfig() {
    if (!ble.connected) {
      notify('请先连接蓝牙')
      return
    }
    if (wifiWriting.value) return
    if (!wifi.ssid.trim()) {
      notify('请先填写 WiFi 名称')
      return
    }
    wifiWriting.value = true
    try {
      const set = await sendCommand('wifi_set', { ssid: wifi.ssid.trim(), pwd: wifi.password }, 5000)
      if (set.status !== 'ok') throw new Error(`保存失败：${errText(set)}`)
      log(`> wifi_set "${wifi.ssid.trim()}" ok`)

      wifi.linkConnected = false
      const conn = await sendCommand('wifi_connect', {}, 5000)
      if (conn.status !== 'ok') throw new Error(`连接失败：${errText(conn)}`)
      log('> wifi_connect 已开始，等待设备上报…')

      // 连接结果由 wifi_connected / wifi_failed 事件异步上报（handleJsonMessage 回填）
      await waitFor(() => wifi.linkConnected, 20000)
      if (!wifi.linkConnected) throw new Error('等待连接结果超时（20s）')
      notify('WiFi 配置成功，设备已联网')
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error)
      log(`! 配网失败 ${message}`)
      notify(`WiFi 配置失败：${message}`)
    } finally {
      wifiWriting.value = false
    }
  }

  /** 断开开发板的 WiFi 连接 */
  async function disconnectBoardWifi() {
    if (!ble.connected) {
      notify('请先连接蓝牙')
      return
    }
    try {
      const r = await sendCommand('wifi_disconnect')
      if (r.status !== 'ok') throw new Error(errText(r))
      wifi.linkConnected = false
      wifi.ip = ''
      notify('已断开开发板 WiFi')
    } catch (error) {
      notify(`断开失败：${error instanceof Error ? error.message : String(error)}`)
    }
  }

  /** 把前端配置的后端地址（画面来源）写入开发板（NVS 持久化），并顺带下发 MQTT 地址。
   *  蓝牙已连接（配网场景）→ 走蓝牙 server_set + mqtt_set；
   *  设备 MQTT 在线 → 走云端指令通道；都不行则提示先连蓝牙。 */
  async function syncBackendUrlToDevice() {
    const url = useAppConfigStore().backendUrl
    if (!url) {
      notify('请先在「墨水屏设置」中填写后端地址')
      return
    }
    const params: Record<string, unknown> = { url }
    if (ble.deviceKey) params.token = ble.deviceKey

    /* 设备 MQTT 在线时优先走云端通道（蓝牙只用于配网） */
    if (!ble.connected && isCloudOnline()) {
      try {
        await mqttCommand('server_set', params)
        wifi.deviceUrl = url
        log(`> server_set ${url}${ble.deviceKey ? ' + token' : ''} (经云端 MQTT)`)
        notify('后端地址已下发设备（MQTT）')
        if (useAppConfigStore().mqttUrl) {
          await mqttCommand('mqtt_set', { url: useAppConfigStore().mqttUrl })
        }
      } catch (error) {
        const message = error instanceof Error ? error.message : String(error)
        log(`! server_set(MQTT) 失败 ${message}`)
        notify(`写入后端地址失败：${message}`)
      }
      return
    }

    if (!ble.connected) {
      notify('请先连接蓝牙（配网）或等待设备 MQTT 上线')
      return
    }
    try {
      const r = await sendCommand('server_set', params)
      if (r.status !== 'ok') throw new Error(errText(r))
      wifi.deviceUrl = url
      log(`> server_set ${url}${ble.deviceKey ? ' + token' : ''}`)
      notify('后端地址已写入开发板')
      // 一并下发 MQTT 地址（一次配好，之后指令/画面全部走云端）
      const mqttUrl = useAppConfigStore().mqttUrl
      if (mqttUrl) {
        try {
          const m = await sendCommand('mqtt_set', { url: mqttUrl })
          if (m.status !== 'ok') throw new Error(errText(m))
          log(`> mqtt_set ${mqttUrl}`)
        } catch (e) {
          const msg = e instanceof Error ? e.message : String(e)
          log(`! mqtt_set 失败 ${msg}（不影响 HTTP 轮询）`)
        }
      }
      // url+token 已就绪：WiFi 在线时自动拉取一次云端画面（否则设备永远等不到刷屏）
      if (wifi.linkConnected) {
        await pullFromNetwork()
      }
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error)
      log(`! server_set 失败 ${message}`)
      notify(`写入后端地址失败：${message}`)
    }
  }

  /** 触发设备立即拉取画面（pull_now）：设备 MQTT 在线时走云端指令通道，
   *  否则回落蓝牙；结果由 page_updated/pull_failed 事件回填（蓝牙）或后端日志（MQTT） */
  async function pullFromNetwork() {
    if (ble.pullState === 'pulling') return
    ble.pullState = 'pulling'
    try {
      if (!ble.connected && isCloudOnline()) {
        /* 云端 MQTT 通道：设备回 ok 即已入队，刷屏结果在后端日志/设备屏上 */
        await mqttCommand('pull_now', {}, 8000)
        log('> pull_now 已下发（云端 MQTT），等待设备刷屏…')
        notify('已下发拉取指令，设备正在刷屏（约 15~22s）')
        await waitFor(() => false, 25000)
        ble.pullState = ''
        return
      }
      if (!ble.connected) {
        throw new Error('设备 MQTT 离线且蓝牙未连接')
      }
      const r = await sendCommand('pull_now', {}, 5000)
      if (r.status !== 'ok') throw new Error(errText(r))
      log('> pull_now 已触发，等待设备拉取并刷屏…')
      notify('设备正在拉取云端画面（刷屏约需 15~22s）')
      await waitFor(() => ble.pullState === 'updated' || ble.pullState === 'unchanged'
        || ble.pullState === 'failed', 120000)
      if (ble.pullState === 'updated') {
        notify('云端画面已更新到屏幕')
      } else if (ble.pullState === 'unchanged') {
        notify('云端画面无变化')
      } else if (ble.pullState === 'failed') {
        notify('云端拉取失败，详见日志')
      } else {
        notify('等待设备上报超时（设备可能仍在刷屏）')
      }
    } catch (error) {
      ble.pullState = 'failed'
      const message = error instanceof Error ? error.message : String(error)
      log(`! pull_now 失败 ${message}`)
      notify(`拉取失败：${message}`)
    }
  }

  /* ------------------------------------------------------- 放置组件（可拖动/缩放/编辑） */
  const placedComponents = ref<PlacedComponent[]>([])
  const selectedPlacedUid = ref<string | null>(null)

  function addPlaced(pc: PlacedComponent) {
    placedComponents.value.push(pc)
    selectedPlacedUid.value = pc.uid
  }

  function updatePlaced(uid: string, patch: Partial<PlacedComponent>) {
    const pc = placedComponents.value.find((p) => p.uid === uid)
    if (pc) Object.assign(pc, patch)
  }

  function removePlaced(uid: string) {
    placedComponents.value = placedComponents.value.filter((p) => p.uid !== uid)
    if (selectedPlacedUid.value === uid) selectedPlacedUid.value = null
  }

  function selectPlaced(uid: string | null) {
    selectedPlacedUid.value = uid
  }

  /* ---------------------------------------- 自动云同步（每步编辑防抖推送） */
  watch([revision, placedComponents], scheduleCloudSync, { deep: true })
  // 蓝牙连上后先把当前画布同步一次（建立/更新场景并绑定设备）
  watch(() => ble.connected, (on) => {
    if (on) scheduleCloudSync()
  })

  /* -------------------------------------------------------------- modal */
  const activeModal = ref<ModalName>(null)

  function openModal(name: Exclude<ModalName, null>) {
    activeModal.value = name
  }
  function closeModal() {
    activeModal.value = null
  }

  /* -------------------------------------------------------------- toast */
  const toast = ref('')
  let toastTimer: ReturnType<typeof setTimeout> | undefined

  function notify(message: string) {
    toast.value = message
    if (toastTimer) clearTimeout(toastTimer)
    toastTimer = setTimeout(() => {
      toast.value = ''
    }, 2400)
  }

  return {
    // canvas
    width,
    height,
    cells,
    revision,
    total,
    filled,
    tool,
    color,
    shape,
    cursor,
    rectThickness,
    rectFilled,
    brushThickness,
    bgColor,
    palette,
    activePalette,
    darkestColor,
    setCell,
    floodFill,
    clear,
    invert,
    resize,
    loadCells,
    // history
    undo,
    redo,
    pushUndo,
    canUndo,
    canRedo,
    // export
    hexRows,
    hexText,
    jsonText,
    byteSize,
    // bluetooth
    ble,
    connectBluetooth,
    tryAutoReconnect,
    disconnectBluetooth,
    push,
    // wifi config
    wifi,
    wifiWriting,
    writeWifiConfig,
    refreshWifiStatus,
    disconnectBoardWifi,
    syncBackendUrlToDevice,
    pullFromNetwork,
    // 设备云端状态 + MQTT 指令通道
    cloud,
    refreshCloudDevice,
    mqttCommand,
    isCloudOnline,
    // 放置组件
    placedComponents,
    selectedPlacedUid,
    addPlaced,
    updatePlaced,
    removePlaced,
    selectPlaced,
    // 云端场景
    cloudSaving,
    saveSceneToCloud,
    // ui
    activeModal,
    openModal,
    closeModal,
    toast,
    notify,
  }
})
