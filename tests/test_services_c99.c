/**
 * @file test_services_c99.c
 * @brief Bộ kiểm thử đơn vị (Unit Test) thuần C99 cho tầng src/services/ (Mục 6.1).
 * @note  Biên dịch trực tiếp bằng GCC trên Host PC, hoàn toàn không phụ thuộc Zephyr RTOS hay BSP.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

#include "com_protocol.h"
#include "channel_config.h"
#include "channel_hw_caps.h"
#include "fault_codes.h"
#include "fault_manager.h"

/* ========================================================================= */
/* HẠ TẦNG TEST RUNNER TỐI GIẢN                                              */
/* ========================================================================= */

static int g_total_tests  = 0;
static int g_passed_tests = 0;

#define RUN_TEST(id_str, desc_str, fn)                                         \
    do {                                                                       \
        g_total_tests++;                                                       \
        bool ok = (fn)();                                                      \
        if (ok) {                                                              \
            g_passed_tests++;                                                  \
        }                                                                      \
        printf("| %-11s | %-50s | %-6s |\n",                                   \
               (id_str), (desc_str), ok ? "PASS" : "FAIL");                    \
    } while (0)

typedef struct {
    uint32_t      call_count;
    comm_packet_t last_pkt;
} parser_capture_t;

static void on_test_packet(const comm_packet_t *packet, void *user_ctx)
{
    parser_capture_t *cap = (parser_capture_t *)user_ctx;
    if (cap != NULL && packet != NULL) {
        cap->call_count++;
        cap->last_pkt = *packet;
    }
}

/* ========================================================================= */
/* NHÓM 1: KIỂM THỬ GIAO THỨC KHUNG NHỊ PHÂN (com_protocol.c)               */
/* ========================================================================= */

/* TC-PROTO-01: Đối chiếu chuỗi chuẩn PING (AA 55 01 00 00 00 01 D8 0D) */
static bool test_proto_ping_golden_vector(void)
{
    const uint8_t expected[9] = {0xAA, 0x55, 0x01, 0x00, 0x00, 0x00, 0x01, 0xD8, 0x0D};
    uint8_t buf[32] = {0};
    uint16_t actual_len = 0;

    bool built = comm_packet_build(COMM_CMD_PING, 0x00, NULL, 0, buf, sizeof(buf), &actual_len);
    if (!built || actual_len != 9) return false;
    if (memcmp(buf, expected, 9) != 0) return false;

    parser_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    comm_parser_t parser;
    comm_parser_init(&parser, on_test_packet, &cap);
    comm_parser_feed_buffer(&parser, buf, actual_len);

    return (cap.call_count == 1 &&
            cap.last_pkt.cmd == COMM_CMD_PING &&
            cap.last_pkt.seq == 0x00 &&
            cap.last_pkt.len == 0);
}

/* TC-PROTO-02: Chống nhiễu rác đường truyền & lặp byte SOF1 (0xAA 0xAA 0xAA 0x55...) */
static bool test_proto_repeated_sof_noise(void)
{
    const uint8_t noisy_stream[] = {
        0xFF, 0x00, 0x7E,                   /* Nhiễu rác đầu dòng */
        0xAA, 0x12,                         /* SOF1 giả (thiếu 0x55) */
        0xAA, 0xAA, 0xAA, 0x55,             /* Lặp liên tiếp 0xAA trước 0x55 */
        0x01, 0x09, 0x00, 0x00,             /* PING, seq = 9, len = 0 */
        0x00, 0x00, 0x0D                    /* Sẽ điền CRC16 hợp lệ bên dưới */
    };
    uint8_t stream[sizeof(noisy_stream)];
    memcpy(stream, noisy_stream, sizeof(noisy_stream));

    uint16_t crc = comm_crc16(&stream[9], 4);
    stream[13] = (uint8_t)(crc & 0xFF);
    stream[14] = (uint8_t)((crc >> 8) & 0xFF);

    parser_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    comm_parser_t parser;
    comm_parser_init(&parser, on_test_packet, &cap);
    comm_parser_feed_buffer(&parser, stream, sizeof(stream));

    return (cap.call_count == 1 &&
            cap.last_pkt.cmd == COMM_CMD_PING &&
            cap.last_pkt.seq == 0x09 &&
            parser.state == COMM_PARSE_STATE_WAIT_SOF1);
}

