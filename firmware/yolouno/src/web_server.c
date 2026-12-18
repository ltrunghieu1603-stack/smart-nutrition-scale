#include "web_server.h"
#include "config.h"
#include "gateway_client.h"
#include "global.h"
#include "lcd_i2c.h"
#include "scale_espnow.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_wifi.h"

static const char *TAG = "WEB_SERVER";

#define STR_(x) #x
#define STR(x)  STR_(x)

static httpd_handle_t s_server = NULL;

static bool json_get_str(const char *json, const char *key, char *out, size_t out_len)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (!p) return false;
    p = strchr(p + strlen(pattern), ':');
    if (!p) return false;
    p++;
    while (*p == ' ') p++;
    if (*p != '"') return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_len) out[i++] = *p++;
    out[i] = '\0';
    return true;
}

static bool json_get_float(const char *json, const char *key, float *out)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (!p) return false;
    p = strchr(p + strlen(pattern), ':');
    if (!p) return false;
    p++;
    while (*p == ' ') p++;
    char *endptr = NULL;
    float val = strtof(p, &endptr);
    if (endptr == p) return false;
    if (out) *out = val;
    return true;
}

static bool json_get_bool(const char *json, const char *key, bool *out)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (!p) return false;
    p = strchr(p + strlen(pattern), ':');
    if (!p) return false;
    p++;
    while (*p == ' ') p++;
    if (strncmp(p, "true", 4) == 0 || *p == '1') {
        if (out) *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0 || *p == '0') {
        if (out) *out = false;
        return true;
    }
    return false;
}

// ============================================================================
// TRANG DASHBOARD NOI BO
// ============================================================================
static const char INDEX_HTML[] =
    "<!DOCTYPE html><html lang='vi'><head><meta charset='UTF-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>YoloUNO Smart Scale</title><style>"
    "body{font-family:system-ui,Segoe UI,sans-serif;background:#f1f5f9;color:#0f172a;max-width:560px;margin:0 auto;padding:14px}"
    ".card{background:#fff;border:1px solid #e2e8f0;border-radius:10px;padding:14px;margin-bottom:12px}"
    "h2{margin:0 0 4px;color:#2563eb}.meta{font-size:12px;color:#64748b}"
    ".big{font-size:44px;font-weight:800;margin:6px 0}.food{font-size:22px;font-weight:700;color:#047857}"
    ".grid{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;text-align:center}"
    ".grid div{background:#f8fafc;border:1px solid #e2e8f0;border-radius:8px;padding:8px}"
    ".grid b{display:block;font-size:18px}.grid span{font-size:11px;color:#64748b}"
    ".row{display:flex;gap:8px}button{flex:1;padding:11px;border:none;border-radius:8px;font-weight:700;color:#fff;cursor:pointer}"
    ".b1{background:#16a34a}.b2{background:#475569}.ok{color:#16a34a}.bad{color:#dc2626}"
    "</style></head><body>"
    "<div class='card'><h2>YoloUNO Smart Scale</h2>"
    "<div class='meta'>IP: <b id='ip'>-</b> | Gateway: <b id='gw'>-</b> (<span id='gip'>-</span>) | ESP-NOW rx: <b id='rx'>0</b></div></div>"
    "<div class='card'><div class='meta'>Khoi luong (<span id='st'>-</span>)</div>"
    "<div class='big'><span id='w'>0.0</span> <span id='u'>g</span></div>"
    "<div class='food' id='fd'>Khong tim thay mon</div><div class='meta' id='cf'></div></div>"
    "<div class='card'><div class='grid'>"
    "<div><b id='kc'>0</b><span>kcal</span></div><div><b id='p'>0</b><span>Protein g</span></div>"
    "<div><b id='c'>0</b><span>Carbs g</span></div><div><b id='f'>0</b><span>Fat g</span></div></div></div>"
    "<div class='card row'><button class='b1' onclick=\"fetch('/tare')\">Tru bi</button>"
    "<button class='b2' id='lb' onclick=\"fetch('/lcd')\">LCD</button></div>"
    "<script>"
    "const $=i=>document.getElementById(i);"
    "function up(){fetch('/sensors').then(r=>r.json()).then(d=>{"
    "$('ip').innerText=d.ip;$('rx').innerText=d.espnow_rx;$('st').innerText=d.state;"
    "$('gw').innerText=d.gateway_online?'Da ket noi':'Mat ket noi';$('gw').className=d.gateway_online?'ok':'bad';"
    "$('gip').innerText=d.gateway_ip+':'+d.gateway_port;"
    "$('u').innerText=d.weight_unit;$('w').innerText=d.weight_unit==='kg'?(d.weight_g/1000).toFixed(3):d.weight_g.toFixed(1);"
    "$('fd').innerText=d.has_food?d.food_name:'Khong tim thay mon';"
    "$('cf').innerText=d.has_food?('Do tin cay: '+d.confidence+'%'+(d.known_food?'':' (chua co trong DB)')):'';"
    "$('kc').innerText=d.calories.toFixed(0);$('p').innerText=d.protein.toFixed(1);"
    "$('c').innerText=d.carbs.toFixed(1);$('f').innerText=d.fat.toFixed(1);"
    "$('lb').innerText=d.lcd_on?'Tat LCD':'Bat LCD';}).catch(()=>{});}"
    "up();setInterval(up," STR(WEB_POLL_INTERVAL_MS) ");"
    "</script></body></html>";

