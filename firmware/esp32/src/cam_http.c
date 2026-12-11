#include "cam_http.h"
#include "cam_camera.h"
#include "cam_config.h"
#include "cam_coreiot.h"
#include "cam_espnow.h"
#include "cam_tinyml.h"
#include "cam_wifi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "lwip/sockets.h"

static const char *TAG = "CAM_HTTP";

static httpd_handle_t s_httpd        = NULL;
static httpd_handle_t s_stream_httpd = NULL;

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
            int hi = hex_val(src[si + 1]);
            int lo = hex_val(src[si + 2]);
            if (hi >= 0 && lo >= 0) {
                dst[di++] = (char)((hi << 4) | lo);
                si += 2;
                continue;
            }
        } else if (src[si] == '+') {
            dst[di++] = ' ';
            continue;
        }
        dst[di++] = src[si];
    }
    dst[di] = '\0';
}

static void html_escape(const char *src, char *dst, size_t dst_size) {
    if (dst_size == 0) return;
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0'; ++si) {
        const char *rep = NULL;
        switch (src[si]) {
            case '&':  rep = "&amp;";  break;
            case '<':  rep = "&lt;";   break;
            case '>':  rep = "&gt;";   break;
            case '"':  rep = "&quot;"; break;
            case '\'': rep = "&#39;";  break;
            default:   break;
        }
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

static esp_err_t handle_capture(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");

    if (!cam_camera_is_ready()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"error\":\"Camera hardware not initialized\"}");
    }

    bool force_live   = false;
    bool preview_only = false;
    char query[128] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[8] = {0};
        if (httpd_query_key_value(query, "live", val, sizeof(val)) == ESP_OK) {
            force_live = (strcmp(val, "1") == 0);
        }
        if (httpd_query_key_value(query, "preview", val, sizeof(val)) == ESP_OK) {
            preview_only = (strcmp(val, "1") == 0);
        }
    }

    const size_t cap = 128 * 1024;
    uint8_t *tmp = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tmp == NULL) tmp = (uint8_t *)malloc(64 * 1024);
    if (tmp == NULL) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"error\":\"Out of memory\"}");
    }

    size_t jpeg_len = 0;
    bool from_snap = false;
    bool ok = cam_camera_get_jpeg_copy(tmp, cap, &jpeg_len, force_live, preview_only, &from_snap);
    if (!ok || jpeg_len == 0) {
        free(tmp);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"error\":\"Camera busy or capture failed\"}");
    }

    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "X-Capture-Source", from_snap ? "espnow-snapshot" : "live-camera");
    esp_err_t res = httpd_resp_send(req, (const char *)tmp, (ssize_t)jpeg_len);
    free(tmp);
    return res;
}

static esp_err_t handle_detect(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_type(req, "application/json");

    if (!cam_camera_is_ready()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "{\"error\":\"Camera not ready\"}");
    }

    const size_t cap = 128 * 1024;
    uint8_t *tmp = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tmp == NULL) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"error\":\"Out of memory\"}");
    }

    size_t jpeg_len = 0;
    bool ok = cam_camera_get_jpeg_copy(tmp, cap, &jpeg_len, true, false, NULL);
    FoodTinyMlResult ml_res = {0};
    bool espnow_sent = false;
    int coreiot_http = 0;
    bool tinyml_active = !cam_wifi_is_sta_connected();

    if (ok && jpeg_len > 0) {
        if (tinyml_active) {
            if (cam_tinyml_classify_jpeg(tmp, jpeg_len, &ml_res)) {
                espnow_sent = cam_espnow_send_food_name(&ml_res);
            }
        } else {
            strncpy(ml_res.food_key, "none", sizeof(ml_res.food_key) - 1);
            strncpy(ml_res.food_name, "Gemini Cloud Mode", sizeof(ml_res.food_name) - 1);
            ml_res.valid = false;
            ml_res.confidence = 0.0f;
        }
    }
    free(tmp);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", ok);
    cJSON_AddBoolToObject(root, "tinyml_active", tinyml_active);
    cJSON_AddStringToObject(root, "food_name", ml_res.food_name[0] ? ml_res.food_name : "Chua nhan dien");
    cJSON_AddNumberToObject(root, "food_id", ml_res.food_id);
    cJSON_AddStringToObject(root, "food_key", ml_res.food_key);
    cJSON_AddNumberToObject(root, "confidence", roundf(ml_res.confidence * 100.0f) / 100.0f);
    cJSON_AddBoolToObject(root, "valid", ml_res.valid);
    cJSON_AddNumberToObject(root, "inference_us", (double)ml_res.inference_us);
    cJSON_AddBoolToObject(root, "espnow_sent", espnow_sent);
    cJSON_AddNumberToObject(root, "coreiot_http", coreiot_http);

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json_str == NULL) {
        return httpd_resp_sendstr(req, "{\"error\":\"JSON failed\"}");
    }
    esp_err_t res = httpd_resp_sendstr(req, json_str);
    free(json_str);
    return res;
}

