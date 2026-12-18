# -*- coding: utf-8 -*-
"""Layer 3: Trạng thái toàn cục thread-safe, cache ảnh JPEG/Base64 và lưu trữ lịch sử bữa ăn."""

import base64
import datetime
import json
import os
import threading
from typing import Any, Dict

import cv2
import numpy as np

from .config import (
    AUTO_SCAN_ENABLED,
    ESP32_CAM_URL,
    GEMINI_MODEL,
    HISTORY_FILE,
    YOLOUNO_IP,
    YOLO_MODEL_DISPLAY,
)
from .nutrition import (
    DAILY_CALORIE_GOAL,
    DAILY_CARBS_GOAL,
    DAILY_FAT_GOAL,
    DAILY_PROTEIN_GOAL,
    DEFAULT_USER_GOAL,
    DEFAULT_USER_PROFILE,
    evaluate_4_macro_alerts,
)

state_lock = threading.RLock()

gateway_state: Dict[str, Any] = {
    # Trạng thái cân thời gian thực & cân cộng dồn (ΔW)
    "current_weight_g": 0.0,
    "prev_weight_g": 0.0,        # W_cũ
    "delta_weight_g": 0.0,       # ΔW = W_mới - W_cũ
    "scale_stable": True,
    "active_food_name": "Đưa món ăn vào camera...",
    "auto_add_menu": False,      # Quét tự động -> chờ người dùng bấm NHẬN MÓN ĂN mới thêm vào bữa
    "weight_unit": "g",          # Đơn vị khối lượng hiển thị trên Dashboard: "g" hoặc "kg"
    "auto_scan_enabled": AUTO_SCAN_ENABLED,
    "scan_status": "Đang chờ đưa món ăn vào trước camera...",

    # Đánh giá bất thường khẩu phần (tính trực tiếp trên Gateway)
    "anomaly_score": 0.0,
    "is_anomaly": False,

    # Trạng thái phần cứng & kết nối mạng (T07, T08, T15)
    "yolouno_ip": YOLOUNO_IP,
    "yolouno_online": False,
    "yolouno_last_seen": 0.0,
    "espnow_food_id": "",
    "espnow_food_conf": 0,
    "battery_pct": 88,
    "rssi": -54,

    "cam_url": ESP32_CAM_URL,
    "cam_online": False,
    "cam_source_used": "Sẵn sàng",
    "cam_fps": 15,
    "cam_tinyml_food": "",
    "cam_tinyml_conf": 0.0,

    "coreiot_connected": False,
    "local_mqtt_connected": False,

    # Điều khiển OLED Local (T07) đồng bộ 2 chiều
    "oled_on": True,
    "discipline_mode": True,

    # Thông tin AI & GPU (T09, N01, N04)
    "gpu_device": "cpu",
    "gpu_name": "CPU",
    "yolo_loaded": False,
    "yolo_inference_ms": 0.0,
    "ai_provider": f"{GEMINI_MODEL} + {YOLO_MODEL_DISPLAY}",
    "ai_advice": (
        "Hãy đưa món ăn vào trước camera để AI tự động nhận diện, bấm NHẬN MÓN ĂN để thêm vào thực đơn, "
        "rồi bấm CHỐT BỮA khi đã đủ món!"
    ),

    # Món ăn vừa nhận diện gần nhất & Danh sách món trên đĩa hiện tại (chưa bấm XÁC NHẬN)
    "latest_detected_item": None,
    "current_meal_items": [],

    # Tiến trình dinh dưỡng hàng ngày & Hồ sơ cân nặng/mục tiêu của người dùng
    "daily_date": datetime.date.today().isoformat(),
    "user_goal": DEFAULT_USER_GOAL,
    "user_profile": dict(DEFAULT_USER_PROFILE),
    "goals": {
        "kcal": DAILY_CALORIE_GOAL,
        "protein_g": DAILY_PROTEIN_GOAL,
        "carbs_g": DAILY_CARBS_GOAL,
        "fat_g": DAILY_FAT_GOAL,
    },
    "daily_totals": {
        "kcal": 0.0,
        "protein_g": 0.0,
        "carbs_g": 0.0,
        "fat_g": 0.0,
    },
    "over_calorie_alert": False,
    "over_macro_alert": False,
    "exceeded_macros": [],

    # Nhật ký các bữa ăn đã bấm <XÁC NHẬN>
    "meal_logs": [],
}

