<script setup lang="ts">
/**
 * 数据源设置 —— API Key / 平台登录态统一配置入口。
 *
 * 「用什么配什么」：只显示当前画布上组件实际依赖的数据源
 *   - 放了 GLM 用量组件 → 显示 GLM；放了 DS 组件 → 显示 DeepSeek
 *   - 未放置任何组件时   → 显示全部（从顶栏主动进入）
 *
 * 凭证按【每个 Key/凭据一行】分开存储（t_ai_key）：
 *   - 每个平台可配多个 Key/凭据，列表展示、单独启停、单独删除；
 *   - DeepSeek 按认证方式显示对应字段（不把 Key/账号/密码/Cookie 一次全摆出来）：
 *     api_key 仅余额 / platform_cookie 平台登录态（推荐）/ platform_password 账号密码。
 */
import { computed, onMounted, reactive, ref } from 'vue'
import AppModal from '@/components/AppModal.vue'
import PixelIcon from '@/components/PixelIcon.vue'
import { useDisplayStore } from '@/stores/display'
import { useTokenUsageStore, type AuthType, type TokenProvider } from '@/stores/token-usage'

const store = useDisplayStore()
const tokenStore = useTokenUsageStore()

/** 当前画布组件实际依赖的数据源 */
const needed = computed<Set<TokenProvider>>(() => {
  const set = new Set<TokenProvider>()
  for (const pc of store.placedComponents) {
    if (!pc.comp.needsApiKey) continue
    const p = (pc.comp.attrs.provider as string) || 'glm'
    if (p === 'glm' || p === 'deepseek') set.add(p)
  }
  return set
})

const showGlm = computed(() => needed.value.size === 0 || needed.value.has('glm'))
const showDeepseek = computed(() => needed.value.size === 0 || needed.value.has('deepseek'))

/** 新增表单本地编辑态（每个平台一份；仅显示当前认证方式需要的字段） */
const glmForm = reactive({ label: '', apiKey: '', saving: false })
const dsForm = reactive({
  label: '',
  authType: 'api_key' as AuthType,
  apiKey: '',
  account: '',
  password: '',
  cookie: '',
  saving: false,
})
const glmTest = ref('')
const dsTest = ref('')

onMounted(async () => {
  await tokenStore.loadStatus()
  glmForm.apiKey = tokenStore.keys.glm ?? ''
  const lastDs = tokenStore.status.deepseek.keys.at(-1)
  if (lastDs?.authType) dsForm.authType = lastDs.authType
})

const AUTH_LABEL: Record<string, string> = {
  api_key: 'API Key',
  platform_cookie: '平台 Cookie',
  platform_password: '账号密码',
}

/** 凭据显示名：备注 > Key 尾号 > id */
function keyName(label: string | null, tail: string | null, id: number) {
  if (label) return label
  if (tail) return `•••• ${tail}`
  return `凭据 #${id}`
}

/* GLM：备注 + API Key */
async function saveGlm() {
  glmForm.saving = true
  glmTest.value = ''
  const ok = await tokenStore.save('glm', {
    authType: 'api_key',
    label: glmForm.label,
    apiKey: glmForm.apiKey,
  })
  glmTest.value = ok ? '✓ 已保存并拉取成功' : `✗ ${tokenStore.error || '保存失败'}`
  if (ok) {
    glmForm.label = ''
    glmForm.apiKey = ''
  }
  glmForm.saving = false
}

/* DeepSeek：按认证方式保存对应字段 */
async function saveDeepseek() {
  dsForm.saving = true
  dsTest.value = ''
  const base = { label: dsForm.label, authType: dsForm.authType }
  const payload =
    dsForm.authType === 'api_key'
      ? { ...base, apiKey: dsForm.apiKey }
      : dsForm.authType === 'platform_cookie'
        ? { ...base, cookie: dsForm.cookie }
        : { ...base, account: dsForm.account, password: dsForm.password }
  const ok = await tokenStore.save('deepseek', payload)
  dsTest.value = ok ? '✓ 已保存并拉取成功' : `✗ ${tokenStore.error || '保存失败'}`
  if (ok) {
    dsForm.label = ''
    dsForm.apiKey = ''
    dsForm.account = ''
    dsForm.password = ''
    dsForm.cookie = ''
  }
  dsForm.saving = false
}

