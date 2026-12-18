# -*- coding: utf-8 -*-
"""Layer 9: Flask Web Application, luồng MJPEG Live và REST API cho Dashboard Local (T10)."""

import base64
import json
import os
import time

from flask import Flask, Response, jsonify, render_template, request
from flask_cors import CORS

from .camera import live_stream_hub
from .config import BASE_DIR
from .imaging import annotate_plate_image, render_offline_cam_image
from .meal_service import (
    accept_pending_food,
    apply_user_profile_update,
    confirm_current_meal,
    handle_incoming_yolouno_payload,
    process_weight_locked_event,
    remove_food_from_menu,
    reset_daily_progress,
    run_single_camera_scan,
    set_weight_unit,
)
from .mqtt_bridge import (
    publish_coreiot_attributes,
    publish_coreiot_telemetry,
    sync_down_to_yolouno,
)
from .state import (
    gateway_state,
    image_cache,
    state_lock,
    update_annotated_image_cache,
)

app = Flask(
    __name__,
    template_folder=os.path.join(BASE_DIR, "templates"),
    static_folder=os.path.join(BASE_DIR, "static"),
)
CORS(app)


@app.route("/")
def index_dashboard() -> str:
    return render_template("dashboard.html")


@app.route("/api/state", methods=["GET"])
def api_get_state() -> Response:
    with state_lock:
        if gateway_state["yolouno_online"] and (time.time() - gateway_state["yolouno_last_seen"] > 15.0):
            gateway_state["yolouno_online"] = False
        snapshot = json.loads(json.dumps(gateway_state, ensure_ascii=False))
    return jsonify(snapshot)


@app.route("/api/camera/stream", methods=["GET"])
def api_camera_stream() -> Response:
    """Luồng MJPEG Live dùng trực tiếp cho Dashboard CoreIOT (qua 127.0.0.1) & Dashboard Local."""
    def _gen():
        seq = -1
        live_stream_hub.register_client()
        try:
            while True:
                frame, seq = live_stream_hub.wait_for_frame(seq, timeout=1.5)
                if not frame:
                    continue
                hdr = (
                    b"--frame\r\n"
                    b"Content-Type: image/jpeg\r\n"
                    b"Content-Length: " + str(len(frame)).encode("ascii") + b"\r\n\r\n"
                )
                yield hdr + frame + b"\r\n"
        except GeneratorExit:
            pass
        finally:
            live_stream_hub.unregister_client()

    return Response(
        _gen(),
        mimetype="multipart/x-mixed-replace; boundary=frame",
        headers={
            "Cache-Control": "no-store, no-cache, must-revalidate, max-age=0",
            "Pragma": "no-cache",
            "Access-Control-Allow-Origin": "*",
            "Access-Control-Allow-Private-Network": "true",
            "Cross-Origin-Resource-Policy": "cross-origin",
        },
    )


@app.route("/api/camera/annotated.jpg", methods=["GET"])
def api_annotated_image() -> Response:
    if not image_cache["annotated_jpeg"]:
        empty_bgr = render_offline_cam_image()
        update_annotated_image_cache(annotate_plate_image(empty_bgr, []))
    return Response(
        image_cache["annotated_jpeg"],
        mimetype="image/jpeg",
        headers={"Cache-Control": "no-store, no-cache, must-revalidate, max-age=0"},
    )


@app.route("/api/scale/event", methods=["POST"])
def api_scale_event() -> Response:
    """Endpoint nhận trực tiếp sự kiện chốt cân ΔW và heartbeat từ mạch YoloUNO qua HTTP."""
    data = request.get_json(force=True, silent=True) or {}
    item = handle_incoming_yolouno_payload(data)
    return jsonify({"ok": True, "item": item})


@app.route("/api/camera/scan_now", methods=["POST"])
def api_camera_scan_now() -> Response:
    """Quét lại ngay 1 khung hình từ Camera ESP32 / Webcam để cập nhật món ăn chờ nhận."""
    item = run_single_camera_scan(force_publish=True)
    if item is None:
        return jsonify({
            "ok": True,
            "has_food": False,
            "message": "Chưa phát hiện món ăn trước camera. Hãy đưa món ăn vào rõ hơn.",
        })
    return jsonify({"ok": True, "has_food": True, "item": item})


@app.route("/api/unit/set", methods=["POST"])
def api_set_weight_unit() -> Response:
    """Đổi đơn vị hiển thị khối lượng giữa gam (g) và kilogram (kg)."""
    body = request.get_json(force=True, silent=True) or {}
    new_unit = set_weight_unit(body.get("unit", "g"))
    return jsonify({"ok": True, "unit": new_unit})


