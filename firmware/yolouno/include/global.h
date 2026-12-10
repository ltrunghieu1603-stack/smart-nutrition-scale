#ifndef __GLOBAL_H__
#define __GLOBAL_H__

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nutrition.h"

typedef enum {
    SCALE_STATE_INIT = 0,
    SCALE_STATE_NO_SENSOR,
    SCALE_STATE_TARING,
    SCALE_STATE_TARE_DONE,
    SCALE_STATE_READY,
    SCALE_STATE_ERROR
} scale_state_t;

extern float              g_weight_g;
extern int32_t            g_weight_raw;
extern int32_t            g_weight_delta;
extern scale_state_t      g_scale_state;
extern volatile bool      g_tare_request;

extern char               g_food_id[24];
extern uint8_t            g_food_conf;
extern uint32_t           g_food_seq;
extern bool               g_has_food;
extern nutrition_result_t g_nutrition;

extern SemaphoreHandle_t  g_scale_mutex;

void global_init(void);
void global_set_weight(float weight_g, int32_t raw, int32_t delta, scale_state_t state);
void global_set_state(scale_state_t state);
void global_get_snapshot(float *weight_g, int32_t *raw, int32_t *delta, scale_state_t *state);

void global_set_food(const char *food_id, uint8_t confidence, uint32_t seq);
void global_clear_food(void);
void global_get_nutrition_snapshot(float *weight_g,
                                   scale_state_t *state,
                                   bool *has_food,
                                   uint8_t *confidence,
                                   nutrition_result_t *out_nutri);

#endif
