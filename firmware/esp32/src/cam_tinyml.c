#include "cam_tinyml.h"
#include "cam_config.h"
#include "food_tinyml_model.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "img_converters.h"

static const char *TAG = "CAM_TINYML";

#define ML_DEC_W 80
#define ML_DEC_H 60
#define ML_RGB565_BYTES (ML_DEC_W * ML_DEC_H * 2)

static uint8_t *s_rgb565_buf = NULL;
static SemaphoreHandle_t s_ml_mutex = NULL;
static FoodTinyMlResult s_last_res = {
    .food_id = FOOD_CLASS_BACKGROUND,
    .food_key = "none",
    .food_name = "Chua dat mon",
    .confidence = 0.0f,
    .valid = false,
    .inference_us = 0,
};

bool cam_tinyml_init(void) {
  if (s_ml_mutex == NULL) {
    s_ml_mutex = xSemaphoreCreateMutex();
  }
  if (s_rgb565_buf == NULL) {
    s_rgb565_buf = (uint8_t *)heap_caps_malloc(
        ML_RGB565_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_rgb565_buf == NULL) {
      s_rgb565_buf = (uint8_t *)malloc(ML_RGB565_BYTES);
    }
    if (s_rgb565_buf == NULL) {
      ESP_LOGE(TAG, "Failed to allocate %u B decode buffer",
               (unsigned)ML_RGB565_BYTES);
      return false;
    }
  }
  ESP_LOGI(TAG, "TinyML 3-Food (Trung/Chuoi/Tao) ready (11->20->12->4 MLP, 100%% offline)");
  return true;
}

static inline void rgb565_to_f32(const uint8_t *rgb565, int x, int y,
                                 float *r, float *g, float *b) {
  size_t idx = (size_t)(y * ML_DEC_W + x) * 2;
  // esp_jpeg_decode() với swap_color_bytes=0 xuất RGB565 Little-Endian (LOBYTE trước, HIBYTE sau)
  uint16_t px = ((uint16_t)rgb565[idx + 1] << 8) | (uint16_t)rgb565[idx];
  *r = (float)((px >> 11) & 0x1F) / 31.0f;
  *g = (float)((px >> 5) & 0x3F) / 63.0f;
  *b = (float)(px & 0x1F) / 31.0f;
}

