# -*- coding: utf-8 -*-
"""Layer 6: Kết nối MQTT CoreIOT Gateway (v1/gateway/*), Local Broker và đồng bộ xuống YoloUNO."""

import datetime
import html
import json
import threading
import time
import unicodedata
from typing import Any, Dict, Optional

import paho.mqtt.client as mqtt
import requests

from .config import (
    COREIOT_GATEWAY_TOKEN,
    COREIOT_HOST,
    COREIOT_PORT,
    DEV_CAM,
    DEV_SCALE,
    LOCAL_MQTT_ENABLED,
    LOCAL_MQTT_HOST,
    LOCAL_MQTT_PORT,
    TOPIC_OLED_UPDATE,
    TOPIC_SCALE_CMD,
    TOPIC_SCALE_EVENT,
    TOPIC_SCALE_TELEMETRY,
    YOLO_MODEL_DISPLAY,
)
from .nutrition import evaluate_4_macro_alerts, format_weight
from .state import gateway_state, image_cache, state_lock

coreiot_mqtt: Optional[mqtt.Client] = None
local_mqtt: Optional[mqtt.Client] = None


def create_mqtt_client(client_id: str) -> mqtt.Client:
    """Tạo client MQTT tương thích cả paho-mqtt 1.6.x lẫn 2.x."""
    if hasattr(mqtt, "CallbackAPIVersion"):
        return mqtt.Client(mqtt.CallbackAPIVersion.VERSION1, client_id=client_id)
    return mqtt.Client(client_id=client_id)


