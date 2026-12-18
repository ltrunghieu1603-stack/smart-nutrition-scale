# -*- coding: utf-8 -*-
"""Layer 7: Nghiệp vụ cân dinh dưỡng, thực đơn bữa ăn, hồ sơ cá nhân & AutoFoodScanner."""

import datetime
import threading
import time
from typing import Any, Dict, Optional, Tuple

import cv2
import numpy as np

from .ai_engine import ai_engine
from .camera import capture_food_frame, live_stream_hub
from .config import AUTO_SCAN_ENABLED, AUTO_SCAN_INTERVAL_SEC, DEFAULT_WEIGHT_KG
from .imaging import annotate_plate_image, render_offline_cam_image
from .mqtt_bridge import (
    publish_coreiot_attributes,
    publish_coreiot_telemetry,
    sync_down_to_yolouno,
)
from .nutrition import (
    ACTIVITY_MULTIPLIERS,
    VIETNAMESE_FOOD_DB,
    compute_daily_macros_from_profile,
    evaluate_4_macro_alerts,
    evaluate_portion_anomaly_equiv,
    format_weight,
    resolve_food_db_key,
)
from .state import (
    gateway_state,
    image_cache,
    save_persisted_history,
    state_lock,
    update_annotated_image_cache,
)


class AutoFoodScanner:
    """Tự động theo dõi khung hình camera khi có thay đổi món ăn và gọi AI nhận diện nền."""

    def __init__(self) -> None:
        self._last_gray: Optional[np.ndarray] = None
        self._last_scan_ts: float = 0.0
        self._force_rescan: bool = True
        self._thread: Optional[threading.Thread] = None

    def request_rescan(self) -> None:
        self._force_rescan = True

    def start(self) -> None:
        if not AUTO_SCAN_ENABLED:
            return
        if self._thread is None or not self._thread.is_alive():
            self._thread = threading.Thread(target=self._loop, daemon=True)
            self._thread.start()

    def _loop(self) -> None:
        time.sleep(2.5)
        while True:
            try:
                if not gateway_state.get("auto_scan_enabled", True):
                    time.sleep(1.0)
                    continue

                now = time.time()
                if (now - self._last_scan_ts) < AUTO_SCAN_INTERVAL_SEC:
                    time.sleep(0.5)
                    continue

                raw_jpg, _ = live_stream_hub.get_latest_frame()
                if not raw_jpg:
                    with state_lock:
                        cur_items = list(gateway_state["current_meal_items"])
                    raw_jpg, bgr_tmp, _c_src = capture_food_frame(cur_items)
                    if bgr_tmp is None:
                        time.sleep(2.5)
                        continue
                else:
                    arr = np.frombuffer(raw_jpg, dtype=np.uint8)
                    bgr_tmp = cv2.imdecode(arr, cv2.IMREAD_COLOR)

                if bgr_tmp is None:
                    time.sleep(1.0)
                    continue

                small_gray = cv2.resize(cv2.cvtColor(bgr_tmp, cv2.COLOR_BGR2GRAY), (64, 48))
                scene_changed = self._force_rescan or (self._last_gray is None)
                if not scene_changed and self._last_gray is not None:
                    mad = float(np.mean(np.abs(small_gray.astype(np.float32) - self._last_gray.astype(np.float32))))
                    if mad >= 5.5:
                        scene_changed = True

                if scene_changed:
                    self._force_rescan = False
                    self._last_gray = small_gray
                    self._last_scan_ts = time.time()
                    run_single_camera_scan(force_publish=False)
                else:
                    time.sleep(0.7)
            except Exception as exc:
                print(f"[AUTO-SCAN] Loop warning: {exc}")
                time.sleep(2.0)


auto_scanner = AutoFoodScanner()


