# Kế hoạch Review Code Firmware (`coding/src/`)

Tài liệu hướng dẫn review mã nguồn firmware trong `coding/src/` (PlatformIO + ESP-IDF 6.0.1, ngôn ngữ C) theo hai mục tiêu song song:
1. **Học tập**: hiểu rõ kiến trúc nhúng (I2C, UART, GPIO, FreeRTOS, driver, UI) thay vì chỉ dùng lại code do AI sinh ra.
2. **Kiểm chứng yêu cầu**: đối chiếu code với mục tiêu giáo dục, độ tin cậy phép đo và các ràng buộc của nhóm trong `project-idea.md` và `notes/week-04/user-requirements.md`.

> **Lưu ý phạm vi**: Hiện tại `decisions.md` chưa được chốt (dự án đang ở giai đoạn Empathize/Define). Toàn bộ phần cứng trong firmware (ESP32-WROOM-32, SCD41, PMS7003, OLED SSD1306/SH1106) chỉ mang tính **[Tham khảo]**.

---

## 1. Bức tranh tổng thể kiến trúc `coding/src/`

Toàn bộ 18 file trong `coding/src/` được chia thành 4 tầng với một nguyên tắc cốt lõi: **mọi giao tiếp I2C đều chạy trên 1 task duy nhất (`app_main`)** để tránh tranh chấp bus; 2 luồng nhận UART (`pms_rx` và `ws_rx`) chạy trên 2 FreeRTOS task riêng và truyền dữ liệu về vòng lặp chính qua `spinlock` hoặc `Queue`.

```text
[Nút BOOT (GPIO0)] ──(polling 20ms)───────────────────────────┐
[Web Serial UART0] ──(task ws_rx ──► Queue)───────────────────┤
                                                              ▼
[SCD41 (I2C 0x62)] ◄─(polling 1s)───────────────────► [ main.c (app_main) ] ──► [ ui.c ] ──► [ ssd1306.c (I2C 0x3C) ]
[PMS7003 (UART2) ] ──(task pms_rx ─► spinlock avg 5s)─┘       │
                                                              └──► [ webserial.c ] ──► JSON "@{...}\n" qua USB
```

### Bản đồ 24 file nguồn theo 4 tầng thư mục