/* TC-PROTO-03: Phát hiện sai CRC16 -> Im lặng hủy gói & tự phục hồi ở gói kế tiếp */
static bool test_proto_bad_crc_and_recovery(void)
{
    const uint8_t bad_ping[9]  = {0xAA, 0x55, 0x01, 0x00, 0x00, 0x00, 0x01, 0xD9, 0x0D}; /* Lật 1 bit CRC_H */
    const uint8_t good_ping[9] = {0xAA, 0x55, 0x01, 0x00, 0x00, 0x00, 0x01, 0xD8, 0x0D};

    parser_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    comm_parser_t parser;
    comm_parser_init(&parser, on_test_packet, &cap);

    comm_parser_feed_buffer(&parser, bad_ping, sizeof(bad_ping));
    if (cap.call_count != 0) return false;
    if (parser.state != COMM_PARSE_STATE_WAIT_SOF1) return false;

    comm_parser_feed_buffer(&parser, good_ping, sizeof(good_ping));
    return (cap.call_count == 1 && cap.last_pkt.cmd == COMM_CMD_PING);
}

/* TC-PROTO-04: Chống tràn bộ đệm khi LEN > COMM_MAX_PAYLOAD_LEN (128 bytes) */
static bool test_proto_len_overflow_guard(void)
{
    uint8_t dummy_payload[130] = {0};
    uint8_t out_buf[256] = {0};
    uint16_t actual_len = 0;

    /* 1. Builder phải từ chối đóng gói payload 129 bytes */
    if (comm_packet_build(COMM_CMD_CONFIG_CHANNEL, 1, dummy_payload, 129,
                          out_buf, sizeof(out_buf), &actual_len)) {
        return false;
    }

    /* 2. Stream Parser phải cắt ngay tại state GET_LEN_H khi gặp LEN = 129 (0x0081) */
    const uint8_t overflow_header[6] = {0xAA, 0x55, 0x10, 0x01, 0x81, 0x00};
    const uint8_t good_ping[9]       = {0xAA, 0x55, 0x01, 0x00, 0x00, 0x00, 0x01, 0xD8, 0x0D};

    parser_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    comm_parser_t parser;
    comm_parser_init(&parser, on_test_packet, &cap);

    comm_parser_feed_buffer(&parser, overflow_header, sizeof(overflow_header));
    if (parser.state != COMM_PARSE_STATE_WAIT_SOF1 || cap.call_count != 0) {
        return false;
    }

    /* Phục hồi nhận ngay gói hợp lệ liền sau mà không nuốt byte vào payload giả */
    comm_parser_feed_buffer(&parser, good_ping, sizeof(good_ping));
    return (cap.call_count == 1 && cap.last_pkt.cmd == COMM_CMD_PING);
}

/* TC-PROTO-05: Từ chối khung sai byte kết thúc EOF (!= 0x0D) */
static bool test_proto_bad_eof_rejected(void)
{
    const uint8_t bad_eof[9] = {0xAA, 0x55, 0x01, 0x00, 0x00, 0x00, 0x01, 0xD8, 0x0A};

    parser_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    comm_parser_t parser;
    comm_parser_init(&parser, on_test_packet, &cap);
    comm_parser_feed_buffer(&parser, bad_eof, sizeof(bad_eof));

    return (cap.call_count == 0 && parser.state == COMM_PARSE_STATE_WAIT_SOF1);
}

