#ifndef CAM_CAMERA_H
#define CAM_CAMERA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define STREAM_HDR_RESERVE 128

bool        cam_camera_init(void);
bool        cam_camera_is_ready(void);
const char *cam_camera_get_sensor_name(void);
esp_err_t   cam_camera_get_last_err(void);
size_t      cam_camera_get_snapshot_len(void);
size_t      cam_camera_get_snapshot_cap(void);

// Chụp 1 frame mới nhất vào bộ đệm PSRAM dùng chung (s_snapshot_buf)
size_t cam_camera_capture_snapshot(void);

// Sao chép ảnh JPEG (ưu tiên snapshot < 3.5s nếu !force_live && !preview_only, ngược lại chụp mới)
bool cam_camera_get_jpeg_copy(uint8_t *dst, size_t dst_cap, size_t *out_len,
                              bool force_live, bool preview_only, bool *out_from_snapshot);

// Lấy frame vào s_stream_buf + STREAM_HDR_RESERVE phục vụ MJPEG stream port 81
bool cam_camera_grab_stream_frame(uint8_t **out_stream_buf, size_t *out_len);

#endif // CAM_CAMERA_H
