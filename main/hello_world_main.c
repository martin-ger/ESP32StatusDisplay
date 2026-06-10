#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "oled_display.h"

static const char *TAG = "status_display";

void app_main(void)
{
    ESP_LOGI(TAG, "Starting status display");

    oled_display_init();

    /* Splash / idle screen — shown until the host sends JSON over USB.
     * Lines are <=12 chars (72x40 panel). Overwritten on first valid input. */
    oled_display_set_line(0, "Status Disp");
    oled_display_set_line(1, "ESP32-C3");
    oled_display_set_line(2, "Ready.");
    oled_display_set_line(3, "Waiting for");
    oled_display_set_line(4, "USB data...");

    ESP_LOGI(TAG, "Ready. Send JSON: {\"lines\":[\"L1\",...,\"L5\"]}");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
