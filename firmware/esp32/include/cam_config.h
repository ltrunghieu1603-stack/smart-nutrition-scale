#ifndef CAM_CONFIG_H
#define CAM_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

// ============================================================================
// 1. SƠ ĐỒ CHÂN DVP CAMERA CHUẨN KIT ESP32-S3 WROOM N16R8 CAM (OV3660/OV5640)
// ============================================================================
#define CAM_PIN_PWDN -1
#define CAM_PIN_RESET -1
#define CAM_PIN_XCLK 15
#define CAM_PIN_SIOD 4
#define CAM_PIN_SIOC 5

#define CAM_PIN_Y9 16
#define CAM_PIN_Y8 17
#define CAM_PIN_Y7 18
#define CAM_PIN_Y6 12
#define CAM_PIN_Y5 10
#define CAM_PIN_Y4 8
#define CAM_PIN_Y3 9
#define CAM_PIN_Y2 11

#define CAM_PIN_VSYNC 6
#define CAM_PIN_HREF 7
#define CAM_PIN_PCLK 13

#define CAM_BOOT_PIN                                                           \
  0 // Nút BOOT reset về chế độ AP cấu hình Wi-Fi (192.168.4.1)

// ============================================================================
// 2. CẤU HÌNH WI-FI MẶC ĐỊNH & ACCESS POINT CẤU HÌNH NHANH
// ============================================================================
#define DEFAULT_WIFI_SSID "Anonymous"
#define DEFAULT_WIFI_PASSWORD "12345678"

#define CAM_AP_SSID "SmartScale-Cam"
#define CAM_AP_PASS "12345678"
#define CAM_WIFI_TIMEOUT_MS 8000
#define CAM_WIFI_RECONNECT_INTERVAL_MS 10000

// ============================================================================
// 3. CẤU HÌNH COREIOT DIRECT UPLOAD (HTTP TELEMETRY API)
// ============================================================================
// Có thể điền Access Token của thiết bị ESP32S3_Cam tại đây HOẶC nhập trực tiếp
// trên trang web http://<IP_CAM>/ (lưu vĩnh viễn vào NVS Flash).
#define DEFAULT_COREIOT_HOST "app.coreiot.io"
#define DEFAULT_COREIOT_PORT 80
#define DEFAULT_COREIOT_DEVICE_TOKEN ""
#define COREIOT_UPLOAD_INTERVAL_MS 5000

// ============================================================================
// 4. CẤU HÌNH TINYML OFFLINE NHẬN DIỆN 3 MÓN ĂN CƠ BẢN TRÊN ESP32-S3
// ============================================================================
#define TINYML_INFER_INTERVAL_MS 3000
#define TINYML_FOOD_CONF_THRESH 0.65f
#define TINYML_FOOD_CLASS_COUNT 3

// ============================================================================
// 5. CẤU TRÚC GÓI TIN ĐỒNG BỘ ESP-NOW (T06) GIỮA ESP32-S3 CAM & YOLOUNO
// ============================================================================
#define ESPNOW_MAGIC_HEADER 0x53434C33UL // "SCL3" (Trigger / ACK cân)
#define ESPNOW_FOOD_MAGIC 0xAA55 // Khớp 100% với scale_espnow.h của YoloUNO
#define ESPNOW_FALLBACK_CHANNEL                                                \
  1 // Kênh ESP-NOW mặc định khi không kết nối được Wi-Fi
#define ESPNOW_CMD_CAPTURE 1
#define ESPNOW_CMD_PING 2

typedef struct __attribute__((packed)) {
  uint32_t magic;
  uint32_t seq_id;
  uint8_t cmd;
  float delta_weight_g;
  float total_weight_g;
  float anomaly_score;
  uint32_t sent_ms;
} EspNowTriggerPacket;

typedef struct __attribute__((packed)) {
  uint32_t magic;
  uint32_t seq_id;
  uint8_t cam_ok;
  uint32_t frame_bytes;
  uint8_t cam_ip[4];
} EspNowAckPacket;

// Gói tin cố định khớp 100% với scale_espnow.h trên YoloUNO (31 bytes)
typedef struct __attribute__((packed)) {
  uint16_t magic;   // 0xAA55
  uint32_t seq;     // Số thứ tự gói tin
  char food_id[24]; // Mã món ăn: "com_trang", "uc_ga", "trung", "chuoi", "tao",
                    // "none"
  uint8_t confidence; // Độ tin cậy 0 - 100 (%)
} espnow_food_msg_t;

#endif // CAM_CONFIG_H
