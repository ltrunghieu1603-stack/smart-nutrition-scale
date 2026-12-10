#ifndef CAM_COREIOT_H
#define CAM_COREIOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cam_tinyml.h"

typedef struct {
    uint32_t upload_ok;
    uint32_t upload_err;
    int      last_http_status;
    bool     configured;
} CoreIotUploadStats;

bool cam_coreiot_init(void);
int  cam_coreiot_upload_frame(const uint8_t *jpeg_buf, size_t jpeg_len, const FoodTinyMlResult *ml_res);
void cam_coreiot_get_stats(CoreIotUploadStats *out_stats);

#endif // CAM_COREIOT_H
