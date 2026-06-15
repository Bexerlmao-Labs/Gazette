/**
 * @file despi_c02.c
 * @brief DESPI-C02 + GDEY042Z98 墨水屏驱动 (无 LVGL)
 *
 * 直接操作 tuanpmt/esp_epaper 的 framebuffer,
 * 内嵌 5x7 字体渲染文字, 硬件 BUSY pin 控制刷新.
 *
 * Framebuffer 布局 (双平面 BWR):
 *   [B/W plane: PLANE_SIZE bytes][Red plane: PLANE_SIZE bytes]
 *   PLANE_SIZE = (W * H) / 8 = 15000
 *   总大小 = 30000 bytes
 *
 * Color mapping per pixel:
 *   Black: B/W=0, Red=0  |  White: B/W=1, Red=0  |  Red: B/W=1, Red=1
 */

#include "despi_c02.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "epaper.h"

static const char *TAG = "despi_c02";
#define W  400
#define H  300
#define BYTES_PER_ROW   (W / 8)        // 50
#define PLANE_SIZE      ((W * H) / 8)  // 15000  — 单个平面字节数
#define FB_SIZE         (PLANE_SIZE * 2) // 30000 — 双平面总字节数

/* ---- 全局状态 ---- */
static struct {
    epd_handle_t epd;
    uint8_t     *fb;          // 指向 esp_epaper 内部 framebuffer
    bool         init;
    uint16_t     cursor_x;    // 当前文字光标
    uint16_t     cursor_y;
} g = {0};

/* ================================================================
 * 5x7 等宽位图字体 (95 可打印 ASCII 字符, 0x20-0x7E)
 *
 * 格式: 每字符 5 bytes, 列优先 (byte[0] = 最左列)
 *       每个 byte 的 LSB = 该列顶部像素, bit7 = 未使用(0)
 *       字符实际大小: 5 宽 × 7 高 (byte 含 8 bits, 末位留空)
 * ================================================================ */