def process_weight_locked_event(
    delta_w: float,
    total_w: float,
    prev_w: float,
    food_hint: Optional[str] = None,
    override_jpeg: Optional[bytes] = None,
    force_add_to_menu: Optional[bool] = None,
) -> Dict[str, Any]:
    with state_lock:
        existing_items = list(gateway_state["current_meal_items"])
        auto_add = gateway_state["auto_add_menu"] if force_add_to_menu is None else force_add_to_menu

    resolved_hint = resolve_food_db_key(food_hint)
    preview_list = list(existing_items)
    if resolved_hint and resolved_hint in VIETNAMESE_FOOD_DB:
        preview_list.append({
            "name": VIETNAMESE_FOOD_DB[resolved_hint]["name"],
            "weight_g": delta_w,
            "plate_color": list(VIETNAMESE_FOOD_DB[resolved_hint]["plate_color"]),
        })
    else:
        seq = ["com_trang", "uc_ga", "bong_cai_xanh", "trung_luoc"]
        fb_k = seq[len(existing_items) % len(seq)]
        preview_list.append({
            "name": VIETNAMESE_FOOD_DB[fb_k]["name"],
            "weight_g": delta_w,
            "plate_color": list(VIETNAMESE_FOOD_DB[fb_k]["plate_color"]),
        })

    raw_jpeg, bgr_img, cam_src = capture_food_frame(preview_list, override_jpeg=override_jpeg)
    if bgr_img is None:
        bgr_img = render_offline_cam_image("ESP32-S3 CAM chưa kết nối")
    image_cache["raw_jpeg"] = raw_jpeg or b""

    item = ai_engine.recognize_added_food(
        jpeg_bytes=raw_jpeg or b"",
        bgr_img=bgr_img,
        delta_w=delta_w,
        existing_items=existing_items,
        food_hint=food_hint,
    )
    item["id"] = int(time.time() * 1000)
    item["added_to_menu"] = bool(auto_add)

    items_for_overlay = existing_items + [item]
    annotated_bytes = annotate_plate_image(bgr_img, items_for_overlay)
    update_annotated_image_cache(annotated_bytes)

    anom_score, is_anom = evaluate_portion_anomaly_equiv(delta_w, item["kcal"])

    with state_lock:
        gateway_state["current_weight_g"] = round(total_w, 1)
        gateway_state["prev_weight_g"] = round(total_w, 1)
        gateway_state["delta_weight_g"] = round(delta_w, 1)
        gateway_state["scale_stable"] = True
        gateway_state["active_food_name"] = item["name"]
        gateway_state["cam_source_used"] = cam_src
        gateway_state["latest_detected_item"] = item
        if not gateway_state["yolouno_online"]:
            gateway_state["anomaly_score"] = anom_score
            gateway_state["is_anomaly"] = is_anom
        if auto_add:
            gateway_state["current_meal_items"].append(item)

    sync_down_to_yolouno(macro_item=item)
    publish_coreiot_telemetry(extra_scale_values={
        "event_type": "ITEM_DETECTED",
        "item_name": item["name"],
        "item_weight_g": item["weight_g"],
        "item_kcal": item["kcal"],
        "item_protein_g": item["protein_g"],
        "item_carbs_g": item["carbs_g"],
        "item_fat_g": item["fat_g"],
    }, include_image=True)
    return item


