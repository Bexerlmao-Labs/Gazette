<script setup lang="ts">
import { computed, onMounted, reactive, ref, watch } from 'vue'
import AppModal from '@/components/AppModal.vue'
import PixelIcon from '@/components/PixelIcon.vue'
import { useDisplayStore } from '@/stores/display'
import { useTokenUsageStore, type TokenProvider } from '@/stores/token-usage'

/** 组件依赖的数据源标识：glm / deepseek（两家完全分开，无融合） */
type ProviderId = TokenProvider
import { ensureFontLoaded } from './font'
import {
  chartDesignSize,
  pieDesignSize,
  placeComponent,
  renderToCells,
  textContentSize,
  type LibComponent,
} from './library'

const props = defineProps<{ comp: LibComponent }>()
const emit = defineEmits<{ close: [] }>()

const store = useDisplayStore()
const tokenStore = useTokenUsageStore()
const canvasRef = ref<HTMLCanvasElement | null>(null)

/** 本地可编辑副本：直接改内容不影响组件库定义 */
const editable = reactive<LibComponent>({
  ...props.comp,
  attrs: {
    ...props.comp.attrs,
    // 图表默认值：标题在上、点标注每 3 个点
    ...(['chart', 'pie'].includes(props.comp.kind)
      ? { 'title-pos': props.comp.attrs['title-pos'] ?? 'top' }
      : {}),
    ...(props.comp.kind === 'chart'
      ? { 'point-labels': props.comp.attrs['point-labels'] ?? '3' }
      : {}),
  },
})

const isText = computed(() => editable.kind === 'text')
const isDatetime = computed(() => editable.kind === 'datetime')
const isQr = computed(() => editable.kind === 'qr')
const isChart = computed(() => editable.kind === 'chart')
const isPie = computed(() => editable.kind === 'pie')

/* AI 用量组件：检查数据源是否已配置；未配置引导去「数据源设置」 */
const isTokenComp = computed(() => !!editable.needsApiKey)
const provider = computed<ProviderId>(() => (editable.attrs.provider as ProviderId) || 'glm')
const providerReady = computed(() => tokenStore.isReady(provider.value))

function openDataSource() {
  emit('close')
  store.openModal('datasource')
}

/** 文本/时间按内容自适应尺寸；图表/饼图按 1x 设计稿取尺寸（保证文字 1x 放得下） */
function fitContentSize() {
  if (editable.kind === 'chart') {
    const d = chartDesignSize(editable)
    editable.w = Math.min(d.w, store.width)
    editable.h = Math.min(d.h, store.height)
    return
  }
  if (editable.kind === 'pie') {
    const d = pieDesignSize(editable)
    editable.w = Math.min(d.w, store.width)
    editable.h = Math.min(d.h, store.height)
    return
  }
  const size = textContentSize(editable)
  if (!size) return
  editable.w = Math.min(size.w + 2, store.width)
  editable.h = Math.min(size.h + 2, store.height)
}

const pattern = computed(() => renderToCells(editable))
const scale = computed(() => Math.max(2, Math.min(8, Math.floor(280 / Math.max(1, editable.w)))))

function draw() {
  const canvas = canvasRef.value
  if (!canvas) return
  const w = editable.w
  const h = editable.h
  const s = scale.value
  canvas.width = w * s
  canvas.height = h * s
  const ctx = canvas.getContext('2d')
  if (!ctx) return

  ctx.fillStyle = store.bgColor
  ctx.fillRect(0, 0, canvas.width, canvas.height)

  const gap = s >= 6 ? 1 : 0
  const cells = pattern.value
  const ink = store.darkestColor.hex
  const red = store.palette.find((c) => c.name === '红')?.hex ?? '#e4574c'
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const ch = cells[y * w + x]
      if (ch !== '#' && ch !== 'R') continue
      ctx.fillStyle = ch === 'R' ? red : ink
      ctx.fillRect(x * s + gap, y * s + gap, s - gap * 2, s - gap * 2)
    }
  }
}

function placeCenter() {
  void placeComponent(
    editable,
    Math.max(0, Math.floor((store.width - editable.w) / 2)),
    Math.max(0, Math.floor((store.height - editable.h) / 2)),
  )
  emit('close')
}

onMounted(() => {
  void tokenStore.loadStatus()
  fitContentSize()
  draw()
  // 字库异步加载完成后重绘（文字点阵来自后端字库）
  void ensureFontLoaded().then((f) => {
    if (f) {
      fitContentSize()
      draw()
    }
  })
})
watch(
  () => [
    editable.template,
    editable.attrs.format,
    editable.w,
    editable.h,
    editable.id,
    editable.attrs,
  ],
  () => draw(),
  { deep: true, flush: 'post' },
)
watch(
  () => [editable.template, editable.attrs.format],
  () => fitContentSize(),
)
// 图表/饼图：标题/轴含义/点标注变化时重算 1x 设计稿尺寸
watch(
  () => [
    editable.attrs.title,
    editable.attrs['title-pos'],
    editable.attrs['x-label'],
    editable.attrs['y-label'],
    editable.attrs['point-labels'],
  ],
  () => {
    if (isChart.value || isPie.value) fitContentSize()
  },
  { flush: 'post' },
)
</script>

