#ifndef __BUTTON_H__
#define __BUTTON_H__

#include "driver/gpio.h"

#define BTN_LCD_PIN   GPIO_NUM_9  // Nut 1 (D5): Tat / Mo LCD
#define BTN_TARE_PIN  GPIO_NUM_8  // Nut 2 (D6): Tru bi (Tare)

void button_task(void *pvParameters);

#endif
