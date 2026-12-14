# Kế hoạch Tiến độ Dự án Datalogger (STM32F407 + Zephyr RTOS)

Tài liệu theo dõi tổng quan các hạng mục còn thiếu cần hoàn thiện cho hệ thống Datalogger.

---

## 1. Lưu trữ Cấu hình Flash Persistence (Đã hoàn thành - Cơ chế Rolling Slot)
> **Hiện trạng**: Đã giải quyết triệt để lỗi `-22` (`-EINVAL`) của NVS và tình trạng mất cấu hình khi rút nguồn. Đã thay thế NVS bằng kiến trúc **Append-Only Rolling Slot** tối ưu riêng cho Sector 128KB của STM32F407.

- [x] **1.1. Khắc phục Root Cause lỗi NVS `-22`**:
  - Phát hiện nguyên nhân: `struct nvs_fs` trong Zephyr dùng kiểu `uint16_t sector_size` (tối đa 64KB), bị tràn số khi khai báo Sector 128KB (`0x20000 -> 0`).
  - Chuyển sang dùng trực tiếp Zephyr Flash Map API (`flash_area_read`, `flash_area_write`, `flash_area_erase`) trên phân vùng `storage_partition` (Sector 11: 128KB).
- [x] **1.2. Hiện thực cơ chế Append-Only Rolling Slot bảo vệ tuổi thọ Flash**:
  - Cấu trúc `flash_config_record_t` dài 592 bytes (căn gióng 8-byte), bao gồm Header 12B + 18 kênh (576B) + 4B padding.
  - Phân vùng 128KB chia được 221 slots. Mỗi lần lưu cấu hình chỉ ghi tịnh tiến vào slot trống kế tiếp mà **hoàn toàn không xóa sector**.
  - Chỉ khi ghi hết 221 slots mới xóa Sector 1 lần $\longrightarrow$ Nâng tuổi thọ Flash lên $> 2.2$ triệu lần lưu cấu hình.
- [x] **1.3. Chu trình phục hồi Boot-Sync & Tự khởi động Hardware Driver**:
  - Khi khởi động, quét nhanh các slot để lấy bản ghi có `config_version` cao nhất và CRC32 hợp lệ. Bỏ qua các slot ghi dở nếu bị mất nguồn đột ngột.
  - Tự động tra cứu `driver_registry_get_ops()` và gọi `driver_registry_init_channel_hw()` cho tất cả các kênh có `is_enabled == 1`.
  - Giữ cơ chế hoãn ghi 5 giây (`deferred_save_work`) để gom các thay đổi cấu hình liên tiếp.

---

## 2. Hoàn thiện FSM & Hệ thống Menu Thao tác tay (Button UI)
> **Hiện trạng**: FSM mới chỉ có INIT, IDLE, LOGGING, ERROR, DIAGNOSTIC; thiếu menu tương tác vật lý. Dù có AI vẫn cần luồng thao tác tay và xác nhận an toàn tại chỗ.

- [x] **2.1. Popup Xác nhận Cấu hình AI (AI Proposal Confirmation)**:
  - Khi AI gửi lệnh thay đổi cấu hình qua UART6 $\longrightarrow$ Màn hình hiện Popup thông báo: *"AI muốn đổi CH_xx sang [Mode/Sensor]. Đồng ý?"*.
  - Người dùng bấm nút cứng: **OK (Đồng ý áp dụng)** hoặc **CANCEL (Hủy bỏ/Giữ nguyên)**. Timeout 60s tự hủy và báo `COMM_ERR_TIMEOUT`.
- [x] **2.2. Khung sườn FSM Phân tầng & Động cơ Multi-tap 16 nút**:
  - Đã tích hợp bàn phím Multi-tap ITU E.161 qua 74HC165 (Numeric Zero-latency, Text mode 700ms timeout commit, Navigation mode).
  - Đã xây dựng khung điều phối FSM: `INIT`, `HOME_DASHBOARD`, `AUTH_LOGIN`, `MAIN_MENU`, `SUBMENU_LIST`, `EDIT_ENUM`, `EDIT_NUMERIC`, `SAVE_CONFIRM`, `ALARM_POPUP`, `DIAGNOSTICS_LIVE`, `SCREENSAVER_SLEEP`.
  - Cơ chế bảo vệ toàn cục: Inactivity Timeout 60s tự thoát về Dashboard, Screensaver 5 phút tắt đèn nền LCD, Dirty Flag rendering.