static inline float clamp01(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

// Khớp 100% với extract_features_from_frame() trong ai_training/train_food_cam_tinyml.py
// Dùng sắc độ chuẩn hóa r/(r+g+b) (chống tối góc/thay đổi ánh sáng OV3660) + tỷ lệ khung PCA bất biến góc xoay
static void extract_3food_whitebg_features(const uint8_t *rgb565,
                                           float out_f[FOOD_ML_INPUT_DIM]) {
  // 1. Đo sắc độ nền giấy trắng chuẩn từ dải viền trên & dưới (y trong [4..9] và [50..55])
  float bg_rn = 0.0f, bg_gn = 0.0f, bg_bn = 0.0f, bg_v = 0.0f;
  int bg_cnt = 0;

  for (int band = 0; band < 2; ++band) {
    int y_start = (band == 0) ? 4 : 50;
    int y_end   = (band == 0) ? 10 : 56;
    for (int y = y_start; y < y_end; ++y) {
      for (int x = 6; x < 74; ++x) {
        float r, g, b;
        rgb565_to_f32(rgb565, x, y, &r, &g, &b);
        float v = (r + g + b) * (1.0f / 3.0f);
        if (v < 0.30f) continue;
        float s = r + g + b + 1e-5f;
        float rn = r / s, gn = g / s, bn = b / s;
        float cmax = fmaxf(rn, fmaxf(gn, bn));
        float cmin = fminf(rn, fminf(gn, bn));
        if (cmax - cmin < 0.065f) {
          bg_rn += rn;
          bg_gn += gn;
          bg_bn += bn;
          bg_v  += v;
          bg_cnt++;
        }
      }
    }
  }

  if (bg_cnt < 10) {
    bg_rn = bg_gn = bg_bn = 1.0f / 3.0f;
    bg_v = 0.68f;
  } else {
    float inv_bg = 1.0f / (float)bg_cnt;
    bg_rn *= inv_bg;
    bg_gn *= inv_bg;
    bg_bn *= inv_bg;
    bg_v  *= inv_bg;
  }

  // 2. Quét vùng trung tâm [6..74) x [6..54)
  float fg_dr = 0.0f, fg_dg = 0.0f, fg_db = 0.0f, fg_cdist = 0.0f, fg_v = 0.0f;
  int fg_cnt = 0, total = 0;
  int cnt_egg = 0, cnt_banana = 0, cnt_apple = 0;
  float sx = 0.0f, sy = 0.0f, sxx = 0.0f, syy = 0.0f, sxy = 0.0f;

  for (int y = 6; y < 54; ++y) {
    for (int x = 6; x < 74; ++x) {
      float r, g, b;
      rgb565_to_f32(rgb565, x, y, &r, &g, &b);
      float v = (r + g + b) * (1.0f / 3.0f);
      float s = r + g + b + 1e-5f;
      float rn = r / s, gn = g / s, bn = b / s;

      float dr = rn - bg_rn;
      float dg = gn - bg_gn;
      float db = bn - bg_bn;
      float cdist = sqrtf(dr * dr + dg * dg + db * db);

      bool is_fg = (cdist > 0.018f) || (v < bg_v - 0.16f);
      if (is_fg) {
        fg_dr    += dr;
        fg_dg    += dg;
        fg_db    += db;
        fg_cdist += cdist;
        fg_v     += v;
        fg_cnt++;

        float fx = (float)x;
        float fy = (float)y;
        sx  += fx;
        sy  += fy;
        sxx += fx * fx;
        syy += fy * fy;
        sxy += fx * fy;

        // Táo xanh: kênh xanh lá nổi hơn đỏ rõ rệt & thiếu xanh dương
        if (dg > dr + 0.008f && db < -0.025f) {
          cnt_apple++;
        }
        // Chuối vàng: đỏ >= xanh lá & thiếu xanh dương mạnh
        else if (dr >= dg - 0.005f && dr > 0.015f && db < -0.045f) {
          cnt_banana++;
        }
        // Trứng vỏ trắng/kem: lệch màu nhẹ ấm/kem so với giấy trắng & sáng
        else if (cdist >= 0.018f && cdist <= 0.068f && db < -0.012f && v > 0.40f) {
          cnt_egg++;
        }
      }
      total++;
    }
  }

  float inv = (total > 0) ? (1.0f / (float)total) : 0.0f;
  float fg_ratio = (float)fg_cnt * inv;

  float mdr = 0.0f, mdg = 0.0f, mdb = 0.0f, mcd = 0.0f, mv = bg_v, aspect = 1.0f;
  if (fg_cnt >= 20) {
    float finv = 1.0f / (float)fg_cnt;
    mdr = fg_dr * finv;
    mdg = fg_dg * finv;
    mdb = fg_db * finv;
    mcd = fg_cdist * finv;
    mv  = fg_v * finv;

    // Tỷ lệ thuôn dài PCA (bất biến góc xoay ngang/dọc/chéo)
    float mx = sx * finv;
    float my = sy * finv;
    float cxx = fmaxf(1.0f, sxx * finv - mx * mx);
    float cyy = fmaxf(1.0f, syy * finv - my * my);
    float cxy = sxy * finv - mx * my;
    float tr = cxx + cyy;
    float diff = cxx - cyy;
    float disc = sqrtf(fmaxf(0.0f, diff * diff + 4.0f * cxy * cxy));
    float lam1 = fmaxf(1.0f, 0.5f * (tr + disc));
    float lam2 = fmaxf(1.0f, 0.5f * (tr - disc));
    aspect = sqrtf(lam1 / lam2);
  }

  out_f[0]  = clamp01(fg_ratio);
  out_f[1]  = clamp01(0.5f + mdr * 5.0f);
  out_f[2]  = clamp01(0.5f + mdg * 5.0f);
  out_f[3]  = clamp01(0.5f + mdb * 5.0f);
  out_f[4]  = clamp01(0.5f + (mdr - mdg) * 10.0f);
  out_f[5]  = clamp01(mcd * 6.0f);
  out_f[6]  = clamp01(mv);
  out_f[7]  = clamp01(((float)cnt_egg * inv) * 2.5f);
  out_f[8]  = clamp01(((float)cnt_banana * inv) * 2.0f);
  out_f[9]  = clamp01(((float)cnt_apple * inv) * 2.0f);
  out_f[10] = clamp01((aspect - 1.0f) / 2.5f);
}

bool cam_tinyml_classify_jpeg(const uint8_t *jpeg_buf, size_t jpeg_len,
                              FoodTinyMlResult *out_res) {
  if (jpeg_buf == NULL || jpeg_len < 100 || s_rgb565_buf == NULL ||
      s_ml_mutex == NULL) {
    return false;
  }

  if (xSemaphoreTake(s_ml_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
    return false;
  }

  int64_t t0 = esp_timer_get_time();
  bool decoded = jpg2rgb565_bounded(jpeg_buf, jpeg_len, s_rgb565_buf,
                                    ML_RGB565_BYTES, JPG_SCALE_8X);

  if (!decoded) {
    xSemaphoreGive(s_ml_mutex);
    ESP_LOGW(TAG, "JPEG 1/8 decode failed (len=%u)", (unsigned)jpeg_len);
    return false;
  }

  float feat[FOOD_ML_INPUT_DIM];
  extract_3food_whitebg_features(s_rgb565_buf, feat);

  // Layer 1: Dense(11 -> 20, ReLU)
  float h1[FOOD_ML_HIDDEN1_DIM];
  for (int j = 0; j < FOOD_ML_HIDDEN1_DIM; ++j) {
    float acc = k_food_b1[j];
    for (int i = 0; i < FOOD_ML_INPUT_DIM; ++i) {
      acc += k_food_w1[j][i] * feat[i];
    }
    h1[j] = (acc > 0.0f) ? acc : 0.0f;
  }

  // Layer 2: Dense(20 -> 12, ReLU)
  float h2[FOOD_ML_HIDDEN2_DIM];
  for (int j = 0; j < FOOD_ML_HIDDEN2_DIM; ++j) {
    float acc = k_food_b2[j];
    for (int i = 0; i < FOOD_ML_HIDDEN1_DIM; ++i) {
      acc += k_food_w2[j][i] * h1[i];
    }
    h2[j] = (acc > 0.0f) ? acc : 0.0f;
  }

  // Layer 3: Dense(12 -> 4, Softmax)
  float logits[FOOD_ML_OUTPUT_DIM];
  float max_logit = -1e9f;
  for (int c = 0; c < FOOD_ML_OUTPUT_DIM; ++c) {
    float acc = k_food_b3[c];
    for (int j = 0; j < FOOD_ML_HIDDEN2_DIM; ++j) {
      acc += k_food_w3[c][j] * h2[j];
    }
    logits[c] = acc;
    if (acc > max_logit) max_logit = acc;
  }

  float probs[FOOD_ML_OUTPUT_DIM];
  float exp_sum = 0.0f;
  for (int c = 0; c < FOOD_ML_OUTPUT_DIM; ++c) {
    probs[c] = expf(logits[c] - max_logit);
    exp_sum += probs[c];
  }

  uint8_t best_cls = FOOD_CLASS_BACKGROUND;
  float best_prob = 0.0f;
  for (int c = 0; c < FOOD_ML_OUTPUT_DIM; ++c) {
    probs[c] /= (exp_sum > 1e-6f ? exp_sum : 1.0f);
    if (probs[c] > best_prob) {
      best_prob = probs[c];
      best_cls = (uint8_t)c;
    }
  }

  uint32_t dt_us = (uint32_t)(esp_timer_get_time() - t0);

  // Cổng lọc bàn trắng trống: phải có vật thể thật (fg_ratio >= 0.08) & độ tin cậy >= 0.65
  bool has_fg = (feat[0] >= 0.08f);
  bool is_valid_food = (best_cls < FOOD_CLASS_BACKGROUND) &&
                       (best_prob >= TINYML_FOOD_CONF_THRESH) &&
                       has_fg;

  FoodTinyMlResult res = {0};
  res.food_id = is_valid_food ? best_cls : FOOD_CLASS_BACKGROUND;
  res.confidence = is_valid_food ? best_prob : probs[FOOD_CLASS_BACKGROUND];
  res.valid = is_valid_food;
  res.inference_us = dt_us;
  strncpy(res.food_key, is_valid_food ? k_food_class_ids[best_cls] : "none",
          sizeof(res.food_key) - 1);
  strncpy(res.food_name,
          is_valid_food ? k_food_class_names[best_cls] : "Chua dat mon",
          sizeof(res.food_name) - 1);

  s_last_res = res;
  if (out_res != NULL) {
    *out_res = res;
  }

  xSemaphoreGive(s_ml_mutex);

  ESP_LOGI(TAG,
           "Result: %s [%s] (conf=%.2f, valid=%d, %u us) | fg=%.2f rg=%.2f cd=%.2f egg=%.2f ban=%.2f app=%.2f asp=%.2f",
           res.food_name, res.food_key, res.confidence, res.valid ? 1 : 0,
           (unsigned)res.inference_us, feat[0], feat[4], feat[5], feat[7],
           feat[8], feat[9], feat[10]);
  return true;
}

void cam_tinyml_get_last_result(FoodTinyMlResult *out_res) {
  if (out_res == NULL) return;
  if (s_ml_mutex != NULL &&
      xSemaphoreTake(s_ml_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    *out_res = s_last_res;
    xSemaphoreGive(s_ml_mutex);
  } else {
    *out_res = s_last_res;
  }
}

void cam_tinyml_reset(void) {
  FoodTinyMlResult empty = {
      .food_id = FOOD_CLASS_BACKGROUND,
      .food_key = "none",
      .food_name = "Chua dat mon",
      .confidence = 0.0f,
      .valid = false,
      .inference_us = 0,
  };
  if (s_ml_mutex != NULL &&
      xSemaphoreTake(s_ml_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    s_last_res = empty;
    xSemaphoreGive(s_ml_mutex);
  } else {
    s_last_res = empty;
  }
}