def confirm_current_meal(meal_label: Optional[str] = None) -> Tuple[bool, Dict[str, Any]]:
    """
    BƯỚC 5 NGHIỆP VỤ: Bấm nút <XÁC NHẬN> bữa ăn
      - Cộng dồn Calo & Macro của các món trên đĩa vào Tiến trình Calo ngày
      - Gọi Gemini AI (N01) sinh lời khuyên dinh dưỡng tiếng Việt
      - Lưu vào Nhật ký bữa ăn (Meal Logs)
      - Bắn gói tin MEAL_CONFIRMED lên CoreIOT để kích hoạt RuleChain (T12, T13) -> Alarm!
    """
    with state_lock:
        items = list(gateway_state["current_meal_items"])
        pending = gateway_state["latest_detected_item"]
        if not items and pending and not pending.get("added_to_menu"):
            items = [pending]

        if not items:
            return False, {"error": "Chưa có món ăn nào trong thực đơn đĩa để xác nhận!"}

        meal_w = round(sum(float(i["weight_g"]) for i in items), 1)
        meal_kcal = round(sum(float(i["kcal"]) for i in items), 1)
        meal_pro = round(sum(float(i["protein_g"]) for i in items), 1)
        meal_carbs = round(sum(float(i["carbs_g"]) for i in items), 1)
        meal_fat = round(sum(float(i["fat_g"]) for i in items), 1)

        gateway_state["daily_totals"]["kcal"] = round(gateway_state["daily_totals"]["kcal"] + meal_kcal, 1)
        gateway_state["daily_totals"]["protein_g"] = round(gateway_state["daily_totals"]["protein_g"] + meal_pro, 1)
        gateway_state["daily_totals"]["carbs_g"] = round(gateway_state["daily_totals"]["carbs_g"] + meal_carbs, 1)
        gateway_state["daily_totals"]["fat_g"] = round(gateway_state["daily_totals"]["fat_g"] + meal_fat, 1)

        now_dt = datetime.datetime.now()
        hour = now_dt.hour
        if not meal_label:
            if hour < 10:
                prefix = "Bữa sáng"
            elif hour < 15:
                prefix = "Bữa trưa"
            elif hour < 18:
                prefix = "Bữa phụ"
            else:
                prefix = "Bữa tối"
            dish_names = " + ".join(dict.fromkeys(i["name"] for i in items))
            meal_title = f"{prefix}: {dish_names}"
        else:
            meal_title = meal_label

        log_entry = {
            "time": now_dt.strftime("%H:%M"),
            "date_str": f"{now_dt.day}/{now_dt.month}/{now_dt.year}",
            "title": meal_title,
            "weight_g": meal_w,
            "kcal": meal_kcal,
            "protein_g": meal_pro,
            "carbs_g": meal_carbs,
            "fat_g": meal_fat,
        }
        gateway_state["meal_logs"].insert(0, log_entry)

        daily_snapshot = dict(gateway_state["daily_totals"])
        goals_snapshot = dict(gateway_state["goals"])
        user_goal = gateway_state["user_goal"]
        discipline = gateway_state["discipline_mode"]

    m_eval = evaluate_4_macro_alerts(daily_snapshot, goals_snapshot)
    over_limit = m_eval["any_over"]
    with state_lock:
        gateway_state["over_calorie_alert"] = m_eval["over_kcal"]
        gateway_state["over_macro_alert"] = over_limit
        gateway_state["exceeded_macros"] = m_eval["exceeded"]

        gateway_state["current_meal_items"] = []
        gateway_state["latest_detected_item"] = None
        gateway_state["prev_weight_g"] = 0.0
        gateway_state["delta_weight_g"] = 0.0
        gateway_state["current_weight_g"] = 0.0
        gateway_state["active_food_name"] = "Đã chốt bữa ăn"
        gateway_state["scan_status"] = "Đã chốt bữa! Đưa món mới vào camera để bắt đầu bữa tiếp theo."

    meal_totals = {
        "weight_g": meal_w,
        "kcal": meal_kcal,
        "protein_g": meal_pro,
        "carbs_g": meal_carbs,
        "fat_g": meal_fat,
    }

    with state_lock:
        user_weight_kg = float(gateway_state["user_profile"].get("weight_kg", DEFAULT_WEIGHT_KG))

    advice = ai_engine.generate_nutrition_advice(
        meal_items=items,
        meal_totals=meal_totals,
        daily_totals=daily_snapshot,
        goals=goals_snapshot,
        user_goal=user_goal,
        discipline_mode=discipline,
        user_weight_kg=user_weight_kg,
    )

    with state_lock:
        gateway_state["ai_advice"] = advice

    empty_bgr = render_offline_cam_image("Đã chốt bữa ăn - Sẵn sàng cho bữa mới")
    update_annotated_image_cache(annotate_plate_image(empty_bgr, []))
    save_persisted_history()
    auto_scanner.request_rescan()

    sync_down_to_yolouno(macro_item={
        "name": "Da chot bua!",
        "weight_g": meal_w,
        "kcal": meal_kcal,
        "carbs_g": meal_carbs,
        "protein_g": meal_pro,
        "fat_g": meal_fat,
    })

    publish_coreiot_telemetry(extra_scale_values={
        "event_type": "MEAL_CONFIRMED",
        "meal_confirmed": True,
        "meal_title": meal_title,
        "meal_weight_g": meal_w,
        "meal_kcal": meal_kcal,
        "meal_protein_g": meal_pro,
        "meal_carbs_g": meal_carbs,
        "meal_fat_g": meal_fat,
        "over_calorie_limit": m_eval["over_kcal"],
        "over_protein_limit": m_eval["over_protein"],
        "over_carbs_limit": m_eval["over_carbs"],
        "over_fat_limit": m_eval["over_fat"],
        "over_macro_limit": over_limit,
        "exceeded_macros": m_eval["exceeded_str"],
        "ai_advice": advice,
    }, include_image=True)

    return True, {
        "meal": log_entry,
        "daily_totals": daily_snapshot,
        "ai_advice": advice,
        "over_limit": over_limit,
        "exceeded_macros": m_eval["exceeded"],
    }