def publish_coreiot_telemetry(
    extra_scale_values: Optional[Dict[str, Any]] = None,
    include_image: bool = False,
) -> None:
    if coreiot_mqtt is None:
        return
    with state_lock:
        if not gateway_state["coreiot_connected"]:
            return
        ts = int(time.time() * 1000)

        def _fmt_dot(n: float) -> str:
            return f"{int(round(n)):,}".replace(",", ".")

        m = evaluate_4_macro_alerts(gateway_state["daily_totals"], gateway_state["goals"])
        cur_kcal = m["cur_kcal"]
        goal_kcal = m["goal_kcal"]
        rem_kcal = m["rem_kcal"]

        unit = gateway_state["weight_unit"]
        calo_progress_str = f"{_fmt_dot(cur_kcal)} / {_fmt_dot(goal_kcal)} kcal"
        calo_status_str = (
            f"VƯỢT NGƯỠNG ({m['exceeded_str']})!"
            if m["any_over"]
            else f"Còn lại: {_fmt_dot(max(0.0, rem_kcal))} kcal"
        )

        menu_items = gateway_state["current_meal_items"]
        if menu_items:
            current_menu_str = ", ".join(
                f"{it['name']} ({format_weight(it['weight_g'], unit)})" for it in menu_items
            )
            current_menu_html = "".join(
                f"<div class='mi'>&bull; {html.escape(str(it['name']))} ({format_weight(it['weight_g'], unit)} &bull; {round(float(it['kcal']))} kcal)</div>"
                for it in menu_items
            )
        else:
            current_menu_str = "Chưa nhận món nào"
            current_menu_html = "<div class='mi-empty'>Chưa nhận món nào vào thực đơn</div>"

        pending = gateway_state.get("latest_detected_item")
        if pending and not pending.get("added_to_menu"):
            pending_food_name = pending["name"]
            pending_food_str = f"{pending['name']} ({format_weight(pending['weight_g'], unit)} • {round(pending['kcal'])} kcal)"
            preview_protein = round(float(pending.get("protein_g", 0.0)), 1)
            preview_carbs = round(float(pending.get("carbs_g", 0.0)), 1)
            preview_fat = round(float(pending.get("fat_g", 0.0)), 1)
            preview_calories = int(round(float(pending.get("kcal", 0.0))))
        else:
            pending_food_name = "Đưa món ăn vào camera..."
            pending_food_str = gateway_state.get("scan_status", "Đang chờ đưa món ăn vào camera...")
            preview_protein = 0
            preview_carbs = 0
            preview_fat = 0
            preview_calories = 0

        oled_on_val = bool(gateway_state["oled_on"])
        oled_on_state = "on" if oled_on_val else "off"
        oled_on_label = "ĐANG BẬT" if oled_on_val else "ĐANG TẮT"

        logs = gateway_state["meal_logs"]
        try:
            _d_iso = datetime.date.fromisoformat(str(gateway_state.get("daily_date", "")))
        except Exception:
            _d_iso = datetime.date.today()
        _fallback_date_str = f"{_d_iso.day}/{_d_iso.month}/{_d_iso.year}"

        def _format_log_line(ml: Dict[str, Any]) -> str:
            d_str = ml.get("date_str") or _fallback_date_str
            return f"- {ml['time']} {d_str}: {ml['title']} ({format_weight(ml['weight_g'], unit)}) | {round(ml['kcal'])} kcal"

        def _fmt_log(idx: int) -> str:
            if idx < len(logs):
                return _format_log_line(logs[idx])
            return "—"

        if logs:
            meal_logs_html = "".join(
                f"<div class='lr'>{html.escape(_format_log_line(ml))}</div>"
                for ml in logs
            )
        else:
            meal_logs_html = "<div class='lr lr-empty'>Chưa có bữa ăn nào được chốt hôm nay</div>"

        cur_w = gateway_state["current_weight_g"]
        delta_w = gateway_state["delta_weight_g"]
        is_anom = bool(gateway_state["is_anomaly"])
        tinyml_badge_str = (
            f"Khẩu phần cao ({gateway_state['anomaly_score']:.2f})"
            if is_anom
            else ("ESP32-CAM ONLINE" if gateway_state["cam_online"] else "ESP32-CAM OFFLINE")
        )

        scale_values: Dict[str, Any] = {
            "current_weight_g": cur_w,
            "delta_weight_g": delta_w,
            "prev_weight_g": gateway_state["prev_weight_g"],
            "weight_unit": unit,
            "weight_unit_kg": (unit == "kg"),
            "cur_weight_str": format_weight(cur_w, unit),
            "delta_weight_str": format_weight(delta_w, unit, signed=True),
            "active_food_name": gateway_state["active_food_name"],
            "pending_food_name": pending_food_name,
            "pending_food_str": pending_food_str,
            "scan_status": gateway_state.get("scan_status", ""),
            "daily_kcal_local": round(cur_kcal, 1),
            "daily_kcal_dot": _fmt_dot(cur_kcal),
            "daily_calorie_goal": goal_kcal,
            "goal_kcal_dot": _fmt_dot(goal_kcal),
            "daily_protein_goal": m["p_goal"],
            "daily_carbs_goal": m["c_goal"],
            "daily_fat_goal": m["f_goal"],
            "user_weight_kg": gateway_state["user_profile"]["weight_kg"],
            "user_goal": f"{gateway_state['user_goal']} ({gateway_state['user_profile']['weight_kg']:.0f} kg)",
            "remaining_kcal": round(rem_kcal, 1),
            "calo_pct": m["calo_pct"],
            "calo_pct_int": m["calo_pct_int"],
            "calo_bar_step": m["calo_step"],
            "calo_bar_cls": f"w{m['calo_step']}",
            "calo_st": m["calo_st"],
            "calo_alert_state": m["overall_state"],
            "calo_alert_badge": m["overall_badge"],
            "calo_alert_title": m["overall_title"],
            "rem_or_over_label": m["rem_label"],
            "rem_or_over_val": m["rem_val"],
            "calo_progress_str": calo_progress_str,
            "calo_status_str": calo_status_str,
            "macro_protein_str": f"{round(m['p_cur'])}g / {round(m['p_goal'])}g",
            "macro_carbs_str": f"{round(m['c_cur'])}g / {round(m['c_goal'])}g",
            "macro_fat_str": f"{round(m['f_cur'])}g / {round(m['f_goal'])}g",
            "p_pct": m["p_pct"],
            "p_step": m["p_step"],
            "p_bar_cls": f"w{m['p_step']}",
            "p_state": m["p_st"],
            "c_pct": m["c_pct"],
            "c_step": m["c_step"],
            "c_bar_cls": f"w{m['c_step']}",
            "c_state": m["c_st"],
            "f_pct": m["f_pct"],
            "f_step": m["f_step"],
            "f_bar_cls": f"w{m['f_step']}",
            "f_state": m["f_st"],
            "over_calorie_limit": m["over_kcal"],
            "over_protein_limit": m["over_protein"],
            "over_carbs_limit": m["over_carbs"],
            "over_fat_limit": m["over_fat"],
            "over_macro_limit": m["any_over"],
            "exceeded_macros": m["exceeded_str"],
            "cam_status_str": f"{gateway_state['cam_source_used']} ({gateway_state['ai_provider']})",
            "ai_provider": gateway_state["ai_provider"],
            "current_menu_str": current_menu_str,
            "current_menu_html": current_menu_html,
            "preview_protein": preview_protein,
            "preview_carbs": preview_carbs,
            "preview_fat": preview_fat,
            "preview_calories": preview_calories,
            "meal_log_1": _fmt_log(0),
            "meal_log_2": _fmt_log(1),
            "meal_log_3": _fmt_log(2),
            "meal_log_4": _fmt_log(3),
            "meal_logs_html": meal_logs_html,
            "daily_protein_g": m["p_cur"],
            "daily_carbs_g": m["c_cur"],
            "daily_fat_g": m["f_cur"],
            "anomaly_score": gateway_state["anomaly_score"],
            "is_anomaly": is_anom,
            "tinyml_state": "anom" if is_anom else "ok",
            "tinyml_badge_str": tinyml_badge_str,
            "battery_pct": gateway_state["battery_pct"],
            "yolouno_ip": gateway_state["yolouno_ip"],
            "oled_on": oled_on_val,
            "oled_on_state": oled_on_state,
            "oled_on_label": oled_on_label,
            "discipline_mode": gateway_state["discipline_mode"],
            "ai_advice": gateway_state["ai_advice"],
            "menu_items_json": json.dumps(gateway_state["current_meal_items"], ensure_ascii=False),
        }
        if extra_scale_values:
            scale_values.update(extra_scale_values)

        cam_values: Dict[str, Any] = {
            "cam_online": gateway_state["cam_online"],
            "cam_source": gateway_state["cam_source_used"],
            "cam_status_str": f"{gateway_state['cam_source_used']} ({gateway_state['ai_provider']})",
            "active_food_name": gateway_state["active_food_name"],
            "pending_food_str": pending_food_str,
            "scan_status": gateway_state.get("scan_status", ""),
            "yolo_inference_ms": gateway_state["yolo_inference_ms"],
            "yolo_ms_str": f"{gateway_state['yolo_inference_ms']:.0f} ms",
            "gpu_device": gateway_state["gpu_device"],
            "gpu_name": gateway_state["gpu_name"],
            "ai_provider": gateway_state["ai_provider"],
        }
        thumb_b64 = image_cache.get("cam_thumb_b64", "")
        if include_image and thumb_b64:
            cam_values["cam_image_b64"] = thumb_b64

    gateway_payload = {
        DEV_SCALE: [{"ts": ts, "values": scale_values}],
        DEV_CAM: [{"ts": ts, "values": cam_values}],
    }
    try:
        coreiot_mqtt.publish("v1/gateway/telemetry", json.dumps(gateway_payload, ensure_ascii=False))
    except Exception as exc:
        print(f"[COREIOT] Publish telemetry error: {exc}")


