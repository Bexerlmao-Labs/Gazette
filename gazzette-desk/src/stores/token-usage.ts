import { defineStore } from 'pinia'
import { reactive, ref } from 'vue'
import { useAppConfigStore } from '@/stores/app-config'

/**
 * AI 用量数据源（GLM / DeepSeek，两家完全分开，无融合 ai.*）。
 *
 * - 配置按需进行（"用什么配什么"）：只在使用了对应组件时才需要配置该数据源；
 * - 服务端 t_ai_key 按【每个 Key/凭据一行】分开存储（敏感字段 AES 加密），
 *   支持同一平台配多个 Key 并单独启停；本地仅记住最后一次填写的 API Key 便于回填；
 * - 用量饼图 = 平台侧各 API Key 的用量分布（与本系统注册几个 Key 无关）；
 * - 画布展示一律用虚拟示例内容（见 library/variables.ts），真实数据服务端渲染时注入。
 */
export type TokenProvider = 'glm' | 'deepseek'

/** 认证方式：api_key（仅余额）/ platform_cookie（平台登录态，推荐）/ platform_password（账号密码，需谨慎） */
export type AuthType = 'api_key' | 'platform_cookie' | 'platform_password'

/** 服务端返回的单条凭据（t_ai_key 一行；敏感字段不出库） */
export interface KeyInfo {
  id: number
  label: string | null
  authType: AuthType | null
  /** API Key 尾号（便于识别） */
  keyTail: string | null
  enabled: boolean
  hasAccount: boolean
  hasCookie: boolean
}

export interface ProviderState {
  configured: boolean
  keys: KeyInfo[]
}

export interface SaveAuthPayload {
  /** 更新时传；null/缺省=新增 */
  id?: number
  label?: string
  authType?: AuthType
  apiKey?: string
  account?: string
  password?: string
  cookie?: string
  enabled?: boolean
}

const STORAGE_KEY = 'pixelink.token-usage.keys'

const emptyState = (): ProviderState => ({ configured: false, keys: [] })

export const useTokenUsageStore = defineStore('token-usage', () => {
  /** 本地回填用（仅 API Key；账号密码/Cookie 不落本地） */
  const keys = reactive<Record<string, string>>({ glm: '', deepseek: '' })
  const status = reactive<Record<string, ProviderState>>({ glm: emptyState(), deepseek: emptyState() })
  /** 最近一次拉取的数据集片段（状态提示用） */
  const usage = reactive<Record<string, unknown>>({})
  const loading = reactive<Record<string, boolean>>({ glm: false, deepseek: false })
  const error = ref('')

  /* 本地恢复 */
  try {
    const raw = localStorage.getItem(STORAGE_KEY)
    if (raw) Object.assign(keys, JSON.parse(raw))
  } catch {
    /* 忽略损坏的本地数据 */
  }

  function persist() {
    try {
      localStorage.setItem(STORAGE_KEY, JSON.stringify(keys))
    } catch {
      /* 忽略 */
    }
  }

  function providerLabel(provider: TokenProvider | null) {
    if (provider === 'glm') return '智谱 GLM'
    if (provider === 'deepseek') return 'DeepSeek'
    return '凭据'
  }

  /** 组件是否已具备配置 */
  function isReady(provider: string): boolean {
    return status[provider]?.configured ?? false
  }

  /** 新增/更新凭据：id 缺省=新增（provider 必填）；更新时 provider 可传 null（只提交填写的字段） */
  async function save(provider: TokenProvider | null, payload: SaveAuthPayload) {
    error.value = ''
    try {
      const res = await fetch(useAppConfigStore().apiUrl('/api/token-usage/keys'), {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ ...(provider ? { provider } : {}), ...payload }),
      })
      const body = await res.json()
      if (body.code !== 0) throw new Error(body.message)
      if (provider && payload.apiKey) {
        keys[provider] = payload.apiKey
        persist()
      }
      await loadStatus()
      if (provider) await refresh(provider)
      return true
    } catch (e) {
      error.value = `${providerLabel(provider)}: ${e instanceof Error ? e.message : String(e)}`
      return false
    }
  }

  /** 删除凭据 */
  async function removeKey(id: number) {
    error.value = ''
    try {
      const res = await fetch(useAppConfigStore().apiUrl(`/api/token-usage/keys/${id}`), { method: 'DELETE' })
      const body = await res.json()
      if (body.code !== 0) throw new Error(body.message)
      await loadStatus()
      return true
    } catch (e) {
      error.value = e instanceof Error ? e.message : String(e)
      return false
    }
  }

  /** 启用/停用凭据 */
  async function toggleKey(id: number, enabled: boolean) {
    return save(null, { id, enabled })
  }

  /** 拉取数据集片段（测试连通性，画布仍用虚拟内容） */
  async function refresh(provider: TokenProvider) {
    loading[provider] = true
    try {
      const res = await fetch(useAppConfigStore().apiUrl(`/api/token-usage/usage?provider=${provider}`))
      const body = await res.json()
      if (body.code !== 0) throw new Error(body.message)
      usage[provider] = body.data?.[provider] ?? null
    } catch (e) {
      error.value = `${providerLabel(provider)}: ${e instanceof Error ? e.message : String(e)}`
    } finally {
      loading[provider] = false
    }
  }

  /** 查询服务端凭据列表与配置状态 */
  async function loadStatus() {
    try {
      const res = await fetch(useAppConfigStore().apiUrl('/api/token-usage/keys'))
      const body = await res.json()
      if (body.code === 0 && body.data) {
        for (const p of ['glm', 'deepseek'] as TokenProvider[]) {
          status[p] = { ...emptyState(), ...(body.data[p] ?? {}) }
        }
      }
    } catch {
      /* 后端不可用时忽略 */
    }
  }

  return { keys, status, usage, loading, error, isReady, providerLabel, save, removeKey, toggleKey, refresh, loadStatus }
})