def reset_daily_progress() -> None:
    """Đặt lại tiến trình Calo & 4 Macro ngày về 0 để bắt đầu kịch bản Demo hoặc ngày mới."""
    with state_lock:
        goal_kcal = gateway_state["goals"]["kcal"]
        gateway_state["daily_totals"] = {"kcal": 0.0, "protein_g": 0.0, "carbs_g": 0.0, "fat_g": 0.0}
        gateway_state["meal_logs"] = []
        gateway_state["current_meal_items"] = []
        gateway_state["latest_detected_item"] = None
        gateway_state["current_weight_g"] = 0.0
        gateway_state["prev_weight_g"] = 0.0
        gateway_state["delta_weight_g"] = 0.0
        gateway_state["active_food_name"] = "Đưa món ăn vào camera..."
        gateway_state["scan_status"] = "Đang chờ đưa món ăn vào trước camera..."
        gateway_state["over_calorie_alert"] = False
        gateway_state["over_macro_alert"] = False
        gateway_state["exceeded_macros"] = []
        gateway_state["ai_advice"] = (
            f"Đã đặt lại ngân sách {int(round(goal_kcal)):,} kcal cho ngày mới. "
            "Hãy chiếu món ăn vào camera rồi bấm NHẬN MÓN ĂN để bắt đầu!"
        ).replace(",", ".")

    empty_bgr = render_offline_cam_image("Đã đặt lại ngày mới - Chờ ESP32-S3 CAM")
    update_annotated_image_cache(annotate_plate_image(empty_bgr, []))
    save_persisted_history()
    auto_scanner.request_rescan()
    publish_coreiot_telemetry(extra_scale_values={
        "event_type": "RESET_DAILY_TOTAL",
        "over_calorie_limit": False,
        "over_protein_limit": False,
        "over_carbs_limit": False,
        "over_fat_limit": False,
        "over_macro_limit": False,
        "exceeded_macros": "",
    }, include_image=True)


def set_weight_unit(unit_val: Any) -> str:
    """Đổi đơn vị khối lượng hiển thị ('g' hoặc 'kg') trên cả Gateway lẫn CoreIOT."""
    with state_lock:
        cur_unit = gateway_state.get("weight_unit", "g")
        is_toggle = (
            (
                isinstance(unit_val, dict)
                and (
                    unit_val.get("toggle")
                    or str(unit_val.get("unit", "")).strip().lower() == "toggle"
                )
            )
            or (isinstance(unit_val, str) and unit_val.strip().lower() == "toggle")
        )
        if is_toggle:
            unit = "kg" if cur_unit != "kg" else "g"
        elif isinstance(unit_val, bool):
            unit = "kg" if unit_val else "g"
        elif isinstance(unit_val, dict):
            unit = (
                "kg"
                if str(unit_val.get("unit", "")).strip().lower() == "kg"
                or unit_val.get("kg")
                else "g"
            )
        else:
            s = str(unit_val).strip().lower()
            unit = "kg" if s in ("kg", "true", "1") else "g"
        gateway_state["weight_unit"] = unit
    save_persisted_history()
    sync_down_to_yolouno(cmd_payload={"cmd": "unit", "weight_unit": unit})
    publish_coreiot_attributes()
    publish_coreiot_telemetry()
    return unit


