#include "cam_wifi.h"
#include "cam_config.h"
#include "cam_espnow.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "CAM_WIFI";

static char              s_wifi_ssid[33]       = DEFAULT_WIFI_SSID;
static char              s_wifi_pass[65]       = DEFAULT_WIFI_PASSWORD;
static char              s_coreiot_token[65]   = DEFAULT_COREIOT_DEVICE_TOKEN;
static char              s_mac_str[18]         = "00:00:00:00:00:00";
static esp_netif_t      *s_sta_netif           = NULL;
static esp_netif_t      *s_ap_netif            = NULL;
static volatile bool     s_is_ap_mode          = false;
static volatile bool     s_sta_connected       = false;
static volatile bool     s_connecting          = false;
static volatile uint32_t s_connect_start_ms    = 0;
static volatile bool     s_pending_sta_switch  = false;
static volatile uint32_t s_pending_sta_ms      = 0;
static volatile bool     s_pending_ap_fallback = false;
static volatile bool     s_need_espnow_reinit     = false;
static volatile int      s_sta_retry_cnt          = 0;
static volatile bool     s_auto_reconnect_enabled = true;
static volatile uint32_t s_last_reconnect_ms      = 0;
static esp_ip4_addr_t    s_sta_ip                 = {0};

static inline uint32_t wifi_millis_now(void) {
  return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

void cam_wifi_init_nvs(void) {
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
      ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_LOGW(TAG, "NVS partition full/outdated, erasing...");
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);
}

void cam_wifi_load_prefs(void) {
  nvs_handle_t handle;
  if (nvs_open("smartcam", NVS_READONLY, &handle) == ESP_OK) {
    char buf[65] = {0};
    size_t len = sizeof(buf);
    if (nvs_get_str(handle, "ssid", buf, &len) == ESP_OK && buf[0] != '\0') {
      strncpy(s_wifi_ssid, buf, sizeof(s_wifi_ssid) - 1);
      s_wifi_ssid[sizeof(s_wifi_ssid) - 1] = '\0';

      len = sizeof(buf);
      memset(buf, 0, sizeof(buf));
      if (nvs_get_str(handle, "pass", buf, &len) == ESP_OK) {
        strncpy(s_wifi_pass, buf, sizeof(s_wifi_pass) - 1);
        s_wifi_pass[sizeof(s_wifi_pass) - 1] = '\0';
      } else {
        s_wifi_pass[0] = '\0';
      }
      ESP_LOGI(TAG, "[NVS] Loaded Wi-Fi SSID: %s", s_wifi_ssid);
    }

    len = sizeof(buf);
    memset(buf, 0, sizeof(buf));
    if (nvs_get_str(handle, "coreiot_tok", buf, &len) == ESP_OK &&
        buf[0] != '\0') {
      strncpy(s_coreiot_token, buf, sizeof(s_coreiot_token) - 1);
      s_coreiot_token[sizeof(s_coreiot_token) - 1] = '\0';
      ESP_LOGI(TAG, "[NVS] Loaded CoreIOT Device Token (len=%u)",
               (unsigned)strlen(s_coreiot_token));
    }
    nvs_close(handle);
  }
}

void cam_wifi_save_wifi_prefs(const char *ssid, const char *pass) {
  if (ssid != NULL && ssid[0] != '\0') {
    strncpy(s_wifi_ssid, ssid, sizeof(s_wifi_ssid) - 1);
    s_wifi_ssid[sizeof(s_wifi_ssid) - 1] = '\0';
  }
  if (pass != NULL) {
    strncpy(s_wifi_pass, pass, sizeof(s_wifi_pass) - 1);
    s_wifi_pass[sizeof(s_wifi_pass) - 1] = '\0';
  }

  nvs_handle_t handle;
  if (nvs_open("smartcam", NVS_READWRITE, &handle) == ESP_OK) {
    nvs_set_str(handle, "ssid", s_wifi_ssid);
    nvs_set_str(handle, "pass", s_wifi_pass);
    nvs_commit(handle);
    nvs_close(handle);
    ESP_LOGI(TAG, "[NVS] Saved Wi-Fi SSID: %s", s_wifi_ssid);
  }
}

void cam_wifi_save_coreiot_token(const char *token) {
  if (token == NULL)
    return;
  strncpy(s_coreiot_token, token, sizeof(s_coreiot_token) - 1);
  s_coreiot_token[sizeof(s_coreiot_token) - 1] = '\0';

  nvs_handle_t handle;
  if (nvs_open("smartcam", NVS_READWRITE, &handle) == ESP_OK) {
    nvs_set_str(handle, "coreiot_tok", s_coreiot_token);
    nvs_commit(handle);
    nvs_close(handle);
    ESP_LOGI(TAG, "[NVS] Saved CoreIOT Device Token (len=%u)",
             (unsigned)strlen(s_coreiot_token));
  }
}

