# -*- coding: utf-8 -*-
"""Layer 1: Cơ sở dữ liệu dinh dưỡng, ánh xạ mã firmware, BMR/TDEE và cảnh báo 4 Macro."""

from typing import Any, Dict, List, Optional, Tuple

from .config import DEFAULT_USER_GOAL, DEFAULT_WEIGHT_KG

# =============================================================================
# CƠ SỞ DỮ LIỆU DINH DƯỠNG MÓN VIỆT & PHỔ THÔNG (CHUẨN VIỆN DINH DƯỠNG / 100G)
# Dùng để tham chiếu nhanh & làm cơ chế Fallback Offline khi chưa điền GEMINI_API_KEY
# =============================================================================
VIETNAMESE_FOOD_DB: Dict[str, Dict[str, Any]] = {
    "com_trang": {
        "name": "Cơm trắng",
        "aliases": ["cơm", "com trang", "com_trang", "rice", "white rice", "steamed rice", "bowl"],
        "kcal_100g": 130.0, "protein_100g": 2.7, "carbs_100g": 28.0, "fat_100g": 0.3,
        "color_bgr": (215, 95, 35), "plate_color": (242, 242, 238),
    },
    "uc_ga": {
        "name": "Ức gà",
        "aliases": ["ức gà", "uc ga", "uc_ga", "chicken breast", "gà áp chảo", "thịt gà"],
        "kcal_100g": 165.0, "protein_100g": 31.0, "carbs_100g": 0.0, "fat_100g": 3.6,
        "color_bgr": (185, 45, 195), "plate_color": (125, 175, 218),
    },
    "bong_cai_xanh": {
        "name": "Bông cải xanh",
        "aliases": ["bông cải", "bong cai xanh", "broccoli", "súp lơ xanh", "rau luộc"],
        "kcal_100g": 35.0, "protein_100g": 2.4, "carbs_100g": 7.2, "fat_100g": 0.4,
        "color_bgr": (65, 185, 45), "plate_color": (55, 135, 48),
    },
    "thit_bo_xao": {
        "name": "Thịt bò áp chảo",
        "aliases": ["thịt bò", "bo xao", "beef", "bò bít tết", "steak"],
        "kcal_100g": 215.0, "protein_100g": 26.1, "carbs_100g": 1.2, "fat_100g": 11.5,
        "color_bgr": (55, 75, 225), "plate_color": (72, 82, 135),
    },
    "ca_hoi": {
        "name": "Cá hồi áp chảo",
        "aliases": ["cá hồi", "salmon", "cá thu", "cá kho"],
        "kcal_100g": 208.0, "protein_100g": 20.4, "carbs_100g": 0.0, "fat_100g": 13.4,
        "color_bgr": (45, 140, 245), "plate_color": (110, 145, 240),
    },
    "trung_luoc": {
        "name": "Trứng gà luộc",
        "aliases": ["trứng", "trung", "trung luoc", "trứng chiên", "egg", "boiled egg"],
        "kcal_100g": 155.0, "protein_100g": 13.0, "carbs_100g": 1.1, "fat_100g": 11.0,
        "color_bgr": (30, 195, 240), "plate_color": (160, 225, 250),
    },
    "thit_kho_tau": {
        "name": "Thịt kho trứng",
        "aliases": ["thịt kho", "thit kho tau", "ba chỉ kho", "braised pork"],
        "kcal_100g": 315.0, "protein_100g": 14.8, "carbs_100g": 4.5, "fat_100g": 26.2,
        "color_bgr": (35, 95, 215), "plate_color": (65, 105, 165),
    },
    "pho_bo": {
        "name": "Phở bò",
        "aliases": ["phở", "pho bo", "bún bò", "hủ tiếu", "mì"],
        "kcal_100g": 95.0, "protein_100g": 5.8, "carbs_100g": 12.5, "fat_100g": 2.4,
        "color_bgr": (200, 130, 40), "plate_color": (195, 210, 225),
    },
    "dau_hu": {
        "name": "Đậu hũ sốt cà",
        "aliases": ["đậu hũ", "đậu phụ", "tofu"],
        "kcal_100g": 112.0, "protein_100g": 9.4, "carbs_100g": 4.2, "fat_100g": 6.5,
        "color_bgr": (60, 175, 230), "plate_color": (140, 205, 238),
    },
    "chuoi_chin": {
        "name": "Chuối chín",
        "aliases": ["chuối", "chuoi", "chuoi_chin", "banana"],
        "kcal_100g": 89.0, "protein_100g": 1.1, "carbs_100g": 23.0, "fat_100g": 0.3,
        "color_bgr": (35, 205, 235), "plate_color": (95, 220, 245),
    },
    "tao_do": {
        "name": "Táo tươi",
        "aliases": ["táo", "tao", "tao_do", "apple", "cam", "orange"],
        "kcal_100g": 52.0, "protein_100g": 0.3, "carbs_100g": 14.0, "fat_100g": 0.2,
        "color_bgr": (60, 60, 230), "plate_color": (85, 85, 220),
    },
    "salad_tom": {
        "name": "Salad tôm",
        "aliases": ["salad", "tôm", "shrimp salad"],
        "kcal_100g": 105.0, "protein_100g": 13.5, "carbs_100g": 4.8, "fat_100g": 3.5,
        "color_bgr": (95, 195, 65), "plate_color": (120, 190, 140),
    },
    "ga_ran": {
        "name": "Gà rán giòn",
        "aliases": ["gà rán", "fried chicken", "pizza", "donut", "cake", "hot dog", "sandwich"],
        "kcal_100g": 395.0, "protein_100g": 18.5, "carbs_100g": 16.2, "fat_100g": 28.4,
        "color_bgr": (45, 50, 235), "plate_color": (65, 140, 215),
    },
}