def run_single_camera_scan(force_publish: bool = False) -> Optional[Dict[str, Any]]:
    """
    Quét 1 khung hình từ Camera ESP32/Webcam, nhận diện món ăn (nếu có) và cập nhật pending item.
    Không tự thêm vào thực đơn bữa cho tới khi người dùng bấm NHẬN MÓN ĂN.
    """
    raw_jpeg, _seq = live_stream_hub.get_latest_frame()
    bgr_img = None
    cam_src = gateway_state.get("cam_source_used", "ESP32-S3 CAM")

    if raw_jpeg:
        arr = np.frombuffer(raw_jpeg, dtype=np.uint8)
        bgr_img = cv2.imdecode(arr, cv2.IMREAD_COLOR)

    if bgr_img is None:
        with state_lock:
            existing_items = list(gateway_state["current_meal_items"])
        raw_jpeg, bgr_img, cam_src = capture_food_frame(existing_items)
        if bgr_img is None:
            if force_publish:
                with state_lock:
                    gateway_state["scan_status"] = "Chưa kết nối được ESP32-S3 CAM để quét món."
                publish_coreiot_telemetry()
            return None

    image_cache["raw_jpeg"] = raw_jpeg
    with state_lock:
        existing_items = list(gateway_state["current_meal_items"])
        cur_w = float(gateway_state["current_weight_g"])
        prev_w = float(gateway_state["prev_weight_g"])
        scale_w = (cur_w - prev_w) if existing_items else cur_w
        if scale_w < 15.0:
            scale_w = 0.0

    item = ai_engine.scan_food_from_frame(
        jpeg_bytes=raw_jpeg,
        bgr_img=bgr_img,
        scale_weight_g=scale_w,
        existing_items=existing_items,
    )

    if item is None and scale_w >= 15.0:
        with state_lock:
            espnow_raw = gateway_state.get("espnow_food_id", "")
            espnow_conf = int(gateway_state.get("espnow_food_conf", 0) or 0)
        espnow_key = resolve_food_db_key(espnow_raw)
        if espnow_key and espnow_key in VIETNAMESE_FOOD_DB:
            entry = VIETNAMESE_FOOD_DB[espnow_key]
            final_w = round(scale_w, 1)
            ratio = final_w / 100.0
            item = {
                "id": int(time.time() * 1000),
                "name": entry["name"],
                "weight_g": final_w,
                "confidence": round(max(0.65, espnow_conf / 100.0), 3),
                "bbox_norm": None,
                "kcal": round(entry["kcal_100g"] * ratio, 1),
                "protein_g": round(entry["protein_100g"] * ratio, 1),
                "carbs_g": round(entry["carbs_100g"] * ratio, 1),
                "fat_g": round(entry["fat_100g"] * ratio, 1),
                "plate_color": list(entry["plate_color"]),
                "added_to_menu": False,
                "source": "yolouno_espnow",
            }

    if item is None:
        changed = False
        with state_lock:
            if gateway_state["latest_detected_item"] is not None:
                gateway_state["latest_detected_item"] = None
                changed = True
            gateway_state["delta_weight_g"] = 0.0
            gateway_state["active_food_name"] = "Đưa món ăn vào camera..."
            gateway_state["scan_status"] = "Đưa món ăn vào trước camera để tự nhận diện..."
        update_annotated_image_cache(annotate_plate_image(bgr_img, existing_items))
        if force_publish or changed:
            publish_coreiot_telemetry(include_image=True)
        return None

    items_overlay = existing_items + [item]
    annotated_bytes = annotate_plate_image(bgr_img, items_overlay)
    update_annotated_image_cache(annotated_bytes)
    anom_score, is_anom = evaluate_portion_anomaly_equiv(item["weight_g"], item["kcal"])

    with state_lock:
        unit = gateway_state["weight_unit"]
        gateway_state["latest_detected_item"] = item
        gateway_state["active_food_name"] = item["name"]
        gateway_state["delta_weight_g"] = float(item["weight_g"])
        gateway_state["cam_source_used"] = cam_src
        gateway_state["scan_status"] = (
            f"Đã phát hiện: {item['name']} ({format_weight(item['weight_g'], unit)} • {round(item['kcal'])} kcal) — Bấm NHẬN MÓN ĂN!"
        )
        if not gateway_state["yolouno_online"]:
            gateway_state["anomaly_score"] = anom_score
            gateway_state["is_anomaly"] = is_anom

    sync_down_to_yolouno(macro_item=item)
    publish_coreiot_telemetry(extra_scale_values={
        "event_type": "ITEM_SCANNED",
        "item_name": item["name"],
        "item_weight_g": item["weight_g"],
        "item_kcal": item["kcal"],
    }, include_image=True)
    return item


