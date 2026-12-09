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
