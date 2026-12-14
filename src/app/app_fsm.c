/**
 * @file app_fsm.c
 * @brief Hiện thực máy trạng thái hữu hạn cho Datalogger công nghiệp trên Zephyr RTOS.
 */

#include "app_fsm.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include "bsp_lcd.h"
#include "bsp_uart.h"
#include "bsp_button.h"
#include "bsp_dout.h"

#include "../services/channel_hw_caps.h"
#include "keypad_multitap.h"

#define BOOT_SCREEN_DURATION_MS 5000
#define ERROR_TOGGLE_INTERVAL_MS 2000
#define DIAGNOSTIC_AUTO_EXIT_MS 30000

/* Bảng hàm kết nối driver nút bấm 74HC165 với button_manager */
static const button_driver_ops_t s_button_ops = {
    .init           = bsp_button_74hc165_init,
    .read_raw_state = bsp_button_74hc165_read_single,
    .button_scan    = bsp_button_74hc165_read_all_raw,
};

/* ========================================================================= */
/* HÀM TRỢ GIÚP TRUYỀN GÓI UART                                              */
/* ========================================================================= */

static void app_send_uart_response(app_context_t *app,
                                   uint8_t cmd,
                                   uint8_t seq,
                                   const void *payload,
                                   uint16_t payload_len)
{
    ARG_UNUSED(app);
    uint8_t tx_frame[COMM_MAX_FRAME_LEN];
    uint16_t actual_len = 0;

    if (comm_packet_build(cmd, seq, payload, payload_len, tx_frame, sizeof(tx_frame), &actual_len))
    {
        bsp_uart_send_bytes(tx_frame, actual_len);
    }
}

/* ========================================================================= */
/* CALLBACK XỬ LÝ GÓI TIN UART TỪ ESP32 AI GATEWAY                          */
/* ========================================================================= */

