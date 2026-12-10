#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "cam_camera.h"
#include "cam_config.h"
#include "cam_coreiot.h"
#include "cam_espnow.h"
#include "cam_http.h"
#include "cam_tinyml.h"
#include "cam_wifi.h"

// ============================================================================
// NODE 2: ESP32-S3 N16R8 CAM (OV3660 / OV5640 / OV2640) - MODULAR ESP-IDF
//   1. Tự chụp & nhận diện 5 món ăn cơ bản bằng TinyML (cam_tinyml.c)
//   2. Truyền chuỗi tên món ăn sang YoloUNO bằng ESP-NOW (cam_espnow.c)
//   3. Tự gửi hình ảnh JPEG + tên món trực tiếp lên CoreIOT (cam_coreiot.c)
//   4. Phục vụ Web Live MJPEG (port 81) & cấu hình Wi-Fi/Token (cam_http.c)
// ============================================================================

static const char *TAG = "SMARTSCALE_CAM";

static inline uint32_t main_millis_now(void) {
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

// Tác vụ chạy nền: định kỳ nhận diện TinyML -> gửi tên món qua ESP-NOW -> đẩy ảnh lên CoreIOT
static void tinyml_coreiot_worker_task(void *pvParameters) {
    (void)pvParameters;
    const size_t work_cap = 128 * 1024;
    uint8_t *work_buf = (uint8_t *)heap_caps_malloc(work_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (work_buf == NULL) {
        work_buf = (uint8_t *)malloc(64 * 1024);
    }

    uint32_t last_upload_ms = 0;

    // Đợi hệ thống & Wi-Fi ổn định sau khởi động
    vTaskDelay(pdMS_TO_TICKS(2500));

    while (1) {
        if (cam_camera_is_ready() && work_buf != NULL) {
            size_t jpeg_len = 0;
            bool ok = cam_camera_get_jpeg_copy(work_buf, work_cap, &jpeg_len, true, true, NULL);
            if (ok && jpeg_len > 0) {
                FoodTinyMlResult ml_res = {0};
                bool ml_ok = cam_tinyml_classify_jpeg(work_buf, jpeg_len, &ml_res);

                // Gửi mã món ăn ("com_trang".."tao" hoặc "none" nếu trống) sang YoloUNO bằng ESP-NOW
                if (ml_ok) {
                    cam_espnow_send_food_name(&ml_res);
                }

                // Tự gửi hình ảnh & tên món lên server CoreIOT theo chu kỳ khi đã có Wi-Fi STA
                uint32_t now_ms = main_millis_now();
                if (cam_wifi_is_sta_connected() &&
                    (now_ms - last_upload_ms >= COREIOT_UPLOAD_INTERVAL_MS)) {
                    int http_code = cam_coreiot_upload_frame(work_buf, jpeg_len, &ml_res);
                    if (http_code != 0) {
                        last_upload_ms = now_ms;
                    }
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TINYML_INFER_INTERVAL_MS));
    }
}

void app_main(void) {
    vTaskDelay(pdMS_TO_TICKS(300));
    printf("\n================================================================\n");
    printf(" SMART SCALE - NODE 2: ESP32-S3 N16R8 CAM (MODULAR ESP-IDF)\n");
    printf(" TinyML 5-Food Classifier + ESP-NOW Food TX + CoreIOT Direct\n");
    printf("================================================================\n");

    cam_wifi_init_nvs();

    gpio_config_t boot_cfg = {
        .pin_bit_mask = (1ULL << CAM_BOOT_PIN),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE
    };
    gpio_config(&boot_cfg);

    cam_camera_init();
    cam_tinyml_init();
    cam_coreiot_init();

    cam_wifi_load_prefs();
    cam_wifi_init_stack();
    cam_espnow_start_worker();

    if (cam_wifi_get_ssid()[0] != '\0') {
        cam_wifi_start_sta();
    } else {
        cam_wifi_start_ap();
    }

    cam_http_start_servers();

    xTaskCreatePinnedToCore(
        tinyml_coreiot_worker_task, "TinyMLCoreIoT", 8192, NULL, 3, NULL, 1);

    ESP_LOGI(TAG, "All modules started cleanly.");

    while (1) {
        cam_wifi_poll_loop_step();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
