/**
 * gazette - DESPI-C02 + GDEY042Z98 墨水屏
 *
 * 驱动: components/despi_c02 (tuanpmt/esp_epaper, 双平面 BWR)
 * 行为: 开机默认显示「未激活」提示位图, 等待蓝牙连接配置/后端下发画面。
 *       (内嵌字库已移除, 文本一律由前端/后端渲染成位图后上屏)
 */

#include "despi_c02.h"
#include "bt_config.h"

#define W  DESPI_C02_WIDTH
#define H  DESPI_C02_HEIGHT

void app_main(void)
{
    /* ---- 0. 蓝牙配网服务 (BLE-NUS + WiFi 子系统, 尽早开始广播) ---- */
    ESP_ERROR_CHECK(bt_config_init());

    /* ---- 1. 初始化 + 清屏 ---- */
    despi_c02_init();
    despi_c02_clear();

    /* ---- 2. 【临时】满屏测试页: 检查屏幕实际尺寸/方向 ---- */
    /* 四象限填色: 左上黑 / 右上红 / 左下白 / 右下红, 验证方向和满屏覆盖 */
    despi_c02_fill_rect(0, 0,         W / 2, H / 2, DESPI_C02_BLACK);
    despi_c02_fill_rect(W / 2, 0,     W / 2, H / 2, DESPI_C02_RED);
    despi_c02_fill_rect(0, H / 2,     W / 2, H / 2, DESPI_C02_WHITE);
    despi_c02_fill_rect(W / 2, H / 2, W / 2, H / 2, DESPI_C02_RED);

    /* 最外圈 1px 黑色边框: 紧贴屏幕边缘, 检查有效显示范围 */
    despi_c02_draw_rect(0, 0, W, H, DESPI_C02_BLACK);

    /* 中心十字线 (白色/黑色区分象限边界) */
    despi_c02_fill_rect(W / 2 - 1, 0, 2, H, DESPI_C02_WHITE);
    despi_c02_fill_rect(0, H / 2 - 1, W, 2, DESPI_C02_WHITE);
    despi_c02_fill_rect(W / 2 - 1, 0, 1, H, DESPI_C02_BLACK);
    despi_c02_fill_rect(0, H / 2 - 1, W, 1, DESPI_C02_BLACK);

    /* ---- 3. 全屏刷新, 之后保持内容等待被配置/推送覆盖 ---- */
    despi_c02_refresh();
    despi_c02_partial_setup();   /* 局刷准备, 供后续局部更新使用 */
}
