#include "nutrition.h"
#include "config.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

// Bang du lieu dinh duong co ban (gia tri tren 100g thuc pham)
static const food_nutrition_entry_t s_nutrition_db[] = {
    { "com_trang", "Com trang", 130.0f,  2.7f, 28.0f,  0.3f },
    { "uc_ga",     "Uc ga",     165.0f, 31.0f,  0.0f,  3.6f },
    { "trung",     "Trung",     155.0f, 13.0f,  1.1f, 11.0f },
    { "chuoi",     "Chuoi",      89.0f,  1.1f, 23.0f,  0.3f },
    { "tao",       "Tao",        52.0f,  0.3f, 14.0f,  0.2f },
};

bool nutrition_is_empty_label(const char *food_id)
{
    if (food_id == NULL || food_id[0] == '\0') {
        return true;
    }
    return (strcasecmp(food_id, "empty") == 0 ||
            strcasecmp(food_id, "none") == 0 ||
            strcasecmp(food_id, "background") == 0 ||
            strcasecmp(food_id, "unknown") == 0);
}

bool nutrition_calc(const char *food_id, float weight_g, nutrition_result_t *out)
{
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    if (weight_g < NUTRITION_MIN_WEIGHT_G) {
        weight_g = 0.0f;
    }
    out->weight_g = weight_g;

    if (nutrition_is_empty_label(food_id)) {
        snprintf(out->display_name, sizeof(out->display_name), "Cho mon an");
        return false;
    }

    snprintf(out->food_id, sizeof(out->food_id), "%s", food_id);

    const food_nutrition_entry_t *found = NULL;
    size_t count = sizeof(s_nutrition_db) / sizeof(s_nutrition_db[0]);
    for (size_t i = 0; i < count; i++) {
        if (strcasecmp(food_id, s_nutrition_db[i].food_id) == 0 ||
            strcasecmp(food_id, s_nutrition_db[i].display_name) == 0) {
            found = &s_nutrition_db[i];
            break;
        }
    }

    if (found != NULL) {
        float ratio = weight_g / 100.0f;
        snprintf(out->display_name, sizeof(out->display_name), "%s", found->display_name);
        out->calories   = found->kcal_per_100g * ratio;
        out->protein    = found->pro_per_100g  * ratio;
        out->carbs      = found->carb_per_100g * ratio;
        out->fat        = found->fat_per_100g  * ratio;
        out->known_food = true;
        return true;
    }

    // Mon chua co trong bang tra cuu: van hien thi ten mon nhan duoc, macro = 0
    snprintf(out->display_name, sizeof(out->display_name), "%.16s", food_id);
    out->known_food = false;
    return false;
}