static const uint8_t font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00}, // !
    {0x00,0x07,0x00,0x07,0x00}, // "
    {0x14,0x7F,0x14,0x7F,0x14}, // #
    {0x24,0x2A,0x7F,0x2A,0x12}, // $
    {0x23,0x13,0x08,0x64,0x62}, // %
    {0x36,0x49,0x55,0x22,0x50}, // &
    {0x00,0x05,0x03,0x00,0x00}, // '
    {0x00,0x1C,0x22,0x41,0x00}, // (
    {0x00,0x41,0x22,0x1C,0x00}, // )
    {0x08,0x2A,0x1C,0x2A,0x08}, // *
    {0x08,0x08,0x3E,0x08,0x08}, // +
    {0x00,0x50,0x30,0x00,0x00}, // ,
    {0x08,0x08,0x08,0x08,0x08}, // -
    {0x00,0x60,0x60,0x00,0x00}, // .
    {0x20,0x10,0x08,0x04,0x02}, // /
    {0x3E,0x51,0x49,0x45,0x3E}, // 0
    {0x00,0x42,0x7F,0x40,0x00}, // 1
    {0x42,0x61,0x51,0x49,0x46}, // 2
    {0x21,0x41,0x45,0x4B,0x31}, // 3
    {0x18,0x14,0x12,0x7F,0x10}, // 4
    {0x27,0x45,0x45,0x45,0x39}, // 5
    {0x3C,0x4A,0x49,0x49,0x30}, // 6
    {0x01,0x71,0x09,0x05,0x03}, // 7
    {0x36,0x49,0x49,0x49,0x36}, // 8
    {0x06,0x49,0x49,0x29,0x1E}, // 9
    {0x00,0x36,0x36,0x00,0x00}, // :
    {0x00,0x56,0x36,0x00,0x00}, // ;
    {0x00,0x08,0x14,0x22,0x41}, // <
    {0x14,0x14,0x14,0x14,0x14}, // =
    {0x41,0x22,0x14,0x08,0x00}, // >
    {0x02,0x01,0x51,0x09,0x06}, // ?
    {0x32,0x49,0x79,0x41,0x3E}, // @
    {0x7E,0x11,0x11,0x11,0x7E}, // A
    {0x7F,0x49,0x49,0x49,0x36}, // B
    {0x3E,0x41,0x41,0x41,0x22}, // C
    {0x7F,0x41,0x41,0x22,0x1C}, // D
    {0x7F,0x49,0x49,0x49,0x41}, // E
    {0x7F,0x09,0x09,0x01,0x01}, // F
    {0x3E,0x41,0x41,0x51,0x32}, // G
    {0x7F,0x08,0x08,0x08,0x7F}, // H
    {0x00,0x41,0x7F,0x41,0x00}, // I
    {0x20,0x40,0x41,0x3F,0x01}, // J
    {0x7F,0x08,0x14,0x22,0x41}, // K
    {0x7F,0x40,0x40,0x40,0x40}, // L
    {0x7F,0x02,0x04,0x02,0x7F}, // M
    {0x7F,0x04,0x08,0x10,0x7F}, // N
    {0x3E,0x41,0x41,0x41,0x3E}, // O
    {0x7F,0x09,0x09,0x09,0x06}, // P
    {0x3E,0x41,0x51,0x21,0x5E}, // Q
    {0x7F,0x09,0x19,0x29,0x46}, // R
    {0x46,0x49,0x49,0x49,0x31}, // S
    {0x01,0x01,0x7F,0x01,0x01}, // T
    {0x3F,0x40,0x40,0x40,0x3F}, // U
    {0x1F,0x20,0x40,0x20,0x1F}, // V
    {0x7F,0x20,0x18,0x20,0x7F}, // W
    {0x63,0x14,0x08,0x14,0x63}, // X
    {0x03,0x04,0x78,0x04,0x03}, // Y
    {0x61,0x51,0x49,0x45,0x43}, // Z
    {0x00,0x00,0x7F,0x41,0x41}, // [
    {0x02,0x04,0x08,0x10,0x20}, // backslash
    {0x41,0x41,0x7F,0x00,0x00}, // ]
    {0x04,0x02,0x01,0x02,0x04}, // ^
    {0x40,0x40,0x40,0x40,0x40}, // _
    {0x00,0x01,0x02,0x04,0x00}, // `
    {0x20,0x54,0x54,0x54,0x78}, // a
    {0x7F,0x48,0x44,0x44,0x38}, // b
    {0x38,0x44,0x44,0x44,0x20}, // c
    {0x38,0x44,0x44,0x48,0x7F}, // d
    {0x38,0x54,0x54,0x54,0x18}, // e
    {0x08,0x7E,0x09,0x01,0x02}, // f
    {0x08,0x14,0x54,0x54,0x3C}, // g
    {0x7F,0x08,0x04,0x04,0x78}, // h
    {0x00,0x44,0x7D,0x40,0x00}, // i
    {0x20,0x40,0x44,0x3D,0x00}, // j
    {0x00,0x7F,0x10,0x28,0x44}, // k
    {0x00,0x41,0x7F,0x40,0x00}, // l
    {0x7C,0x04,0x18,0x04,0x78}, // m
    {0x7C,0x08,0x04,0x04,0x78}, // n
    {0x38,0x44,0x44,0x44,0x38}, // o
    {0x7C,0x14,0x14,0x14,0x08}, // p
    {0x08,0x14,0x14,0x18,0x7C}, // q
    {0x7C,0x08,0x04,0x04,0x08}, // r
    {0x48,0x54,0x54,0x54,0x20}, // s
    {0x04,0x3F,0x44,0x40,0x20}, // t
    {0x3C,0x40,0x40,0x20,0x7C}, // u
    {0x1C,0x20,0x40,0x20,0x1C}, // v
    {0x3C,0x40,0x30,0x40,0x3C}, // w
    {0x44,0x28,0x10,0x28,0x44}, // x
    {0x0C,0x50,0x50,0x50,0x3C}, // y
    {0x44,0x64,0x54,0x4C,0x44}, // z
    {0x00,0x08,0x36,0x41,0x00}, // {
    {0x00,0x00,0x7F,0x00,0x00}, // |
    {0x00,0x41,0x36,0x08,0x00}, // }
    {0x08,0x08,0x2A,0x1C,0x08}, // ~
};

#define FONT_W  5
#define FONT_H  7
#define CHAR_SPACING  1   // 字符间距 (像素)
#define LINE_SPACING  2   // 行间距 (像素)

