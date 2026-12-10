#include "button.h"
#include "global.h"
#include "lcd_i2c.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "BUTTON";

static void button_init_pin(gpio_num_t pin)
{
    gpio_reset_pin(pin);
    gpio_set_direction(pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
}

void button_task(void *pvParameters)
{
    (void)pvParameters;
    button_init_pin(BTN_LCD_PIN);
    button_init_pin(BTN_TARE_PIN);

    bool prev_lcd_pressed  = false;
    bool prev_tare_pressed = false;

    ESP_LOGI(TAG, "San sang 2 nut nhan: LCD=GPIO%d), Tare=GPIO%d",
             BTN_LCD_PIN, BTN_TARE_PIN);

    while (1) {
        bool lcd_pressed  = (gpio_get_level(BTN_LCD_PIN) == 0);
        bool tare_pressed = (gpio_get_level(BTN_TARE_PIN) == 0);

        if (lcd_pressed && !prev_lcd_pressed) {
            vTaskDelay(pdMS_TO_TICKS(30));
            if (gpio_get_level(BTN_LCD_PIN) == 0) {
                bool next_state = !lcd_is_enabled();
                lcd_set_enabled(next_state);
                ESP_LOGI(TAG, "[BTN1] LCD -> %s", next_state ? "MO" : "TAT");
            }
        }

        if (tare_pressed && !prev_tare_pressed) {
            vTaskDelay(pdMS_TO_TICKS(30));
            if (gpio_get_level(BTN_TARE_PIN) == 0) {
                g_tare_request = true;
                ESP_LOGI(TAG, "[BTN2] Yeu cau tru bi (Tare)");
            }
        }

        prev_lcd_pressed  = lcd_pressed;
        prev_tare_pressed = tare_pressed;
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}
