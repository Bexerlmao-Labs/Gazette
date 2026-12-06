<script setup lang="ts">
import { onMounted, ref } from 'vue'
import AppModal from '@/components/AppModal.vue'
import PixelIcon from '@/components/PixelIcon.vue'
import { useDisplayStore } from '@/stores/display'
import { useAppConfigStore } from '@/stores/app-config'

const store = useDisplayStore()
const appConfig = useAppConfigStore()

/** 后端服务地址（可编辑，保存后可一键写入开发板） */
const backendUrl = ref(appConfig.backendUrl)
const backendSaved = ref(false)
const syncing = ref(false)

/** 设备 MQTT broker 地址（保存后配网时随 server_set 一并写入设备） */
const mqttUrl = ref(appConfig.mqttUrl)
const mqttSaved = ref(false)

function saveBackend() {
  appConfig.setBackendUrl(backendUrl.value)
  backendUrl.value = appConfig.backendUrl
  backendSaved.value = true
  store.notify('后端地址已保存')
  setTimeout(() => (backendSaved.value = false), 1500)
}

function saveMqtt() {
  appConfig.setMqttUrl(mqttUrl.value)
  mqttUrl.value = appConfig.mqttUrl
  mqttSaved.value = true
  store.notify('MQTT 地址已保存')
  setTimeout(() => (mqttSaved.value = false), 1500)
}

/** 把后端地址经蓝牙写入开发板（server_set，设备拉画面用） */
async function syncBackend() {
  syncing.value = true
  try {
    await store.syncBackendUrlToDevice()
  } finally {
    syncing.value = false
  }
}

onMounted(() => {
  // 打开弹窗时刷新开发板当前网络状态
  if (store.ble.connected) store.refreshWifiStatus().catch(() => {})
})
</script>

