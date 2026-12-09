#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_camera.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/ip4_addr.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "cJSON.h"

#include "cam_config.h"

// ============================================================================
// NODE 2: ESP32-S3 N16R8 CAM (ESP-IDF) - GON NHE, STREAM MJPEG MUOT
// Endpoints:
//   Port 80: GET /, /capture, /status, /connect?ssid=...&pass=...
//   Port 81: GET /stream (MJPEG zero-copy tu fb->buf)
// ============================================================================

static const char *TAG = "SMARTSCALE_CAM";

#define PART_BOUNDARY "123456789000000000000987654321"
static const char *STREAM_CONTENT_TYPE = "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char *STREAM_BOUNDARY     = "\r\n--" PART_BOUNDARY "\r\n";
static const char *STREAM_PART         = "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

static bool              s_camera_ready       = false;
static char              s_sensor_name[24]    = "UNKNOWN";
static char              s_wifi_ssid[33]      = DEFAULT_WIFI_SSID;
static char              s_wifi_pass[65]      = DEFAULT_WIFI_PASSWORD;
static char              s_mac_str[18]        = "00:00:00:00:00:00";
static esp_netif_t      *s_sta_netif          = NULL;
static esp_netif_t      *s_ap_netif           = NULL;
static esp_ip4_addr_t    s_sta_ip             = {0};
static volatile bool     s_is_ap_mode         = false;
static volatile bool     s_sta_connected      = false;
static volatile bool     s_connecting         = false;
static volatile uint32_t s_connect_start_ms   = 0;
static volatile bool     s_pending_sta_switch = false;
static volatile uint32_t s_pending_sta_ms     = 0;

