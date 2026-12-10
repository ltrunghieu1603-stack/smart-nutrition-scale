#include "global.h"
#include <stdio.h>
#include <string.h>

float              g_weight_g     = 0.0f;
int32_t            g_weight_raw   = 0;
int32_t            g_weight_delta = 0;
scale_state_t      g_scale_state  = SCALE_STATE_INIT;
volatile bool      g_tare_request = false;

char               g_food_id[24]  = {0};
uint8_t            g_food_conf    = 0;
uint32_t           g_food_seq     = 0;
bool               g_has_food     = false;
nutrition_result_t g_nutrition    = {0};

SemaphoreHandle_t  g_scale_mutex  = NULL;

static void recalc_nutrition_locked(void)
{
    if (g_has_food && g_food_id[0] != '\0') {
        nutrition_calc(g_food_id, g_weight_g, &g_nutrition);
    } else {
        nutrition_calc(NULL, g_weight_g, &g_nutrition);
    }
}

void global_init(void)
{
    if (g_scale_mutex == NULL) {
        g_scale_mutex = xSemaphoreCreateMutex();
    }
    g_weight_g     = 0.0f;
    g_weight_raw   = 0;
    g_weight_delta = 0;
    g_scale_state  = SCALE_STATE_INIT;
    g_tare_request = false;

    memset(g_food_id, 0, sizeof(g_food_id));
    g_food_conf = 0;
    g_food_seq  = 0;
    g_has_food  = false;
    recalc_nutrition_locked();
}

void global_set_weight(float weight_g, int32_t raw, int32_t delta, scale_state_t state)
{
    if (g_scale_mutex && xSemaphoreTake(g_scale_mutex, portMAX_DELAY) == pdTRUE) {
        g_weight_g     = weight_g;
        g_weight_raw   = raw;
        g_weight_delta = delta;
        g_scale_state  = state;
        recalc_nutrition_locked();
        xSemaphoreGive(g_scale_mutex);
    }
}

void global_set_state(scale_state_t state)
{
    if (g_scale_mutex && xSemaphoreTake(g_scale_mutex, portMAX_DELAY) == pdTRUE) {
        g_scale_state = state;
        xSemaphoreGive(g_scale_mutex);
    }
}

void global_get_snapshot(float *weight_g, int32_t *raw, int32_t *delta, scale_state_t *state)
{
    if (g_scale_mutex && xSemaphoreTake(g_scale_mutex, portMAX_DELAY) == pdTRUE) {
        if (weight_g) *weight_g = g_weight_g;
        if (raw)      *raw      = g_weight_raw;
        if (delta)    *delta    = g_weight_delta;
        if (state)    *state    = g_scale_state;
        xSemaphoreGive(g_scale_mutex);
    }
}

void global_set_food(const char *food_id, uint8_t confidence, uint32_t seq)
{
    if (food_id == NULL) return;
    if (g_scale_mutex && xSemaphoreTake(g_scale_mutex, portMAX_DELAY) == pdTRUE) {
        snprintf(g_food_id, sizeof(g_food_id), "%s", food_id);
        g_food_conf = confidence;
        g_food_seq  = seq;
        g_has_food  = !nutrition_is_empty_label(g_food_id);
        recalc_nutrition_locked();
        xSemaphoreGive(g_scale_mutex);
    }
}

void global_clear_food(void)
{
    if (g_scale_mutex && xSemaphoreTake(g_scale_mutex, portMAX_DELAY) == pdTRUE) {
        memset(g_food_id, 0, sizeof(g_food_id));
        g_food_conf = 0;
        g_has_food  = false;
        recalc_nutrition_locked();
        xSemaphoreGive(g_scale_mutex);
    }
}

void global_get_nutrition_snapshot(float *weight_g,
                                   scale_state_t *state,
                                   bool *has_food,
                                   uint8_t *confidence,
                                   nutrition_result_t *out_nutri)
{
    if (g_scale_mutex && xSemaphoreTake(g_scale_mutex, portMAX_DELAY) == pdTRUE) {
        if (weight_g)   *weight_g   = g_weight_g;
        if (state)      *state      = g_scale_state;
        if (has_food)   *has_food   = g_has_food;
        if (confidence) *confidence = g_food_conf;
        if (out_nutri)  *out_nutri  = g_nutrition;
        xSemaphoreGive(g_scale_mutex);
    }
}