static const char *state_to_str(scale_state_t s)
{
    switch (s) {
        case SCALE_STATE_INIT:      return "Khoi dong";
        case SCALE_STATE_NO_SENSOR: return "Khong thay HX711";
        case SCALE_STATE_TARING:    return "Dang tru bi";
        case SCALE_STATE_TARE_DONE: return "Da tru bi";
        case SCALE_STATE_READY:     return "San sang";
        default:                    return "Loi";
    }
}


static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t sensors_handler(httpd_req_t *req)
{
    float weight_g = 0.0f;
    scale_state_t state = SCALE_STATE_INIT;
    bool has_food = false;
    uint8_t conf = 0;
    nutrition_result_t nutri = {0};
    global_get_nutrition_snapshot(&weight_g, &state, &has_food, &conf, &nutri);

    char ip[16], gw_ip[32];
    uint16_t gw_port = DEFAULT_GATEWAY_PORT;
    global_get_ip_str(ip, sizeof(ip));
    gateway_client_get_target(gw_ip, sizeof(gw_ip), &gw_port);

    char food_id[24], food_name[24];
    global_json_safe_copy(food_id, sizeof(food_id), nutri.food_id);
    global_json_safe_copy(food_name, sizeof(food_name), nutri.display_name);

    char json[640];
    int n = snprintf(json, sizeof(json),
        "{\"weight_g\":%.2f,\"weight_unit\":\"%s\",\"state\":\"%s\",\"has_food\":%s,\"food_id\":\"%s\","
        "\"food_name\":\"%s\",\"confidence\":%u,\"known_food\":%s,"
        "\"calories\":%.1f,\"protein\":%.2f,\"carbs\":%.2f,\"fat\":%.2f,"
        "\"lcd_on\":%s,\"gateway_online\":%s,\"gateway_ip\":\"%s\",\"gateway_port\":%u,"
        "\"gateway_push\":%lu,\"espnow_rx\":%lu,\"ip\":\"%s\",\"yolouno_ip\":\"%s\"}",
        weight_g, global_is_unit_kg() ? "kg" : "g", state_to_str(state),
        has_food ? "true" : "false", food_id,
        food_name, (unsigned)conf, nutri.known_food ? "true" : "false",
        nutri.calories, nutri.protein, nutri.carbs, nutri.fat,
        lcd_is_enabled() ? "true" : "false",
        gateway_client_is_online() ? "true" : "false",
        gw_ip, (unsigned)gw_port,
        (unsigned long)gateway_client_get_push_count(),
        (unsigned long)scale_espnow_get_rx_count(), ip, ip);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, (n > 0 && n < (int)sizeof(json)) ? n : HTTPD_RESP_USE_STRLEN);
}

// Endpoint /status chua "yolouno_ip" de NetworkResyncWorker tren Laptop Gateway tu dong tim thay YoloUNO
static esp_err_t status_handler(httpd_req_t *req)
{
    return sensors_handler(req);
}

static esp_err_t set_gateway_handler(httpd_req_t *req)
{
    char query[128] = {0}, ip[32] = {0}, port_s[8] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "ip", ip, sizeof(ip));
        httpd_query_key_value(query, "port", port_s, sizeof(port_s));
    }
    if (ip[0] == '\0') {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"missing ip\"}");
    }
    uint16_t port = (port_s[0] != '\0') ? (uint16_t)atoi(port_s) : DEFAULT_GATEWAY_PORT;
    gateway_client_set_target(ip, port);

    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"gateway_ip\":\"%s\",\"gateway_port\":%u}", ip, (unsigned)port);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_sendstr(req, resp);
}

static esp_err_t tare_handler(httpd_req_t *req)
{
    g_tare_request = true;
    ESP_LOGI(TAG, "[HTTP] /tare -> yeu cau tru bi");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"tare\":\"requested\"}");
}

