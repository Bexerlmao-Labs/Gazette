/**
 * @file despi_c02.h
 * @brief DESPI-C02 + GDEY042Z98 墨水屏驱动
 *
 * 驱动: tuanpmt/esp_epaper (直接 framebuffer 操作, 内嵌字体)
 */

#ifndef DESPI_C02_H
#define DESPI_C02_H
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

/* ---- 默认引脚 ---- */
#define DESPI_C02_PIN_BUSY  15
#define DESPI_C02_PIN_RST   16
#define DESPI_C02_PIN_DC    17
#define DESPI_C02_PIN_CS    18
#define DESPI_C02_PIN_SCK   19
#define DESPI_C02_PIN_MOSI  20
#define DESPI_C02_WIDTH     400
#define DESPI_C02_HEIGHT    300

typedef struct { int busy,rst,dc,cs,sck,mosi; } despi_c02_pins_t;
#define DESPI_C02_PINS_DEFAULT() { DESPI_C02_PIN_BUSY,DESPI_C02_PIN_RST,DESPI_C02_PIN_DC,DESPI_C02_PIN_CS,DESPI_C02_PIN_SCK,DESPI_C02_PIN_MOSI }

esp_err_t despi_c02_init(void);
esp_err_t despi_c02_init_pins(const despi_c02_pins_t *pins);
void despi_c02_clear(void);
void despi_c02_draw_text(int x, int y, const char *text);
esp_err_t despi_c02_refresh(void);
esp_err_t despi_c02_sleep(void);
void despi_c02_get_resolution(uint16_t *w, uint16_t *h);

#ifdef __cplusplus
}
#endif
#endif
