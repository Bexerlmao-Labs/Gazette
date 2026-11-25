<script setup lang="ts">
import { ref } from 'vue'
import AppModal from '@/components/AppModal.vue'
import PixelIcon from '@/components/PixelIcon.vue'
import { useAppConfigStore } from '@/stores/app-config'
import { useDisplayStore } from '@/stores/display'

const appConfig = useAppConfigStore()
const store = useDisplayStore()

const url = ref(appConfig.backendUrl)
const saved = ref(false)
const syncing = ref(false)

function save() {
  appConfig.setBackendUrl(url.value)
  url.value = appConfig.backendUrl
  saved.value = true
  store.notify('后端地址已保存')
  setTimeout(() => (saved.value = false), 1500)
}

/** 顺手把地址经蓝牙写入开发板（server_set，设备拉画面用） */
async function sync() {
  syncing.value = true
  try {
    await store.syncBackendUrlToDevice()
  } finally {
    syncing.value = false
  }
}
</script>

<template>
  <AppModal title="后端服务" subtitle="BACKEND SERVICE" @close="store.closeModal()">
    <p class="lead">
      前端从这台服务器拉取云端场景与画面；配网后也可写入开发板，供其联网拉取画面。
    </p>

    <div class="field">
      <label class="label" for="backend-url">服务地址</label>
      <input
        id="backend-url"
        v-model="url"
        class="input"
        placeholder="http://192.168.1.5:8080（留空 = 同源 /api）"
        spellcheck="false"
        @keyup.enter="save"
      />
      <p class="hint">
        当前：<code>{{ appConfig.backendUrl || '同源（未单独配置）' }}</code>
      </p>
      <button class="btn btn--primary btn--block" @click="save">
        <PixelIcon :name="saved ? 'check' : 'plug'" :size="14" />
        {{ saved ? '已保存' : '保存地址' }}
      </button>
    </div>

    <div class="divider" />

    <button
      class="btn btn--block"
      :disabled="!store.ble.connected || !appConfig.backendUrl || syncing"
      @click="sync"
    >
      <PixelIcon name="send" :size="14" />
      {{ syncing ? '写入中…' : '写入开发板（server_set）' }}
    </button>
    <p v-if="!store.ble.connected" class="hint">连接蓝牙后可写入开发板</p>
    <p v-else-if="store.wifi.deviceUrl" class="hint ok">
      开发板当前地址：{{ store.wifi.deviceUrl }}
    </p>

    <div v-if="store.ble.logs.length" class="term">
      <p v-for="(line, i) in store.ble.logs.slice(-4)" :key="i">{{ line }}</p>
    </div>
  </AppModal>
</template>

<style scoped>
.lead {
  color: var(--muted);
  font-size: 10px;
  line-height: 1.8;
}

.field {
  display: flex;
  flex-direction: column;
  gap: 6px;
}

.hint {
  color: var(--muted);
  font-size: 9.5px;
  line-height: 1.7;
}

.hint code {
  color: var(--ink-2);
}

.hint.ok {
  color: var(--ink);
}

.term {
  padding: 10px;
  background: var(--board);
  border: 2px solid var(--ink);
  color: #c9c2ae;
  font-size: 9.5px;
  line-height: 1.7;
  overflow: hidden;
}

.term p {
  white-space: nowrap;
  overflow: hidden;
  text-overflow: ellipsis;
}
</style>