static inline uint32_t millis_now(void) {
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static size_t valid_jpeg_len(const camera_fb_t *fb) {
    if (fb == NULL || fb->buf == NULL || fb->len < 500) return 0;
    if (fb->buf[0] != 0xFF || fb->buf[1] != 0xD8) return 0;
    size_t scan_min = (fb->len > 32) ? (fb->len - 32) : 2;
    for (size_t i = fb->len; i >= scan_min; --i) {
        if (fb->buf[i - 2] == 0xFF && fb->buf[i - 1] == 0xD9) return i;
        if (i == scan_min) break;
    }
    return 0;
}

static void get_current_ip_str(char *buf, size_t len) {
    esp_netif_ip_info_t info = {0};
    esp_netif_t *netif = s_is_ap_mode ? s_ap_netif : s_sta_netif;
    if (netif != NULL && esp_netif_get_ip_info(netif, &info) == ESP_OK) {
        snprintf(buf, len, IPSTR, IP2STR(&info.ip));
    } else if (!s_is_ap_mode && s_sta_connected) {
        snprintf(buf, len, IPSTR, IP2STR(&s_sta_ip));
    } else {
        snprintf(buf, len, "0.0.0.0");
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(const char *src, char *dst, size_t dst_size) {
    if (dst_size == 0) return;
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0' && di + 1 < dst_size; ++si) {
        if (src[si] == '%' && src[si + 1] != '\0' && src[si + 2] != '\0') {
            int hi = hex_val(src[si + 1]), lo = hex_val(src[si + 2]);
            if (hi >= 0 && lo >= 0) {
                dst[di++] = (char)((hi << 4) | lo);
                si += 2;
                continue;
            }
        }
        dst[di++] = (src[si] == '+') ? ' ' : src[si];
    }
    dst[di] = '\0';
}

static void html_escape(const char *src, char *dst, size_t dst_size) {
    if (dst_size == 0) return;
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0'; ++si) {
        const char *rep = NULL;
        if (src[si] == '&') rep = "&amp;";
        else if (src[si] == '<') rep = "&lt;";
        else if (src[si] == '>') rep = "&gt;";
        else if (src[si] == '"') rep = "&quot;";
        else if (src[si] == '\'') rep = "&#39;";
        if (rep != NULL) {
            size_t rlen = strlen(rep);
            if (di + rlen >= dst_size) break;
            memcpy(dst + di, rep, rlen);
            di += rlen;
        } else {
            if (di + 1 >= dst_size) break;
            dst[di++] = src[si];
        }
    }
    dst[di] = '\0';
}

// ============================================================================
// NVS WI-FI STORAGE ("smartcam")
// ============================================================================
static void init_nvs_storage(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
}

static void load_cam_wifi_prefs(void) {
    nvs_handle_t h;
    if (nvs_open("smartcam", NVS_READONLY, &h) != ESP_OK) return;
    char tmp_ssid[sizeof(s_wifi_ssid)] = {0};
    char tmp_pass[sizeof(s_wifi_pass)] = {0};
    size_t sl = sizeof(tmp_ssid), pl = sizeof(tmp_pass);
    if (nvs_get_str(h, "ssid", tmp_ssid, &sl) == ESP_OK && tmp_ssid[0] != '\0') {
        snprintf(s_wifi_ssid, sizeof(s_wifi_ssid), "%s", tmp_ssid);
        if (nvs_get_str(h, "pass", tmp_pass, &pl) == ESP_OK) {
            snprintf(s_wifi_pass, sizeof(s_wifi_pass), "%s", tmp_pass);
        } else {
            s_wifi_pass[0] = '\0';
        }
        ESP_LOGI(TAG, "[NVS] Loaded Wi-Fi SSID: %s", s_wifi_ssid);
    }
    nvs_close(h);
}

static void save_cam_wifi_prefs(const char *ssid, const char *pass) {
    nvs_handle_t h;
    if (nvs_open("smartcam", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "ssid", ssid);
        nvs_set_str(h, "pass", pass);
        nvs_commit(h);
        nvs_close(h);
    }
}

// ============================================================================
// KHOI TAO CAMERA (CHUAN TESTCAM: VGA 640x480, Q=12, FB_COUNT=2, GRAB_LATEST)
// ============================================================================
static bool init_camera_hardware(void) {
    bool has_psram = (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0);
    camera_config_t config = {
        .pin_pwdn     = CAM_PIN_PWDN,
        .pin_reset    = CAM_PIN_RESET,
        .pin_xclk     = CAM_PIN_XCLK,
        .pin_sccb_sda = CAM_PIN_SIOD,
        .pin_sccb_scl = CAM_PIN_SIOC,
        .pin_d7       = CAM_PIN_Y9,
        .pin_d6       = CAM_PIN_Y8,
        .pin_d5       = CAM_PIN_Y7,
        .pin_d4       = CAM_PIN_Y6,
        .pin_d3       = CAM_PIN_Y5,
        .pin_d2       = CAM_PIN_Y4,
        .pin_d1       = CAM_PIN_Y3,
        .pin_d0       = CAM_PIN_Y2,
        .pin_vsync    = CAM_PIN_VSYNC,
        .pin_href     = CAM_PIN_HREF,
        .pin_pclk     = CAM_PIN_PCLK,
        .xclk_freq_hz = 20000000,
        .ledc_timer   = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_JPEG,
        .frame_size   = FRAMESIZE_VGA,
        .jpeg_quality = 12,
        .fb_count     = has_psram ? 2 : 1,
        .fb_location  = has_psram ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM,
        .grab_mode    = has_psram ? CAMERA_GRAB_LATEST : CAMERA_GRAB_WHEN_EMPTY,
        .sccb_i2c_port = 0,
    };

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "[CAM] Init failed: 0x%x (%s)", (unsigned)err, esp_err_to_name(err));
        return false;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s != NULL) {
        uint16_t pid = s->id.PID;
        if (pid == OV3660_PID) {
            snprintf(s_sensor_name, sizeof(s_sensor_name), "OV3660");
            s->set_vflip(s, 1);
            s->set_brightness(s, 1);
            s->set_saturation(s, -2);
        } else if (pid == OV5640_PID) {
            snprintf(s_sensor_name, sizeof(s_sensor_name), "OV5640");
            s->set_vflip(s, 1);
        } else if (pid == OV2640_PID) {
            snprintf(s_sensor_name, sizeof(s_sensor_name), "OV2640");
        } else {
            snprintf(s_sensor_name, sizeof(s_sensor_name), "PID_0x%04X", pid);
        }
    }

    camera_fb_t *fb = esp_camera_fb_get();
    if (fb != NULL) {
        ESP_LOGI(TAG, "[CAM] %s OK | %dx%d JPEG=%u B | PSRAM free=%u B",
                 s_sensor_name, fb->width, fb->height, (unsigned)fb->len,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        esp_camera_fb_return(fb);
    }
    return true;
}

