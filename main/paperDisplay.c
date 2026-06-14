/**
 * paperDisplay - DESPI-C02 + GDEY042Z98 墨水屏
 *
 * 驱动: components/despi_c02 (tuanpmt/esp_epaper + LVGL DIRECT模式)
 */

#include "despi_c02.h"

void app_main(void)
{
    /* 1. 初始化 */
    despi_c02_init();

    /* 2. 白底 + 黑字 */
    despi_c02_clear();
    despi_c02_draw_text(10, 30,  "Hello, E-Paper!");
    despi_c02_draw_text(10, 60,  "ESP-IDF Component");
    despi_c02_draw_text(10, 90,  "DESPI-C02 Driver");
    despi_c02_draw_text(10, 120, "GDEY042Z98");
    despi_c02_draw_text(10, 160, "400x300 3-Color");

    /* 3. 手动刷新 (主线程阻塞 15-22 秒, 无看门狗) */
    despi_c02_refresh();

    /* 4. 休眠 */
    despi_c02_sleep();
}
