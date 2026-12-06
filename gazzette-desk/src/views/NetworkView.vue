<script setup lang="ts">
import { onMounted } from 'vue'
import { useRouter } from 'vue-router'
import PixelIcon from '@/components/PixelIcon.vue'
import { useDisplayStore } from '@/stores/display'

const store = useDisplayStore()
const router = useRouter()

/** 触发设备从云端拉取画面（pull_now） */
async function pullCloud() {
  await store.pullFromNetwork()
}

onMounted(async () => {
  // 蓝牙在线时查询开发板网络状态，未联网则自动弹出 WiFi 配置；
  // 云端模式下（设备 MQTT 在线）无需蓝牙也能停留在本页
  if (store.ble.connected) {
    try {
      await store.refreshWifiStatus()
      if (!store.wifi.linkConnected) store.openModal('wifi')
    } catch {
      store.openModal('wifi')
    }
  }
})
</script>

<template>
  <div class="net">
    <div class="net__card">
      <div class="net__mark" :class="{ 'net__mark--on': store.wifi.linkConnected }">
        <PixelIcon :name="store.wifi.linkConnected ? 'check' : 'wifi'" :size="34" />
      </div>

      <h1 class="net__title">
        {{ store.wifi.linkConnected ? '设备已联网' : '网络连接中…' }}
      </h1>

      <p v-if="store.wifi.linkConnected" class="net__sub">
        {{ store.wifi.ip }} · {{ store.wifi.rssi }} dBm ·
        {{ store.wifi.deviceUrl ? `后端 ${store.wifi.deviceUrl}` : '后端地址未写入设备' }}
      </p>
      <p v-else class="net__sub">
        正在等待开发板接入 WiFi；首次使用请在弹窗中完成配网
      </p>

      <div class="net__actions">
        <button
          v-if="!store.wifi.linkConnected"
          class="btn btn--primary btn--block"
          @click="store.openModal('wifi')"
        >
          <PixelIcon name="wifi" :size="15" />
          打开网络配置
        </button>
        <button
          v-if="store.wifi.linkConnected || store.isCloudOnline()"
          class="btn btn--block"
          :class="{ 'btn--primary': store.ble.cloudMode === 'cloud' }"
          :disabled="store.ble.pullState === 'pulling'"
          @click="pullCloud"
        >
          <PixelIcon name="send" :size="15" />
          {{
            store.ble.pullState === 'pulling'
              ? '拉取中…（刷屏约 15~22s）'
              : store.ble.connected
                ? '立即拉取云端画面（蓝牙）'
                : '立即拉取云端画面（MQTT）'
          }}
        </button>
        <button
          class="btn btn--block"
          :class="{ 'btn--primary': !store.wifi.linkConnected }"
          @click="router.push({ name: 'canvas' })"
        >
          {{ store.wifi.linkConnected ? '返回工作台' : '稍后再说' }}
        </button>
      </div>

      <div v-if="store.ble.logs.length" class="term">
        <p v-for="(line, i) in store.ble.logs.slice(-6)" :key="i">{{ line }}</p>
      </div>
    </div>
  </div>
</template>

<style scoped>
.net {
  flex: 1;
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 32px 16px;
}

.net__card {
  width: 100%;
  max-width: 420px;
  padding: 28px 24px;
  border: 2px solid var(--ink);
  background: var(--paper-2);
  box-shadow: var(--shadow-lg);
}

.net__mark {
  display: flex;
  align-items: center;
  justify-content: center;
  width: 64px;
  height: 64px;
  margin-bottom: 16px;
  border: 2px solid var(--ink);
  background: var(--paper-3);
  color: var(--muted);
  box-shadow: var(--shadow-sm);
}

.net__mark--on {
  background: var(--accent-soft);
  color: var(--ink);
}

.net__title {
  font-size: 20px;
  font-weight: 700;
  letter-spacing: 0.2em;
}

.net__sub {
  margin-top: 8px;
  color: var(--muted);
  font-size: 10px;
  line-height: 1.8;
}

.net__actions {
  display: flex;
  flex-direction: column;
  gap: 10px;
  margin-top: 20px;
}

.term {
  margin-top: 18px;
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
