#ifndef __SCALE_ESPNOW_H__
#define __SCALE_ESPNOW_H__

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ESPNOW_FOOD_MAGIC 0xAA55

// Goi tin co dinh phai khop 100% voi firmware/esp32/include/cam_espnow.h
typedef struct __attribute__((packed)) {
    uint16_t magic;        // 0xAA55
    uint32_t seq;          // So thu tu goi tin
    char     food_id[24];  // Ten / ma mon an, vd: "uc_ga", "com_trang"
    uint8_t  confidence;   // Do tin cay 0 - 100 (%)
} espnow_food_msg_t;

// Khoi tao NVS + Wi-Fi STA (tu dong dong bo kenh Router) + ESP-NOW Receiver + Task xu ly
esp_err_t scale_espnow_init(void);

bool     scale_espnow_is_ready(void);
uint32_t scale_espnow_get_rx_count(void);

#ifdef __cplusplus
}
#endif

#endif // __SCALE_ESPNOW_H__