void cam_wifi_get_ip_bytes(uint8_t out_ip[4]) {
  esp_netif_ip_info_t ip_info = {0};
  esp_netif_t *netif = s_is_ap_mode ? s_ap_netif : s_sta_netif;
  if (netif != NULL && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK) {
    out_ip[0] = esp_ip4_addr1(&ip_info.ip);
    out_ip[1] = esp_ip4_addr2(&ip_info.ip);
    out_ip[2] = esp_ip4_addr3(&ip_info.ip);
    out_ip[3] = esp_ip4_addr4(&ip_info.ip);
  } else if (!s_is_ap_mode && s_sta_connected) {
    out_ip[0] = esp_ip4_addr1(&s_sta_ip);
    out_ip[1] = esp_ip4_addr2(&s_sta_ip);
    out_ip[2] = esp_ip4_addr3(&s_sta_ip);
    out_ip[3] = esp_ip4_addr4(&s_sta_ip);
  } else {
    memset(out_ip, 0, 4);
  }
}

void cam_wifi_get_ip_str(char *buf, size_t buf_len) {
  uint8_t ip[4] = {0};
  cam_wifi_get_ip_bytes(ip);
  snprintf(buf, buf_len, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
    (void)arg;
    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_START) {
            if (!s_is_ap_mode && s_wifi_ssid[0] != '\0') {
                esp_wifi_connect();
            }
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            s_sta_connected = false;
            if (!s_is_ap_mode) {
                s_sta_retry_cnt = s_sta_retry_cnt + 1;
                if (s_sta_retry_cnt <= 3) {
                    if (!s_connecting) {
                        s_connecting       = true;
                        s_connect_start_ms = wifi_millis_now();
                    }
                    esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);
                    esp_wifi_connect();
                } else {
                    // Không có Wi-Fi sau 3 lần thử -> dừng scan, khóa cứng kênh 1 cho ESP-NOW offline
                    s_connecting          = false;
                    s_pending_ap_fallback = true;
                    ESP_LOGW(TAG, "No Wi-Fi after 3 tries -> switching to Offline AP + ESP-NOW CH=%d",
                             ESPNOW_FALLBACK_CHANNEL);
                }
            }
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        s_sta_ip              = event->ip_info.ip;
        s_sta_connected       = true;
        s_connecting          = false;
        s_is_ap_mode          = false;
        s_pending_ap_fallback = false;
        s_sta_retry_cnt       = 0;
        s_need_espnow_reinit  = true;

    char ip_str[16] = {0};
    cam_wifi_get_ip_str(ip_str, sizeof(ip_str));
    ESP_LOGI(TAG, "Connected! Camera URL: http://%s/capture", ip_str);
  }
}

