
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
