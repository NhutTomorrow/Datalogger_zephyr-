#!/usr/bin/env python3
"""
Bộ công cụ tự động hóa đo kiểm phần cứng STM32F407 qua cổng USART6 (PC6/PC7, 115200 8N1)
Phục vụ thu thập số liệu thực nghiệm cho Mục 6.1 (6.1.2, 6.1.3, 6.1.4):
  1. protocol : Kiểm thử các mã lệnh 0x01, 0x02, 0x10, 0x18, 0x1A, NACK 0x10 (PA5), 0x11 (CH18), 0x05 + đo độ trễ phản hồi (ms)
  2. jitter   : Cấu hình CH1 50ms/100ms & bắn liên tục lệnh 0x1A gây tải UART trong khi lật Menu LCD (đối chiếu log [JITTER] trên RTT)
  3. flash    : Kiểm chứng chu trình Rolling Slot Sector 11 (0x16 is_dirty=1 -> 0x17 Slot k+1 -> Power-cycle -> Rollback Menu)
  4. adc      : Đo N=20 mẫu/điểm đối chiếu VOM chuẩn (CH1 LM35 / CH5 VR1 / CH6 PA4), xuất bảng Markdown Mean, StdDev, Sai số mV & %
  5. rs485    : Cấu hình CH15 Modbus RTU, đo độ ổn định đọc thanh ghi & test rút dây A/B phát mã lỗi 0x1003 sau 3 lần timeout
"""

import sys
import time
import math
import glob
import struct
import statistics
import argparse
import serial

SOF1 = 0xAA
SOF2 = 0x55
EOF_BYTE = 0x0D

# Command Codes
CMD_PING                 = 0x01
CMD_PONG                 = 0x81
CMD_READ_CHANNEL         = 0x02
CMD_RESP_CHANNEL         = 0x82
CMD_GET_FAULTS           = 0x03
CMD_RESP_FAULTS          = 0x83
CMD_CLEAR_FAULTS         = 0x04
CMD_CONFIG_CHANNEL       = 0x10
CMD_DISABLE_CHANNEL      = 0x11
CMD_GET_CHANNEL_CONFIG   = 0x12
CMD_RESP_CHANNEL_CONFIG  = 0x92
CMD_CONFIG_PROPOSAL      = 0x13
CMD_RESP_CONFIG_PROPOSAL = 0x93
CMD_GET_CONFIG_VERSION   = 0x16
CMD_RESP_CONFIG_VERSION  = 0x96
CMD_FLUSH_CONFIG_NVS     = 0x17
CMD_SET_OUTPUT           = 0x18
CMD_GET_DYNAMIC_TELEM    = 0x1A
CMD_RESP_DYNAMIC_TELEM   = 0x9A
CMD_ACK                  = 0x80
CMD_NACK                 = 0xFF


