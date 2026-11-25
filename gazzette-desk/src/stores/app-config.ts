import { defineStore } from 'pinia'
import { ref } from 'vue'

const BACKEND_URL_KEY = 'gazette/backend-url'

/** 从 localStorage 读取已保存的后端地址 */
function loadBackendUrl(): string {
  try {
    return (localStorage.getItem(BACKEND_URL_KEY) ?? '').trim()
  } catch {
    return ''
  }
}

/**
 * 应用配置：后端服务地址 + 功能开关。
 * - backendUrl：后端 base 地址（如 http://192.168.1.5:8080），画面的来源；
 *   空串表示同源部署（相对路径 /api，开发时走 vite 代理），持久化到 localStorage。
 * - 启动时尝试从后端 /api/app-config 拉取功能开关，后端不可用时保持默认。
 */
export const useAppConfigStore = defineStore('app-config', () => {
  const loaded = ref(false)
  const bluetoothEnabled = ref(true)

  /** 后端服务地址（含协议与端口，末尾不带 /），空串 = 同源相对路径 */
  const backendUrl = ref(loadBackendUrl())

  /** 保存后端地址；统一去掉末尾斜杠 */
  function setBackendUrl(url: string) {
    const trimmed = url.trim().replace(/\/+$/, '')
    backendUrl.value = trimmed
    try {
      if (trimmed) localStorage.setItem(BACKEND_URL_KEY, trimmed)
      else localStorage.removeItem(BACKEND_URL_KEY)
    } catch {
      /* 存储不可用时静默 */
    }
  }

  /** 把 /api/... 相对路径拼成完整地址；未配置后端地址时原样返回（同源部署） */
  function apiUrl(path: string): string {
    if (!backendUrl.value) return path
    return backendUrl.value + (path.startsWith('/') ? path : `/${path}`)
  }

  async function load() {
    try {
      const res = await fetch(apiUrl('/api/app-config'))
      if (res.ok) {
        const body = await res.json()
        if (body.code === 0 && body.data) {
          bluetoothEnabled.value = body.data.bluetoothEnabled !== false
        }
      }
    } catch {
      // 忽略：后端不可用时按默认行为处理
    } finally {
      loaded.value = true
    }
  }

  return { loaded, bluetoothEnabled, load, backendUrl, setBackendUrl, apiUrl }
})
