#include "scale_espnow.h"
#include "config.h"
#include "gateway_client.h"
#include "global.h"
#include "nutrition.h"
#include "wifi_manager.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_wifi.h"

static const char *TAG = "SCALE_ESPNOW";

static volatile bool     s_espnow_ready = false;
static volatile uint32_t s_rx_count     = 0;
static char              s_last_food[24] = {0};

static void espnow_recv_cb(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len)
{
    (void)recv_info;
    if (data == NULL || len != (int)sizeof(espnow_food_msg_t)) {
        return;
    }

    espnow_food_msg_t msg;
    memcpy(&msg, data, sizeof(msg));
    if (msg.magic != ESPNOW_FOOD_MAGIC) {
        return;
    }
    msg.food_id[sizeof(msg.food_id) - 1] = '\0';
    s_rx_count++;
    snprintf(s_last_food, sizeof(s_last_food), "%s", msg.food_id);

    if (nutrition_is_empty_label(msg.food_id)) {
        global_clear_food();
    } else {
        global_set_food(msg.food_id, msg.confidence, msg.seq);
    }
    gateway_client_trigger_push();
    ESP_LOGI(TAG, "[RX #%lu] Mon='%s' (%u%%)",
             (unsigned long)s_rx_count, msg.food_id, (unsigned)msg.confidence);
}

static void espnow_status_task(void *pvParameters)
{
    (void)pvParameters;
    while (1) {
        uint8_t ch = 0;
        wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
        esp_wifi_get_channel(&ch, &second);

        const char *espnow_str = (s_rx_count == 0) ? "CHUA NHAN DUOC GOI TIN" : s_last_food;
        if (global_is_wifi_connected()) {
            char ip[16];
            global_get_ip_str(ip, sizeof(ip));
            ESP_LOGI(TAG, "[STATUS] Wi-Fi: DA KET NOI (%s | %s | CH=%u) | ESP-NOW: rx=%lu (%s)",
                     DEFAULT_WIFI_SSID, ip, (unsigned)ch,
                     (unsigned long)s_rx_count, espnow_str);
        } else if (wifi_manager_is_connecting()) {
            ESP_LOGI(TAG, "[STATUS] Wi-Fi: DANG KET NOI '%s'... (CH=%u) | ESP-NOW: rx=%lu (%s)",
                     DEFAULT_WIFI_SSID, (unsigned)ch,
                     (unsigned long)s_rx_count, espnow_str);
        } else {
            ESP_LOGW(TAG, "[STATUS] Wi-Fi: CHUA KET NOI (CH=%u) | ESP-NOW: rx=%lu (%s)",
                     (unsigned)ch, (unsigned long)s_rx_count, espnow_str);
        }

        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

esp_err_t scale_espnow_init(void)
{
    esp_err_t ret = esp_now_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_now_init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_now_register_recv_cb(espnow_recv_cb);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_now_register_recv_cb failed: %s", esp_err_to_name(ret));
        esp_now_deinit();
        return ret;
    }

    s_espnow_ready = true;
    xTaskCreate(espnow_status_task, "espnow_status", 3072, NULL, 1, NULL);
    ESP_LOGI(TAG, "ESP-NOW Receiver san sang");
    return ESP_OK;
}

bool scale_espnow_is_ready(void)
{
    return s_espnow_ready;
}

uint32_t scale_espnow_get_rx_count(void)
{
    return s_rx_count;
}
