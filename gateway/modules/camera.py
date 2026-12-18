# -*- coding: utf-8 -*-
"""Layer 4: Thu nhận khung hình ESP32-S3 CAM, đọc trạng thái TinyML /status, Webcam fallback & LiveStreamHub."""

import concurrent.futures
import re
import socket
import threading
import time
from typing import Any, Dict, List, Optional, Tuple
from urllib.parse import urlparse

import cv2
import numpy as np
import requests

from .config import AUTO_RESYNC_ENABLED, CAMERA_SOURCE_MODE, GATEWAY_PORT
from .imaging import annotate_plate_image, render_offline_cam_image
from .state import gateway_state, image_cache, state_lock


def fetch_esp32_cam_tinyml_status() -> Optional[Tuple[str, str, float]]:
    """Đọc kết quả suy luận TinyML trực tiếp trên node firmware/esp32 qua endpoint GET /status."""
    with state_lock:
        cam_url = gateway_state["cam_url"]
    if not cam_url:
        return None
    try:
        parsed = urlparse(cam_url)
        scheme = parsed.scheme or "http"
        host = parsed.hostname or ""
        if not host:
            return None
        status_url = f"{scheme}://{host}/status"
        resp = requests.get(status_url, timeout=1.0)
        if resp.status_code != 200:
            return None
        data = resp.json()
        if not data.get("cam_ok", False):
            return None

        with state_lock:
            gateway_state["cam_online"] = True
            rssi_val = int(data.get("rssi", 0) or 0)
            if rssi_val != 0:
                gateway_state["rssi"] = rssi_val

        if ("tinyml_active" in data and not bool(data["tinyml_active"])) or (
            "food_valid" in data and not bool(data["food_valid"])
        ):
            with state_lock:
                gateway_state["cam_tinyml_food"] = ""
                gateway_state["cam_tinyml_conf"] = 0.0
            return None

        conf = float(data.get("food_confidence", 0.0))
        food_key = str(data.get("food_key", "")).strip()
        food_name = str(data.get("food_name", "")).strip()
        if conf < 0.65:
            return None
        if not food_name and not food_key:
            return None
        if food_name.lower() in ("chua dat mon", "chua nhan dien", "none", "empty", "background", "unknown"):
            return None
        chosen = food_key or food_name
        with state_lock:
            gateway_state["cam_tinyml_food"] = chosen
            gateway_state["cam_tinyml_conf"] = round(conf, 3)
        return chosen, food_name, round(conf, 3)
    except Exception:
        return None


def capture_webcam_frame() -> Tuple[Optional[bytes], Optional[np.ndarray]]:
    """Đọc 1 khung hình từ Webcam Laptop khi CAMERA_SOURCE_MODE là 'webcam' hoặc 'auto'."""
    cap = None
    try:
        cap = cv2.VideoCapture(0)
        if not cap or not cap.isOpened():
            return None, None
        ret, frame = cap.read()
        if not ret or frame is None:
            return None, None
        ok, enc = cv2.imencode(".jpg", frame, [int(cv2.IMWRITE_JPEG_QUALITY), 85])
        if not ok:
            return None, None
        return enc.tobytes(), frame
    except Exception:
        return None, None
    finally:
        if cap is not None:
            try:
                cap.release()
            except Exception:
                pass


def capture_food_frame(
    current_items_preview: List[Dict[str, Any]],
    override_jpeg: Optional[bytes] = None,
) -> Tuple[Optional[bytes], Optional[np.ndarray], str]:
    """Lấy khung hình JPEG/BGR từ ảnh upload test, ESP32-S3 CAM hoặc Webcam fallback."""
    if override_jpeg:
        arr = np.frombuffer(override_jpeg, dtype=np.uint8)
        img = cv2.imdecode(arr, cv2.IMREAD_COLOR)
        if img is not None:
            return override_jpeg, img, "Upload Test Image"

    if CAMERA_SOURCE_MODE == "webcam":
        wb_jpg, wb_img = capture_webcam_frame()
        if wb_img is not None and wb_jpg is not None:
            with state_lock:
                gateway_state["cam_online"] = True
            return wb_jpg, wb_img, "Laptop Webcam"

    with state_lock:
        cam_url = gateway_state["cam_url"]

    if cam_url and CAMERA_SOURCE_MODE != "webcam":
        try:
            resp = requests.get(cam_url, timeout=2.2)
            if resp.status_code == 200 and len(resp.content) > 1000:
                arr = np.frombuffer(resp.content, dtype=np.uint8)
                img = cv2.imdecode(arr, cv2.IMREAD_COLOR)
                if img is not None:
                    with state_lock:
                        gateway_state["cam_online"] = True
                    return resp.content, img, "ESP32-S3 CAM (HTTP)"
        except Exception:
            with state_lock:
                gateway_state["cam_online"] = False

    if CAMERA_SOURCE_MODE == "auto":
        wb_jpg, wb_img = capture_webcam_frame()
        if wb_img is not None and wb_jpg is not None:
            with state_lock:
                gateway_state["cam_online"] = True
            return wb_jpg, wb_img, "Laptop Webcam (Fallback)"

    return None, None, "ESP32-S3 CAM Offline"


