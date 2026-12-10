#include "scale_espnow.h"
#include "config.h"
#include "global.h"
#include "nutrition.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

static const char *TAG = "SCALE_ESPNOW";

static volatile bool     s_espnow_ready    = false;
static volatile bool     s_wifi_connected  = false;
static volatile bool     s_wifi_connecting = false;
static volatile uint32_t s_rx_count        = 0;
static esp_ip4_addr_t    s_sta_ip          = {0};
static char              s_last_food[24]   = {0};

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START && DEFAULT_WIFI_SSID[0] != '\0') {
        s_wifi_connecting = true;
        ESP_LOGI(TAG, "[WIFI] Dang ket noi SSID '%s'...", DEFAULT_WIFI_SSID);
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)data;
        s_wifi_connected  = false;
        s_wifi_connecting = false;
        esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);
        ESP_LOGW(TAG, "[WIFI] Mat/khong ket noi duoc Wi-Fi (reason=%d) -> giu kenh %d cho ESP-NOW",
                 disc ? disc->reason : -1, ESPNOW_FALLBACK_CHANNEL);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *evt = (ip_event_got_ip_t *)data;
        s_sta_ip          = evt->ip_info.ip;
        s_wifi_connected  = true;
        s_wifi_connecting = false;
        uint8_t ch = 0;
        wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
        esp_wifi_get_channel(&ch, &second);
        ESP_LOGI(TAG, "[WIFI] KET NOI THANH CONG! SSID='%s' | IP=" IPSTR " | Channel=%u",
                 DEFAULT_WIFI_SSID, IP2STR(&s_sta_ip), (unsigned)ch);
    }
}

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
        if (s_wifi_connected) {
            ESP_LOGI(TAG, "[STATUS] Wi-Fi: DA KET NOI (%s | " IPSTR " | CH=%u) | ESP-NOW: rx=%lu (%s)",
                     DEFAULT_WIFI_SSID, IP2STR(&s_sta_ip), (unsigned)ch,
                     (unsigned long)s_rx_count, espnow_str);
        } else if (s_wifi_connecting) {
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
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t sta = {0};
    if (DEFAULT_WIFI_SSID[0] != '\0') {
        snprintf((char *)sta.sta.ssid, sizeof(sta.sta.ssid), "%s", DEFAULT_WIFI_SSID);
        snprintf((char *)sta.sta.password, sizeof(sta.sta.password), "%s", DEFAULT_WIFI_PASSWORD);
        sta.sta.threshold.authmode = (DEFAULT_WIFI_PASSWORD[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);

    ret = esp_now_init();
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
