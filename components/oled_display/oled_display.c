/* OLED Display driver for SSD1306 over I2C + USB serial JSON input
 *
 * ESP32-C3 build: 72x40 SSD1306 (0.42") on GPIO 5/6.
 * ESP32-S3 build: 128x64 SSD1306 on GPIO 17/18.
 *
 * Receives JSON over USB CDC: {"lines":["line1","line2","line3","line4"]}
 */

#include "oled_display.h"

#if defined(CONFIG_IDF_TARGET_ESP32C3) || defined(CONFIG_IDF_TARGET_ESP32S3)

#include <string.h>
#include <stdio.h>
#include "font5x7.h"
#include "esp_log.h"
#include "cJSON.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"

static const char *TAG = "oled";

#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define OLED_WIDTH        128
#define OLED_HEIGHT       64
#define OLED_PAGES        8
#define OLED_COL_OFFSET   0
#define HELTEC_VEXT_GPIO      GPIO_NUM_36
#define HELTEC_OLED_RST_GPIO  GPIO_NUM_21
#else
#define OLED_WIDTH        72
#define OLED_HEIGHT       40
#define OLED_PAGES        5
#define OLED_COL_OFFSET   28
#endif

#define FB_SIZE           (OLED_WIDTH * OLED_PAGES)

#define CHAR_W  6
#define MAX_COLS (OLED_WIDTH / CHAR_W)

#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define BIG_CHAR_W   11
#define BIG_CHAR_H   16
#define BIG_MAX_COLS (OLED_WIDTH / BIG_CHAR_W)
#define BIG_MAX_ROWS (OLED_HEIGHT / BIG_CHAR_H)
#endif

static uint8_t framebuffer[FB_SIZE];

static i2c_master_bus_handle_t i2c_bus = NULL;
static i2c_master_dev_handle_t i2c_dev = NULL;

/* ---- Line buffers ---- */
static char lineBuf[OLED_LINE_COUNT][OLED_MAX_COLS + 1];

/* ---- Mutex to protect line buffers and render calls ---- */
static SemaphoreHandle_t oled_mutex;

/* ---- Framebuffer operations ---- */

static void fb_clear(void)
{
    memset(framebuffer, 0, FB_SIZE);
}

static void fb_draw_char(int col, int page, char c)
{
    if (col < 0 || col >= OLED_WIDTH - 4 || page < 0 || page >= OLED_PAGES)
        return;
    if (c < 0x20 || c > 0x7E)
        c = '?';
    const uint8_t *glyph = &font5x7[(c - 0x20) * 5];
    for (int i = 0; i < 5; i++) {
        framebuffer[page * OLED_WIDTH + col + i] = glyph[i];
    }
}

static void fb_draw_string(int page, const char *str)
{
    int col = 0;
    for (int i = 0; str[i] && (size_t)i < MAX_COLS; i++) {
        fb_draw_char(col, page, str[i]);
        col += CHAR_W;
    }
}

#if defined(CONFIG_IDF_TARGET_ESP32S3)

static void fb_set_pixel(int x, int y)
{
    if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT)
        return;

    int page = y / 8;
    int bit  = y % 8;
    framebuffer[page * OLED_WIDTH + x] |= (1 << bit);
}

static void fb_draw_char_2x(int x, int y, char c)
{
    if (c < 0x20 || c > 0x7E)
        c = '?';

    const uint8_t *glyph = &font5x7[(c - 0x20) * 5];

    for (int gx = 0; gx < 5; gx++) {
        uint8_t col_bits = glyph[gx];

        for (int gy = 0; gy < 7; gy++) {
            if (col_bits & (1 << gy)) {
                int px = x + gx * 2;
                int py = y + gy * 2;

                fb_set_pixel(px,     py);
                fb_set_pixel(px + 1, py);
                fb_set_pixel(px,     py + 1);
                fb_set_pixel(px + 1, py + 1);
            }
        }
    }
}

static void fb_draw_string_2x(int row, const char *str)
{
    int x = 0;
    int y = row * BIG_CHAR_H;

    for (int i = 0; str[i] && (size_t)i < BIG_MAX_COLS; i++) {
        fb_draw_char_2x(x, y, str[i]);
        x += BIG_CHAR_W;
    }
}

#endif

/* ---- I2C / SSD1306 low-level ---- */

static esp_err_t oled_cmd(uint8_t cmd)
{
    uint8_t buf[2] = { 0x00, cmd };
    return i2c_master_transmit(i2c_dev, buf, sizeof(buf), 100);
}