/* TC-PROTO-06: Đóng gói & giải mã cấu trúc nhị phân ChannelConfig_t đúng 32B (0x10) */
static bool test_proto_channel_config_32b_roundtrip(void)
{
    if (sizeof(ChannelConfig_t) != 32) return false;

    /* Vector #1 trong docs/AI_CHANNEL_CONFIG_GUIDE.md:
     * CH1 LM35, ADC_SINGLE, enabled=1, 1000ms, scale_a=100.0, raw_max=3300, high=50.0, hyst=1.0 */
    const uint8_t golden_cfg_0x10[41] = {
        0xAA, 0x55, 0x10, 0x01, 0x20, 0x00,
        0x01, 0x01, 0x01, 0xE8, 0x03, 0x01, 0x00, 0x01,
        0x00, 0x00, 0xC8, 0x42, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0xE4, 0x0C, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x48, 0x42, 0x00, 0x00, 0x80, 0x3F,
        0xD5, 0x6E, 0x0D
    };

    ChannelConfig_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.channel_id         = 1;
    cfg.interface_mode     = MODE_ADC_SINGLE;
    cfg.is_enabled         = 1;
    cfg.sample_interval_ms = 1000;
    cfg.metric_type        = METRIC_TEMPERATURE;
    cfg.unit_type          = UNIT_CELSIUS;
    cfg.calib_type         = CALIB_LINEAR;
    cfg.calib.adc.scale_a  = 100.0f;
    cfg.calib.adc.offset_b = 0.0f;
    cfg.calib.adc.raw_max_mv = 3300;
    cfg.alarm_low          = 0.0f;
    cfg.alarm_high         = 50.0f;
    cfg.alarm_hysteresis   = 1.0f;

    uint8_t frame[64] = {0};
    uint16_t frame_len = 0;
    if (!comm_packet_build(COMM_CMD_CONFIG_CHANNEL, 0x01, &cfg, sizeof(cfg),
                           frame, sizeof(frame), &frame_len)) {
        return false;
    }
    if (frame_len != 41 || memcmp(frame, golden_cfg_0x10, 41) != 0) {
        return false;
    }

    parser_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    comm_parser_t parser;
    comm_parser_init(&parser, on_test_packet, &cap);
    comm_parser_feed_buffer(&parser, frame, frame_len);

    if (cap.call_count != 1 || cap.last_pkt.len != 32) return false;
    ChannelConfig_t decoded;
    memcpy(&decoded, cap.last_pkt.payload, sizeof(decoded));

    return (decoded.channel_id == 1 &&
            decoded.sample_interval_ms == 1000 &&
            fabsf(decoded.calib.adc.scale_a - 100.0f) < 1e-5f &&
            fabsf(decoded.alarm_high - 50.0f) < 1e-5f);
}

/* ========================================================================= */
/* NHÓM 2: KIỂM THỬ RÀNG BUỘC PHẦN CỨNG & XUNG ĐỘT CHÂN (channel_hw_caps.c) */
/* ========================================================================= */

/* TC-CAPS-01: Kiểm tra ma trận mode hợp lệ cho từng nhóm cổng (ADC, DOUT, RS485) */
static bool test_caps_supported_modes_matrix(void)
{
    if (!channel_hw_caps_is_mode_supported(1, MODE_ADC_SINGLE)) return false;
    if (channel_hw_caps_is_mode_supported(1, MODE_RS485)) return false;
    if (channel_hw_caps_is_mode_supported(1, MODE_OUT_CONTROL)) return false;

    if (!channel_hw_caps_is_mode_supported(8, MODE_DIGITAL_IN)) return false;
    if (!channel_hw_caps_is_mode_supported(8, MODE_PULSE_COUNTER)) return false;
    if (channel_hw_caps_is_mode_supported(8, MODE_ADC_SINGLE)) return false;

    if (!channel_hw_caps_is_mode_supported(12, MODE_OUT_CONTROL)) return false;
    if (!channel_hw_caps_is_mode_supported(15, MODE_RS485)) return false;
    if (channel_hw_caps_is_mode_supported(15, MODE_ADC_SINGLE)) return false;

    return true;
}

