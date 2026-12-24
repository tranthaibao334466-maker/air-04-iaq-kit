# IAQ Lab: bảng đo trên trình duyệt (Web Serial)

Trang web hiển thị dữ liệu CO2, nhiệt độ, độ ẩm (SCD41) và bụi PM1/PM2.5/PM10 (PMS7003) từ ESP32 qua cáp USB và gửi lệnh xuống thiết bị theo từng bài Lab. Phần cứng vẫn ở mức **[Tham khảo]**, chưa chốt trong `decisions.md`.

## 1. Cách mở

* Trình duyệt: Chrome hoặc Edge trên máy tính. Web Serial chỉ có trên các trình duyệt nhân Chromium bản desktop **[Kiến thức chung]**, xem bảng hỗ trợ ở MDN.
* Cách 1: mở trực tiếp file `index.html` bằng Chrome/Edge (nhấp đúp file).
* Cách 2: nếu trình duyệt chặn khi mở từ `file://`, chạy server tĩnh cục bộ rồi mở `http://localhost:8765`:

```powershell
py -m http.server 8765 --bind 127.0.0.1 --directory F:\tran-thai-bao\iaq\coding\web
```

* Nhấn "Kết nối ESP32", chọn cổng COM của bo mạch. Baud mặc định 115200, khớp `CONFIG_ESP_CONSOLE_UART_BAUDRATE`.
* Không có bo mạch thì nhấn "Thiết bị giả lập". Số liệu giả lập là **Số liệu giả định – thay bằng dữ liệu thật**.
* Đóng Serial Monitor của PlatformIO/Arduino trước khi kết nối, vì mỗi lúc chỉ một chương trình mở được cổng COM.

## 2. Cấu trúc file

| File | Vai trò |
|---|---|
| `index.html`, `style.css` | giao diện |
| `js/serial.js` | mở cổng Web Serial, tách dòng, ghi lệnh |
| `js/sim.js` | thiết bị giả lập nói cùng giao thức |
| `js/protocol.js` | phân tích dòng nhận được |
| `js/chart.js` | đồ thị canvas tự vẽ, không dùng thư viện ngoài |
| `js/labs.js` | định nghĩa Lab: các bước, nút đánh dấu, phân tích |
| `js/csv.js` | xuất và nạp CSV |
| `js/backup.js` | lưu cài đặt (`localStorage`), Wake Lock và sao lưu/khôi phục IndexedDB cho bài test 8h |
| `js/night_view.js` | giao diện đồ thị tổng hợp + 8 khung giờ và hoàn tất tự động của bài test đêm 8h |
| `js/link.js` | vòng đời kết nối Serial/Sim, hàng đợi lệnh/ack, xử lý gói tin và bảng điều khiển thiết bị |
| `js/app.js` | trạng thái dùng chung, điều phối bài lab/CSV, vòng render chính và nối sự kiện DOM |

Phía firmware: `coding/src/services/webserial.c/.h` (đọc lệnh, in JSON), `coding/src/app/cmd_handler.c/.h` (giải mã và điều phối lệnh) và `coding/src/app/lab_mgr.c/.h` (trạng thái lab & lịch 8h). Bật/tắt bằng `APP_WEBSERIAL_PROTO` trong `coding/src/config/app_config.h`.

## 3. Giao thức

Mỗi dòng ASCII kết thúc bằng `\n`, cùng cổng USB UART0 115200.

Máy tính gửi xuống ESP32: `<id> <LỆNH> [tham số]`, tối đa 63 ký tự. `id` là số do web tăng dần để ghép với ack.

| Lệnh | Tác dụng |
|---|---|
| `PING` | trả ack `pong` |
| `STATUS` | gửi dòng trạng thái `st` |
| `LAB START DOOR\|YEAST\|DUST\|FREE` | đặt lại đồng hồ lab, OLED hiện `L1`, `L2`, `L3` hoặc `FREE` |
| `LAB STOP` | kết thúc lab |
| `MARK <CODE>` | ghi mốc sự kiện theo đồng hồ thiết bị; `CODE` gồm 1–10 ký tự A-Z, 0-9, `_` |
| `MODE FAST\|LP` | đo định kỳ 5 s hoặc low power khoảng 30 s (SCD41 DS Table 4, tr.4) |
| `FRC [ppm]` | hiệu chuẩn cưỡng bức, 400–2000 ppm, mặc định `FRC_TARGET_PPM`; cảm biến phải chạy ít nhất 180 s (SCD41 DS mục 3.7.1, tr.12) |

ESP32 gửi lên: `@` + một đối tượng JSON. Dòng không bắt đầu bằng `@` (ví dụ log `I (123) app: ...`) chỉ hiện trong "Nhật ký serial".