def publish_coreiot_attributes() -> None:
    if coreiot_mqtt is None:
        return
    with state_lock:
        if not gateway_state["coreiot_connected"]:
            return
        attrs = {
            DEV_SCALE: {
                "local_webserver_ip": gateway_state["yolouno_ip"],
                "weight_unit": gateway_state["weight_unit"],
                "weight_unit_kg": (gateway_state["weight_unit"] == "kg"),
                "daily_calorie_goal": gateway_state["goals"]["kcal"],
                "daily_protein_goal": gateway_state["goals"]["protein_g"],
                "daily_carbs_goal": gateway_state["goals"]["carbs_g"],
                "daily_fat_goal": gateway_state["goals"]["fat_g"],
                "user_weight_kg": gateway_state["user_profile"]["weight_kg"],
                "user_goal": gateway_state["user_goal"],
                "oled_on": gateway_state["oled_on"],
                "discipline_mode": gateway_state["discipline_mode"],
            },
            DEV_CAM: {
                "cam_url": gateway_state["cam_url"],
                "gpu_name": gateway_state["gpu_name"],
                "yolo_model": YOLO_MODEL_DISPLAY,
                "auto_scan_enabled": gateway_state["auto_scan_enabled"],
            },
        }
    try:
        coreiot_mqtt.publish("v1/gateway/attributes", json.dumps(attrs, ensure_ascii=False))
    except Exception as exc:
        print(f"[COREIOT] Publish attributes error: {exc}")