static esp_err_t lcd_handler(httpd_req_t *req)
{
    bool next = !lcd_is_enabled();
    char query[64] = {0}, val[8] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "oled_on", val, sizeof(val)) == ESP_OK ||
            httpd_query_key_value(query, "lcd_on", val, sizeof(val)) == ESP_OK ||
            httpd_query_key_value(query, "on", val, sizeof(val)) == ESP_OK) {
            next = (val[0] == '1' || strcmp(val, "true") == 0 || strcmp(val, "on") == 0);
        }
    }
    lcd_set_enabled(next);
    gateway_client_trigger_push();
    ESP_LOGI(TAG, "[HTTP] /lcd|/oled -> %s", next ? "BAT" : "TAT");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_sendstr(req, next ? "{\"ok\":true,\"lcd_on\":true,\"oled_on\":true}"
                                        : "{\"ok\":true,\"lcd_on\":false,\"oled_on\":false}");
}

static esp_err_t unit_handler(httpd_req_t *req)
{
    char query[48] = {0}, unit[8] = {0};
    bool is_kg = global_is_unit_kg();
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "unit", unit, sizeof(unit)) == ESP_OK) {
        is_kg = (strcmp(unit, "kg") == 0 || strcmp(unit, "KG") == 0);
    }
    global_set_unit_kg(is_kg);
    gateway_client_trigger_push();
    ESP_LOGI(TAG, "[HTTP] /unit -> %s", is_kg ? "kg" : "g");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_sendstr(req, is_kg ? "{\"ok\":true,\"weight_unit\":\"kg\"}"
                                         : "{\"ok\":true,\"weight_unit\":\"g\"}");
}

static esp_err_t update_macro_handler(httpd_req_t *req)
{
    char body[384] = {0};
    int total = req->content_len;
    if (total <= 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"empty body\"}");
    }
    if (total >= (int)sizeof(body)) {
        total = (int)sizeof(body) - 1;
    }
    int received = 0;
    while (received < total) {
        int r = httpd_req_recv(req, body + received, total - received);
        if (r <= 0) break;
        received += r;
    }
    body[received] = '\0';

    char name[32] = {0};
    if (!json_get_str(body, "display_name", name, sizeof(name))) {
        json_get_str(body, "food_name", name, sizeof(name));
    }

    float kcal = 0.0f, pro = 0.0f, carbs = 0.0f, fat = 0.0f;
    json_get_float(body, "kcal", &kcal);
    json_get_float(body, "protein", &pro);
    json_get_float(body, "carbs", &carbs);
    json_get_float(body, "fat", &fat);

    bool oled_on = true;
    if (json_get_bool(body, "oled_on", &oled_on)) {
        lcd_set_enabled(oled_on);
    }

    char unit[8] = {0};
    if (json_get_str(body, "weight_unit", unit, sizeof(unit))) {
        global_set_unit_kg(strcmp(unit, "kg") == 0 || strcmp(unit, "KG") == 0);
    }

    if (name[0] != '\0') {
        global_set_gateway_nutrition(name, kcal, pro, carbs, fat);
        ESP_LOGI(TAG, "[HTTP] /update_macro -> Mon='%s' | Calo=%.0f | P=%.1f C=%.1f F=%.1f",
                 name, kcal, pro, carbs, fat);
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static bool start_http_server(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port      = WEB_SERVER_PORT;
    cfg.stack_size       = 6144;
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;

    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "Khong khoi dong duoc HTTP server");
        s_server = NULL;
        return false;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",            .method = HTTP_GET,  .handler = root_handler },
        { .uri = "/sensors",     .method = HTTP_GET,  .handler = sensors_handler },
        { .uri = "/status",      .method = HTTP_GET,  .handler = status_handler },
        { .uri = "/set_gateway", .method = HTTP_GET,  .handler = set_gateway_handler },
        { .uri = "/tare",        .method = HTTP_GET,  .handler = tare_handler },
        { .uri = "/lcd",         .method = HTTP_GET,  .handler = lcd_handler },
        { .uri = "/oled",        .method = HTTP_GET,  .handler = lcd_handler },
        { .uri = "/unit",        .method = HTTP_GET,  .handler = unit_handler },
        { .uri = "/update_macro",.method = HTTP_POST, .handler = update_macro_handler },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(s_server, &uris[i]);
    }
    return true;
}

bool web_server_is_running(void)
{
    return s_server != NULL;
}


void web_server_task(void *pvParameters)
{
    (void)pvParameters;
    ESP_LOGI(TAG, "Cho Wi-Fi ket noi de khoi dong Web Server...");

    while (1) {
        // Bi chan (khong ton CPU) den khi Wi-Fi co IP
        xEventGroupWaitBits(g_net_events, NET_WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

        if (s_server == NULL && start_http_server()) {
            char ip[16];
            global_get_ip_str(ip, sizeof(ip));
            ESP_LOGI(TAG, "[WEB] Dashboard san sang: http://%s/  (Status: http://%s/status)", ip, ip);
        }

        // Server tu chay trong task rieng cua esp_http_server; chi can kiem tra lai dinh ky
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