// ============================================================================
// HTTP HANDLERS: PORT 80 (/, /capture, /status, /connect) & PORT 81 (/stream)
// ============================================================================
static esp_err_t capture_handler(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    if (!s_camera_ready) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Camera not ready");
        return ESP_FAIL;
    }

    camera_fb_t *fb = NULL;
    size_t jlen = 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        fb = esp_camera_fb_get();
        if (fb == NULL) break;
        jlen = valid_jpeg_len(fb);
        if (jlen > 0) break;
        esp_camera_fb_return(fb);
        fb = NULL;
    }
    if (fb == NULL || jlen == 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
    esp_err_t res = httpd_resp_send(req, (const char *)fb->buf, (ssize_t)jlen);
    esp_camera_fb_return(fb);
    return res;
}

static esp_err_t stream_handler(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    if (!s_camera_ready) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Camera not ready");
        return ESP_FAIL;
    }

    esp_err_t res = httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
    if (res != ESP_OK) return res;

    int sockfd = httpd_req_to_sockfd(req);
    if (sockfd >= 0) {
        int nodelay = 1;
        setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    }

    char part_buf[64];
    while (true) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb == NULL) {
            res = ESP_FAIL;
            break;
        }
        size_t jlen = valid_jpeg_len(fb);
        if (jlen == 0) {
            esp_camera_fb_return(fb);
            vTaskDelay(1);
            continue;
        }
        size_t hlen = (size_t)snprintf(part_buf, sizeof(part_buf), STREAM_PART, (unsigned)jlen);
        res = httpd_resp_send_chunk(req, STREAM_BOUNDARY, strlen(STREAM_BOUNDARY));
        if (res == ESP_OK) res = httpd_resp_send_chunk(req, part_buf, (ssize_t)hlen);
        if (res == ESP_OK) res = httpd_resp_send_chunk(req, (const char *)fb->buf, (ssize_t)jlen);
        esp_camera_fb_return(fb);
        if (res != ESP_OK) break;
    }
    return res;
}

static esp_err_t status_handler(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_type(req, "application/json");
    char ip_str[16] = {0};
    get_current_ip_str(ip_str, sizeof(ip_str));

    int rssi = 0;
    if (!s_is_ap_mode && s_sta_connected) {
        wifi_ap_record_t ap = {0};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) rssi = ap.rssi;
    }

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return httpd_resp_send_500(req);
    cJSON_AddBoolToObject(root, "cam_ok", s_camera_ready);
    cJSON_AddStringToObject(root, "sensor", s_sensor_name);
    cJSON_AddStringToObject(root, "resolution", "640x480");
    cJSON_AddStringToObject(root, "framework", "ESP-IDF");
    cJSON_AddStringToObject(root, "ip", ip_str);
    cJSON_AddStringToObject(root, "mac", s_mac_str);
    cJSON_AddBoolToObject(root, "ap_mode", s_is_ap_mode);
    cJSON_AddNumberToObject(root, "rssi", rssi);
    cJSON_AddNumberToObject(root, "psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) return httpd_resp_send_500(req);
    esp_err_t res = httpd_resp_sendstr(req, json);
    free(json);
    return res;
}

static esp_err_t connect_handler(httpd_req_t *req) {
    char query[256] = {0}, raw_s[96] = {0}, raw_p[128] = {0};
    char dec_s[33] = {0}, dec_p[65] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "ssid", raw_s, sizeof(raw_s)) == ESP_OK)
            url_decode(raw_s, dec_s, sizeof(dec_s));
        if (httpd_query_key_value(query, "pass", raw_p, sizeof(raw_p)) == ESP_OK)
            url_decode(raw_p, dec_p, sizeof(dec_p));
    }
    if (dec_s[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing SSID");
        return ESP_OK;
    }
    snprintf(s_wifi_ssid, sizeof(s_wifi_ssid), "%s", dec_s);
    snprintf(s_wifi_pass, sizeof(s_wifi_pass), "%s", dec_p);
    save_cam_wifi_prefs(s_wifi_ssid, s_wifi_pass);
    s_pending_sta_ms     = millis_now();
    s_pending_sta_switch = true;
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, "Da luu Wi-Fi! Dang ket noi Router... Xem IP STA tren Serial Monitor.");
}

