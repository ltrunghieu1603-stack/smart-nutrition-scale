#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "global.h"
#include "wifi_manager.h"
#include "scale_hx711.h"
#include "scale_espnow.h"
#include "lcd_i2c.h"
#include "button.h"
#include "web_server.h"
#include "gateway_client.h"

static const char *TAG = "MAIN";

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_LOGI(TAG, "=== YOLOUNO SMART SCALE (HX711 + ESP-NOW + GATEWAY BRIDGE) ===");

    // 1) Khoi tao bien dung chung va mutex truoc khi tao cac task
    global_init();

    // 2) Khoi tao Wi-Fi STA 
    wifi_manager_init();

    // 3) Khoi tao ESP-NOW Receiver (nhan ten mon an tu ESP32-CAM)
    scale_espnow_init();

    // 4) Task can, LCD, nut nhan
    xTaskCreate(scale_task,  "scale_task",  4096, NULL, 2, NULL);
    xTaskCreate(lcd_task,    "lcd_task",    4096, NULL, 1, NULL);
    xTaskCreate(button_task, "button_task", 2048, NULL, 2, NULL);

    // 5) Task mang: Web Server noi bo & gui du lieu qua Laptop IoT Gateway
    xTaskCreate(web_server_task,     "web_server", 4096, NULL, 1, NULL);
    xTaskCreate(gateway_client_task, "gw_client",  6144, NULL, 1, NULL);
}