static void on_uart_packet_received(const comm_packet_t *packet, void *user_ctx)
{
    app_context_t *app = (app_context_t *)user_ctx;
    if (app == NULL || packet == NULL)
        return;

    app->ai_connected = true;
    bsp_lcd_update_uart_packet_log(packet->cmd, packet->seq, packet->len);

    switch (packet->cmd)
    {
    case COMM_CMD_PING:
    {
        app_send_uart_response(app, COMM_CMD_PONG, packet->seq, NULL, 0);
        break;
    }

    case COMM_CMD_READ_CHANNEL:
    {
        if (packet->len < 1)
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        uint8_t ch_id = packet->payload[0];
        comm_payload_read_channel_resp_t resp;
        if (channel_manager_read_single(app->channel_mgr, ch_id, &resp))
        {
            app_send_uart_response(app, COMM_CMD_RESP_CHANNEL, packet->seq, &resp, sizeof(resp));
        }
        else
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_CHANNEL_NOT_FOUND};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
        }
        break;
    }

    case COMM_CMD_GET_FAULTS:
    {
        /* 1. Đóng gói danh sách mã lỗi trả lời cho AI */
        comm_payload_faults_t faults_payload;
        faults_payload.fault_count = fault_manager_get_list(app->fault_mgr, faults_payload.fault_codes, 8);
        app_send_uart_response(app, COMM_CMD_RESP_FAULTS, packet->seq, &faults_payload, sizeof(faults_payload));

        /* 2. CHUYỂN NGAY MÀN HÌNH SANG DIAGNOSTIC LIST */
        app->prev_state = app->state;
        app->state = FSM_STATE_DIAGNOSTIC;
        app->diagnostic_highlight = -1;
        app->diagnostic_timeout_tick = app->state_timer + DIAGNOSTIC_AUTO_EXIT_MS;

        bsp_lcd_show_fault_list(faults_payload.fault_codes, faults_payload.fault_count, -1);
        break;
    }

    case COMM_CMD_CLEAR_FAULTS:
    {
        fault_manager_clear_all(app->fault_mgr);
        if (app->state == FSM_STATE_ERROR || app->state == FSM_STATE_DIAGNOSTIC)
        {
            app->state = FSM_STATE_IDLE;
        }
        comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
        app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        break;
    }

    case COMM_CMD_SET_LOGGING_MODE:
    {
        if (packet->len < sizeof(comm_payload_logging_t))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        const comm_payload_logging_t *log_cmd = (const comm_payload_logging_t *)packet->payload;
        app->logging_enabled = (log_cmd->enable != 0);
        if (log_cmd->sample_interval_ms >= 50)
        {
            app->logging_interval_ms = log_cmd->sample_interval_ms;
        }
        if (app->channel_mgr != NULL)
        {
            channel_manager_set_logging_config(app->channel_mgr, app->logging_enabled, app->logging_interval_ms);
            channel_manager_get_logging_config(app->channel_mgr, &app->logging_enabled, &app->logging_interval_ms);
        }
        app->ui_dirty = true;
        comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
        app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        break;
    }

    case COMM_CMD_INJECT_FAULT_TEST:
    {
        if (packet->len < sizeof(comm_payload_inject_fault_t))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        const comm_payload_inject_fault_t *inj = (const comm_payload_inject_fault_t *)packet->payload;
        if (inj->action != 0)
        {
            fault_manager_set(app->fault_mgr, inj->fault_code);
        }
        else
        {
            fault_manager_clear(app->fault_mgr, inj->fault_code);
        }
        comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
        app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        break;
    }

    case COMM_CMD_SET_BACKLIGHT:
    {
        if (packet->len < 1)
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        uint8_t enable = packet->payload[0];
        bsp_lcd_fsmc_set_backlight(enable != 0);

        /* Phản hồi ACK về cho ESP32 */
        comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
        app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        break;
    }
    case COMM_CMD_RESET_MCU:
    {
        /* 1. Lưu gọn cấu hình dirty trên RAM xuống Flash trước khi Soft-Reboot để không mất cấu hình */
        if (app->channel_mgr != NULL)
        {
            channel_manager_flush_nvs(app->channel_mgr);
        }
        /* 2. Gửi phản hồi ACK về cho ESP32 biết lệnh đã nhận thành công trước */
        comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
        app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        /* 3. Delay nhỏ (50ms) để chân TX kịp đẩy hết các byte UART ACK sang ESP32 */
        k_msleep(50);
        /* 4. Kích hoạt Reset toàn bộ chip STM32 */
        sys_reboot(SYS_REBOOT_COLD);
        break;
    }

    case COMM_CMD_CONFIG_CHANNEL:
    {
        if (packet->len < sizeof(ChannelConfig_t))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        ChannelConfig_t cfg;
        memcpy(&cfg, packet->payload, sizeof(ChannelConfig_t));

        int ret = channel_manager_configure(app->channel_mgr, &cfg, NULL, NULL);
        if (ret == 0)
        {
            comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
            app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        }
        else
        {
            uint8_t err_code;
            switch (ret)
            {
            case -EBUSY:
                err_code = COMM_ERR_PIN_CONFLICT;
                break;
            case -ENOTSUP:
                err_code = COMM_ERR_UNSUPPORTED_MODE;
                break;
            case -EINVAL:
                err_code = COMM_ERR_INVALID_PARAM;
                break;
            case -ENOSPC:
                err_code = COMM_ERR_STORAGE_FAIL;
                break;
            default:
                err_code = COMM_ERR_HARDWARE_FAILURE;
                break;
            }
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = err_code};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
        }
        break;
    }

    case COMM_CMD_CONFIG_PROPOSAL:
    {
        if (packet->len < sizeof(ChannelConfig_t))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        if (app->ai_proposal_pending)
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_BUSY};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        /* Lưu trữ cấu hình AI đề xuất vào bộ đệm chờ người dùng duyệt */
        memcpy(&app->ai_proposal_cfg, packet->payload, sizeof(ChannelConfig_t));
        app->ai_proposal_seq = packet->seq;
        app->ai_proposal_pending = true;

        /* Lưu lại trạng thái trước khi mở Popup (nếu không phải Screensaver/Init) */
        if (app->state != FSM_STATE_SCREENSAVER_SLEEP && app->state != FSM_STATE_INIT) {
            app->pre_popup_state = app->state;
        } else {
            app->pre_popup_state = FSM_STATE_HOME_DASHBOARD;
        }

        /* Đánh thức màn hình nếu đang ngủ */
        if (app->state == FSM_STATE_SCREENSAVER_SLEEP) {
            bsp_lcd_fsmc_set_backlight(true);
        }

        app->state = FSM_STATE_AI_PROPOSAL;
        app->last_user_activity_tick = app->state_timer;
        app->ui_dirty = true;
        break;
    }

    case COMM_CMD_DISABLE_CHANNEL:
    {
        if (packet->len < 1)
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        uint8_t ch_id = packet->payload[0];
        int ret = channel_manager_disable(app->channel_mgr, ch_id);
        if (ret == 0)
        {
            comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
            app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        }
        else
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_CHANNEL_NOT_FOUND};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
        }
        break;
    }

    case COMM_CMD_GET_CHANNEL_CONFIG:
    {
        if (packet->len < 1)
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        uint8_t ch_id = packet->payload[0];
        ChannelConfig_t cfg;
        int ret = channel_manager_get_channel_config(app->channel_mgr, ch_id, &cfg);
        if (ret == 0)
        {
            app_send_uart_response(app, COMM_CMD_RESP_CHANNEL_CONFIG, packet->seq, &cfg, sizeof(cfg));
        }
        else
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_CHANNEL_NOT_FOUND};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
        }
        break;
    }

    case COMM_CMD_GET_CONFIG_VERSION:
    {
        config_table_header_t hdr = {0};
        channel_manager_get_config_table(app->channel_mgr, &hdr, NULL, 0);

        comm_payload_config_version_t resp;
        resp.config_version = hdr.config_version;
        resp.crc32 = hdr.crc32;
        resp.active_channels_count = channel_manager_get_active_count(app->channel_mgr);
        resp.is_dirty = (app->channel_mgr != NULL && app->channel_mgr->is_dirty) ? 1 : 0;

        app_send_uart_response(app, COMM_CMD_RESP_CONFIG_VERSION, packet->seq, &resp, sizeof(resp));
        break;
    }

    case COMM_CMD_FLUSH_CONFIG_NVS:
    {
        int ret = channel_manager_flush_nvs(app->channel_mgr);
        if (ret == 0)
        {
            comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
            app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        }
        else
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_STORAGE_FAIL};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
        }
        break;
    }

    case COMM_CMD_FACTORY_RESET:
    {
        int ret = channel_manager_factory_reset(app->channel_mgr);
        if (ret == 0)
        {
            comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
            app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        }
        else
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_STORAGE_FAIL};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
        }
        break;
    }

    case COMM_CMD_SET_OUTPUT:
    {
        if (packet->len < sizeof(comm_payload_set_output_t))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        const comm_payload_set_output_t *cmd_out = (const comm_payload_set_output_t *)packet->payload;
        if (!channel_hw_caps_is_mode_supported(cmd_out->channel_id, MODE_OUT_CONTROL))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_UNSUPPORTED_MODE};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        bsp_dout_set(cmd_out->channel_id, cmd_out->output_state);
        if (app->channel_mgr != NULL && cmd_out->channel_id >= 1 && cmd_out->channel_id <= CHANNEL_MAX_COUNT)
        {
            channel_runtime_t *ch = &app->channel_mgr->channels[cmd_out->channel_id - 1];
            ch->last_value = (float)cmd_out->output_state;
            ch->is_valid = true;
        }

        comm_payload_ack_t ack = {.acked_cmd = packet->cmd, .status = COMM_ERR_OK};
        app_send_uart_response(app, COMM_CMD_ACK, packet->seq, &ack, sizeof(ack));
        break;
    }

    case COMM_CMD_GET_OUTPUT_STATE:
    {
        if (packet->len < 1)
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        uint8_t ch_id = packet->payload[0];
        if (!channel_hw_caps_is_mode_supported(ch_id, MODE_OUT_CONTROL))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_UNSUPPORTED_MODE};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        comm_payload_output_state_t resp;
        resp.channel_id = ch_id;
        resp.output_state = bsp_dout_get(ch_id);

        app_send_uart_response(app, COMM_CMD_RESP_OUTPUT_STATE, packet->seq, &resp, sizeof(resp));
        break;
    }

    case COMM_CMD_GET_DYNAMIC_TELEMETRY:
    {
        comm_payload_dynamic_telemetry_t telem;
        uint16_t actual_len = 0;
        uint8_t fault_count = fault_manager_get_count(app->fault_mgr);

        channel_manager_get_dynamic_telemetry(app->channel_mgr, fault_count, app->logging_enabled ? 1 : 0, &telem, &actual_len);
        app_send_uart_response(app, COMM_CMD_RESP_DYNAMIC_TELEMETRY, packet->seq, &telem, actual_len);
        break;
    }
    case COMM_CMD_SET_PIN:
    {
        if (packet->len < sizeof(comm_payload_set_pin_t))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        const comm_payload_set_pin_t *pin_cmd = (const comm_payload_set_pin_t *)packet->payload;
        char current_pin[8] = {0};
        if (app->channel_mgr != NULL) {
            channel_manager_get_pin(app->channel_mgr, current_pin, sizeof(current_pin));
        } else {
            strcpy(current_pin, "1234");
        }

        /* 1. Kiểm tra xác thực mã PIN hiện tại */
        if (strcmp(pin_cmd->current_pin, current_pin) != 0)
        {
            app->auth_failed_attempts++;
            uint32_t now_ms = k_uptime_get_32();
            if (app->auth_failed_attempts >= 3)
            {
                app->auth_lockout_until_tick = now_ms + 30000;
            }
            comm_payload_set_pin_resp_t resp = {
                .status = COMM_ERR_AUTH_FAIL,
                .message = "WRONG CURRENT PIN"
            };
            app_send_uart_response(app, COMM_CMD_RESP_SET_PIN, packet->seq, &resp, sizeof(resp));
            break;
        }

        /* 2. Cập nhật mã PIN mới vào Flash */
        int ret = -EINVAL;
        if (app->channel_mgr != NULL) {
            ret = channel_manager_set_pin(app->channel_mgr, pin_cmd->new_pin);
        }
        if (ret == 0)
        {
            app->auth_failed_attempts = 0;
            comm_payload_set_pin_resp_t resp;
            memset(&resp, 0, sizeof(resp));
            resp.status = COMM_ERR_OK;
            strncpy(resp.message, (pin_cmd->source == 1) ? "VOICE PIN UPDATED OK" : "APP PIN UPDATED OK", sizeof(resp.message) - 1);
            app_send_uart_response(app, COMM_CMD_RESP_SET_PIN, packet->seq, &resp, sizeof(resp));
            bsp_lcd_show_auth_screen(pin_cmd->source == 1 ? "PIN MOI (GIONG NOI)" : "PIN MOI (APP)", '\0', false);
        }
        else
        {
            comm_payload_set_pin_resp_t resp = {
                .status = COMM_ERR_INVALID_PIN_FORMAT,
                .message = "PIN MUST BE 4-6 NUMS"
            };
            app_send_uart_response(app, COMM_CMD_RESP_SET_PIN, packet->seq, &resp, sizeof(resp));
        }
        break;
    }
    case COMM_CMD_SET_CLOUD_CONFIG:
    {
        if (packet->len < sizeof(comm_payload_cloud_config_t))
        {
            comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_INVALID_PARAM};
            app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
            break;
        }

        comm_payload_cloud_config_t cloud_cmd;
        memcpy(&cloud_cmd, packet->payload, sizeof(cloud_cmd));

        int ret = -EINVAL;
        if (app->channel_mgr != NULL)
        {
            ret = channel_manager_set_cloud_config(app->channel_mgr, &cloud_cmd.config);
            if (ret == 0 && (app->state < FSM_STATE_MAIN_MENU || app->state > FSM_STATE_SAVE_CONFIRM))
            {
                channel_manager_get_cloud_config(app->channel_mgr, &app->staging_cloud_cfg);
            }
        }

        comm_payload_cloud_config_resp_t resp;
        memset(&resp, 0, sizeof(resp));
        resp.status = (ret == 0) ? COMM_ERR_OK : COMM_ERR_INVALID_PARAM;
        strncpy(resp.message, (ret == 0) ? "CLOUD CFG RAM OK" : "CLOUD CFG FAIL", sizeof(resp.message) - 1);
        app_send_uart_response(app, COMM_CMD_RESP_CLOUD_CONFIG, packet->seq, &resp, sizeof(resp));
        break;
    }
    case COMM_CMD_RESP_CLOUD_CONFIG:
    case COMM_CMD_ACK:
    case COMM_CMD_NACK:
    {
        /* Các gói phản hồi từ ESP32 -> STM32: tiếp nhận im lặng, tuyệt đối không trả NACK ngược lại */
        break;
    }

    default:
    {
        comm_payload_nack_t nack = {.failed_cmd = packet->cmd, .error_code = COMM_ERR_UNKNOWN_CMD};
        app_send_uart_response(app, COMM_CMD_NACK, packet->seq, &nack, sizeof(nack));
        break;
    }
    }
}

/* ========================================================================= */
/* CẤU TRÚC DỮ LIỆU CÂY MENU VÀ BẢNG LỰA CHỌN TĨNH                           */
/* ========================================================================= */

static const char *s_main_menu_items[] = {
    "CHANNEL CONFIG",
    "CLOUD & UPLINK",
    "LOGGING & STORAGE",
    "COMMUNICATION",
    "ALARM & THRESHOLD",
    "SYSTEM & RTC",
    "DIAGNOSTIC & I/O"
};
#define MAIN_MENU_COUNT ((uint8_t)(sizeof(s_main_menu_items) / sizeof(s_main_menu_items[0])))
static uint8_t s_main_menu_selected_idx = 0;

static const char *s_cloud_uplink_items[] = {
    "Giao thuc [MQTT]",
    "Broker Host/IP",
    "Cong Server (Port)",
    "Chu ky Uplink (s)"
};
#define CLOUD_UPLINK_COUNT ((uint8_t)(sizeof(s_cloud_uplink_items) / sizeof(s_cloud_uplink_items[0])))

static const char *s_ch_list_items[] = {
    "Kenh 1 (LM35 - PC2)",
    "Kenh 2 (LDR - PC0)",
    "Kenh 3 (Power - PB0)",
    "Kenh 4 (ACS712 - PB1)",
    "Kenh 5 (VR1 - PC1)",
    "Kenh 6 (Header P11-3)",
    "Kenh 7 (Header P11-1)",
    "Kenh 8 (Opto X0 - PA5)"
};
#define CH_LIST_COUNT ((uint8_t)(sizeof(s_ch_list_items) / sizeof(s_ch_list_items[0])))

