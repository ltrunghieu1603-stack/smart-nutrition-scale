#ifndef CAM_CONFIG_H
#define CAM_CONFIG_H

#include <stdint.h>
#include <stdbool.h>

// ============================================================================
// 1. SƠ ĐỒ CHÂN DVP CAMERA CHUẨN KIT ESP32-S3 WROOM N16R8 CAM (OV3660/OV5640)
// ============================================================================
#define CAM_PIN_PWDN    -1
#define CAM_PIN_RESET   -1
#define CAM_PIN_XCLK    15
#define CAM_PIN_SIOD    4
#define CAM_PIN_SIOC    5

#define CAM_PIN_Y9      16
#define CAM_PIN_Y8      17
#define CAM_PIN_Y7      18
#define CAM_PIN_Y6      12
#define CAM_PIN_Y5      10
#define CAM_PIN_Y4      8
#define CAM_PIN_Y3      9
#define CAM_PIN_Y2      11

#define CAM_PIN_VSYNC   6
#define CAM_PIN_HREF    7
#define CAM_PIN_PCLK    13

#define CAM_BOOT_PIN    0     // Nút BOOT reset về chế độ AP cấu hình Wi-Fi (192.168.4.1)

// ============================================================================
// 2. CẤU HÌNH WI-FI MẶC ĐỊNH & ACCESS POINT CẤU HÌNH NHANH
// ============================================================================
// Có thể điền trực tiếp Wi-Fi Router dưới đây HOẶC kết nối vào Wi-Fi AP
// "SmartScale-Cam" (mật khẩu 12345678) mở http://192.168.4.1 để nhập Wi-Fi.
#define DEFAULT_WIFI_SSID       "Anonymous"
#define DEFAULT_WIFI_PASSWORD   "12345678"

#define CAM_AP_SSID             "SmartScale-Cam"
#define CAM_AP_PASS             "12345678"
#define CAM_WIFI_TIMEOUT_MS     12000

#endif // CAM_CONFIG_H