<template>
  <AppModal :title="`预览 · ${comp.name}`" subtitle="COMPONENT PREVIEW" @close="emit('close')">
    <div class="pv">
      <div class="pv__frame">
        <canvas ref="canvasRef" />
      </div>
      <div v-if="isText" class="field">
        <label class="label" for="pv-text">内容（支持 {变量}，画布展示虚拟示例）</label>
        <input
          id="pv-text"
          v-model="editable.template"
          class="input"
          placeholder="输入文本"
          spellcheck="false"
        />
      </div>
      <div v-else-if="isQr" class="field">
        <label class="label" for="pv-qr">链接</label>
        <input
          id="pv-qr"
          v-model="editable.template"
          class="input"
          placeholder="https://"
          spellcheck="false"
        />
      </div>
      <div v-else-if="isDatetime" class="field">
        <label class="label" for="pv-fmt">格式</label>
        <input
          id="pv-fmt"
          v-model="editable.attrs.format"
          class="input"
          placeholder="%H:%M"
          spellcheck="false"
        />
      </div>

      <!-- 图表：标题/位置/轴含义/点标注（云端渲染同一版式） -->
      <template v-if="isChart || isPie">
        <div class="field-pair">
          <div class="field">
            <label class="label" for="pv-title">标题</label>
            <input id="pv-title" v-model="editable.attrs.title" class="input" placeholder="图表标题" />
          </div>
          <div v-if="isChart" class="field">
            <label class="label" for="pv-titlepos">标题位置</label>
            <select id="pv-titlepos" v-model="editable.attrs['title-pos']" class="input">
              <option value="top">顶部</option>
              <option value="bottom">底部</option>
            </select>
          </div>
        </div>
        <div v-if="isChart" class="field-pair">
          <div class="field">
            <label class="label" for="pv-xlabel">X 轴含义</label>
            <input id="pv-xlabel" v-model="editable.attrs['x-label']" class="input" placeholder="如：月份" />
          </div>
          <div class="field">
            <label class="label" for="pv-ylabel">Y 轴含义</label>
            <input id="pv-ylabel" v-model="editable.attrs['y-label']" class="input" placeholder="如：tokens" />
          </div>
        </div>
        <div v-if="isChart" class="field">
          <label class="label" for="pv-pointlabels">点标注（具体用量）</label>
          <select id="pv-pointlabels" v-model="editable.attrs['point-labels']" class="input">
            <option value="none">不显示</option>
            <option value="3">每 3 个点标注一次</option>
            <option value="all">每个点都标注</option>
          </select>
        </div>
        <p class="hint">
          标明 X 轴含义后刻度自动去掉「月」后缀，改用小一号数字；
          点标注过密时会自动抽稀；文字一律 1x 点阵渲染，预览与设备效果一致。
        </p>
      </template>

      <!-- AI 用量组件：按需引导配置数据源 -->
      <div v-if="isTokenComp" class="field">
        <div v-if="!providerReady" class="token-warn">
          ⚠️ 尚未配置所需数据源（{{ tokenStore.providerLabel(provider) }}），
          设备端将无法获取真实用量。
        </div>
        <div v-else class="token-ok">✓ 数据源已配置，设备端将拉取真实用量（画布展示虚拟示例）</div>
        <div class="pv__actions">
          <button class="btn btn--primary" @click="openDataSource">
            <PixelIcon name="code" :size="14" />
            {{ providerReady ? '数据源设置' : '去配置数据源' }}
          </button>
        </div>
      </div>

      <div class="pv__actions">
        <button class="btn btn--primary" @click="placeCenter">
          <PixelIcon name="send" :size="14" />
          放到画布中心
        </button>
        <button class="btn btn--ghost" @click="emit('close')">关闭</button>
      </div>
    </div>
  </AppModal>
</template>

<style scoped>
.pv {
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.pv__frame {
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 14px;
  border: 2px solid var(--ink);
  background: var(--board);
}

.pv__frame canvas {
  image-rendering: pixelated;
  max-width: 100%;
}

.field {
  display: flex;
  flex-direction: column;
  gap: 8px;
}

.field-pair {
  display: grid;
  grid-template-columns: 1fr 1fr;
  gap: 8px;
}

.label {
  color: var(--ink-2);
  font-size: 10px;
  font-weight: 600;
  letter-spacing: 0.1em;
}

.hint {
  color: var(--muted);
  font-size: 9.5px;
  letter-spacing: 0.04em;
  line-height: 1.5;
}

.token-warn {
  padding: 8px 10px;
  border: 2px solid var(--accent);
  color: var(--accent);
  font-size: 9.5px;
  line-height: 1.6;
  letter-spacing: 0.04em;
}

.token-ok {
  padding: 8px 10px;
  border: 1px solid var(--ink);
  color: var(--ink-2);
  font-size: 9.5px;
  letter-spacing: 0.04em;
}

.pv__actions {
  display: flex;
  gap: 8px;
}
</style>