static const char *s_ch_params_items[] = {
    "Kich hoat (Enable)",
    "Che do giao tiep",
    "Dai luong do",
    "Don vi do",
    "He so Scale A",
    "Do lech Offset B",
    "Chu ky lay mau (ms)"
};
#define CH_PARAMS_COUNT ((uint8_t)(sizeof(s_ch_params_items) / sizeof(s_ch_params_items[0])))

static const char *s_log_storage_items[] = {
    "Bat/Tat Ghi [REC/STOP]",
    "Chu ky ghi Log (ms)"
};
#define LOG_STORAGE_COUNT ((uint8_t)(sizeof(s_log_storage_items) / sizeof(s_log_storage_items[0])))

static const char *s_comm_items[] = {
    "Baudrate RS485 Modbus",
    "Baudrate UART ESP32 (115200)"
};
#define COMM_COUNT ((uint8_t)(sizeof(s_comm_items) / sizeof(s_comm_items[0])))

static const char *s_alarm_items[] = {
    "Chon kenh cai dat",
    "Nguong cao (Alarm High)",
    "Nguong thap (Alarm Low)",
    "Do tre Hysteresis",
    "Thoi gian chong doi (s)",
    "Canh bao dut vong 4-20mA"
};
#define ALARM_COUNT ((uint8_t)(sizeof(s_alarm_items) / sizeof(s_alarm_items[0])))

static const char *s_sys_items[] = {
    "Doi ma PIN he thong",
    "Thoi gian tat den man hinh",
    "Khoi dong lai he thong"
};
#define SYS_COUNT ((uint8_t)(sizeof(s_sys_items) / sizeof(s_sys_items[0])))

/* Các bảng lựa chọn ENUM tĩnh */
static const char *s_enable_opts[] = { "DISABLE", "ENABLE" };
#define ENABLE_OPTS_COUNT 2

static const char *s_mode_opts[] = {
    "DISABLED", "ADC_SINGLE", "DIGITAL_IN", "PULSE_COUNT",
    "OUT_CONTROL", "I2C", "RS485", "RS232", "UART"
};
#define MODE_OPTS_COUNT 9

static const char *s_metric_opts[] = {
    "NONE", "TEMPERATURE", "HUMIDITY", "CURRENT_4_20MA",
    "VOLTAGE", "PH", "SOIL_MOISTURE", "PRESSURE", "PULSE_COUNT", "DIGITAL"
};
#define METRIC_OPTS_COUNT 10

static const char *s_unit_opts[] = {
    "degC", "%RH", "mA", "V", "pH", "Bar", "ppm", "RAW"
};
#define UNIT_OPTS_COUNT 8

static const char *s_baud_opts[] = { "9600", "19200", "38400", "115200" };
#define BAUD_OPTS_COUNT 4

static const char *s_cloud_proto_opts[] = { "MQTT", "HTTP", "WEBSOCKET" };
#define CLOUD_PROTO_OPTS_COUNT 3

static const char *s_esp32_baud_opts[] = { "9600", "115200", "230400", "460800" };
#define ESP32_BAUD_OPTS_COUNT 4

static const char *s_screensaver_opts[] = { "1 PHUT", "5 PHUT", "10 PHUT", "LUON SANG" };
#define SCREENSAVER_OPTS_COUNT 4

static const char * const s_ch_select_opts[] = {
    "Kenh 1", "Kenh 2", "Kenh 3", "Kenh 4", "Kenh 5", "Kenh 6",
    "Kenh 7", "Kenh 8", "Kenh 9", "Kenh 10", "Kenh 11", "Kenh 12",
    "Kenh 13", "Kenh 14", "Kenh 15", "Kenh 16", "Kenh 17", "Kenh 18"
};
#define CH_SELECT_OPTS_COUNT 18

/* ========================================================================= */
/* BẢNG MÔ TẢ THAM SỐ HƯỚNG DỮ LIỆU (TABLE-DRIVEN PARAMETER DESCRIPTORS)     */
/* ========================================================================= */

typedef struct {
    edit_target_t       target;
    const char         *label;
    const char * const *options;
    uint8_t             option_count;
    const char         *unit;
    bool                use_ch_unit;
    bool                sync_channel_mgr;
    bool                sets_dirty;
    void (*commit_fn)(app_context_t *app, double num_val);
} param_desc_t;

static void commit_ch_enabled(app_context_t *a, double v)    { (void)v; a->staging_cfg.is_enabled = a->edit_enum_idx; }
static void commit_ch_mode(app_context_t *a, double v)       { (void)v; a->staging_cfg.interface_mode = a->edit_enum_idx; }
static void commit_ch_metric(app_context_t *a, double v)     { (void)v; a->staging_cfg.metric_type = a->edit_enum_idx; }
static void commit_ch_unit(app_context_t *a, double v)       { (void)v; a->staging_cfg.unit_type = a->edit_enum_idx; }
static void commit_log_enable(app_context_t *a, double v)    { (void)v; a->logging_enabled = (a->edit_enum_idx != 0); }
static void commit_cloud_proto(app_context_t *a, double v)   { (void)v; a->staging_cloud_cfg.protocol = (cloud_protocol_t)a->edit_enum_idx; }
static void commit_alarm_channel(app_context_t *a, double v) {
    (void)v;
    a->selected_channel_id = a->edit_enum_idx + 1;
    if (a->channel_mgr != NULL) {
        channel_manager_get_channel_config(a->channel_mgr, a->selected_channel_id, &a->staging_cfg);
    }
}
static void commit_sys_screensaver(app_context_t *a, double v) {
    (void)v;
    static const uint16_t s_timeouts[] = { 60, 300, 600, 0 };
    a->screensaver_timeout_s = s_timeouts[a->edit_enum_idx % SCREENSAVER_OPTS_COUNT];
}
static void commit_ch_scale_a(app_context_t *a, double v)    { a->staging_cfg.calib.adc.scale_a = (float)v; }
static void commit_ch_offset_b(app_context_t *a, double v)   { a->staging_cfg.calib.adc.offset_b = (float)v; }
static void commit_ch_interval(app_context_t *a, double v)   { a->staging_cfg.sample_interval_ms = (uint16_t)v; }
static void commit_log_interval(app_context_t *a, double v)  { a->logging_interval_ms = (uint16_t)v; }
static void commit_cloud_port(app_context_t *a, double v)    { a->staging_cloud_cfg.broker_port = (uint16_t)v; }
static void commit_cloud_interval(app_context_t *a, double v){ a->staging_cloud_cfg.uplink_interval_s = (uint16_t)v; }
static void commit_alarm_high(app_context_t *a, double v)    { a->staging_cfg.alarm_high = (float)v; }
static void commit_alarm_low(app_context_t *a, double v)     { a->staging_cfg.alarm_low = (float)v; }
static void commit_alarm_hyst(app_context_t *a, double v)    { a->staging_cfg.alarm_hysteresis = (float)v; }
static void commit_alarm_debounce(app_context_t *a, double v){ a->alarm_debounce_s = (uint16_t)v; }

static const param_desc_t s_param_table[] = {
    /* Enum parameters */
    { EDIT_TARGET_CH_ENABLED,       "Kich hoat Kenh",      s_enable_opts,      ENABLE_OPTS_COUNT,      NULL,          false, true,  true,  commit_ch_enabled },
    { EDIT_TARGET_CH_MODE,          "Che do giao tiep",    s_mode_opts,        MODE_OPTS_COUNT,        NULL,          false, true,  true,  commit_ch_mode },
    { EDIT_TARGET_CH_METRIC,        "Dai luong do",        s_metric_opts,      METRIC_OPTS_COUNT,      NULL,          false, true,  true,  commit_ch_metric },
    { EDIT_TARGET_CH_UNIT,          "Don vi do",           s_unit_opts,        UNIT_OPTS_COUNT,        NULL,          false, true,  true,  commit_ch_unit },
    { EDIT_TARGET_LOG_ENABLE,       "Ghi du lieu Log",     s_enable_opts,      ENABLE_OPTS_COUNT,      NULL,          false, false, true,  commit_log_enable },
    { EDIT_TARGET_RS485_BAUD,       "Baudrate Modbus",     s_baud_opts,        BAUD_OPTS_COUNT,        NULL,          false, false, true,  NULL },
    { EDIT_TARGET_CLOUD_PROTO,      "Giao thuc Cloud",     s_cloud_proto_opts, CLOUD_PROTO_OPTS_COUNT, NULL,          false, false, true,  commit_cloud_proto },
    { EDIT_TARGET_ALARM_CHANNEL,    "Chon kenh cai dat",   s_ch_select_opts,   CH_SELECT_OPTS_COUNT,   NULL,          false, false, false, commit_alarm_channel },
    { EDIT_TARGET_ALARM_LOOP_BREAK, "Dut vong 4-20mA",     s_enable_opts,      ENABLE_OPTS_COUNT,      NULL,          false, false, true,  NULL },
    { EDIT_TARGET_ESP32_BAUD,       "Baud UART ESP32",     s_esp32_baud_opts,  ESP32_BAUD_OPTS_COUNT,  NULL,          false, false, true,  NULL },
    { EDIT_TARGET_SYS_SCREENSAVER,  "Tat den man hinh",    s_screensaver_opts, SCREENSAVER_OPTS_COUNT, NULL,          false, false, true,  commit_sys_screensaver },
    /* Numeric / String parameters */
    { EDIT_TARGET_CH_SCALE_A,       "He so Scale A",       NULL, 0, "",            false, true,  true, commit_ch_scale_a },
    { EDIT_TARGET_CH_OFFSET_B,      "Do lech Offset B",    NULL, 0, "",            false, true,  true, commit_ch_offset_b },
    { EDIT_TARGET_CH_INTERVAL,      "Chu ky doc kenh",     NULL, 0, "ms",          false, true,  true, commit_ch_interval },
    { EDIT_TARGET_LOG_INTERVAL,     "Chu ky ghi log",      NULL, 0, "ms",          false, false, true, commit_log_interval },
    { EDIT_TARGET_SYS_PIN,          "DOI MA PIN MOI",      NULL, 0, "(4-6 so)",    false, false, true, NULL },
    { EDIT_TARGET_CLOUD_HOST,       "Broker Host/IP",      NULL, 0, "(IP/Domain)", false, false, true, NULL },
    { EDIT_TARGET_CLOUD_PORT,       "Cong Server (Port)",  NULL, 0, "Port",        false, false, true, commit_cloud_port },
    { EDIT_TARGET_CLOUD_INTERVAL,   "Chu ky Uplink",       NULL, 0, "s",           false, false, true, commit_cloud_interval },
    { EDIT_TARGET_ALARM_HIGH,       "Nguong cao (High)",   NULL, 0, NULL,          true,  true,  true, commit_alarm_high },
    { EDIT_TARGET_ALARM_LOW,        "Nguong thap (Low)",   NULL, 0, NULL,          true,  true,  true, commit_alarm_low },
    { EDIT_TARGET_ALARM_HYST,       "Do tre Hysteresis",   NULL, 0, NULL,          true,  true,  true, commit_alarm_hyst },
    { EDIT_TARGET_ALARM_DEBOUNCE,   "Thoi gian chong doi", NULL, 0, "s",           false, false, true, commit_alarm_debounce },
};

