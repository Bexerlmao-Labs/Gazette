/**
 * gazette - DESPI-C02 + GDEY042Z98 墨水屏
 *
 * 驱动: components/despi_c02 (tuanpmt/esp_epaper, 双平面 BWR)
 * 行为: 开机默认显示「未激活」提示位图, 等待蓝牙连接配置/后端下发画面。
 *       (内嵌字库已移除, 文本一律由前端/后端渲染成位图后上屏)
 */

#include "despi_c02.h"
#include "bt_config.h"
#include "boot_screen.h"

#define W  DESPI_C02_WIDTH
#define H  DESPI_C02_HEIGHT

void app_main(void)
{
    /* ---- 0. 蓝牙配网服务 (BLE-NUS + WiFi 子系统, 尽早开始广播) ---- */
    ESP_ERROR_CHECK(bt_config_init());

    /* ---- 1. 初始化 + 清屏 ---- */
    despi_c02_init();
    despi_c02_clear();

    /* ---- 2. 默认「未激活」提示页 (位图由 tools/gen_boot_screen.mjs 生成) ---- */
    /* 外边框 */
    despi_c02_draw_rect(12, 12, W - 24, H - 24, DESPI_C02_BLACK);
    despi_c02_draw_rect(16, 16, W - 32, H - 32, DESPI_C02_BLACK);

    /* 标题: 设备未激活 (红色, 居中) */
    despi_c02_draw_image((W - boot_title_W) / 2, 110,
                         boot_title_W, boot_title_H, boot_title);

    /* 副标题: 请连接蓝牙进行激活配置 (黑色, 居中) */
    despi_c02_draw_image((W - boot_subtitle_W) / 2, 165,
                         boot_subtitle_W, boot_subtitle_H, boot_subtitle);

    /* 装饰: 标题下红色短横线 */
    despi_c02_fill_rect(W / 2 - 30, 152, 60, 3, DESPI_C02_RED);

    /* ---- 3. 全屏刷新, 之后保持内容等待被配置/推送覆盖 ---- */
    despi_c02_refresh();
    despi_c02_partial_setup();   /* 局刷准备, 供后续局部更新使用 */
}
