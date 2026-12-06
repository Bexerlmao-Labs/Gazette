<script setup lang="ts">
import { computed, onMounted, watch } from 'vue'
import { useRouter } from 'vue-router'
import PixelIcon from '@/components/PixelIcon.vue'
import { useDisplayStore } from '@/stores/display'

const store = useDisplayStore()
const router = useRouter()

// 连接成功后自动进入工作台
watch(
  () => store.ble.connected,
  (on) => {
    if (on) router.replace({ name: 'canvas' })
  },
)

// 页面打开即尝试自动重连之前授权过的设备（首次仍需手动选择一次）
onMounted(() => {
  store.tryAutoReconnect()
})

/** 不支持时的具体诊断提示 */
const warnText = computed(() => {
  if (store.ble.supported) return ''
  if (store.ble.unsupportedReason === 'insecure') {
    return '当前页面通过非安全源（HTTP）打开，Web Bluetooth 仅在 HTTPS 或 localhost 下可用：请用 localhost 访问，或给后端配置 HTTPS 后重试'
  }
  return '当前浏览器未启用 Web Bluetooth：请确认已用新版 Edge/Chrome 并在系统蓝牙开启的电脑上访问；Edge 可访问 edge://flags/#enable-web-bluetooth 手动开启后重启浏览器'
})
</script>

<template>
  <div class="gate">
    <div class="gate__card">
      <div class="gate__mark">
        <PixelIcon name="bluetooth" :size="34" />
      </div>

      <h1 class="gate__title">GAZETTE DESK</h1>
      <p class="gate__sub">墨水屏蓝牙工作台 · E-PAPER BLE STUDIO</p>

      <div class="gate__steps">
        <div class="gate__step">
          <span class="gate__num">1</span>
          <div>
            <strong>不要在系统蓝牙里配对</strong>
            <p>若之前已手动配对过，请先在系统蓝牙设置中删除配对记录，否则连接会被系统踢断</p>
          </div>
        </div>
        <div class="gate__step">
          <span class="gate__num">2</span>
          <div>
            <strong>蓝牙只用于配网</strong>
            <p>连接蓝牙仅为了写入 WiFi、后端地址与 MQTT 地址；日常画面与指令全部走云端 MQTT，无需连蓝牙</p>
          </div>
        </div>
        <div class="gate__step">
          <span class="gate__num">3</span>
          <div>
            <strong>同步信息并注册</strong>
            <p>连接后自动读取设备信息/网络状态，并向云端注册设备；配好网即可断开蓝牙，设备后续自动上线</p>
          </div>
        </div>
      </div>

      <p v-if="warnText" class="gate__warn">{{ warnText }}</p>

      <button
        class="btn btn--primary btn--block gate__btn"
        :disabled="store.ble.connecting || !store.ble.supported"
        @click="store.connectBluetooth()"
      >
        <PixelIcon name="bluetooth" :size="16" />
        {{ store.ble.connecting ? '连接中…' : '连接蓝牙设备' }}
      </button>

      <button
        v-if="store.ble.connected"
        class="btn btn--block gate__btn"
        @click="router.replace({ name: 'canvas' })"
      >
        进入工作台
      </button>

      <div v-if="store.ble.logs.length" class="gate__term">
        <p v-for="(line, i) in store.ble.logs.slice(-6)" :key="i">{{ line }}</p>
      </div>
    </div>
  </div>
</template>

<style scoped>
.gate {
  flex: 1;
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 32px 16px;
}

.gate__card {
  width: 100%;
  max-width: 420px;
  padding: 28px 24px;
  border: 2px solid var(--ink);
  background: var(--paper-2);
  box-shadow: var(--shadow-lg);
}

.gate__mark {
  display: flex;
  align-items: center;
  justify-content: center;
  width: 64px;
  height: 64px;
  margin-bottom: 16px;
  border: 2px solid var(--ink);
  background: var(--accent-soft);
  color: var(--ink);
  box-shadow: var(--shadow-sm);
}

.gate__title {
  font-size: 22px;
  font-weight: 700;
  letter-spacing: 0.26em;
}

.gate__sub {
  margin-top: 6px;
  color: var(--muted);
  font-size: 9px;
  letter-spacing: 0.18em;
  text-transform: uppercase;
}

.gate__steps {
  display: flex;
  flex-direction: column;
  gap: 12px;
  margin-top: 22px;
}

.gate__step {
  display: flex;
  gap: 12px;
  align-items: flex-start;
}

.gate__num {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 22px;
  height: 22px;
  flex: none;
  border: 2px solid var(--ink);
  background: var(--paper-3);
  font-size: 10px;
  font-weight: 700;
}

.gate__step strong {
  font-size: 12px;
  letter-spacing: 0.06em;
}

.gate__step p {
  margin-top: 2px;
  color: var(--muted);
  font-size: 10px;
  line-height: 1.6;
}

.gate__warn {
  margin-top: 16px;
  padding: 8px 10px;
  border: 2px dashed var(--accent);
  color: var(--accent);
  font-size: 10px;
  letter-spacing: 0.04em;
}

.gate__btn {
  margin-top: 22px;
}

.gate__btn + .gate__btn {
  margin-top: 10px;
}

.gate__term {
  margin-top: 16px;
  padding: 10px;
  background: var(--board);
  border: 2px solid var(--ink);
  color: #c9c2ae;
  font-size: 9.5px;
  line-height: 1.7;
  overflow: hidden;
}

.gate__term p {
  white-space: nowrap;
  overflow: hidden;
  text-overflow: ellipsis;
}

.gate__term p:last-child {
  color: var(--accent-2);
}
</style>