static esp_err_t root_handler(httpd_req_t *req) {
    char ip_str[16] = {0}, esc_ssid[128] = {0};
    get_current_ip_str(ip_str, sizeof(ip_str));
    html_escape(s_wifi_ssid, esc_ssid, sizeof(esc_ssid));

    char *html = (char *)malloc(2600);
    if (html == NULL) return httpd_resp_send_500(req);

    int n = snprintf(
        html, 2600,
        "<!DOCTYPE html><html lang='vi'><head><meta charset='UTF-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>ESP32-S3 SmartScale Cam</title>"
        "<style>body{background:#11151c;color:#eef2f7;font-family:system-ui,sans-serif;max-width:660px;margin:0 auto;padding:16px}"
        ".card{background:#1c222d;border:1px solid #2d3748;border-radius:10px;padding:14px;margin-bottom:12px}"
        "img{width:100%%;border-radius:8px;border:1px solid #334155;background:#000;display:block;min-height:220px}"
        ".row{display:flex;gap:8px;margin-top:8px}input,button{padding:9px;border-radius:7px;border:1px solid #334155;width:100%%;box-sizing:border-box;font-size:14px}"
        "input{background:#0f172a;color:#fff;margin-top:8px}button{background:#2563eb;color:#fff;border:none;font-weight:700;cursor:pointer}"
        "button.cap{background:#16a34a}button.sec{background:#475569}.meta{font-size:12px;color:#94a3b8;margin:6px 0 0}</style></head><body>"
        "<div class='card'><h3 style='margin:0 0 6px;color:#60a5fa'>ESP32-S3 SmartScale Camera</h3>"
        "<p class='meta'>Sensor: <b>%s</b> | IP: <b>%s</b> | MAC: <b>%s</b></p>"
        "<img id='cam' style='margin-top:8px' alt='Live 640x480'>"
        "<div class='row'><button onclick='startLive()'>Live Stream (:81)</button>"
        "<button class='cap' onclick='snap()'>Chup 1 anh</button>"
        "<button class='sec' onclick='stopLive()'>Dung Live</button></div></div>"
        "<div class='card'><h4 style='margin:0'>Cau hinh Wi-Fi Router</h4>"
        "<form onsubmit='saveW(event)'><input id='s' placeholder='SSID 2.4GHz' value='%s' required>"
        "<input id='p' type='password' placeholder='Mat khau Wi-Fi'>"
        "<button style='margin-top:8px' type='submit'>Luu &amp; Ket noi STA</button></form>"
        "<p id='m' class='meta' style='color:#4ade80'></p></div>"
        "<script>const c=document.getElementById('cam');"
        "function startLive(){c.src=location.protocol+'//'+location.hostname+':81/stream?t='+Date.now();}"
        "function stopLive(){c.removeAttribute('src');}"
        "function snap(){c.src='/capture?t='+Date.now();}"
        "function saveW(e){e.preventDefault();fetch('/connect?ssid='+encodeURIComponent(s.value)+'&pass='+encodeURIComponent(p.value))"
        ".then(r=>r.text()).then(t=>m.innerText=t);}startLive();</script></body></html>",
        s_sensor_name, ip_str, s_mac_str, esc_ssid);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    esp_err_t res = httpd_resp_send(req, html, (n > 0 && n < 2600) ? n : HTTPD_RESP_USE_STRLEN);
    free(html);
    return res;
}