def crc16_modbus(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 0x0001:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc


def build_frame(cmd: int, seq: int, payload: bytes = b"") -> bytes:
    header_body = struct.pack("<BBH", cmd & 0xFF, seq & 0xFF, len(payload)) + payload
    crc = crc16_modbus(header_body)
    return bytes([SOF1, SOF2]) + header_body + struct.pack("<HB", crc, EOF_BYTE)


def pack_adc_config(
    channel_id: int,
    is_enabled: int = 1,
    interval_ms: int = 1000,
    metric: int = 1,
    unit: int = 0,
    calib_type: int = 1,
    scale_a: float = 100.0,
    offset_b: float = 0.0,
    raw_min_mv: int = 0,
    raw_max_mv: int = 3300,
    alarm_low: float = 0.0,
    alarm_high: float = 50.0,
    alarm_hyst: float = 1.0,
    interface_mode: int = 1,
) -> bytes:
    raw = struct.pack(
        "<BBBHBBBffHHfff",
        channel_id,
        interface_mode,
        is_enabled,
        interval_ms,
        metric,
        unit,
        calib_type,
        scale_a,
        offset_b,
        raw_min_mv,
        raw_max_mv,
        alarm_low,
        alarm_high,
        alarm_hyst,
    )
    assert len(raw) == 32
    return raw


def pack_modbus_config(
    channel_id: int = 15,
    is_enabled: int = 1,
    interval_ms: int = 1000,
    metric: int = 1,
    unit: int = 0,
    slave_id: int = 1,
    func_code: int = 0x03,
    reg_addr: int = 0x0000,
    reg_count: int = 1,
    data_type: int = 0,   # 0: INT16, 1: UINT16, 2: FLOAT32
    byte_swap: int = 0,   # 0: ABCD
    scale_factor: float = 0.1,
    alarm_low: float = 0.0,
    alarm_high: float = 60.0,
    alarm_hyst: float = 1.0,
) -> bytes:
    raw = struct.pack(
        "<BBBHBBBBBHBBBBffff",
        channel_id,
        6,  # MODE_RS485
        is_enabled,
        interval_ms,
        metric,
        unit,
        2,  # CALIB_MODBUS_RTU
        slave_id,
        func_code,
        reg_addr,
        reg_count,
        data_type,
        byte_swap,
        0,  # reserved
        scale_factor,
        alarm_low,
        alarm_high,
        alarm_hyst,
    )
    assert len(raw) == 32
    return raw


class Stm32Client:
    def __init__(self, port: str, baud: int = 115200, timeout: float = 0.6):
        self.ser = serial.Serial(port=port, baudrate=baud, timeout=timeout)
        self.seq = 0

    def close(self):
        if self.ser and self.ser.is_open:
            self.ser.close()

    def next_seq(self) -> int:
        s = self.seq
        self.seq = (self.seq + 1) & 0xFF
        return s

    def transact(self, cmd: int, payload: bytes = b"", timeout: float = 0.6):
        """Gửi 1 frame và nhận frame phản hồi hợp lệ. Trả về (resp_cmd, resp_seq, resp_payload, rtt_ms) hoặc None."""
        seq = self.next_seq()
        tx = build_frame(cmd, seq, payload)
        self.ser.reset_input_buffer()
        t0 = time.perf_counter()
        self.ser.write(tx)
        self.ser.flush()

        deadline = time.perf_counter() + timeout
        state = 0
        r_cmd = 0
        r_seq = 0
        r_len = 0
        r_payload = bytearray()
        r_crc = 0

        while time.perf_counter() < deadline:
            chunk = self.ser.read(1)
            if not chunk:
                continue
            b = chunk[0]
            if state == 0:
                if b == SOF1:
                    state = 1
            elif state == 1:
                if b == SOF2:
                    state = 2
                elif b == SOF1:
                    state = 1
                else:
                    state = 0
            elif state == 2:
                r_cmd = b
                state = 3
            elif state == 3:
                r_seq = b
                state = 4
            elif state == 4:
                r_len = b
                state = 5
            elif state == 5:
                r_len |= (b << 8)
                if r_len > 128:
                    state = 0
                elif r_len == 0:
                    r_payload = bytearray()
                    state = 7
                else:
                    r_payload = bytearray()
                    state = 6
            elif state == 6:
                r_payload.append(b)
                if len(r_payload) >= r_len:
                    state = 7
            elif state == 7:
                r_crc = b
                state = 8
            elif state == 8:
                r_crc |= (b << 8)
                state = 9
            elif state == 9:
                rtt_ms = (time.perf_counter() - t0) * 1000.0
                if b == EOF_BYTE:
                    body = struct.pack("<BBH", r_cmd, r_seq, r_len) + bytes(r_payload)
                    if crc16_modbus(body) == r_crc:
                        return (r_cmd, r_seq, bytes(r_payload), rtt_ms)
                state = 0
        return None


def find_serial_port() -> str:
    ports = sorted(glob.glob("/dev/ttyUSB*") + glob.glob("/dev/ttyACM*"))
    if not ports:
        print("[-] Không tìm thấy cổng /dev/ttyUSB* hoặc /dev/ttyACM*! Hãy chỉ định --port.")
        sys.exit(1)
    return ports[0]


# =========================================================================
# 1. SUBCOMMAND: protocol (Bảng kiểm thử giao thức UART Mục 6.1.3)
# =========================================================================
def run_protocol_test(cli: Stm32Client):
    print("\n=== BẢNG KIỂM THỬ GIAO THỨC NHỊ PHÂN UART6 (MỤC 6.1.3) ===\n")
    rows = []

    # 1. PING (0x01 -> 0x81) x 20 lần để lấy RTT trung bình
    rtts = []
    ok_cnt = 0
    for _ in range(20):
        res = cli.transact(CMD_PING)
        if res and res[0] == CMD_PONG:
            ok_cnt += 1
            rtts.append(res[3])
    avg_ping = statistics.mean(rtts) if rtts else -1.0
    rows.append(("0x01 PING (x20)", "0x81 PONG", f"0x81 ({ok_cnt}/20)", f"{avg_ping:.2f} ms", "PASS" if ok_cnt == 20 else "FAIL"))

    # 2. Sai CRC16 -> STM32 im lặng bỏ qua (không phản hồi)
    bad_frame = bytearray(build_frame(CMD_PING, 0x55))
    bad_frame[-2] ^= 0xFF
    cli.ser.reset_input_buffer()
    cli.ser.write(bytes(bad_frame))
    time.sleep(0.08)
    dropped = (cli.ser.in_waiting == 0)
    rows.append(("Bad CRC16 Inject", "Silent Drop (0B)", f"Rx={cli.ser.in_waiting}B", "80.00 ms (timeout)", "PASS" if dropped else "FAIL"))

    # 3. READ_CHANNEL CH1 (0x02 -> 0x82)
    res = cli.transact(CMD_READ_CHANNEL, bytes([1]))
    if res and res[0] == CMD_RESP_CHANNEL and len(res[2]) == 10:
        ch_id, status, val, ts = struct.unpack("<BBfI", res[2])
        rows.append(("0x02 READ CH1", "0x82 (10B)", f"0x82 st={status} val={val:.2f}", f"{res[3]:.2f} ms", "PASS"))
    else:
        rows.append(("0x02 READ CH1", "0x82 (10B)", str(res), "-", "FAIL"))

    # 4. CONFIG_CHANNEL sai tham số (payload rỗng < 32B -> NACK 0x05 COMM_ERR_INVALID_PARAM)
    res = cli.transact(CMD_CONFIG_CHANNEL, b"\x01\x01")
    if res and res[0] == CMD_NACK and len(res[2]) == 2:
        fcmd, err = struct.unpack("<BB", res[2])
        rows.append(("0x10 Short Payload", "0xFF NACK (0x05)", f"0xFF err=0x{err:02X}", f"{res[3]:.2f} ms", "PASS" if err == 0x05 else "FAIL"))
    else:
        rows.append(("0x10 Short Payload", "0xFF NACK (0x05)", str(res), "-", "FAIL"))

    # 5. Xung đột chân PA5: Bật CH7 (ADC), sau đó cố bật CH8 (Digital In) -> NACK 0x10 (COMM_ERR_PIN_CONFLICT)
    cli.transact(CMD_DISABLE_CHANNEL, bytes([8]))
    cfg_ch7 = pack_adc_config(channel_id=7, is_enabled=1, interval_ms=500, scale_a=1.0, offset_b=0.0, metric=4, unit=3)
    res7 = cli.transact(CMD_CONFIG_CHANNEL, cfg_ch7)
    cfg_ch8 = pack_adc_config(channel_id=8, interface_mode=2, is_enabled=1, interval_ms=500, calib_type=0, scale_a=1.0)
    res8 = cli.transact(CMD_CONFIG_CHANNEL, cfg_ch8)
    cli.transact(CMD_DISABLE_CHANNEL, bytes([7]))  # Dọn dẹp trả lại trạng thái sạch
    if res7 and res7[0] == CMD_ACK and res8 and res8[0] == CMD_NACK:
        _, err = struct.unpack("<BB", res8[2])
        rows.append(("0x10 Conflict PA5 (CH7&8)", "0xFF NACK (0x10)", f"0xFF err=0x{err:02X}", f"{res8[3]:.2f} ms", "PASS" if err == 0x10 else "FAIL"))
    else:
        rows.append(("0x10 Conflict PA5 (CH7&8)", "0xFF NACK (0x10)", str(res8), "-", "FAIL"))

    # 6. Khóa cứng CH18 (cổng UART6 nối ESP32) -> NACK 0x11 (COMM_ERR_UNSUPPORTED_MODE)
    cfg_ch18 = pack_adc_config(channel_id=18, interface_mode=8, is_enabled=1, interval_ms=1000)
    res18 = cli.transact(CMD_CONFIG_CHANNEL, cfg_ch18)
    if res18 and res18[0] == CMD_NACK:
        _, err = struct.unpack("<BB", res18[2])
        rows.append(("0x10 Block CH18 (UART6)", "0xFF NACK (0x11)", f"0xFF err=0x{err:02X}", f"{res18[3]:.2f} ms", "PASS" if err == 0x11 else "FAIL"))
    else:
        rows.append(("0x10 Block CH18 (UART6)", "0xFF NACK (0x11)", str(res18), "-", "FAIL"))

    # 7. SET_OUTPUT CH12 (MOSFET Y0 + LED10): Bật rồi Tắt (0x18 -> 0x80 ACK)
    cfg_ch12 = pack_adc_config(channel_id=12, interface_mode=4, is_enabled=1, calib_type=0, scale_a=1.0)
    cli.transact(CMD_CONFIG_CHANNEL, cfg_ch12)
    res_on = cli.transact(CMD_SET_OUTPUT, bytes([12, 1]))
    time.sleep(0.15)
    res_off = cli.transact(CMD_SET_OUTPUT, bytes([12, 0]))
    ok_out = (res_on and res_on[0] == CMD_ACK and res_off and res_off[0] == CMD_ACK)
    rows.append(("0x18 SET_OUTPUT CH12", "0x80 ACK (ON/OFF)", "0x80 ACK" if ok_out else "ERR", f"{res_on[3]:.2f} ms" if res_on else "-", "PASS" if ok_out else "FAIL"))

    # 8. DYNAMIC TELEMETRY (0x1A -> 0x9A)
    res_t = cli.transact(CMD_GET_DYNAMIC_TELEM)
    if res_t and res_t[0] == CMD_RESP_DYNAMIC_TELEM and len(res_t[2]) >= 7:
        ts, log_st, f_cnt, ch_cnt = struct.unpack("<IBBB", res_t[2][:7])
        rows.append(("0x1A DYNAMIC_TELEM", "0x9A (7+6N B)", f"0x9A active_ch={ch_cnt} ({len(res_t[2])}B)", f"{res_t[3]:.2f} ms", "PASS"))
    else:
        rows.append(("0x1A DYNAMIC_TELEM", "0x9A (7+6N B)", str(res_t), "-", "FAIL"))

    print("| Kịch bản lệnh | Kỳ vọng | Thực tế nhận | Thời gian phản hồi | Đánh giá |")
    print("|---|---|---|---|---|")
    for r in rows:
        print(f"| {r[0]} | {r[1]} | {r[2]} | {r[3]} | **{r[4]}** |")


# =========================================================================
# 2. SUBCOMMAND: jitter (Đo Jitter 50ms/100ms & Stress-test UART 0x1A + HMI)
# =========================================================================
def run_jitter_test(cli: Stm32Client, interval_ms: int, duration_s: int, rate_hz: float):
    print(f"\n=== ĐO JITTER LẤY MẪU CH1 ({interval_ms} ms) & GÂY TẢI KÉP UART 0x1A + HMI (MỤC 6.1.4) ===")
    print("[*] Hãy mở song song một cửa sổ terminal chạy: ./scripts/view_rtt.sh")
    cfg_ch1 = pack_adc_config(channel_id=1, is_enabled=1, interval_ms=interval_ms, scale_a=100.0, offset_b=0.0)
    res = cli.transact(CMD_CONFIG_CHANNEL, cfg_ch1)
    if not res or res[0] != CMD_ACK:
        print(f"[-] Lỗi cấu hình CH1 {interval_ms} ms: {res}")
        return
    print(f"[+] Đã đặt CH1 sample_interval_ms = {interval_ms} ms.")

    print(f"\n[Pha 1 - Baseline Rảnh] Chờ {duration_s}s KHÔNG gửi UART, KHÔNG bấm phím để lấy log [JITTER] nền trên RTT...")
    time.sleep(duration_s)

    print(f"\n[Pha 2 - Tải Kép UART 0x1A ({rate_hz:.0f} Hz) + Bấm phím Menu LCD]")
    print("    >>> HÃY LIÊN TỤC BẤM PHÍM LẬT MENU / CUỘN MÀN HÌNH TFT LCD TRONG LÚC SCRIPT BẮN 0x1A! <<<")
    sent = 0
    ok = 0
    rtts = []
    period = 1.0 / max(rate_hz, 1.0)
    t_end = time.perf_counter() + duration_s

    while time.perf_counter() < t_end:
        t_step = time.perf_counter()
        sent += 1
        r = cli.transact(CMD_GET_DYNAMIC_TELEM, timeout=0.25)
        if r and r[0] == CMD_RESP_DYNAMIC_TELEM:
            ok += 1
            rtts.append(r[3])
        rem = period - (time.perf_counter() - t_step)
        if rem > 0:
            time.sleep(rem)

    loss_pct = 100.0 * (sent - ok) / max(sent, 1)
    avg_rtt = statistics.mean(rtts) if rtts else 0.0
    max_rtt = max(rtts) if rtts else 0.0
    print("\n--- KẾT QUẢ PHÍA UART GATEWAY TRONG PHA GÂY TẢI ---")
    print(f"  - Tổng số gói 0x1A đã gửi : {sent}")
    print(f"  - Phản hồi 0x9A hợp lệ CRC: {ok}/{sent} (Tỉ lệ lỗi/mất gói: {loss_pct:.2f}%)")
    print(f"  - Độ trễ phản hồi 0x9A    : TB = {avg_rtt:.2f} ms | Max = {max_rtt:.2f} ms")
    print("  -> Đối chiếu dòng [JITTER] CH_01 trên cửa sổ view_rtt.sh để chép avg/min/max/p2p (µs) vào báo cáo!")


# =========================================================================
# 3. SUBCOMMAND: flash (Kiểm chứng Rolling Slot Sector 11 + Power-Cycle)
# =========================================================================
def read_ver(cli: Stm32Client):
    res = cli.transact(CMD_GET_CONFIG_VERSION)
    if not res or res[0] != CMD_RESP_CONFIG_VERSION or len(res[2]) != 10:
        raise RuntimeError(f"Lỗi đọc 0x16 GET_CONFIG_VERSION: {res}")
    ver, crc32, active_cnt, is_dirty = struct.unpack("<IIBB", res[2])
    return ver, crc32, active_cnt, is_dirty


def run_flash_test(cli: Stm32Client, port: str):
    print("\n=== KIỂM CHỨNG FLASH SECTOR 11 ROLLING SLOT & POWER-CYCLE (MỤC 6.1.3) ===")
    print("[*] Mở song song ./scripts/view_rtt.sh để chụp log Slot/Offset/Magic/CRC32.\n")

    ver0, crc0, act0, dirty0 = read_ver(cli)
    print(f"[Bước 1 - Trạng thái ban đầu] Version={ver0} | CRC32=0x{crc0:08X} | Active={act0} | is_dirty={dirty0}")

    new_interval = 250 if (ver0 % 2 == 1) else 500
    cfg = pack_adc_config(channel_id=1, is_enabled=1, interval_ms=new_interval, scale_a=100.0, offset_b=0.0)
    res = cli.transact(CMD_CONFIG_CHANNEL, cfg)
    assert res and res[0] == CMD_ACK, f"Gửi 0x10 thất bại: {res}"

    ver1, crc1, act1, dirty1 = read_ver(cli)
    print(f"[Bước 2 - Sau lệnh 0x10 (RAM thay đổi, hoãn ghi 100s)]")
    print(f"          Version={ver1} (kỳ vọng {ver0 + 1}) | is_dirty={dirty1} (kỳ vọng 1)")

    res_flush = cli.transact(CMD_FLUSH_CONFIG_NVS)
    assert res_flush and res_flush[0] == CMD_ACK, f"Gửi 0x17 FLUSH thất bại: {res_flush}"

    ver2, crc2, act2, dirty2 = read_ver(cli)
    print(f"[Bước 3 - Sau lệnh 0x17 FLUSH sang Slot k+1 (+1024B)]")
    print(f"          Version={ver2} | CRC32=0x{crc2:08X} | is_dirty={dirty2} (kỳ vọng 0)")

    cli.close()
    input("\n>>> [Bước 4] HÃY RÚT NGUỒN BO STM32 HOÀN TOÀN, CẤP LẠI NGUỒN, CHỜ 3 GIÂY RỒI NHẤN [ENTER]... ")
    cli2 = Stm32Client(port=port)
    try:
        ver3, crc3, act3, dirty3 = read_ver(cli2)
        res_cfg = cli2.transact(CMD_GET_CHANNEL_CONFIG, bytes([1]))
        restored_interval = struct.unpack("<H", res_cfg[2][3:5])[0] if (res_cfg and len(res_cfg[2]) == 32) else -1
        print(f"[Kết quả sau Power-Cycle] Version={ver3} | CRC32=0x{crc3:08X} | CH1 interval={restored_interval} ms | is_dirty={dirty3}")
        ok = (ver3 == ver2 and crc3 == crc2 and restored_interval == new_interval)
        print(f"=> ĐÁNH GIÁ BẢO TOÀN CẤU HÌNH QUA MẤT ĐIỆN: {'PASS (100% KHỚP)' if ok else 'FAIL'}")
    finally:
        cli2.close()


# =========================================================================
# 4. SUBCOMMAND: adc (Bảng sai số đo ADC thực tế đối chiếu VOM / Nhiệt kế)
# =========================================================================
def run_adc_test(cli: Stm32Client, channel_id: int, samples: int, mode_unit: str):
    print(f"\n=== ĐO SAI SỐ TUYỆT ĐỐI / TƯƠNG ĐỐI ADC 12-BIT TRÊN CH{channel_id} (N={samples} mẫu/điểm) ===")
    if mode_unit == "volt":
        cfg = pack_adc_config(channel_id=channel_id, is_enabled=1, interval_ms=50, metric=4, unit=3, calib_type=1, scale_a=1.0, offset_b=0.0)
        unit_label = "mV"
        scale_disp = 1000.0  # Đổi V -> mV
    else:
        cfg = pack_adc_config(channel_id=channel_id, is_enabled=1, interval_ms=50, metric=1, unit=0, calib_type=1, scale_a=100.0, offset_b=0.0)
        unit_label = "°C"
        scale_disp = 1.0

    res = cli.transact(CMD_CONFIG_CHANNEL, cfg)
    assert res and res[0] == CMD_ACK, f"Không cấu hình được CH{channel_id}: {res}"
    time.sleep(0.15)

    results = []
    print(f"[*] Nhập giá trị chuẩn đo trên VOM / Nhiệt kế (đơn vị {unit_label}). Nhấn Enter trống để kết thúc & in bảng.")
    while True:
        raw_in = input(f"\nNhập mốc chuẩn ({unit_label}) [Enter để kết thúc]: ").strip()
        if not raw_in:
            break
        ref_val = float(raw_in)
        vals = []
        for _ in range(samples):
            r = cli.transact(CMD_READ_CHANNEL, bytes([channel_id]))
            if r and r[0] == CMD_RESP_CHANNEL:
                _, st, v, _ = struct.unpack("<BBfI", r[2])
                if st == 1:
                    vals.append(v * scale_disp)
            time.sleep(0.06)
        if not vals:
            print("[-] Không đọc được mẫu hợp lệ!")
            continue
        mean_v = statistics.mean(vals)
        std_v = statistics.stdev(vals) if len(vals) > 1 else 0.0
        abs_err = abs(mean_v - ref_val)
        rel_err = (abs_err / abs(ref_val) * 100.0) if abs(ref_val) > 1e-6 else 0.0
        print(f"    -> STM32 TB = {mean_v:.2f} {unit_label} | StdDev = {std_v:.2f} {unit_label} | Sai số = {abs_err:.2f} {unit_label} ({rel_err:.2f}%)")
        results.append((ref_val, mean_v, std_v, abs_err, rel_err))

    if results:
        print(f"\n### Bảng kết quả đo kiểm CH{channel_id} (N={samples} mẫu/điểm)\n")
        print(f"| Mốc chuẩn ({unit_label}) | Giá trị STM32 TB ({unit_label}) | Độ lệch chuẩn σ ({unit_label}) | Sai số tuyệt đối ({unit_label}) | Sai số tương đối (%) |")
        print("|---:|---:|---:|---:|---:|")
        for ref_v, m_v, s_v, ae, re in results:
            print(f"| {ref_v:.2f} | {m_v:.2f} | {s_v:.2f} | {ae:.2f} | {re:.2f}% |")


# =========================================================================
# 5. SUBCOMMAND: rs485 (Đối chiếu Modbus CH15 & Test rút dây A/B -> 0x1003)
# =========================================================================
def run_rs485_test(cli: Stm32Client, slave_id: int, fc: int, reg: int, count: int, dtype: int, scale: float, polls: int):
    print(f"\n=== KIỂM THỬ MODBUS RTU CH15 (Slave={slave_id}, FC=0x{fc:02X}, Reg=0x{reg:04X}, Scale={scale}) ===")
    cli.transact(CMD_CLEAR_FAULTS)
    cfg15 = pack_modbus_config(
        channel_id=15, is_enabled=1, interval_ms=500,
        slave_id=slave_id, func_code=fc, reg_addr=reg, reg_count=count,
        data_type=dtype, scale_factor=scale
    )
    res = cli.transact(CMD_CONFIG_CHANNEL, cfg15)
    assert res and res[0] == CMD_ACK, f"Lỗi cấu hình CH15: {res}"
    time.sleep(0.7)

    vals = []
    ok_cnt = 0
    for i in range(polls):
        r = cli.transact(CMD_READ_CHANNEL, bytes([15]))
        if r and r[0] == CMD_RESP_CHANNEL:
            _, st, v, _ = struct.unpack("<BBfI", r[2])
            if st == 1:
                ok_cnt += 1
                vals.append(v)
        time.sleep(0.5)

    print(f"[Pha 1 - Độ ổn định đọc thanh ghi] Thành công: {ok_cnt}/{polls} ({100.0*ok_cnt/max(polls,1):.1f}%)")
    if vals:
        print(f"        Giá trị TB = {statistics.mean(vals):.2f} | Min = {min(vals):.2f} | Max = {max(vals):.2f}")

    input("\n>>> [Pha 2 - Stress-test đứt cáp] CHUẨN BỊ RÚT DÂY A/B RS-485: Nhấn [ENTER] rồi lập tức rút dây A hoặc B... ")
    t0 = time.perf_counter()
    invalid_seen = 0
    triggered_1003 = False

    while time.perf_counter() - t0 < 15.0:
        r = cli.transact(CMD_READ_CHANNEL, bytes([15]))
        elapsed = time.perf_counter() - t0
        if r and r[0] == CMD_RESP_CHANNEL:
            _, st, v, _ = struct.unpack("<BBfI", r[2])
            print(f"  [+{elapsed:5.2f}s] CH15 status={st} ({'OK' if st == 1 else 'FAULT/TIMEOUT'})")
            if st == 3:
                invalid_seen += 1
                if invalid_seen >= 3:
                    rf = cli.transact(CMD_GET_FAULTS)
                    if rf and rf[0] == CMD_RESP_FAULTS:
                        fcnt = rf[2][0]
                        codes = struct.unpack("<8H", rf[2][1:17])[:fcnt]
                        hex_codes = [f"0x{c:04X}" for c in codes]
                        print(f"  => Danh sách Fault Active trên STM32 (0x83): {hex_codes}")
                        if 0x1003 in codes:
                            triggered_1003 = True
                            break
        time.sleep(0.5)

    print(f"\n=> KẾT QUẢ PHÁT HIỆN ĐỨT DÂY RS-485 (MÃ 0x1003): {'PASS' if triggered_1003 else 'CHƯA KÍCH HOẠT (kiểm tra đã rút dây A/B chưa)'}")


def run_self_test():
    """Tự kiểm chứng bộ đóng gói Python khớp 100% vector chuẩn trong docs/AI_CHANNEL_CONFIG_GUIDE.md."""
    ping = build_frame(CMD_PING, 0x00)
    assert ping == bytes.fromhex("AA 55 01 00 00 00 01 D8 0D"), f"PING mismatch: {ping.hex(' ')}"
    cfg1 = pack_adc_config(1, 1, 1000, 1, 0, 1, 100.0, 0.0, 0, 3300, 0.0, 50.0, 1.0)
    f_cfg1 = build_frame(CMD_CONFIG_CHANNEL, 0x01, cfg1)
    expected_cfg1 = bytes.fromhex(
        "AA 55 10 01 20 00 01 01 01 E8 03 01 00 01 00 00 C8 42 00 00 00 00 "
        "00 00 E4 0C 00 00 00 00 00 00 48 42 00 00 80 3F D5 6E 0D"
    )
    assert f_cfg1 == expected_cfg1, f"CFG1 mismatch: {f_cfg1.hex(' ')}"
    cfg15 = pack_modbus_config(15, 1, 2000, 1, 0, 1, 0x04, 1, 1, 0, 0, 0.1, 0.0, 60.0, 1.0)
    f_cfg15 = build_frame(CMD_CONFIG_CHANNEL, 0x0A, cfg15)
    expected_cfg15 = bytes.fromhex(
        "AA 55 10 0A 20 00 0F 06 01 D0 07 01 00 02 01 04 01 00 01 00 00 00 "
        "CD CC CC 3D 00 00 00 00 00 00 70 42 00 00 80 3F 55 13 0D"
    )
    assert f_cfg15 == expected_cfg15, f"CFG15 mismatch: {f_cfg15.hex(' ')}"
    print("[SELF-TEST] PASS: Frame PING, ADC 32B (0x10), Modbus 32B (0x10) khớp 100% golden vectors!")


def main():
    p = argparse.ArgumentParser(description="STM32F407 Section 6.1 Automated Hardware Test Suite")
    p.add_argument("--port", type=str, default=None, help="Cổng USB-UART nối với PC6/PC7 (vd: /dev/ttyUSB0)")
    p.add_argument("--baud", type=int, default=115200, help="Baudrate USART6 (mặc định: 115200)")
    p.add_argument("--self-test", action="store_true", help="Kiểm tra offline bộ đóng gói frame & CRC16")

    sub = p.add_subparsers(dest="subcmd")

    sub.add_parser("protocol", help="Chạy bảng kiểm thử các mã lệnh UART, NACK 0x10/0x11/0x05 & độ trễ")

    p_jit = sub.add_parser("jitter", help="Đo jitter chu kỳ lấy mẫu CH1 (50ms/100ms) & bắn tải 0x1A")
    p_jit.add_argument("--interval", type=int, default=50, choices=[50, 100], help="Chu kỳ lấy mẫu CH1 (50 hoặc 100 ms)")
    p_jit.add_argument("--duration", type=int, default=15, help="Thời gian đo mỗi pha (giây)")
    p_jit.add_argument("--rate", type=float, default=40.0, help="Tần số bắn lệnh 0x1A gây tải (Hz)")

    sub.add_parser("flash", help="Kiểm chứng Rolling Slot Sector 11 (0x16 -> 0x17 -> Power-Cycle)")

    p_adc = sub.add_parser("adc", help="Thu thập N mẫu ADC đối chiếu VOM/Nhiệt kế & xuất bảng Markdown")
    p_adc.add_argument("--ch", type=int, default=5, help="Kênh ADC cần đo (1=LM35, 5=VR1, 6=PA4 P11-3)")
    p_adc.add_argument("--samples", type=int, default=20, help="Số mẫu đọc tại mỗi mốc chuẩn")
    p_adc.add_argument("--mode", choices=["volt", "temp"], default="volt", help="Đo điện áp thô (mV) hay nhiệt độ LM35 (°C)")

    p_485 = sub.add_parser("rs485", help="Đối chiếu đọc thanh ghi Modbus CH15 & test rút dây A/B phát mã 0x1003")
    p_485.add_argument("--slave", type=int, default=1, help="Modbus Slave ID")
    p_485.add_argument("--fc", type=lambda x: int(x, 0), default=0x03, help="Function code (0x03 hoặc 0x04)")
    p_485.add_argument("--reg", type=lambda x: int(x, 0), default=0x0000, help="Địa chỉ thanh ghi bắt đầu")
    p_485.add_argument("--count", type=int, default=1, choices=[1, 2], help="Số thanh ghi đọc (1 hoặc 2)")
    p_485.add_argument("--dtype", type=int, default=0, help="0=INT16, 1=UINT16, 2=FLOAT32")
    p_485.add_argument("--scale", type=float, default=0.1, help="Hệ số nhân scale_factor (vd: 0.1)")
    p_485.add_argument("--polls", type=int, default=20, help="Số lần đọc kiểm tra độ ổn định")

    args = p.parse_args()
    if args.self_test:
        run_self_test()
        return

    if not args.subcmd:
        p.print_help()
        return

    port = args.port or find_serial_port()
    if args.subcmd == "flash":
        cli = Stm32Client(port=port, baud=args.baud)
        run_flash_test(cli, port)
        return

    cli = Stm32Client(port=port, baud=args.baud)
    try:
        if args.subcmd == "protocol":
            run_protocol_test(cli)
        elif args.subcmd == "jitter":
            run_jitter_test(cli, args.interval, args.duration, args.rate)
        elif args.subcmd == "adc":
            run_adc_test(cli, args.ch, args.samples, args.mode)
        elif args.subcmd == "rs485":
            run_rs485_test(cli, args.slave, args.fc, args.reg, args.count, args.dtype, args.scale, args.polls)
    finally:
        cli.close()


if __name__ == "__main__":
    main()