# Ánh xạ trực tiếp food_id/food_name từ firmware/yolouno & firmware/esp32 TinyML sang VIETNAMESE_FOOD_DB
FIRMWARE_FOOD_KEY_MAP: Dict[str, str] = {
    "com_trang": "com_trang",
    "com trang": "com_trang",
    "uc_ga": "uc_ga",
    "uc ga": "uc_ga",
    "trung": "trung_luoc",
    "trung_luoc": "trung_luoc",
    "chuoi": "chuoi_chin",
    "chuoi_chin": "chuoi_chin",
    "tao": "tao_do",
    "tao_do": "tao_do",
}

# Ánh xạ nhãn COCO mặc định của yolo11n.pt sang gợi ý thực phẩm ban đầu
COCO_TO_FOOD_KEY = {
    "banana": "chuoi_chin",
    "apple": "tao_do",
    "orange": "tao_do",
    "broccoli": "bong_cai_xanh",
    "carrot": "bong_cai_xanh",
    "sandwich": "ga_ran",
    "pizza": "ga_ran",
    "donut": "ga_ran",
    "cake": "ga_ran",
    "hot dog": "ga_ran",
    "bowl": "com_trang",
}

ACTIVITY_MULTIPLIERS: Dict[str, float] = {
    "sedentary": 1.2,    # Ít vận động (ngồi học / văn phòng)
    "light": 1.375,      # Nhẹ (đi bộ, tập 1-3 buổi/tuần)
    "moderate": 1.55,    # Trung bình (tập 3-5 buổi/tuần)
    "active": 1.725,     # Năng động (tập 6-7 buổi/tuần)
}


def resolve_food_db_key(raw_key_or_name: Optional[str]) -> Optional[str]:
    """Chuẩn hóa food_id / food_name từ firmware hoặc người dùng sang khóa trong VIETNAMESE_FOOD_DB."""
    if not raw_key_or_name:
        return None
    norm = str(raw_key_or_name).strip().lower()
    if not norm or norm in ("none", "empty", "background", "unknown", "chua dat mon", "chua nhan dien"):
        return None
    if norm in FIRMWARE_FOOD_KEY_MAP:
        return FIRMWARE_FOOD_KEY_MAP[norm]
    if norm in VIETNAMESE_FOOD_DB:
        return norm
    for k, info in VIETNAMESE_FOOD_DB.items():
        name_low = info["name"].lower()
        if norm == name_low or norm in name_low or any(norm == al or norm in al for al in info["aliases"]):
            return k
    return None