def strip_vietnamese_accents(text: str) -> str:
    """Chuyển tiếng Việt có dấu sang ASCII không dấu để hiển thị chuẩn trên LCD 1602."""
    if not text:
        return ""
    s = str(text).replace("đ", "d").replace("Đ", "D")
    nfd = unicodedata.normalize("NFD", s)
    ascii_chars = [ch for ch in nfd if unicodedata.category(ch) != "Mn" and 0x20 <= ord(ch) <= 0x7E]
    return "".join(ascii_chars).strip()


def sync_down_to_yolouno(
    macro_item: Optional[Dict[str, Any]] = None,
    cmd_payload: Optional[Dict[str, Any]] = None,
) -> None:
    """Đồng bộ ngược xuống mạch YoloUNO qua Local MQTT và HTTP WebServer."""
    with state_lock:
        y_ip = gateway_state["yolouno_ip"]
        daily_kcal = gateway_state["daily_totals"]["kcal"]
        oled_on = gateway_state["oled_on"]
        weight_unit = gateway_state.get("weight_unit", "g")

    if local_mqtt is not None:
        try:
            if macro_item is not None:
                oled_msg = {
                    "food_name": macro_item["name"],
                    "display_name": strip_vietnamese_accents(str(macro_item["name"]))[:16],
                    "kcal": macro_item["kcal"],
                    "carbs": macro_item["carbs_g"],
                    "protein": macro_item["protein_g"],
                    "fat": macro_item["fat_g"],
                    "delta_w": macro_item["weight_g"],
                    "daily_kcal": daily_kcal,
                }
                local_mqtt.publish(TOPIC_OLED_UPDATE, json.dumps(oled_msg, ensure_ascii=False))
            if cmd_payload is not None:
                local_mqtt.publish(TOPIC_SCALE_CMD, json.dumps(cmd_payload, ensure_ascii=False))
        except Exception:
            pass

    def _http_worker() -> None:
        if not y_ip:
            return
        try:
            if cmd_payload and cmd_payload.get("cmd") == "tare":
                requests.get(f"http://{y_ip}/tare", timeout=1.5)
            elif macro_item is not None:
                body = {
                    "food_name": macro_item["name"],
                    "display_name": strip_vietnamese_accents(str(macro_item["name"]))[:16],
                    "kcal": macro_item["kcal"],
                    "carbs": macro_item["carbs_g"],
                    "protein": macro_item["protein_g"],
                    "fat": macro_item["fat_g"],
                    "delta_w": macro_item["weight_g"],
                    "daily_kcal": daily_kcal,
                    "oled_on": oled_on,
                    "weight_unit": weight_unit,
                }
                requests.post(f"http://{y_ip}/update_macro", json=body, timeout=1.5)
            elif cmd_payload and cmd_payload.get("cmd") == "unit":
                u = str(cmd_payload.get("weight_unit", weight_unit)).lower()
                requests.get(f"http://{y_ip}/unit", params={"unit": "kg" if u == "kg" else "g"}, timeout=1.5)
            elif cmd_payload and cmd_payload.get("cmd") == "oled":
                params = {
                    "oled_on": "1" if oled_on else "0",
                    "lcd_on": "1" if oled_on else "0",
                }
                requests.get(f"http://{y_ip}/oled", params=params, timeout=1.5)
        except Exception:
            pass

    threading.Thread(target=_http_worker, daemon=True).start()


