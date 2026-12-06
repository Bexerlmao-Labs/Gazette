<script setup lang="ts">
import { useRouter } from 'vue-router'
import PixelIcon from '@/components/PixelIcon.vue'
import { useDisplayStore } from '@/stores/display'
import { useAppConfigStore } from '@/stores/app-config'

const store = useDisplayStore()
const appConfig = useAppConfigStore()
const router = useRouter()

/** 点击「未连接」状态：无论是否开发者模式都引导连接蓝牙 */
function onStatusClick() {
  if (!store.ble.connected) {
    router.push({ name: 'connect' })
  }
}

/** 蓝牙推送完成后跳转「网络连接中」，引导配网/确认联网 */
async function onPush() {
  await store.push()
  router.push({ name: 'network' })
}
</script>

<template>
  <header class="hd">
    <div class="hd__brand">
      <svg
        class="hd__mark"
        viewBox="0 0 8 8"
        width="34"
        height="34"
        shape-rendering="crispEdges"
        aria-hidden="true"
      >
        <rect width="8" height="8" fill="#1d1c18" />
        <rect x="1" y="1" width="2" height="2" fill="#df5430" />
        <rect x="4" y="1" width="1" height="1" fill="#f4efe3" />
        <rect x="5" y="2" width="2" height="2" fill="#ffc857" />
        <rect x="2" y="4" width="2" height="2" fill="#f4efe3" />
        <rect x="4" y="5" width="3" height="1" fill="#6fd3be" />
        <rect x="1" y="6" width="1" height="1" fill="#ffc857" />
      </svg>
      <span class="hd__names">
        <strong>GAZETTE DESK</strong>
        <em>E-PAPER BLE STUDIO</em>
      </span>
    </div>

    <div class="hd__right">
      <!-- 蓝牙状态: 仅配网用，未连接时点击引导连接 -->
      <button
        class="status"
        :class="{ 'is-on': store.ble.connected }"
        type="button"
        :title="store.ble.connected ? store.ble.deviceName : '蓝牙仅用于配网，点击连接设备'"
        @click="onStatusClick"
      >
        <i class="status__dot" />
        <span class="status__label">{{
          store.ble.connected ? '蓝牙已连' : '未连接'
        }}</span>
      </button>

      <!-- 设备在线状态（云端 MQTT）：与蓝牙状态并排展示 -->
      <span
        v-if="store.cloud.deviceId"
        class="status status--static"
        :class="{ 'is-on': store.isCloudOnline() }"
        :title="store.isCloudOnline()
          ? '设备已接入云端 MQTT'
          : `设备离线（最后在线 ${store.cloud.lastOnlineAt || '未知'}）`"
      >
        <i class="status__dot" />
        <span class="status__label">MQTT {{ store.isCloudOnline() ? '在线' : '离线' }}</span>
      </span>

      <!-- 网络配置（含 WiFi + 后端服务地址）：未配置后端时高亮警示 -->
      <button
        class="btn btn--sm"
        :class="appConfig.backendUrl ? 'btn--ghost' : 'btn--warn'"
        type="button"
        :title="appConfig.backendUrl || '尚未配置后端地址，点击打开网络配置'"
        @click="store.openModal('wifi')"
      >
        <PixelIcon :name="appConfig.backendUrl ? 'wifi' : 'plug'" :size="14" />
        {{ appConfig.backendUrl ? '网络配置' : '网络配置！' }}
      </button>
      <button
        class="btn btn--ghost btn--sm"
        @click="store.openModal('settings')"
      >
        <PixelIcon name="gear" :size="14" />
        屏幕设置
      </button>

      <button class="btn btn--ghost btn--sm" @click="store.openModal('datasource')">
        <PixelIcon name="code" :size="14" />
        数据源
      </button>

      <button class="btn btn--ghost btn--sm" @click="store.openModal('wifi')">
        <PixelIcon name="wifi" :size="14" />
        网络配置
      </button>
      <button class="btn btn--ghost btn--sm" @click="store.openModal('export')">
        <PixelIcon name="download" :size="14" />
        导出
      </button>
      <button
        class="btn btn--primary"
        :disabled="store.ble.pushing || !store.ble.connected"
        @click="onPush"
      >
        <PixelIcon name="send" :size="15" />
        {{ store.ble.pushing ? '推送中…' : '蓝牙推送' }}
      </button>
    </div>
  </header>
</template>

<style scoped>
.hd {
  position: sticky;
  top: 0;
  z-index: 20;
  display: flex;
  align-items: center;
  gap: 18px;
  height: 68px;
  padding: 0 24px;
  border-bottom: 2px solid var(--ink);
  background: var(--paper);
}

.hd__brand {
  display: flex;
  align-items: center;
  gap: 12px;
}

.hd__mark {
  border: 2px solid var(--ink);
  box-shadow: var(--shadow-sm);
}

.hd__names {
  display: flex;
  flex-direction: column;
  line-height: 1.15;
}

.hd__names strong {
  font-size: 17px;
  font-weight: 700;
  letter-spacing: 0.22em;
}

.hd__names em {
  margin-top: 4px;
  color: var(--muted);
  font-size: 9px;
  font-style: normal;
  letter-spacing: 0.2em;
}

.hd__right {
  display: flex;
  align-items: center;
  gap: 8px;
  margin-left: auto;
}

/* 蓝牙状态按钮 */
.status {
  display: inline-flex;
  align-items: center;
  gap: 8px;
  padding: 7px 12px;
  border: 2px dashed var(--muted);
  color: var(--muted);
  font-size: 11px;
  letter-spacing: 0.08em;
  cursor: pointer;
}

.status:hover {
  border-color: var(--ink);
  color: var(--ink);
}

.status.is-on {
  border-style: solid;
  border-color: var(--ink);
  color: var(--ink);
  background: var(--accent-soft);
  cursor: default;
}

.status__dot {
  width: 8px;
  height: 8px;
  border: 2px solid currentColor;
  background: var(--paper);
}

.status.is-on .status__dot {
  background: var(--accent);
}

/* 设备在线状态徽标（非按钮） */
.status--static {
  cursor: default;
  border-style: solid;
}

.status--static:hover {
  border-color: var(--muted);
  color: var(--muted);
}

.status--static.is-on:hover {
  border-color: var(--ink);
  color: var(--ink);
}

/* 网络配置按钮 */
.btn--warn {
  border-color: var(--accent);
  color: var(--accent);
  font-weight: 700;
}
.status__label {
  max-width: 120px;
  overflow: hidden;
  white-space: nowrap;
  text-overflow: ellipsis;
}

@media (max-width: 1080px) {
  .hd {
    gap: 10px;
  }

  .hd__names em {
    display: none;
  }

}

@media (max-width: 860px) {
  .btn--ghost {
    width: 32px;
    padding: 0;
  }

  .btn--ghost:deep(svg) {
    margin: 0;
  }
}

@media (max-width: 720px) {
  .hd {
    height: 60px;
    padding: 0 14px;
  }

  .hd__names strong {
    font-size: 14px;
    letter-spacing: 0.16em;
  }

  .status__label {
    display: none;
  }

  .status {
    padding: 0 8px;
  }
}
</style>