- [ ] **2.3. Danh mục Hoàn thiện Chi tiết FSM & Vá Lỗi Kiến trúc (Pending Backlog)**:
  - [ ] **2.3.1. Quy trình POST tại `FSM_STATE_INIT`**:
    - Chạy Power-On Self-Test kiểm tra phần cứng lúc khởi động: Flash NVS (Sector 11), RTC DS1307/STM32, thẻ nhớ microSD (SPI/SDIO), UART ESP32.
    - Hiển thị trạng thái kiểm tra dạng checklist (OK / FAIL). Chuyển sang trạng thái dừng khẩn cấp (`FATAL_INIT_ERROR`) nếu hỏng Flash/phần cứng cốt lõi thay vì tự động nhảy vào Dashboard.
    - check version firmware hiện tại
  - [ ] **2.3.2. Màn hình phụ System Telemetry tại `FSM_HOME_DASHBOARD`**:
    - Màn hình phụ hiển thị trạng thái trạm: Điện áp nguồn 24V, dung lượng thẻ nhớ SD còn trống, số lượng bản ghi chưa đẩy lên server.
    - Gán phím chuyển đổi nhanh giữa *Sensor Telemetry View* và *System Telemetry View* (sử dụng phím `*` hoặc `#`).
  - [x] **2.3.3. Siết chặt bảo mật mã PIN tại `FSM_AUTH_LOGIN`**:
    - Quản lý mã PIN động lưu trong Flash Rolling Slot (thay vì kiểm tra lỏng `strlen >= 4`). Mã PIN mặc định "1234", hỗ trợ độ dài 4-6 ký tự số.
    - Bộ đếm số lần nhập sai (`failed_attempts`): Khóa phím tạm thời (Lockout 30s với bộ đếm thời gian hiển thị đếm ngược trên LCD) khi nhập sai quá 3 lần để chống brute-force.
    - Tích hợp giao diện "Đổi mã PIN hệ thống" trong `SUBMENU_SYSTEM_RTC` mục 0 (`EDIT_TARGET_SYS_PIN`).
    - Hỗ trợ đổi mã PIN từ xa qua Giọng nói / App di động qua bản tin UART `COMM_CMD_SET_PIN (0x20)` có xác thực mã PIN cũ.
  - [ ] **2.3.4. Cơ chế Cửa sổ trượt (Sliding Viewport) cho Menu List**:
    - Giải quyết lỗi tràn màn hình (Viewport Overflow) khi danh sách $\ge 8$ mục (mở rộng danh sách đủ 18 kênh vật lý).
    - Thêm biến `viewport_start_idx` và tính toán cuộn động (Sliding Window 6 dòng) để con trỏ không bị biến mất khỏi LCD.
  - [x] **2.3.5. Kết nối toàn diện các Submenu & Edit Targets còn trống**:
    - `SUBMENU_CLOUD_UPLINK`: Nối luồng chọn Giao thức (`MQTT`/`HTTP`/`WEBSOCKET`), nhập Broker Host/IP, Port, Chu kỳ Uplink.
    - `SUBMENU_ALARM_THRESHOLD`: Nối luồng cài đặt ngưỡng cảnh báo cao/thấp (`alarm_high`, `alarm_low`), độ trễ Hysteresis, thời gian chống dội Debounce, bật/tắt phát hiện đứt vòng 4-20mA.
    - `SUBMENU_SYSTEM_RTC`: Nối luồng Đổi mã PIN, cài đặt thời gian chờ tắt đèn nền (Screensaver Timeout: 1m, 5m, 10m, Always ON), Cold Reboot.
    - `SUBMENU_COMMUNICATION`: Nối luồng chọn Baudrate UART ESP32 và Baudrate RS485 Modbus.
    - Hỗ trợ nhập số thực có dấu âm/dương (`+/-` qua phím `#`) và dấu chấm (`.` qua phím `*`) trong `EDIT_NUMERIC`.
  - [x] **2.3.6. Vá lỗi kiến trúc: Rollback Desync Bug tại `FSM_STATE_SAVE_CONFIRM`**:
    - Hiện trạng: Khi chỉnh sửa trong `EDIT_ENUM`/`EDIT_NUMERIC`, hàm `channel_manager_configure()` cập nhật trực tiếp vào RAM. Khi người dùng bấm `[BACK]` (Hủy bỏ) ở `SAVE_CONFIRM`, hệ thống chỉ đặt `config_dirty = false` mà không khôi phục RAM $\longrightarrow$ RAM bị lệch pha với Flash.
    - Giải pháp: Đã hiện thực `channel_manager_restore_from_flash()` khi bấm `[BACK]` hoặc Inactivity Timeout 60s để khôi phục toàn bộ 18 kênh, mã PIN, Cloud, Debounce, Screensaver từ Flash về RAM và tái khởi tạo hardware driver. Thêm cờ `save_lock` chặn hoàn toàn deferred save timer (10s) ghi lén khi người dùng đang ở trong Menu.
  - [x] **2.3.7. Vá lỗi kiến trúc: Alarm Popup Trap Loop tại `FSM_STATE_ALARM_POPUP`**:
    - Hiện trạng: Kích hoạt Popup đang theo mức (Level-triggered). Khi có lỗi phần cứng liên tục (`max_sev >= FAULT_SEV_CRITICAL`), người dùng bấm ACK thoát ra Dashboard thì đúng 1 giây sau FSM lại tự động nhảy vào Popup $\longrightarrow$ Kẹt vĩnh viễn không thể vào menu.
    - Giải pháp: Đã chuyển sang kích hoạt theo sườn (Edge-triggered) kèm cơ chế Snooze Timer 60s (`alarm_acknowledged`, `alarm_ack_timestamp_ms`). Khi người dùng bấm ACK, FSM thoát về Dashboard và giữ yên lặng trong 60s cho cùng mã lỗi, hiển thị icon cảnh báo không che màn hình. Tự động xóa trạng thái ACK khi lỗi được khắc phục (`max_sev < FAULT_SEV_CRITICAL`).
  - [ ] **2.3.8. Màn hình Chẩn đoán chuyên sâu tại `FSM_STATE_DIAGNOSTICS_LIVE`**:
    - Hiển thị trực tiếp giá trị thô (**Raw ADC mV**, **Raw Modbus Register Hex**) song song với giá trị vật lý đã calib để kỹ sư đối soát phần cứng tại chỗ.
  - [ ] **2.3.9. Tích hợp Ngoại vi Còi Buzzer & Đèn Báo**:
    - Kích hoạt còi Buzzer kêu ngắt quãng khi FSM vào `ALARM_POPUP`. Tắt còi ngay khi người dùng bấm phím ACK (ENTER/BACK).
  -  [ ] **2.3.10. Cơ chế safe check và hiển thị nhưng thay đổi config dc thay đổi lên màn hình để user nhấn accept hoặc gưir lệnh đồng ý áp dụng config**