| Tầng | File | Vai trò chính | Kiến thức cốt lõi |
|---|---|---|---|
| **1. Cấu hình & Build** | `CMakeLists.txt` | Khai báo danh sách nguồn, thư mục include (`config/`, `drivers/`, `services/`, `app/`) và thư viện ESP-IDF (`i2c`, `gpio`, `uart`, `esp_timer`). | Cấu trúc component ESP-IDF + PlatformIO. |
| | `config/app_config.h` | Trung tâm chứa toàn bộ tham số tinh chỉnh (chân GPIO, I2C 100 kHz, chế độ SCD41, offset/ASC/FRC, OLED, ngưỡng CO2, PMS7003, lịch 8h). | Tách cấu hình khỏi logic; tính toán timing, pull-up. |
| **2. Driver phần cứng (`drivers/`)** | `drivers/i2c_bus.h/.c` | Khởi tạo bus I2C dùng chung (GPIO21/22, 100 kHz), quét địa chỉ (`scan`), phục hồi bus (`bus clear` 9 xung SCL). | Chuẩn I2C (UM10204), xử lý treo SDA. |
| | `drivers/scd41.h/.c` | Driver cảm biến CO2/T/RH SCD41 (`0x62`): CRC-8 (`0x31`), đổi raw word sang ppm/°C/%RH, chế độ đo, FRC. | Tách `transmit -> delay -> receive`; `esp_rom_delay_us` vs `vTaskDelay`. |
| | `drivers/pms7003.h/.c` | Driver cảm biến bụi PMS7003 qua UART2 (9600 baud, GPIO16/17): task `pms_rx`, bắt frame 32 byte (`0x42 0x4D`), checksum, warm-up 30s, trung bình 5s. | UART event queue, parser + `resync()`, đồng bộ bằng `portMUX_TYPE`. |
| | `drivers/ssd1306.h/.c`, `drivers/font5x7.h` | Driver OLED 128×64 (`0x3C`), framebuffer 1024 byte, page addressing + `OLED_COLUMN_OFFSET = 2` (tương thích SH1106/SSD1306), bảng font ASCII 5×7. | Framebuffer, khác biệt SSD1306 vs SH1106, băng thông I2C. |
| | `drivers/button.h/.c` | Đọc nút BOOT (GPIO0) bằng polling: nhấn ngắn (<600 ms) chuyển trang, giữ 3000 ms chạy FRC, cờ `s_armed` chống kích nhầm lúc reset. | Debounce bằng chu kỳ poll, strapping pin GPIO0. |
| **3. Dịch vụ (`services/`)** | `services/ui.h/.c` | 3 trang OLED (CO2 + biểu đồ, PM2.5 + biểu đồ, Tổng hợp), ring buffer biểu đồ tự co giãn (`autoscale`), tag lab (`L1..L3`, `8H`), màn hình đếm ngược FRC. | Ring buffer, decimation/autoscale đồ thị. |
| | `services/webserial.h/.c` | Giao thức dòng 2 chiều qua UART0 (115200): task `ws_rx` nhận `<id> <CMD> [args]\n` vào Queue; `ws_send_*` xuất JSON `@{...}\n`. | Thiết kế giao thức Serial, chống tràn dòng (`!OVF`). |
| **4. Ứng dụng (`app/`)** | `app/main.c` | Trình tự boot gọn (~115 dòng), quét nút BOOT và vòng lặp 20 ms (`vTaskDelayUntil`) lập lịch theo `esp_timer`. | Super-loop trên FreeRTOS, giữ `main.c` mỏng. |
| | `app/sensor_mgr.h/.c` | Khởi tạo & đọc định kỳ SCD41/PMS7003, phục hồi lỗi sau 3 lỗi I2C, chạy FRC, soft-reset cảm biến, đổi chế độ FAST/LP. | Quản lý vòng đời cảm biến tập trung trên 1 task. |
| | `app/lab_mgr.h/.c` | Trạng thái bài lab đang chạy (`DOOR`, `YEAST`, `DUST`, `FREE`, `NIGHT`), đồng hồ lab và lịch reset mỗi 1 giờ trong bài test đêm 8h. | State machine phiên đo & lịch định kỳ. |
| | `app/cmd_handler.h/.c` | Giải mã và điều phối lệnh Web Serial (`PING`, `STATUS`, `LAB`, `MARK`, `MODE`, `FRC`, `RESET`). | Tách lớp giao thức khỏi vòng lặp chính. |

---

## 2. Lộ trình Review Code (4 giai đoạn)

Thứ tự thực hiện: **Đọc từ dưới lên (Bottom-up) để học kỹ thuật → Đối chiếu từ trên xuống (Top-down) để kiểm tra yêu cầu nhóm**.

### Giai đoạn 1: Đọc bản đồ & cấu hình (~30 phút)
- **File**: `app_config.h`, `CMakeLists.txt`.
- **Checklist**:
  - [ ] Đọc từng nhóm `#define` trong `app_config.h`, phân biệt rõ đâu là thông số từ datasheet, đâu là **[Giả định]** cần kiểm chứng.
  - [ ] Hiểu tác động vật lý khi thay đổi từng tham số (ví dụ: `APP_I2C_FREQ_HZ`, `SCD41_MODE`, `SCD41_ASC_ENABLE`, `OLED_COLUMN_OFFSET`, `PMS_ENABLE`).
  - [ ] Ghi lại các hằng số còn bị viết cứng (hardcode) trong file `.c` thay vì đặt ở `app_config.h`.

### Giai đoạn 2: Review kỹ thuật theo từng cụm module (4 buổi, 45–60 phút/buổi)

