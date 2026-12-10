#ifndef __NUTRITION_H__
#define __NUTRITION_H__

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *food_id;       // Ma mon an nhan tu ESP32-CAM, vd: "uc_ga"
    const char *display_name;  // Ten hien thi ngan gon khong dau cho LCD 1602
    float       kcal_per_100g;
    float       pro_per_100g;
    float       carb_per_100g;
    float       fat_per_100g;
} food_nutrition_entry_t;

typedef struct {
    char  food_id[24];
    char  display_name[17];
    float weight_g;
    float calories;
    float protein;
    float carbs;
    float fat;
    bool  known_food;
} nutrition_result_t;

// Tra cuu va tinh toan Calo + Macro (Protein, Carbs, Fat) tu food_id va khoi luong (g)
bool nutrition_calc(const char *food_id, float weight_g, nutrition_result_t *out);

// Kiem tra food_id co phai nhan "empty"/"none"/"background" (khong co mon an) hay khong
bool nutrition_is_empty_label(const char *food_id);

#ifdef __cplusplus
}
#endif

#endif // __NUTRITION_H__
