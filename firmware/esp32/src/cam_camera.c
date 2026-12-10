#include "cam_camera.h"
#include "cam_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

static const char *TAG = "CAM_HW";

static bool              s_camera_ready    = false;
static char              s_sensor_name[32] = "UNKNOWN";
static esp_err_t         s_cam_err         = ESP_OK;
static uint8_t          *s_snapshot_buf    = NULL;
static uint8_t          *s_stream_buf      = NULL;
static size_t            s_snapshot_cap    = 256 * 1024;
static size_t            s_snapshot_len    = 0;
static uint32_t          s_snapshot_ms     = 0;
static SemaphoreHandle_t s_cam_mutex       = NULL;

static inline uint32_t cam_millis_now(void) {
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static void recover_sccb_gpio_bus(void) {
    gpio_config_t io_cfg = {
        .pin_bit_mask = (1ULL << CAM_PIN_SIOD) | (1ULL << CAM_PIN_SIOC),
        .mode         = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE
    };
    gpio_config(&io_cfg);
    gpio_set_level(CAM_PIN_SIOD, 1);
    gpio_set_level(CAM_PIN_SIOC, 1);
    esp_rom_delay_us(20);

    for (int i = 0; i < 9; ++i) {
        gpio_set_level(CAM_PIN_SIOC, 0);
        esp_rom_delay_us(10);
        gpio_set_level(CAM_PIN_SIOC, 1);
        esp_rom_delay_us(10);
    }
    gpio_set_level(CAM_PIN_SIOD, 0);
    esp_rom_delay_us(10);
    gpio_set_level(CAM_PIN_SIOC, 1);
    esp_rom_delay_us(10);
    gpio_set_level(CAM_PIN_SIOD, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
}

bool cam_camera_init(void) {
    if (s_cam_mutex == NULL) {
        s_cam_mutex = xSemaphoreCreateMutex();
    }

    size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    bool has_psram = (psram_total > 0);

    recover_sccb_gpio_bus();
    ESP_LOGI(TAG, "GPIO4(SIOD)=%d | GPIO5(SIOC)=%d | PSRAM=%u B",
             gpio_get_level(CAM_PIN_SIOD), gpio_get_level(CAM_PIN_SIOC), (unsigned)psram_total);

    camera_config_t config = {0};
    config.ledc_channel  = LEDC_CHANNEL_0;
    config.ledc_timer    = LEDC_TIMER_0;
    config.pin_d0        = CAM_PIN_Y2;
    config.pin_d1        = CAM_PIN_Y3;
    config.pin_d2        = CAM_PIN_Y4;
    config.pin_d3        = CAM_PIN_Y5;
    config.pin_d4        = CAM_PIN_Y6;
    config.pin_d5        = CAM_PIN_Y7;
    config.pin_d6        = CAM_PIN_Y8;
    config.pin_d7        = CAM_PIN_Y9;
    config.pin_xclk      = CAM_PIN_XCLK;
    config.pin_pclk      = CAM_PIN_PCLK;
    config.pin_vsync     = CAM_PIN_VSYNC;
    config.pin_href      = CAM_PIN_HREF;
    config.pin_sccb_sda  = CAM_PIN_SIOD;
    config.pin_sccb_scl  = CAM_PIN_SIOC;
    config.pin_pwdn      = CAM_PIN_PWDN;
    config.pin_reset     = CAM_PIN_RESET;
    config.sccb_i2c_port = 0;
    config.xclk_freq_hz  = 20000000;
    config.pixel_format  = PIXFORMAT_JPEG;
    config.frame_size    = FRAMESIZE_VGA;

    if (has_psram) {
        config.jpeg_quality = 18;
        config.fb_count     = 3;
        config.fb_location  = CAMERA_FB_IN_PSRAM;
        config.grab_mode    = CAMERA_GRAB_LATEST;
    } else {
        ESP_LOGW(TAG, "PSRAM not detected! Falling back to DRAM single buffer.");
        config.jpeg_quality = 18;
        config.fb_count     = 1;
        config.fb_location  = CAMERA_FB_IN_DRAM;
        config.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;
    }

    s_cam_err = esp_camera_init(&config);
    if (s_cam_err != ESP_OK) {
        ESP_LOGW(TAG, "Init attempt 1 (20MHz) failed (0x%x: %s), retrying at 10MHz...",
                 (unsigned)s_cam_err, esp_err_to_name(s_cam_err));
        esp_camera_deinit();
        vTaskDelay(pdMS_TO_TICKS(150));
        config.xclk_freq_hz = 10000000;
        s_cam_err = esp_camera_init(&config);
    }

    if (s_cam_err != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed with code 0x%x (%s)",
                 (unsigned)s_cam_err, esp_err_to_name(s_cam_err));
        esp_camera_deinit();
        s_camera_ready = false;
        return false;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s != NULL) {
        uint16_t pid = s->id.PID;
        if (pid == OV3660_PID) {
            strncpy(s_sensor_name, "OV3660", sizeof(s_sensor_name) - 1);
            s->set_vflip(s, 1);
            s->set_brightness(s, 1);
            s->set_saturation(s, -1);
        } else if (pid == OV5640_PID) {
            strncpy(s_sensor_name, "OV5640", sizeof(s_sensor_name) - 1);
            s->set_vflip(s, 1);
        } else if (pid == OV2640_PID) {
            strncpy(s_sensor_name, "OV2640", sizeof(s_sensor_name) - 1);
        } else {
            snprintf(s_sensor_name, sizeof(s_sensor_name), "PID_0x%04X", pid);
        }
        s->set_framesize(s, FRAMESIZE_VGA);
    }

    if (s_snapshot_buf == NULL) {
        if (has_psram) {
            s_snapshot_cap = 256 * 1024;
            s_snapshot_buf = (uint8_t *)heap_caps_malloc(s_snapshot_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (s_snapshot_buf == NULL) {
            s_snapshot_cap = 64 * 1024;
            s_snapshot_buf = (uint8_t *)malloc(s_snapshot_cap);
        }
    }
    if (s_stream_buf == NULL && s_snapshot_cap > 0) {
        size_t stream_alloc = s_snapshot_cap + STREAM_HDR_RESERVE + 4;
        if (has_psram) {
            s_stream_buf = (uint8_t *)heap_caps_malloc(stream_alloc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (s_stream_buf == NULL) {
            s_stream_buf = (uint8_t *)malloc(stream_alloc);
        }
    }

    s_camera_ready = true;
    ESP_LOGI(TAG, "Initialized %s (640x480 JPEG, PSRAM free=%u B)",
             s_sensor_name, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return true;
}

bool        cam_camera_is_ready(void)        { return s_camera_ready; }
const char *cam_camera_get_sensor_name(void) { return s_sensor_name; }
esp_err_t   cam_camera_get_last_err(void)    { return s_cam_err; }
size_t      cam_camera_get_snapshot_len(void){ return s_snapshot_len; }
size_t      cam_camera_get_snapshot_cap(void){ return s_snapshot_cap; }

size_t cam_camera_capture_snapshot(void) {
    if (!s_camera_ready || s_cam_mutex == NULL) return 0;
    size_t captured_bytes = 0;

    if (xSemaphoreTake(s_cam_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb != NULL) {
            if (s_snapshot_buf != NULL && fb->len <= s_snapshot_cap) {
                memcpy(s_snapshot_buf, fb->buf, fb->len);
                s_snapshot_len = fb->len;
                s_snapshot_ms  = cam_millis_now();
                captured_bytes = fb->len;
            }
            esp_camera_fb_return(fb);
        }
        xSemaphoreGive(s_cam_mutex);
    }
    return captured_bytes;
}

bool cam_camera_get_jpeg_copy(uint8_t *dst, size_t dst_cap, size_t *out_len,
                              bool force_live, bool preview_only, bool *out_from_snapshot) {
    if (!s_camera_ready || s_cam_mutex == NULL || dst == NULL || out_len == NULL) {
        return false;
    }
    *out_len = 0;
    if (out_from_snapshot != NULL) *out_from_snapshot = false;

    uint32_t age_ms = cam_millis_now() - s_snapshot_ms;
    if (!force_live && !preview_only && s_snapshot_len > 0 && age_ms <= 3500) {
        if (xSemaphoreTake(s_cam_mutex, pdMS_TO_TICKS(800)) == pdTRUE) {
            if (s_snapshot_buf != NULL && s_snapshot_len > 0 && s_snapshot_len <= dst_cap) {
                memcpy(dst, s_snapshot_buf, s_snapshot_len);
                *out_len = s_snapshot_len;
                if (out_from_snapshot != NULL) *out_from_snapshot = true;
                xSemaphoreGive(s_cam_mutex);
                return true;
            }
            xSemaphoreGive(s_cam_mutex);
        }
    }

    if (xSemaphoreTake(s_cam_mutex, pdMS_TO_TICKS(1200)) == pdTRUE) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb == NULL) {
            xSemaphoreGive(s_cam_mutex);
            return false;
        }
        bool ok = false;
        if (fb->len <= dst_cap) {
            memcpy(dst, fb->buf, fb->len);
            *out_len = fb->len;
            ok = true;
        }
        if (!preview_only && s_snapshot_buf != NULL && fb->len <= s_snapshot_cap) {
            memcpy(s_snapshot_buf, fb->buf, fb->len);
            s_snapshot_len = fb->len;
            s_snapshot_ms  = cam_millis_now();
        }
        esp_camera_fb_return(fb);
        xSemaphoreGive(s_cam_mutex);
        return ok;
    }
    return false;
}

bool cam_camera_grab_stream_frame(uint8_t **out_stream_buf, size_t *out_len) {
    if (!s_camera_ready || s_cam_mutex == NULL || s_stream_buf == NULL || out_len == NULL) {
        return false;
    }
    *out_len = 0;
    if (out_stream_buf != NULL) *out_stream_buf = s_stream_buf;

    if (xSemaphoreTake(s_cam_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb != NULL) {
            if (fb->len <= s_snapshot_cap) {
                memcpy(s_stream_buf + STREAM_HDR_RESERVE, fb->buf, fb->len);
                *out_len = fb->len;
            }
            esp_camera_fb_return(fb);
        }
        xSemaphoreGive(s_cam_mutex);
    }
    return (*out_len > 0);
}