static esp_err_t handle_status(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_type(req, "application/json");

    char ip_str[16] = {0};
    cam_wifi_get_ip_str(ip_str, sizeof(ip_str));

    char err_str[16] = {0};
    snprintf(err_str, sizeof(err_str), "0x%x", (unsigned)cam_camera_get_last_err());

    bool tinyml_active = !cam_wifi_is_sta_connected();
    FoodTinyMlResult ml_res = {0};
    if (tinyml_active) {
        cam_tinyml_get_last_result(&ml_res);
    } else {
        strncpy(ml_res.food_key, "none", sizeof(ml_res.food_key) - 1);
        strncpy(ml_res.food_name, "Gemini Cloud Mode", sizeof(ml_res.food_name) - 1);
        ml_res.valid = false;
        ml_res.confidence = 0.0f;
        ml_res.inference_us = 0;
    }

    CoreIotUploadStats ci = {0};
    cam_coreiot_get_stats(&ci);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "cam_ok", cam_camera_is_ready());
    cJSON_AddStringToObject(root, "cam_err", err_str);
    cJSON_AddStringToObject(root, "sensor", cam_camera_get_sensor_name());
    cJSON_AddStringToObject(root, "resolution", "640x480");
    cJSON_AddStringToObject(root, "ip", ip_str);
    cJSON_AddStringToObject(root, "mac", cam_wifi_get_mac_str());
    cJSON_AddBoolToObject(root, "ap_mode", cam_wifi_is_ap_mode());
    cJSON_AddNumberToObject(root, "rssi", cam_wifi_get_rssi());
    cJSON_AddNumberToObject(root, "psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddBoolToObject(root, "tinyml_active", tinyml_active);
    cJSON_AddStringToObject(root, "food_name", ml_res.food_name);
    cJSON_AddStringToObject(root, "food_key", ml_res.food_key);
    cJSON_AddNumberToObject(root, "food_confidence", roundf(ml_res.confidence * 100.0f) / 100.0f);
    cJSON_AddBoolToObject(root, "food_valid", ml_res.valid);
    cJSON_AddNumberToObject(root, "tinyml_us", (double)ml_res.inference_us);
    cJSON_AddNumberToObject(root, "espnow_triggers", (double)cam_espnow_get_trigger_count());
    cJSON_AddNumberToObject(root, "espnow_food_tx", (double)cam_espnow_get_food_tx_count());
    cJSON_AddBoolToObject(root, "coreiot_configured", ci.configured);
    cJSON_AddNumberToObject(root, "coreiot_ok", (double)ci.upload_ok);
    cJSON_AddNumberToObject(root, "coreiot_err", (double)ci.upload_err);
    cJSON_AddNumberToObject(root, "coreiot_http", ci.last_http_status);
    cJSON_AddNumberToObject(root, "snapshot_bytes", (double)cam_camera_get_snapshot_len());

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json_str == NULL) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"error\":\"JSON serialize failed\"}");
    }

    esp_err_t res = httpd_resp_sendstr(req, json_str);
    free(json_str);
    return res;
}

