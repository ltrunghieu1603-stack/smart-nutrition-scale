#include "scale_hx711.h"
#include "global.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_rom_sys.h"
#include "esp_log.h"

static const char *TAG = "SCALE_HX711";

static gpio_num_t s_dout = SCALE_PIN_A;
static gpio_num_t s_sck  = SCALE_PIN_B;
static int32_t s_offset  = 0;
static float s_cal_factor = SCALE_CALIBRATION_FACTOR;
static portMUX_TYPE s_hx_mux = portMUX_INITIALIZER_UNLOCKED;

static void scale_init_pins(gpio_num_t dout, gpio_num_t sck)
{
    s_dout = dout;
    s_sck  = sck;

    gpio_reset_pin(s_dout);
    gpio_reset_pin(s_sck);

    gpio_set_direction(s_dout, GPIO_MODE_INPUT);
    gpio_set_pull_mode(s_dout, GPIO_PULLUP_ONLY);

    gpio_set_direction(s_sck, GPIO_MODE_OUTPUT);
    gpio_set_level(s_sck, 0);
}

static bool scale_wait_ready(int timeout_ms)
{
    int elapsed = 0;
    while (gpio_get_level(s_dout) != 0) {
        if (elapsed >= timeout_ms) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        elapsed += 10;
    }
    return true;
}

bool scale_read_raw(int32_t *out_val)
{
    if (!scale_wait_ready(1000)) {
        return false;
    }

    uint32_t raw = 0;
    taskENTER_CRITICAL(&s_hx_mux);
    for (int i = 0; i < 24; i++) {
        gpio_set_level(s_sck, 1);
        esp_rom_delay_us(1);
        raw = (raw << 1) | (uint32_t)gpio_get_level(s_dout);
        gpio_set_level(s_sck, 0);
        esp_rom_delay_us(1);
    }
    gpio_set_level(s_sck, 1);
    esp_rom_delay_us(1);
    gpio_set_level(s_sck, 0);
    esp_rom_delay_us(1);
    taskEXIT_CRITICAL(&s_hx_mux);

    if (raw & 0x800000) {
        raw |= 0xFF000000;
    }
    *out_val = (int32_t)raw;
    return true;
}

bool scale_read_avg(int samples, int32_t *avg_val)
{
    int64_t sum = 0;
    int ok_cnt = 0;
    for (int i = 0; i < samples; i++) {
        int32_t v = 0;
        if (scale_read_raw(&v)) {
            sum += v;
            ok_cnt++;
        }
    }
    if (ok_cnt == 0) {
        return false;
    }
    *avg_val = (int32_t)(sum / ok_cnt);
    return true;
}

static bool scale_probe_pair(gpio_num_t dout, gpio_num_t sck)
{
    scale_init_pins(dout, sck);
    gpio_set_level(s_sck, 1);
    esp_rom_delay_us(80);
    gpio_set_level(s_sck, 0);

    int32_t v = 0;
    if (!scale_read_raw(&v)) {
        return false;
    }
    esp_rom_delay_us(5);
    int dt_after = gpio_get_level(s_dout);
    if (dt_after == 1 && v != 0 && v != -1) {
        ESP_LOGI(TAG, "Phat hien HX711 tai DT=GPIO%d, SCK=GPIO%d (Raw=%ld)", dout, sck, (long)v);
        return true;
    }
    return false;
}

bool scale_auto_detect(gpio_num_t pin_a, gpio_num_t pin_b)
{
    if (scale_probe_pair(pin_a, pin_b)) return true;
    if (scale_probe_pair(pin_b, pin_a)) return true;
    return false;
}

bool scale_tare(int samples)
{
    int32_t new_offset = 0;
    if (!scale_read_avg(samples, &new_offset)) {
        return false;
    }
    s_offset = new_offset;
    ESP_LOGI(TAG, "Tru bi thanh cong! Offset = %ld", (long)s_offset);
    return true;
}

void scale_set_calibration(float factor)
{
    if (factor != 0.0f) {
        s_cal_factor = factor;
    }
}

float scale_get_calibration(void)
{
    return s_cal_factor;
}

void scale_task(void *pvParameters)
{
    global_set_state(SCALE_STATE_INIT);

    while (!scale_auto_detect(SCALE_PIN_A, SCALE_PIN_B)) {
        ESP_LOGE(TAG, "Khong tim thay HX711! Kiem tra day tai D4 - D3.");
        global_set_state(SCALE_STATE_NO_SENSOR);
        vTaskDelay(pdMS_TO_TICKS(2000));
    }

    // 2) Tru bi ban dau
    global_set_state(SCALE_STATE_TARING);
    if (scale_tare(10)) {
        global_set_weight(0.0f, s_offset, 0, SCALE_STATE_TARE_DONE);
        vTaskDelay(pdMS_TO_TICKS(800));
    } else {
        global_set_state(SCALE_STATE_ERROR);
    }

    //Vong lap doc can va kiem tra yeu cau tru bi 
    TickType_t last_log_tick = 0;
    while (1) {
        if (g_tare_request) {
            g_tare_request = false;
            ESP_LOGI(TAG, "[TARE] Dang tru bi...");
            global_set_state(SCALE_STATE_TARING);

            if (scale_tare(10)) {
                global_set_weight(0.0f, s_offset, 0, SCALE_STATE_TARE_DONE);
            } else {
                global_set_state(SCALE_STATE_ERROR);
            }
            vTaskDelay(pdMS_TO_TICKS(600));
        }

        int32_t raw_avg = 0;
        if (scale_read_avg(5, &raw_avg)) {
            int32_t delta = raw_avg - s_offset;
            float weight_g = (float)delta / s_cal_factor;
            global_set_weight(weight_g, raw_avg, delta, SCALE_STATE_READY);

            TickType_t now = xTaskGetTickCount();
            if ((now - last_log_tick) >= pdMS_TO_TICKS(3000)) {
                last_log_tick = now;
                ESP_LOGI(TAG, "Raw: %9ld | Delta: %8ld | KL: %7.2f g",
                         (long)raw_avg, (long)delta, weight_g);
            }
        } else {
            TickType_t now = xTaskGetTickCount();
            if ((now - last_log_tick) >= pdMS_TO_TICKS(3000)) {
                last_log_tick = now;
                ESP_LOGW(TAG, "HX711 timeout!");
            }
            global_set_state(SCALE_STATE_ERROR);
        }

        vTaskDelay(pdMS_TO_TICKS(300));
    }
}