class LiveStreamHub:
    """
    Mở duy nhất 1 kết nối tới ESP32-S3 CAM (:81/stream, fallback /capture hoặc Webcam)
    và phát lại (fan-out) cho nhiều trình duyệt mở Dashboard CoreIOT / Local cùng lúc.
    """

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._cond = threading.Condition(self._lock)
        self._active_clients = 0
        self._last_client_ts = 0.0
        self._reader_thread: Optional[threading.Thread] = None
        self._latest_frame: bytes = b""
        self._frame_seq: int = 0
        self._fps_count: int = 0
        self._fps_t0: float = time.time()

    def register_client(self) -> None:
        with self._lock:
            self._active_clients += 1
            self._last_client_ts = time.time()
            if self._reader_thread is None or not self._reader_thread.is_alive():
                self._reader_thread = threading.Thread(target=self._reader_loop, daemon=True)
                self._reader_thread.start()

    def unregister_client(self) -> None:
        with self._lock:
            self._active_clients = max(0, self._active_clients - 1)
            self._last_client_ts = time.time()

    def _should_keep_running(self) -> bool:
        with self._lock:
            if self._active_clients > 0:
                return True
            return (time.time() - self._last_client_ts) < 10.0

    def _publish(self, jpeg_bytes: bytes, source_label: str, online: bool = True) -> None:
        now = time.time()
        with self._lock:
            self._latest_frame = jpeg_bytes
            self._frame_seq += 1
            self._fps_count += 1
            dt = now - self._fps_t0
            fps_val = None
            if dt >= 1.5:
                fps_val = round(self._fps_count / dt, 1)
                self._fps_count = 0
                self._fps_t0 = now
            self._cond.notify_all()

        with state_lock:
            if online:
                gateway_state["cam_online"] = True
                gateway_state["cam_source_used"] = source_label
            if fps_val is not None:
                gateway_state["cam_fps"] = fps_val

    def get_latest_frame(self) -> Tuple[bytes, int]:
        with self._lock:
            return self._latest_frame, self._frame_seq

    def wait_for_frame(self, last_seq: int, timeout: float = 3.0) -> Tuple[bytes, int]:
        with self._cond:
            if self._frame_seq == last_seq:
                self._cond.wait(timeout=timeout)
            return self._latest_frame, self._frame_seq

    @staticmethod
    def _derive_esp32_urls(cam_url: str) -> Tuple[str, str]:
        parsed = urlparse(cam_url)
        scheme = parsed.scheme or "http"
        host = parsed.hostname or ""
        if not host:
            return "", ""
        if parsed.port == 81 or "/stream" in (parsed.path or ""):
            stream_url = cam_url
            preview_url = f"{scheme}://{host}/capture?live=1&preview=1"
        else:
            stream_url = f"{scheme}://{host}:81/stream"
            sep = "&" if "?" in cam_url else "?"
            preview_url = f"{cam_url}{sep}live=1&preview=1"
        return stream_url, preview_url

    @staticmethod
    def _extract_mjpeg_frame(buf: bytearray) -> Optional[bytes]:
        """Tách đúng 1 frame JPEG hoàn chỉnh (ưu tiên Content-Length, fallback SOI..EOI)."""
        while True:
            if len(buf) > 524288:
                buf.clear()
                return None

            hdr_end = buf.find(b"\r\n\r\n")
            if hdr_end >= 0 and hdr_end < 512:
                m_len = re.search(rb"content-length:\s*(\d+)", bytes(buf[:hdr_end]), re.IGNORECASE)
                if m_len:
                    clen = int(m_len.group(1))
                    body_start = hdr_end + 4
                    body_end = body_start + clen
                    if clen <= 0 or clen > 450000:
                        del buf[:body_start]
                        continue
                    if len(buf) < body_end:
                        return None
                    frame = bytes(buf[body_start:body_end])
                    del buf[:body_end]
                    if len(frame) > 500 and frame.startswith(b"\xff\xd8") and frame.endswith(b"\xff\xd9"):
                        return frame
                    continue

            start = buf.find(b"\xff\xd8")
            if start < 0:
                if len(buf) > 131072:
                    buf.clear()
                return None
            if start > 0:
                del buf[:start]
            end = buf.find(b"\xff\xd9", 2)
            if end < 0:
                return None
            frame = bytes(buf[: end + 2])
            del buf[: end + 2]
            if len(frame) > 500:
                return frame

    def _stream_esp32_mjpeg(self, stream_url: str, orig_cam_url: str) -> bool:
        got_any = False
        try:
            with requests.get(stream_url, stream=True, timeout=(3.0, 6.0)) as resp:
                if resp.status_code != 200:
                    return False
                buf = bytearray()
                for chunk in resp.iter_content(chunk_size=4096):
                    if not self._should_keep_running():
                        return True
                    with state_lock:
                        if gateway_state["cam_url"] != orig_cam_url:
                            return True
                    if not chunk:
                        continue
                    buf.extend(chunk)
                    while True:
                        frame = self._extract_mjpeg_frame(buf)
                        if frame is None:
                            break
                        got_any = True
                        self._publish(frame, "ESP32-S3 CAM (MJPEG Live)", online=True)
        except Exception:
            pass
        return got_any

    def _poll_esp32_capture(self, preview_url: str, orig_cam_url: str) -> bool:
        got_any = False
        session = requests.Session()
        start_ts = time.time()
        try:
            while self._should_keep_running() and (time.time() - start_ts < 15.0):
                with state_lock:
                    if gateway_state["cam_url"] != orig_cam_url:
                        return True
                resp = session.get(preview_url, timeout=2.0)
                if resp.status_code == 200 and len(resp.content) > 500 and resp.content.startswith(b"\xff\xd8"):
                    got_any = True
                    self._publish(resp.content, "ESP32-S3 CAM (HTTP Live)", online=True)
                else:
                    break
        except Exception:
            pass
        finally:
            session.close()
        return got_any

    def _stream_webcam_loop(self) -> bool:
        got_any = False
        cap = None
        try:
            cap = cv2.VideoCapture(0)
            if not cap or not cap.isOpened():
                return False
            while self._should_keep_running():
                ret, frame = cap.read()
                if not ret or frame is None:
                    break
                ok, enc = cv2.imencode(".jpg", frame, [int(cv2.IMWRITE_JPEG_QUALITY), 80])
                if ok:
                    got_any = True
                    self._publish(enc.tobytes(), "Laptop Webcam (Live)", online=True)
                time.sleep(0.06)
        except Exception:
            pass
        finally:
            if cap is not None:
                try:
                    cap.release()
                except Exception:
                    pass
        return got_any

    def _reader_loop(self) -> None:
        while self._should_keep_running():
            if CAMERA_SOURCE_MODE == "webcam":
                if self._stream_webcam_loop():
                    continue

            with state_lock:
                cam_url = gateway_state["cam_url"]

            if cam_url and CAMERA_SOURCE_MODE != "webcam":
                stream_url, preview_url = self._derive_esp32_urls(cam_url)
                if stream_url and self._stream_esp32_mjpeg(stream_url, cam_url):
                    continue
                if preview_url and self._poll_esp32_capture(preview_url, cam_url):
                    continue
                with state_lock:
                    gateway_state["cam_online"] = False

            if CAMERA_SOURCE_MODE == "auto":
                if self._stream_webcam_loop():
                    continue

            fallback_jpg = image_cache["annotated_jpeg"]
            if not fallback_jpg:
                off_bgr = render_offline_cam_image()
                fallback_jpg = annotate_plate_image(off_bgr, [])
            self._publish(fallback_jpg, "ESP32-S3 CAM Offline", online=False)
            time.sleep(1.0)