#### Cụm 1 — GPIO & Bus nền tảng (`button.c`, `i2c_bus.c`)
- [ ] Hiểu máy trạng thái của `button_poll()` (`BTN_IDLE`, `BTN_HOLDING`, `BTN_FIRED`, `BTN_CLICK`) và vai trò của `s_armed` với chân strapping GPIO0.
- [ ] Hiểu cách khởi tạo I2C master mới của ESP-IDF v6 (`i2c_new_master_bus`, `i2c_master_bus_add_device`).
- [ ] Kiểm tra: nếu rút dây SDA/SCL giữa chừng, `i2c_bus_recover()` xử lý được tình huống nào và không xử lý được tình huống nào?

#### Cụm 2 — Driver I2C & Giao diện (`scd41.c`, `ssd1306.c`, `ui.c`)
- [ ] Đối chiếu từng mã lệnh hex (`0x21B1`, `0xEC05`, `0x362F`...) và thời gian chờ trong `scd41.c` với `references/datasheet/SCD41.PDF`.
- [ ] Kiểm tra công thức chuyển đổi `co2_ppm`, `temp_c`, `rh_pct`, `temp_offset`, `correction_ppm` và hàm `scd41_crc8()` (test vector `0xBEEF -> 0x92`).
- [ ] Hiểu cơ chế page addressing trong `ssd1306.c` và lý do không dùng lệnh `0x21`/`0x22`.
- [ ] Kiểm tra biên trong `ui.c`: `draw_chart()` khi dữ liệu phẳng (`hi == lo`) hoặc thay đổi đột ngột; độ dài chuỗi hiển thị có vượt quá 21 ký tự (scale 1) / 10 ký tự (scale 2) không?

#### Cụm 3 — UART & Đa luồng FreeRTOS (`webserial.c`, `pms7003.c`)
- [ ] Hiểu luồng dữ liệu giữa `ws_rx` và `app_main` qua `xQueueSend` / `xQueueReceive`; kiểm tra cách xử lý lệnh quá dài (`WEBSERIAL_OVERFLOW_LINE`).
- [ ] Hiểu cấu trúc frame 32 byte của PMS7003, cách `feed()` + `resync()` khôi phục đồng bộ khi nhiễu byte.
- [ ] Kiểm tra an toàn luồng (thread safety) trong `pms7003.c`: mọi biến dùng chung giữa `pms_rx` và `app_main` đều nằm trong `portENTER_CRITICAL(&s_lock)`?
- [ ] Kiểm tra giả định checksum 16-bit của `pms7003.c` bằng cách đối chiếu log `first valid frame` khi cắm phần cứng thật.

#### Cụm 4 — Luồng điều phối tổng (`main.c`)
- [ ] Tự vẽ lưu đồ khởi động (`app_main`) và vòng lặp chính 20 ms.
- [ ] Kiểm tra cách `esp_timer_get_time()` và `vTaskDelayUntil()` giữ nhịp sau các hàm blocking (như `run_frc()` ~4–6 giây hoặc `scd41_measure_single_shot()` ~5 giây).
- [ ] Kiểm tra xử lý lỗi: hàm nào đang bỏ qua giá trị trả về `esp_err_t`? Điều gì xảy ra nếu SCD41 hoặc OLED không có mặt ngay từ lúc khởi động?

### Giai đoạn 3: Kiểm tra chéo với yêu cầu nhóm (Alignment Review)
Đối chiếu từng phần của firmware với `project-idea.md` và `notes/week-04/user-requirements.md`:

- [ ] **N-01 (Thấy hiện tượng thay đổi theo hành động)**: Chu kỳ lấy mẫu 5s và cửa sổ biểu đồ ~10.7 phút có đủ rõ cho thí nghiệm đóng/mở cửa trong 1 tiết 45 phút không? Lệnh `LAB` và `MARK` có khớp quy trình bài lab dự kiến không?
- [ ] **N-02 (Đủ chính xác để tin)**: Chính sách `SCD41_ASC_ENABLE`, `SCD41_TEMP_OFFSET_C`, `SCD41_ALTITUDE_M`, `FRC_TARGET_PPM` (420 ppm vs nền ~425 ppm), và warm-up 30s của PMS7003 có đủ minh bạch và đáng tin không?
- [ ] **N-03 (Hiểu đúng con số, không hoang mang, không chẩn đoán y tế)**: Các mốc `800 / 1200 ppm` và nhãn `GOOD / MID / HIGH` có phù hợp không (so với mốc 1000 ppm của HCDC và 800 / 1500 ppm của GOV.UK)? Có nguy cơ gây hiểu nhầm y tế không?
- [ ] **N-06 (Giáo viên không chuyên vận hành được)**: Văn bản hiển thị trên OLED, thao tác 1 nút nhấn `BOOT` (nhấn ngắn vs giữ 3s) có dễ dùng và tránh bấm nhầm không?
- [ ] **Phạm vi sản phẩm**: Có tính năng nào vượt khỏi phạm vi chưa chốt của nhóm (như PMS7003) cần tách gọn bằng cờ biên dịch không?

### Giai đoạn 4: Kiểm chứng thực nghiệm (Build & Bench Test)
- [ ] Biên dịch kiểm tra cảnh báo bằng lệnh trong `coding/AGENTS.md` (không nạp mạch nếu chưa cần).
- [ ] Thử biên dịch với các tổ hợp cờ khác nhau: `PMS_ENABLE=0`, `SCD41_MODE=1`, `SCD41_MODE=2`, `APP_WEBSERIAL_PROTO=0`.
- [ ] Khi test trên mạch thật: thử rút cảm biến giữa chừng (I2C và UART), gửi lệnh sai cú pháp / quá dài qua Web Serial, nhấn nhả nút BOOT trước 3s để kiểm tra khả năng tự phục hồi.

---

## 3. Các điểm cần ưu tiên kiểm tra (phát hiện sơ bộ)

Các điểm dưới đây đã được nhận diện khi đọc sơ bộ `coding/src/` để nhóm đối chiếu và quyết định hướng xử lý:

1. **Phạm vi PMS7003 vs `user-requirements.md`**: `PMS_ENABLE` đang mặc định bằng `1` dù PM2.5 chưa chốt trong phạm vi lõi. Khi đặt `PMS_ENABLE 0`, màn hình khởi động (`main.c`) vẫn in `"SCD41 + PMS7003"` và `ui.c` vẫn xoay qua trang PM2.5 (`"PM: chua bat"`).
2. **Lỗi logic chế độ `SINGLE_SHOT` khi nhấn nút BOOT**: Lệnh `FRC` từ Web Serial đã chặn chế độ `SCD41_MODE_SINGLE_SHOT` (`main.c`), nhưng `poll_button()` gọi `run_frc()` lại chưa có điều kiện chặn tương ứng.
3. **Bỏ qua mã lỗi trả về ở `sensor_setup()`**: Các lệnh `scd41_set_temp_offset()`, `scd41_set_altitude()`, `scd41_set_asc()` trong `main.c` chưa kiểm tra `esp_err_t`.
4. **Ngưỡng CO2 & nhãn `GOOD / MID / HIGH`**: Đang dùng ngưỡng **[Giả định]** (`800 / 1200 ppm` trong `app_config.h` và `ui.c`), chưa đồng bộ với mốc tham chiếu trong `user-requirements.md` và cần đánh giá lại theo nhu cầu N-03.
5. **Thông báo OLED mang tính kỹ thuật**: Các chuỗi như `"hold BOOT: %d s"`, `"tha nut = cancel"`, `"FRC LOI / 0xFFFF / NACK"` (`main.c`, `ui.c`) pha trộn Anh–Việt và dùng mã lỗi phần cứng, chưa thân thiện với giáo viên không chuyên (N-06).
6. **Hardcode danh sách bài lab & lệch tài liệu nội bộ**: 4 mã lab (`DOOR`, `YEAST`, `DUST`, `FREE`) đang viết cứng trong `main.c`; bảng File map trong `coding/AGENTS.md` chưa cập nhật `pms7003.c/.h` và `webserial.c/.h`.