Cấu trúc bàn phím:
Cột 1 (BTN 1, 5, 9, 13): [1 . , ?], [4 ghi], [7 pqrs], [* Shift / .]

  
Cột 2 (BTN 2, 6, 10, 14): [2 abc], [5 jkl], [8 tuv], [0 Space]

  
Cột 3 (BTN 3, 7, 11, 15): [3 def], [6 mno], [9 wxyz], [# Symbol / +/-]

  
Cột 4 (BTN 4, 8, 12, 16): [UP], [DOWN], [BACK / DEL], [ENTER / OK]

Datalogger behavior:
FSM_STATE_INIT: 

- Hiển thị: Logo hãng, phiên bản Firmware, trạng thái kiểm tra phần cứng (SD Card OK/Err, RTC OK/Err, Flash Config OK, Kết nối RS485/ESP32...).

- Chuyển trạng thái: Tự động chuyển sang màn hình chính sau 2–3 giây hoặc báo lỗi nếu hỏng bộ nhớ nghiêm trọng

FSM_HOME_DASHBOARD(state thay thế cho FSM ILDE và FSM LOGGING)

Hiển thị: Giá trị đo lường thời gian thực (Real-time) của các kênh cảm biến (VD: CH1: 28.5C | RUN or  CH1: 28.5C | ERROR nếu có lỗi), trạng thái ghi dữ liệu ([REC] hoặc [STOP]), biểu tượng sóng Wi-Fi/4G, thời gian thực (RTC).

Tương tác phím:

    UP / DOWN: Cuộn qua các trang kênh (nếu thiết bị có 8–16 kênh mà LCD chỉ hiện được 2–4 kênh/lần).

    LEFT / RIGHT: Chuyển nhanh sang xem trạng thái hệ thống (System Status: dung lượng thẻ nhớ trống, điện áp nguồn 24V, trạng thái hàng đợi Store-and-Forward).

    ENTER(phím E): Yêu cầu vào Menu cài đặt (đẩy qua trạng thái nhập mật khẩu FSM_AUTH_LOGIN).


FSM_AUTH_LOGIN:

Hiển thị: Yêu cầu nhập mã PIN 4–6 chữ số (ENTER PIN: ****).

Tương tác phím: 0-9 để nhập số, BACK/DEL để xóa, ENTER để xác nhận. Sai 3 lần sẽ khóa phím tạm thời hoặc đẩy về HOME_DASHBOARD.

FSM_MAIN_MENU:

Hiển thị: Danh sách cuộn các phân hệ chức năng:

    Channel Config (Cấu hình kênh đo)

    CONFIG PROTOCOL(đặt cho tui tên khác. Mục đích của state này là để config các giao thức để dẩy data lên server có thể thông qua MQTT, hoặc websocket, ethernet,...)

    Logging & Storage (Chu kỳ ghi & Thẻ nhớ. Bắt đầu/Dừng ghi log)

    Communication (Cấu hình Modbus/RS485/Network)

    Alarm & Threshold (Cảnh báo ngưỡng)

    System & RTC (Thời gian, Mật khẩu, Reset)

    Diagnostics / I/O Test (Kiểm tra phần cứng)

Tương tác phím: UP/DOWN di chuyển con trỏ >, ENTER đi sâu vào Sub-menu, Back thoát về HOME_DASHBOARD.


STATE_SUBMENU_LIST (Danh sách Tham số Con):

    Ví dụ khi vào Channel Config, sẽ hiện danh sách CH1 đến CH8. Khi chọn CH1, sẽ hiện: Enable/Disable, Sensor Type (4-20mA / 0-10V / Modbus), Scale Min/Max, Unit.

STATE_EDIT_ENUM (Chỉnh sửa dạng Chọn Lựa):

    Dùng cho: Chọn chuẩn giao tiếp (RS485 / ADC), chọn Baudrate (9600 / 115200), chọn chế độ Bật/Tắt.

    Tương tác phím: Giá trị hiện tại nhấp nháy (hoặc nằm trong dấu [...]). Bấm UP/DOWN hoặc LEFT/RIGHT để xoay vòng các lựa chọn có sẵn. Bấm ENTER để chốt, ESC để hủy bỏ thay đổi.

STATE_EDIT_NUMERIC (Chỉnh sửa dạng Nhập Số):

    Dùng cho: Nhập hệ số hiệu chuẩn (Calibration Gain/Offset), ngưỡng cảnh báo (High/Low Limit), chu kỳ lấy mẫu (Sampling Interval - giây), Slave ID Modbus.

    Tương tác phím: Bấm trực tiếp phím số 0-9, phím dấu chấm thập phân . (thường gán cho phím *), phím đổi dấu âm/dương +/- (gán cho phím #), LEFT/RIGHT di chuyển con trỏ chữ số.

STATE_SAVE_CONFIRM (Xác nhận Lưu Cấu hình):

    Khi người dùng thoát khỏi menu cấu hình có sự thay đổi dữ liệu, thiết bị hỏi: Save changes? [YES] / [NO].

    Nếu chọn YES(hay phím Enter), hệ thống mới thực hiện ghi xuống Flash nội (hoặc EEPROM) và phát tín hiệu cập nhật lại bảng thanh ghi cấu hình động (Dynamic Register Table) để tránh ghi Flash liên tục gây mòn sector.


 STATE_ALARM_POPUP (Thông báo Lỗi / Cảnh báo Khẩn cấp):
    Kích hoạt: Ngắt từ cảm biến vượt ngưỡng (Over-range), đứt dây vòng dòng 4-20mA (dòng < 3.6mA), đầy thẻ nhớ SD, mất kết nối với module truyền thông.
    Hiển thị: Ghi đè lên màn hình hiện tại (hoặc nhấp nháy đèn nền LCD + còi Buzzer kêu), ghi rõ mã lỗi (ERR_02: CH1 OPEN CIRCUIT).
    Tương tác phím: Bấm ENTER hoặc ACK để xác nhận đã biết lỗi (tắt còi Buzzer nhưng vẫn giữ biểu tượng cảnh báo trên màn hình chính cho đến khi lỗi được khắc phục).
 
 STATE_DIAGNOSTICS_LIVE (Chế độ Kiểm tra & Hiệu chuẩn tại chỗ):Dành cho kỹ sư bảo trì. Màn hình hiển thị giá trị thô (Raw ADC / Raw Hex Modbus) song song với giá trị đã quy đổi vật lý. Hoặc kèm với danh sách mã lỗi hiện tại để tham vấn AI 
 
 STATE_SCREENSAVER_SLEEP (Tiết kiệm năng lượng / Bảo vệ LCD):Nếu sau $N$ phút (VD: 5 phút) không có nút nào được bấm, tắt đèn nền LCD (Backlight OFF) hoặc đưa màn hình về chế độ hiển thị tối giản. Khi bấm bất kỳ phím nào, phím đầu tiên chỉ có tác dụng đánh thức đèn nền (Wake-up) chứ không thực thi lệnh của phím đó (tránh bấm nhầm khi màn hình tối).   


 Global Timeout (Bộ đếm thời gian tự thoát): Ở bất kỳ trạng thái nào trong Menu hoặc Edit, nếu người dùng bỏ đi mà không bấm phím trong 60–120 giây, FSM phải tự động hủy thao tác đang dở và nhảy về STATE_HOME_DASHBOARD (tránh treo ở chế độ Edit làm ngưng trệ các tác vụ khác hoặc lộ mật khẩu).

Cơ chế Dirty Flag (Cờ báo bẩn màn hình): Không vẽ lại toàn bộ LCD trong vòng lặp liên tục (gây nhấp nháy và tốn chu kỳ CPU/giao tiếp I2C/SPI). Chỉ gọi hàm LCD_Render() khi có sự kiện chuyển State, có phím bấm mới, hoặc có cờ cập nhật dữ liệu cảm biến định kỳ (VD: mỗi 500ms).
---

## 3. Hệ thống Quản lý & Chẩn đoán Lỗi (Fault Management & Auto-Healing)
> **Hiện trạng**: Mới có khung `fault_manager`, chưa có cơ chế tự động quét lỗi toàn diện và tự phục hồi.

- [ ] **3.1. Xác định phạm vi phát hiện lỗi**:
  - **Lỗi Cảm biến / Đo lường**:
    - Dùng ngưỡng (Threshold / Limits): Vượt ngưỡng `alarm_low`, `alarm_high`.
    - Dùng tín hiệu vật lý: Đứt dây tín hiệu Analog (0V / 3.3V out-of-range), mất kết nối RS485 (timeout / CRC fail).
    - Tích hợp mô hình AI: Đánh giá bất thường dữ liệu (xu hướng biến thiên đột ngột, kẹt giá trị).
  - **Lỗi Phần cứng Bo mạch**:
    - Mất kết nối ngoại vi (I2C, SPI, Flash NVS đầy/hỏng), sụt áp nguồn.
- [ ] **3.2. Hiển thị Lỗi trên Màn hình LCD**:
  - Cập nhật giao diện `DIAGNOSTIC`: Hiển thị rõ tên lỗi, kênh bị lỗi và thời điểm xảy ra.
- [ ] **3.3. Cơ chế Tự kiểm tra & Tự phục hồi (Auto-Healing Recheck)**:
  - Định kỳ chạy background worker kiểm tra lại các kênh/ngoại vi đang báo lỗi.
  - Nếu kết nối vật lý đã được cắm lại hoặc cảm biến hoạt động bình thường trở lại $\longrightarrow$ Tự động xóa cờ lỗi và chuyển FSM từ `ERROR` / `DIAGNOSTIC` quay về `IDLE` / `LOGGING`.

---

## 4. Ghi Log Dữ liệu vào thẻ nhớ microSD
> **Hiện trạng**: Chưa kích hoạt luồng lưu trữ file log thẻ nhớ.

- [ ] **4.1. Driver phần cứng Thẻ nhớ**:
  - Cấu hình SPI / SDIO cho khe cắm thẻ microSD trên bo mạch.
  - Tích hợp subsystem FATFS của Zephyr (`CONFIG_DISK_ACCESS`, `CONFIG_FILE_SYSTEM`).
- [ ] **4.2. Luồng ghi Datalogger CSV**:
  - Tạo file theo ngày: `/SD:/LOG_YYYYMMDD.csv`.
  - Ghi định kỳ các kênh đang active theo chu kỳ logging: `Timestamp, CH1_Val, CH2_Val, ...`.
  - Bộ đệm an toàn (Buffer Flush) chống hỏng hệ thống file khi mất nguồn đột ngột.

---

## 5. Tối ưu Kiến trúc & Chuẩn hóa Giao thức TLV (Code Reuse)
> **Hiện trạng**: Đã chuyển đổi `FSM_STATE_EDIT_ENUM` và `FSM_STATE_EDIT_NUMERIC` sang bảng `s_param_table[]` (Table-Driven). Cần tiếp tục chuẩn hóa giao thức UART sang TLV để loại bỏ 21 struct rời rạc trong `com_protocol.h`.

- [x] **5.1. Table-Driven cho `app_fsm.c` (Phase 1 - Render & Commit)**:
  - Gom 23+ `EDIT_TARGET_*` vào bảng `s_param_table[]` (`.rodata` trên Flash) với `param_desc_t` và `commit_fn`.
  - Xóa bỏ 4 khối `switch-case` lặp lại trong `EDIT_ENUM` và `EDIT_NUMERIC`.
- [ ] **5.2. Chuyển đổi Giao thức UART sang TLV (Type-Length-Value)**:
  - Định nghĩa 2 lệnh chung `CMD_TLV_SET` / `CMD_TLV_GET` với cấu trúc Payload: `[Scope (1B)] | [Type (1B) | Length (1B) | Value (N bytes)]...`.
  - Áp dụng Parser 2-pass (Validate-then-Commit) để đảm bảo tính toàn vẹn giao dịch (Atomicity) và Forward Compatibility (bỏ qua `Type` lạ nhờ `Length`).
  - Thay thế dần các struct cấu hình đơn lẻ trong `com_protocol.h`, đồng bộ với ESP32 AI Gateway.
- [ ] **5.3. Mở rộng Table-Driven & Tách lớp (Phase 2)**:
  - Bổ sung `load_fn` vào `param_desc_t` để gộp logic mở Edit từ `SUBMENU_LIST`.
  - Tách phần vẽ màn hình nghiệp vụ ra khỏi `bsp_lcd_zephyr.c` lên tầng `app/`.

---

## Bảng theo dõi tiến độ tổng thể

| Hạng mục | Mức độ ưu tiên | Trạng thái | Ghi chú |
| :--- | :---: | :---: | :--- |
| **1. Flash Persistence (Rolling Slot)** | **P0 (Khẩn cấp)** | 🟢 Hoàn thành | Bền 2.2 triệu lần ghi, tự nạp driver sau reboot |
| **2. FSM Menu Nút bấm & Popup AI** | **P1 (Quan trọng)** | 🟡 Hoàn thiện Backlog & Vá lỗi | Xong khung FSM + Keypad + Popup AI; đang hoàn thiện Submenus, Viewport & 2 lỗi kiến trúc |
| **3. Fault Detection & Auto-Healing** | **P1 (Quan trọng)** | 🟡 Đang nghiên cứu | Phân loại lỗi phần cứng vs cảm biến |
| **4. Ghi Log thẻ microSD** | **P2 (Tính năng)** | 🔴 Chưa bắt đầu | Lưu trữ dữ liệu lịch sử dài hạn |
| **5. Tối ưu Kiến trúc & Giao thức TLV** | **P1 (Quan trọng)** | 🟡 Đang thực hiện | Xong Table-Driven Phase 1 (`s_param_table[]`); tiếp theo: TLV Protocol |



#Kết quả
Bài Test 1: Kiểm thử tách bạch Pure C99 cho src/services/
=== BẢNG KIỂM THỬ GIAO THỨC NHỊ PHÂN UART6 (MỤC 6.1.3) ===

| Kịch bản lệnh | Kỳ vọng | Thực tế nhận | Thời gian phản hồi | Đánh giá |
|---|---|---|---|---|
| 0x01 PING (x20) | 0x81 PONG | 0x81 (20/20) | 15.16 ms | **PASS** |
| Bad CRC16 Inject | Silent Drop (0B) | Rx=0B | 80.00 ms (timeout) | **PASS** |
| 0x02 READ CH1 | 0x82 (10B) | 0x82 st=0 val=0.00 | 16.30 ms | **PASS** |
| 0x10 Short Payload | 0xFF NACK (0x05) | 0xFF err=0x05 | 15.18 ms | **PASS** |
| 0x10 Conflict PA5 (CH7&8) | 0xFF NACK (0x10) | 0xFF err=0x10 | 15.42 ms | **PASS** |
| 0x10 Block CH18 (UART6) | 0xFF NACK (0x11) | 0xFF err=0x11 | 15.44 ms | **PASS** |
| 0x18 SET_OUTPUT CH12 | 0x80 ACK (ON/OFF) | 0x80 ACK | 27.59 ms | **PASS** |
| 0x1A DYNAMIC_TELEM | 0x9A (7+6N B) | 0x9A active_ch=1 (13B) | 16.74 ms | **PASS** |




Bài Test 2: Đo Jitter chu kỳ lấy mẫu 50 ms & 100 ms dưới tải kép (HMI + UART 0x1A)
RTT Log:
=== ĐANG KHỞI ĐỘNG RTT SERVER QUA CỔNG NẠP ST-LINK ===
Chờ kết nối ST-Link...
Đã kết nối! Bắt đầu đọc log thời gian thực (Nhấn Ctrl+C để thoát):
------------------------------------------------------------------
[00:09:03.695,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=360) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:08.696,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=365) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:13.696,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=370) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:18.697,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=375) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:23.697,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=380) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:25.028,000] <inf> channel_mgr: Da cau hinh CH_01 [CH_01] -> Version: 6, Hen gio luu Flash sau 100s
[00:09:27.582,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=50) | avg=50100us min=50100us max=50100us p2p=0us max_err=100us exec=16us | raw=0.3140 val=31.400 ok=1
[00:09:28.698,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=385) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:30.087,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=100) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3130 val=31.300 ok=1
[00:09:32.592,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=150) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3230 val=32.300 ok=1
[00:09:33.698,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=390) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:35.097,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=200) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3230 val=32.300 ok=1
[00:09:37.602,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=250) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3230 val=32.300 ok=1
[00:09:38.699,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=395) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:40.107,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=300) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3230 val=32.300 ok=1
[00:09:42.612,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=350) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3240 val=32.400 ok=1
[00:09:43.699,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=400) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:45.117,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=400) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3240 val=32.400 ok=1
[00:09:47.622,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=450) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3230 val=32.300 ok=1
[00:09:48.700,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=405) | avg=1000100us min=1000098us max=1000102us p2p=4us max_err=102us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:50.127,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=500) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3240 val=32.400 ok=1
[00:09:52.632,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=550) | avg=50100us min=50098us max=50102us p2p=4us max_err=102us exec=19us | raw=0.3260 val=32.600 ok=1
[00:09:53.700,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=410) | avg=1000100us min=1000098us max=1000102us p2p=4us max_err=102us exec=2us | raw=0.0000 val=0.000 ok=1
[00:09:55.137,000] <inf> channel_mgr: [JITTER] CH_01 T=50ms N=50(tot=600) | avg=50099us min=50098us max=50102us p2p=4us max_err=102us exec=16us | raw=0.3250 val=32.500 ok=1
[00:09:55.292,000] <inf> channel_mgr: Da cau hinh CH_01 [CH_01] -> Version: 7, Hen gio luu Flash sau 100s
[00:09:58.701,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=415) | avg=1000099us min=1000098us max=1000100us p2p=2us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:10:00.397,000] <inf> channel_mgr: [JITTER] CH_01 T=100ms N=50(tot=50) | avg=100100us min=100098us max=100102us p2p=4us max_err=102us exec=16us | raw=0.3230 val=32.300 ok=1
[00:10:03.701,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=420) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:10:05.402,000] <inf> channel_mgr: [JITTER] CH_01 T=100ms N=50(tot=100) | avg=100100us min=100082us max=100118us p2p=36us max_err=118us exec=16us | raw=0.3240 val=32.400 ok=1
[00:10:08.702,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=425) | avg=1000100us min=1000098us max=1000102us p2p=4us max_err=102us exec=2us | raw=0.0000 val=0.000 ok=1
[00:10:10.407,000] <inf> channel_mgr: [JITTER] CH_01 T=100ms N=50(tot=150) | avg=100100us min=100100us max=100102us p2p=2us max_err=102us exec=19us | raw=0.3270 val=32.700 ok=1
[00:10:13.702,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=430) | avg=1000100us min=1000100us max=1000101us p2p=1us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:10:15.412,000] <inf> channel_mgr: [JITTER] CH_01 T=100ms N=50(tot=200) | avg=100099us min=100098us max=100102us p2p=4us max_err=102us exec=16us | raw=0.3250 val=32.500 ok=1
[00:10:18.703,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=435) | avg=1000100us min=1000099us max=1000102us p2p=3us max_err=102us exec=2us | raw=0.0000 val=0.000 ok=1
[00:10:20.417,000] <inf> channel_mgr: [JITTER] CH_01 T=100ms N=50(tot=250) | avg=100100us min=100096us max=100104us p2p=8us max_err=104us exec=16us | raw=0.3240 val=32.400 ok=1
[00:10:23.703,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=440) | avg=1000099us min=1000098us max=1000102us p2p=4us max_err=102us exec=2us | raw=0.0000 val=0.000 ok=1
[00:10:25.422,000] <inf> channel_mgr: [JITTER] CH_01 T=100ms N=50(tot=300) | avg=100100us min=100096us max=100104us p2p=8us max_err=104us exec=16us | raw=0.3250 val=32.500 ok=1
[00:10:28.704,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=445) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1

