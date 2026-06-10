#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CONFIG_IDF_TARGET_ESP32C3) || defined(CONFIG_IDF_TARGET_ESP32S3)

#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define OLED_LINE_COUNT   4   /* 2x font: 4 rows of 16px on 128x64 */
#define OLED_DEFAULT_SDA  17
#define OLED_DEFAULT_SCL  18
#define OLED_MAX_COLS    21
#else
#define OLED_LINE_COUNT   5   /* 5 pages of 8px on 72x40 */
#define OLED_DEFAULT_SDA  5
#define OLED_DEFAULT_SCL  6
#define OLED_MAX_COLS    12
#endif
#define OLED_I2C_ADDR    0x3C

/**
 * Initialize OLED: I2C, display, start JSON serial read task.
 */
void oled_display_init(void);

/**
 * Set text for one line (0=top, OLED_LINE_COUNT-1=bottom), then re-render immediately.
 * Text is truncated to OLED_MAX_COLS characters.
 */
void oled_display_set_line(int line, const char *text);

/**
 * Clear a line buffer. Renders immediately.
 */
void oled_display_clear_line(int line);

/**
 * Render all buffered lines to the display.
 */
void oled_display_render(void);

#else

#define OLED_LINE_COUNT  4
#define OLED_MAX_COLS    12

static inline void oled_display_init(void) {}
static inline void oled_display_set_line(int line, const char *text) { (void)line; (void)text; }
static inline void oled_display_clear_line(int line) { (void)line; }
static inline void oled_display_render(void) {}

#endif

#ifdef __cplusplus
}
#endif
