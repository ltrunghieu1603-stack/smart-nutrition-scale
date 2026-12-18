#include "lcd_i2c.h"
#include "global.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "esp_log.h"

static const char *TAG = "LCD_I2C";

// PCF8574 -> HD44780 4-bit mapping
#define LCD_RS 0x01
#define LCD_RW 0x02
#define LCD_EN 0x04
#define LCD_BL 0x08

static i2c_master_bus_handle_t s_lcd_bus = NULL;
static i2c_master_dev_handle_t s_lcd_dev = NULL;
static bool s_lcd_ready = false;
static volatile bool s_lcd_enabled = true;
static volatile bool s_lcd_power_dirty = false;
static char s_lcd_status[48] = "NOT INIT";

const char *lcd_get_status(void)
{
    return s_lcd_status;
}

static esp_err_t lcd_i2c_write_byte(uint8_t data)
{
    uint8_t b = s_lcd_enabled ? (data | LCD_BL) : (data & ~LCD_BL);
    return i2c_master_transmit(s_lcd_dev, &b, 1, 100);
}

static void lcd_pulse_enable(uint8_t data)
{
    lcd_i2c_write_byte(data | LCD_EN);
    esp_rom_delay_us(100);
    lcd_i2c_write_byte(data & ~LCD_EN);
    esp_rom_delay_us(150);
}

static void lcd_write_nibble(uint8_t nibble, uint8_t mode)
{
    uint8_t val = (nibble & 0xF0) | mode;
    lcd_i2c_write_byte(val);
    esp_rom_delay_us(50);
    lcd_pulse_enable(val);
}

static void lcd_send_byte(uint8_t val, uint8_t mode)
{
    if (!s_lcd_ready) return;
    lcd_write_nibble(val & 0xF0, mode);
    lcd_write_nibble((val << 4) & 0xF0, mode);
    esp_rom_delay_us(100);
}

