#ifndef __CONFIG_H__
#define __CONFIG_H__

// ============================================================================
// CAU HINH WI-FI & ESP-NOW CHO NODE YOLOUNO
// Dat cung SSID/PASS voi firmware/esp32/include/cam_config.h de ca 2 node
// tu dong nam tren cung kenh Wi-Fi Router khi chay song song Wi-Fi + ESP-NOW.
// ============================================================================
#define DEFAULT_WIFI_SSID        "Trung Hieu"
#define DEFAULT_WIFI_PASSWORD    "abcdabcd"

// Kenh Wi-Fi mac dinh khi chua ket noi duoc Router (khop AP channel 1 cua ESP32-CAM)
#define ESPNOW_FALLBACK_CHANNEL  1

// Chu ky thu ket noi lai Wi-Fi khi mat mang (ms) - can bang giua reconnect nhanh & ESP-NOW
#define WIFI_RETRY_INTERVAL_MS   10000

// Khoi luong toi thieu (g) de tinh toan dinh duong
#define NUTRITION_MIN_WEIGHT_G   1.0f

// ============================================================================
// WEB SERVER NOI BO (chi chay khi da ket noi Wi-Fi Router)
// Mo http://<IP cua YoloUNO>/ tren dien thoai/laptop cung mang
// ============================================================================
#define WEB_SERVER_PORT          80
#define WEB_POLL_INTERVAL_MS     1000   // Trang web hoi /sensors moi 1 s

// ============================================================================
// LAPTOP IOT GATEWAY (trung gian day du lieu len CoreIOT & dong bo RPC)
// Gateway tu dong cap nhat IP moi qua GET /set_gateway?ip=...&port=...
// va luu vao NVS de khong phai sua code khi doi IP Laptop.
// ============================================================================
#define DEFAULT_GATEWAY_IP       "172.20.10.10"
#define DEFAULT_GATEWAY_PORT     5000
#define GATEWAY_PUSH_INTERVAL_MS 1500   // Gui du lieu sang Gateway moi 1.5 s
#define GATEWAY_HTTP_TIMEOUT_MS  1500   // Timeout moi lan POST sang Gateway

#endif // __CONFIG_H__