def accept_pending_food() -> Tuple[bool, Dict[str, Any]]:
    """
    Nút <NHẬN MÓN ĂN>:
      - Lấy món ăn vừa tự nhận diện trước camera (latest_detected_item) thêm vào thực đơn bữa hiện tại.
      - Nếu chưa có pending item -> kích hoạt quét 1 khung hình ngay; có món sẽ nhận luôn.
    """
    with state_lock:
        pending = gateway_state.get("latest_detected_item")

    if pending is None or pending.get("added_to_menu"):
        scanned = run_single_camera_scan(force_publish=True)
        if scanned is None:
            return False, {"error": "Chưa nhận diện được món ăn trước camera. Hãy đưa món ăn rõ vào khung hình!"}
        pending = scanned

    with state_lock:
        pending["added_to_menu"] = True
        gateway_state["current_meal_items"].append(pending)
        total_w = round(sum(float(i["weight_g"]) for i in gateway_state["current_meal_items"]), 1)
        gateway_state["current_weight_g"] = total_w
        gateway_state["prev_weight_g"] = total_w
        gateway_state["delta_weight_g"] = 0.0
        gateway_state["latest_detected_item"] = None
        gateway_state["active_food_name"] = f"Đã nhận: {pending['name']}"
        gateway_state["scan_status"] = "Đã thêm vào thực đơn! Hãy quét món tiếp theo hoặc bấm CHỐT BỮA."

    auto_scanner.request_rescan()
    sync_down_to_yolouno(macro_item=pending)
    publish_coreiot_telemetry(extra_scale_values={
        "event_type": "ITEM_ACCEPTED",
        "item_name": pending["name"],
        "item_weight_g": pending["weight_g"],
        "item_kcal": pending["kcal"],
    }, include_image=True)
    return True, {"item": pending}