/* ================================================================
 * 底层 — 双平面像素写入
 *
 * Framebuffer = [B/W plane: 15KB][Red plane: 15KB]
 *   B/W plane: 0=black, 1=white
 *   Red plane: 0=no red, 1=red
 *
 * Color mapping:
 *   BLACK: B/W=0, Red=0 → 黑
 *   WHITE: B/W=1, Red=0 → 白
 *   RED:   B/W=1, Red=1 → 红
 * ================================================================ */

static inline void fb_set_pixel(int x, int y, despi_c02_color_t color)
{
    if (x < 0 || x >= W || y < 0 || y >= H) return;

    uint32_t idx = (uint32_t)y * BYTES_PER_ROW + (uint32_t)(x / 8);
    uint8_t  mask = 0x80 >> (x & 7);

    /* -- B/W 平面 (bytes 0..14999) -- */
    if (color == DESPI_C02_BLACK) {
        g.fb[idx] &= ~mask;          // B/W = 0 (黑)
    } else {
        g.fb[idx] |= mask;           // B/W = 1 (白底 / 红底)
    }

    /* -- Red 平面 (bytes 15000..29999) -- */
    if (color == DESPI_C02_RED) {
        g.fb[PLANE_SIZE + idx] |= mask;   // Red = 1 (显示红色)
    } else {
        g.fb[PLANE_SIZE + idx] &= ~mask;  // Red = 0 (无红色)
    }
}

/* ================================================================
 * 底层 — 字符绘制 (带缩放)
 * ================================================================ */

static void fb_draw_char(int x, int y, char ch,
                         despi_c02_color_t color, uint8_t scale)
{
    if (scale == 0) scale = 1;
    if (ch < 32 || ch > 126) ch = '?';
    const uint8_t *glyph = font5x7[ch - 32];

    for (int col = 0; col < FONT_W; col++) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < FONT_H; row++) {
            if (!(bits & (1 << row))) continue;

            if (scale == 1) {
                fb_set_pixel(x + col, y + row, color);
            } else {
                int bx = x + col * scale;
                int by = y + row * scale;
                for (uint8_t sy = 0; sy < scale; sy++) {
                    for (uint8_t sx = 0; sx < scale; sx++) {
                        fb_set_pixel(bx + sx, by + sy, color);
                    }
                }
            }
        }
    }
}

/* ---- 画一行字符串 (处理换行符 \n) ---- */
static void fb_draw_string(int x, int y, const char *str,
                           despi_c02_color_t color, uint8_t scale)
{
    if (scale == 0) scale = 1;
    int cx = x, cy = y;
    int char_w = FONT_W * scale + CHAR_SPACING;
    int line_h = FONT_H * scale + LINE_SPACING;

    while (*str) {
        char ch = *str++;
        if (ch == '\n') {
            cx = x;
            cy += line_h;
            continue;
        }
        if (cx + char_w > W) {
            cx = x;
            cy += line_h;
        }
        fb_draw_char(cx, cy, ch, color, scale);
        cx += char_w;
    }
}

/* ================================================================
 * 公共 API
 * ================================================================ */

/* ---- 初始化 ---- */

esp_err_t despi_c02_init(void) {
    despi_c02_pins_t p = DESPI_C02_PINS_DEFAULT();
    return despi_c02_init_pins(&p);
}

esp_err_t despi_c02_init_pins(const despi_c02_pins_t *pins) {
    if (g.init) return ESP_OK;

    /* ---- 1. 墨水屏初始化 ---- */
    epd_config_t cfg = {
        .pins  = { pins->busy, pins->rst, pins->dc, pins->cs, pins->sck, pins->mosi },
        .spi   = { .host = SPI2_HOST, .speed_hz = 4000000 },
        .panel = { .type = EPD_PANEL_GDEY042Z98, .width = 0, .height = 0 },
    };
    esp_err_t ret = epd_init(&cfg, &g.epd);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "epd_init 失败: %d", ret);
        return ret;
    }

    /* ---- 2. 获取 framebuffer 指针 ---- */
    g.fb = epd_get_framebuffer(g.epd);
    if (!g.fb) {
        ESP_LOGE(TAG, "获取 framebuffer 失败");
        return ESP_FAIL;
    }

    g.cursor_x = 0;
    g.cursor_y = 0;
    g.init = true;

    ESP_LOGI(TAG, "初始化成功 (%dx%d, framebuffer=%d bytes, 双平面 BWR)", W, H, FB_SIZE);
    return ESP_OK;
}

