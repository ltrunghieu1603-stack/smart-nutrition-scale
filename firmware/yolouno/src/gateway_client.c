#include "gateway_client.h"
#include "config.h"
#include "global.h"
#include "lcd_i2c.h"
#include "scale_espnow.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "nvs.h"

static const char *TAG = "GW_CLIENT";

static char              s_gw_ip[32]   = DEFAULT_GATEWAY_IP;
static uint16_t          s_gw_port     = DEFAULT_GATEWAY_PORT;
static volatile bool     s_gw_online   = false;
static volatile uint32_t s_push_count  = 0;
static volatile bool     s_force_push  = false;
static portMUX_TYPE      s_gw_mux      = portMUX_INITIALIZER_UNLOCKED;

static void load_gateway_prefs(void)
{
    nvs_handle_t h;
    if (nvs_open("smartscale", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    char tmp_ip[sizeof(s_gw_ip)] = {0};
    size_t len = sizeof(tmp_ip);
    uint16_t tmp_port = DEFAULT_GATEWAY_PORT;

    if (nvs_get_str(h, "gw_ip", tmp_ip, &len) == ESP_OK && tmp_ip[0] != '\0') {
        nvs_get_u16(h, "gw_port", &tmp_port);
        if (tmp_port == 0) tmp_port = DEFAULT_GATEWAY_PORT;

        taskENTER_CRITICAL(&s_gw_mux);
        snprintf(s_gw_ip, sizeof(s_gw_ip), "%s", tmp_ip);
        s_gw_port = tmp_port;
        taskEXIT_CRITICAL(&s_gw_mux);

        ESP_LOGI(TAG, "[NVS] Loaded Gateway: %s:%u", tmp_ip, (unsigned)tmp_port);
    }
    nvs_close(h);
}

static void save_gateway_prefs(const char *ip, uint16_t port)
{
    nvs_handle_t h;
    if (nvs_open("smartscale", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "gw_ip", ip);
        nvs_set_u16(h, "gw_port", port);
        nvs_commit(h);
        nvs_close(h);
    }
}

void gateway_client_set_target(const char *ip, uint16_t port)
{
    if (ip == NULL || ip[0] == '\0') return;
    if (port == 0) port = DEFAULT_GATEWAY_PORT;

    taskENTER_CRITICAL(&s_gw_mux);
    snprintf(s_gw_ip, sizeof(s_gw_ip), "%s", ip);
    s_gw_port = port;
    taskEXIT_CRITICAL(&s_gw_mux);

    save_gateway_prefs(ip, port);
    s_force_push = true;
    ESP_LOGI(TAG, "Cap nhat Gateway -> http://%s:%u/api/scale/event", ip, (unsigned)port);
}

void gateway_client_get_target(char *ip_buf, size_t ip_len, uint16_t *port_out)
{
    taskENTER_CRITICAL(&s_gw_mux);
    if (ip_buf && ip_len > 0) {
        snprintf(ip_buf, ip_len, "%s", s_gw_ip);
    }
    if (port_out) {
        *port_out = s_gw_port;
    }
    taskEXIT_CRITICAL(&s_gw_mux);
}

void gateway_client_trigger_push(void)
{
    s_force_push = true;
}

bool gateway_client_is_online(void)
{
    return s_gw_online;
}

uint32_t gateway_client_get_push_count(void)
{
    return s_push_count;
}

static bool post_to_gateway(const char *event_name)
{
    if (!global_is_wifi_connected()) {
        s_gw_online = false;
        return false;
    }

    char gw_ip[32];
    uint16_t gw_port = DEFAULT_GATEWAY_PORT;
    gateway_client_get_target(gw_ip, sizeof(gw_ip), &gw_port);
    if (gw_ip[0] == '\0') {
        s_gw_online = false;
        return false;
    }

    float weight_g = 0.0f;
    scale_state_t state = SCALE_STATE_INIT;
    bool has_food = false;
    uint8_t conf = 0;
    nutrition_result_t nutri = {0};
    global_get_nutrition_snapshot(&weight_g, &state, &has_food, &conf, &nutri);

    char my_ip[16];
    global_get_ip_str(my_ip, sizeof(my_ip));

    char food_id[24], food_name[24];
    global_json_safe_copy(food_id, sizeof(food_id), has_food ? nutri.food_id : "");
    global_json_safe_copy(food_name, sizeof(food_name), has_food ? nutri.display_name : "");

    int rssi = 0;
    wifi_ap_record_t ap = {0};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        rssi = ap.rssi;
    }

    bool lcd_on = lcd_is_enabled();
    bool stable = (state == SCALE_STATE_READY);

    char payload[512];
    int n = snprintf(payload, sizeof(payload),
        "{"
        "\"event\":\"%s\","
        "\"yolouno_ip\":\"%s\","
        "\"weight_g\":%.2f,"
        "\"stable\":%s,"
        "\"oled_on\":%s,"
        "\"lcd_on\":%s,"
        "\"food_id\":\"%s\","
        "\"food_name\":\"%s\","
        "\"food_conf\":%u,"
        "\"calories\":%.1f,"
        "\"protein\":%.2f,"
        "\"carbs\":%.2f,"
        "\"fat\":%.2f,"
        "\"espnow_rx\":%lu,"
        "\"rssi\":%d"
        "}",
        event_name,
        my_ip,
        weight_g,
        stable ? "true" : "false",
        lcd_on ? "true" : "false",
        lcd_on ? "true" : "false",
        food_id,
        food_name,
        (unsigned)conf,
        nutri.calories,
        nutri.protein,
        nutri.carbs,
        nutri.fat,
        (unsigned long)scale_espnow_get_rx_count(),
        rssi);

    if (n <= 0 || n >= (int)sizeof(payload)) {
        ESP_LOGW(TAG, "Payload qua dai (%d)", n);
        return false;
    }

    char url[96];
    snprintf(url, sizeof(url), "http://%s:%u/api/scale/event", gw_ip, (unsigned)gw_port);

    esp_http_client_config_t cfg = {
        .url        = url,
        .method     = HTTP_METHOD_POST,
        .timeout_ms = GATEWAY_HTTP_TIMEOUT_MS,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        s_gw_online = false;
        return false;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, payload, n);

    esp_err_t err = esp_http_client_perform(client);
    int status_code = (err == ESP_OK) ? esp_http_client_get_status_code(client) : -1;
    esp_http_client_cleanup(client);

    if (err == ESP_OK && status_code >= 200 && status_code < 300) {
        bool was_offline = !s_gw_online;
        s_gw_online = true;
        s_push_count++;
        if (was_offline || (s_push_count % 10) == 1 || strcmp(event_name, "heartbeat") != 0) {
            ESP_LOGI(TAG, "[GW #%lu] POST %s OK (%d) | evt=%s | KL=%.1fg | Mon='%s'",
                     (unsigned long)s_push_count, url, status_code, event_name, weight_g, food_name);
        }
        return true;
    }

    if (s_gw_online) {
        ESP_LOGW(TAG, "[GW] Mat ket noi Gateway %s (err=%s, http=%d)",
                 url, esp_err_to_name(err), status_code);
    }
    s_gw_online = false;
    return false;
}

void gateway_client_task(void *pvParameters)
{
    (void)pvParameters;
    load_gateway_prefs();
    ESP_LOGI(TAG, "Cho Wi-Fi ket noi de gui du lieu qua Laptop Gateway...");

    TickType_t last_push = 0;
    bool was_wifi_connected = false;
    scale_state_t last_state = SCALE_STATE_INIT;

    while (1) {
        if (!global_is_wifi_connected()) {
            s_gw_online = false;
            was_wifi_connected = false;
            // Cho den khi Wi-Fi ket noi/ket noi lai -> thuc day ngay lap tuc
            xEventGroupWaitBits(g_net_events, NET_WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
        }

        // Vua ket noi lai Wi-Fi -> gui ngay lap tuc, khong cho het chu ky
        if (!was_wifi_connected) {
            was_wifi_connected = true;
            s_force_push = true;
            ESP_LOGI(TAG, "[WIFI->GW] Wi-Fi da san sang -> kich hoat gui du lieu ngay!");
        }

        scale_state_t cur_state = SCALE_STATE_INIT;
        global_get_snapshot(NULL, NULL, NULL, &cur_state);

        if (cur_state == SCALE_STATE_TARE_DONE && last_state != SCALE_STATE_TARE_DONE) {
            post_to_gateway("tare_done");
            last_push = xTaskGetTickCount();
            s_force_push = false;
        }
        last_state = cur_state;

        TickType_t now = xTaskGetTickCount();
        if (s_force_push || (now - last_push) >= pdMS_TO_TICKS(GATEWAY_PUSH_INTERVAL_MS)) {
            s_force_push = false;
            last_push = now;
            post_to_gateway("heartbeat");
        }

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
