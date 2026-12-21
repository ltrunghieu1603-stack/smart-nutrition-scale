# Smart Nutrition Scale — Cân Dinh Dưỡng Thông Minh IoT

Hệ thống **Cân Dinh Dưỡng Thông Minh** (Bài tập lớn môn Internet of Things — HK261, Trường ĐH Bách Khoa TP.HCM) kết hợp **2 node phần cứng ESP32-S3**, **Laptop IoT Gateway** và nền tảng đám mây **CoreIOT** để cân thực phẩm, nhận diện món ăn bằng AI, tính toán Calo / 4 chỉ số Macro (Calo, Đạm, Tinh bột, Béo) và tư vấn dinh dưỡng theo mục tiêu cá nhân.

---

## 1. Kiến trúc hệ thống & Luồng hoạt động

Hệ thống hỗ trợ linh hoạt **2 chế độ hoạt động** (tự động chuyển đổi theo trạng thái Wi-Fi):

### Chế độ Online (Có Wi-Fi & Laptop IoT Gateway)
1. **Node Cân (`firmware/yolouno`)**: Đọc cảm biến lực **Loadcell + HX711**, lọc nhiễu trung bình, xử lý trừ bì (Tare), hiển thị **LCD 1602 I2C** và gửi dữ liệu qua HTTP `POST /api/scale/event` lên Laptop Gateway.
2. **Node Camera (`firmware/esp32`)**: Phát luồng **MJPEG Live Stream** (`:81/stream`) và endpoint chụp ảnh `/capture` để Gateway thu nhận khung hình.
3. **Laptop IoT Gateway (`gateway/gateway_main.py`)**:
   * Phát hiện thay đổi món ăn trên đĩa (`AutoFoodScanner` dùng MAD).
   * Chạy **YOLOv11n** (`yolo11n.pt`, hỗ trợ GPU CUDA) để khoanh vùng vật thể và kết hợp **Google Gemini Multimodal** nhận diện tên món Việt + tính dinh dưỡng theo khối lượng $\Delta W$ (tự động fallback về YOLOv11n + CSDL cục bộ khi mất API).
   * Mở Web Dashboard local (`http://127.0.0.1:5000`), đồng bộ 2 chiều lên **CoreIOT Gateway MQTT API** (`v1/gateway/*`) cho 2 thiết bị con `YoloUNO_Scale` và `ESP32S3_Cam`, và truyền ngược kết quả/lệnh RPC (`/update_macro`, `/tare`, `/oled`, `/unit`) xuống YoloUNO.

### Chế độ Offline (Mất Wi-Fi / Không có Laptop)
1. **ESP32-S3 CAM** tự kích hoạt mô hình **TinyML MLP (`11→20→12→4`)** chạy hoàn toàn trên chip (trích 11 đặc trưng sắc độ chuẩn hóa & tỷ lệ hình dạng PCA) để phân loại các món cơ bản (`trung`, `chuoi`, `tao`).
2. Tên món được đóng gói thành struct 31 byte (`espnow_food_msg_t`, magic `0xAA55`) và truyền trực tiếp sang **YoloUNO** qua giao thức **ESP-NOW** trên kênh `CH=1`.
3. **YoloUNO** ghép nhãn món nhận được với khối lượng HX711 và bảng dinh dưỡng nội bộ (`nutrition.c`) để tính Calo/Macro và hiển thị trực tiếp lên LCD 1602. Khi có Wi-Fi trở lại, cả 2 node tự động reconnect và khôi phục luồng Online.

---

## 2. Ánh xạ yếu tố công nghệ & Tính năng nâng cao

| Mã | Yếu tố / Tính năng | Hiện thực trong dự án |
| :--- | :--- | :--- |
| **T04** | TinyML chạy trên thiết bị | Mạng MLP `11→20→12→4` phân loại món ăn offline trên ESP32-S3 CAM (`firmware/esp32/src/cam_tinyml.c`). |
| **T06** | Giao tiếp không dây ESP-NOW | Truyền gói tin nhận diện món ăn (`0xAA55`) từ ESP32-S3 CAM sang YoloUNO (`cam_espnow.c` ↔ `scale_espnow.c`). |
| **T07** | Webserver trên thiết bị | HTTP Server local tự hiện thực trên cả YoloUNO (`/sensors`, `/tare`, `/lcd`) và ESP32-S3 CAM (`/`, `/capture`, `:81/stream`). |
| **T08** | IoT Gateway trên PC | Laptop Gateway (`gateway/gateway_main.py`, `mqtt_bridge.py`) tổng hợp dữ liệu và phân phối lệnh điều khiển xuống mạng local. |
| **T09** | AI chạy trên IoT Gateway local | YOLOv11n (`ai_engine.py`) khoanh vùng món ăn, vẽ bounding box và đẩy kết quả lên CoreIOT. |
| **T10** | Giao diện giám sát – điều khiển local | Flask Web Dashboard (`http://127.0.0.1:5000`, `gateway/templates/dashboard.html`). |
| **T11** | Dashboard CoreIOT | Giám sát Calo, 4-Macro, Camera Live, Meal Logs, Shared Attributes hồ sơ và 5 lệnh Two-way RPC. |
| **T15** | CoreIOT Gateway đồng bộ Gateway local | Dùng CoreIOT Gateway MQTT API (`v1/gateway/connect`, `telemetry`, `attributes`, `rpc`) quản lý `YoloUNO_Scale` và `ESP32S3_Cam`. |
| **N01** | Trợ lý ảo – LLM | Tích hợp Google Gemini tư vấn dinh dưỡng cá nhân hóa và cảnh báo cân bằng bữa ăn. |
| **N04** | AI chạy bằng GPU | Hỗ trợ tăng tốc `cuda:0` / `mps` cho YOLOv11n trong `gateway/modules/ai_engine.py`. |
| **N06** | Dashboard riêng detect & record sự kiện | Tự động phát hiện món ăn, cảnh báo vượt ngưỡng 4-Macro và lưu lịch sử bữa ăn (`meal_history.json`). |