Jilter test:


--- KẾT QUẢ PHÍA UART GATEWAY TRONG PHA GÂY TẢI ---
  - Tổng số gói 0x1A đã gửi : 596
  - Phản hồi 0x9A hợp lệ CRC: 596/596 (Tỉ lệ lỗi/mất gói: 0.00%)
  - Độ trễ phản hồi 0x9A    : TB = 16.70 ms | Max = 33.93 ms
  -> Đối chiếu dòng [JITTER] CH_01 trên cửa sổ view_rtt.sh để chép avg/min/max/p2p (µs) vào báo cáo!

=== ĐO JITTER LẤY MẪU CH1 (100 ms) & GÂY TẢI KÉP UART 0x1A + HMI (MỤC 6.1.4) ===
[*] Hãy mở song song một cửa sổ terminal chạy: ./scripts/view_rtt.sh
[+] Đã đặt CH1 sample_interval_ms = 100 ms.

[Pha 1 - Baseline Rảnh] Chờ 15s KHÔNG gửi UART, KHÔNG bấm phím để lấy log [JITTER] nền trên RTT...

[Pha 2 - Tải Kép UART 0x1A (40 Hz) + Bấm phím Menu LCD]
    >>> HÃY LIÊN TỤC BẤM PHÍM LẬT MENU / CUỘN MÀN HÌNH TFT LCD TRONG LÚC SCRIPT BẮN 0x1A! <<<

