#include "cam_espnow.h"
#include "cam_camera.h"
#include "cam_config.h"
#include "cam_coreiot.h"
#include "cam_wifi.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "CAM_ESPNOW";
static const uint8_t k_broadcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static SemaphoreHandle_t s_trigger_sem = NULL;
static portMUX_TYPE s_espnow_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_espnow_ready = false;
static uint32_t s_last_seq_id = 0;
static float s_last_delta_weight = 0.0f;
static float s_last_total_weight = 0.0f;
static uint32_t s_trigger_count = 0;
static uint32_t s_food_tx_count = 0;
static uint8_t s_last_sender_mac[6] = {0};

static void on_espnow_recv(const esp_now_recv_info_t *recv_info,
                           const uint8_t *incoming_data, int len) {
  if (recv_info == NULL || incoming_data == NULL)
    return;
  if (len == (int)sizeof(EspNowTriggerPacket)) {
    EspNowTriggerPacket pkt;
    memcpy(&pkt, incoming_data, sizeof(EspNowTriggerPacket));
    if (pkt.magic == ESPNOW_MAGIC_HEADER) {
      taskENTER_CRITICAL_ISR(&s_espnow_mux);
      memcpy(s_last_sender_mac, recv_info->src_addr, 6);
      s_last_seq_id = pkt.seq_id;
      s_last_delta_weight = pkt.delta_weight_g;
      s_last_total_weight = pkt.total_weight_g;
      s_trigger_count++;
      taskEXIT_CRITICAL_ISR(&s_espnow_mux);

      if (s_trigger_sem != NULL) {
        BaseType_t higher_woken = pdFALSE;
        xSemaphoreGiveFromISR(s_trigger_sem, &higher_woken);
        if (higher_woken)
          portYIELD_FROM_ISR();
      }
    }
  }
}

bool cam_espnow_init(void) {
  esp_now_deinit();
  s_espnow_ready = false;

  esp_err_t err = esp_now_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Init failed: 0x%x (%s)", (unsigned)err,
             esp_err_to_name(err));
    return false;
  }

  ESP_ERROR_CHECK(esp_now_register_recv_cb(on_espnow_recv));

  if (!cam_wifi_is_sta_connected()) {
    esp_wifi_set_channel(ESPNOW_FALLBACK_CHANNEL, WIFI_SECOND_CHAN_NONE);
  }

  // Đăng ký peer Broadcast (FF:FF:FF:FF:FF:FF) để gửi chuỗi tên món ăn sang
  // YoloUNO
  esp_now_peer_info_t bcast = {0};
  memcpy(bcast.peer_addr, k_broadcast_mac, 6);
  bcast.channel = cam_wifi_is_sta_connected() ? 0 : ESPNOW_FALLBACK_CHANNEL;
  bcast.ifidx = WIFI_IF_STA;
  bcast.encrypt = false;
  if (!esp_now_is_peer_exist(k_broadcast_mac)) {
    esp_err_t perr = esp_now_add_peer(&bcast);
    if (perr != ESP_OK && perr != ESP_ERR_ESPNOW_EXIST) {
      ESP_LOGW(TAG, "Failed to add broadcast peer: %s", esp_err_to_name(perr));
    }
  }

  s_espnow_ready = true;
  uint8_t ch = 0;
  wifi_second_chan_t ch2 = WIFI_SECOND_CHAN_NONE;
  esp_wifi_get_channel(&ch, &ch2);
  ESP_LOGI(
      TAG,
      "Listening & Broadcast ready on CAM MAC: %s (Wi-Fi CH=%u, msg_size=%u B)",
      cam_wifi_get_mac_str(), (unsigned)ch,
      (unsigned)sizeof(espnow_food_msg_t));
  return true;
}

