#include "wifi_manager.h"
#include "config.h"
#include "gateway_client.h"
#include "global.h"

#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

static const char *TAG = "WIFI_MGR";

static volatile bool    s_wifi_connecting   = false;
static volatile int64_t s_last_disconnect_us = 0;

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START && DEFAULT_WIFI_SSID[0] != '\0') {
        s_wifi_connecting = true;
        ESP_LOGI(TAG, "[WIFI] Dang ket noi SSID '%s'...", DEFAULT_WIFI_SSID);
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)data;
        s_wifi_connecting = false;
        s_last_disconnect_us = esp_timer_get_time();
        global_set_wifi_connected(false, NULL);
        esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);
        ESP_LOGW(TAG, "[WIFI] Mat/khong ket noi duoc Wi-Fi (reason=%d) -> giu kenh %d, thu lai sau %ds",
                 disc ? disc->reason : -1, ESPNOW_FALLBACK_CHANNEL, WIFI_RETRY_INTERVAL_MS / 1000);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *evt = (ip_event_got_ip_t *)data;
        s_wifi_connecting = false;

        uint8_t ch = 0;
        wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
        esp_wifi_get_channel(&ch, &second);

        char ip_buf[16];
        snprintf(ip_buf, sizeof(ip_buf), IPSTR, IP2STR(&evt->ip_info.ip));
        ESP_LOGI(TAG, "[WIFI] KET NOI THANH CONG! SSID='%s' | IP=%s | Channel=%u",
                 DEFAULT_WIFI_SSID, ip_buf, (unsigned)ch);

        // Danh thuc web_server_task va gateway_client_task gui du lieu ngay lap tuc
        global_set_wifi_connected(true, ip_buf);
        gateway_client_trigger_push();
    }
}

static void wifi_reconnect_task(void *pvParameters)
{
    (void)pvParameters;
    while (1) {
        if (!global_is_wifi_connected() && !s_wifi_connecting && DEFAULT_WIFI_SSID[0] != '\0') {
            int64_t now_us = esp_timer_get_time();
            if ((now_us - s_last_disconnect_us) >= ((int64_t)WIFI_RETRY_INTERVAL_MS * 1000LL)) {
                s_wifi_connecting = true;
                s_last_disconnect_us = now_us;
                ESP_LOGI(TAG, "[WIFI] Thu ket noi lai SSID '%s'...", DEFAULT_WIFI_SSID);
                esp_err_t err = esp_wifi_connect();
                if (err != ESP_OK) {
                    s_wifi_connecting = false;
                    ESP_LOGW(TAG, "[WIFI] esp_wifi_connect failed: %s", esp_err_to_name(err));
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

esp_err_t wifi_manager_init(void)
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
        sta.sta.pmf_cfg.capable    = true;
        sta.sta.pmf_cfg.required   = false;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    if (DEFAULT_WIFI_SSID[0] == '\0') {
        esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);
    }

    xTaskCreate(wifi_reconnect_task, "wifi_reconn", 3072, NULL, 1, NULL);
    return ESP_OK;
}

bool wifi_manager_is_connecting(void)
{
    return s_wifi_connecting;
}