| `t` | Ví dụ | Ý nghĩa |
|---|---|---|
| `hello` | `@{"t":"hello","fw":"iaq-ws/0.1","mode":"fast"}` | thiết bị vừa khởi động |
| `d` | `@{"t":"d","ms":123456,"lab_ms":4000,"co2":812,"temp":26.41,"rh":61.20}` | một mẫu đo; `lab_ms = -1` khi không có lab |
| `pm` | `@{"t":"pm","ms":125000,"lab_ms":-1,"st":"ok","n":3,"pm1":8,"pm25":12,"pm10":15,"c":[1520,450,80,10,2,0]}` | trung bình bụi mỗi 5 s (PMS7003, giá trị khí quyển, µg/m³); `c` = số hạt > 0.3/0.5/1.0/2.5/5.0/10 µm trong 0.1 L; `st` = `ok`, `warmup` (30 s đầu), `nodata` (10 s không có khung), `off`; khi `n = 0` các giá trị là `null` |
| `ev` | `@{"t":"ev","ms":180000,"lab_ms":60000,"code":"OPEN"}` | mốc sự kiện |
| `ack` | `@{"t":"ack","id":5,"ok":false,"msg":"FRC: can chay >= 180 s, con 40 s"}` | trả lời lệnh |
| `st` | `@{"t":"st","serial":"...","mode":"fast","period_s":5,...,"pm_st":"ok","pm_ok":120,"pm_err":0,"pm_ovf":0}` | trạng thái; `pm_*` = trạng thái PMS7003, số khung hợp lệ, khung lỗi, số lần tràn bộ đệm |

Web vẫn đọc được CSV kiểu cũ `t_s,co2_ppm,temp_c,rh_pct` từ firmware chưa có giao thức, nhưng ở chế độ chỉ xem: mốc sự kiện được ghi theo đồng hồ máy tính.

Một số quy ước:
* Lệnh dài quá 63 ký tự bị bỏ và thiết bị trả `ack` với `id = -1`. Lệnh sai cú pháp cũng trả `id = -1`.
* Web chờ `ack` tối đa 8 s (riêng FRC 15 s). Nếu `ack` đến trễ, web báo và gửi `STATUS` để đồng bộ lại trạng thái lab.
* `LAB START` khi đang có lab sẽ ghi mốc `STOP` cho lab cũ rồi bắt đầu lab mới.
* Trong bản build single shot, `MODE` và `FRC` gửi từ web bị từ chối.

Có thể thử lệnh bằng tay trong một serial monitor bất kỳ, ví dụ gõ `1 STATUS` rồi Enter.

## 4. Các bài Lab

* **Lab 1, Mở cửa, CO2 giảm nhanh cỡ nào?** Có các mốc `CLOSE` và `OPEN`. Trang tính tốc độ tăng khi cửa đóng, CO2 lúc mở, tốc độ giảm trong 3 phút đầu và thời gian giảm một nửa khoảng cách về mức ngoài trời. Mức ngoài trời mặc định là 420 ppm **[Giả định]**, chỉnh trong Cài đặt.
* **Lab 2, Men bánh mì "thở".** Có các mốc `BASE`, `WARM`, `COLD` và `LID_OPEN`. Trang tính độ dốc (ppm/phút, hồi quy tuyến tính) sau mỗi mốc rồi so sánh nước ấm với nước lạnh. Lượng men, lượng nước và kích thước hộp chỉ là gợi ý **[Giả định]**, cần làm thử trước khi đưa vào lớp.
* **Lab 3, Lau bảng phấn, bụi bay đi đâu?** Có các mốc `BASE`, `DUST`, `OPEN` và `NOTE`. Trang tính mức nền PM2.5/PM10 (trung bình từ `BASE` đến `DUST`), đỉnh sau khi lau bảng, độ tăng, tỉ lệ PM10/PM2.5 và thời gian giảm một nửa sau đỉnh. Kịch bản và thời lượng là gợi ý **[Giả định]**, cần làm thử trước khi đưa vào lớp. Độ tăng dưới 10 µg/m³ bị đánh dấu chưa đủ kết luận vì độ nhất quán của PMS7003 là ±10 µg/m³ ở 0–100 µg/m³ (datasheet V2.5, Technical Index) **[Nguồn]**.
* **Tự do.** Có các mốc `IN`, `OUT` và `NOTE`; kết quả có thêm PM2.5 thấp nhất và cao nhất.
* Mỗi đoạn phân tích bỏ 60 s đầu, vì thời gian đáp ứng τ63 của SCD41 là khoảng 60 s (SCD41 DS Table 1, tr.3) **[Nguồn]**.
* Trang cảnh báo khi CO2 vượt 5000 ppm. Dải đo có sai số được công bố của SCD41 là 400–5000 ppm, sai số ±(40 ppm + 5 % giá trị đọc) (SCD41 DS Table 1, tr.3) **[Nguồn]**.