static void start_http_servers(void) {
    httpd_handle_t web_httpd = NULL, stream_httpd = NULL;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size       = 8192;
    cfg.server_port      = 80;
    cfg.lru_purge_enable = true;

    if (httpd_start(&web_httpd, &cfg) == ESP_OK) {
        const httpd_uri_t uris[] = {
            { .uri = "/",        .method = HTTP_GET, .handler = root_handler },
            { .uri = "/capture", .method = HTTP_GET, .handler = capture_handler },
            { .uri = "/status",  .method = HTTP_GET, .handler = status_handler },
            { .uri = "/connect", .method = HTTP_GET, .handler = connect_handler },
        };
        for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); ++i) {
            httpd_register_uri_handler(web_httpd, &uris[i]);
        }
    }

    cfg.server_port = 81;
    cfg.ctrl_port  += 1;
    cfg.max_open_sockets = 4;
    if (httpd_start(&stream_httpd, &cfg) == ESP_OK) {
        const httpd_uri_t stream_uri = { .uri = "/stream", .method = HTTP_GET, .handler = stream_handler };
        httpd_register_uri_handler(stream_httpd, &stream_uri);
    }
    ESP_LOGI(TAG, "[HTTP] Ready: Port 80 (/, /capture, /status) & Port 81 (/stream)");
}

// ============================================================================
// WI-FI STA / AP & MAIN LOOP
// ============================================================================
static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            if (!s_is_ap_mode && s_wifi_ssid[0] != '\0') esp_wifi_connect();
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_sta_connected = false;
            if (!s_is_ap_mode) {
                if (!s_connecting) {
                    s_connecting       = true;
                    s_connect_start_ms = millis_now();
                }
                esp_wifi_connect();
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *evt = (ip_event_got_ip_t *)data;
        s_sta_ip        = evt->ip_info.ip;
        s_sta_connected = true;
        s_connecting    = false;
        s_is_ap_mode    = false;
        ESP_LOGI(TAG, "[WIFI] Connected! Stream: http://" IPSTR ":81/stream | Capture: http://" IPSTR "/capture",
                 IP2STR(&s_sta_ip), IP2STR(&s_sta_ip));
    }
}

static void start_cam_ap(void) {
    s_is_ap_mode = true; s_sta_connected = false; s_connecting = false;
    esp_wifi_stop();
    wifi_config_t ap = {0};
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "%s", CAM_AP_SSID);
    ap.ap.ssid_len       = (uint8_t)strlen(CAM_AP_SSID);
    snprintf((char *)ap.ap.password, sizeof(ap.ap.password), "%s", CAM_AP_PASS);
    ap.ap.channel        = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode       = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_LOGI(TAG, "[WIFI] AP Mode: SSID=%s | URL=http://192.168.4.1", CAM_AP_SSID);
}

static void start_cam_sta(void) {
    s_is_ap_mode = false; s_sta_connected = false; s_connecting = true;
    s_connect_start_ms = millis_now();
    esp_wifi_stop();
    wifi_config_t sta = {0};
    size_t slen = strnlen(s_wifi_ssid, sizeof(sta.sta.ssid) - 1);
    size_t plen = strnlen(s_wifi_pass, sizeof(sta.sta.password) - 1);
    memcpy(sta.sta.ssid, s_wifi_ssid, slen);
    memcpy(sta.sta.password, s_wifi_pass, plen);
    sta.sta.threshold.authmode = (s_wifi_pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    sta.sta.pmf_cfg.capable    = true;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_LOGI(TAG, "[WIFI] Connecting STA SSID: %s ...", s_wifi_ssid);
}

void app_main(void) {
    vTaskDelay(pdMS_TO_TICKS(200));
    init_nvs_storage();

    gpio_config_t boot_cfg = {
        .pin_bit_mask = (1ULL << CAM_BOOT_PIN),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&boot_cfg);

    s_camera_ready = init_camera_hardware();
    load_cam_wifi_prefs();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif  = esp_netif_create_default_wifi_ap();
    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        snprintf(s_mac_str, sizeof(s_mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }

    if (s_wifi_ssid[0] != '\0') start_cam_sta();
    else start_cam_ap();

    start_http_servers();

    while (1) {
        if (gpio_get_level(CAM_BOOT_PIN) == 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            if (gpio_get_level(CAM_BOOT_PIN) == 0 && !s_is_ap_mode) start_cam_ap();
        }
        if (s_pending_sta_switch && (millis_now() - s_pending_sta_ms >= 350)) {
            s_pending_sta_switch = false;
            start_cam_sta();
        }
        if (s_connecting && !s_sta_connected && !s_is_ap_mode) {
            if (millis_now() - s_connect_start_ms > CAM_WIFI_TIMEOUT_MS) {
                ESP_LOGW(TAG, "[WIFI] STA timeout -> AP Mode.");
                start_cam_ap();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}