/* ---- 清屏 ---- */

void despi_c02_clear(void) {
    despi_c02_clear_color(DESPI_C02_WHITE);
}

void despi_c02_clear_color(despi_c02_color_t color) {
    if (!g.init) return;

    uint8_t bw_byte, red_byte;
    switch (color) {
        case DESPI_C02_BLACK:
            bw_byte  = 0x00;   // B/W plane: all 0 = black
            red_byte = 0x00;   // Red plane: all 0 = no red
            break;
        case DESPI_C02_RED:
            bw_byte  = 0xFF;   // B/W plane: all 1 (white base for red)
            red_byte = 0xFF;   // Red plane: all 1 = show red
            break;
        case DESPI_C02_WHITE:
        default:
            bw_byte  = 0xFF;   // B/W plane: all 1 = white
            red_byte = 0x00;   // Red plane: all 0 = no red
            break;
    }

    memset(g.fb, bw_byte, PLANE_SIZE);
    memset(g.fb + PLANE_SIZE, red_byte, PLANE_SIZE);

    g.cursor_x = 0;
    g.cursor_y = 0;
}

/* ---- 刷新 ---- */

esp_err_t despi_c02_refresh(void) {
    if (!g.init) return ESP_ERR_INVALID_STATE;

    ESP_LOGI(TAG, "开始全屏刷新...");
    esp_err_t ret = epd_flush_framebuffer(g.epd, EPD_UPDATE_FULL);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "刷新完成");
    } else {
        ESP_LOGE(TAG, "刷新失败: %d", ret);
    }
    return ret;
}

/* ---- 局部刷准备: 清 RAM 为白色 (Arduino write 0xFF after base map, no update) ---- */

esp_err_t despi_c02_partial_setup(void) {
    if (!g.init) return ESP_ERR_INVALID_STATE;

    /*
     * 全刷 (0xF7) 已经将画面写入面板并存储为基图。
     * 局刷前只需把 RAM 平面清零为白色，后续局刷写黑色像素即可显示。
     * 不触发任何刷新命令，极快完成。
     */
    ESP_LOGI(TAG, "局部刷准备 (清 RAM 白色)...");
    memset(g.fb, 0xFF, FB_SIZE);
    esp_err_t ret = epd_write_ram_only(g.epd);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "局部刷准备完成");
    } else {
        ESP_LOGE(TAG, "局部刷准备失败: %d", ret);
    }
    return ret;
}

/* ---- 局部刷新 (窗口 B/W 平面) ---- */

esp_err_t despi_c02_refresh_partial(int x, int y, int w, int h) {
    if (!g.init) return ESP_ERR_INVALID_STATE;

    /* 边界裁剪 */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return ESP_ERR_INVALID_ARG;

    /* 字节对齐 (SSD16xx 要求 x/w 为 8 的倍数) */
    uint16_t x_align = ((uint16_t)x / 8) * 8;
    uint16_t w_align = (((uint16_t)w + ((uint16_t)x - x_align) + 7) / 8) * 8;
    uint16_t x_byte  = x_align / 8;
    uint16_t w_bytes = w_align / 8;

    ESP_LOGI(TAG, "局部刷新 (%d,%d %dx%d)...", x_align, y, w_align, h);

    /* 提取窗口 B/W 平面数据 (仅 0x24, 匹配 Good Display EPD_Dis_Part) */
    uint32_t buf_bytes = (uint32_t)w_bytes * h;
    uint8_t *buf = malloc(buf_bytes);
    if (!buf) {
        ESP_LOGE(TAG, "局部刷新 malloc 失败");
        return ESP_ERR_NO_MEM;
    }

    for (int row = 0; row < h; row++) {
        memcpy(buf + (uint32_t)row * w_bytes,
               g.fb + (uint32_t)(y + row) * BYTES_PER_ROW + x_byte,
               w_bytes);
    }

    esp_err_t ret = epd_update_partial(g.epd, x_align, y, w_align, h, buf);
    free(buf);

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "局部刷新完成");
    } else {
        ESP_LOGE(TAG, "局部刷新失败: %d", ret);
    }
    return ret;
}

