/**
 * @file despi_c02.h
 * @brief DESPI-C02 + GDEY042Z98 墨水屏驱动 (BWR 3-Color)
 *
 * 驱动: tuanpmt/esp_epaper (直接 framebuffer 操作, 内嵌 5×7 字体)
 * 支持: 文字(颜色+缩放)、几何图形、位图图像、局部刷新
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

/* ---- 颜色枚举 (BWR 3-Color) ---- */
typedef enum {
    DESPI_C02_BLACK = 0,   // B/W=0, Red=0 → 黑色
    DESPI_C02_WHITE = 1,   // B/W=1, Red=0 → 白色
    DESPI_C02_RED   = 2,   // B/W=1, Red=1 → 红色
} despi_c02_color_t;

/* ---- 引脚配置 ---- */
typedef struct { int busy,rst,dc,cs,sck,mosi; } despi_c02_pins_t;
#define DESPI_C02_PINS_DEFAULT() { DESPI_C02_PIN_BUSY,DESPI_C02_PIN_RST,DESPI_C02_PIN_DC,DESPI_C02_PIN_CS,DESPI_C02_PIN_SCK,DESPI_C02_PIN_MOSI }

/* ================================================================
 * 初始化 / 清屏 / 刷新 / 休眠
 * ================================================================ */

esp_err_t despi_c02_init(void);
esp_err_t despi_c02_init_pins(const despi_c02_pins_t *pins);

/** 清屏为白色 (等效 despi_c02_clear_color(DESPI_C02_WHITE)) */
void despi_c02_clear(void);

/** 清屏为指定颜色 */
void despi_c02_clear_color(despi_c02_color_t color);

/** 全屏刷新 (阻塞, ~15s) */
esp_err_t despi_c02_refresh(void);

/**
 * @brief 局部刷新准备 (清 RAM 为白色, 不触发刷新, 极快)
 * @note  必须在 despi_c02_refresh() 之后调用.
 */
esp_err_t despi_c02_partial_setup(void);

/**
 * @brief 局部刷新 (仅刷新矩形区域的 B/W 内容)
 * @param x,y  矩形区域左上角
 * @param w,h  矩形区域宽高 (x/w 自动对齐到 8 像素)
 * @note  必须先 despi_c02_refresh() → despi_c02_partial_setup().
 *        局刷自带供电 (0xDF), 不需要单独建立基图.
 */
esp_err_t despi_c02_refresh_partial(int x, int y, int w, int h);

esp_err_t despi_c02_sleep(void);
void despi_c02_get_resolution(uint16_t *w, uint16_t *h);

/* ================================================================
 * 像素 & 几何图形
 * ================================================================ */

/** 绘制单个像素 */
void despi_c02_draw_pixel(int x, int y, despi_c02_color_t color);

/** Bresenham 直线 */
void despi_c02_draw_line(int x0, int y0, int x1, int y1, despi_c02_color_t color);

/** 空心矩形 (w=宽, h=高) */
void despi_c02_draw_rect(int x, int y, int w, int h, despi_c02_color_t color);

/** 实心矩形 */
void despi_c02_fill_rect(int x, int y, int w, int h, despi_c02_color_t color);

/** 空心圆 (cx,cy=圆心, r=半径) */
void despi_c02_draw_circle(int cx, int cy, int r, despi_c02_color_t color);

/** 实心圆 */
void despi_c02_fill_circle(int cx, int cy, int r, despi_c02_color_t color);

/* ================================================================
 * 图像数据
 * ================================================================ */

/**
 * @brief 绘制用户提供的像素数组
 * @param x,y   目标区域左上角坐标
 * @param w,h   图像宽高 (像素)
 * @param data  像素数据, 按行排列, 每字节 = despi_c02_color_t 枚举值
 *              data[y * w + x] 对应坐标 (x, y) 处的颜色
 */
void despi_c02_draw_image(int x, int y, int w, int h, const uint8_t *data);

/**
 * @brief 整块写入双平面帧缓冲 (后端渲染位图直接上屏用)
 * @param bw_plane  B/W 平面 (PLANE_SIZE = W*H/8 字节, MSB-first, bit=1 白 / bit=0 黑)
 * @param red_plane Red 平面 (同尺寸, bit=1 红); NULL 表示无红色
 * @note  仅覆盖帧缓冲, 需再调用 despi_c02_refresh() 上屏; 尺寸必须为整屏 400x300
 */
void despi_c02_write_planes(const uint8_t *bw_plane, const uint8_t *red_plane);

#ifdef __cplusplus
}
#endif
#endif