def start_mqtt_clients() -> None:
    global coreiot_mqtt, local_mqtt
    from . import meal_service

    # 1. Kết nối tới CoreIOT Gateway MQTT API (T08, T15)
    if COREIOT_GATEWAY_TOKEN and COREIOT_GATEWAY_TOKEN != "YOUR_COREIOT_GATEWAY_ACCESS_TOKEN":
        coreiot_mqtt = create_mqtt_client(f"SmartScale-Gateway-{int(time.time()) % 10000}")
        coreiot_mqtt.username_pw_set(COREIOT_GATEWAY_TOKEN)
        coreiot_mqtt.reconnect_delay_set(min_delay=1, max_delay=5)

        def on_core_connect(client: mqtt.Client, _userdata: Any, _flags: Any, rc: int) -> None:
            if rc == 0:
                print(f"[COREIOT] Connected to {COREIOT_HOST}:{COREIOT_PORT} via Gateway Token!")
                with state_lock:
                    gateway_state["coreiot_connected"] = True
                client.publish("v1/gateway/connect", json.dumps({"device": DEV_SCALE}))
                client.publish("v1/gateway/connect", json.dumps({"device": DEV_CAM}))
                client.subscribe("v1/gateway/rpc")
                client.subscribe("v1/gateway/attributes")
                publish_coreiot_attributes()
                publish_coreiot_telemetry(include_image=True)
            else:
                print(f"[COREIOT] Connection refused (rc={rc}). Check COREIOT_GATEWAY_TOKEN in .env")

        def on_core_disconnect(_client: mqtt.Client, _userdata: Any, _rc: int) -> None:
            with state_lock:
                gateway_state["coreiot_connected"] = False

        def on_core_message(client: mqtt.Client, _userdata: Any, msg: mqtt.MQTTMessage) -> None:
            try:
                payload = json.loads(msg.payload.decode("utf-8"))
                print(f"[COREIOT-RX] {msg.topic}: {payload}")
                if msg.topic == "v1/gateway/rpc":
                    dev_name = payload.get("device", DEV_SCALE)
                    rpc_data = payload.get("data", {})
                    req_id = rpc_data.get("id")
                    method = rpc_data.get("method", "")
                    params = rpc_data.get("params")
                    result: Dict[str, Any] = {"ok": True, "method": method}

                    if method in ("acceptFood", "addFood", "add_item"):
                        ok, res = meal_service.accept_pending_food()
                        result["ok"] = ok
                        result["detail"] = res
                    elif method in ("removeFood", "removeLastFood", "deleteFood", "remove_item"):
                        ok, res = meal_service.remove_food_from_menu(params)
                        result["ok"] = ok
                        result["detail"] = res
                    elif method in ("setWeightUnit", "toggleWeightUnit"):
                        new_unit = meal_service.set_weight_unit(params)
                        result["unit"] = new_unit
                    elif method in ("setOledPower", "toggleOledPower"):
                        with state_lock:
                            if isinstance(params, bool):
                                new_oled = params
                            elif isinstance(params, dict) and "on" in params:
                                new_oled = bool(params["on"])
                            elif isinstance(params, dict) and "oled_on" in params:
                                new_oled = bool(params["oled_on"])
                            else:
                                new_oled = not gateway_state["oled_on"]
                            gateway_state["oled_on"] = new_oled
                        result["oled_on"] = new_oled
                        sync_down_to_yolouno(cmd_payload={"cmd": "oled"})
                    elif method in ("confirmMeal", "confirm_meal"):
                        ok, res = meal_service.confirm_current_meal()
                        result["ok"] = ok
                        result["detail"] = res
                    elif method in ("resetDay", "reset_day", "resetDaily"):
                        meal_service.reset_daily_progress()
                        result["status"] = "reset_done"
                    elif method == "setDisciplineMode":
                        with state_lock:
                            gateway_state["discipline_mode"] = bool(params)
                    elif method == "setUserProfile" and isinstance(params, dict):
                        meal_service.apply_user_profile_update(params)
                    elif method in ("tare", "tareScale"):
                        meal_service.handle_incoming_yolouno_payload({"event": "tare_done"})
                        sync_down_to_yolouno(cmd_payload={"cmd": "tare"})
                        result["status"] = "tare_done"
                    elif method in ("captureCamera", "scanNow", "scan_now"):
                        scanned = meal_service.run_single_camera_scan(force_publish=True)
                        result["ok"] = scanned is not None
                        result["item"] = scanned

                    if req_id is not None:
                        reply = {"device": dev_name, "id": req_id, "data": result}
                        client.publish("v1/gateway/rpc", json.dumps(reply, ensure_ascii=False))
                    publish_coreiot_attributes()
                    publish_coreiot_telemetry()
                elif msg.topic == "v1/gateway/attributes":
                    attr_data = payload.get("data", payload) if isinstance(payload, dict) else {}
                    prof_patch: Dict[str, Any] = {"auto_calc": True}
                    if "user_weight_kg" in attr_data and attr_data["user_weight_kg"] not in (None, ""):
                        prof_patch["weight_kg"] = float(attr_data["user_weight_kg"])
                    if "user_goal" in attr_data and attr_data["user_goal"]:
                        raw_g = str(attr_data["user_goal"]).strip().lower()
                        if "tăng" in raw_g or "tang" in raw_g:
                            prof_patch["goal"] = "Tăng cân"
                        elif "giữ" in raw_g or "giu" in raw_g:
                            prof_patch["goal"] = "Giữ cân"
                        elif "giảm" in raw_g or "giam" in raw_g:
                            prof_patch["goal"] = "Giảm cân"
                    if "height_cm" in attr_data and attr_data["height_cm"] not in (None, ""):
                        prof_patch["height_cm"] = float(attr_data["height_cm"])
                    if len(prof_patch) > 1:
                        print(f"[COREIOT-PROFILE] Updating user profile from Dashboard: {prof_patch}")
                        meal_service.apply_user_profile_update(prof_patch)
            except Exception as exc:
                print(f"[COREIOT-RPC] Error handling message: {exc}")

        coreiot_mqtt.on_connect = on_core_connect
        coreiot_mqtt.on_disconnect = on_core_disconnect
        coreiot_mqtt.on_message = on_core_message
        try:
            coreiot_mqtt.connect_async(COREIOT_HOST, COREIOT_PORT, keepalive=60)
            coreiot_mqtt.loop_start()
        except Exception as exc:
            print(f"[COREIOT] Connect warning: {exc}")
    else:
        print("[COREIOT] Notice: COREIOT_GATEWAY_TOKEN not configured in .env yet (running in Local Gateway mode).")

    # 2. Kết nối tới Local MQTT Broker (Mosquitto trên Laptop nếu đang chạy)
    if LOCAL_MQTT_ENABLED:
        local_mqtt = create_mqtt_client(f"Laptop-Gateway-Local-{int(time.time()) % 10000}")
        local_mqtt.reconnect_delay_set(min_delay=1, max_delay=5)

        def on_local_connect(client: mqtt.Client, _userdata: Any, _flags: Any, rc: int) -> None:
            if rc == 0:
                print(f"[LOCAL-MQTT] Connected to Local Broker {LOCAL_MQTT_HOST}:{LOCAL_MQTT_PORT}")
                with state_lock:
                    gateway_state["local_mqtt_connected"] = True
                client.subscribe(TOPIC_SCALE_EVENT)
                client.subscribe(TOPIC_SCALE_TELEMETRY)

        def on_local_disconnect(_client: mqtt.Client, _userdata: Any, _rc: int) -> None:
            with state_lock:
                gateway_state["local_mqtt_connected"] = False

        def on_local_message(_client: mqtt.Client, _userdata: Any, msg: mqtt.MQTTMessage) -> None:
            try:
                data = json.loads(msg.payload.decode("utf-8"))
                threading.Thread(
                    target=meal_service.handle_incoming_yolouno_payload,
                    args=(data,),
                    daemon=True,
                ).start()
            except Exception as exc:
                print(f"[LOCAL-MQTT] Parse warning: {exc}")

        local_mqtt.on_connect = on_local_connect
        local_mqtt.on_disconnect = on_local_disconnect
        local_mqtt.on_message = on_local_message
        try:
            local_mqtt.connect_async(LOCAL_MQTT_HOST, LOCAL_MQTT_PORT, keepalive=60)
            local_mqtt.loop_start()
        except Exception:
            print("[LOCAL-MQTT] Local Broker not running on 1883 (HTTP sync between YoloUNO <-> Gateway remains active).")