--- KẾT QUẢ PHÍA UART GATEWAY TRONG PHA GÂY TẢI ---
  - Tổng số gói 0x1A đã gửi : 595
  - Phản hồi 0x9A hợp lệ CRC: 595/595 (Tỉ lệ lỗi/mất gói: 0.00%)
  - Độ trễ phản hồi 0x9A    : TB = 16.92 ms | Max = 34.64 ms
  -> Đối chiếu dòng [JITTER] CH_01 trên cửa sổ view_rtt.sh để chép avg/min/max/p2p (µs) vào báo cáo!


## TEST 3:
event 1,2: 
[00:00:00.000,000] <inf> main: ==============================================
[00:00:00.000,000] <inf> main:   DATALOGGER BKIT STM32F407 - ZEPHYR RTOS     
[00:00:00.000,000] <inf> main: ==============================================
[00:00:00.000,000] <inf> channel_mgr: Mo Flash storage_partition thanh cong (size 131072 bytes, slot_size 1024 bytes)
[00:00:00.002,000] <inf> channel_mgr: Khoi phuc thanh cong cau hinh tu Flash Slot 4 (offset 0x01000)! Magic: 0x55AA2001, Version: 8, CRC: 0x5959A4EA, PIN: 1234, Cloud: broker.emqx.io:1883
[00:00:00.002,000] <inf> channel_mgr: Khoi dong lai CH_01 (Mode: 1, Interval: 250ms)
[00:00:00.002,000] <inf> channel_mgr: Khoi dong lai CH_12 (Mode: 4, Interval: 1000ms)
[00:00:00.239,000] <inf> main: He thong da khoi dong thanh cong. Bat dau FSM loop...
[00:00:05.254,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=20) | avg=250100us min=250100us max=250100us p2p=0us max_err=100us exec=16us | raw=0.3270 val=32.700 ok=1
[00:00:06.002,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=5) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:10.256,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=40) | avg=250100us min=250099us max=250101us p2p=2us max_err=101us exec=16us | raw=0.3260 val=32.600 ok=1
[00:00:11.003,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=10) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:15.258,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=60) | avg=250100us min=250099us max=250101us p2p=2us max_err=101us exec=16us | raw=0.3250 val=32.500 ok=1
[00:00:16.003,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=15) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:20.260,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=80) | avg=250100us min=250099us max=250101us p2p=2us max_err=101us exec=16us | raw=0.3250 val=32.500 ok=1
[00:00:21.004,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=20) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:25.262,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=100) | avg=250100us min=250099us max=250101us p2p=2us max_err=101us exec=16us | raw=0.3260 val=32.600 ok=1
[00:00:26.004,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=25) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:30.264,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=120) | avg=250099us min=250099us max=250100us p2p=1us max_err=100us exec=16us | raw=0.3250 val=32.500 ok=1
[00:00:31.005,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=30) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:35.266,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=140) | avg=250100us min=250099us max=250101us p2p=2us max_err=101us exec=16us | raw=0.3250 val=32.500 ok=1
[00:00:36.005,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=35) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:40.268,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=160) | avg=250100us min=250099us max=250101us p2p=2us max_err=101us exec=16us | raw=0.3250 val=32.500 ok=1
[00:00:41.006,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=40) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:45.270,000] <inf> channel_mgr: [JITTER] CH_01 T=250ms N=20(tot=180) | avg=250100us min=250099us max=250101us p2p=2us max_err=101us exec=16us | raw=0.3260 val=32.600 ok=1
[00:00:46.006,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=45) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:00:47.997,000] <inf> channel_mgr: Da cau hinh CH_01 [CH_01] -> Version: 9, Hen gio luu Flash sau 100s
[00:00:48.039,000] <inf> channel_mgr: Luu cau hinh vao Flash Slot 5 (offset 0x01400) thanh cong! Magic: 0x55AA2001, Ver: 9, CRC: 0xFBEFB97F


