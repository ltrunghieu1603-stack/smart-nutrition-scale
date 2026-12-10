#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "global.h"
#include "scale_hx711.h"
#include "scale_espnow.h"
#include "lcd_i2c.h"
#include "button.h"

static const char *TAG = "MAIN";

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_LOGI(TAG, "=== HE THONG CAN DINH DUONG HX711 + ESP-NOW + LCD ===");

    // 1) Khoi tao bien dung chung va mutex truoc khi tao cac task
    global_init();

    // 2) Khoi tao Wi-Fi STA + ESP-NOW Receiver de nhan ten mon an tu ESP32-CAM
    scale_espnow_init();

    // 3) Khoi dong cac task doc lap: doc can, hien thi LCD va doc nut nhan 
    xTaskCreate(scale_task,  "scale_task",  4096, NULL, 2, NULL);
    xTaskCreate(lcd_task,    "lcd_task",    4096, NULL, 1, NULL);
    xTaskCreate(button_task, "button_task", 2048, NULL, 2, NULL);
}
