# -*- coding: utf-8 -*-
"""Layer 8: Cầu nối USB Serial tùy chọn đọc log UART từ node firmware/yolouno."""

import re
import threading
import time
from typing import Any, Dict, Optional

from .config import YOLOUNO_SERIAL_BAUD, YOLOUNO_SERIAL_PORT
from .meal_service import handle_incoming_yolouno_payload, process_weight_locked_event
from .mqtt_bridge import publish_coreiot_attributes, publish_coreiot_telemetry
from .state import gateway_state, state_lock


class YoloUnoSerialBridge:
    """
    Đọc log UART từ node YoloUNO (firmware/yolouno/src/*) khi nối qua cáp USB
    (kích hoạt bằng biến môi trường YOLOUNO_SERIAL_PORT, ví dụ COM3).
    """

    _RE_WEIGHT = re.compile(r"KL:\s*(-?\d+(?:\.\d+)?)\s*g")
    _RE_FOOD = re.compile(r"Mon='([^']+)'\s*\((\d+)%\)")
    _RE_IP = re.compile(r"IP=(\d+\.\d+\.\d+\.\d+)")
    _RE_STATUS_IP = re.compile(r"\([^|]+\|\s*(\d+\.\d+\.\d+\.\d+)\s*\|\s*CH=")
    _RE_BTN_LCD = re.compile(r"\[BTN1\]\s*LCD\s*->\s*(MO|TAT)")
    _RE_BTN_TARE = re.compile(r"\[BTN2\]\s*Yeu cau tru bi")
    _RE_TARE_DONE = re.compile(r"Tru bi thanh cong!")

    def __init__(self, port: str = YOLOUNO_SERIAL_PORT, baudrate: int = YOLOUNO_SERIAL_BAUD) -> None:
        self.port = port.strip()
        self.baudrate = baudrate
        self.last_food_id: Optional[str] = None
        self.last_food_conf: int = 0
        self._candidate_w: Optional[float] = None
        self._candidate_since: float = 0.0
        self._last_locked_w: float = 0.0
        self._below_5g_since: float = 0.0
        self._thread: Optional[threading.Thread] = None

    def start(self) -> None:
        if not self.port:
            return
        try:
            import serial  # noqa: F401
        except ImportError:
            print(f"[SERIAL-BRIDGE] YOLOUNO_SERIAL_PORT='{self.port}' set, but pyserial is not installed (skipping).")
            return
        if self._thread is None or not self._thread.is_alive():
            self._thread = threading.Thread(target=self._loop, daemon=True)
            self._thread.start()

    def parse_serial_line(
        self,
        line: str,
        now_ts: Optional[float] = None,
        dispatch_async: bool = True,
    ) -> Optional[Dict[str, Any]]:
        """Phân tích 1 dòng log ESP-IDF từ firmware/yolouno và đồng bộ vào gateway_state."""
        if not line:
            return None
        now = time.time() if now_ts is None else now_ts

        m_food = self._RE_FOOD.search(line)
        if m_food:
            raw_food = m_food.group(1).strip()
            conf = int(m_food.group(2))
            if raw_food.lower() in ("none", "empty", "background", "unknown", ""):
                self.last_food_id = None
                self.last_food_conf = 0
            else:
                self.last_food_id = raw_food
                self.last_food_conf = conf
            with state_lock:
                gateway_state["yolouno_online"] = True
                gateway_state["yolouno_last_seen"] = now
                gateway_state["espnow_food_id"] = self.last_food_id or ""
                gateway_state["espnow_food_conf"] = self.last_food_conf
            return {"type": "food", "food_id": self.last_food_id, "confidence": conf}

        m_ip = self._RE_IP.search(line) or self._RE_STATUS_IP.search(line)
        if m_ip:
            ip_str = m_ip.group(1)
            with state_lock:
                gateway_state["yolouno_ip"] = ip_str
                gateway_state["yolouno_online"] = True
                gateway_state["yolouno_last_seen"] = now
            return {"type": "ip", "ip": ip_str}

        m_lcd = self._RE_BTN_LCD.search(line)
        if m_lcd:
            oled_on = (m_lcd.group(1) == "MO")
            with state_lock:
                gateway_state["oled_on"] = oled_on
                gateway_state["yolouno_online"] = True
                gateway_state["yolouno_last_seen"] = now
            publish_coreiot_attributes()
            publish_coreiot_telemetry()
            return {"type": "lcd", "oled_on": oled_on}

        if self._RE_BTN_TARE.search(line):
            self._candidate_w = None
            self._candidate_since = 0.0
            self._last_locked_w = 0.0
            self._below_5g_since = 0.0
            handle_incoming_yolouno_payload({"event": "tare_done"})
            return {"type": "tare"}

        if self._RE_TARE_DONE.search(line):
            with state_lock:
                has_active_weight = (
                    float(gateway_state["current_weight_g"]) != 0.0
                    or bool(gateway_state["current_meal_items"])
                )
            if has_active_weight:
                self._candidate_w = None
                self._candidate_since = 0.0
                self._last_locked_w = 0.0
                self._below_5g_since = 0.0
                handle_incoming_yolouno_payload({"event": "tare_done"})
                return {"type": "tare"}
            return None

        m_weight = self._RE_WEIGHT.search(line)
        if m_weight:
            weight_g = float(m_weight.group(1))
            locked_payload: Optional[Dict[str, Any]] = None
            plate_removed = False

            with state_lock:
                prev_w = float(gateway_state["prev_weight_g"])
                gateway_state["current_weight_g"] = round(weight_g, 1)
                gateway_state["yolouno_online"] = True
                gateway_state["yolouno_last_seen"] = now

                if weight_g < 5.0:
                    self._candidate_w = None
                    self._candidate_since = 0.0
                    gateway_state["scale_stable"] = True
                    if prev_w >= 15.0:
                        if self._below_5g_since == 0.0:
                            self._below_5g_since = now
                        elif (now - self._below_5g_since) >= 1.0:
                            plate_removed = True
                            self._below_5g_since = 0.0
                            self._last_locked_w = 0.0
                else:
                    self._below_5g_since = 0.0
                    delta_w = weight_g - prev_w
                    if delta_w >= 15.0:
                        if self._candidate_w is None or abs(weight_g - self._candidate_w) > 2.0:
                            self._candidate_w = weight_g
                            self._candidate_since = now
                            gateway_state["scale_stable"] = False
                        elif (now - self._candidate_since) >= 1.5 and abs(weight_g - self._last_locked_w) > 5.0:
                            self._last_locked_w = weight_g
                            self._candidate_w = None
                            gateway_state["scale_stable"] = True
                            locked_payload = {
                                "delta_w": round(delta_w, 1),
                                "total_w": round(weight_g, 1),
                                "prev_w": round(prev_w, 1),
                                "food_hint": self.last_food_id,
                            }
                    else:
                        self._candidate_w = None
                        self._candidate_since = 0.0
                        gateway_state["scale_stable"] = True

            if plate_removed:
                handle_incoming_yolouno_payload({"event": "plate_removed"})
            elif locked_payload is not None:
                if dispatch_async:
                    threading.Thread(
                        target=process_weight_locked_event,
                        kwargs=locked_payload,
                        daemon=True,
                    ).start()
                else:
                    process_weight_locked_event(**locked_payload)
            return {
                "type": "weight",
                "weight_g": round(weight_g, 1),
                "locked": locked_payload is not None,
                "plate_removed": plate_removed,
            }

        return None

    def _loop(self) -> None:
        import serial
        while True:
            try:
                print(f"[SERIAL-BRIDGE] Connecting to YoloUNO on {self.port} @ {self.baudrate}...")
                with serial.Serial(self.port, self.baudrate, timeout=1.0) as ser:
                    print(f"[SERIAL-BRIDGE] Connected to {self.port}!")
                    while True:
                        raw = ser.readline()
                        if not raw:
                            continue
                        line = raw.decode("utf-8", errors="ignore").strip()
                        if line:
                            self.parse_serial_line(line)
            except Exception as exc:
                print(f"[SERIAL-BRIDGE] Serial error ({exc}), retrying in 3s...")
                time.sleep(3.0)


yolouno_serial_bridge = YoloUnoSerialBridge()