async function toggleKey(provider: TokenProvider, id: number, enabled: boolean) {
  await tokenStore.toggleKey(id, enabled)
  await tokenStore.refresh(provider)
}

async function deleteKey(provider: TokenProvider, id: number) {
  await tokenStore.removeKey(id)
  await tokenStore.refresh(provider)
}
</script>

<template>
  <AppModal title="数据源设置" subtitle="AI USAGE DATA SOURCES" @close="store.closeModal()">
    <p class="intro">
      每个平台的每个 Key/凭据分开存储（可配多个、单独启停）；敏感字段（Key/密码/Cookie）AES
      加密保存在服务端。画布上变量一律展示虚拟示例内容，设备渲染时以真实数据注入。
    </p>

    <!-- GLM -->
    <section v-if="showGlm" class="provider">
      <header class="provider__head">
        <span class="provider__name">智谱 GLM</span>
        <span class="provider__state" :class="{ on: tokenStore.status.glm.configured }">
          {{ tokenStore.status.glm.configured ? '已配置' : '未配置' }}
        </span>
      </header>

      <!-- 已存凭据列表 -->
      <ul v-if="tokenStore.status.glm.keys.length" class="keylist">
        <li v-for="k in tokenStore.status.glm.keys" :key="k.id" class="keylist__item" :class="{ off: !k.enabled }">
          <span class="keylist__name">{{ keyName(k.label, k.keyTail, k.id) }}</span>
          <span class="keylist__tag">{{ AUTH_LABEL[k.authType ?? 'api_key'] }}</span>
          <button class="mini" :title="k.enabled ? '停用' : '启用'" @click="toggleKey('glm', k.id, !k.enabled)">
            {{ k.enabled ? '停用' : '启用' }}
          </button>
          <button class="mini mini--danger" title="删除" @click="deleteKey('glm', k.id)">删除</button>
        </li>
      </ul>

      <div class="field">
        <label class="label" for="ds-glm-label">备注（可选，如"主账号"）</label>
        <input
          id="ds-glm-label"
          v-model="glmForm.label"
          class="input"
          placeholder="主账号 / 测试 Key"
          spellcheck="false"
          autocomplete="off"
        />
        <label class="label" for="ds-glm-key">API Key（账单用量 + 各 Key 用量分布）</label>
        <div class="row">
          <input
            id="ds-glm-key"
            v-model="glmForm.apiKey"
            class="input"
            type="password"
            placeholder="粘贴智谱开放平台 API Key"
            spellcheck="false"
            autocomplete="off"
          />
          <button class="btn btn--primary" :disabled="glmForm.saving || !glmForm.apiKey" @click="saveGlm">
            添加
          </button>
        </div>
        <p v-if="glmTest" class="result" :class="{ ok: glmTest.startsWith('✓') }">{{ glmTest }}</p>
        <p v-else-if="tokenStore.loading.glm" class="hint">正在拉取用量…</p>
      </div>
    </section>

    <!-- DeepSeek -->
    <section v-if="showDeepseek" class="provider">
      <header class="provider__head">
        <span class="provider__name">DeepSeek</span>
        <span class="provider__state" :class="{ on: tokenStore.status.deepseek.configured }">
          {{ tokenStore.status.deepseek.configured ? '已配置' : '未配置' }}
        </span>
      </header>

      <!-- 已存凭据列表 -->
      <ul v-if="tokenStore.status.deepseek.keys.length" class="keylist">
        <li v-for="k in tokenStore.status.deepseek.keys" :key="k.id" class="keylist__item" :class="{ off: !k.enabled }">
          <span class="keylist__name">{{ keyName(k.label, k.keyTail, k.id) }}</span>
          <span class="keylist__tag">{{ AUTH_LABEL[k.authType ?? 'api_key'] }}</span>
          <button
            class="mini"
            :title="k.enabled ? '停用' : '启用'"
            @click="toggleKey('deepseek', k.id, !k.enabled)"
          >
            {{ k.enabled ? '停用' : '启用' }}
          </button>
          <button class="mini mini--danger" title="删除" @click="deleteKey('deepseek', k.id)">删除</button>
        </li>
      </ul>

      <div class="auth-types">
        <button
          class="chip"
          :class="{ active: dsForm.authType === 'api_key' }"
          @click="dsForm.authType = 'api_key'"
        >
          API Key · 仅余额
        </button>
        <button
          class="chip"
          :class="{ active: dsForm.authType === 'platform_cookie' }"
          @click="dsForm.authType = 'platform_cookie'"
        >
          平台 Cookie · 用量（推荐）
        </button>
        <button
          class="chip"
          :class="{ active: dsForm.authType === 'platform_password' }"
          @click="dsForm.authType = 'platform_password'"
        >
          账号密码 · 用量
        </button>
      </div>

      <!-- API Key：仅余额 -->
      <div v-if="dsForm.authType === 'api_key'" class="field">
        <label class="label" for="ds-ds-label">备注（可选）</label>
        <input
          id="ds-ds-label"
          v-model="dsForm.label"
          class="input"
          placeholder="主账号 / 测试 Key"
          spellcheck="false"
          autocomplete="off"
        />
        <label class="label" for="ds-ds-key">API Key</label>
        <div class="row">
          <input
            id="ds-ds-key"
            v-model="dsForm.apiKey"
            class="input"
            type="password"
            placeholder="sk-..."
            spellcheck="false"
            autocomplete="off"
          />
          <button class="btn btn--primary" :disabled="dsForm.saving || !dsForm.apiKey" @click="saveDeepseek">
            添加
          </button>
        </div>
        <p class="hint">官方未开放用量汇总接口，此方式只能查余额；用量请选择平台 Cookie / 账号密码方式。</p>
      </div>

      <!-- 平台 Cookie：推荐 -->
      <div v-else-if="dsForm.authType === 'platform_cookie'" class="field">
        <label class="label" for="ds-ds-label2">备注（可选）</label>
        <input
          id="ds-ds-label2"
          v-model="dsForm.label"
          class="input"
          placeholder="主账号"
          spellcheck="false"
          autocomplete="off"
        />
        <label class="label" for="ds-ds-cookie">平台登录态 Cookie</label>
        <div class="row">
          <input
            id="ds-ds-cookie"
            v-model="dsForm.cookie"
            class="input"
            placeholder="浏览器登录 platform.deepseek.com 后 F12 复制 Cookie"
            spellcheck="false"
            autocomplete="off"
          />
          <button class="btn btn--primary" :disabled="dsForm.saving || !dsForm.cookie" @click="saveDeepseek">
            添加
          </button>
        </div>
        <p class="hint">
          推荐：只存 Cookie，不需要账号密码。登录 platform.deepseek.com/usage →
          F12 网络面板 → 复制任意请求的 Cookie 整段粘贴。失效后重新粘贴即可。
        </p>
      </div>

      <!-- 账号密码：需明确警告 -->
      <div v-else class="field">
        <div class="warning">
          ⚠️ 账号与密码将以 AES 加密存储在本服务端数据库中，用于模拟登录换取会话。
          平台可能通过验证码/风控拦截自动登录（此时请改用 Cookie 方式）。
          <strong>如果不信任本服务端，请勿填入。</strong>
        </div>
        <label class="label" for="ds-ds-label3">备注（可选）</label>
        <input
          id="ds-ds-label3"
          v-model="dsForm.label"
          class="input"
          placeholder="主账号"
          spellcheck="false"
          autocomplete="off"
        />
        <label class="label" for="ds-ds-account">账号（手机号/邮箱）</label>
        <input
          id="ds-ds-account"
          v-model="dsForm.account"
          class="input"
          placeholder="13800000000 / you@example.com"
          spellcheck="false"
          autocomplete="off"
        />
        <label class="label" for="ds-ds-pwd">密码</label>
        <div class="row">
          <input
            id="ds-ds-pwd"
            v-model="dsForm.password"
            class="input"
            type="password"
            placeholder="平台登录密码"
            autocomplete="new-password"
          />
          <button
            class="btn btn--primary"
            :disabled="dsForm.saving || !dsForm.account || !dsForm.password"
            @click="saveDeepseek"
          >
            添加
          </button>
        </div>
      </div>
      <p v-if="dsTest" class="result" :class="{ ok: dsTest.startsWith('✓') }">{{ dsTest }}</p>
      <p v-else-if="tokenStore.loading.deepseek" class="hint">正在拉取用量…</p>
    </section>

    <div class="acts">
      <button class="btn btn--ghost btn--block" @click="store.closeModal()">
        <PixelIcon name="close" :size="14" />
        关闭
      </button>
    </div>
  </AppModal>
