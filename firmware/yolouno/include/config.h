#ifndef __CONFIG_H__
#define __CONFIG_H__

// ============================================================================
// CAU HINH WI-FI & ESP-NOW CHO NODE YOLOUNO
// Dat cung SSID/PASS voi firmware/esp32/include/cam_config.h de ca 2 node
// tu dong nam tren cung kenh Wi-Fi Router khi chay song song Wi-Fi + ESP-NOW.
// ============================================================================
#define DEFAULT_WIFI_SSID       "Trung Hieu"
#define DEFAULT_WIFI_PASSWORD   "abcdabcd"

// Kenh Wi-Fi mac dinh khi chua ket noi duoc Router (khop AP channel 1 cua ESP32-CAM)
#define ESPNOW_FALLBACK_CHANNEL 1

// Chu ky thu ket noi lai Wi-Fi khi mat mang (ms) - tranh quet kenh lien tuc lam rot ESP-NOW
#define WIFI_RETRY_INTERVAL_MS  20000

// Khoi luong toi thieu (g) de tinh toan dinh duong
#define NUTRITION_MIN_WEIGHT_G  1.0f

#endif // __CONFIG_H__