static const param_desc_t *find_param_desc(edit_target_t target)
{
    for (size_t i = 0; i < (sizeof(s_param_table) / sizeof(s_param_table[0])); i++) {
        if (s_param_table[i].target == target) {
            return &s_param_table[i];
        }
    }
    return NULL;
}

/* ========================================================================= */
/* BỘ VẼ GIAO DIỆN THEO CỜ BẨN (DIRTY FLAG RENDER DISPATCHER)                */
/* ========================================================================= */

static void render_current_screen(app_context_t *app)
{
    if (app == NULL) return;

    switch (app->state)
    {
    case FSM_STATE_HOME_DASHBOARD:
    {
        sensor_telemetry_snapshot_t snapshot;
        memset(&snapshot, 0, sizeof(snapshot));
        if (app->channel_mgr != NULL) {
            channel_manager_get_snapshot(app->channel_mgr, &snapshot);
        }
        uint8_t fault_count = fault_manager_get_count(app->fault_mgr);
        bsp_lcd_show_dashboard_paged(&snapshot,
                                     app->dashboard_page,
                                     app->logging_enabled,
                                     app->ai_connected ? "AI:OK" : "AI:--",
                                     fault_count);
        break;
    }

    case FSM_STATE_AUTH_LOGIN:
    {
        uint32_t now_ms = k_uptime_get_32();
        if (now_ms < app->auth_lockout_until_tick) {
            uint32_t rem_sec = (app->auth_lockout_until_tick - now_ms + 999) / 1000;
            char lockout_buf[32];
            snprintf(lockout_buf, sizeof(lockout_buf), "KHOA! CHO %us", rem_sec);
            bsp_lcd_show_auth_screen(lockout_buf, '\0', false);
        } else {
            bsp_lcd_show_auth_screen(app->input_buffer, '\0', true);
        }
        break;
    }

    case FSM_STATE_MAIN_MENU:
    {
        bsp_lcd_show_menu("MAIN MENU HE THONG", s_main_menu_items, MAIN_MENU_COUNT, s_main_menu_selected_idx);
        break;
    }

    case FSM_STATE_SUBMENU_LIST:
    {
        switch (app->active_submenu)
        {
        case SUBMENU_CHANNEL_LIST:
            bsp_lcd_show_menu("CHON KENH CAU HINH", s_ch_list_items, CH_LIST_COUNT, app->submenu_selected_idx);
            break;
        case SUBMENU_CHANNEL_PARAMS:
        {
            char title[32];
            snprintf(title, sizeof(title), "THAM SO KENH %u", app->selected_channel_id);
            bsp_lcd_show_menu(title, s_ch_params_items, CH_PARAMS_COUNT, app->submenu_selected_idx);
            break;
        }
        case SUBMENU_CLOUD_UPLINK:
            bsp_lcd_show_menu("CLOUD & UPLINK", s_cloud_uplink_items, CLOUD_UPLINK_COUNT, app->submenu_selected_idx);
            break;
        case SUBMENU_LOGGING_STORAGE:
            bsp_lcd_show_menu("LOGGING & STORAGE", s_log_storage_items, LOG_STORAGE_COUNT, app->submenu_selected_idx);
            break;
        case SUBMENU_COMMUNICATION:
            bsp_lcd_show_menu("COMMUNICATION", s_comm_items, COMM_COUNT, app->submenu_selected_idx);
            break;
        case SUBMENU_ALARM_THRESHOLD:
        {
            char title[32];
            snprintf(title, sizeof(title), "ALARM & THRESHOLD (CH%u)", app->selected_channel_id);
            bsp_lcd_show_menu(title, s_alarm_items, ALARM_COUNT, app->submenu_selected_idx);
            break;
        }
        case SUBMENU_SYSTEM_RTC:
            bsp_lcd_show_menu("SYSTEM & RTC", s_sys_items, SYS_COUNT, app->submenu_selected_idx);
            break;
        default:
            break;
        }
        break;
    }

    case FSM_STATE_EDIT_ENUM:
    {
        const param_desc_t *desc = find_param_desc(app->edit_target);
        if (desc != NULL && desc->options != NULL && desc->option_count > 0) {
            const char *opt = desc->options[app->edit_enum_idx % desc->option_count];
            bsp_lcd_show_edit_enum(desc->label, opt, app->edit_enum_idx, desc->option_count);
        }
        break;
    }

    case FSM_STATE_EDIT_NUMERIC:
    {
        const param_desc_t *desc = find_param_desc(app->edit_target);
        const char *name = (desc != NULL) ? desc->label : "";
        const char *unit = "";
        if (desc != NULL) {
            if (desc->use_ch_unit) {
                unit = s_unit_opts[(app->staging_cfg.unit_type < UNIT_OPTS_COUNT) ? app->staging_cfg.unit_type : 0];
            } else if (desc->unit != NULL) {
                unit = desc->unit;
            }
        }
        bsp_lcd_show_edit_numeric(name, app->input_buffer, unit);
        break;
    }

    case FSM_STATE_SAVE_CONFIRM:
    {
        bsp_lcd_show_save_confirm();
        break;
    }

    case FSM_STATE_DIAGNOSTICS_LIVE:
    {
        uint16_t codes[8];
        uint8_t count = fault_manager_get_list(app->fault_mgr, codes, 8);
        bsp_lcd_show_fault_list(codes, count, app->diagnostic_highlight);
        break;
    }

    case FSM_STATE_ALARM_POPUP:
    {
        bsp_lcd_show_error_banner_toggle();
        break;
    }

    case FSM_STATE_AI_PROPOSAL:
    {
        bsp_lcd_show_ai_proposal(
            app->ai_proposal_cfg.channel_id,
            s_mode_opts[(app->ai_proposal_cfg.interface_mode < MODE_OPTS_COUNT) ? app->ai_proposal_cfg.interface_mode : 0],
            s_metric_opts[(app->ai_proposal_cfg.metric_type < METRIC_OPTS_COUNT) ? app->ai_proposal_cfg.metric_type : 0]
        );
        break;
    }

    default:
        break;
    }
}

/* ========================================================================= */
/* CALLBACKS BÀN PHÍM (KEYPAD MULTITAP HANDLERS)                             */
/* ========================================================================= */

static void on_keypad_commit_handler(char committed_char, const char *current_str, uint8_t cursor_pos, void *user_data)
{
    (void)committed_char;
    (void)current_str;
    (void)cursor_pos;
    app_context_t *app = (app_context_t *)user_data;
    if (app == NULL) return;
    app->ui_dirty = true;
}

static void on_keypad_preview_handler(char preview_char, uint8_t cursor_pos, void *user_data)
{
    (void)cursor_pos;
    app_context_t *app = (app_context_t *)user_data;
    if (app == NULL) return;

    if (app->state == FSM_STATE_AUTH_LOGIN) {
        bsp_lcd_show_auth_screen(app->input_buffer, preview_char, false);
    }
}

static void on_keypad_backspace_handler(const char *current_str, uint8_t cursor_pos, void *user_data)
{
    (void)current_str;
    (void)cursor_pos;
    app_context_t *app = (app_context_t *)user_data;
    if (app == NULL) return;
    app->ui_dirty = true;
}

