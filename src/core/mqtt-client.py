import json
import time
import paho.mqtt.client as mqtt

ACCESS_TOKEN = "DIEN_ACCESS_TOKEN_CUA_BAN_TAI_DAY"
COREIOT_HOST = "app.coreiot.io"
PORT = 1883
TOPIC = "v1/devices/me/telemetry"

payload = {
    "weight": 120.0,
    "current_food": "Ức gà áp chảo",
    "battery": 88,
    "preview_protein": 37.2,
    "preview_carbs": 0.0,
    "preview_fat": 4.3,
    "preview_calories": 198,
    "daily_calories": 1245,
    "target_calories": 1800,
    "remaining_calories": 555,
    "user_goal": "Giảm cân",
    "daily_protein": 85.0,
    "target_protein": 120.0,
    "daily_carbs": 120.0,
    "target_carbs": 180.0,
    "daily_fat": 45.0,
    "target_fat": 50.0,
    "camera_image": "https://images.unsplash.com/photo-1546069901-ba9599a7e63c?w=600&auto=format&fit=crop&q=80",
    "camera_status": "Sẵn sàng",
    "camera_fps": "15",
    "latency_ms": "40",
    "oled_macro_enabled": True,
    "oled_dark_mode": True,
    "oled_power": True,
    "ai_advice": (
        "Bữa tối nay có ức gà giàu đạm, rất tốt! Bạn đã nạp đủ 70% lượng"
        " protein trong ngày. Nên bổ sung thêm rau xanh để đủ vi chất."
    ),
    "meal_logs": (
        "19:15 - Bữa tối: Ức gà (120g) + Cơm trắng (150g) + Bông cải (30g) -"
        " 425 kcal"
    ),
}

client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
client.username_pw_set(ACCESS_TOKEN)
client.connect(COREIOT_HOST, PORT, 60)
client.loop_start()

info = client.publish(TOPIC, json.dumps(payload), qos=1)
info.wait_for_publish(timeout=5)

print("[✓] Đã gửi trọn bộ telemetry lên CoreIOT thành công!")
time.sleep(1)
client.loop_stop()
client.disconnect()