/* TC-CAPS-02: Chặn xung đột chân vật lý PA5 hai chiều giữa CH7 (ADC) và CH8 (Opto) */
static bool test_caps_pa5_conflict_ch7_ch8(void)
{
    ChannelConfig_t table[CHANNEL_MAX_COUNT];
    memset(table, 0, sizeof(table));
    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        table[i].channel_id = i + 1;
    }

    uint8_t conflict_id = 0;

    /* 1. Khi CH7 tắt -> Bật CH8 an toàn */
    if (!channel_hw_caps_check_conflict(8, table, &conflict_id)) return false;

    /* 2. Khi CH7 đang bật (ADC1_IN5 trên PA5) -> Bật CH8 phải bị chặn và chỉ ra CH7 */
    table[6].is_enabled = 1;
    table[6].interface_mode = MODE_ADC_SINGLE;
    if (channel_hw_caps_check_conflict(8, table, &conflict_id)) return false;
    if (conflict_id != 7) return false;

    /* Cấu hình lại chính CH7 khi CH7 đang chạy thì không tự xung đột với chính nó */
    if (!channel_hw_caps_check_conflict(7, table, &conflict_id)) return false;

    /* 3. Chiều ngược lại: Tắt CH7, bật CH8 (Opto trên PA5) -> Bật CH7 bị chặn và chỉ ra CH8 */
    table[6].is_enabled = 0;
    table[7].is_enabled = 1;
    table[7].interface_mode = MODE_DIGITAL_IN;
    conflict_id = 0;
    if (channel_hw_caps_check_conflict(7, table, &conflict_id)) return false;
    if (conflict_id != 8) return false;

    return true;
}

/* TC-CAPS-03: Khóa cứng CH18 (USART6 kết nối ESP32) và biên ID ngoài dải (0, 19) */
static bool test_caps_block_ch18_and_bounds(void)
{
    /* CH18 chỉ cho phép MODE_DISABLED (0), chặn toàn bộ mode hoạt động 1..8 */
    if (!channel_hw_caps_is_mode_supported(18, MODE_DISABLED)) return false;

    for (int m = (int)MODE_ADC_SINGLE; m <= (int)MODE_UART; m++) {
        if (channel_hw_caps_is_mode_supported(18, (channel_interface_mode_t)m)) {
            return false;
        }
    }

    /* Biên ngoài dải 1..18 */
    if (channel_hw_caps_is_mode_supported(0, MODE_DISABLED)) return false;
    if (channel_hw_caps_is_mode_supported(19, MODE_DISABLED)) return false;
    if (channel_hw_caps_get(0) != NULL || channel_hw_caps_get(19) != NULL) return false;

    return true;
}

/* ========================================================================= */
/* NHÓM 3: KIỂM THỬ QUẢN LÝ MÃ LỖI ĐỘC LẬP PHẦN CỨNG (fault_manager.c)      */
/* ========================================================================= */

/* TC-FAULT-01: Chống trùng lặp mã lỗi 0x1003/0x1004 và cập nhật mức nghiêm trọng */
static bool test_fault_manager_dedup_and_severity(void)
{
    fault_manager_t fmgr;
    fault_manager_init(&fmgr);

    if (fault_manager_get_count(&fmgr) != 0) return false;
    if (fault_manager_get_max_severity(&fmgr) != FAULT_SEV_NONE) return false;

    /* Kích hoạt lặp 2 lần mã 0x1003 (WARNING) -> Chỉ lưu 1 bản ghi */
    fault_manager_set(&fmgr, FAULT_SENSOR_TIMEOUT);
    fault_manager_set(&fmgr, FAULT_SENSOR_TIMEOUT);
    if (fault_manager_get_count(&fmgr) != 1) return false;
    if (fault_manager_get_max_severity(&fmgr) != FAULT_SEV_WARNING) return false;

    /* Thêm lỗi CRITICAL (0x1001) -> Mức nghiêm trọng toàn trạm tăng lên CRITICAL */
    fault_manager_set(&fmgr, FAULT_4_20MA_LOOP_OPEN);
    if (fault_manager_get_count(&fmgr) != 2) return false;
    if (fault_manager_get_max_severity(&fmgr) != FAULT_SEV_CRITICAL) return false;

    /* Xóa lỗi CRITICAL -> Hạ mức nghiêm trọng về lại WARNING */
    fault_manager_clear(&fmgr, FAULT_4_20MA_LOOP_OPEN);
    return (fault_manager_get_count(&fmgr) == 1 &&
            fault_manager_is_active(&fmgr, FAULT_SENSOR_TIMEOUT) &&
            fault_manager_get_max_severity(&fmgr) == FAULT_SEV_WARNING);
}