event 3:
[00:01:31.011,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=90) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:01:32.727,000] <inf> channel_mgr: Da cau hinh CH_01 [CH_01] -> Version: 10, Hen gio luu Flash sau 100s
[00:01:36.011,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=95) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=2us | raw=0.0000 val=0.000 ok=1
[00:01:36.227,000] <wrn> channel_mgr: CH_01 vuot nguong >= 3s -> Kich hoat ma loi 0x1004 (val=326.67)
[00:01:41.012,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=100) | avg=1000100us min=1000099us max=1000101us p2p=2usmax_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:01:43.229,000] <inf> channel_mgr: [JITTER] CH_01 T=500ms N=20(tot=20) | avg=500100us min=500100us max=500100us p2p=0us max_err=100us exec=16us | raw=0.3270 val=326.673 ok=1
[00:01:46.012,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=105) | avg=1000100us min=1000099us max=1000101us p2p=2usmax_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:01:51.013,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=110) | avg=1000100us min=1000099us max=1000101us p2p=2usmax_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:01:53.231,000] <inf> channel_mgr: [JITTER] CH_01 T=500ms N=20(tot=40) | avg=500100us min=500099us max=500101us p2p=2us max_err=101us exec=16us | raw=0.3270 val=326.673 ok=1
[00:01:56.013,000] <inf> channel_mgr: [JITTER] CH_12 T=1000ms N=5(tot=115) | avg=1000100us min=1000099us max=1000101us p2p=2usmax_err=101us exec=2us | raw=0.0000 val=0.000 ok=1
[00:01:59.468,000] <inf> channel_mgr: Rollback RAM tu Flash Slot 5 (offset 0x01400) thanh cong! Magic: 0x55AA2001, Version: 9,CRC: 0xFBEFB97F