@app.route("/api/simulate/weigh", methods=["POST"])
def api_simulate_weigh() -> Response:
    """
    Bộ giả lập phần cứng thông minh khi test trên Laptop chưa cắm mạch thật:
    Nhận khối lượng món gắp thêm `delta_w` (hoặc tổng cân `total_w`), ảnh WebRTC/Upload (nếu có)
    và gợi ý món ăn, sau đó chạy đúng chu trình 5 bước (ΔW -> YOLOv11/Gemini -> OLED -> CoreIOT).
    """
    body = request.get_json(force=True, silent=True) or {}
    with state_lock:
        prev_w = float(gateway_state["prev_weight_g"])

    if "delta_w" in body and float(body["delta_w"]) > 0:
        delta_w = float(body["delta_w"])
        total_w = prev_w + delta_w
    elif "total_w" in body:
        total_w = float(body["total_w"])
        if total_w < 5.0:
            handle_incoming_yolouno_payload({"event": "plate_removed"})
            return jsonify({"ok": True, "plate_removed": True})
        delta_w = total_w - prev_w
    else:
        delta_w = 120.0
        total_w = prev_w + delta_w

    if delta_w < 15.0:
        return jsonify({
            "ok": False,
            "error": f"Độ tăng khối lượng ΔW = {delta_w:.1f}g (< 15g) nên hệ thống chưa chốt món mới.",
        }), 400

    food_hint = body.get("food_hint")
    override_jpeg = None
    if body.get("image_base64"):
        b64_str = str(body["image_base64"]).split(",")[-1]
        try:
            override_jpeg = base64.b64decode(b64_str)
        except Exception:
            override_jpeg = None

    force_add = body.get("auto_add")
    item = process_weight_locked_event(
        delta_w=delta_w,
        total_w=total_w,
        prev_w=prev_w,
        food_hint=food_hint,
        override_jpeg=override_jpeg,
        force_add_to_menu=force_add,
    )
    return jsonify({"ok": True, "item": item})


@app.route("/api/meal/accept_food", methods=["POST"])
def api_meal_accept_food() -> Response:
    """Nút <NHẬN MÓN ĂN>: Thêm món vừa nhận diện trước camera vào thực đơn bữa hiện tại."""
    ok, result = accept_pending_food()
    return jsonify({"ok": ok, **result}), (200 if ok else 400)


@app.route("/api/meal/add_item", methods=["POST"])
def api_meal_add_item() -> Response:
    """Alias cho <NHẬN MÓN ĂN> hoặc thêm món giả lập kèm delta_w."""
    body = request.get_json(force=True, silent=True) or {}
    if body.get("delta_w"):
        return api_simulate_weigh()
    ok, result = accept_pending_food()
    return jsonify({"ok": ok, **result}), (200 if ok else 400)


@app.route("/api/meal/remove_item", methods=["POST"])
def api_meal_remove_item() -> Response:
    body = request.get_json(force=True, silent=True) or {}
    ok, res = remove_food_from_menu(body)
    return jsonify({"ok": ok, **res})


@app.route("/api/meal/confirm", methods=["POST"])
def api_meal_confirm() -> Response:
    """Nút <XÁC NHẬN> chốt bữa ăn trên Dashboard."""
    body = request.get_json(force=True, silent=True) or {}
    ok, result = confirm_current_meal(meal_label=body.get("meal_label"))
    return jsonify({"ok": ok, **result}), (200 if ok else 400)


@app.route("/api/meal/reset_day", methods=["POST"])
def api_meal_reset_day() -> Response:
    """Đặt lại tiến trình Calo ngày về 0 để bắt đầu kịch bản Demo mới."""
    reset_daily_progress()
    return jsonify({"ok": True})


@app.route("/api/user/profile", methods=["POST"])
def api_update_user_profile() -> Response:
    """Endpoint cập nhật cân nặng & mục tiêu người dùng từ Dashboard Web."""
    body = request.get_json(force=True, silent=True) or {}
    res = apply_user_profile_update(body)
    return jsonify({"ok": True, **res})


@app.route("/api/oled/control", methods=["POST"])
def api_oled_control() -> Response:
    """Điều khiển 3 công tắc OLED Local (Hiện/ẩn macro, Dark mode, Bật/tắt OLED) & Chế độ Kỷ luật."""
    body = request.get_json(force=True, silent=True) or {}
    with state_lock:
        if "oled_on" in body:
            gateway_state["oled_on"] = bool(body["oled_on"])
        if "discipline_mode" in body:
            gateway_state["discipline_mode"] = bool(body["discipline_mode"])
        if "auto_add_menu" in body:
            gateway_state["auto_add_menu"] = bool(body["auto_add_menu"])
        if "user_goal" in body:
            gateway_state["user_goal"] = str(body["user_goal"])
        if "auto_scan_enabled" in body:
            gateway_state["auto_scan_enabled"] = bool(body["auto_scan_enabled"])
        if "weight_unit" in body:
            gateway_state["weight_unit"] = "kg" if str(body["weight_unit"]).lower() == "kg" else "g"
        if "yolouno_ip" in body and str(body["yolouno_ip"]).strip():
            gateway_state["yolouno_ip"] = str(body["yolouno_ip"]).strip()
        if "cam_url" in body and str(body["cam_url"]).strip():
            gateway_state["cam_url"] = str(body["cam_url"]).strip()

        cmd = {
            "cmd": "oled",
            "oled_on": gateway_state["oled_on"],
        }

    sync_down_to_yolouno(cmd_payload=cmd)
    if "weight_unit" in body:
        sync_down_to_yolouno(cmd_payload={"cmd": "unit", "weight_unit": gateway_state["weight_unit"]})
    publish_coreiot_attributes()
    publish_coreiot_telemetry()
    return jsonify({"ok": True, "oled": cmd})