void cam_wifi_init_stack(void) {
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  s_sta_netif = esp_netif_create_default_wifi_sta();
  s_ap_netif = esp_netif_create_default_wifi_ap();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

  ESP_ERROR_CHECK(esp_event_handler_instance_register(
      WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
  ESP_ERROR_CHECK(esp_event_handler_instance_register(
      IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

  uint8_t mac[6] = {0};
  if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
    snprintf(s_mac_str, sizeof(s_mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  }
}

void cam_wifi_start_ap(void) {
  s_is_ap_mode = true;
  s_connecting = false;
  s_sta_connected = false;
  s_last_reconnect_ms = wifi_millis_now();

  esp_wifi_disconnect();
  esp_wifi_stop();

    wifi_config_t ap_cfg = {0};
    strncpy((char *)ap_cfg.ap.ssid, CAM_AP_SSID, sizeof(ap_cfg.ap.ssid) - 1);
    ap_cfg.ap.ssid_len       = (uint8_t)strlen(CAM_AP_SSID);
    ap_cfg.ap.channel        = ESPNOW_FALLBACK_CHANNEL;
    ap_cfg.ap.max_connection = 4;
    if (strlen(CAM_AP_PASS) >= 8) {
        strncpy((char *)ap_cfg.ap.password, CAM_AP_PASS, sizeof(ap_cfg.ap.password) - 1);
        ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    }

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
  ESP_ERROR_CHECK(esp_wifi_start());
  esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);

    char ip_str[16] = {0};
    cam_wifi_get_ip_str(ip_str, sizeof(ip_str));
    ESP_LOGI(TAG, "AP Mode started: SSID=%s | IP=%s | ESP-NOW locked CH=%d",
             CAM_AP_SSID, ip_str, ESPNOW_FALLBACK_CHANNEL);
    cam_espnow_init();
}

void cam_wifi_start_sta(void) {
    s_is_ap_mode             = false;
    s_sta_connected          = false;
    s_connecting             = true;
    s_pending_ap_fallback    = false;
    s_auto_reconnect_enabled = true;
    s_sta_retry_cnt          = 0;
    s_connect_start_ms       = wifi_millis_now();

  esp_wifi_stop();

  wifi_config_t sta_cfg = {0};
  strncpy((char *)sta_cfg.sta.ssid, s_wifi_ssid, sizeof(sta_cfg.sta.ssid) - 1);
  strncpy((char *)sta_cfg.sta.password, s_wifi_pass,
          sizeof(sta_cfg.sta.password) - 1);
  sta_cfg.sta.threshold.authmode =
      (s_wifi_pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
  sta_cfg.sta.pmf_cfg.capable = true;
  sta_cfg.sta.pmf_cfg.required = false;

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
  ESP_ERROR_CHECK(esp_wifi_start());
  esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);
    cam_espnow_init();

    ESP_LOGI(TAG, "Connecting to STA SSID: %s (fallback ESP-NOW CH=%d)...",
             s_wifi_ssid, ESPNOW_FALLBACK_CHANNEL);
}

void cam_wifi_schedule_sta_switch(void) {
  s_pending_sta_switch = true;
  s_pending_sta_ms = wifi_millis_now();
}

void cam_wifi_poll_loop_step(void) {
  if (gpio_get_level(CAM_BOOT_PIN) == 0) {
    vTaskDelay(pdMS_TO_TICKS(100));
    if (gpio_get_level(CAM_BOOT_PIN) == 0 && !s_is_ap_mode) {
      ESP_LOGI(TAG, "[BOOT] Returning to AP Mode (192.168.4.1), auto-reconnect paused...");
      s_auto_reconnect_enabled = false;
      cam_wifi_start_ap();
    }
  }

  if (s_pending_sta_switch && (wifi_millis_now() - s_pending_sta_ms >= 350)) {
    s_pending_sta_switch = false;
    cam_wifi_start_sta();
  }

    if (s_pending_ap_fallback) {
        s_pending_ap_fallback = false;
        cam_wifi_start_ap();
    }

  if (s_need_espnow_reinit) {
    s_need_espnow_reinit = false;
    cam_espnow_init();
  }

  if (s_connecting && !s_sta_connected && !s_is_ap_mode) {
    if (wifi_millis_now() - s_connect_start_ms > CAM_WIFI_TIMEOUT_MS) {
      ESP_LOGW(TAG, "STA connection timeout -> Falling back to AP Mode.");
      cam_wifi_start_ap();
    }
  }

  if (s_is_ap_mode && s_auto_reconnect_enabled && !s_pending_sta_switch &&
      s_wifi_ssid[0] != '\0') {
    uint32_t now_ms = wifi_millis_now();
    if ((uint32_t)(now_ms - s_last_reconnect_ms) >= CAM_WIFI_RECONNECT_INTERVAL_MS) {
      s_last_reconnect_ms = now_ms;

      wifi_sta_list_t sta_list = {0};
      if (esp_wifi_ap_get_sta_list(&sta_list) == ESP_OK && sta_list.num > 0) {
        ESP_LOGI(TAG, "[Auto-Reconnect] Skipped (%d client(s) connected to AP)",
                 sta_list.num);
      } else {
        wifi_scan_config_t scan_cfg = {0};
        scan_cfg.ssid = (uint8_t *)s_wifi_ssid;
        scan_cfg.show_hidden = true;
        scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
        scan_cfg.scan_time.active.min = 30;
        scan_cfg.scan_time.active.max = 80;

        esp_err_t scan_err = esp_wifi_scan_start(&scan_cfg, true);
        if (scan_err == ESP_OK) {
          uint16_t ap_num = 1;
          wifi_ap_record_t ap_rec = {0};
          if (esp_wifi_scan_get_ap_records(&ap_num, &ap_rec) == ESP_OK &&
              ap_num > 0 &&
              strcmp((const char *)ap_rec.ssid, s_wifi_ssid) == 0) {
            ESP_LOGI(TAG,
                     "[Auto-Reconnect] Found SSID '%s' (CH=%u, RSSI=%d) -> switching to STA...",
                     s_wifi_ssid, (unsigned)ap_rec.primary, (int)ap_rec.rssi);
            cam_wifi_start_sta();
          } else {
            esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);
          }
        } else {
          ESP_LOGW(TAG, "[Auto-Reconnect] Scan failed: %s",
                   esp_err_to_name(scan_err));
        }
      }
    }
  }
}

const char *cam_wifi_get_ssid(void) { return s_wifi_ssid; }
const char *cam_wifi_get_coreiot_token(void) { return s_coreiot_token; }
const char *cam_wifi_get_mac_str(void) { return s_mac_str; }
bool cam_wifi_is_ap_mode(void) { return s_is_ap_mode; }
bool cam_wifi_is_sta_connected(void) { return s_sta_connected; }

int cam_wifi_get_rssi(void) {
  if (!s_is_ap_mode && s_sta_connected) {
    wifi_ap_record_t ap_info = {0};
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
      return ap_info.rssi;
    }
  }
  return 0;
}