/* TC-FAULT-02: Giải trừ hoàn toàn lỗi khi phục hồi (Auto-clear & hạ Severity về NONE) */
static bool test_fault_manager_full_recovery_clear(void)
{
    fault_manager_t fmgr;
    fault_manager_init(&fmgr);

    fault_manager_set(&fmgr, FAULT_SENSOR_TIMEOUT);
    fault_manager_set(&fmgr, FAULT_SENSOR_DATA_OUT_OF_BOUNDS);
    if (fault_manager_get_count(&fmgr) != 2) return false;

    /* Xóa mã không tồn tại phải trả false và không làm hỏng danh sách */
    if (fault_manager_clear(&fmgr, FAULT_SD_CARD_NOT_DETECTED)) return false;
    if (fault_manager_get_count(&fmgr) != 2) return false;

    /* Giải trừ lần lượt từng mã lỗi khi kênh hồi phục */
    if (!fault_manager_clear(&fmgr, FAULT_SENSOR_TIMEOUT)) return false;
    if (fault_manager_is_active(&fmgr, FAULT_SENSOR_TIMEOUT)) return false;
    if (!fault_manager_is_active(&fmgr, FAULT_SENSOR_DATA_OUT_OF_BOUNDS)) return false;
    if (fault_manager_get_max_severity(&fmgr) != FAULT_SEV_WARNING) return false;

    if (!fault_manager_clear(&fmgr, FAULT_SENSOR_DATA_OUT_OF_BOUNDS)) return false;
    return (fault_manager_get_count(&fmgr) == 0 &&
            !fault_manager_is_active(&fmgr, FAULT_SENSOR_DATA_OUT_OF_BOUNDS) &&
            fault_manager_get_max_severity(&fmgr) == FAULT_SEV_NONE);
}

int main(void)
{
    printf("==============================================================================\n");
    printf("  PURE C99 HOST UNIT TEST - STM32 SERVICES LAYER (src/services/)\n");
    printf("==============================================================================\n");
    printf("| %-11s | %-50s | %-6s |\n", "Test ID", "Kich ban kiem thu", "KetQua");
    printf("|-------------|----------------------------------------------------|--------|\n");

    RUN_TEST("TC-PROTO-01", "Golden PING frame (AA 55 01 00 00 00 01 D8 0D)",    test_proto_ping_golden_vector);
    RUN_TEST("TC-PROTO-02", "Stream parser chong nhieu rac & lap byte 0xAA",     test_proto_repeated_sof_noise);
    RUN_TEST("TC-PROTO-03", "Sai CRC16 -> Im lang bo qua & phuc hoi goi ke",     test_proto_bad_crc_and_recovery);
    RUN_TEST("TC-PROTO-04", "Chong tran payload LEN > 128 (Builder & Parser)",   test_proto_len_overflow_guard);
    RUN_TEST("TC-PROTO-05", "Tu choi khung sai byte ket thuc EOF (!= 0x0D)",     test_proto_bad_eof_rejected);
    RUN_TEST("TC-PROTO-06", "Round-trip 32B ChannelConfig_t (0x10 Golden Vec)",  test_proto_channel_config_32b_roundtrip);
    RUN_TEST("TC-CAPS-01",  "Ma tran mode hop le CH1(ADC)/CH12(OUT)/CH15(485)",  test_caps_supported_modes_matrix);
    RUN_TEST("TC-CAPS-02",  "Chan xung dot chan PA5 hai chieu giua CH7 & CH8",   test_caps_pa5_conflict_ch7_ch8);
    RUN_TEST("TC-CAPS-03",  "Khoa cung CH18 (ESP32 UART6) & bien ID 0/19",       test_caps_block_ch18_and_bounds);
    RUN_TEST("TC-FAULT-01", "Fault Manager dedup 0x1003 & leo thang Severity",   test_fault_manager_dedup_and_severity);
    RUN_TEST("TC-FAULT-02", "Giai tru hoan toan 0x1003/0x1004 ve SEV_NONE",      test_fault_manager_full_recovery_clear);

    printf("------------------------------------------------------------------------------\n");
    printf("TONG KET: %d/%d TEST CASES PASSED (%s)\n",
           g_passed_tests, g_total_tests,
           (g_passed_tests == g_total_tests) ? "100% OK" : "FAILED");
    printf("==============================================================================\n");

    return (g_passed_tests == g_total_tests) ? 0 : 1;
}
