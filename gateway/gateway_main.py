#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
=============================================================================
SMART NUTRITION SCALE - LAPTOP IOT GATEWAY (ORCHESTRATOR & FACADE)
Các thành phần đã được tách thành từng module rõ ràng trong `gateway/modules/`:
  - config.py        : Biến môi trường, đường dẫn, cấu hình MQTT/AI/Camera
  - nutrition.py     : CSDL món ăn, ánh xạ firmware, BMR/TDEE, cảnh báo 4 Macro
  - imaging.py       : Font tiếng Việt, ảnh chờ offline, vẽ Bounding Box
  - state.py         : Trạng thái toàn cục thread-safe, image_cache, lưu JSON
  - camera.py        : ESP32-CAM HTTP/MJPEG, TinyML /status, Webcam, LiveStreamHub
  - ai_engine.py     : YOLOv11n + Gemini Multimodal + Fallback Offline
  - mqtt_bridge.py   : CoreIOT Gateway MQTT API (telemetry/attributes/RPC) & Local MQTT
  - meal_service.py  : Nghiệp vụ cân ΔW, thực đơn, chốt bữa, AutoFoodScanner
  - serial_bridge.py : Cầu nối USB Serial tùy chọn đọc UART từ node YoloUNO
  - web_app.py       : Flask Webserver & REST API cho Dashboard Local (T10)
=============================================================================
"""

import os
import sys

GATEWAY_DIR = os.path.dirname(os.path.abspath(__file__))
if GATEWAY_DIR not in sys.path:
    sys.path.insert(0, GATEWAY_DIR)

from modules import (  # noqa: E402
    ai_engine as ai_engine_mod,
    camera,
    config,
    imaging,
    meal_service,
    mqtt_bridge,
    nutrition,
    serial_bridge,
    state,
    web_app,
)
from modules.ai_engine import ai_engine  # noqa: E402
from modules.camera import live_stream_hub, network_resync_worker  # noqa: E402
from modules.config import (  # noqa: E402
    DEV_CAM,
    DEV_SCALE,
    GATEWAY_HOST,
    GATEWAY_PORT,
    YOLOUNO_IP,
)
from modules.imaging import annotate_plate_image, render_offline_cam_image  # noqa: E402
from modules.meal_service import (  # noqa: E402
    apply_user_profile_update,
    auto_scanner,
    reset_daily_progress,
)
from modules.mqtt_bridge import (  # noqa: E402
    publish_coreiot_attributes,
    publish_coreiot_telemetry,
    start_mqtt_clients,
)
from modules.nutrition import resolve_food_db_key  # noqa: E402
from modules.serial_bridge import YoloUnoSerialBridge, yolouno_serial_bridge  # noqa: E402
from modules.state import (  # noqa: E402
    gateway_state,
    image_cache,
    load_persisted_history,
    state_lock,
    update_annotated_image_cache,
)
from modules.web_app import app  # noqa: E402

__all__ = [
    "app",
    "ai_engine",
    "ai_engine_mod",
    "annotate_plate_image",
    "apply_user_profile_update",
    "auto_scanner",
    "camera",
    "config",
    "DEV_CAM",
    "DEV_SCALE",
    "GATEWAY_HOST",
    "GATEWAY_PORT",
    "gateway_state",
    "image_cache",
    "imaging",
    "initialize_gateway",
    "live_stream_hub",
    "load_persisted_history",
    "meal_service",
    "mqtt_bridge",
    "nutrition",
    "publish_coreiot_attributes",
    "publish_coreiot_telemetry",
    "render_offline_cam_image",
    "reset_daily_progress",
    "resolve_food_db_key",
    "run_gateway",
    "serial_bridge",
    "state",
    "state_lock",
    "update_annotated_image_cache",
    "web_app",
    "YOLOUNO_IP",
    "YoloUnoSerialBridge",
    "yolouno_serial_bridge",
]


def initialize_gateway() -> None:
    """Khởi tạo lịch sử, ảnh chờ ban đầu, kết nối MQTT và các worker nền."""
    load_persisted_history()
    empty_bgr = render_offline_cam_image()
    update_annotated_image_cache(annotate_plate_image(empty_bgr, []))
    start_mqtt_clients()
    auto_scanner.start()
    yolouno_serial_bridge.start()
    network_resync_worker.start()


def run_gateway() -> None:
    """Khởi chạy hoàn chỉnh Laptop IoT Gateway & Web Dashboard Local."""
    print("=" * 76)
    print(" SMART SCALE & NUTRITION TRACKER - LAPTOP IOT GATEWAY (HK261)")
    print(f" Local Dashboard (T10): http://127.0.0.1:{GATEWAY_PORT}")
    print(f" AI Acceleration (N04): {gateway_state['gpu_name']} ({gateway_state['gpu_device']})")
    print("=" * 76)
    initialize_gateway()
    app.run(host=GATEWAY_HOST, port=GATEWAY_PORT, debug=False, threaded=True)


if __name__ == "__main__":
    run_gateway()
