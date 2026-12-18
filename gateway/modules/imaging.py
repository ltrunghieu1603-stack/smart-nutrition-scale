# -*- coding: utf-8 -*-
"""Layer 2: Quản lý font tiếng Việt Unicode, khung hình chờ và vẽ bounding box món ăn."""

import io
import os
from typing import Any, Dict, List

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont


def load_unicode_font(size: int = 16) -> ImageFont.FreeTypeFont:
    font_candidates = [
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/segoeuib.ttf",
        "C:/Windows/Fonts/arial.ttf",
        "C:/Windows/Fonts/tahoma.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
    ]
    for path in font_candidates:
        if os.path.exists(path):
            try:
                return ImageFont.truetype(path, size=size)
            except Exception:
                continue
    return ImageFont.load_default()


def render_offline_cam_image(status_text: str = "ESP32-S3 CAM chưa kết nối") -> np.ndarray:
    """Khung hình chờ tối giản khi ESP32-S3 CAM chưa online."""
    img = np.full((480, 640, 3), (32, 23, 15), dtype=np.uint8)
    rgb_img = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
    pil_img = Image.fromarray(rgb_img)
    draw = ImageDraw.Draw(pil_img)
    font = load_unicode_font(18)
    draw.text((140, 225), status_text, fill=(148, 163, 184), font=font)
    return cv2.cvtColor(np.array(pil_img), cv2.COLOR_RGB2BGR)


def annotate_plate_image(bgr_img: np.ndarray, items: List[Dict[str, Any]]) -> bytes:
    """
    Vẽ các khung Bounding Box màu sắc + nhãn Tiếng Việt có dấu sắc nét:
    Ví dụ: `Cơm trắng - 150g (94%)`, `Ức gà - 120g (92%)` trực quan trên Dashboard.
    """
    h, w = bgr_img.shape[:2]
    rgb_img = cv2.cvtColor(bgr_img, cv2.COLOR_BGR2RGB)
    pil_img = Image.fromarray(rgb_img)
    draw = ImageDraw.Draw(pil_img)
    font = load_unicode_font(15)

    palette = [
        (30, 88, 220),    # Xanh dương đậm (Cơm trắng)
        (190, 38, 185),   # Tím hồng (Ức gà)
        (42, 168, 64),    # Xanh lá (Bông cải xanh)
        (230, 126, 34),   # Cam (Món thứ 4)
        (220, 53, 69),    # Đỏ hồng (Món thứ 5)
    ]

    default_slots_norm = [
        [150, 235, 510, 485],
        [240, 485, 625, 735],
        [505, 325, 815, 575],
        [520, 505, 800, 720],
    ]

    for idx, item in enumerate(items):
        color = palette[idx % len(palette)]
        bbox = item.get("bbox_norm")
        if not bbox or len(bbox) != 4:
            bbox = default_slots_norm[idx % len(default_slots_norm)]

        ymin, xmin, ymax, xmax = bbox
        x1 = int(max(8, min(w - 20, (xmin / 1000.0) * w)))
        y1 = int(max(24, min(h - 20, (ymin / 1000.0) * h)))
        x2 = int(max(x1 + 40, min(w - 8, (xmax / 1000.0) * w)))
        y2 = int(max(y1 + 40, min(h - 8, (ymax / 1000.0) * h)))

        conf_pct = int(round(float(item.get("confidence", 0.92)) * 100))
        label = f"{item['name']} - {int(round(item['weight_g']))}g ({conf_pct}%)"

        draw.rectangle([x1, y1, x2, y2], outline=color, width=3)

        try:
            tb = draw.textbbox((x1, y1), label, font=font)
            tw, th = tb[2] - tb[0], tb[3] - tb[1]
        except Exception:
            tw, th = len(label) * 8, 18

        ly1 = max(2, y1 - th - 8)
        ly2 = ly1 + th + 6
        draw.rectangle([x1, ly1, min(w - 2, x1 + tw + 12), ly2], fill=color)
        draw.text((x1 + 6, ly1 + 2), label, fill=(255, 255, 255), font=font)

    out_buf = io.BytesIO()
    pil_img.save(out_buf, format="JPEG", quality=88)
    return out_buf.getvalue()