static void on_keypad_nav_handler(keypad_key_t key, button_event_t evt, void *user_data)
{
    app_context_t *app = (app_context_t *)user_data;
    if (app == NULL || evt != BUTTON_EVT_CLICK) return;

    /* Ghi nhận hoạt động người dùng để reset Inactivity và Screensaver */
    app->last_user_activity_tick = app->state_timer;

    /* 1. Xử lý đánh thức màn hình (Wake-up Guard) */
    if (app->state == FSM_STATE_SCREENSAVER_SLEEP)
    {
        bsp_lcd_fsmc_set_backlight(true);
        app->state = FSM_STATE_HOME_DASHBOARD;
        app->ui_dirty = true;
        return; /* Nuốt phím đầu tiên */
    }

    /* 2. Điều phối theo máy trạng thái */
    switch (app->state)
    {
    case FSM_STATE_HOME_DASHBOARD:
    {
        /* Phím UP/DOWN: Cuộn trang kênh */
        if (key == KEYPAD_KEY_UP)
        {
            if (app->dashboard_page > 0) app->dashboard_page--;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_DOWN)
        {
            app->dashboard_page = (app->dashboard_page + 1) % 2; /* 2 trang (8 kênh) */
            app->ui_dirty = true;
        }
        /* Phím 3: Bật / Tắt Logging */
        else if (key == KEYPAD_KEY_3)
        {
            app->logging_enabled = !app->logging_enabled;
            if (app->channel_mgr != NULL) {
                channel_manager_set_logging_config(app->channel_mgr, app->logging_enabled, app->logging_interval_ms);
            }
            app->ui_dirty = true;
        }
        /* Phím ENTER: Vào màn hình đăng nhập PIN */
        else if (key == KEYPAD_KEY_ENTER)
        {
            if (app->channel_mgr != NULL) {
                channel_manager_set_save_lock(app->channel_mgr, true);
            }
            app->prev_state = app->state;
            app->state = FSM_STATE_AUTH_LOGIN;
            memset(app->input_buffer, 0, sizeof(app->input_buffer));
            keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
            keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_AUTH_LOGIN:
    {
        uint32_t now_ms = k_uptime_get_32();
        if (key == KEYPAD_KEY_BACK)
        {
            keypad_multitap_abort(&app->keypad);
            keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NAV);
            if (app->channel_mgr != NULL) {
                channel_manager_set_save_lock(app->channel_mgr, false);
            }
            app->state = FSM_STATE_HOME_DASHBOARD;
            app->ui_dirty = true;
            break;
        }

        /* Khóa cứng bàn phím nếu đang trong thời gian Lockout 30s chống Brute-force */
        if (now_ms < app->auth_lockout_until_tick)
        {
            app->ui_dirty = true;
            break;
        }

        if (key == KEYPAD_KEY_ENTER)
        {
            char current_pin[8] = {0};
            if (app->channel_mgr != NULL) {
                channel_manager_get_pin(app->channel_mgr, current_pin, sizeof(current_pin));
            } else {
                strcpy(current_pin, "1234");
            }

            /* Xác thực mã PIN chính xác từ Flash */
            if (strlen(app->input_buffer) >= 4 && strcmp(app->input_buffer, current_pin) == 0)
            {
                app->auth_failed_attempts = 0;
                app->state = FSM_STATE_MAIN_MENU;
                s_main_menu_selected_idx = 0;
                keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NAV);
                app->ui_dirty = true;
            }
            else
            {
                app->auth_failed_attempts++;
                memset(app->input_buffer, 0, sizeof(app->input_buffer));
                keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));

                if (app->auth_failed_attempts >= 3)
                {
                    app->auth_lockout_until_tick = now_ms + 30000;
                    bsp_lcd_show_auth_screen("KHOA 30S: SAI 3 LAN!", '\0', false);
                }
                else
                {
                    char err_msg[32];
                    snprintf(err_msg, sizeof(err_msg), "SAI PIN! (%u/3)", app->auth_failed_attempts);
                    bsp_lcd_show_auth_screen(err_msg, '\0', false);
                }
            }
        }
        break;
    }

    case FSM_STATE_MAIN_MENU:
    {
        if (key == KEYPAD_KEY_UP)
        {
            if (s_main_menu_selected_idx > 0) s_main_menu_selected_idx--;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_DOWN)
        {
            if (s_main_menu_selected_idx < MAIN_MENU_COUNT - 1) s_main_menu_selected_idx++;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_BACK)
        {
            if (app->config_dirty) {
                app->state = FSM_STATE_SAVE_CONFIRM;
            } else {
                if (app->channel_mgr != NULL) {
                    channel_manager_set_save_lock(app->channel_mgr, false);
                }
                app->state = FSM_STATE_HOME_DASHBOARD;
            }
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_ENTER)
        {
            switch (s_main_menu_selected_idx)
            {
            case 0: /* Channel Config */
                app->active_submenu = SUBMENU_CHANNEL_LIST;
                app->submenu_selected_idx = 0;
                app->state = FSM_STATE_SUBMENU_LIST;
                break;
            case 1: /* Cloud & Uplink */
                app->active_submenu = SUBMENU_CLOUD_UPLINK;
                app->submenu_selected_idx = 0;
                app->state = FSM_STATE_SUBMENU_LIST;
                break;
            case 2: /* Logging & Storage */
                app->active_submenu = SUBMENU_LOGGING_STORAGE;
                app->submenu_selected_idx = 0;
                app->state = FSM_STATE_SUBMENU_LIST;
                break;
            case 3: /* Communication */
                app->active_submenu = SUBMENU_COMMUNICATION;
                app->submenu_selected_idx = 0;
                app->state = FSM_STATE_SUBMENU_LIST;
                break;
            case 4: /* Alarm & Threshold */
                app->active_submenu = SUBMENU_ALARM_THRESHOLD;
                app->submenu_selected_idx = 0;
                if (app->selected_channel_id == 0) {
                    app->selected_channel_id = 1;
                }
                if (app->channel_mgr != NULL) {
                    channel_manager_get_channel_config(app->channel_mgr, app->selected_channel_id, &app->staging_cfg);
                }
                app->state = FSM_STATE_SUBMENU_LIST;
                break;
            case 5: /* System & RTC */
                app->active_submenu = SUBMENU_SYSTEM_RTC;
                app->submenu_selected_idx = 0;
                app->state = FSM_STATE_SUBMENU_LIST;
                break;
            case 6: /* Diagnostics / I/O */
                app->prev_state = FSM_STATE_MAIN_MENU;
                app->state = FSM_STATE_DIAGNOSTICS_LIVE;
                app->diagnostic_timeout_tick = app->state_timer + 15000;
                app->diagnostic_highlight = 0;
                break;
            default:
                break;
            }
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_SUBMENU_LIST:
    {
        uint8_t total_items = 1;
        if (app->active_submenu == SUBMENU_CHANNEL_LIST) total_items = CH_LIST_COUNT;
        else if (app->active_submenu == SUBMENU_CHANNEL_PARAMS) total_items = CH_PARAMS_COUNT;
        else if (app->active_submenu == SUBMENU_CLOUD_UPLINK) total_items = CLOUD_UPLINK_COUNT;
        else if (app->active_submenu == SUBMENU_LOGGING_STORAGE) total_items = LOG_STORAGE_COUNT;
        else if (app->active_submenu == SUBMENU_COMMUNICATION) total_items = COMM_COUNT;
        else if (app->active_submenu == SUBMENU_ALARM_THRESHOLD) total_items = ALARM_COUNT;
        else if (app->active_submenu == SUBMENU_SYSTEM_RTC) total_items = SYS_COUNT;

        if (key == KEYPAD_KEY_UP)
        {
            if (app->submenu_selected_idx > 0) app->submenu_selected_idx--;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_DOWN)
        {
            if (app->submenu_selected_idx < total_items - 1) app->submenu_selected_idx++;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_BACK)
        {
            if (app->active_submenu == SUBMENU_CHANNEL_PARAMS)
            {
                /* Quay lại danh sách kênh */
                app->active_submenu = SUBMENU_CHANNEL_LIST;
                app->submenu_selected_idx = app->selected_channel_id - 1;
            }
            else
            {
                /* Quay lại Menu chính */
                app->state = FSM_STATE_MAIN_MENU;
            }
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_ENTER)
        {
            if (app->active_submenu == SUBMENU_CHANNEL_LIST)
            {
                app->selected_channel_id = app->submenu_selected_idx + 1;
                if (app->channel_mgr != NULL) {
                    channel_manager_get_channel_config(app->channel_mgr, app->selected_channel_id, &app->staging_cfg);
                }
                app->active_submenu = SUBMENU_CHANNEL_PARAMS;
                app->submenu_selected_idx = 0;
                app->ui_dirty = true;
            }
            else if (app->active_submenu == SUBMENU_CHANNEL_PARAMS)
            {
                switch (app->submenu_selected_idx)
                {
                case 0: /* Enable */
                    app->edit_target = EDIT_TARGET_CH_ENABLED;
                    app->edit_enum_idx = app->staging_cfg.is_enabled;
                    app->state = FSM_STATE_EDIT_ENUM;
                    break;
                case 1: /* Mode */
                    app->edit_target = EDIT_TARGET_CH_MODE;
                    app->edit_enum_idx = app->staging_cfg.interface_mode;
                    app->state = FSM_STATE_EDIT_ENUM;
                    break;
                case 2: /* Metric */
                    app->edit_target = EDIT_TARGET_CH_METRIC;
                    app->edit_enum_idx = app->staging_cfg.metric_type;
                    app->state = FSM_STATE_EDIT_ENUM;
                    break;
                case 3: /* Unit */
                    app->edit_target = EDIT_TARGET_CH_UNIT;
                    app->edit_enum_idx = app->staging_cfg.unit_type;
                    app->state = FSM_STATE_EDIT_ENUM;
                    break;
                case 4: /* Scale A */
                    app->edit_target = EDIT_TARGET_CH_SCALE_A;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%.2f", (double)app->staging_cfg.calib.adc.scale_a);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                case 5: /* Offset B */
                    app->edit_target = EDIT_TARGET_CH_OFFSET_B;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%.2f", (double)app->staging_cfg.calib.adc.offset_b);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                case 6: /* Interval */
                    app->edit_target = EDIT_TARGET_CH_INTERVAL;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%u", app->staging_cfg.sample_interval_ms);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                default:
                    break;
                }
                app->ui_dirty = true;
            }
            else if (app->active_submenu == SUBMENU_LOGGING_STORAGE)
            {
                if (app->submenu_selected_idx == 0) {
                    app->edit_target = EDIT_TARGET_LOG_ENABLE;
                    app->edit_enum_idx = app->logging_enabled ? 1 : 0;
                    app->state = FSM_STATE_EDIT_ENUM;
                } else {
                    app->edit_target = EDIT_TARGET_LOG_INTERVAL;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%u", app->logging_interval_ms);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                }
                app->ui_dirty = true;
            }
            else if (app->active_submenu == SUBMENU_CLOUD_UPLINK)
            {
                switch (app->submenu_selected_idx)
                {
                case 0: /* Protocol */
                    app->edit_target = EDIT_TARGET_CLOUD_PROTO;
                    app->edit_enum_idx = app->staging_cloud_cfg.protocol;
                    app->state = FSM_STATE_EDIT_ENUM;
                    break;
                case 1: /* Broker Host/IP */
                    app->edit_target = EDIT_TARGET_CLOUD_HOST;
                    strncpy(app->input_buffer, app->staging_cloud_cfg.broker_host, sizeof(app->input_buffer) - 1);
                    app->input_buffer[sizeof(app->input_buffer) - 1] = '\0';
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_TEXT_LOWER);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                case 2: /* Port */
                    app->edit_target = EDIT_TARGET_CLOUD_PORT;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%u", app->staging_cloud_cfg.broker_port);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                case 3: /* Uplink Interval */
                    app->edit_target = EDIT_TARGET_CLOUD_INTERVAL;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%u", app->staging_cloud_cfg.uplink_interval_s);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                default:
                    break;
                }
                app->ui_dirty = true;
            }
            else if (app->active_submenu == SUBMENU_ALARM_THRESHOLD)
            {
                switch (app->submenu_selected_idx)
                {
                case 0: /* Chọn kênh cài đặt */
                    app->edit_target = EDIT_TARGET_ALARM_CHANNEL;
                    app->edit_enum_idx = (app->selected_channel_id > 0) ? (app->selected_channel_id - 1) : 0;
                    app->state = FSM_STATE_EDIT_ENUM;
                    break;
                case 1: /* Alarm High */
                    app->edit_target = EDIT_TARGET_ALARM_HIGH;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%.2f", (double)app->staging_cfg.alarm_high);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                case 2: /* Alarm Low */
                    app->edit_target = EDIT_TARGET_ALARM_LOW;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%.2f", (double)app->staging_cfg.alarm_low);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                case 3: /* Hysteresis */
                    app->edit_target = EDIT_TARGET_ALARM_HYST;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%.2f", (double)app->staging_cfg.alarm_hysteresis);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                case 4: /* Debounce Time (s) */
                    app->edit_target = EDIT_TARGET_ALARM_DEBOUNCE;
                    snprintf(app->input_buffer, sizeof(app->input_buffer), "%u", app->alarm_debounce_s);
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    break;
                case 5: /* Loop break detect */
                    app->edit_target = EDIT_TARGET_ALARM_LOOP_BREAK;
                    app->edit_enum_idx = 1;
                    app->state = FSM_STATE_EDIT_ENUM;
                    break;
                default:
                    break;
                }
                app->ui_dirty = true;
            }
            else if (app->active_submenu == SUBMENU_COMMUNICATION)
            {
                if (app->submenu_selected_idx == 0) {
                    app->edit_target = EDIT_TARGET_RS485_BAUD;
                    app->edit_enum_idx = 0; /* Default 9600 */
                    app->state = FSM_STATE_EDIT_ENUM;
                } else if (app->submenu_selected_idx == 1) {
                    app->edit_target = EDIT_TARGET_ESP32_BAUD;
                    app->edit_enum_idx = 1; /* Default 115200 */
                    app->state = FSM_STATE_EDIT_ENUM;
                }
                app->ui_dirty = true;
            }
            else if (app->active_submenu == SUBMENU_SYSTEM_RTC)
            {
                if (app->submenu_selected_idx == 0) {
                    /* Đổi mã PIN hệ thống */
                    app->edit_target = EDIT_TARGET_SYS_PIN;
                    memset(app->input_buffer, 0, sizeof(app->input_buffer));
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NUMERIC);
                    app->state = FSM_STATE_EDIT_NUMERIC;
                    app->ui_dirty = true;
                }
                else if (app->submenu_selected_idx == 1) {
                    /* Cài đặt thời gian tắt đèn nền (Screensaver Timeout) */
                    app->edit_target = EDIT_TARGET_SYS_SCREENSAVER;
                    app->edit_enum_idx = (app->screensaver_timeout_s == 60) ? 0 : (app->screensaver_timeout_s == 300) ? 1 : (app->screensaver_timeout_s == 600) ? 2 : 3;
                    app->state = FSM_STATE_EDIT_ENUM;
                    app->ui_dirty = true;
                }
                else if (app->submenu_selected_idx == 2) {
                    /* Reboot MCU: flush cấu hình dirty trên RAM trước khi reset */
                    if (app->channel_mgr != NULL) {
                        channel_manager_set_save_lock(app->channel_mgr, false);
                        channel_manager_flush_nvs(app->channel_mgr);
                    }
                    k_msleep(50);
                    sys_reboot(SYS_REBOOT_COLD);
                }
            }
        }
        break;
    }

    case FSM_STATE_EDIT_ENUM:
    {
        const param_desc_t *desc = find_param_desc(app->edit_target);
        uint8_t total_opts = (desc != NULL && desc->option_count > 0) ? desc->option_count : 1;

        if (key == KEYPAD_KEY_UP)
        {
            app->edit_enum_idx = (app->edit_enum_idx > 0) ? (app->edit_enum_idx - 1) : (total_opts - 1);
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_DOWN)
        {
            app->edit_enum_idx = (app->edit_enum_idx + 1) % total_opts;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_BACK)
        {
            app->state = FSM_STATE_SUBMENU_LIST;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_ENTER)
        {
            if (desc != NULL) {
                if (desc->commit_fn != NULL) {
                    desc->commit_fn(app, 0.0);
                }
                if (desc->sync_channel_mgr && app->channel_mgr != NULL) {
                    channel_manager_configure(app->channel_mgr, &app->staging_cfg, NULL, NULL);
                }
                if (desc->sets_dirty) {
                    app->config_dirty = true;
                }
            }
            app->state = FSM_STATE_SUBMENU_LIST;
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_EDIT_NUMERIC:
    {
        if (key == KEYPAD_KEY_BACK)
        {
            keypad_multitap_abort(&app->keypad);
            keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NAV);
            app->state = FSM_STATE_SUBMENU_LIST;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_ENTER)
        {
            keypad_multitap_force_commit(&app->keypad);

            if (app->edit_target == EDIT_TARGET_SYS_PIN)
            {
                if (strlen(app->input_buffer) >= 4 && strlen(app->input_buffer) <= 6)
                {
                    if (app->channel_mgr != NULL) {
                        if (channel_manager_set_pin(app->channel_mgr, app->input_buffer) == 0) {
                            app->config_dirty = true;
                        }
                    }
                    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NAV);
                    app->state = FSM_STATE_SUBMENU_LIST;
                    app->ui_dirty = true;
                }
                else
                {
                    memset(app->input_buffer, 0, sizeof(app->input_buffer));
                    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                    app->ui_dirty = true;
                }
                break;
            }

            if (app->edit_target == EDIT_TARGET_CLOUD_HOST)
            {
                strncpy(app->staging_cloud_cfg.broker_host, app->input_buffer, sizeof(app->staging_cloud_cfg.broker_host) - 1);
                app->staging_cloud_cfg.broker_host[sizeof(app->staging_cloud_cfg.broker_host) - 1] = '\0';
            }
            else
            {
                double val = strtod(app->input_buffer, NULL);
                const param_desc_t *desc = find_param_desc(app->edit_target);
                if (desc != NULL) {
                    if (desc->commit_fn != NULL) {
                        desc->commit_fn(app, val);
                    }
                    if (desc->sync_channel_mgr && app->channel_mgr != NULL) {
                        channel_manager_configure(app->channel_mgr, &app->staging_cfg, NULL, NULL);
                    }
                }
            }

            app->config_dirty = true;
            keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NAV);
            app->state = FSM_STATE_SUBMENU_LIST;
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_SAVE_CONFIRM:
    {
        if (key == KEYPAD_KEY_ENTER)
        {
            /* Chốt toàn bộ thay đổi vào RAM, mở khóa save_lock để bộ đếm hoãn ghi Flash 100s tự kích hoạt */
            bool cloud_changed = false;
            if (app->channel_mgr != NULL) {
                cloud_config_t prev_cloud;
                memset(&prev_cloud, 0, sizeof(prev_cloud));
                channel_manager_get_cloud_config(app->channel_mgr, &prev_cloud);

                channel_manager_set_cloud_config(app->channel_mgr, &app->staging_cloud_cfg);
                channel_manager_get_cloud_config(app->channel_mgr, &app->staging_cloud_cfg);
                cloud_changed = (memcmp(&prev_cloud, &app->staging_cloud_cfg, sizeof(cloud_config_t)) != 0);

                channel_manager_set_alarm_debounce(app->channel_mgr, app->alarm_debounce_s);
                channel_manager_set_screensaver_timeout(app->channel_mgr, app->screensaver_timeout_s);
                channel_manager_set_logging_config(app->channel_mgr, app->logging_enabled, app->logging_interval_ms);
                channel_manager_set_save_lock(app->channel_mgr, false);
            }

            /* Đồng bộ cấu hình Cloud sang ESP32 Gateway qua UART nếu có thay đổi */
            if (cloud_changed) {
                comm_payload_cloud_config_t cloud_packet;
                memset(&cloud_packet, 0, sizeof(cloud_packet));
                cloud_packet.config = app->staging_cloud_cfg;
                app_send_uart_response(app, COMM_CMD_SET_CLOUD_CONFIG, 0, &cloud_packet, sizeof(cloud_packet));
            }

            app->config_dirty = false;
            app->state = FSM_STATE_HOME_DASHBOARD;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_BACK)
        {
            /* Hủy thay đổi: Khôi phục toàn bộ trạng thái RAM từ Flash */
            if (app->channel_mgr != NULL) {
                channel_manager_restore_from_flash(app->channel_mgr);
                channel_manager_set_save_lock(app->channel_mgr, false);
                channel_manager_get_cloud_config(app->channel_mgr, &app->staging_cloud_cfg);
                channel_manager_get_alarm_debounce(app->channel_mgr, &app->alarm_debounce_s);
                channel_manager_get_screensaver_timeout(app->channel_mgr, &app->screensaver_timeout_s);
                channel_manager_get_logging_config(app->channel_mgr, &app->logging_enabled, &app->logging_interval_ms);
            }
            app->config_dirty = false;
            app->state = FSM_STATE_HOME_DASHBOARD;
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_DIAGNOSTICS_LIVE:
    {
        if (key == KEYPAD_KEY_UP || key == KEYPAD_KEY_1)
        {
            uint16_t codes[8];
            uint8_t count = fault_manager_get_list(app->fault_mgr, codes, 8);
            if (count > 0)
            {
                app->diagnostic_highlight = (app->diagnostic_highlight + 1) % count;
                app->ui_dirty = true;
            }
        }
        else if (key == KEYPAD_KEY_BACK)
        {
            app->state = app->prev_state;
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_ALARM_POPUP:
    {
        if (key == KEYPAD_KEY_ENTER || key == KEYPAD_KEY_BACK)
        {
            uint16_t active_codes[8];
            uint8_t count = fault_manager_get_list(app->fault_mgr, active_codes, 8);
            app->last_active_critical_fault = (count > 0) ? active_codes[0] : FAULT_NONE;
            app->alarm_acknowledged = true;
            app->alarm_ack_timestamp_ms = k_uptime_get_32();
            app->state = FSM_STATE_HOME_DASHBOARD;
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_AI_PROPOSAL:
    {
        if (key == KEYPAD_KEY_ENTER)
        {
            int ret = 0;
            if (app->channel_mgr != NULL) {
                /* Ghi vào RAM và kích hoạt bộ đếm hoãn ghi Flash 100s (không cưỡng bức flush ngay) */
                ret = channel_manager_configure(app->channel_mgr, &app->ai_proposal_cfg, NULL, NULL);
            }
            comm_payload_proposal_resp_t resp = {
                .channel_id = app->ai_proposal_cfg.channel_id,
                .accepted = (ret == 0) ? 1 : 0,
                .status_code = (ret == 0) ? COMM_ERR_OK : COMM_ERR_HARDWARE_FAILURE
            };
            app_send_uart_response(app, COMM_CMD_RESP_CONFIG_PROPOSAL, app->ai_proposal_seq, &resp, sizeof(resp));
            app->ai_proposal_pending = false;
            app->state = (app->pre_popup_state != FSM_STATE_AI_PROPOSAL) ? app->pre_popup_state : FSM_STATE_HOME_DASHBOARD;
            app->ui_dirty = true;
        }
        else if (key == KEYPAD_KEY_BACK)
        {
            comm_payload_proposal_resp_t resp = {
                .channel_id = app->ai_proposal_cfg.channel_id,
                .accepted = 0,
                .status_code = COMM_ERR_REJECTED
            };
            app_send_uart_response(app, COMM_CMD_RESP_CONFIG_PROPOSAL, app->ai_proposal_seq, &resp, sizeof(resp));
            app->ai_proposal_pending = false;
            app->state = (app->pre_popup_state != FSM_STATE_AI_PROPOSAL) ? app->pre_popup_state : FSM_STATE_HOME_DASHBOARD;
            app->ui_dirty = true;
        }
        break;
    }

    default:
        break;
    }
}

/* ========================================================================= */
/* CALLBACK XỬ LÝ SỰ KIỆN NÚT BẤM (74HC165)                                 */
/* ========================================================================= */

static void on_button_event_received(button_id_t btn_id, button_event_t evt, void *user_data)
{
    app_context_t *app = (app_context_t *)user_data;
    if (app == NULL)
        return;

    /* Điều phối qua bộ giải mã bàn phím 16 nút */
    keypad_multitap_handle_button_event(&app->keypad, btn_id, evt, app->state_timer);
}

/* ========================================================================= */
/* API CÔNG KHAI CỦA FSM                                                     */
/* ========================================================================= */

void app_init(app_context_t *app, const app_dependencies_t *deps)
{
    if (app == NULL || deps == NULL) return;

    memset(app, 0, sizeof(app_context_t));

    app->state = FSM_STATE_INIT;
    app->prev_state = FSM_STATE_HOME_DASHBOARD;
    app->fault_mgr = deps->fault_mgr;
    app->diagnostic_highlight = -1;
    app->ai_connected = false;

    /* Cấu hình Channel Manager & Logging state */
    app->channel_mgr = deps->channel_mgr;
    app->logging_enabled = false;
    app->logging_interval_ms = 1000;
    app->logged_records_count = 0;
    app->last_ui_update_tick = 0;
    app->dashboard_page = 0;
    app->ui_dirty = true;
    app->last_user_activity_tick = 0;

    /* Nạp cấu hình Cloud, Alarm Debounce, Screensaver, Logging từ Channel Manager */
    if (app->channel_mgr != NULL) {
        channel_manager_get_cloud_config(app->channel_mgr, &app->staging_cloud_cfg);
        channel_manager_get_alarm_debounce(app->channel_mgr, &app->alarm_debounce_s);
        channel_manager_get_screensaver_timeout(app->channel_mgr, &app->screensaver_timeout_s);
        channel_manager_get_logging_config(app->channel_mgr, &app->logging_enabled, &app->logging_interval_ms);
    } else {
        memset(&app->staging_cloud_cfg, 0, sizeof(app->staging_cloud_cfg));
        app->staging_cloud_cfg.protocol = CLOUD_PROTO_MQTT;
        strncpy(app->staging_cloud_cfg.broker_host, "broker.emqx.io", sizeof(app->staging_cloud_cfg.broker_host) - 1);
        app->staging_cloud_cfg.broker_port = 1883;
        app->staging_cloud_cfg.uplink_interval_s = 10;
        app->alarm_debounce_s = 3;
        app->screensaver_timeout_s = 300;
    }

    /* Khởi tạo Button Manager trực tiếp với driver 74HC165 */
    button_manager_init(&app->button_mgr,
                        &s_button_ops,
                        deps->button_count,
                        on_button_event_received,
                        app);

    /* Khởi tạo Bàn phím đa năng (Keypad Multitap) */
    keypad_multitap_init(&app->keypad, app);
    keypad_multitap_set_callbacks(&app->keypad,
                                  on_keypad_commit_handler,
                                  on_keypad_preview_handler,
                                  on_keypad_backspace_handler,
                                  on_keypad_nav_handler);
    keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
    keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NAV);


    
    /* 4. Khởi tạo ngoại vi UART với Zephyr k_msgq */
    bsp_uart_init();
    /* Khởi tạo UART Stream Parser */
    comm_parser_init(&app->uart_parser, on_uart_packet_received, app);

    /* Khởi tạo Màn hình LCD và hiển thị Boot Screen */
    app->auth_failed_attempts = 0;
    app->auth_lockout_until_tick = 0;
    app->alarm_acknowledged = false;
    app->alarm_ack_timestamp_ms = 0;
    app->alarm_snooze_duration_ms = 60000;
    app->last_active_critical_fault = FAULT_NONE;
    lcd_init();
    bsp_lcd_show_boot_screen("DATALOGGER BKIT", "v1.0.0");
}

void app_run_step(app_context_t *app, uint32_t current_tick_ms)
{
    if (app == NULL) return;

    app->state_timer = current_tick_ms;

    /* 1. Xử lý các byte nhận từ UART trong Thread Context */
    uint8_t rx_byte;
    while (bsp_uart_get_byte(&rx_byte))
    {
        app_on_uart_byte_received(app, rx_byte);
    }

    /* 2. Cập nhật quét chống rung nút bấm (20ms định kỳ) và bộ đếm gõ phím */
    button_manager_tick(&app->button_mgr, current_tick_ms);
    keypad_multitap_tick(&app->keypad, current_tick_ms);

    /* 3. BẢO VỆ TOÀN CỤC (GLOBAL GUARDS) */
    if (app->state != FSM_STATE_INIT)
    {
        /* Inactivity Timeout (60s) trong chế độ Menu/Edit -> Tự động out về HOME và rollback Flash */
        if (app->state >= FSM_STATE_AUTH_LOGIN && app->state <= FSM_STATE_SAVE_CONFIRM)
        {
            if (current_tick_ms - app->last_user_activity_tick >= 60000)
            {
                keypad_multitap_abort(&app->keypad);
                keypad_multitap_set_mode(&app->keypad, KEYPAD_MODE_NAV);
                if (app->config_dirty && app->channel_mgr != NULL) {
                    channel_manager_restore_from_flash(app->channel_mgr);
                    channel_manager_get_cloud_config(app->channel_mgr, &app->staging_cloud_cfg);
                    channel_manager_get_alarm_debounce(app->channel_mgr, &app->alarm_debounce_s);
                    channel_manager_get_screensaver_timeout(app->channel_mgr, &app->screensaver_timeout_s);
                    channel_manager_get_logging_config(app->channel_mgr, &app->logging_enabled, &app->logging_interval_ms);
                }
                if (app->channel_mgr != NULL) {
                    channel_manager_set_save_lock(app->channel_mgr, false);
                }
                app->config_dirty = false;
                app->state = FSM_STATE_HOME_DASHBOARD;
                app->ui_dirty = true;
            }
        }

        if (app->state == FSM_STATE_AI_PROPOSAL)
        {
            if (current_tick_ms - app->last_user_activity_tick >= 60000)
            {
                comm_payload_proposal_resp_t resp = {
                    .channel_id = app->ai_proposal_cfg.channel_id,
                    .accepted = 0,
                    .status_code = COMM_ERR_TIMEOUT
                };
                app_send_uart_response(app, COMM_CMD_RESP_CONFIG_PROPOSAL, app->ai_proposal_seq, &resp, sizeof(resp));
                app->ai_proposal_pending = false;
                app->state = FSM_STATE_HOME_DASHBOARD;
                app->ui_dirty = true;
            }
        }

        /* Screensaver Timer (Theo screensaver_timeout_s, nếu = 0 nghĩa là LUON SANG) */
        if (app->state != FSM_STATE_SCREENSAVER_SLEEP && app->screensaver_timeout_s > 0)
        {
            uint32_t timeout_ms = (uint32_t)app->screensaver_timeout_s * 1000U;
            if (current_tick_ms - app->last_user_activity_tick >= timeout_ms)
            {
                app->pre_screensaver_state = app->state;
                app->state = FSM_STATE_SCREENSAVER_SLEEP;
                bsp_lcd_fsmc_set_backlight(false);
            }
        }
    }

    /* 4. Thực thi State Machine chính */
    switch (app->state)
    {
    case FSM_STATE_INIT:
    {
        if (current_tick_ms >= BOOT_SCREEN_DURATION_MS)
        {
            app->state = FSM_STATE_HOME_DASHBOARD;
            app->last_ui_update_tick = current_tick_ms;
            app->last_user_activity_tick = current_tick_ms;
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_AUTH_LOGIN:
    {
        if (app->auth_lockout_until_tick > 0)
        {
            if (current_tick_ms < app->auth_lockout_until_tick)
            {
                if (current_tick_ms - app->last_ui_update_tick >= 1000)
                {
                    app->last_ui_update_tick = current_tick_ms;
                    app->ui_dirty = true;
                }
            }
            else
            {
                app->auth_lockout_until_tick = 0;
                app->auth_failed_attempts = 0;
                memset(app->input_buffer, 0, sizeof(app->input_buffer));
                keypad_multitap_bind_buffer(&app->keypad, app->input_buffer, sizeof(app->input_buffer));
                app->ui_dirty = true;
            }
        }
        break;
    }

    case FSM_STATE_HOME_DASHBOARD:
    {
        /* Chu kỳ cập nhật dữ liệu cảm biến định kỳ */
        if (current_tick_ms - app->last_ui_update_tick >= app->logging_interval_ms)
        {
            app->last_ui_update_tick = current_tick_ms;
            if (app->logging_enabled) {
                app->logged_records_count++;
            }
            if (app->channel_mgr != NULL) {
                channel_manager_check_health(app->channel_mgr);
            }

            /* Kiểm tra lỗi nguy cấp - Logic Edge-triggered & Snooze (Task 2.3.7) */
            fault_severity_t max_sev = fault_manager_get_max_severity(app->fault_mgr);
            if (max_sev >= FAULT_SEV_CRITICAL) {
                uint16_t active_codes[8];
                uint8_t count = fault_manager_get_list(app->fault_mgr, active_codes, 8);
                uint16_t current_fault = (count > 0) ? active_codes[0] : FAULT_NONE;

                bool is_new_fault = (current_fault != app->last_active_critical_fault);
                bool snooze_expired = (app->alarm_acknowledged &&
                                       (current_tick_ms - app->alarm_ack_timestamp_ms >= app->alarm_snooze_duration_ms));

                if (!app->alarm_acknowledged || is_new_fault || snooze_expired) {
                    app->state = FSM_STATE_ALARM_POPUP;
                    app->last_screen_toggle_tick = current_tick_ms;
                    app->error_toggle_phase = true;
                }
            } else {
                /* Lỗi đã giải trừ hoàn toàn (Auto-clear) */
                app->alarm_acknowledged = false;
                app->last_active_critical_fault = FAULT_NONE;
            }
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_ALARM_POPUP:
    {
        if (current_tick_ms - app->last_ui_update_tick >= app->logging_interval_ms) {
            app->last_ui_update_tick = current_tick_ms;
            if (app->channel_mgr != NULL) {
                channel_manager_check_health(app->channel_mgr);
            }
        }
        fault_severity_t max_sev = fault_manager_get_max_severity(app->fault_mgr);
        if (max_sev < FAULT_SEV_CRITICAL) {
            app->alarm_acknowledged = false;
            app->last_active_critical_fault = FAULT_NONE;
            app->state = FSM_STATE_HOME_DASHBOARD;
            app->ui_dirty = true;
            break;
        }
        if (current_tick_ms - app->last_screen_toggle_tick >= ERROR_TOGGLE_INTERVAL_MS) {
            app->last_screen_toggle_tick = current_tick_ms;
            app->error_toggle_phase = !app->error_toggle_phase;
            app->ui_dirty = true;
        }
        break;
    }

    case FSM_STATE_DIAGNOSTICS_LIVE:
    {
        if (current_tick_ms - app->last_ui_update_tick >= app->logging_interval_ms) {
            app->last_ui_update_tick = current_tick_ms;
            if (app->channel_mgr != NULL) {
                channel_manager_check_health(app->channel_mgr);
            }
            app->ui_dirty = true;
        }
        if (current_tick_ms >= app->diagnostic_timeout_tick) {
            fault_severity_t sev = fault_manager_get_max_severity(app->fault_mgr);
            app->state = (sev >= FAULT_SEV_CRITICAL) ? FSM_STATE_ALARM_POPUP : FSM_STATE_HOME_DASHBOARD;
            app->ui_dirty = true;
        }
        break;
    }

    default:
        break;
    }

    /* 5. VẼ LẠI MÀN HÌNH NẾU CỜ BẨN ĐƯỢC BẬT (DIRTY FLAG RENDERING) */
    if (app->ui_dirty && app->state != FSM_STATE_SCREENSAVER_SLEEP && app->state != FSM_STATE_INIT)
    {
        render_current_screen(app);
        app->ui_dirty = false;
    }
}

void app_on_uart_byte_received(app_context_t *app, uint8_t byte)
{
    if (app == NULL) return;
    bsp_lcd_on_uart_byte_received(byte);
    comm_parser_feed_byte(&app->uart_parser, byte);
}

const char *app_fsm_state_to_str(fsm_state_t state)
{
    switch (state)
    {
    case FSM_STATE_INIT:             return "INIT";
    case FSM_STATE_HOME_DASHBOARD:   return "DASHBOARD";
    case FSM_STATE_AUTH_LOGIN:       return "AUTH_LOGIN";
    case FSM_STATE_MAIN_MENU:        return "MAIN_MENU";
    case FSM_STATE_SUBMENU_LIST:     return "SUBMENU";
    case FSM_STATE_EDIT_ENUM:        return "EDIT_ENUM";
    case FSM_STATE_EDIT_NUMERIC:     return "EDIT_NUM";
    case FSM_STATE_SAVE_CONFIRM:     return "SAVE_CONFIRM";
    case FSM_STATE_ALARM_POPUP:      return "ALARM_POPUP";
    case FSM_STATE_AI_PROPOSAL:      return "AI_PROPOSAL";
    case FSM_STATE_DIAGNOSTICS_LIVE: return "DIAGNOSTIC";
    case FSM_STATE_SCREENSAVER_SLEEP:return "SLEEP";
    default:                         return "UNKNOWN";
    }
}