def compute_daily_macros_from_profile(profile: Dict[str, Any]) -> Dict[str, Any]:
    """
    Tính BMR (Mifflin-St Jeor), TDEE và chỉ tiêu Calo + Đạm / Tinh bột / Béo mỗi ngày
    dựa theo cân nặng (kg), chiều cao, tuổi, giới tính, vận động và mục tiêu (Giảm cân / Giữ cân / Tăng cân).
    """
    weight_kg = max(25.0, min(250.0, float(profile.get("weight_kg", DEFAULT_WEIGHT_KG))))
    height_cm = max(100.0, min(230.0, float(profile.get("height_cm", 168.0))))
    age = max(10, min(100, int(profile.get("age", 21))))
    gender = str(profile.get("gender", "male")).lower()
    if gender not in ("male", "female"):
        gender = "male"
    activity = str(profile.get("activity", "light")).lower()
    act_factor = ACTIVITY_MULTIPLIERS.get(activity, 1.375)

    goal = str(profile.get("goal", DEFAULT_USER_GOAL)).strip()
    if goal not in ("Giảm cân", "Giữ cân", "Tăng cân"):
        goal = "Giảm cân"

    bmr = 10.0 * weight_kg + 6.25 * height_cm - 5.0 * age + (5.0 if gender == "male" else -161.0)
    tdee = bmr * act_factor

    if goal == "Giảm cân":
        target_kcal = max(1200.0, tdee - 450.0)
        protein_g = weight_kg * 2.0
        fat_g = weight_kg * 0.8
    elif goal == "Tăng cân":
        target_kcal = tdee + 350.0
        protein_g = weight_kg * 2.0
        fat_g = weight_kg * 1.0
    else:  # Giữ cân
        target_kcal = tdee
        protein_g = weight_kg * 1.6
        fat_g = weight_kg * 0.9

    target_kcal = float(round(target_kcal))
    protein_g = round(protein_g, 1)
    fat_g = round(fat_g, 1)
    rem_kcal_for_carbs = max(200.0, target_kcal - protein_g * 4.0 - fat_g * 9.0)
    carbs_g = round(rem_kcal_for_carbs / 4.0, 1)

    return {
        "bmr": round(bmr, 0),
        "tdee": round(tdee, 0),
        "goals": {
            "kcal": target_kcal,
            "protein_g": protein_g,
            "carbs_g": carbs_g,
            "fat_g": fat_g,
        },
    }


DEFAULT_USER_PROFILE: Dict[str, Any] = {
    "name": "Người dùng mặc định",
    "weight_kg": DEFAULT_WEIGHT_KG,
    "height_cm": 168.0,
    "age": 21,
    "gender": "male",
    "activity": "light",
    "goal": DEFAULT_USER_GOAL,
    "auto_calc": True,
    "bmr": 1550.0,
    "tdee": 2131.0,
}
_DEFAULT_CALC = compute_daily_macros_from_profile(DEFAULT_USER_PROFILE)
DEFAULT_USER_PROFILE["bmr"] = _DEFAULT_CALC["bmr"]
DEFAULT_USER_PROFILE["tdee"] = _DEFAULT_CALC["tdee"]
DAILY_CALORIE_GOAL = _DEFAULT_CALC["goals"]["kcal"]
DAILY_PROTEIN_GOAL = _DEFAULT_CALC["goals"]["protein_g"]
DAILY_CARBS_GOAL = _DEFAULT_CALC["goals"]["carbs_g"]
DAILY_FAT_GOAL = _DEFAULT_CALC["goals"]["fat_g"]


def format_weight(grams: float, unit: str = "g", signed: bool = False) -> str:
    """Định dạng khối lượng linh hoạt theo đơn vị 'g' hoặc 'kg'."""
    val = float(grams or 0.0)
    prefix = "+" if signed and val > 0 else ""
    if str(unit).lower() == "kg":
        return f"{prefix}{val / 1000.0:.3f} kg"
    return f"{prefix}{int(round(val))} g"


