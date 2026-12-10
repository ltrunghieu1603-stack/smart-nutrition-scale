#ifndef __SCALE_HX711_H__
#define __SCALE_HX711_H__

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"

// Cong Grove trang D4 - D3 tren YoloUNO
#define SCALE_PIN_A               GPIO_NUM_6   // D3
#define SCALE_PIN_B               GPIO_NUM_7   // D4
#define SCALE_BOOT_PIN            GPIO_NUM_0   // Nut BOOT de tru bi (Tare)

// He so chuan hoa (Raw / gram) da do voi vat mau 162 g
#define SCALE_CALIBRATION_FACTOR  448.75f

bool scale_auto_detect(gpio_num_t pin_a, gpio_num_t pin_b);
bool scale_read_raw(int32_t *out_val);
bool scale_read_avg(int samples, int32_t *avg_val);
bool scale_tare(int samples);
void scale_set_calibration(float factor);
float scale_get_calibration(void);

// Task FreeRTOS doc can va xu ly nut BOOT -> cap nhat bien global
void scale_task(void *pvParameters);

#endif