static void lcd_cmd(uint8_t cmd)
{
    lcd_send_byte(cmd, 0);
    if (cmd == 0x01 || cmd == 0x02) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static void lcd_data(uint8_t ch)
{
    lcd_send_byte(ch, LCD_RS);
}

bool lcd_init(gpio_num_t sda_pin, gpio_num_t scl_pin)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = sda_pin,
        .scl_io_num = scl_pin,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    if (i2c_new_master_bus(&bus_cfg, &s_lcd_bus) != ESP_OK) {
        snprintf(s_lcd_status, sizeof(s_lcd_status), "LOI I2C BUS");
        return false;
    }

    static const uint8_t addrs[] = {0x27, 0x3F, 0x21, 0x20};
    uint8_t found_addr = 0;
    for (size_t i = 0; i < sizeof(addrs); i++) {
        if (i2c_master_probe(s_lcd_bus, addrs[i], 50) == ESP_OK) {
            found_addr = addrs[i];
            break;
        }
    }

    if (found_addr == 0) {
        for (uint8_t a = 0x08; a < 0x78; a++) {
            if (i2c_master_probe(s_lcd_bus, a, 20) == ESP_OK) {
                found_addr = a;
                break;
            }
        }
    }

    if (found_addr == 0) {
        snprintf(s_lcd_status, sizeof(s_lcd_status), "KHONG THAY I2C1 (GPIO%d/%d)", sda_pin, scl_pin);
        ESP_LOGE(TAG, "%s", s_lcd_status);
        return false;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = found_addr,
        .scl_speed_hz = 50000, // 50 kHz on dinh cho LCD chay 3.3V
    };
    if (i2c_master_bus_add_device(s_lcd_bus, &dev_cfg, &s_lcd_dev) != ESP_OK) {
        snprintf(s_lcd_status, sizeof(s_lcd_status), "LOI THEM DEV 0x%02X", found_addr);
        return false;
    }

    // Chuoi khoi tao chuan HD44780 4-bit
    vTaskDelay(pdMS_TO_TICKS(100));
    lcd_i2c_write_byte(0x00);
    vTaskDelay(pdMS_TO_TICKS(50));

    lcd_write_nibble(0x30, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    lcd_write_nibble(0x30, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    lcd_write_nibble(0x30, 0);
    vTaskDelay(pdMS_TO_TICKS(2));
    lcd_write_nibble(0x20, 0);
    vTaskDelay(pdMS_TO_TICKS(5));

    s_lcd_ready = true;
    lcd_cmd(0x28); // 4-bit, 2 dong, font 5x8
    lcd_cmd(0x08); // Tat man hinh tam
    lcd_cmd(0x01); // Xoa man hinh
    lcd_cmd(0x06); // Tu dong tang con tro
    lcd_cmd(0x0C); // Bat man hinh, tat con tro

    snprintf(s_lcd_status, sizeof(s_lcd_status), "OK (0x%02X)", found_addr);
    ESP_LOGI(TAG, "Khoi tao LCD 1602 I2C thanh cong tai 0x%02X (SDA=GPIO%d, SCL=GPIO%d)",
             found_addr, sda_pin, scl_pin);
    return true;
}

void lcd_set_enabled(bool enabled)
{
    s_lcd_enabled = enabled;
    s_lcd_power_dirty = true;
}

bool lcd_is_enabled(void)
{
    return s_lcd_enabled;
}

void lcd_print_line(int row, const char *text)
{
    if (!s_lcd_ready) return;
    lcd_cmd(row == 0 ? 0x80 : 0xC0);
    int len = (int)strlen(text);
    for (int i = 0; i < 16; i++) {
        lcd_data(i < len ? (uint8_t)text[i] : (uint8_t)' ');
    }
}

void lcd_show_status(const char *line0, const char *line1)
{
    lcd_print_line(0, line0);
    lcd_print_line(1, line1);
}

void lcd_show_nutrition(const nutrition_result_t *nutri, bool has_food, uint8_t page)
{
    if (nutri == NULL) return;

    int weight_int = (int)lroundf(nutri->weight_g);
    if (weight_int < 0) {
        weight_int = 0;
    }
    bool is_kg = global_is_unit_kg();
    float weight_kg = (nutri->weight_g > 0.0f) ? (nutri->weight_g / 1000.0f) : 0.0f;

    char line0[40];
    char line1[40];

    if (!has_food) {
        if (is_kg) {
            snprintf(line0, sizeof(line0), "KL: %.3f kg", weight_kg);
        } else {
            snprintf(line0, sizeof(line0), "KL: %d g", weight_int);
        }
        snprintf(line1, sizeof(line1), "Chua dat mon...");
        lcd_print_line(0, line0);
        lcd_print_line(1, line1);
        return;
    }

    int calo = (int)lroundf(nutri->calories);
    int p    = (int)lroundf(nutri->protein);
    int c    = (int)lroundf(nutri->carbs);
    int f    = (int)lroundf(nutri->fat);

    int n0;
    if (is_kg) {
        n0 = snprintf(line0, sizeof(line0), "KL:%.2fkg|%dcalo", weight_kg, calo);
        if (n0 > 16) {
            snprintf(line0, sizeof(line0), "KL:%.2fkg|%dcal", weight_kg, calo);
        }
    } else {
        n0 = snprintf(line0, sizeof(line0), "KL: %d g | %d calo", weight_int, calo);
        if (n0 > 16) {
            n0 = snprintf(line0, sizeof(line0), "KL:%dg|%dcalo", weight_int, calo);
        }
        if (n0 > 16) {
            snprintf(line0, sizeof(line0), "KL:%dg|%dcal", weight_int, calo);
        }
    }

    if (page == 0) {
        // Man hinh 1: Ten mon an (vd: Uc ga)
        snprintf(line1, sizeof(line1), "%s", nutri->display_name);
    } else {
        // Man hinh 2: Macro P: a |C: b |F: c
        if (nutri->known_food) {
            int n1 = snprintf(line1, sizeof(line1), "P: %d |C: %d |F: %d", p, c, f);
            if (n1 > 16) {
                snprintf(line1, sizeof(line1), "P:%d|C:%d|F:%d", p, c, f);
            }
        } else {
            snprintf(line1, sizeof(line1), "P:--|C:--|F:--");
        }
    }

    lcd_print_line(0, line0);
    lcd_print_line(1, line1);
}

void lcd_task(void *pvParameters)
{
    (void)pvParameters;
    lcd_init(LCD_SDA_PIN, LCD_SCL_PIN);

    uint32_t tick_cnt = 0;
    uint8_t  page     = 0;

    while (1) {
        float weight_g = 0.0f;
        scale_state_t state = SCALE_STATE_INIT;
        bool has_food = false;
        nutrition_result_t nutri = {0};

        global_get_nutrition_snapshot(&weight_g, &state, &has_food, NULL, &nutri);

        // Luan phien 2 trang moi 3 giay (15 * 200ms = 3000ms)
        tick_cnt++;
        if (tick_cnt >= 15) {
            tick_cnt = 0;
            page = (page == 0) ? 1 : 0;
        }

        if (s_lcd_power_dirty) {
            s_lcd_power_dirty = false;
            if (s_lcd_enabled) {
                lcd_cmd(0x0C); 
                lcd_i2c_write_byte(0x00);
            } else {
                lcd_cmd(0x08); 
                lcd_i2c_write_byte(0x00);
            }
        }

        if (!s_lcd_enabled) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        switch (state) {
            case SCALE_STATE_INIT:
                lcd_show_status("CAN DIEN TU", "Dang tim HX711..");
                break;
            case SCALE_STATE_NO_SENSOR:
                lcd_show_status("LOI: Khong thay", "HX711");
                break;
            case SCALE_STATE_TARING:
                lcd_show_status("CAN DIEN TU", "Dang tru bi...");
                break;
            case SCALE_STATE_TARE_DONE:
                lcd_show_status("CAN DIEN TU", "Da tru bi xong!");
                break;
            case SCALE_STATE_READY:
                lcd_show_nutrition(&nutri, has_food, page);
                break;
            case SCALE_STATE_ERROR:
            default:
                lcd_show_status("LOI: Mat tin hieu", "Kiem tra HX711!");
                break;
        }

        vTaskDelay(pdMS_TO_TICKS(200));
    }
}