---

## 4. Mẫu ghi chép kết quả review (dành cho nhóm)

Khi review từng file, ghi lại nhận xét theo bảng để dễ tổng hợp và thảo luận trước khi sửa code:

| File / Dòng | Loại (Kỹ thuật / Yêu cầu / Học tập) | Mô tả vấn đề hoặc câu hỏi | Mức độ (Cao / Vừa / Thấp) | Đề xuất xử lý |
|---|---|---|---|---|
| `main.c` (dòng 311–315) | Kỹ thuật | Nút BOOT gọi `run_frc()` không chặn `SINGLE_SHOT` | Vừa | Đồng bộ điều kiện với lệnh `FRC` từ Web |
| `ui.c` (dòng 94–100) | Yêu cầu (N-03) | Nhãn `GOOD / MID / HIGH` là giả định | Cao | Chốt thang hiển thị với nhóm trước khi dùng trong lab |

---

## Nguồn tham khảo
- `project-idea.md` — định hướng tổng thể, tiêu chí giáo dục, độ chính xác và ràng buộc của dự án.
- `notes/week-04/user-requirements.md` — bản nháp nhu cầu người dùng (N-01 đến N-10) và nguyên tắc thiết kế.
- `coding/AGENTS.md` — quy tắc mã nguồn, lệnh build và bản đồ file trong `coding/src/`.
- Mã nguồn trực tiếp trong `coding/src/` (`app_config.h`, `CMakeLists.txt`, `i2c_bus.c/.h`, `scd41.c/.h`, `pms7003.c/.h`, `ssd1306.c/.h`, `button.c/.h`, `ui.c/.h`, `webserial.c/.h`, `main.c`).
- Datasheet tham chiếu trong `references/datasheet/` (`SCD41.PDF`, `SSD1306 Mono Inch OLED Display Datasheet.pdf`, `UM10204.pdf`, `esp32-wroom-32_datasheet_en.pdf`) — **[Nguồn]** được trích dẫn trong comment mã nguồn, cần đối chiếu từng trang ở Giai đoạn 2.

## Giả định cần kiểm chứng
- **[Giả định]** Bố cục 3 trang OLED, ngưỡng CO2 (`800 / 1200 ppm`) và danh sách 4 bài lab (`DOOR`, `YEAST`, `DUST`, `FREE`) chưa được kiểm chứng với giáo viên và học sinh.
- **[Suy luận]** Checksum 16-bit và ánh xạ `Data6 = PM10` của PMS7003 trong `pms7003.c` cần kiểm chứng bằng dữ liệu thật trên mạch.
- **[Giả định]** Chưa có `decisions.md`, nên việc giữ hay tách `PMS7003` khỏi firmware chính vẫn là câu hỏi mở cần nhóm chốt.

## Đối chiếu project-idea.md
- **Mục tiêu giáo dục (labs và sự tò mò)**: Giai đoạn 3 kiểm tra trực tiếp xem chu kỳ đo, biểu đồ xu hướng và cơ chế `LAB`/`MARK` có hỗ trợ hoạt động dự đoán – đo – giải thích trong 1 tiết học hay không.
- **Độ chính xác "đủ để tin"**: Giai đoạn 2 và 3 rà soát trực tiếp CRC-8, công thức chuyển đổi, offset nhiệt độ, độ cao, ASC/FRC và warm-up của cảm biến để tránh số đo sai lệch làm hỏng kết luận bài lab.
- **Ràng buộc**: Kiểm tra chặt việc không gắn nhãn chẩn đoán sức khỏe, sự thân thiện với giáo viên không chuyên, và giữ trạng thái **[Tham khảo]** cho phần cứng cho đến khi nhóm chốt `decisions.md`.