/* ---- 休眠 ---- */

esp_err_t despi_c02_sleep(void) {
    if (!g.init) return ESP_ERR_INVALID_STATE;
    return epd_sleep(g.epd);
}

void despi_c02_get_resolution(uint16_t *w, uint16_t *h) {
    if (w) *w = W;
    if (h) *h = H;
}

/* ================================================================
 * 像素 & 几何图形
 * ================================================================ */

void despi_c02_draw_pixel(int x, int y, despi_c02_color_t color) {
    if (!g.init) return;
    fb_set_pixel(x, y, color);
}

/* ---- Bresenham 直线 ---- */

void despi_c02_draw_line(int x0, int y0, int x1, int y1, despi_c02_color_t color) {
    if (!g.init) return;

    int dx  = abs(x1 - x0);
    int dy  = -abs(y1 - y0);
    int sx  = (x0 < x1) ? 1 : -1;
    int sy  = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    int e2;

    while (1) {
        fb_set_pixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* ---- 空心矩形 ---- */

void despi_c02_draw_rect(int x, int y, int w, int h, despi_c02_color_t color) {
    if (!g.init || w <= 0 || h <= 0) return;

    int x1 = x + w - 1;
    int y1 = y + h - 1;

    /* 水平线: 上 + 下 */
    for (int i = x; i <= x1; i++) {
        fb_set_pixel(i, y,  color);
        fb_set_pixel(i, y1, color);
    }
    /* 竖直线: 左 + 右 */
    for (int j = y + 1; j < y1; j++) {
        fb_set_pixel(x,  j, color);
        fb_set_pixel(x1, j, color);
    }
}

/* ---- 实心矩形 ---- */

void despi_c02_fill_rect(int x, int y, int w, int h, despi_c02_color_t color) {
    if (!g.init) return;

    /* 边界裁剪 */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;

    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            fb_set_pixel(x + col, y + row, color);
        }
    }
}

/* ---- 空心圆 (Midpoint 算法) ---- */

void despi_c02_draw_circle(int cx, int cy, int r, despi_c02_color_t color) {
    if (!g.init || r <= 0) return;

    int x = 0;
    int y = r;
    int d = 3 - 2 * r;

    while (y >= x) {
        fb_set_pixel(cx + x, cy + y, color);
        fb_set_pixel(cx - x, cy + y, color);
        fb_set_pixel(cx + x, cy - y, color);
        fb_set_pixel(cx - x, cy - y, color);
        fb_set_pixel(cx + y, cy + x, color);
        fb_set_pixel(cx - y, cy + x, color);
        fb_set_pixel(cx + y, cy - x, color);
        fb_set_pixel(cx - y, cy - x, color);

        x++;
        if (d > 0) {
            y--;
            d = d + 4 * (x - y) + 10;
        } else {
            d = d + 4 * x + 6;
        }
    }
}

/* ---- 实心圆 ---- */

void despi_c02_fill_circle(int cx, int cy, int r, despi_c02_color_t color) {
    if (!g.init || r <= 0) return;

    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        int y = cy + dy;
        if (y < 0 || y >= H) continue;

        /* 当前行对应的最大 x 偏移 */
        int dx_max = (int)(sqrtf((float)(r2 - dy * dy)) + 0.5f);
        int x_start = cx - dx_max;
        int x_end   = cx + dx_max;

        if (x_start < 0) x_start = 0;
        if (x_end >= W)  x_end = W - 1;

        for (int x = x_start; x <= x_end; x++) {
            fb_set_pixel(x, y, color);
        }
    }
}

/* ================================================================
 * 文字
 * ================================================================ */

void despi_c02_draw_text(int x, int y, const char *text,
                         despi_c02_color_t color, uint8_t scale) {
    if (!g.init || !text) return;
    fb_draw_string(x, y, text, color, scale);
    g.cursor_x = x;
    g.cursor_y = y;
}

/* ================================================================
 * 图像数据
 * ================================================================ */

void despi_c02_draw_image(int x, int y, int w, int h, const uint8_t *data) {
    if (!g.init || !data || w <= 0 || h <= 0) return;

    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            despi_c02_color_t color = (despi_c02_color_t)data[row * w + col];
            fb_set_pixel(x + col, y + row, color);
        }
    }
}