static esp_err_t handle_cam_root(httpd_req_t *req) {
    char ip_str[16] = {0};
    cam_wifi_get_ip_str(ip_str, sizeof(ip_str));

    char cam_info[96] = {0};
    if (cam_camera_is_ready()) {
        snprintf(cam_info, sizeof(cam_info), "%s (OK)", cam_camera_get_sensor_name());
    } else {
        snprintf(cam_info, sizeof(cam_info), "%s (ERR 0x%x)",
                 cam_camera_get_sensor_name(), (unsigned)cam_camera_get_last_err());
    }

    bool tinyml_active = !cam_wifi_is_sta_connected();
    FoodTinyMlResult ml_res = {0};
    char ml_pill_txt[96] = {0};
    if (tinyml_active) {
        cam_tinyml_get_last_result(&ml_res);
        snprintf(ml_pill_txt, sizeof(ml_pill_txt), "TinyML Offline: %s (%.0f%%)",
                 ml_res.food_name[0] ? ml_res.food_name : "Chua nhan dien",
                 ml_res.confidence * 100.0f);
    } else {
        snprintf(ml_pill_txt, sizeof(ml_pill_txt), "AI Mode: Gemini Cloud (Wi-Fi)");
    }

    CoreIotUploadStats ci = {0};
    cam_coreiot_get_stats(&ci);

    char escaped_ssid[128] = {0};
    char escaped_tok[128]  = {0};
    html_escape(cam_wifi_get_ssid(), escaped_ssid, sizeof(escaped_ssid));
    html_escape(cam_wifi_get_coreiot_token(), escaped_tok, sizeof(escaped_tok));

    const size_t html_cap = 7680;
    char *html = (char *)malloc(html_cap);
    if (html == NULL) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "Out of memory");
    }

    snprintf(
        html, html_cap,
        "<!DOCTYPE html>"
        "<html lang=\"vi\"><head><meta charset=\"UTF-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>ESP32-S3 SmartScale Camera</title>"
        "<style>"
        "body{background:#121519;color:#eef2f7;font-family:system-ui,sans-serif;max-width:680px;margin:0 auto;padding:16px}"
        ".card{background:#1e2229;border:1px solid #2c323d;border-radius:12px;padding:16px;margin-bottom:14px}"
        "img{width:100%%;border-radius:8px;border:1px solid #333;background:#000;min-height:240px;display:block}"
        ".row{display:flex;gap:8px;margin-top:8px}"
        ".pill{display:inline-block;padding:4px 10px;border-radius:999px;font-size:12px;font-weight:700;background:#16332a;color:#2ecc71;margin-right:6px}"
        ".pill.ci{background:#172b40;color:#7cc4ff}"
        "input,button,.btn-dl{padding:10px;border-radius:8px;border:1px solid #384152;width:100%%;box-sizing:border-box;margin-top:8px;font-size:14px}"
        ".row button{margin-top:0}"
        "input{background:#14171d;color:#fff}"
        "button{background:#2196f3;color:#fff;border:none;font-weight:700;cursor:pointer}"
        "button.sec{background:#2c3442}"
        "button.cap{background:#27ae60}"
        ".btn-dl{display:inline-block;text-align:center;text-decoration:none;background:#34495e;color:#fff;font-weight:700;border:none}"
        ".meta{font-size:13px;color:#9aa5b4;margin:8px 0 0}"
        ".empty{padding:28px 12px;text-align:center;color:#7f8c9d;border:1px dashed #384152;border-radius:8px;margin-top:8px}"
        "</style></head><body>"
        "<div class=\"card\">"
        "<h2 style=\"margin-top:0;color:#7cc4ff\">ESP32-S3 SMARTSCALE CAMERA</h2>"
        "<p>Sensor: <b>%s</b> | IP: <b>%s</b> | MAC: <b>%s</b></p>"
        "<p><span class=\"pill\" id=\"mlPill\">%s</span>"
        "<span class=\"pill ci\" id=\"ciPill\">CoreIOT OK: %u | ESP-NOW TX: %u</span></p>"
        "<img id=\"liveImg\" alt=\"Camera Live 640x480\">"
        "<p id=\"liveStat\" class=\"meta\">Đang kết nối luồng Live...</p>"
        "<div class=\"row\">"
        "<button class=\"cap\" onclick=\"detectAndCapture()\">Chụp ảnh &amp; Kiểm tra AI</button>"
        "<button id=\"btnLive\" class=\"sec\" onclick=\"toggleLive()\">Tạm dừng Live</button>"
        "</div>"
        "</div>"
        "<div class=\"card\">"
        "<h3 style=\"margin-top:0\">Ảnh đã chụp</h3>"
        "<div id=\"snapEmpty\" class=\"empty\">Bấm nút <b>Chụp ảnh &amp; Kiểm tra AI</b> ở trên (khi có Wi-Fi, nhận diện do Gateway Gemini đảm nhiệm; khi mất Wi-Fi chạy TinyML offline + ESP-NOW).</div>"
        "<div id=\"snapWrap\" style=\"display:none\">"
        "<img id=\"snapImg\" alt=\"Snapshot 640x480\">"
        "<p id=\"snapStat\" class=\"meta\"></p>"
        "<a id=\"dlBtn\" class=\"btn-dl\" href=\"#\" download=\"smartscale_cam.jpg\" style=\"margin-top:8px\">Tải ảnh về (.jpg)</a>"
        "</div>"
        "</div>"
        "<div class=\"card\">"
        "<h3 style=\"margin-top:0\">Cấu hình Wi-Fi &amp; CoreIOT Device Token</h3>"
        "<form onsubmit=\"saveConfig(event)\">"
        "<input id=\"ssid\" placeholder=\"Tên Wi-Fi 2.4GHz (SSID)\" value=\"%s\" required>"
        "<input id=\"pass\" type=\"password\" placeholder=\"Mật khẩu Wi-Fi (để trống nếu giữ nguyên)\">"
        "<input id=\"token\" placeholder=\"CoreIOT Access Token của ESP32S3_Cam\" value=\"%s\">"
        "<button type=\"submit\">Lưu cấu hình &amp; Kết nối</button>"
        "</form>"
        "<p id=\"msg\" style=\"color:#2ecc71\"></p>"
        "</div>"
        "<script>"
        "let liveOn=true,useMjpeg=true,liveTimer=null,snapUrl=null;"
        "const liveImg=document.getElementById('liveImg');"
        "const liveStat=document.getElementById('liveStat');"
        "const mjpegUrl=window.location.protocol+'//'+window.location.hostname+':81/stream';"
        "function startLive(){"
        "if(!liveOn)return;"
        "if(useMjpeg){liveStat.innerText='Live MJPEG 640x480 (Port 81)...';liveImg.src=mjpegUrl+'?t='+Date.now();}"
        "else{liveImg.src='/capture?live=1&preview=1&t='+Date.now();}"
        "}"
        "liveImg.onload=function(){"
        "if(useMjpeg){liveStat.innerText='Live Stream 640x480 (MJPEG)';}"
        "else{liveStat.innerText='Live 640x480 ('+new Date().toLocaleTimeString()+')';if(liveOn){clearTimeout(liveTimer);liveTimer=setTimeout(startLive,0);}}"
        "};"
        "liveImg.onerror=function(){"
        "if(!liveOn)return;"
        "if(useMjpeg){useMjpeg=false;clearTimeout(liveTimer);liveTimer=setTimeout(startLive,150);}"
        "else{clearTimeout(liveTimer);liveTimer=setTimeout(startLive,800);}"
        "};"
        "function toggleLive(){"
        "liveOn=!liveOn;"
        "document.getElementById('btnLive').innerText=liveOn?'Tạm dừng Live':'Bật lại Live';"
        "if(liveOn){useMjpeg=true;startLive();}else{clearTimeout(liveTimer);liveImg.removeAttribute('src');liveStat.innerText='Đã tạm dừng Live';}"
        "}"
        "async function detectAndCapture(){"
        "const st=document.getElementById('snapStat');"
        "document.getElementById('snapEmpty').style.display='none';"
        "document.getElementById('snapWrap').style.display='block';"
        "st.innerText='Đang chụp ảnh và kiểm tra trạng thái AI...';"
        "try{"
        "const dr=await fetch('/detect?t='+Date.now());"
        "const d=await dr.json();"
        "document.getElementById('mlPill').innerText=d.tinyml_active?('TinyML Offline: '+d.food_name+' ('+Math.round(d.confidence*100)+'%%)'):'AI Mode: Gemini Cloud (Wi-Fi)';"
        "const r=await fetch('/capture?t='+Date.now());"
        "const b=await r.blob();"
        "if(snapUrl)URL.revokeObjectURL(snapUrl);"
        "snapUrl=URL.createObjectURL(b);"
        "document.getElementById('snapImg').src=snapUrl;"
        "const dl=document.getElementById('dlBtn');dl.href=snapUrl;dl.download='cam_'+Date.now()+'.jpg';"
        "st.innerText=d.tinyml_active?('TinyML: '+d.food_name+' ('+Math.round(d.confidence*100)+'%%, '+d.inference_us+' us) | ESP-NOW: '+(d.espnow_sent?'OK':'SKIP')):'Chế độ Wi-Fi: Đã chụp ảnh (TinyML tắt, Gateway Gemini đảm nhiệm nhận diện)';"
        "}catch(err){st.innerText='Lỗi: '+err.message;}"
        "}"
        "function saveConfig(e){"
        "e.preventDefault();"
        "const s=encodeURIComponent(document.getElementById('ssid').value);"
        "const p=encodeURIComponent(document.getElementById('pass').value);"
        "const t=encodeURIComponent(document.getElementById('token').value);"
        "fetch('/connect?ssid='+s+'&pass='+p+'&token='+t).then(r=>r.text()).then(txt=>document.getElementById('msg').innerText=txt);"
        "}"
        "setInterval(()=>{fetch('/status').then(r=>r.json()).then(s=>{"
        "document.getElementById('mlPill').innerText=s.tinyml_active?('TinyML Offline: '+s.food_name+' ('+Math.round(s.food_confidence*100)+'%%)'):'AI Mode: Gemini Cloud (Wi-Fi)';"
        "document.getElementById('ciPill').innerText='CoreIOT OK: '+s.coreiot_ok+' | ESP-NOW TX: '+s.espnow_food_tx;"
        "}).catch(()=>{});},3000);"
        "startLive();"
        "</script></body></html>",
        cam_info, ip_str, cam_wifi_get_mac_str(),
        ml_pill_txt,
        (unsigned)ci.upload_ok, (unsigned)cam_espnow_get_food_tx_count(),
        escaped_ssid, escaped_tok);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    esp_err_t res = httpd_resp_sendstr(req, html);
    free(html);
    return res;
}

