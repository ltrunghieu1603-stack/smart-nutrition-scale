# -*- coding: utf-8 -*-
"""Layer 0: Cấu hình biến môi trường, đường dẫn và hằng số hệ thống."""

import os

from dotenv import load_dotenv

# Thư mục gốc của gateway (gateway/)
BASE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA_DIR = os.path.join(BASE_DIR, "data")
os.makedirs(DATA_DIR, exist_ok=True)
load_dotenv(os.path.join(BASE_DIR, ".env"))

# Cấu hình Flask server
GATEWAY_HOST = os.getenv("GATEWAY_HOST", "0.0.0.0")
GATEWAY_PORT = int(os.getenv("GATEWAY_PORT", "5000"))

# Cấu hình CoreIOT Cloud MQTT (Gateway API v1/gateway/*)
COREIOT_HOST = os.getenv("COREIOT_HOST", "app.coreiot.io")
COREIOT_PORT = int(os.getenv("COREIOT_PORT", "1883"))
COREIOT_GATEWAY_TOKEN = os.getenv("COREIOT_GATEWAY_TOKEN", "").strip()

# Cấu hình Local MQTT Broker (Mosquitto tùy chọn)
LOCAL_MQTT_ENABLED = os.getenv("LOCAL_MQTT_ENABLED", "true").lower() == "true"
LOCAL_MQTT_HOST = os.getenv("LOCAL_MQTT_HOST", "127.0.0.1")
LOCAL_MQTT_PORT = int(os.getenv("LOCAL_MQTT_PORT", "1883"))

# Cấu hình node YoloUNO (HTTP / Local MQTT / USB Serial Bridge)
YOLOUNO_IP = os.getenv("YOLOUNO_IP", "192.168.1.15").strip()
YOLOUNO_SERIAL_PORT = os.getenv("YOLOUNO_SERIAL_PORT", "").strip()
YOLOUNO_SERIAL_BAUD = int(os.getenv("YOLOUNO_SERIAL_BAUD", "115200"))

# Cấu hình Camera ESP32-S3 CAM & Auto-Scan
ESP32_CAM_URL = os.getenv("ESP32_CAM_URL", "http://192.168.1.50/capture").strip()
CAMERA_SOURCE_MODE = os.getenv("CAMERA_SOURCE_MODE", "esp32").strip().lower()
AUTO_SCAN_ENABLED = os.getenv("AUTO_SCAN_ENABLED", "true").strip().lower() == "true"
AUTO_SCAN_INTERVAL_SEC = max(2.0, float(os.getenv("AUTO_SCAN_INTERVAL_SEC", "4.0")))
AUTO_RESYNC_ENABLED = os.getenv("AUTO_RESYNC_ENABLED", "true").strip().lower() == "true"

# Đường dẫn model YOLOv11n (ưu tiên file cục bộ trong gateway/ hoặc root repo)
_RAW_YOLO_MODEL_PATH = os.getenv("YOLO_MODEL_PATH", "yolo11n.pt").strip()
if not os.path.isabs(_RAW_YOLO_MODEL_PATH) and not os.path.exists(_RAW_YOLO_MODEL_PATH):
    _cand_gw = os.path.join(BASE_DIR, _RAW_YOLO_MODEL_PATH)
    _cand_root = os.path.join(os.path.dirname(BASE_DIR), _RAW_YOLO_MODEL_PATH)
    if os.path.exists(_cand_gw):
        YOLO_MODEL_PATH = _cand_gw
    elif os.path.exists(_cand_root):
        YOLO_MODEL_PATH = _cand_root
    else:
        YOLO_MODEL_PATH = _RAW_YOLO_MODEL_PATH
else:
    YOLO_MODEL_PATH = _RAW_YOLO_MODEL_PATH
YOLO_MODEL_DISPLAY = os.path.basename(_RAW_YOLO_MODEL_PATH) or _RAW_YOLO_MODEL_PATH

# Cấu hình Google Gemini AI
GEMINI_API_KEY = os.getenv("GEMINI_API_KEY", "").strip()
GEMINI_MODEL = os.getenv("GEMINI_MODEL", "gemini-3.5-flash-lite").strip()

# Hồ sơ dinh dưỡng mặc định
DEFAULT_WEIGHT_KG = 60.0
DEFAULT_USER_GOAL = os.getenv("USER_GOAL_MODE", "Giảm cân")

# Định danh 2 thiết bị con quản lý bởi IoT Gateway trên CoreIOT (T15)
DEV_SCALE = "YoloUNO_Scale"
DEV_CAM = "ESP32S3_Cam"

# Topics MQTT nội bộ giữa YoloUNO và Laptop Gateway
TOPIC_SCALE_TELEMETRY = "smartscale/yolouno/telemetry"
TOPIC_SCALE_EVENT = "smartscale/yolouno/event"
TOPIC_OLED_UPDATE = "smartscale/yolouno/oled_update"
TOPIC_SCALE_CMD = "smartscale/yolouno/cmd"

HISTORY_FILE = os.path.join(DATA_DIR, "meal_history.json")
