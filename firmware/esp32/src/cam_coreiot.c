#include "cam_coreiot.h"
#include "cam_config.h"
#include "cam_wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "mbedtls/base64.h"

static const char *TAG = "CAM_COREIOT";

#define COREIOT_B64_BUF_CAP   (128 * 1024)
#define COREIOT_JSON_BUF_CAP  (132 * 1024)

static char             *s_b64_buf          = NULL;
static char             *s_json_buf         = NULL;
static SemaphoreHandle_t s_upload_mutex     = NULL;
static uint32_t          s_upload_ok        = 0;
static uint32_t          s_upload_err       = 0;
static int               s_last_http_status = 0;

bool cam_coreiot_init(void) {
    if (s_upload_mutex == NULL) {
        s_upload_mutex = xSemaphoreCreateMutex();
    }
    if (s_b64_buf == NULL) {
        s_b64_buf = (char *)heap_caps_malloc(COREIOT_B64_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_json_buf == NULL) {
        s_json_buf = (char *)heap_caps_malloc(COREIOT_JSON_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_b64_buf == NULL || s_json_buf == NULL) {
        ESP_LOGE(TAG, "Failed to allocate PSRAM upload buffers");
        return false;
    }
    ESP_LOGI(TAG, "Direct CoreIOT HTTP uploader ready (%s:%d)",
             DEFAULT_COREIOT_HOST, DEFAULT_COREIOT_PORT);
    return true;
}

int cam_coreiot_upload_frame(const uint8_t *jpeg_buf, size_t jpeg_len, const FoodTinyMlResult *ml_res) {
    if (jpeg_buf == NULL || jpeg_len == 0 || s_b64_buf == NULL || s_json_buf == NULL || s_upload_mutex == NULL) {
        return -1;
    }
    if (!cam_wifi_is_sta_connected()) {
        return 0;
    }

    const char *token = cam_wifi_get_coreiot_token();
    if (token == NULL || token[0] == '\0') {
        return 0;
    }

    if (xSemaphoreTake(s_upload_mutex, pdMS_TO_TICKS(1500)) != pdTRUE) {
        return -2;
    }

    size_t b64_len = 0;
    int mret = mbedtls_base64_encode(
        (unsigned char *)s_b64_buf, COREIOT_B64_BUF_CAP - 1, &b64_len, jpeg_buf, jpeg_len);
    if (mret != 0 || b64_len == 0) {
        s_upload_err++;
        xSemaphoreGive(s_upload_mutex);
        ESP_LOGW(TAG, "Base64 encode failed (jpeg=%u B, ret=%d)", (unsigned)jpeg_len, mret);
        return -3;
    }
    s_b64_buf[b64_len] = '\0';

    const char *food_name = (ml_res != NULL && ml_res->food_name[0] != '\0')
                                ? ml_res->food_name
                                : "Chua nhan dien";
    float conf       = (ml_res != NULL) ? ml_res->confidence : 0.0f;
    uint32_t infer_u = (ml_res != NULL) ? ml_res->inference_us : 0;

    char pending_str[64];
    if (ml_res != NULL && ml_res->valid && ml_res->food_name[0] != '\0') {
        snprintf(pending_str, sizeof(pending_str), "%s (%.0f%%)", ml_res->food_name, conf * 100.0f);
    } else {
        snprintf(pending_str, sizeof(pending_str), "Chua dat mon");
    }

    int json_len = snprintf(
        s_json_buf, COREIOT_JSON_BUF_CAP,
        "{\"cam_image_b64\":\"%s\","
        "\"active_food_name\":\"%s\","
        "\"pending_food_str\":\"%s\","
        "\"food_confidence\":%.2f,"
        "\"cam_status_str\":\"ESP32-S3 TinyML Direct\","
        "\"cam_online\":true,"
        "\"tinyml_inference_us\":%u}",
        s_b64_buf, food_name, pending_str, conf, (unsigned)infer_u);

    if (json_len <= 0 || json_len >= (int)COREIOT_JSON_BUF_CAP) {
        s_upload_err++;
        xSemaphoreGive(s_upload_mutex);
        return -4;
    }

    char url[192];
    snprintf(url, sizeof(url), "http://%s:%d/api/v1/%s/telemetry",
             DEFAULT_COREIOT_HOST, DEFAULT_COREIOT_PORT, token);

    esp_http_client_config_t cfg = {
        .url               = url,
        .method            = HTTP_METHOD_POST,
        .timeout_ms        = 5000,
        .disable_auto_redirect = false,
    };

    int status_code = -1;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client != NULL) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, s_json_buf, json_len);
        esp_err_t err = esp_http_client_perform(client);
        if (err == ESP_OK) {
            status_code = esp_http_client_get_status_code(client);
            s_last_http_status = status_code;
            if (status_code >= 200 && status_code < 300) {
                s_upload_ok++;
                ESP_LOGI(TAG, "Uploaded image to CoreIOT OK (HTTP %d, %u B JPEG, food=%s)",
                         status_code, (unsigned)jpeg_len, food_name);
            } else {
                s_upload_err++;
                ESP_LOGW(TAG, "CoreIOT returned HTTP %d", status_code);
            }
        } else {
            s_upload_err++;
            s_last_http_status = -1;
            ESP_LOGW(TAG, "CoreIOT HTTP POST failed: %s", esp_err_to_name(err));
        }
        esp_http_client_cleanup(client);
    } else {
        s_upload_err++;
    }

    xSemaphoreGive(s_upload_mutex);
    return status_code;
}

void cam_coreiot_get_stats(CoreIotUploadStats *out_stats) {
    if (out_stats == NULL) return;
    const char *token = cam_wifi_get_coreiot_token();
    out_stats->upload_ok        = s_upload_ok;
    out_stats->upload_err       = s_upload_err;
    out_stats->last_http_status = s_last_http_status;
    out_stats->configured       = (token != NULL && token[0] != '\0');
}