Thêm một Lab mới:
1. Thêm một mục vào `IAQ.LABS` trong `js/labs.js`.
2. Nếu Lab cần một mã lab mới trên thiết bị, thêm một nhánh `LAB START <ID>` trong `handle_command()` (`main.c`). Mã mốc (`MARK`) thì không cần sửa firmware.

## 5. Lưu ý phần cứng

* Bo DevKit nối DTR/RTS vào EN/GPIO0 (mạch auto-reset). Khi mở cổng, web đặt DTR = RTS = false để ESP32 chạy chương trình bình thường **[Kiến thức chung]**. Bo có thể reset một lần lúc kết nối; khi đó web sẽ nhận dòng `hello`.
* Nếu ESP32 khởi động lại khi lab đang chạy, web sẽ báo và cần bấm "Bắt đầu lab" lại.
* Các mốc màu CO2 (800/1200 ppm) là mốc dạy học **[Giả định]**, không phải ngưỡng sức khỏe. Trang này không dùng để chẩn đoán y tế.

## Nguồn tham khảo

* Sensirion, SCD4x Datasheet v1.1 (04/2021), bản cục bộ `references/datasheet/SCD41.PDF`: Table 1 tr.3 (dải chính xác, thời gian đáp ứng), Table 4 tr.4 (chu kỳ đo), mục 3.7.1 tr.12 (FRC). https://sensirion.com/products/catalog/SCD41
* MDN, Web Serial API: https://developer.mozilla.org/en-US/docs/Web/API/Web_Serial_API
* WICG, Web Serial API (bản đặc tả): https://wicg.github.io/serial/
* Espressif, ESP-IDF UART driver: https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/peripherals/uart.html

## Giả định cần kiểm chứng

* Firmware mới chỉ được build, chưa nạp và chạy trên bo thật. Cần thử: kết nối, `1 STATUS`, đổi `MODE`, `MARK`, FRC.
* Việc đặt DTR/RTS = false có tránh được kẹt ở bootloader trên đúng bo DevKit của nhóm hay không.
* Mở trực tiếp bằng `file://` có dùng được Web Serial trên Chrome/Edge của trường hay không; nếu không thì dùng server cục bộ.
* Mức CO2 ngoài trời 420 ppm, các mốc 800/1200 ppm và công thức Lab 2 (lượng men, nhiệt độ nước, kích thước hộp) chưa có nguồn hoặc chưa thử thật.
* Log in từ ngắt (ISR) hoặc từ ROM không dùng chung khóa stdout, nên về lý thuyết có thể chen giữa một dòng `@{...}`. Khi đó web coi dòng đó là log và lệnh sẽ hết thời gian chờ. Rủi ro thấp, cần quan sát khi chạy thật.
* Mô hình giả lập chỉ để minh họa, không phản ánh phòng học hay men thật.

## Đối chiếu project-idea.md

* Mục 1 và 2 (labs khơi gợi tò mò): mỗi Lab có câu hỏi dự đoán, các bước, nút đánh dấu sự kiện và kết quả để so với dự đoán. Lab 2 là bài khác thường để tăng tò mò.
* Mục 4 ("accurate enough to trust"): trang ghi rõ dải chính xác của cảm biến, cảnh báo khi vượt dải, bỏ khoảng thời gian cảm biến còn trễ, và báo R² của đường xu hướng.
* Mục 4 (dễ cho giáo viên): các bước nằm ngay trên màn hình, chữ lớn để chiếu, chạy offline, không cần cài đặt; có chế độ giả lập để giáo viên tập trước.
* Mục 5 (ràng buộc): không chẩn đoán y tế, dữ liệu chỉ nằm trên máy, không gửi đi đâu, không thu thập thông tin cá nhân.
* Phần cứng vẫn là [Tham khảo], chưa được coi là quyết định.

## 5. Bụi PM (PMS7003)

* Phần cứng và cách nối: `notes/week-05/esp32-pms7003-uart-connection.md` (UART2, GPIO16/17, 4 dây) **[Tham khảo]**.
* Thẻ PM2.5, PM1, PM10 hiện trung bình 5 s gần nhất; "--" khi cảm biến đang khởi động hoặc mất dữ liệu, kèm lý do. Không gắn nhãn mức sức khỏe.
* Đồ thị bụi nằm dưới đồ thị CO2 và T/RH, cùng trục thời gian và mốc sự kiện. Bật/tắt đường PM1, PM10 bằng ô chọn. Vùng xám là trên 500 µg/m³ (ngoài dải hiệu dụng).
* Mục "Nâng cao" dưới đồ thị bụi hiện số hạt đếm được của lần đo gần nhất.
* CSV có thêm cột `pm1_ugm3, pm25_ugm3, pm10_ugm3, pm_st, n03, n05, n10, n25, n50, n100`. Mỗi dòng là một mẫu CO2, một mẫu bụi hoặc một mốc. File CSV cũ không có cột bụi vẫn mở được.