test 4A:
=== ĐO SAI SỐ TUYỆT ĐỐI / TƯƠNG ĐỐI ADC 12-BIT TRÊN CH5 (N=20 mẫu/điểm) ===
[*] Nhập giá trị chuẩn đo trên VOM / Nhiệt kế (đơn vị mV). Nhấn Enter trống để kết thúc & in bảng.

Nhập mốc chuẩn (mV) [Enter để kết thúc]: 296
    -> STM32 TB = 309.45 mV | StdDev = 36.17 mV | Sai số = 13.45 mV (4.54%)

Nhập mốc chuẩn (mV) [Enter để kết thúc]: 606
    -> STM32 TB = 641.60 mV | StdDev = 34.57 mV | Sai số = 35.60 mV (5.87%)

Nhập mốc chuẩn (mV) [Enter để kết thúc]: 907
    -> STM32 TB = 967.15 mV | StdDev = 26.18 mV | Sai số = 60.15 mV (6.63%)

Nhập mốc chuẩn (mV) [Enter để kết thúc]: 1203
    -> STM32 TB = 1299.25 mV | StdDev = 68.83 mV | Sai số = 96.25 mV (8.00%)

Nhập mốc chuẩn (mV) [Enter để kết thúc]: 1500
    -> STM32 TB = 1595.90 mV | StdDev = 8.40 mV | Sai số = 95.90 mV (6.39%)

Nhập mốc chuẩn (mV) [Enter để kết thúc]: 1801
    -> STM32 TB = 1969.20 mV | StdDev = 120.69 mV | Sai số = 168.20 mV (9.34%)

Nhập mốc chuẩn (mV) [Enter để kết thúc]: 

### Bảng kết quả đo kiểm CH5 (N=20 mẫu/điểm)

| Mốc chuẩn (mV) | Giá trị STM32 TB (mV) | Độ lệch chuẩn σ (mV) | Sai số tuyệt đối (mV) | Sai số tương đối (%) |
|---:|---:|---:|---:|---:|
| 296.00 | 309.45 | 36.17 | 13.45 | 4.54% |
| 606.00 | 641.60 | 34.57 | 35.60 | 5.87% |
| 907.00 | 967.15 | 26.18 | 60.15 | 6.63% |
| 1203.00 | 1299.25 | 68.83 | 96.25 | 8.00% |
| 1500.00 | 1595.90 | 8.40 | 95.90 | 6.39% |
| 1801.00 | 1969.20 | 120.69 | 168.20 | 9.34% |


