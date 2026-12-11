#ifndef CAM_TINYML_H
#define CAM_TINYML_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t  food_id;
    char     food_key[24];   // Mã gửi sang YoloUNO: "com_trang", "uc_ga", "trung", "chuoi", "tao", "none"
    char     food_name[32];  // Tên hiển thị: "Com trang", "Uc ga", "Trung", "Chuoi", "Tao", "Khong co mon"
    float    confidence;     // 0.0 .. 1.0
    bool     valid;
    uint32_t inference_us;
} FoodTinyMlResult;

bool cam_tinyml_init(void);
bool cam_tinyml_classify_jpeg(const uint8_t *jpeg_buf, size_t jpeg_len, FoodTinyMlResult *out_res);
void cam_tinyml_get_last_result(FoodTinyMlResult *out_res);
void cam_tinyml_reset(void);

#endif // CAM_TINYML_H