static esp_err_t oled_init_display(void)
{
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    static const uint8_t init_cmds[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40,
        0x8D, 0x14, 0x20, 0x00, 0xA1, 0xC8, 0xDA, 0x12,
        0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0xAF,
    };
#else
    static const uint8_t init_cmds[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x27, 0xD3, 0x00, 0x40,
        0x8D, 0x14, 0x20, 0x00, 0xA1, 0xC8, 0xDA, 0x12,
        0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0xAF,
    };
#endif

    for (size_t i = 0; i < sizeof(init_cmds); i++) {
        esp_err_t err = oled_cmd(init_cmds[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

static esp_err_t oled_flush(void)
{
    esp_err_t err;
    err = oled_cmd(0x21);  if (err != ESP_OK) return err;
    err = oled_cmd(OLED_COL_OFFSET);  if (err != ESP_OK) return err;
    err = oled_cmd(OLED_COL_OFFSET + OLED_WIDTH - 1);  if (err != ESP_OK) return err;

    err = oled_cmd(0x22);  if (err != ESP_OK) return err;
    err = oled_cmd(0);     if (err != ESP_OK) return err;
    err = oled_cmd(OLED_PAGES - 1);  if (err != ESP_OK) return err;

    static uint8_t tx_buf[1 + FB_SIZE];
    tx_buf[0] = 0x40;
    memcpy(&tx_buf[1], framebuffer, FB_SIZE);
    return i2c_master_transmit(i2c_dev, tx_buf, sizeof(tx_buf), 200);
}

/* ---- Line rendering ---- */

static void render_lines(void)
{
    fb_clear();

#if defined(CONFIG_IDF_TARGET_ESP32S3)
    for (int i = 0; i < OLED_LINE_COUNT; i++) {
        fb_draw_string_2x(i, lineBuf[i]);
    }
#else
    for (int i = 0; i < OLED_LINE_COUNT; i++) {
        fb_draw_string(i, lineBuf[i]);
    }
#endif
}

void oled_display_render(void)
{
    if (!i2c_dev) return;

    if (xSemaphoreTake(oled_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return;
    }

    render_lines();
    esp_err_t err = oled_flush();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "flush failed: %s", esp_err_to_name(err));
    }

    xSemaphoreGive(oled_mutex);
}

void oled_display_set_line(int line, const char *text)
{
    if (line < 0 || line >= OLED_LINE_COUNT) return;

    if (xSemaphoreTake(oled_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return;
    }

    memset(lineBuf[line], 0, OLED_MAX_COLS + 1);
    if (text) {
        strncpy(lineBuf[line], text, OLED_MAX_COLS);
    }

    render_lines();
    esp_err_t err = oled_flush();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "flush failed: %s", esp_err_to_name(err));
    }

    xSemaphoreGive(oled_mutex);
}

void oled_display_clear_line(int line)
{
    oled_display_set_line(line, "");
}

/* ---- JSON serial reader task ---- */

static char usb_rx_buf[256];

/* Parse one complete JSON line and apply it to the display. */
static void process_json_line(const char *json)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        return;
    }

    cJSON *lines = cJSON_GetObjectItemCaseSensitive(root, "lines");
    if (cJSON_IsArray(lines)) {
        int count = cJSON_GetArraySize(lines);
        for (int i = 0; i < count && i < OLED_LINE_COUNT; i++) {
            cJSON *item = cJSON_GetArrayItem(lines, i);
            if (cJSON_IsString(item) && item->valuestring) {
                oled_display_set_line(i, item->valuestring);
            }
        }
    }

    cJSON_Delete(root);
}

static void json_serial_task(void *arg)
{
    int rx_len = 0;
    (void)arg;

    while (true) {
        uint8_t byte;
        int byteread = usb_serial_jtag_read_bytes(&byte, 1, pdMS_TO_TICKS(10));
        if (byteread <= 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (byte == '\n' || byte == '\r') {
            /* End of line: parse the accumulated JSON object, if any. */
            if (rx_len > 0) {
                usb_rx_buf[rx_len] = '\0';
                process_json_line(usb_rx_buf);
                rx_len = 0;
            }
            continue;
        }

        /* Accumulate, leaving room for the null terminator. Drop overlong
         * lines (no valid JSON command fits in the buffer anyway). */
        if (rx_len < (int)sizeof(usb_rx_buf) - 1) {
            usb_rx_buf[rx_len++] = (char)byte;
        } else {
            rx_len = 0;
        }
    }
}

/* ---- S3 power control ---- */

#if defined(CONFIG_IDF_TARGET_ESP32S3)

static void heltec_oled_power_and_reset(void)
{
    gpio_reset_pin(HELTEC_VEXT_GPIO);
    gpio_set_direction(HELTEC_VEXT_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(HELTEC_VEXT_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(50));

    gpio_reset_pin(HELTEC_OLED_RST_GPIO);
    gpio_set_direction(HELTEC_OLED_RST_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(HELTEC_OLED_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(HELTEC_OLED_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(HELTEC_OLED_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
}

#endif

/* ---- Init ---- */

void oled_display_init(void)
{
    oled_mutex = xSemaphoreCreateMutex();
    if (!oled_mutex) {
        ESP_LOGE(TAG, "Failed to create mutex");
        return;
    }

#if defined(CONFIG_IDF_TARGET_ESP32S3)
    heltec_oled_power_and_reset();
#endif

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = -1,
        .sda_io_num = OLED_DEFAULT_SDA,
        .scl_io_num = OLED_DEFAULT_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &i2c_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(err));
        return;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_I2C_ADDR,
        .scl_speed_hz = 400000,
    };
    err = i2c_master_bus_add_device(i2c_bus, &dev_cfg, &i2c_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C device add failed: %s", esp_err_to_name(err));
        i2c_del_master_bus(i2c_bus);
        i2c_bus = NULL;
        return;
    }

    err = oled_init_display();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OLED init failed: %s", esp_err_to_name(err));
        i2c_master_bus_rm_device(i2c_dev);
        i2c_del_master_bus(i2c_bus);
        i2c_dev = NULL;
        i2c_bus = NULL;
        return;
    }

    ESP_LOGI(TAG, "OLED %dx%d running on SDA=%d SCL=%d", OLED_WIDTH, OLED_HEIGHT, OLED_DEFAULT_SDA, OLED_DEFAULT_SCL);

    /* Init line buffers */
    memset(lineBuf, 0, sizeof(lineBuf));

    /* Install USB driver if console didn't already */
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t usb_config = {
            .rx_buffer_size = 256,
            .tx_buffer_size = 256,
        };
        err = usb_serial_jtag_driver_install(&usb_config);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "USB serial JTAG install failed: %s", esp_err_to_name(err));
            return;
        }
    }

    xTaskCreate(json_serial_task, "json_serial", 4096, NULL, 3, NULL);
}

#endif /* CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32S3 */