</template>

<style scoped>
.intro {
  color: var(--muted);
  font-size: 9.5px;
  letter-spacing: 0.04em;
  line-height: 1.6;
}

.provider {
  display: flex;
  flex-direction: column;
  gap: 8px;
  padding: 12px;
  border: 2px solid var(--ink);
  background: var(--paper);
}

.provider__head {
  display: flex;
  align-items: center;
  justify-content: space-between;
}

.provider__name {
  font-size: 11px;
  font-weight: 700;
  letter-spacing: 0.08em;
}

.provider__state {
  color: var(--muted);
  font-size: 9px;
  letter-spacing: 0.1em;
}

.provider__state.on {
  color: var(--accent);
}

.keylist {
  display: flex;
  flex-direction: column;
  gap: 4px;
  margin: 0;
  padding: 0;
  list-style: none;
}

.keylist__item {
  display: flex;
  align-items: center;
  gap: 8px;
  padding: 5px 8px;
  border: 1px solid var(--ink);
  font-size: 9.5px;
}

.keylist__item.off {
  opacity: 0.5;
}

.keylist__name {
  flex: 1;
  min-width: 0;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
  font-weight: 600;
}

.keylist__tag {
  color: var(--muted);
  font-size: 9px;
  letter-spacing: 0.06em;
}