test 4B

python log:
=== KIỂM THỬ MODBUS RTU CH15 (Slave=1, FC=0x03, Reg=0x0000, Scale=0.1) ===
[Pha 1 - Độ ổn định đọc thanh ghi] Thành công: 20/20 (100.0%)
        Giá trị TB = 72.66 | Min = 72.60 | Max = 72.70

>>> [Pha 2 - Stress-test đứt cáp] CHUẨN BỊ RÚT DÂY A/BRS-485: Nhấn [ENTER] rồi lập tức rút dây A hoặc B... 
  [+ 0.02s] CH15 status=1 (OK)
  [+ 0.69s] CH15 status=3 (FAULT/TIMEOUT)
  [+ 1.40s] CH15 status=3 (FAULT/TIMEOUT)
  [+ 2.11s] CH15 status=3 (FAULT/TIMEOUT)
  => Danh sách Fault Active trên STM32 (0x83): ['0x1003']

=> KẾT QUẢ PHÁT HIỆN ĐỨT DÂY RS-485 (MÃ 0x1003): PASS


RTT log:
[0:00:00.000,000] <inf> main: ==============================================
[00:00:00.000,000] <inf> main:   DATALOGGER BKIT STM32F407 - ZEPHYR RTOS     
[00:00:00.000,000] <inf> main: ==============================================
[00:00:00.000,000] <inf> channel_mgr: Mo Flash storage_partition thanh cong (size 131072 bytes, slot_size 1024 bytes)
[00:00:00.000,000] <inf> channel_mgr: Khoi phuc thanh cong cau hinh tu Flash Slot 0 (offset 0x00000)! Magic: 0x55AA2001, Version: 1, CRC: 0xB04268E3, PIN: 1234, Cloud: broker.emqx.io:1883
[00:00:00.000,000] <inf> channel_mgr: Khoi dong lai CH_01 (Mode: 1, Interval: 1000ms)
[00:00:00.238,000] <inf> main: He thong da khoi dong thanh cong. Bat dau FSM loop...
[00:00:04.594,000] <inf> bsp_rs485: Khoi tao RS485 tren USART3 + PA15 (DE/RE) thanh cong!
[00:00:04.594,000] <inf> channel_mgr: Da cau hinh CH_15 [CH_15] -> Version: 2, Hen gio luu Flash sau 100s
[00:00:06.001,000] <inf> channel_mgr: [JITTER] CH_01 T=1000ms N=5(tot=5) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=16us | raw=0.3390 val=33.900 ok=1
[00:00:08.232,000] <wrn> channel_mgr: CH_15 vuot nguong >= 3s -> Kich hoat ma loi 0x1004 (val=75.00)
[00:00:11.001,000] <inf> channel_mgr: [JITTER] CH_01 T=1000ms N=5(tot=10) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=16us | raw=0.3400 val=34.000 ok=1
[00:00:15.510,000] <inf> channel_mgr: [JITTER] CH_15 T=500ms N=20(tot=20) | avg=519805us min=519500us max=520100us p2p=600us max_err=20100us exec=19596us | raw=75.0000 val=75.000 ok=1
[00:00:16.002,000] <inf> channel_mgr: [JITTER] CH_01 T=1000ms N=5(tot=15) | avg=1000100us min=1000099us max=1000101us p2p=2us max_err=101us exec=16us | raw=0.3390 val=33.900 ok=1
[00:00:21.002,000] <inf> channel_mgr: [JITTER] CH_01 T=1000ms N=5(tot=20) | avg=1000100us min=1000100us max=1000100us p2p=0us max_err=100us exec=16us | raw=0.3390 val=33.900 ok=1
[00:00:25.056,000] <wrn> bsp_rs485: RS485 CH_15 timeout (200ms, rx=0/7) -> err_cnt=1/3
[00:00:25.764,000] <wrn> bsp_rs485: RS485 CH_15 timeout (200ms, rx=0/7) -> err_cnt=2/3
[00:00:26.056,000] <inf> channel_mgr: [JITTER] CH_01 T=1000ms N=5(tot=25) | avg=1010680us min=1000099us max=1052975us p2p=52876us max_err=52975us exec=18us | raw=0.3390 val=33.900 ok=1
[00:00:26.473,000] <wrn> bsp_rs485: RS485 CH_15 timeout (200ms, rx=0/7) -> err_cnt=3/3
[00:00:26.473,000] <err> channel_mgr: CH_15 health_check FAIL -> Phat ma loi 0x1003!
[00:00:26.473,000] <inf> channel_mgr: [JITTER] CH_15 T=500ms N=20(tot=40) | avg=538685us min=519500us max=708900us p2p=189400us max_err=208900us exec=208885us | raw=0.0000 val=75.000 ok=0
[00:00:31.433,000] <inf> channel_mgr: [JITTER] CH_01 T=1000ms N=5(tot=30) | avg=1075396us min=1000047us max=1125910us p2p=125863us max_err=125910us exec=19us | raw=0.3390 val=33.900 ok=1
[00:00:36.685,000] <inf> channel_mgr: [JITTER] CH_01 T=1000ms N=5(tot=35) | avg=1050383us min=1000059us max=1125904us p2p=125845us max_err=125904us exec=16us | raw=0.3390 val=33.900 ok=1
[00:00:40.644,000] <inf> channel_mgr: [JITTER] CH_15 T=500ms N=20(tot=60) | avg=708595us min=708100us max=709000us p2p=900us max_err=209000us exec=208090us | raw=0.0000 val=75.000 ok=0
[00:00:42.062,000] <inf> channel_mgr: [JITTER] CH_01 T=1000ms N=5(tot=40) | avg=1075386us min=1000112us max=1125830us p2p=125718us max_err=125830us exec=19us | raw=0.3390 val=33.900 ok=1