<template>
  <AppModal title="网络配置" subtitle="WIFI & BACKEND" @close="store.closeModal()">
    <!-- 开发板当前状态 -->
    <div class="status" :class="{ 'status--on': store.wifi.linkConnected }">
      <PixelIcon :name="store.wifi.linkConnected ? 'wifi' : 'bluetooth'" :size="14" />
      <template v-if="store.wifi.linkConnected">
        <span>已联网 · {{ store.wifi.ip }} · {{ store.wifi.rssi }} dBm</span>
        <button class="status__btn" type="button" @click="store.disconnectBoardWifi()">
          断开
        </button>
      </template>
      <span v-else-if="store.ble.connected">开发板未联网</span>
      <span v-else>请先在首页连接蓝牙设备</span>
    </div>

    <div class="field">
      <label class="label" for="wifi-ssid">WiFi 名称</label>
      <input
        id="wifi-ssid"
        v-model="store.wifi.ssid"
        class="input"
        placeholder="Studio-2.4G"
        spellcheck="false"
      />
    </div>

    <div class="field">
      <label class="label" for="wifi-pwd">WiFi 密码</label>
      <input
        id="wifi-pwd"
        v-model="store.wifi.password"
        class="input"
        type="password"
        placeholder="••••••••（开放网络留空）"
        spellcheck="false"
      />
    </div>

    <button
      class="btn btn--primary btn--block"
      :disabled="store.wifiWriting || !store.ble.connected"
      @click="store.writeWifiConfig()"
    >
      <PixelIcon name="wifi" :size="15" />
      {{ store.wifiWriting ? '配网中…' : '通过蓝牙配网' }}
    </button>

    <div class="divider" />

    <!-- 后端服务地址（画面来源）：与配网同处一处，未配置时强提醒 -->
    <p class="section-title">后端服务 · 画面来源</p>
    <div v-if="!appConfig.backendUrl" class="notice">
      <PixelIcon name="plug" :size="13" />
      <span>尚未配置后端地址！不配置的话，设备联网后不知道去哪里拉取画面，请填写下方地址并保存、写入开发板</span>
    </div>
    <div class="field">
      <label class="label" for="backend-url">服务地址</label>
      <input
        id="backend-url"
        v-model="backendUrl"
        class="input"
        placeholder="http://192.168.1.5:8080（留空 = 同源 /api）"
        spellcheck="false"
        @keyup.enter="saveBackend"
      />
      <p class="hint">
        当前：<code>{{ appConfig.backendUrl || '同源（未单独配置）' }}</code>
        <template v-if="store.wifi.deviceUrl"> · 开发板：<code>{{ store.wifi.deviceUrl }}</code></template>
      </p>
      <div class="field__row">
        <button class="btn" @click="saveBackend">
          <PixelIcon :name="backendSaved ? 'check' : 'plug'" :size="14" />
          {{ backendSaved ? '已保存' : '保存地址' }}
        </button>
        <button
          class="btn btn--primary"
          :disabled="(!store.ble.connected && !store.isCloudOnline()) || !appConfig.backendUrl || syncing"
          @click="syncBackend"
        >
          <PixelIcon name="send" :size="14" />
          {{ syncing ? '写入中…' : store.ble.connected ? '写入开发板（蓝牙）' : '下发设备（MQTT）' }}
        </button>
      </div>
      <p v-if="!store.ble.connected && !store.isCloudOnline()" class="hint">
        连接蓝牙（配网）或等待设备 MQTT 上线后可写入
      </p>
    </div>

    <div class="divider" />

    <!-- 设备 MQTT broker 地址：配网时经蓝牙写入设备，之后指令/画面全部走云端 -->
    <p class="section-title">设备 MQTT · 指令与画面推送</p>
    <div class="field">
      <label class="label" for="mqtt-url">MQTT 地址</label>
      <input
        id="mqtt-url"
        v-model="mqttUrl"
        class="input"
        placeholder="mqtt://192.168.0.243:1883（留空 = 不启用，设备走 HTTP 轮询）"
        spellcheck="false"
        @keyup.enter="saveMqtt"
      />
      <p class="hint">
        配网时随 server_set 一并经蓝牙写入设备（mqtt_set）；之后指令与画面全部走云端。
        当前：<code>{{ appConfig.mqttUrl || '未配置' }}</code>
      </p>
      <button class="btn" @click="saveMqtt">
        <PixelIcon :name="mqttSaved ? 'check' : 'plug'" :size="14" />
        {{ mqttSaved ? '已保存' : '保存 MQTT 地址' }}
      </button>
    </div>

    <div v-if="store.ble.logs.length" class="term">
      <p v-for="(line, i) in store.ble.logs.slice(-6)" :key="i">{{ line }}</p>
    </div>
  </AppModal>
</template>

<style scoped>
.status {
  display: flex;
  align-items: center;
  gap: 8px;
  padding: 8px 10px;
  border: 2px dashed var(--muted);
  color: var(--muted);
  font-size: 10px;
  letter-spacing: 0.04em;
}

.status--on {
  border-style: solid;
  border-color: var(--ink);
  color: var(--ink);
  background: var(--accent-soft);
}

.status__btn {
  margin-left: auto;
  padding: 3px 8px;
  border: 2px solid var(--ink);
  font-size: 9px;
  letter-spacing: 0.06em;
}

.status__btn:hover {
  background: var(--paper-3);
}

.section-title {
  color: var(--ink-2);
  font-size: 11px;
  font-weight: 700;
  letter-spacing: 0.1em;
}

/* 未配置后端时的强提醒（accent 高亮 + 虚线框） */
.notice {
  display: flex;
  align-items: flex-start;
  gap: 8px;
  padding: 10px;
  border: 2px dashed var(--accent);
  background: var(--accent-soft);
  color: var(--ink);
  font-size: 10px;
  font-weight: 700;
  line-height: 1.7;
}

.field {
  display: flex;
  flex-direction: column;
  gap: 6px;
}

.field__row {
  display: flex;
  gap: 8px;
}

.field__row .btn {
  flex: 1;
}

.hint {
  color: var(--muted);
  font-size: 9.5px;
  line-height: 1.7;
}

.hint code {
  color: var(--ink-2);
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