# Bộ đệm ảnh JPEG chia sẻ giữa các module (tránh lỗi tham chiếu biến toàn cục cũ)
image_cache: Dict[str, Any] = {
    "annotated_jpeg": b"",
    "raw_jpeg": b"",
    "cam_thumb_b64": "",
}


def update_annotated_image_cache(annotated_bytes: bytes) -> None:
    """Lưu ảnh JPEG đầy đủ cho Dashboard Local và nén thumbnail 320x240 cho CoreIOT."""
    image_cache["annotated_jpeg"] = annotated_bytes
    try:
        arr = np.frombuffer(annotated_bytes, dtype=np.uint8)
        bgr = cv2.imdecode(arr, cv2.IMREAD_COLOR)
        if bgr is not None:
            thumb = cv2.resize(bgr, (320, 240), interpolation=cv2.INTER_AREA)
            ok, buf = cv2.imencode(".jpg", thumb, [int(cv2.IMWRITE_JPEG_QUALITY), 65])
            if ok:
                image_cache["cam_thumb_b64"] = base64.b64encode(buf.tobytes()).decode("ascii")
    except Exception:
        pass


def save_persisted_history() -> None:
    with state_lock:
        data = {
            "daily_date": gateway_state["daily_date"],
            "daily_totals": gateway_state["daily_totals"],
            "meal_logs": gateway_state["meal_logs"],
            "ai_advice": gateway_state["ai_advice"],
            "user_goal": gateway_state["user_goal"],
            "user_profile": gateway_state["user_profile"],
            "goals": gateway_state["goals"],
            "weight_unit": gateway_state["weight_unit"],
        }
    try:
        with open(HISTORY_FILE, "w", encoding="utf-8") as f:
            json.dump(data, f, ensure_ascii=False, indent=2)
    except Exception as exc:
        print(f"[STORAGE] Warning saving history: {exc}")


def load_persisted_history() -> None:
    today_str = datetime.date.today().isoformat()
    if os.path.exists(HISTORY_FILE):
        try:
            with open(HISTORY_FILE, "r", encoding="utf-8") as f:
                data = json.load(f)
            with state_lock:
                if isinstance(data.get("user_profile"), dict):
                    gateway_state["user_profile"].update(data["user_profile"])
                if isinstance(data.get("goals"), dict):
                    gateway_state["goals"].update(data["goals"])
                if data.get("user_goal"):
                    gateway_state["user_goal"] = data["user_goal"]
                if data.get("weight_unit") in ("g", "kg"):
                    gateway_state["weight_unit"] = data["weight_unit"]

                if data.get("daily_date") == today_str:
                    gateway_state["daily_totals"] = data.get("daily_totals", gateway_state["daily_totals"])
                    gateway_state["meal_logs"] = data.get("meal_logs", [])
                    gateway_state["ai_advice"] = data.get("ai_advice", gateway_state["ai_advice"])
                    m_eval = evaluate_4_macro_alerts(gateway_state["daily_totals"], gateway_state["goals"])
                    gateway_state["over_calorie_alert"] = m_eval["over_kcal"]
                    gateway_state["over_macro_alert"] = m_eval["any_over"]
                    gateway_state["exceeded_macros"] = m_eval["exceeded"]
                    return
        except Exception as exc:
            print(f"[STORAGE] Starting fresh history ({exc})")

    with state_lock:
        goal_kcal = gateway_state["goals"]["kcal"]
        gateway_state["daily_date"] = today_str
        gateway_state["meal_logs"] = []
        gateway_state["daily_totals"] = {
            "kcal": 0.0,
            "protein_g": 0.0,
            "carbs_g": 0.0,
            "fat_g": 0.0,
        }
        gateway_state["over_calorie_alert"] = False
        gateway_state["over_macro_alert"] = False
        gateway_state["exceeded_macros"] = []
        gateway_state["ai_advice"] = (
            f"Ngân sách hôm nay: {int(round(goal_kcal)):,} kcal ({gateway_state['user_profile']['weight_kg']:.0f} kg - {gateway_state['user_goal']}). "
            "Hãy chiếu món ăn vào camera để AI tự nhận diện, bấm NHẬN MÓN ĂN rồi CHỐT BỮA!"
        ).replace(",", ".")
    save_persisted_history()