bool cam_espnow_send_food_name(const FoodTinyMlResult *ml_res) {
  if (!s_espnow_ready || ml_res == NULL) {
    return false;
  }

  uint32_t seq = 0;
  taskENTER_CRITICAL(&s_espnow_mux);
  s_food_tx_count++;
  seq = s_food_tx_count;
  taskEXIT_CRITICAL(&s_espnow_mux);

  espnow_food_msg_t msg = {0};
  msg.magic = ESPNOW_FOOD_MAGIC; // 0xAA55
  msg.seq = seq;
  if (ml_res->valid && ml_res->food_key[0] != '\0') {
    strncpy(msg.food_id, ml_res->food_key, sizeof(msg.food_id) - 1);
    int pct = (int)(ml_res->confidence * 100.0f + 0.5f);
    if (pct < 0)
      pct = 0;
    if (pct > 100)
      pct = 100;
    msg.confidence = (uint8_t)pct;
  } else {
    strncpy(msg.food_id, "none", sizeof(msg.food_id) - 1);
    msg.confidence = 0;
  }

  uint8_t ch = 0;
  wifi_second_chan_t ch2 = WIFI_SECOND_CHAN_NONE;
  esp_wifi_get_channel(&ch, &ch2);

  esp_err_t err =
      esp_now_send(k_broadcast_mac, (const uint8_t *)&msg, sizeof(msg));
  if (err == ESP_OK) {
    ESP_LOGI(TAG,
             "Sent espnow_food_msg_t to YoloUNO -> food_id='%s' (%u%%, seq=%u, "
             "CH=%u, %u B)",
             msg.food_id, (unsigned)msg.confidence, (unsigned)msg.seq,
             (unsigned)ch, (unsigned)sizeof(msg));
    return true;
  }
  ESP_LOGW(TAG, "Failed sending espnow_food_msg_t: %s", esp_err_to_name(err));
  return false;
}

static void espnow_capture_worker_task(void *pvParameters) {
  (void)pvParameters;
  const size_t work_cap = 96 * 1024;
  uint8_t *work_buf = (uint8_t *)heap_caps_malloc(
      work_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (work_buf == NULL) {
    work_buf = (uint8_t *)malloc(64 * 1024);
  }

  while (1) {
    if (xSemaphoreTake(s_trigger_sem, portMAX_DELAY) == pdTRUE) {
      uint8_t sender_mac[6];
      uint32_t seq_id;
      float delta_w;

      taskENTER_CRITICAL(&s_espnow_mux);
      memcpy(sender_mac, s_last_sender_mac, 6);
      seq_id = s_last_seq_id;
      delta_w = s_last_delta_weight;
      taskEXIT_CRITICAL(&s_espnow_mux);

      size_t jpeg_bytes = 0;
      bool got_frame = false;
      if (work_buf != NULL) {
        got_frame = cam_camera_get_jpeg_copy(work_buf, work_cap, &jpeg_bytes,
                                             true, false, NULL);
      } else {
        jpeg_bytes = cam_camera_capture_snapshot();
      }

      if (!esp_now_is_peer_exist(sender_mac)) {
        esp_now_peer_info_t peer = {0};
        memcpy(peer.peer_addr, sender_mac, 6);
        peer.channel = 0;
        peer.ifidx = WIFI_IF_STA;
        peer.encrypt = false;
        esp_now_add_peer(&peer);
      }

      // 1. Gửi ACK chụp ảnh về YoloUNO
      EspNowAckPacket ack = {0};
      ack.magic = ESPNOW_MAGIC_HEADER;
      ack.seq_id = seq_id;
      ack.cam_ok = (cam_camera_is_ready() && jpeg_bytes > 0) ? 1 : 0;
      ack.frame_bytes = (uint32_t)jpeg_bytes;
      cam_wifi_get_ip_bytes(ack.cam_ip);
      esp_now_send(sender_mac, (const uint8_t *)&ack, sizeof(ack));

      ESP_LOGI(TAG,
               "Trigger #%u from %02X:%02X:%02X:%02X:%02X:%02X | dW=+%.1fg | "
               "Captured=%u B",
               (unsigned)seq_id, sender_mac[0], sender_mac[1], sender_mac[2],
               sender_mac[3], sender_mac[4], sender_mac[5], delta_w,
               (unsigned)jpeg_bytes);

      // 2. Chỉ chạy TinyML nhận diện món ăn khi mất Wi-Fi (chế độ offline).
      // Khi đã kết nối Wi-Fi STA -> tắt TinyML để Gateway nhận diện bằng Gemini API.
      if (got_frame && jpeg_bytes > 0 && !cam_wifi_is_sta_connected()) {
        FoodTinyMlResult ml_res = {0};
        if (cam_tinyml_classify_jpeg(work_buf, jpeg_bytes, &ml_res) &&
            ml_res.valid) {
          cam_espnow_send_food_name(&ml_res);
        }
      }
    }
  }
}

void cam_espnow_start_worker(void) {
  if (s_trigger_sem == NULL) {
    s_trigger_sem = xSemaphoreCreateBinary();
  }
  xTaskCreatePinnedToCore(espnow_capture_worker_task, "CamEspNowWorker", 8192,
                          NULL, 5, NULL, 1);
}

uint32_t cam_espnow_get_trigger_count(void) { return s_trigger_count; }
uint32_t cam_espnow_get_food_tx_count(void) { return s_food_tx_count; }
uint32_t cam_espnow_get_last_seq_id(void) { return s_last_seq_id; }
float cam_espnow_get_last_delta_weight(void) { return s_last_delta_weight; }
