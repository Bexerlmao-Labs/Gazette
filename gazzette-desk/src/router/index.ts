import { createRouter, createWebHistory } from 'vue-router'
import { useDisplayStore } from '@/stores/display'
import { useAppConfigStore } from '@/stores/app-config'
import ConnectView from '../views/ConnectView.vue'
import StudioView from '../views/StudioView.vue'
import CanvasView from '../views/CanvasView.vue'
import NetworkView from '../views/NetworkView.vue'

const router = createRouter({
  history: createWebHistory(import.meta.env.BASE_URL),
  routes: [
    {
      path: '/connect',
      name: 'connect',
      component: ConnectView,
    },
    {
      // 唯一主页面：像素画布 + 左侧组件库（StudioView 提供页头与弹窗布局）
      path: '/',
      component: StudioView,
      children: [
        { path: '', name: 'canvas', component: CanvasView },
        // 网络设置向导：推送画面后跳转，展示「网络连接中」并引导 WiFi 配网
        { path: 'network', name: 'network', component: NetworkView },
      ],
    },
    { path: '/:pathMatch(.*)*', redirect: '/' },
  ],
})

/**
 * 路由守卫：
 * - 已连接蓝牙时从连接页进入主界面；
 * - 云端模式（设备 MQTT 在线/已注册）不再强制蓝牙连接 —— 蓝牙仅配网用，
 *   未连接蓝牙也可直接使用工作台（画面与指令走云端 MQTT）。 */
router.beforeEach(async (to) => {
  const config = useAppConfigStore()
  if (!config.loaded) await config.load()

  const store = useDisplayStore()

  // 开发者模式（后端 bluetooth-enabled=false）：不强制跳转，
  // 但仍允许进入连接页手动连接蓝牙
  if (!config.bluetoothEnabled) {
    if (store.ble.connected && to.name === 'connect') return { name: 'canvas' }
    return true
  }

  if (store.ble.connected && to.name === 'connect') return { name: 'canvas' }
  return true
})

export default router
