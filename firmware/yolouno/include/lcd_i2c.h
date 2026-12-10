#ifndef __LCD_I2C_H__
#define __LCD_I2C_H__

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "nutrition.h"

// Cong Grove do I2C1 tren YoloUNO
#define LCD_SDA_PIN  GPIO_NUM_11
#define LCD_SCL_PIN  GPIO_NUM_12

bool lcd_init(gpio_num_t sda_pin, gpio_num_t scl_pin);
void lcd_set_enabled(bool enabled);
bool lcd_is_enabled(void);
const char *lcd_get_status(void);
void lcd_print_line(int row, const char *text);
void lcd_show_status(const char *line0, const char *line1);
void lcd_show_nutrition(const nutrition_result_t *nutri, bool has_food, uint8_t page);

// Task FreeRTOS doc bien global va hien thi len LCD 1602
void lcd_task(void *pvParameters);

#endif
