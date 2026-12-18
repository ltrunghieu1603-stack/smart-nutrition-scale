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
EventGroupHandle_t g_net_events   = NULL;

static char        s_ip_str[16]   = "0.0.0.0";
static bool        s_gw_override  = false;

static void recalc_nutrition_locked(void)
{
    if (s_gw_override) {
        g_nutrition.weight_g = g_weight_g;
        return;
    }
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
    if (g_net_events == NULL) {
        g_net_events = xEventGroupCreate();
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
        s_gw_override = false;
        snprintf(g_food_id, sizeof(g_food_id), "%s", food_id);
        g_food_conf = confidence;
        g_food_seq  = seq;
        g_has_food  = !nutrition_is_empty_label(g_food_id);
        recalc_nutrition_locked();
        xSemaphoreGive(g_scale_mutex);
    }
}

void global_set_gateway_nutrition(const char *display_name, float kcal, float protein, float carbs, float fat)
{
    if (display_name == NULL || display_name[0] == '\0') return;
    if (g_scale_mutex && xSemaphoreTake(g_scale_mutex, portMAX_DELAY) == pdTRUE) {
        s_gw_override = true;
        g_has_food = true;
        snprintf(g_food_id, sizeof(g_food_id), "%.23s", display_name);
        snprintf(g_nutrition.food_id, sizeof(g_nutrition.food_id), "%.23s", display_name);
        snprintf(g_nutrition.display_name, sizeof(g_nutrition.display_name), "%.16s", display_name);
        g_nutrition.weight_g   = g_weight_g;
        g_nutrition.calories   = kcal;
        g_nutrition.protein    = protein;
        g_nutrition.carbs      = carbs;
        g_nutrition.fat        = fat;
        g_nutrition.known_food = true;
        xSemaphoreGive(g_scale_mutex);
    }
}

void global_clear_food(void)
{
    if (g_scale_mutex && xSemaphoreTake(g_scale_mutex, portMAX_DELAY) == pdTRUE) {
        s_gw_override = false;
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

void global_set_wifi_connected(bool connected, const char *ip_str)
{
    if (connected && ip_str) {
        snprintf(s_ip_str, sizeof(s_ip_str), "%s", ip_str);
    } else if (!connected) {
        snprintf(s_ip_str, sizeof(s_ip_str), "0.0.0.0");
    }
    if (g_net_events == NULL) return;
    if (connected) {
        xEventGroupSetBits(g_net_events, NET_WIFI_CONNECTED_BIT);
    } else {
        xEventGroupClearBits(g_net_events, NET_WIFI_CONNECTED_BIT);
    }
}

bool global_is_wifi_connected(void)
{
    if (g_net_events == NULL) return false;
    return (xEventGroupGetBits(g_net_events) & NET_WIFI_CONNECTED_BIT) != 0;
}

void global_get_ip_str(char *buf, size_t len)
{
    if (buf == NULL || len == 0) return;
    snprintf(buf, len, "%s", s_ip_str);
}

void global_json_safe_copy(char *dst, size_t dst_len, const char *src)
{
    if (dst == NULL || dst_len == 0) return;
    size_t di = 0;
    for (size_t i = 0; src && src[i] != '\0' && di + 1 < dst_len; i++) {
        char ch = src[i];
        if (ch == '"' || ch == '\\' || (unsigned char)ch < 0x20) continue;
        dst[di++] = ch;
    }
    dst[di] = '\0';
}

static volatile bool s_unit_kg = false;

void global_set_unit_kg(bool is_kg)
{
    s_unit_kg = is_kg;
}

bool global_is_unit_kg(void)
{
    return s_unit_kg;
}