live_stream_hub = LiveStreamHub()


def _detect_local_lan_ip() -> str:
    """Lấy địa chỉ IPv4 LAN hiện tại của Laptop Gateway (không gửi gói tin ra ngoài)."""
    sock = None
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.connect(("8.8.8.8", 80))
        ip = sock.getsockname()[0]
        if ip and not ip.startswith("127."):
            return ip
    except Exception:
        pass
    finally:
        if sock is not None:
            try:
                sock.close()
            except Exception:
                pass
    return ""


class NetworkResyncWorker:
    """
    Tự động dò lại IP của ESP32-S3 CAM và YoloUNO trên cùng mạng LAN/Hotspot
    khi Wi-Fi mất kết nối rồi kết nối lại (kể cả khi DHCP cấp IP mới),
    đồng thời gửi lại /set_gateway, /unit, /oled để cân hoạt động lại bình thường ngay.
    """

    def __init__(self, interval_sec: float = 10.0) -> None:
        self.interval_sec = interval_sec
        self._thread: Optional[threading.Thread] = None

    def start(self) -> None:
        if not AUTO_RESYNC_ENABLED:
            return
        if self._thread is None or not self._thread.is_alive():
            self._thread = threading.Thread(target=self._loop, daemon=True)
            self._thread.start()

    @staticmethod
    def _candidate_ips(local_ip: str, known_cam_url: str, known_yolo_ip: str) -> List[str]:
        cands: List[str] = []
        if known_yolo_ip:
            cands.append(known_yolo_ip)
        if known_cam_url:
            h = urlparse(known_cam_url).hostname
            if h:
                cands.append(h)

        parts = local_ip.split(".")
        if len(parts) == 4:
            prefix = ".".join(parts[:3])
            if prefix == "172.20.10":
                host_range = range(2, 15)
            else:
                host_range = range(2, 45)
            for host in host_range:
                ip = f"{prefix}.{host}"
                if ip != local_ip:
                    cands.append(ip)
        return list(dict.fromkeys(cands))

    def resync_once(self) -> Dict[str, Any]:
        with state_lock:
            now = time.time()
            need_cam = not bool(gateway_state["cam_online"])
            need_yolo = (not bool(gateway_state["yolouno_online"])) or (
                (now - float(gateway_state["yolouno_last_seen"])) > 15.0
            )
            known_cam_url = str(gateway_state["cam_url"])
            known_yolo_ip = str(gateway_state["yolouno_ip"])
            weight_unit = str(gateway_state.get("weight_unit", "g"))
            oled_on = bool(gateway_state.get("oled_on", True))

        if not need_cam and not need_yolo:
            return {"skipped": True}

        local_ip = _detect_local_lan_ip()
        if not local_ip:
            return {"skipped": True, "reason": "no_lan_ip"}

        cands = self._candidate_ips(local_ip, known_cam_url, known_yolo_ip)
        found_cam_ip: Optional[str] = None
        found_yolo_ip: Optional[str] = None

        def _probe(ip: str) -> Optional[Tuple[str, Dict[str, Any]]]:
            try:
                r = requests.get(f"http://{ip}/status", timeout=0.6)
                if r.status_code == 200:
                    data = r.json()
                    if isinstance(data, dict):
                        return ip, data
            except Exception:
                pass
            return None

        with concurrent.futures.ThreadPoolExecutor(max_workers=12) as ex:
            for res in ex.map(_probe, cands):
                if res is None:
                    continue
                ip, data = res
                if need_cam and "cam_ok" in data and found_cam_ip is None:
                    found_cam_ip = ip
                elif need_yolo and "yolouno_ip" in data and found_yolo_ip is None:
                    found_yolo_ip = ip

        changed = False
        if found_cam_ip:
            new_cam_url = f"http://{found_cam_ip}/capture"
            with state_lock:
                if gateway_state["cam_url"] != new_cam_url or not gateway_state["cam_online"]:
                    gateway_state["cam_url"] = new_cam_url
                    gateway_state["cam_online"] = True
                    changed = True
            print(f"[RESYNC] Reconnected ESP32-S3 CAM at {new_cam_url}")

        if found_yolo_ip:
            with state_lock:
                gateway_state["yolouno_ip"] = found_yolo_ip
                gateway_state["yolouno_online"] = True
                gateway_state["yolouno_last_seen"] = time.time()
                changed = True
            try:
                requests.get(
                    f"http://{found_yolo_ip}/set_gateway",
                    params={"ip": local_ip, "port": str(GATEWAY_PORT)},
                    timeout=1.2,
                )
                requests.get(
                    f"http://{found_yolo_ip}/unit",
                    params={"unit": "kg" if weight_unit == "kg" else "g"},
                    timeout=1.0,
                )
                requests.get(
                    f"http://{found_yolo_ip}/oled",
                    params={"oled_on": "1" if oled_on else "0", "lcd_on": "1" if oled_on else "0"},
                    timeout=1.0,
                )
            except Exception:
                pass
            print(f"[RESYNC] Reconnected YoloUNO at {found_yolo_ip} -> gateway {local_ip}:{GATEWAY_PORT}")

        if changed:
            try:
                from .mqtt_bridge import publish_coreiot_attributes, publish_coreiot_telemetry
                publish_coreiot_attributes()
                publish_coreiot_telemetry()
            except Exception:
                pass

        return {"cam_ip": found_cam_ip, "yolouno_ip": found_yolo_ip, "local_ip": local_ip}

    def _loop(self) -> None:
        time.sleep(4.0)
        while True:
            try:
                self.resync_once()
            except Exception as exc:
                print(f"[RESYNC] Warning: {exc}")
            time.sleep(self.interval_sec)


network_resync_worker = NetworkResyncWorker()
