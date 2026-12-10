#ifndef CAM_ESPNOW_H
#define CAM_ESPNOW_H

#include <stdbool.h>
#include <stdint.h>
#include "cam_tinyml.h"

bool     cam_espnow_init(void);
void     cam_espnow_start_worker(void);

// Gửi chuỗi tên món ăn nhận diện bởi TinyML sang YoloUNO qua ESP-NOW (Broadcast)
bool     cam_espnow_send_food_name(const FoodTinyMlResult *ml_res);

uint32_t cam_espnow_get_trigger_count(void);
uint32_t cam_espnow_get_food_tx_count(void);
uint32_t cam_espnow_get_last_seq_id(void);
float    cam_espnow_get_last_delta_weight(void);

#endif // CAM_ESPNOW_H