static esp_err_t handle_cam_connect(httpd_req_t *req) {
    char query[384] = {0};
    char raw_ssid[96] = {0};
    char raw_pass[160] = {0};
    char raw_tok[160] = {0};

    char new_ssid[33] = {0};
    char new_pass[65] = {0};
    char new_tok[65]  = {0};
    bool has_ssid = false;
    bool has_pass = false;
    bool has_tok  = false;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "ssid", raw_ssid, sizeof(raw_ssid)) == ESP_OK) {
            url_decode(raw_ssid, new_ssid, sizeof(new_ssid));
            has_ssid = (new_ssid[0] != '\0');
        }
        if (httpd_query_key_value(query, "pass", raw_pass, sizeof(raw_pass)) == ESP_OK) {
            url_decode(raw_pass, new_pass, sizeof(new_pass));
            has_pass = (new_pass[0] != '\0');
        }
        if (httpd_query_key_value(query, "token", raw_tok, sizeof(raw_tok)) == ESP_OK) {
            url_decode(raw_tok, new_tok, sizeof(new_tok));
            has_tok = true;
        }
    }

    if (has_tok) {
        cam_wifi_save_coreiot_token(new_tok);
    }

    if (!has_ssid && !has_tok) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_sendstr(req, "Thieu ten Wi-Fi (ssid) hoac CoreIOT token!");
    }

    if (has_ssid) {
        cam_wifi_save_wifi_prefs(new_ssid, has_pass ? new_pass : NULL);
        cam_wifi_schedule_sta_switch();
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "Da luu cau hinh! Dang ket noi Router & CoreIOT...");
    }

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, "Da luu CoreIOT Device Token thanh cong!");
}