.mini {
  padding: 3px 8px;
  border: 1px solid var(--ink);
  background: var(--paper);
  color: var(--ink-2);
  font-size: 9px;
  font-weight: 600;
  letter-spacing: 0.06em;
  cursor: pointer;
}

.mini--danger {
  color: var(--accent);
  border-color: var(--accent);
}

.field {
  display: flex;
  flex-direction: column;
  gap: 6px;
}

.label {
  color: var(--ink-2);
  font-size: 10px;
  font-weight: 600;
  letter-spacing: 0.08em;
}

.row {
  display: flex;
  gap: 8px;
}

.row .input {
  flex: 1;
  min-width: 0;
}

.hint {
  color: var(--muted);
  font-size: 9.5px;
  letter-spacing: 0.04em;
  line-height: 1.5;
}

.warning {
  padding: 8px 10px;
  border: 2px solid var(--accent);
  color: var(--accent);
  font-size: 9.5px;
  line-height: 1.6;
  letter-spacing: 0.04em;
}

.auth-types {
  display: flex;
  flex-wrap: wrap;
  gap: 6px;
}

.chip {
  padding: 6px 10px;
  border: 1px solid var(--ink);
  background: var(--paper);
  color: var(--ink-2);
  font-size: 9.5px;
  font-weight: 600;
  letter-spacing: 0.06em;
  cursor: pointer;
}

.chip.active {
  background: var(--ink);
  color: var(--paper);
}

.result {
  font-size: 9.5px;
  letter-spacing: 0.04em;
  color: var(--accent);
}

.result.ok {
  color: var(--ink-2);
}

.acts {
  margin-top: 6px;
}
</style>