def remove_food_from_menu(params: Any = None) -> Tuple[bool, Dict[str, Any]]:
    """
    Nút <XÓA MÓN ĂN>:
      - Xóa món khỏi thực đơn bữa hiện tại (theo id/index nếu có, mặc định xóa món vừa nhận gần nhất).
      - Nếu thực đơn đã trống nhưng có món vừa quét (pending), xóa món đang quét đó để người dùng quét lại.
    """
    removed: Optional[Dict[str, Any]] = None
    after_items: List[Dict[str, Any]] = []

    with state_lock:
        items = gateway_state["current_meal_items"]
        pending = gateway_state.get("latest_detected_item")
        req_id = params.get("id") if isinstance(params, dict) else None
        req_idx = params.get("index") if isinstance(params, dict) else None

        if items:
            if req_id is not None:
                match_idx = next((idx for idx, it in enumerate(items) if it.get("id") == req_id), None)
                if match_idx is None:
                    return False, {"error": "Không tìm thấy món ăn cần xóa!", "items": list(items)}
                removed = items.pop(match_idx)
            elif req_idx is not None and isinstance(req_idx, int) and 0 <= req_idx < len(items):
                removed = items.pop(req_idx)
            else:
                removed = items.pop()

            after_items = list(items)
            new_total_w = round(sum(float(i["weight_g"]) for i in after_items), 1)
            gateway_state["current_weight_g"] = new_total_w
            gateway_state["prev_weight_g"] = new_total_w
            gateway_state["delta_weight_g"] = 0.0
            if after_items:
                gateway_state["active_food_name"] = f"Đã nhận: {after_items[-1]['name']}"
                gateway_state["scan_status"] = f"Đã xóa {removed['name']}. Quét món tiếp theo hoặc bấm CHỐT BỮA."
            else:
                gateway_state["active_food_name"] = "Đưa món ăn vào camera..."
                gateway_state["scan_status"] = f"Đã xóa {removed['name']}. Đưa món ăn mới vào trước camera..."
        elif pending and not pending.get("added_to_menu"):
            removed = dict(pending)
            gateway_state["latest_detected_item"] = None
            gateway_state["current_weight_g"] = 0.0
            gateway_state["prev_weight_g"] = 0.0
            gateway_state["delta_weight_g"] = 0.0
            gateway_state["active_food_name"] = "Đưa món ăn vào camera..."
            gateway_state["scan_status"] = f"Đã bỏ qua {removed['name']}. Đưa món khác vào trước camera..."
            after_items = []
        else:
            return False, {"error": "Chưa có món ăn nào trong thực đơn để xóa!", "items": []}

    off_bgr = render_offline_cam_image()
    update_annotated_image_cache(annotate_plate_image(off_bgr, after_items))
    if after_items:
        sync_down_to_yolouno(macro_item=after_items[-1])
    else:
        sync_down_to_yolouno(macro_item={
            "name": "Da xoa mon",
            "weight_g": 0.0,
            "kcal": 0.0,
            "carbs_g": 0.0,
            "protein_g": 0.0,
            "fat_g": 0.0,
        })
    publish_coreiot_telemetry(extra_scale_values={
        "event_type": "ITEM_REMOVED",
        "removed_food": removed.get("name", ""),
    }, include_image=True)
    return True, {"removed": removed, "items": after_items}


def handle_incoming_yolouno_payload(data: Dict[str, Any]) -> Optional[Dict[str, Any]]:
    """Xử lý gói tin sự kiện và heartbeat từ mạch YoloUNO (qua MQTT hoặc HTTP)."""
    evt = data.get("event", "heartbeat")
    with state_lock:
        gateway_state["yolouno_online"] = True
        gateway_state["yolouno_last_seen"] = time.time()
        if data.get("yolouno_ip"):
            gateway_state["yolouno_ip"] = str(data["yolouno_ip"])
        if data.get("cam_ip") and str(data["cam_ip"]) not in ("", "0.0.0.0"):
            gateway_state["cam_url"] = f"http://{data['cam_ip']}/capture"
        if "battery_pct" in data:
            gateway_state["battery_pct"] = int(data["battery_pct"])
        if "rssi" in data:
            gateway_state["rssi"] = int(data["rssi"])
        if "anomaly_score" in data:
            gateway_state["anomaly_score"] = float(data["anomaly_score"])
        if "is_anomaly" in data:
            gateway_state["is_anomaly"] = bool(data["is_anomaly"])
        if "oled_on" in data:
            gateway_state["oled_on"] = bool(data["oled_on"])
        elif "lcd_on" in data:
            gateway_state["oled_on"] = bool(data["lcd_on"])
        if "food_id" in data:
            raw_fid = str(data.get("food_id") or "").strip()
            if raw_fid.lower() in ("", "none", "empty", "background", "unknown"):
                gateway_state["espnow_food_id"] = ""
                gateway_state["espnow_food_conf"] = 0
            else:
                gateway_state["espnow_food_id"] = raw_fid
                if "food_conf" in data:
                    gateway_state["espnow_food_conf"] = int(data["food_conf"] or 0)

    if evt in ("tare_done", "plate_removed"):
        with state_lock:
            gateway_state["current_weight_g"] = 0.0
            gateway_state["prev_weight_g"] = 0.0
            gateway_state["delta_weight_g"] = 0.0
            gateway_state["active_food_name"] = "Đĩa rỗng (0g)" if evt == "tare_done" else "Đã nhấc đĩa"
            if evt == "tare_done":
                gateway_state["current_meal_items"] = []
                gateway_state["latest_detected_item"] = None
        empty_bgr = render_offline_cam_image("Đĩa rỗng (0g) - Chờ món ăn")
        update_annotated_image_cache(annotate_plate_image(empty_bgr, []))
        publish_coreiot_telemetry(extra_scale_values={"event_type": evt.upper()}, include_image=True)
        return None

    if evt == "weight_locked":
        delta_w = float(data.get("delta_w", 0.0))
        total_w = float(data.get("total_w", delta_w))
        prev_w = float(data.get("prev_w", max(0.0, total_w - delta_w)))
        with state_lock:
            hint = data.get("food_id") or data.get("food_hint") or gateway_state.get("espnow_food_id") or None
        if delta_w >= 15.0:
            return process_weight_locked_event(delta_w=delta_w, total_w=total_w, prev_w=prev_w, food_hint=hint)
        return None

    if "weight_g" in data:
        with state_lock:
            gateway_state["current_weight_g"] = float(data["weight_g"])
            if "stable" in data:
                gateway_state["scale_stable"] = bool(data["stable"])
    publish_coreiot_telemetry()
    return None