#define STREAM_BOUNDARY "123456789000000000000987654321"
static const char *STREAM_CONTENT_TYPE = "multipart/x-mixed-replace;boundary=" STREAM_BOUNDARY;
static const char *STREAM_PART = "--" STREAM_BOUNDARY "\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

static esp_err_t handle_stream(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");

    if (!cam_camera_is_ready()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"error\":\"Camera hardware not initialized\"}");
    }

    esp_err_t res = httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
    if (res != ESP_OK) return res;

    int sockfd = httpd_req_to_sockfd(req);
    if (sockfd >= 0) {
        int nodelay = 1;
        setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    }

    char part_buf[STREAM_HDR_RESERVE];
    while (true) {
        uint8_t *stream_buf = NULL;
        size_t frame_len = 0;
        if (!cam_camera_grab_stream_frame(&stream_buf, &frame_len) || stream_buf == NULL) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        int hlen = snprintf(part_buf, sizeof(part_buf), STREAM_PART, (unsigned)frame_len);
        if (hlen <= 0 || hlen > STREAM_HDR_RESERVE) break;

        char *pkt_start = (char *)(stream_buf + STREAM_HDR_RESERVE - hlen);
        memcpy(pkt_start, part_buf, (size_t)hlen);
        stream_buf[STREAM_HDR_RESERVE + frame_len]     = '\r';
        stream_buf[STREAM_HDR_RESERVE + frame_len + 1] = '\n';

        res = httpd_resp_send_chunk(req, pkt_start, (ssize_t)(hlen + frame_len + 2));
        if (res != ESP_OK) break;

        vTaskDelay(1);
    }

    return res;
}

