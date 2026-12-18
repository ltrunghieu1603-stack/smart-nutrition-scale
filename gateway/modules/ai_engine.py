# -*- coding: utf-8 -*-
"""Layer 5: AI Vision & Nutrition Engine (YOLOv11n + GPU + Gemini Multimodal + Offline TinyML/KB)."""

import base64
import json
import re
import time
from typing import Any, Dict, List, Optional, Tuple

import numpy as np
import requests

from .camera import fetch_esp32_cam_tinyml_status
from .config import (
    DEFAULT_WEIGHT_KG,
    GEMINI_API_KEY,
    GEMINI_MODEL,
    YOLO_MODEL_DISPLAY,
    YOLO_MODEL_PATH,
)
from .nutrition import (
    COCO_TO_FOOD_KEY,
    VIETNAMESE_FOOD_DB,
    evaluate_4_macro_alerts,
    resolve_food_db_key,
)
from .state import gateway_state, state_lock


class SmartScaleAIEngine:
    def __init__(self) -> None:
        self.yolo_model = None
        self.yolo_attempted = False
        self.device = "cpu"
        self.gpu_name = "CPU / On-Demand AI"

    def _ensure_yolo_loaded(self) -> None:
        """Tải lười (Lazy-load) PyTorch & YOLOv11n khi thực sự cần chụp ảnh để tiết kiệm RAM cho Laptop."""
        if self.yolo_attempted:
            return
        self.yolo_attempted = True
        try:
            import torch
            if torch.cuda.is_available():
                self.device = "cuda:0"
                self.gpu_name = torch.cuda.get_device_name(0)
            elif hasattr(torch.backends, "mps") and torch.backends.mps.is_available():
                self.device = "mps"
                self.gpu_name = "Apple Silicon GPU (MPS)"
            else:
                self.device = "cpu"
                self.gpu_name = "CPU (Lightweight Mode)"
        except Exception as exc:
            print(f"[AI-GPU] PyTorch check notice: {exc}")

        try:
            from ultralytics import YOLO
            print(f"[AI-YOLO] Loading official pretrained '{YOLO_MODEL_PATH}' on {self.device} ({self.gpu_name})...")
            self.yolo_model = YOLO(YOLO_MODEL_PATH)
            with state_lock:
                gateway_state["gpu_device"] = self.device
                gateway_state["gpu_name"] = self.gpu_name
                gateway_state["yolo_loaded"] = True
            print(f"[AI-YOLO] '{YOLO_MODEL_PATH}' ready on {self.gpu_name}!")
        except Exception as exc:
            print(f"[AI-YOLO] Notice: Could not load Ultralytics YOLO ({exc}). Gemini Vision active.")
            with state_lock:
                gateway_state["gpu_device"] = self.device
                gateway_state["gpu_name"] = self.gpu_name
                gateway_state["yolo_loaded"] = False

    def detect_yolo_objects(self, bgr_img: np.ndarray) -> Tuple[List[Dict[str, Any]], float]:
        """Chạy yolo11n.pt mặc định để khoanh vùng nhanh đĩa/thức ăn trên ảnh."""
        self._ensure_yolo_loaded()
        if self.yolo_model is None:
            return [], 0.0

        h, w = bgr_img.shape[:2]
        t0 = time.perf_counter()
        try:
            results = self.yolo_model.predict(
                source=bgr_img,
                device=self.device,
                conf=0.22,
                imgsz=640,
                verbose=False,
            )
            dt_ms = (time.perf_counter() - t0) * 1000.0
            detections: List[Dict[str, Any]] = []
            if results and len(results) > 0:
                boxes = results[0].boxes
                names = results[0].names
                for box in boxes:
                    cls_id = int(box.cls[0].item())
                    conf = float(box.conf[0].item())
                    x1, y1, x2, y2 = box.xyxy[0].tolist()
                    label = names.get(cls_id, str(cls_id))
                    if label == "dining table" and (x2 - x1) > 0.85 * w:
                        continue
                    detections.append({
                        "label": label,
                        "confidence": round(conf, 3),
                        "bbox_norm": [
                            int(y1 / h * 1000),
                            int(x1 / w * 1000),
                            int(y2 / h * 1000),
                            int(x2 / w * 1000),
                        ],
                    })
            return detections, round(dt_ms, 1)
        except Exception as exc:
            print(f"[AI-YOLO] Inference warning: {exc}")
            return [], 0.0

    def _call_gemini_rest_or_sdk(self, prompt_text: str, jpeg_bytes: Optional[bytes] = None) -> Optional[str]:
        """
        Gọi Gemini hỗ trợ cả SDK `google-genai` mới lẫn HTTPS REST trực tiếp
        để đảm bảo tương thích 100% trên mọi phiên bản Python.
        """
        if not GEMINI_API_KEY or GEMINI_API_KEY == "YOUR_GEMINI_API_KEY":
            return None

        try:
            from google import genai
            from google.genai import types
            client = genai.Client(api_key=GEMINI_API_KEY)
            contents: List[Any] = []
            if jpeg_bytes:
                contents.append(types.Part.from_bytes(data=jpeg_bytes, mime_type="image/jpeg"))
            contents.append(prompt_text)
            resp = client.models.generate_content(model=GEMINI_MODEL, contents=contents)
            if resp and resp.text:
                return resp.text.strip()
        except Exception as sdk_err:
            print(f"[GEMINI-SDK] Fallback to REST API ({sdk_err})")

        try:
            url = f"https://generativelanguage.googleapis.com/v1beta/models/{GEMINI_MODEL}:generateContent?key={GEMINI_API_KEY}"
            parts: List[Dict[str, Any]] = []
            if jpeg_bytes:
                parts.append({
                    "inline_data": {
                        "mime_type": "image/jpeg",
                        "data": base64.b64encode(jpeg_bytes).decode("ascii"),
                    }
                })
            parts.append({"text": prompt_text})
            resp = requests.post(
                url,
                json={"contents": [{"parts": parts}], "generationConfig": {"temperature": 0.2}},
                timeout=12,
            )
            if resp.status_code == 200:
                data = resp.json()
                cands = data.get("candidates", [])
                if cands:
                    text_parts = cands[0].get("content", {}).get("parts", [])
                    return "".join(p.get("text", "") for p in text_parts).strip()
            else:
                print(f"[GEMINI-REST] HTTP {resp.status_code}: {resp.text[:180]}")
        except Exception as rest_err:
            print(f"[GEMINI-REST] Error: {rest_err}")
        return None

    def recognize_added_food(
        self,
        jpeg_bytes: bytes,
        bgr_img: np.ndarray,
        delta_w: float,
        existing_items: List[Dict[str, Any]],
        food_hint: Optional[str] = None,
    ) -> Dict[str, Any]:
        """
        Kết hợp YOLOv11n mặc định + Gemini Multimodal để gọi tên chính xác món ăn mới thêm (ΔW)
        và tính toán Calo, Protein, Carbs, Fat tương ứng đúng khối lượng ΔW gam.
        """
        yolo_dets, yolo_ms = self.detect_yolo_objects(bgr_img)
        with state_lock:
            gateway_state["yolo_inference_ms"] = yolo_ms

        existing_desc = ", ".join(f"{it['name']} ({it['weight_g']:.0f}g)" for it in existing_items) or "Đĩa trống"
        yolo_desc = json.dumps(yolo_dets, ensure_ascii=False) if yolo_dets else "[]"
        hint_clause = f"\nGợi ý kiểm thử từ người dùng (nếu khớp ảnh): {food_hint}" if food_hint else ""

        prompt = f"""Bạn là chuyên gia nhận diện ẩm thực Việt Nam & phân tích dinh dưỡng chính xác cho Cân Thông Minh IoT.
Trên đĩa hiện đã có các món trước đó: [{existing_desc}].
Người dùng vừa gắp THÊM một món ăn mới với khối lượng tăng thêm ΔW = {delta_w:.1f} gam.
Các khung vật thể sơ bộ từ YOLOv11n: {yolo_desc}.{hint_clause}

Hãy quan sát bức ảnh để xác định ĐÚNG MÓN ĂN MỚI VỪA ĐƯỢC THÊM VÀO ĐĨA và tính dinh dưỡng cho đúng {delta_w:.1f} gam món đó.
Trả về DUY NHẤT một chuỗi JSON hợp lệ (không bọc markdown) theo đúng cấu trúc:
{{
  "food_name_vi": "<Tên món ăn bằng tiếng Việt ngắn gọn, ví dụ: Cơm trắng, Ức gà, Bông cải xanh, Thịt kho trứng, Phở bò...>",
  "confidence": 0.94,
  "bbox_norm": [ymin, xmin, ymax, xmax],
  "kcal": <số Calo cho {delta_w:.1f}g>,
  "protein_g": <số gam Đạm cho {delta_w:.1f}g>,
  "carbs_g": <số gam Tinh bột cho {delta_w:.1f}g>,
  "fat_g": <số gam Chất béo cho {delta_w:.1f}g>
}}
Lưu ý: bbox_norm dùng hệ tọa độ chuẩn hóa số nguyên từ 0 đến 1000 bao quanh món mới thêm."""

        raw_reply = self._call_gemini_rest_or_sdk(prompt, jpeg_bytes=jpeg_bytes)
        if raw_reply:
            try:
                json_match = re.search(r"\{.*\}", raw_reply, flags=re.DOTALL)
                parsed = json.loads(json_match.group(0) if json_match else raw_reply)
                bbox = parsed.get("bbox_norm")
                if (not bbox or len(bbox) != 4) and yolo_dets:
                    bbox = yolo_dets[0]["bbox_norm"]
                with state_lock:
                    gateway_state["ai_provider"] = f"{GEMINI_MODEL} + {YOLO_MODEL_DISPLAY}"
                return {
                    "name": str(parsed.get("food_name_vi", "Món ăn mới")).strip(),
                    "weight_g": round(delta_w, 1),
                    "confidence": float(parsed.get("confidence", 0.93)),
                    "bbox_norm": bbox,
                    "kcal": round(float(parsed.get("kcal", delta_w * 1.4)), 1),
                    "protein_g": round(float(parsed.get("protein_g", delta_w * 0.08)), 1),
                    "carbs_g": round(float(parsed.get("carbs_g", delta_w * 0.18)), 1),
                    "fat_g": round(float(parsed.get("fat_g", delta_w * 0.04)), 1),
                    "plate_color": [130, 175, 220],
                    "source": "gemini_multimodal",
                }
            except Exception as parse_err:
                print(f"[AI-PARSE] Gemini JSON parse fallback: {parse_err} | raw={raw_reply[:160]}")

        chosen_key = resolve_food_db_key(food_hint)

        if not chosen_key and yolo_dets:
            for det in yolo_dets:
                mapped = COCO_TO_FOOD_KEY.get(det["label"])
                if mapped:
                    chosen_key = mapped
                    break

        if not chosen_key:
            demo_sequence = ["com_trang", "uc_ga", "bong_cai_xanh", "trung_luoc", "chuoi_chin"]
            chosen_key = demo_sequence[len(existing_items) % len(demo_sequence)]

        entry = VIETNAMESE_FOOD_DB[chosen_key]
        ratio = delta_w / 100.0
        bbox_fallback = yolo_dets[0]["bbox_norm"] if yolo_dets else None
        conf_fallback = yolo_dets[0]["confidence"] if yolo_dets else 0.93

        with state_lock:
            gateway_state["ai_provider"] = f"{YOLO_MODEL_DISPLAY} + Local Nutrition KB"

        return {
            "name": entry["name"],
            "weight_g": round(delta_w, 1),
            "confidence": conf_fallback,
            "bbox_norm": bbox_fallback,
            "kcal": round(entry["kcal_100g"] * ratio, 1),
            "protein_g": round(entry["protein_100g"] * ratio, 1),
            "carbs_g": round(entry["carbs_100g"] * ratio, 1),
            "fat_g": round(entry["fat_100g"] * ratio, 1),
            "plate_color": list(entry["plate_color"]),
            "source": "local_kb_fallback",
        }

    def scan_food_from_frame(
        self,
        jpeg_bytes: bytes,
        bgr_img: np.ndarray,
        scale_weight_g: float,
        existing_items: List[Dict[str, Any]],
    ) -> Optional[Dict[str, Any]]:
        """
        Tự động quét khung hình camera đang chiếu:
        - Nếu KHÔNG có món ăn trong ảnh -> trả về None.
        - Nếu CÓ món ăn -> nhận diện tên món + tính 4 chỉ số (Calo, Đạm, Tinh bột, Chất béo).
        """
        yolo_dets, yolo_ms = self.detect_yolo_objects(bgr_img)
        with state_lock:
            gateway_state["yolo_inference_ms"] = yolo_ms

        existing_desc = ", ".join(f"{it['name']} ({it['weight_g']:.0f}g)" for it in existing_items) or "Chưa có món"
        yolo_desc = json.dumps(yolo_dets, ensure_ascii=False) if yolo_dets else "[]"
        if scale_weight_g >= 15.0:
            weight_instruction = (
                f"Khối lượng thực tế đo được trên cân là {scale_weight_g:.1f}g. "
                f"Hãy đặt estimated_weight_g = {scale_weight_g:.1f} và tính Calo, Đạm, Tinh bột, Béo cho đúng {scale_weight_g:.1f}g."
            )
        else:
            weight_instruction = (
                "Cân hiện chưa có số đo riêng (0g). Hãy ước lượng khối lượng khẩu phần hợp lý "
                "(estimated_weight_g từ 50 đến 450 gam) dựa theo hình ảnh và tính Calo, Đạm, Tinh bột, Béo tương ứng."
            )

        prompt = f"""Bạn là hệ thống thị giác AI nhận diện món ăn thời gian thực cho Cân Thông Minh IoT.
Các món đã nhận vào thực đơn bữa này: [{existing_desc}].
Khung vật thể sơ bộ YOLOv11n: {yolo_desc}.
{weight_instruction}

Hãy kiểm tra bức ảnh:
- Nếu trong ảnh KHÔNG có món ăn/đồ ăn/trái cây/đồ uống rõ ràng (ví dụ chỉ là người, quần áo, bàn trống, đĩa rỗng, tường, bàn phím...), hãy trả về:
{{"has_food": false}}
- Nếu CÓ món ăn đang được chiếu vào camera, hãy trả về DUY NHẤT JSON hợp lệ (không bọc markdown):
{{
  "has_food": true,
  "food_name_vi": "<Tên món ăn tiếng Việt ngắn gọn, rõ ràng>",
  "estimated_weight_g": <số gam>,
  "confidence": 0.94,
  "bbox_norm": [ymin, xmin, ymax, xmax],
  "kcal": <số Calo>,
  "protein_g": <gam Đạm>,
  "carbs_g": <gam Tinh bột>,
  "fat_g": <gam Chất béo>
}}"""

        raw_reply = self._call_gemini_rest_or_sdk(prompt, jpeg_bytes=jpeg_bytes)
        if raw_reply:
            try:
                json_match = re.search(r"\{.*\}", raw_reply, flags=re.DOTALL)
                parsed = json.loads(json_match.group(0) if json_match else raw_reply)
                if not parsed.get("has_food", False):
                    return None
                food_name = str(parsed.get("food_name_vi", "")).strip()
                if not food_name:
                    return None
                est_w = float(parsed.get("estimated_weight_g", scale_weight_g if scale_weight_g >= 15.0 else 150.0))
                final_w = round(scale_weight_g if scale_weight_g >= 15.0 else max(30.0, min(1000.0, est_w)), 1)
                bbox = parsed.get("bbox_norm")
                if (not bbox or len(bbox) != 4) and yolo_dets:
                    bbox = yolo_dets[0]["bbox_norm"]
                with state_lock:
                    gateway_state["ai_provider"] = f"{GEMINI_MODEL} + {YOLO_MODEL_DISPLAY}"
                return {
                    "id": int(time.time() * 1000),
                    "name": food_name,
                    "weight_g": final_w,
                    "confidence": float(parsed.get("confidence", 0.92)),
                    "bbox_norm": bbox,
                    "kcal": round(float(parsed.get("kcal", final_w * 1.4)), 1),
                    "protein_g": round(float(parsed.get("protein_g", final_w * 0.08)), 1),
                    "carbs_g": round(float(parsed.get("carbs_g", final_w * 0.18)), 1),
                    "fat_g": round(float(parsed.get("fat_g", final_w * 0.04)), 1),
                    "plate_color": [130, 175, 220],
                    "added_to_menu": False,
                    "source": "gemini_autoscan",
                }
            except Exception as parse_err:
                print(f"[AUTO-SCAN] JSON parse warning: {parse_err}")
                return None

        # Khi đã cấu hình GEMINI_API_KEY, chỉ dùng Gemini API (không fallback về TinyML/YOLO cục bộ)
        if GEMINI_API_KEY and GEMINI_API_KEY != "YOUR_GEMINI_API_KEY":
            return None

        # Offline fallback 1: nhận diện vật thể thực phẩm từ YOLOv11n
        if yolo_dets:
            for det in yolo_dets:
                mapped = COCO_TO_FOOD_KEY.get(det["label"])
                if mapped and mapped in VIETNAMESE_FOOD_DB:
                    entry = VIETNAMESE_FOOD_DB[mapped]
                    final_w = round(scale_weight_g if scale_weight_g >= 15.0 else 150.0, 1)
                    ratio = final_w / 100.0
                    return {
                        "id": int(time.time() * 1000),
                        "name": entry["name"],
                        "weight_g": final_w,
                        "confidence": float(det["confidence"]),
                        "bbox_norm": det["bbox_norm"],
                        "kcal": round(entry["kcal_100g"] * ratio, 1),
                        "protein_g": round(entry["protein_100g"] * ratio, 1),
                        "carbs_g": round(entry["carbs_100g"] * ratio, 1),
                        "fat_g": round(entry["fat_100g"] * ratio, 1),
                        "plate_color": list(entry["plate_color"]),
                        "added_to_menu": False,
                        "source": "yolo_autoscan",
                    }

        # Offline fallback 2: đọc kết quả TinyML chạy trực tiếp trên ESP32-S3 CAM (/status)
        cam_ml = fetch_esp32_cam_tinyml_status()
        if cam_ml is not None:
            raw_key, raw_name, ml_conf = cam_ml
            db_key = resolve_food_db_key(raw_key) or resolve_food_db_key(raw_name)
            if db_key and db_key in VIETNAMESE_FOOD_DB:
                entry = VIETNAMESE_FOOD_DB[db_key]
                final_w = round(scale_weight_g if scale_weight_g >= 15.0 else 100.0, 1)
                ratio = final_w / 100.0
                return {
                    "id": int(time.time() * 1000),
                    "name": entry["name"],
                    "weight_g": final_w,
                    "confidence": ml_conf,
                    "bbox_norm": None,
                    "kcal": round(entry["kcal_100g"] * ratio, 1),
                    "protein_g": round(entry["protein_100g"] * ratio, 1),
                    "carbs_g": round(entry["carbs_100g"] * ratio, 1),
                    "fat_g": round(entry["fat_100g"] * ratio, 1),
                    "plate_color": list(entry["plate_color"]),
                    "added_to_menu": False,
                    "source": "esp32_tinyml",
                }
        return None

    def generate_nutrition_advice(
        self,
        meal_items: List[Dict[str, Any]],
        meal_totals: Dict[str, float],
        daily_totals: Dict[str, float],
        goals: Dict[str, float],
        user_goal: str,
        discipline_mode: bool,
        user_weight_kg: float = DEFAULT_WEIGHT_KG,
    ) -> str:
        """N01: Trợ lý ảo Gemini sinh lời khuyên dinh dưỡng cá nhân hóa bằng tiếng Việt (cảnh báo cả 4 macro)."""
        dishes_str = ", ".join(f"{it['name']} ({it['weight_g']:.0f}g)" for it in meal_items)
        rem_kcal = goals["kcal"] - daily_totals["kcal"]
        m_eval = evaluate_4_macro_alerts(daily_totals, goals)
        exceed_note = (
            f"CẢNH BÁO VƯỢT NGƯỠNG các chỉ số: {m_eval['exceeded_str']}."
            if m_eval["any_over"]
            else "Cả 4 chỉ số Macro hiện vẫn trong ngưỡng cho phép."
        )

        prompt = f"""Bạn là Trợ lý ảo Dinh dưỡng AI trên hệ thống Cân Thông Minh IoT (ĐH Bách Khoa TP.HCM).
Thông tin người dùng: Cân nặng hiện tại {user_weight_kg:.1f} kg | Mục tiêu: {user_goal}.
Người dùng vừa xác nhận bữa ăn gồm: {dishes_str}.
Dinh dưỡng bữa này: {meal_totals['kcal']:.0f} kcal | Đạm {meal_totals['protein_g']:.1f}g | Tinh bột {meal_totals['carbs_g']:.1f}g | Béo {meal_totals['fat_g']:.1f}g.
Tổng tích lũy cả ngày hiện tại: {daily_totals['kcal']:.0f} / {goals['kcal']:.0f} kcal (Đạm {daily_totals['protein_g']:.1f}/{goals['protein_g']:.0f}g, Tinh bột {daily_totals['carbs_g']:.1f}/{goals['carbs_g']:.0f}g, Béo {daily_totals['fat_g']:.1f}/{goals['fat_g']:.0f}g).
Trạng thái 4 Macro: {exceed_note} Chế độ Kỷ luật: {"BẬT" if discipline_mode else "TẮT"}.

Hãy viết lời khuyên ngắn gọn 2-3 câu bằng tiếng Việt tự nhiên, sát với cân nặng {user_weight_kg:.1f}kg và mục tiêu {user_goal} (nếu có bất kỳ chỉ số nào trong 4 macro vượt ngưỡng thì cảnh báo rõ chỉ số đó và gợi ý điều chỉnh). Không dùng markdown."""

        reply = self._call_gemini_rest_or_sdk(prompt, jpeg_bytes=None)
        if reply:
            return reply.replace("**", "").strip()

        if m_eval["any_over"]:
            return (
                f"CẢNH BÁO KỶ LUẬT: Đã vượt ngưỡng ở [{m_eval['exceeded_str']}]! "
                f"Hôm nay đã nạp {daily_totals['kcal']:.0f}/{goals['kcal']:.0f} kcal "
                f"(Đạm {daily_totals['protein_g']:.0f}/{goals['protein_g']:.0f}g, "
                f"Tinh bột {daily_totals['carbs_g']:.0f}/{goals['carbs_g']:.0f}g, "
                f"Béo {daily_totals['fat_g']:.0f}/{goals['fat_g']:.0f}g). Hãy cân đối lại ở bữa kế tiếp!"
            )
        if user_goal == "Tăng cân" and rem_kcal > 400:
            return (
                f"Đã ghi nhận {meal_totals['kcal']:.0f} kcal từ {dishes_str}. Để đạt chỉ tiêu Tăng cân {goals['kcal']:.0f} kcal "
                f"cho cơ thể {user_weight_kg:.1f}kg, bạn vẫn cần nạp thêm {rem_kcal:.0f} kcal ở các bữa sau!"
            )
        if meal_totals["protein_g"] >= 25.0:
            return (
                f"Bữa ăn gồm {dishes_str} rất giàu đạm ({meal_totals['protein_g']:.0f}g), phù hợp cho người {user_weight_kg:.1f}kg mục tiêu {user_goal.lower()}! "
                f"Bạn còn dư địa {max(0.0, rem_kcal):.0f} kcal cho hôm nay."
            )
        return (
            f"Đã ghi nhận bữa ăn ({meal_totals['kcal']:.0f} kcal). Hôm nay bạn còn có thể nạp thêm {max(0.0, rem_kcal):.0f} kcal "
            f"để bám sát mục tiêu {user_goal.lower()} ({user_weight_kg:.1f}kg); hãy chiếu món mới vào camera để tiếp tục."
        )


ai_engine = SmartScaleAIEngine()