def apply_user_profile_update(body: Dict[str, Any]) -> Dict[str, Any]:
    """Cập nhật cân nặng, mục tiêu (Giảm/Giữ/Tăng cân) và tự tính lại Calo + Macro ngày."""
    with state_lock:
        prof = dict(gateway_state["user_profile"])
        if "name" in body and str(body["name"]).strip():
            prof["name"] = str(body["name"]).strip()
        if "weight_kg" in body:
            prof["weight_kg"] = max(25.0, min(250.0, float(body["weight_kg"])))
        if "height_cm" in body:
            prof["height_cm"] = max(100.0, min(230.0, float(body["height_cm"])))
        if "age" in body:
            prof["age"] = max(10, min(100, int(body["age"])))
        if "gender" in body:
            prof["gender"] = "female" if str(body["gender"]).lower() == "female" else "male"
        if "activity" in body and str(body["activity"]).lower() in ACTIVITY_MULTIPLIERS:
            prof["activity"] = str(body["activity"]).lower()
        if "goal" in body and str(body["goal"]).strip() in ("Giảm cân", "Giữ cân", "Tăng cân"):
            prof["goal"] = str(body["goal"]).strip()
        if "auto_calc" in body:
            prof["auto_calc"] = bool(body["auto_calc"])

        calc = compute_daily_macros_from_profile(prof)
        prof["bmr"] = calc["bmr"]
        prof["tdee"] = calc["tdee"]

        if prof.get("auto_calc", True):
            new_goals = calc["goals"]
        else:
            custom = body.get("custom_goals") or body
            new_goals = {
                "kcal": max(800.0, float(custom.get("kcal", calc["goals"]["kcal"]))),
                "protein_g": max(20.0, float(custom.get("protein_g", calc["goals"]["protein_g"]))),
                "carbs_g": max(20.0, float(custom.get("carbs_g", calc["goals"]["carbs_g"]))),
                "fat_g": max(15.0, float(custom.get("fat_g", calc["goals"]["fat_g"]))),
            }

        gateway_state["user_profile"] = prof
        gateway_state["user_goal"] = prof["goal"]
        gateway_state["goals"] = new_goals
        m_eval = evaluate_4_macro_alerts(gateway_state["daily_totals"], new_goals)
        gateway_state["over_calorie_alert"] = m_eval["over_kcal"]
        gateway_state["over_macro_alert"] = m_eval["any_over"]
        gateway_state["exceeded_macros"] = m_eval["exceeded"]
        gateway_state["ai_advice"] = (
            f"Đã cập nhật hồ sơ ({prof['weight_kg']:.1f} kg, mục tiêu {prof['goal']}): "
            f"chỉ tiêu hôm nay là {int(round(new_goals['kcal']))} kcal "
            f"(Đạm {new_goals['protein_g']:.0f}g, Tinh bột {new_goals['carbs_g']:.0f}g, Béo {new_goals['fat_g']:.0f}g)."
        )

    save_persisted_history()
    publish_coreiot_attributes()
    publish_coreiot_telemetry(extra_scale_values={"event_type": "PROFILE_UPDATED"})
    return {"profile": prof, "goals": new_goals}