---

## 3. Cấu trúc thư mục

```text
smart-nutrition-scale/
├── firmware/
│   ├── esp32/                 # Node 2: ESP32-S3 N16R8 CAM (ESP-IDF)
│   │   ├── include/           # cam_config.h, cam_tinyml.h, cam_espnow.h, food_tinyml_model.h...
│   │   └── src/               # main.c, cam_camera.c, cam_tinyml.c, cam_espnow.c, cam_http.c, cam_wifi.c
│   └── yolouno/               # Node 1: YoloUNO ESP32-S3 Scale (ESP-IDF)
│       ├── include/           # config.h, global.h, scale_hx711.h, scale_espnow.h, lcd_i2c.h, nutrition.h...
│       └── src/               # main.c, scale_hx711.c, scale_espnow.c, lcd_i2c.c, gateway_client.c, web_server.c...
├── gateway/                   # Laptop IoT Gateway (Python + Flask + YOLOv11 + Gemini + MQTT)
│   ├── gateway_main.py        # Điểm khởi chạy chính
│   ├── modules/               # ai_engine.py, camera.py, meal_service.py, mqtt_bridge.py, nutrition.py, web_app.py...
│   ├── templates/             # dashboard.html
│   ├── .env.example           # Mẫu cấu hình biến môi trường
│   └── requirements.txt       # Thư viện Python
└── subtitles/                 # Phụ đề .srt cho video demo
```

---

## 4. Kết nối phần cứng (YoloUNO)

* **Loadcell + HX711** (cổng Grove D3–D4): `GPIO_NUM_6`, `GPIO_NUM_7` (tự động nhận diện cặp chân `DT`/`SCK`).
* **LCD 1602 I2C** (cổng Grove I2C1): `SDA = GPIO_NUM_11`, `SCL = GPIO_NUM_12`.
* **Nút nhấn vật lý**: Nút **Tare** (và nút `BOOT` `GPIO_NUM_0`) để trừ bì, nút **LCD** để bật/tắt màn hình tại chỗ.

---

## 5. Hướng dẫn cài đặt và chạy

### Bước 1: Nạp Firmware cho 2 node ESP32-S3 (PlatformIO)
1. Chỉnh tên Wi-Fi (`DEFAULT_WIFI_SSID`, `DEFAULT_WIFI_PASSWORD`) giống nhau trong:
   * `firmware/esp32/include/cam_config.h`
   * `firmware/yolouno/include/config.h` (điền thêm `DEFAULT_GATEWAY_IP` là IP LAN của Laptop chạy Gateway).
2. Biên dịch và nạp bằng PlatformIO:
   ```bash
   # Nạp Node Camera (ESP32-S3 CAM)
   pio run -d firmware/esp32 -t upload

   # Nạp Node Cân (YoloUNO)
   pio run -d firmware/yolouno -t upload
   ```

### Bước 2: Cài đặt và chạy Laptop IoT Gateway
1. Cài đặt thư viện Python:
   ```bash
   pip install -r gateway/requirements.txt
   ```
2. Tạo file cấu hình môi trường từ file mẫu:
   ```bash
   cp gateway/.env.example gateway/.env
   ```
   Mở `gateway/.env` và điền:
   * `COREIOT_GATEWAY_TOKEN`: Access Token của thiết bị Gateway (đã bật **Is gateway**) trên CoreIOT.
   * `GEMINI_API_KEY`: API Key Google Gemini (lấy tại Google AI Studio).
   * `ESP32_CAM_URL` và `YOLOUNO_IP` (Gateway có sẵn `AUTO_RESYNC_ENABLED=true` để tự quét lại IP trong LAN nếu thay đổi).
3. Khởi chạy Gateway:
   ```bash
   python gateway/gateway_main.py
   ```
4. Truy cập giao diện:
   * **Gateway Local Dashboard:** `http://127.0.0.1:5000`
   * **YoloUNO Webserver:** `http://<IP_YoloUNO>/`
   * **ESP32-S3 CAM Webserver:** `http://<IP_CAM>/`