def evaluate_4_macro_alerts(daily_totals: Dict[str, float], goals: Dict[str, float]) -> Dict[str, Any]:
    """
    Đánh giá đồng thời cả 4 chỉ số dinh dưỡng (Calo, Đạm, Tinh bột, Chất béo).
    Kích hoạt cảnh báo ALARM (overall_state='over') ngay khi BẤT KỲ 1 TRONG 4 chỉ số vượt 100% mục tiêu.
    """
    def _fmt_dot(n: float) -> str:
        return f"{int(round(n)):,}".replace(",", ".")

    def _one(val: float, goal_v: float) -> Tuple[float, int, int, str]:
        g = max(1.0, float(goal_v))
        pct_f = round((float(val) / g) * 100.0, 1)
        pct_i = int(round(pct_f))
        step = min(100, max(0, pct_i))
        st = "over" if float(val) > g else ("warn" if pct_f >= 85.0 else "ok")
        return pct_f, pct_i, step, st

    cur_kcal = float(daily_totals.get("kcal", 0.0))
    goal_kcal = max(1.0, float(goals.get("kcal", 1800.0)))
    p_cur = float(daily_totals.get("protein_g", 0.0))
    p_goal = max(1.0, float(goals.get("protein_g", 120.0)))
    c_cur = float(daily_totals.get("carbs_g", 0.0))
    c_goal = max(1.0, float(goals.get("carbs_g", 180.0)))
    f_cur = float(daily_totals.get("fat_g", 0.0))
    f_goal = max(1.0, float(goals.get("fat_g", 50.0)))

    calo_pct, calo_pct_int, calo_step, calo_st = _one(cur_kcal, goal_kcal)
    p_pct_f, p_pct, p_step, p_st = _one(p_cur, p_goal)
    c_pct_f, c_pct, c_step, c_st = _one(c_cur, c_goal)
    f_pct_f, f_pct, f_step, f_st = _one(f_cur, f_goal)

    exceeded: List[str] = []
    warned: List[str] = []
    for label, st in (("Calo", calo_st), ("Đạm", p_st), ("Tinh bột", c_st), ("Chất béo", f_st)):
        if st == "over":
            exceeded.append(label)
        elif st == "warn":
            warned.append(label)

    any_over = len(exceeded) > 0
    any_warn = (not any_over) and (len(warned) > 0)
    rem_kcal = goal_kcal - cur_kcal

    if any_over:
        overall_state = "over"
        overall_badge = "ALARM VƯỢT NGƯỠNG"
        overall_title = f"CẢNH BÁO VƯỢT NGƯỠNG ({', '.join(exceeded)})!"
        rem_label = "Vượt ngân sách" if rem_kcal < 0 else "Chỉ số vượt"
        rem_val = f"+{_fmt_dot(abs(rem_kcal))} kcal" if rem_kcal < 0 else ", ".join(exceeded)
    elif any_warn:
        overall_state = "warn"
        overall_badge = "CẬN NGƯỠNG"
        overall_title = f"CẬN NGƯỠNG MỤC TIÊU: {', '.join(warned)}"
        rem_label = "Ngân sách còn lại"
        rem_val = f"{_fmt_dot(max(0.0, rem_kcal))} kcal"
    else:
        overall_state = "ok"
        overall_badge = "TRONG NGƯỠNG"
        overall_title = f"DINH DƯỠNG AN TOÀN • Còn lại {_fmt_dot(max(0.0, rem_kcal))} kcal"
        rem_label = "Ngân sách còn lại"
        rem_val = f"{_fmt_dot(max(0.0, rem_kcal))} kcal"

    return {
        "cur_kcal": cur_kcal,
        "goal_kcal": goal_kcal,
        "rem_kcal": rem_kcal,
        "calo_pct": calo_pct,
        "calo_pct_int": calo_pct_int,
        "calo_step": calo_step,
        "calo_st": calo_st,
        "p_cur": round(p_cur, 1),
        "p_goal": round(p_goal, 1),
        "p_pct": p_pct,
        "p_step": p_step,
        "p_st": p_st,
        "c_cur": round(c_cur, 1),
        "c_goal": round(c_goal, 1),
        "c_pct": c_pct,
        "c_step": c_step,
        "c_st": c_st,
        "f_cur": round(f_cur, 1),
        "f_goal": round(f_goal, 1),
        "f_pct": f_pct,
        "f_step": f_step,
        "f_st": f_st,
        "exceeded": exceeded,
        "exceeded_str": ", ".join(exceeded),
        "over_kcal": calo_st == "over",
        "over_protein": p_st == "over",
        "over_carbs": c_st == "over",
        "over_fat": f_st == "over",
        "any_over": any_over,
        "overall_state": overall_state,
        "overall_badge": overall_badge,
        "overall_title": overall_title,
        "rem_label": rem_label,
        "rem_val": rem_val,
    }


def evaluate_portion_anomaly_equiv(weight_g: float, kcal: float) -> Tuple[float, bool]:
    """Tính điểm bất thường TinyML tương đương khi chạy giả lập không cắm mạch."""
    if kcal > 650.0 or weight_g > 450.0:
        return 0.96, True
    if weight_g >= 40.0 and (kcal / max(weight_g, 1.0)) > 3.8:
        return 0.92, True
    ratio = max(weight_g / 450.0, kcal / 650.0)
    score = round(min(0.42, 0.05 + 0.32 * (ratio ** 2)), 4)
    return score, False