void cam_http_start_servers(void) {
    if (s_httpd == NULL) {
        httpd_config_t config   = HTTPD_DEFAULT_CONFIG();
        config.server_port      = 80;
        config.stack_size       = 8192;
        config.max_uri_handlers = 8;
        config.lru_purge_enable = true;

        if (httpd_start(&s_httpd, &config) == ESP_OK) {
            const httpd_uri_t uri_root    = { .uri = "/",        .method = HTTP_GET, .handler = handle_cam_root,    .user_ctx = NULL };
            const httpd_uri_t uri_capture = { .uri = "/capture", .method = HTTP_GET, .handler = handle_capture,     .user_ctx = NULL };
            const httpd_uri_t uri_detect  = { .uri = "/detect",  .method = HTTP_GET, .handler = handle_detect,      .user_ctx = NULL };
            const httpd_uri_t uri_status  = { .uri = "/status",  .method = HTTP_GET, .handler = handle_status,      .user_ctx = NULL };
            const httpd_uri_t uri_connect = { .uri = "/connect", .method = HTTP_GET, .handler = handle_cam_connect, .user_ctx = NULL };

            httpd_register_uri_handler(s_httpd, &uri_root);
            httpd_register_uri_handler(s_httpd, &uri_capture);
            httpd_register_uri_handler(s_httpd, &uri_detect);
            httpd_register_uri_handler(s_httpd, &uri_status);
            httpd_register_uri_handler(s_httpd, &uri_connect);
            ESP_LOGI(TAG, "HTTP Server started on port 80 (/, /capture, /detect, /status, /connect)");
        } else {
            ESP_LOGE(TAG, "Failed to start HTTP server on port 80!");
        }
    }

    if (s_stream_httpd == NULL) {
        httpd_config_t stream_cfg    = HTTPD_DEFAULT_CONFIG();
        stream_cfg.server_port       = 81;
        stream_cfg.ctrl_port         = 32769;
        stream_cfg.stack_size        = 6144;
        stream_cfg.max_uri_handlers  = 2;
        stream_cfg.max_open_sockets  = 3;
        stream_cfg.lru_purge_enable  = true;
        stream_cfg.send_wait_timeout = 3;

        if (httpd_start(&s_stream_httpd, &stream_cfg) == ESP_OK) {
            const httpd_uri_t uri_stream = { .uri = "/stream", .method = HTTP_GET, .handler = handle_stream, .user_ctx = NULL };
            httpd_register_uri_handler(s_stream_httpd, &uri_stream);
            ESP_LOGI(TAG, "MJPEG Stream server started on port 81 (/stream)");
        } else {
            ESP_LOGW(TAG, "Failed to start MJPEG stream server on port 81");
        }
    }
}
