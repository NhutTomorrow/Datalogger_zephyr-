/**
 * @file channel_manager.c
 * @brief Hiện thực Channel Manager Core (Hợp nhất từ sensor_manager).
 */

#include "channel_manager.h"
#include "channel_hw_caps.h"
#include "driver_registry.h"

#include <string.h>
#include <stdio.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/time_units.h>

LOG_MODULE_REGISTER(channel_mgr, LOG_LEVEL_INF);

#define STORAGE_PARTITION           storage_partition
#define STORAGE_PARTITION_ID        FIXED_PARTITION_ID(STORAGE_PARTITION)
#define DEFERRED_SAVE_DELAY_SEC     100

#pragma pack(push, 1)
/**
 * @brief Bản ghi lưu trữ toàn bộ cấu hình 18 kênh, mã PIN, Cloud Uplink và cài đặt trạm (1 Slot trong Flash).
 */
typedef struct {
    config_table_header_t header;                            /**< 12 bytes */
    ChannelConfig_t        channels[CHANNEL_MAX_COUNT];       /**< 18 * 32 = 576 bytes */
    char                   system_pin[8];                     /**< 8 bytes mã PIN ("1234\0") */
    cloud_config_t         cloud_cfg;                         /**< 40 bytes cấu hình Cloud & Uplink */
    uint16_t               alarm_debounce_s;                  /**< 2 bytes thời gian chống dội cảnh báo */
    uint16_t               screensaver_timeout_s;             /**< 2 bytes thời gian tắt đèn nền LCD */
    uint8_t                logging_enabled;                   /**< 1 byte bật/tắt ghi log */
    uint8_t                reserved_log;                      /**< 1 byte đệm */
    uint16_t               logging_interval_ms;               /**< 2 bytes chu kỳ ghi log / UI (ms) */
    uint8_t                reserved_pad[4];                   /**< 4 bytes đệm căn gióng 8-byte */
    /* Tổng: 12 + 576 + 8 + 40 + 2 + 2 + 1 + 1 + 2 + 4 = 648 bytes (chia hết cho 8) */
} flash_config_record_t;
#pragma pack(pop)

#define FLASH_SLOT_SIZE            1024

BUILD_ASSERT(sizeof(flash_config_record_t) <= FLASH_SLOT_SIZE &&
             (sizeof(flash_config_record_t) % 8U) == 0U,
             "flash_config_record_t phai <= 1024B va chia het cho 8");

#if defined(CONFIG_APP_TEST_INSTRUMENTATION)
typedef struct {
    uint32_t prev_cyc;
    bool     has_prev;
    uint32_t win_count;
    uint32_t total_samples;
    uint32_t min_dt_us;
    uint32_t max_dt_us;
    uint64_t sum_dt_us;
    uint32_t max_abs_err_us;
    uint16_t tracked_interval_ms;
} sample_jitter_stat_t;

static sample_jitter_stat_t s_jitter_stats[CHANNEL_MAX_COUNT];

static void jitter_stat_reset(uint8_t idx)
{
    if (idx < CHANNEL_MAX_COUNT) {
        memset(&s_jitter_stats[idx], 0, sizeof(sample_jitter_stat_t));
        s_jitter_stats[idx].min_dt_us = UINT32_MAX;
    }
}
#endif

/* Forward declarations */
static void channel_sample_work_handler(struct k_work *work);
static void channel_deferred_save_handler(struct k_work *work);

/* ========================================================================= */
/* HÀM TRỢ GIÚP NỘI BỘ                                                       */
/* ========================================================================= */

/**
 * @brief Tính toán mã kiểm tra toàn vẹn CRC32 (chuẩn Ethernet / IEEE 802.3).
 * @param data Con trỏ đến mảng byte dữ liệu cần tính toán
 * @param length Số lượng byte dữ liệu
 * @return Giá trị checksum 32-bit CRC32
 */
static uint32_t calc_crc32_update(uint32_t crc, const uint8_t *data, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (uint8_t j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xEDB88320;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}


/**
 * @brief Chuẩn hóa cloud_config_t (xóa sạch byte rác sau '\0' và vùng reserved) để memcmp & CRC32 tất định.
 */
static void normalize_cloud_config(const cloud_config_t *in_cfg, cloud_config_t *out_cfg)
{
    memset(out_cfg, 0, sizeof(*out_cfg));
    out_cfg->protocol = in_cfg->protocol;
    strncpy(out_cfg->broker_host, in_cfg->broker_host, sizeof(out_cfg->broker_host) - 1);
    out_cfg->broker_host[sizeof(out_cfg->broker_host) - 1] = '\0';
    out_cfg->broker_port = in_cfg->broker_port;
    out_cfg->uplink_interval_s = in_cfg->uplink_interval_s;
}

/**
 * @brief Tính CRC32 cho cấu hình 18 kênh, mã PIN, Cloud Config, Logging và cài đặt trạm từ record Flash.
 */
static uint32_t calc_record_crc32(const ChannelConfig_t *channels, size_t num_channels,
                                 const char *pin, size_t pin_len,
                                 const cloud_config_t *cloud_cfg,
                                 uint16_t alarm_debounce_s,
                                 uint16_t screensaver_timeout_s,
                                 uint8_t logging_enabled,
                                 uint16_t logging_interval_ms)
{
    uint32_t crc = calc_crc32_update(0xFFFFFFFF, (const uint8_t *)channels, num_channels * sizeof(ChannelConfig_t));
    crc = calc_crc32_update(crc, (const uint8_t *)pin, pin_len);
    crc = calc_crc32_update(crc, (const uint8_t *)cloud_cfg, sizeof(cloud_config_t));
    crc = calc_crc32_update(crc, (const uint8_t *)&alarm_debounce_s, sizeof(alarm_debounce_s));
    crc = calc_crc32_update(crc, (const uint8_t *)&screensaver_timeout_s, sizeof(screensaver_timeout_s));
    crc = calc_crc32_update(crc, &logging_enabled, sizeof(logging_enabled));
    crc = calc_crc32_update(crc, (const uint8_t *)&logging_interval_ms, sizeof(logging_interval_ms));
    return ~crc;
}

/**
 * @brief Tính CRC32 trực tiếp từ trạng thái RAM hiện tại (khớp tuyệt đối với calc_record_crc32 khi ghi Flash).
 * @note Bắt buộc gọi khi đang giữ mgr->config_lock.
 */
static uint32_t calc_mgr_ram_crc32_locked(const channel_manager_t *mgr)
{
    uint32_t crc = 0xFFFFFFFF;
    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        crc = calc_crc32_update(crc, (const uint8_t *)&mgr->channels[i].config, sizeof(ChannelConfig_t));
    }

    char pin_buf[sizeof(mgr->system_pin)];
    memset(pin_buf, 0, sizeof(pin_buf));
    strncpy(pin_buf, (mgr->system_pin[0] != '\0') ? mgr->system_pin : "1234", sizeof(pin_buf) - 1);

    uint8_t log_en = mgr->logging_enabled ? 1U : 0U;
    uint16_t log_int = mgr->logging_interval_ms;

    crc = calc_crc32_update(crc, (const uint8_t *)pin_buf, sizeof(pin_buf));
    crc = calc_crc32_update(crc, (const uint8_t *)&mgr->cloud_cfg, sizeof(cloud_config_t));
    crc = calc_crc32_update(crc, (const uint8_t *)&mgr->alarm_debounce_s, sizeof(mgr->alarm_debounce_s));
    crc = calc_crc32_update(crc, (const uint8_t *)&mgr->screensaver_timeout_s, sizeof(mgr->screensaver_timeout_s));
    crc = calc_crc32_update(crc, &log_en, sizeof(log_en));
    crc = calc_crc32_update(crc, (const uint8_t *)&log_int, sizeof(log_int));
    return ~crc;
}

/**
 * @brief Điểm kiểm soát duy nhất (Single Choke-Point) đánh dấu RAM dirty, đồng bộ version/CRC32
 *        và đặt lại bộ đếm hoãn ghi Flash 100s (trailing-edge debounce).
 * @note Bắt buộc gọi khi đang giữ mgr->config_lock.
 */
static void mark_config_dirty_locked(channel_manager_t *mgr)
{
    mgr->header.magic_number = CHANNEL_CONFIG_MAGIC;
    mgr->header.config_version++;
    mgr->header.crc32 = calc_mgr_ram_crc32_locked(mgr);
    mgr->is_dirty = true;

    if (!mgr->save_lock) {
        k_work_reschedule(&mgr->deferred_save_work, K_SECONDS(DEFERRED_SAVE_DELAY_SEC));
    }
}

/**
 * @brief Tính mã lỗi tổng hợp của một kênh (ưu tiên lỗi phần cứng/giao tiếp trước lỗi vượt ngưỡng).
 */
static inline uint16_t channel_effective_fault(const channel_runtime_t *ch)
{
    return (ch->hw_fault_code != FAULT_NONE) ? ch->hw_fault_code : ch->alarm_fault_code;
}

/**
 * @brief Đối soát tổng hợp một mã lỗi vừa giải trừ trên kênh với toàn bộ 18 kênh active.
 * @note Chỉ gọi fault_manager_clear() khi KHÔNG CÒN bất kỳ kênh ACTIVE nào khác giữ mã lỗi đó.
 *       Bắt buộc gọi khi đang giữ mgr->fault_lock.
 */
static void reconcile_dropped_fault_locked(channel_manager_t *mgr, uint16_t dropped_fault)
{
    if (mgr == NULL || mgr->fault_mgr == NULL || dropped_fault == FAULT_NONE) {
        return;
    }

    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        const channel_runtime_t *c = &mgr->channels[i];
        if (c->state == CHANNEL_STATE_ACTIVE &&
            (c->hw_fault_code == dropped_fault || c->alarm_fault_code == dropped_fault)) {
            return;
        }
    }

    if (fault_manager_clear(mgr->fault_mgr, dropped_fault)) {
        LOG_INF("Auto-clear ma loi 0x%04X (toan bo kenh lien quan da phuc hoi)", dropped_fault);
    }
}

/**
 * @brief Cập nhật trạng thái lỗi phần cứng/cảnh báo của một kênh và tự động set/clear fault_manager.
 * @note Thứ tự khóa nghiêm ngặt: luôn config_lock -> fault_lock (hàm này KHÔNG bao giờ khóa config_lock).
 */
static void channel_update_faults(channel_manager_t *mgr,
                                  channel_runtime_t *ch,
                                  bool update_hw,
                                  uint16_t new_hw_fault,
                                  bool update_alarm,
                                  uint16_t new_alarm_fault)
{
    if (mgr == NULL || ch == NULL) {
        return;
    }

    k_mutex_lock(&mgr->fault_lock, K_FOREVER);

    uint16_t prev_hw = ch->hw_fault_code;
    uint16_t prev_alarm = ch->alarm_fault_code;

    if (update_hw) {
        ch->hw_fault_code = new_hw_fault;
    }
    if (update_alarm) {
        ch->alarm_fault_code = new_alarm_fault;
    }

    ch->fault_code = channel_effective_fault(ch);

    if (mgr->fault_mgr != NULL) {
        /* 1. Kích hoạt mã lỗi mới trước (nếu có) */
        if (update_hw && ch->hw_fault_code != FAULT_NONE) {
            fault_manager_set(mgr->fault_mgr, ch->hw_fault_code);
        }
        if (update_alarm && ch->alarm_fault_code != FAULT_NONE) {
            fault_manager_set(mgr->fault_mgr, ch->alarm_fault_code);
        }

        /* 2. Đối soát giải trừ mã lỗi cũ nếu kênh vừa hết lỗi và không còn kênh nào khác giữ */
        if (update_hw && prev_hw != FAULT_NONE && prev_hw != ch->hw_fault_code) {
            reconcile_dropped_fault_locked(mgr, prev_hw);
        }
        if (update_alarm && prev_alarm != FAULT_NONE && prev_alarm != ch->alarm_fault_code) {
            reconcile_dropped_fault_locked(mgr, prev_alarm);
        }
    }

    k_mutex_unlock(&mgr->fault_lock);
}

/* ========================================================================= */
/* WORKQUEUE HANDLERS                                                        */
/* ========================================================================= */

/**
 * @brief Callback định thời của Zephyr System Workqueue để lấy mẫu định kỳ cho 1 kênh.
 * @note Hàm này chạy trong luồng System Workqueue. Nó gọi hàm driver đọc dữ liệu thô,
 *       áp dụng công thức hiệu chuẩn (Linear Calib), kiểm tra tính hợp lệ,
 *       cập nhật giá trị vào RAM và tự động lập lịch cho chu kỳ kế tiếp.
 * @param work Con trỏ struct k_work được truyền từ Zephyr Workqueue
 * @return Không có
 */
static void channel_sample_work_handler(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    channel_runtime_t *ch = CONTAINER_OF(dwork, channel_runtime_t, sample_work);
    channel_manager_t *mgr = ch->parent_mgr;

    if (ch->state != CHANNEL_STATE_ACTIVE || mgr == NULL) {
        return;
    }

#if defined(CONFIG_APP_TEST_INSTRUMENTATION)
    uint32_t entry_cyc = k_cycle_get_32();
#endif
    uint16_t prev_hw_fault = ch->hw_fault_code;
    uint16_t prev_alarm_fault = ch->alarm_fault_code;
    bool was_valid = ch->is_valid;

    float raw_val = 0.0f;
    bool ok = false;

    if (ch->driver_ops != NULL && ch->driver_ops->read != NULL) {
        ok = ch->driver_ops->read(ch->config.channel_id, &ch->config, &raw_val);
    }

#if defined(CONFIG_APP_TEST_INSTRUMENTATION)
    uint32_t exec_us = k_cyc_to_us_near32(k_cycle_get_32() - entry_cyc);
#endif

    if (ok) {
        /* Kiểm tra lại sức khỏe từ driver (tôn trọng recovery debounce chống fault flapping) */
        uint16_t hw_fault = FAULT_NONE;
        if (ch->driver_ops != NULL && ch->driver_ops->health_check != NULL) {
            if (ch->driver_ops->health_check(ch->config.channel_id, &hw_fault)) {
                hw_fault = FAULT_NONE;
            }
        }

        /* Áp dụng công thức hiệu chuẩn Linear nếu là nhánh ADC */
        if (ch->config.calib_type == CALIB_LINEAR) {
            ch->last_value = (raw_val * ch->config.calib.adc.scale_a) + ch->config.calib.adc.offset_b;
        } else {
            ch->last_value = raw_val;
        }

        ch->is_valid = (hw_fault == FAULT_NONE);

        if (!was_valid && ch->is_valid && prev_hw_fault != FAULT_NONE) {
            LOG_INF("CH_%02u phuc hoi du lieu hop le (prev_hw_fault=0x%04X, val=%.3f)",
                    ch->config.channel_id, prev_hw_fault, (double)ch->last_value);
        }

        /* Bộ lọc cảnh báo 2 lớp: Chống dội biên độ (Hysteresis) & Chống dội thời gian (Debounce) */
        float val = ch->last_value;
        float high = ch->config.alarm_high;
        float low = ch->config.alarm_low;
        float hyst = ch->config.alarm_hysteresis;
        if (hyst < 0.0f) hyst = 0.0f;

        bool in_alarm_zone = false;

        if (high > low) {
            if (!ch->alarm_active) {
                if (val >= high || (low != 0.0f && val <= low)) {
                    in_alarm_zone = true;
                }
            } else {
                /* Đang ở trạng thái báo động -> Chỉ giải trừ khi hạ dưới (High - Hysteresis) và trên (Low + Hysteresis) */
                if (val > (high - hyst) || (low != 0.0f && val < (low + hyst))) {
                    in_alarm_zone = true;
                }
            }
        }

        uint32_t now_ms = k_uptime_get_32();
        uint32_t debounce_ms = (uint32_t)mgr->alarm_debounce_s * 1000;
        if (debounce_ms == 0) debounce_ms = 500;

        uint16_t new_alarm_fault = prev_alarm_fault;

        if (in_alarm_zone) {
            if (ch->alarm_active) {
                /* Giữ nguyên mã lỗi vượt ngưỡng trong suốt dải Hysteresis */
                new_alarm_fault = FAULT_SENSOR_DATA_OUT_OF_BOUNDS;
            } else if (ch->alarm_violation_start_ms == 0) {
                ch->alarm_violation_start_ms = now_ms;
            } else if (now_ms - ch->alarm_violation_start_ms >= debounce_ms) {
                ch->alarm_active = true;
                new_alarm_fault = FAULT_SENSOR_DATA_OUT_OF_BOUNDS;
                if (prev_alarm_fault != new_alarm_fault) {
                    LOG_WRN("CH_%02u vuot nguong >= %us -> Kich hoat ma loi 0x%04X (val=%.2f)",
                            ch->config.channel_id, mgr->alarm_debounce_s, new_alarm_fault, (double)val);
                }
            }
        } else {
            if (ch->alarm_active) {
                LOG_INF("CH_%02u giai tru canh bao sau Hysteresis (val=%.2f)",
                        ch->config.channel_id, (double)val);
            }
            ch->alarm_violation_start_ms = 0;
            ch->alarm_active = false;
            new_alarm_fault = FAULT_NONE;
        }

        channel_update_faults(mgr, ch, true, hw_fault, true, new_alarm_fault);
    } else {
        ch->is_valid = false;
        ch->alarm_violation_start_ms = 0;
        ch->alarm_active = false;

        /* Nếu driver có health_check, lấy mã lỗi chi tiết */
        uint16_t hw_fault = FAULT_NONE;
        if (ch->driver_ops != NULL && ch->driver_ops->health_check != NULL) {
            if (ch->driver_ops->health_check(ch->config.channel_id, &hw_fault)) {
                hw_fault = FAULT_NONE;
            }
            if (hw_fault != FAULT_NONE && hw_fault != prev_hw_fault) {
                LOG_ERR("CH_%02u health_check FAIL -> Phat ma loi 0x%04X!",
                        ch->config.channel_id, hw_fault);
            }
        }

        channel_update_faults(mgr, ch, true, hw_fault, true, FAULT_NONE);
    }

    ch->last_sample_ms = k_uptime_get_32();

    /* Tái lập lịch cho chu kỳ tiếp theo (tối thiểu 50ms) */
    uint16_t interval = ch->config.sample_interval_ms;
    if (interval < 50) {
        interval = 1000;
    }

#if defined(CONFIG_APP_TEST_INSTRUMENTATION)
    if (ch->config.channel_id >= 1 && ch->config.channel_id <= CHANNEL_MAX_COUNT) {
        sample_jitter_stat_t *st = &s_jitter_stats[ch->config.channel_id - 1];
        if (st->tracked_interval_ms != interval) {
            jitter_stat_reset(ch->config.channel_id - 1);
            st->tracked_interval_ms = interval;
        }
        if (!st->has_prev) {
            st->prev_cyc = entry_cyc;
            st->has_prev = true;
        } else if (interval <= 20000) {
            uint32_t dt_us = k_cyc_to_us_near32(entry_cyc - st->prev_cyc);
            st->prev_cyc = entry_cyc;
            uint32_t target_us = (uint32_t)interval * 1000U;
            uint32_t abs_err = (dt_us >= target_us) ? (dt_us - target_us) : (target_us - dt_us);

            if (dt_us < st->min_dt_us) st->min_dt_us = dt_us;
            if (dt_us > st->max_dt_us) st->max_dt_us = dt_us;
            if (abs_err > st->max_abs_err_us) st->max_abs_err_us = abs_err;
            st->sum_dt_us += dt_us;
            st->win_count++;
            st->total_samples++;

            uint32_t report_win = (interval <= 100) ? 50U : ((interval <= 500) ? 20U : 5U);
            if (st->win_count >= report_win) {
                uint32_t avg_us = (uint32_t)(st->sum_dt_us / st->win_count);
                uint32_t p2p_us = (st->max_dt_us >= st->min_dt_us) ? (st->max_dt_us - st->min_dt_us) : 0U;
                LOG_INF("[JITTER] CH_%02u T=%ums N=%u(tot=%u) | avg=%uus min=%uus max=%uus p2p=%uus max_err=%uus exec=%uus | raw=%.4f val=%.3f ok=%d",
                        ch->config.channel_id, interval, st->win_count, st->total_samples,
                        avg_us, st->min_dt_us, st->max_dt_us, p2p_us, st->max_abs_err_us, exec_us,
                        (double)raw_val, (double)ch->last_value, ok ? 1 : 0);
                st->win_count = 0;
                st->sum_dt_us = 0;
                st->min_dt_us = UINT32_MAX;
                st->max_dt_us = 0;
                st->max_abs_err_us = 0;
            }
        }
    }
#endif

    k_work_reschedule(&ch->sample_work, K_MSEC(interval));
}

/**
 * @brief Callback hoãn ghi Flash khi hết 100 giây không còn thao tác cấu hình (Write-Back Debounce).
 * @note Hàm này gom toàn bộ các thay đổi cấu hình trong RAM, tính toán CRC32 toàn bảng,
 *       thực hiện 1 lần ghi Rolling Slot đồng loạt và xóa cờ is_dirty để bảo vệ tuổi thọ sector Flash.
 * @param work Con trỏ struct k_work của deferred_save_work
 * @return Không có
 */
/**
 * @brief Ghi lưu cấu hình xuống Flash theo cơ chế Append-Only Rolling Slot.
 * @note Không xóa sector mỗi lần ghi. Chỉ ghi tịnh tiến vào slot trống kế tiếp.
 */
static int channel_manager_save_internal(channel_manager_t *mgr)
{
    if (mgr == NULL || !mgr->flash_valid) {
        return -ENODEV;
    }

    const struct flash_area *fa;
    int rc = flash_area_open(STORAGE_PARTITION_ID, &fa);
    if (rc != 0) {
        LOG_ERR("Khong the mo flash_area storage_partition khi luu: %d", rc);
        return rc;
    }

    /* Kiểm tra nếu sector đã đầy (hết 128 slots) -> Xóa sector 1 lần duy nhất để quay vòng về slot 0 */
    if (mgr->current_slot_offset + sizeof(flash_config_record_t) > fa->fa_size) {
        LOG_INF("Flash Sector da su dung het slots (%u bytes). Xoa sector de quay vong...", mgr->current_slot_offset);
        rc = flash_area_erase(fa, 0, fa->fa_size);
        if (rc != 0) {
            LOG_ERR("Loi xoa Flash Sector: %d", rc);
            flash_area_close(fa);
            return rc;
        }
        mgr->current_slot_offset = 0;
    }

    /* Đóng gói toàn bộ cấu hình 18 kênh & cài đặt trạm */
    flash_config_record_t record;
    memset(&record, 0, sizeof(record));

    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        record.channels[i] = mgr->channels[i].config;
    }
    strncpy(record.system_pin, (mgr->system_pin[0] != '\0') ? mgr->system_pin : "1234", sizeof(record.system_pin) - 1);
    record.cloud_cfg = mgr->cloud_cfg;
    record.alarm_debounce_s = mgr->alarm_debounce_s;
    record.screensaver_timeout_s = mgr->screensaver_timeout_s;
    record.logging_enabled = mgr->logging_enabled ? 1U : 0U;
    record.logging_interval_ms = mgr->logging_interval_ms;

    mgr->header.magic_number = CHANNEL_CONFIG_MAGIC;
    mgr->header.crc32 = calc_record_crc32(record.channels, CHANNEL_MAX_COUNT, record.system_pin, sizeof(record.system_pin),
                                          &record.cloud_cfg, record.alarm_debounce_s, record.screensaver_timeout_s,
                                          record.logging_enabled, record.logging_interval_ms);
    record.header = mgr->header;

    /* Ghi tịnh tiến vào slot trống hiện tại mà KHÔNG CẦN XÓA SECTOR */
    rc = flash_area_write(fa, mgr->current_slot_offset, &record, sizeof(record));
    if (rc == 0) {
        mgr->is_dirty = false;
        uint32_t slot_idx = mgr->current_slot_offset / FLASH_SLOT_SIZE;
        LOG_INF("Luu cau hinh vao Flash Slot %u (offset 0x%05X) thanh cong! Magic: 0x%08X, Ver: %u, CRC: 0x%08X",
                slot_idx, mgr->current_slot_offset, mgr->header.magic_number, mgr->header.config_version, mgr->header.crc32);
        mgr->current_slot_offset += FLASH_SLOT_SIZE;
    } else {
        LOG_ERR("Loi ghi Flash tai offset 0x%05X: %d", mgr->current_slot_offset, rc);
    }

    flash_area_close(fa);
    return rc;
}

static void channel_deferred_save_handler(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    channel_manager_t *mgr = CONTAINER_OF(dwork, channel_manager_t, deferred_save_work);

    if (mgr == NULL) return;

    k_mutex_lock(&mgr->config_lock, K_FOREVER);

    if (mgr->save_lock || !mgr->is_dirty || !mgr->flash_valid) {
        k_mutex_unlock(&mgr->config_lock);
        return;
    }

    LOG_INF("Deferred Write Timer (%ds) expired -> Ghi dong bo mang cau hinh xuong Flash...",
            DEFERRED_SAVE_DELAY_SEC);
    channel_manager_save_internal(mgr);

    k_mutex_unlock(&mgr->config_lock);
}

void channel_manager_set_save_lock(channel_manager_t *mgr, bool lock)
{
    if (mgr == NULL) return;

    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    mgr->save_lock = lock;
    if (lock) {
        /* Hủy non-blocking trong mutex để tuyệt đối không gây AB-BA deadlock với deferred_save_handler */
        k_work_cancel_delayable(&mgr->deferred_save_work);
    } else if (mgr->is_dirty) {
        /* Re-arm bộ đếm 100s ngay khi mở khóa nếu RAM vẫn còn thay đổi chưa ghi Flash */
        k_work_reschedule(&mgr->deferred_save_work, K_SECONDS(DEFERRED_SAVE_DELAY_SEC));
    }
    k_mutex_unlock(&mgr->config_lock);

    if (lock) {
        /* Đợi gọn nếu worker ghi Flash vừa chạy dở trước khi đặt save_lock */
        struct k_work_sync sync;
        k_work_cancel_delayable_sync(&mgr->deferred_save_work, &sync);
    }
}

int channel_manager_restore_from_flash(channel_manager_t *mgr)
{
    if (mgr == NULL || !mgr->flash_valid) {
        return -EINVAL;
    }

    /* Hủy đồng bộ worker ghi hoãn TRƯỚC khi giữ config_lock để tránh deadlock */
    struct k_work_sync sync_save;
    k_work_cancel_delayable_sync(&mgr->deferred_save_work, &sync_save);

    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    k_work_cancel_delayable(&mgr->deferred_save_work);

    const struct flash_area *fa;
    int rc = flash_area_open(STORAGE_PARTITION_ID, &fa);
    if (rc != 0) {
        LOG_ERR("Khong mo duoc flash_area khi restore: %d", rc);
        k_mutex_unlock(&mgr->config_lock);
        return rc;
    }

    flash_config_record_t rec;
    uint32_t latest_slot_offset = UINT32_MAX;
    uint32_t highest_version = 0;
    bool found_valid = false;

    for (uint32_t offset = 0; offset + FLASH_SLOT_SIZE <= fa->fa_size; offset += FLASH_SLOT_SIZE) {
        int r_rc = flash_area_read(fa, offset, &rec, sizeof(rec));
        if (r_rc != 0 || rec.header.magic_number == 0xFFFFFFFF) {
            break;
        }

        if (rec.header.magic_number == CHANNEL_CONFIG_MAGIC) {
            uint32_t crc = calc_record_crc32(rec.channels, CHANNEL_MAX_COUNT, rec.system_pin, sizeof(rec.system_pin),
                                            &rec.cloud_cfg, rec.alarm_debounce_s, rec.screensaver_timeout_s,
                                            rec.logging_enabled, rec.logging_interval_ms);
            if (crc == rec.header.crc32) {
                if (!found_valid || rec.header.config_version >= highest_version) {
                    highest_version = rec.header.config_version;
                    latest_slot_offset = offset;
                    found_valid = true;
                }
            }
        }
    }

    if (found_valid && latest_slot_offset != UINT32_MAX) {
        flash_area_read(fa, latest_slot_offset, &rec, sizeof(rec));
        mgr->header = rec.header;

        for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
            channel_runtime_t *ch = &mgr->channels[i];
            if (memcmp(&ch->config, &rec.channels[i], sizeof(ChannelConfig_t)) != 0) {
                if (ch->state == CHANNEL_STATE_ACTIVE) {
                    struct k_work_sync sync;
                    k_work_cancel_delayable_sync(&ch->sample_work, &sync);
                }
                ch->alarm_violation_start_ms = 0;
                ch->alarm_active = false;
                ch->config = rec.channels[i];
                if (ch->config.is_enabled != 0) {
                    ch->driver_ops = driver_registry_get_ops(ch->config.channel_id, (channel_interface_mode_t)ch->config.interface_mode);
                    driver_registry_init_channel_hw(ch->config.channel_id, (channel_interface_mode_t)ch->config.interface_mode);
                    ch->state = CHANNEL_STATE_ACTIVE;
                    channel_update_faults(mgr, ch, true, FAULT_NONE, true, FAULT_NONE);
#if defined(CONFIG_APP_TEST_INSTRUMENTATION)
                    jitter_stat_reset(i);
#endif
                    uint16_t interval = ch->config.sample_interval_ms >= 50 ? ch->config.sample_interval_ms : 1000;
                    k_work_reschedule(&ch->sample_work, K_MSEC(interval));
                } else {
                    driver_registry_deinit_channel_hw(ch->config.channel_id);
                    ch->state = CHANNEL_STATE_UNCONFIGURED;
                    ch->is_valid = false;
                    channel_update_faults(mgr, ch, true, FAULT_NONE, true, FAULT_NONE);
                }
            }
        }

        memset(mgr->system_pin, 0, sizeof(mgr->system_pin));
        if (rec.system_pin[0] >= '0' && rec.system_pin[0] <= '9') {
            strncpy(mgr->system_pin, rec.system_pin, sizeof(mgr->system_pin) - 1);
        } else {
            strcpy(mgr->system_pin, "1234");
        }
        normalize_cloud_config(&rec.cloud_cfg, &mgr->cloud_cfg);
        mgr->alarm_debounce_s = (rec.alarm_debounce_s != 0xFFFF && rec.alarm_debounce_s > 0) ? rec.alarm_debounce_s : 3;
        mgr->screensaver_timeout_s = (rec.screensaver_timeout_s != 0xFFFF) ? rec.screensaver_timeout_s : 300;
        mgr->logging_enabled = (rec.logging_enabled != 0 && rec.logging_enabled != 0xFF);
        mgr->logging_interval_ms = (rec.logging_interval_ms != 0xFFFF && rec.logging_interval_ms >= 50)
                                       ? rec.logging_interval_ms
                                       : 1000;

        LOG_INF("Rollback RAM tu Flash Slot %u (offset 0x%05X) thanh cong! Magic: 0x%08X, Version: %u, CRC: 0x%08X",
                latest_slot_offset / FLASH_SLOT_SIZE, latest_slot_offset,
                mgr->header.magic_number, mgr->header.config_version, mgr->header.crc32);
    }

    mgr->is_dirty = false;
    k_work_cancel_delayable(&mgr->deferred_save_work);

    flash_area_close(fa);
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

/* ========================================================================= */
/* API QUẢN LÝ KÊNH ĐO                                                       */
/* ========================================================================= */

/**
 * @brief Khởi tạo đối tượng Channel Manager, mount phân vùng Zephyr NVS và khôi phục các kênh.
 * @param mgr Con trỏ đến đối tượng channel_manager_t cần khởi tạo
 * @param fault_mgr Con trỏ đến Fault Manager của toàn trạm để liên kết đẩy mã lỗi
 * @return 0 nếu thành công, mã lỗi âm (ví dụ -EINVAL) nếu tham số không hợp lệ
 */
int channel_manager_init(channel_manager_t *mgr, fault_manager_t *fault_mgr)
{
    if (mgr == NULL) return -EINVAL;

    memset(mgr, 0, sizeof(channel_manager_t));
    mgr->fault_mgr = fault_mgr;
    k_mutex_init(&mgr->config_lock);
    k_mutex_init(&mgr->fault_lock);

    /* Gán con trỏ ngược cho từng kênh */
    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        mgr->channels[i].parent_mgr = mgr;
        mgr->channels[i].config.channel_id = i + 1;
        mgr->channels[i].state = CHANNEL_STATE_UNCONFIGURED;
        snprintf(mgr->channels[i].name, sizeof(mgr->channels[i].name), "CH_%02u", i + 1);
        k_work_init_delayable(&mgr->channels[i].sample_work, channel_sample_work_handler);
    }

    k_work_init_delayable(&mgr->deferred_save_work, channel_deferred_save_handler);

    /* Mở phân vùng Flash và quét tìm bản ghi cấu hình mới nhất (Rolling Slot) */
    const struct flash_area *fa;
    int rc = flash_area_open(STORAGE_PARTITION_ID, &fa);
    if (rc == 0) {
        mgr->flash_valid = true;
        mgr->nvs_valid = true;
        LOG_INF("Mo Flash storage_partition thanh cong (size %u bytes, slot_size %u bytes)",
                (uint32_t)fa->fa_size, (uint32_t)FLASH_SLOT_SIZE);

        uint32_t first_empty_offset = UINT32_MAX;
        uint32_t latest_slot_offset = UINT32_MAX;
        uint32_t highest_version = 0;
        bool found_valid = false;
        flash_config_record_t rec;

        for (uint32_t offset = 0; offset + FLASH_SLOT_SIZE <= fa->fa_size; offset += FLASH_SLOT_SIZE) {
            config_table_header_t hdr;
            int r_rc = flash_area_read(fa, offset, &hdr, sizeof(hdr));
            if (r_rc != 0) {
                LOG_ERR("Loi doc Flash tai offset 0x%05X: %d", offset, r_rc);
                break;
            }

            /* Slot trống trên Flash NOR có giá trị 0xFFFFFFFF */
            if (hdr.magic_number == 0xFFFFFFFF) {
                first_empty_offset = offset;
                break;
            }

            if (hdr.magic_number == CHANNEL_CONFIG_MAGIC) {
                int rec_rc = flash_area_read(fa, offset, &rec, sizeof(rec));
                if (rec_rc == 0) {
                    uint32_t crc_1024 = calc_record_crc32(rec.channels, CHANNEL_MAX_COUNT, rec.system_pin, sizeof(rec.system_pin),
                                                           &rec.cloud_cfg, rec.alarm_debounce_s, rec.screensaver_timeout_s,
                                                           rec.logging_enabled, rec.logging_interval_ms);
                    if (crc_1024 == rec.header.crc32) {
                        if (!found_valid || rec.header.config_version >= highest_version) {
                            highest_version = rec.header.config_version;
                            latest_slot_offset = offset;
                            found_valid = true;
                        }
                    } else {
                        LOG_WRN("Slot tai 0x%05X hong CRC (0x%08X != 0x%08X), bo qua",
                                offset, rec.header.crc32, crc_1024);
                    }
                }
            }
        }

        if (first_empty_offset != UINT32_MAX) {
            mgr->current_slot_offset = first_empty_offset;
        } else {
            mgr->current_slot_offset = fa->fa_size;
        }

        if (found_valid) {
            /* Nạp cấu hình từ slot mới nhất hợp lệ */
            if (latest_slot_offset != UINT32_MAX) {
                flash_area_read(fa, latest_slot_offset, &rec, sizeof(rec));
            }
            mgr->header = rec.header;
            for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
                mgr->channels[i].config = rec.channels[i];
            }
            memset(mgr->system_pin, 0, sizeof(mgr->system_pin));
            if (rec.system_pin[0] >= '0' && rec.system_pin[0] <= '9') {
                strncpy(mgr->system_pin, rec.system_pin, sizeof(mgr->system_pin) - 1);
            } else {
                strcpy(mgr->system_pin, "1234");
            }
            if (rec.cloud_cfg.broker_host[0] != '\0' && (uint8_t)rec.cloud_cfg.broker_host[0] != 0xFF) {
                normalize_cloud_config(&rec.cloud_cfg, &mgr->cloud_cfg);
            } else {
                memset(&mgr->cloud_cfg, 0, sizeof(mgr->cloud_cfg));
                mgr->cloud_cfg.protocol = CLOUD_PROTO_MQTT;
                strcpy(mgr->cloud_cfg.broker_host, "broker.emqx.io");
                mgr->cloud_cfg.broker_port = 1883;
                mgr->cloud_cfg.uplink_interval_s = 10;
            }
            mgr->alarm_debounce_s = (rec.alarm_debounce_s != 0xFFFF && rec.alarm_debounce_s > 0) ? rec.alarm_debounce_s : 3;
            mgr->screensaver_timeout_s = (rec.screensaver_timeout_s != 0xFFFF) ? rec.screensaver_timeout_s : 300;
            mgr->logging_enabled = (rec.logging_enabled != 0 && rec.logging_enabled != 0xFF);
            mgr->logging_interval_ms = (rec.logging_interval_ms != 0xFFFF && rec.logging_interval_ms >= 50)
                                           ? rec.logging_interval_ms
                                           : 1000;
            mgr->is_dirty = false;
            LOG_INF("Khoi phuc thanh cong cau hinh tu Flash Slot %u (offset 0x%05X)! Magic: 0x%08X, Version: %u, CRC: 0x%08X, PIN: %s, Cloud: %s:%u",
                    latest_slot_offset / FLASH_SLOT_SIZE, latest_slot_offset,
                    mgr->header.magic_number, mgr->header.config_version, mgr->header.crc32, mgr->system_pin,
                    mgr->cloud_cfg.broker_host, mgr->cloud_cfg.broker_port);
        } else {
            /* Chưa có slot chuẩn 1024B nào -> Xóa Sector 11 và tạo cấu hình mặc định Slot 0 */
            LOG_INF("Chua co slot 1024B hop le (Magic 0x%08X). Xoa Sector 11 va tao mac dinh...", CHANNEL_CONFIG_MAGIC);
            flash_area_erase(fa, 0, fa->fa_size);

            LOG_INF("Tao cau hinh mac dinh Slot 0.");
            mgr->channels[0].config.channel_id = 1;
            mgr->channels[0].config.is_enabled = 1;
            mgr->channels[0].config.interface_mode = MODE_ADC_SINGLE;
            mgr->channels[0].config.metric_type = METRIC_TEMPERATURE;
            mgr->channels[0].config.unit_type = UNIT_CELSIUS;
            mgr->channels[0].config.sample_interval_ms = 1000;
            mgr->channels[0].config.calib_type = CALIB_LINEAR;
            mgr->channels[0].config.calib.adc.scale_a = 100.0f;
            mgr->channels[0].config.calib.adc.offset_b = 0.0f;
            memset(mgr->system_pin, 0, sizeof(mgr->system_pin));
            strcpy(mgr->system_pin, "1234");
            mgr->header.config_version = 1;

            memset(&mgr->cloud_cfg, 0, sizeof(mgr->cloud_cfg));
            mgr->cloud_cfg.protocol = CLOUD_PROTO_MQTT;
            strcpy(mgr->cloud_cfg.broker_host, "broker.emqx.io");
            mgr->cloud_cfg.broker_port = 1883;
            mgr->cloud_cfg.uplink_interval_s = 10;
            mgr->alarm_debounce_s = 3;
            mgr->screensaver_timeout_s = 300;
            mgr->logging_enabled = false;
            mgr->logging_interval_ms = 1000;
            mgr->header.magic_number = CHANNEL_CONFIG_MAGIC;
            mgr->current_slot_offset = 0;

            /* Lưu ngay vào Slot 0 chuẩn 1024B */
            channel_manager_save_internal(mgr);
            mgr->is_dirty = false;
        }

        flash_area_close(fa);
    } else {
        mgr->flash_valid = false;
        mgr->nvs_valid = false;
        LOG_ERR("Khong mo duoc flash_area storage_partition (code %d)", rc);
        memset(mgr->system_pin, 0, sizeof(mgr->system_pin));
        strcpy(mgr->system_pin, "1234");
        memset(&mgr->cloud_cfg, 0, sizeof(mgr->cloud_cfg));
        mgr->cloud_cfg.protocol = CLOUD_PROTO_MQTT;
        strcpy(mgr->cloud_cfg.broker_host, "broker.emqx.io");
        mgr->cloud_cfg.broker_port = 1883;
        mgr->cloud_cfg.uplink_interval_s = 10;
        mgr->alarm_debounce_s = 3;
        mgr->screensaver_timeout_s = 300;
        mgr->logging_enabled = false;
        mgr->logging_interval_ms = 1000;
        mgr->header.magic_number = CHANNEL_CONFIG_MAGIC;
        mgr->header.config_version = 1;
        mgr->header.crc32 = calc_mgr_ram_crc32_locked(mgr);
        mgr->is_dirty = false;
    }

    /* Tự động kích hoạt các kênh có is_enabled == 1 và khởi tạo driver phần cứng tương ứng */
    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        channel_runtime_t *ch = &mgr->channels[i];
        if (ch->config.is_enabled != 0) {
            uint8_t id = ch->config.channel_id;
            const channel_driver_ops_t *ops = driver_registry_get_ops(id, (channel_interface_mode_t)ch->config.interface_mode);
            if (ops != NULL) {
                ch->driver_ops = ops;
                if (ops->init != NULL) {
                    ops->init();
                }
            }
            driver_registry_init_channel_hw(id, (channel_interface_mode_t)ch->config.interface_mode);
            ch->state = CHANNEL_STATE_ACTIVE;
            uint16_t interval = ch->config.sample_interval_ms >= 50 ? ch->config.sample_interval_ms : 1000;
            k_work_reschedule(&ch->sample_work, K_MSEC(interval));
            LOG_INF("Khoi dong lai CH_%02u (Mode: %u, Interval: %ums)", id, ch->config.interface_mode, interval);
        }
    }

    return 0;
}

/**
 * @brief Cấu hình động một cổng vật lý, kiểm tra an toàn điện, cập nhật RAM và hẹn giờ hoãn ghi Flash.
 * @param mgr Con trỏ channel_manager_t
 * @param cfg Con trỏ chứa cấu hình 32 bytes của kênh (mode, calib, interval, alarms)
 * @param name Tên nhãn hiển thị của kênh (ví dụ: "NhietDo", có thể NULL để lấy tên mặc định)
 * @param ops Bảng hàm driver ngoại vi (có thể NULL nếu kênh không dùng driver)
 * @return 0 nếu cấu hình thành công;
 *         -EINVAL nếu tham số/channel_id không hợp lệ;
 *         -ENOTSUP nếu chế độ không tương thích với phần cứng cổng;
 *         -EBUSY nếu phát hiện xung đột chân vật lý với kênh khác đang chạy.
 */
int channel_manager_configure(channel_manager_t *mgr,
                              const ChannelConfig_t *cfg,
                              const char *name,
                              const channel_driver_ops_t *ops)
{
    if (mgr == NULL || cfg == NULL) return -EINVAL;
    if (cfg->channel_id < 1 || cfg->channel_id > CHANNEL_MAX_COUNT) return -EINVAL;

    uint8_t id = cfg->channel_id;
    uint8_t idx = id - 1;

    k_mutex_lock(&mgr->config_lock, K_FOREVER);

    /* 1. Kiểm tra mode phần cứng có hỗ trợ không */
    if (!channel_hw_caps_is_mode_supported(id, (channel_interface_mode_t)cfg->interface_mode)) {
        LOG_WRN("Cổng CH_%02u khong ho tro interface_mode %u", id, cfg->interface_mode);
        k_mutex_unlock(&mgr->config_lock);
        return -ENOTSUP;
    }

    /* 2. Kiểm tra xung đột chân vật lý nếu kênh này bật */
    if (cfg->is_enabled != 0) {
        ChannelConfig_t temp_table[CHANNEL_MAX_COUNT];
        for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
            temp_table[i] = mgr->channels[i].config;
        }
        uint8_t conflict_id = 0;
        if (!channel_hw_caps_check_conflict(id, temp_table, &conflict_id)) {
            LOG_ERR("Xung dot phan cung: CH_%02u xung dot chan voi CH_%02u dang chay", id, conflict_id);
            k_mutex_unlock(&mgr->config_lock);
            return -EBUSY;
        }
    }

    /* 3. Xác thực driver ops TRƯỚC khi dừng worker hay ghi đè RAM */
    const channel_driver_ops_t *resolved_ops = ops;
    if (resolved_ops == NULL && cfg->is_enabled != 0) {
        resolved_ops = driver_registry_get_ops(id, (channel_interface_mode_t)cfg->interface_mode);
        if (resolved_ops == NULL) {
            LOG_WRN("Khong tim thay driver phu hop cho CH_%02u voi mode %u", id, cfg->interface_mode);
            k_mutex_unlock(&mgr->config_lock);
            return -ENOTSUP;
        }
    }

    channel_runtime_t *ch = &mgr->channels[idx];

    /* 4. Lọc No-Op: nếu cấu hình 32B & trạng thái runtime không đổi -> giữ nguyên RAM, không hẹn giờ ghi Flash */
    bool state_matches = (cfg->is_enabled != 0)
                             ? (ch->state == CHANNEL_STATE_ACTIVE && ch->driver_ops == resolved_ops)
                             : (ch->state == CHANNEL_STATE_UNCONFIGURED);
    if (memcmp(&ch->config, cfg, sizeof(ChannelConfig_t)) == 0 && state_matches) {
        if (name != NULL && strlen(name) > 0) {
            strncpy(ch->name, name, sizeof(ch->name) - 1);
            ch->name[sizeof(ch->name) - 1] = '\0';
        }
        k_mutex_unlock(&mgr->config_lock);
        return 0;
    }

    /* 5. Dừng worker cũ nếu kênh đang chạy */
    if (ch->state == CHANNEL_STATE_ACTIVE) {
        struct k_work_sync sync;
        k_work_cancel_delayable_sync(&ch->sample_work, &sync);
    }

    /* 6. Khởi tạo phần cứng trước khi xác nhận trạng thái mới (tránh làm hỏng RAM nếu init HW lỗi) */
    if (resolved_ops != NULL && resolved_ops->init != NULL) {
        resolved_ops->init();
    }
    if (cfg->is_enabled != 0) {
        int hw_rc = driver_registry_init_channel_hw(id, (channel_interface_mode_t)cfg->interface_mode);
        if (hw_rc != 0) {
            LOG_ERR("Loi khoi tao phan cung cho CH_%02u: %d", id, hw_rc);
            if (ch->state == CHANNEL_STATE_ACTIVE) {
                uint16_t old_interval = ch->config.sample_interval_ms >= 50 ? ch->config.sample_interval_ms : 1000;
                k_work_reschedule(&ch->sample_work, K_MSEC(old_interval));
            }
            k_mutex_unlock(&mgr->config_lock);
            return hw_rc;
        }
    } else {
        driver_registry_deinit_channel_hw(id);
    }

    /* 7. Cập nhật cấu hình vào RAM */
    ch->config = *cfg;
    if (name != NULL && strlen(name) > 0) {
        strncpy(ch->name, name, sizeof(ch->name) - 1);
        ch->name[sizeof(ch->name) - 1] = '\0';
    }
    if (resolved_ops != NULL) {
        ch->driver_ops = resolved_ops;
    }

    /* 8. Chuyển trạng thái, làm sạch lỗi cũ của kênh và khởi động lấy mẫu */
    ch->alarm_violation_start_ms = 0;
    ch->alarm_active = false;
    if (cfg->is_enabled != 0) {
        ch->state = CHANNEL_STATE_ACTIVE;
        channel_update_faults(mgr, ch, true, FAULT_NONE, true, FAULT_NONE);
#if defined(CONFIG_APP_TEST_INSTRUMENTATION)
        jitter_stat_reset(idx);
#endif
        uint16_t interval = cfg->sample_interval_ms >= 50 ? cfg->sample_interval_ms : 1000;
        k_work_reschedule(&ch->sample_work, K_MSEC(interval));
    } else {
        ch->state = CHANNEL_STATE_UNCONFIGURED;
        ch->is_valid = false;
        channel_update_faults(mgr, ch, true, FAULT_NONE, true, FAULT_NONE);
    }

    /* 9. Tăng phiên bản, đồng bộ CRC32 trên RAM và hẹn giờ Deferred Write 100s */
    mark_config_dirty_locked(mgr);

    LOG_INF("Da cau hinh CH_%02u [%s] -> Version: %u, Hen gio luu Flash sau %ds",
            id, ch->name, mgr->header.config_version, DEFERRED_SAVE_DELAY_SEC);

    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

/**
 * @brief Vô hiệu hóa một cổng vật lý, hủy worker định thời và đánh dấu cập nhật Flash.
 * @param mgr Con trỏ channel_manager_t
 * @param channel_id ID cổng cần vô hiệu hóa (1 .. 18)
 * @return 0 nếu thành công, -EINVAL nếu tham số không hợp lệ
 */
int channel_manager_disable(channel_manager_t *mgr, uint8_t channel_id)
{
    if (mgr == NULL || channel_id < 1 || channel_id > CHANNEL_MAX_COUNT) {
        return -EINVAL;
    }

    uint8_t idx = channel_id - 1;
    k_mutex_lock(&mgr->config_lock, K_FOREVER);

    channel_runtime_t *ch = &mgr->channels[idx];
    if (ch->config.is_enabled == 0 && ch->state == CHANNEL_STATE_UNCONFIGURED) {
        k_mutex_unlock(&mgr->config_lock);
        return 0;
    }

    if (ch->state == CHANNEL_STATE_ACTIVE) {
        struct k_work_sync sync;
        k_work_cancel_delayable_sync(&ch->sample_work, &sync);
    }

    ch->config.is_enabled = 0;
    ch->state = CHANNEL_STATE_UNCONFIGURED;
    ch->is_valid = false;
    ch->alarm_violation_start_ms = 0;
    ch->alarm_active = false;

    /* Giải phóng cấu hình phần cứng chân pin an toàn và đối soát xóa lỗi cũ của kênh */
    driver_registry_deinit_channel_hw(channel_id);
    channel_update_faults(mgr, ch, true, FAULT_NONE, true, FAULT_NONE);

    mark_config_dirty_locked(mgr);

    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

/**
 * @brief Cưỡng bức ghi dữ liệu cấu hình từ RAM xuống Flash ngay lập tức (không chờ 100s).
 * @param mgr Con trỏ channel_manager_t
 * @return 0 nếu ghi thành công (hoặc RAM không có thay đổi), -EINVAL nếu mgr NULL, -ENODEV nếu Flash chưa sẵn sàng
 */
int channel_manager_flush_nvs(channel_manager_t *mgr)
{
    if (mgr == NULL) return -EINVAL;
    if (!mgr->flash_valid) return -ENODEV;

    /* Hủy timer chờ trước khi khóa mutex để tránh deadlock với workqueue */
    struct k_work_sync sync;
    k_work_cancel_delayable_sync(&mgr->deferred_save_work, &sync);

    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    k_work_cancel_delayable(&mgr->deferred_save_work);
    if (!mgr->is_dirty) {
        k_mutex_unlock(&mgr->config_lock);
        return 0;
    }
    int rc = channel_manager_save_internal(mgr);
    k_mutex_unlock(&mgr->config_lock);

    return rc;
}

/**
 * @brief Đọc giá trị đo tức thời của 1 kênh từ RAM (không block bus ngoại vi).
 * @param mgr Con trỏ channel_manager_t
 * @param channel_id ID cổng cần đọc (1 .. 18)
 * @param out_value Con trỏ float nhận giá trị đo
 * @return 0 nếu thành công và dữ liệu hợp lệ;
 *         -EINVAL nếu tham số không hợp lệ;
 *         -EAGAIN nếu kênh chưa active hoặc dữ liệu đang không hợp lệ (hở mạch/lỗi).
 */
int channel_manager_read(channel_manager_t *mgr, uint8_t channel_id, float *out_value)
{
    if (mgr == NULL || out_value == NULL || channel_id < 1 || channel_id > CHANNEL_MAX_COUNT) {
        return -EINVAL;
    }

    channel_runtime_t *ch = &mgr->channels[channel_id - 1];
    if (ch->state != CHANNEL_STATE_ACTIVE || !ch->is_valid) {
        return -EAGAIN;
    }

    *out_value = ch->last_value;
    return 0;
}

/**
 * @brief Chụp nhanh toàn bộ dữ liệu các kênh đang active để gửi sang LCD hoặc đóng gói Telemetry.
 * @param mgr Con trỏ channel_manager_t
 * @param out_snapshot Con trỏ nhận bản chụp dữ liệu (channel_snapshot_t)
 * @return Số lượng kênh active được sao chép vào snapshot
 */
uint8_t channel_manager_get_snapshot(channel_manager_t *mgr, channel_snapshot_t *out_snapshot)
{
    if (mgr == NULL || out_snapshot == NULL) return 0;

    uint8_t count = 0;
    out_snapshot->timestamp_sec = k_uptime_get_32() / 1000;

    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        const channel_runtime_t *ch = &mgr->channels[i];
        if (ch->config.is_enabled != 0) {
            channel_telemetry_item_t *s = &out_snapshot->channels[count];
            s->channel_id = ch->config.channel_id;
            strncpy(s->name, ch->name, sizeof(s->name) - 1);
            s->name[sizeof(s->name) - 1] = '\0';
            s->value = ch->last_value;
            s->unit = (sensor_unit_t)ch->config.unit_type;
            s->is_valid = ch->is_valid;
            s->fault_code = ch->fault_code;
            count++;
        }
    }

    out_snapshot->total_channels = count;
    return count;
}

/**
 * @brief Lấy toàn bộ mảng cấu hình và Header phiên bản hiện tại (phục vụ đối soát Boot-Sync với ESP32).
 * @param mgr Con trỏ channel_manager_t
 * @param out_header Con trỏ nhận header phiên bản (có thể NULL nếu không cần)
 * @param out_table Mảng ChannelConfig_t nhận dữ liệu cấu hình
 * @param max_count Số phần tử tối đa của mảng out_table
 * @return Số lượng kênh được sao chép vào out_table
 */
uint8_t channel_manager_get_config_table(channel_manager_t *mgr,
                                         config_table_header_t *out_header,
                                         ChannelConfig_t *out_table,
                                         uint8_t max_count)
{
    if (mgr == NULL) return 0;

    k_mutex_lock(&mgr->config_lock, K_FOREVER);

    if (out_header != NULL) {
        *out_header = mgr->header;
    }

    uint8_t copy_count = 0;
    if (out_table != NULL && max_count > 0) {
        copy_count = (max_count < CHANNEL_MAX_COUNT) ? max_count : CHANNEL_MAX_COUNT;
        for (uint8_t i = 0; i < copy_count; i++) {
            out_table[i] = mgr->channels[i].config;
        }
    }

    k_mutex_unlock(&mgr->config_lock);
    return copy_count;
}

/**
 * @brief Đếm tổng số lượng cổng đang có trạng thái is_enabled == 1 trong RAM.
 * @param mgr Con trỏ channel_manager_t
 * @return Số lượng kênh đang hoạt động
 */
uint8_t channel_manager_get_active_count(const channel_manager_t *mgr)
{
    if (mgr == NULL) return 0;

    uint8_t count = 0;
    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        if (mgr->channels[i].config.is_enabled != 0) {
            count++;
        }
    }
    return count;
}

/**
 * @brief Lấy cấu hình của một cổng cụ thể trong RAM.
 * @param mgr Con trỏ channel_manager_t
 * @param channel_id ID cổng vật lý (1 .. 18)
 * @param out_cfg Con trỏ nhận dữ liệu cấu hình ChannelConfig_t (32 bytes)
 * @return 0 nếu thành công, -EINVAL nếu tham số không hợp lệ
 */
int channel_manager_get_channel_config(channel_manager_t *mgr, uint8_t channel_id, ChannelConfig_t *out_cfg)
{
    if (mgr == NULL || out_cfg == NULL) return -EINVAL;
    if (channel_id < 1 || channel_id > CHANNEL_MAX_COUNT) return -EINVAL;

    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    *out_cfg = mgr->channels[channel_id - 1].config;
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

/**
 * @brief Đọc dữ liệu tức thời của 1 kênh duy nhất phục vụ lệnh UART AI Gateway (0x02/0x82).
 */
bool channel_manager_read_single(const channel_manager_t *mgr,
                                 uint8_t channel_id,
                                 comm_payload_read_channel_resp_t *out_resp)
{
    if (mgr == NULL || out_resp == NULL || channel_id < 1 || channel_id > CHANNEL_MAX_COUNT) {
        return false;
    }

    memset(out_resp, 0, sizeof(comm_payload_read_channel_resp_t));
    out_resp->channel_id = channel_id;

    const channel_runtime_t *ch = &mgr->channels[channel_id - 1];
    if (ch->state == CHANNEL_STATE_ACTIVE) {
        out_resp->status = ch->is_valid ? 1 : 3; /* 1: ACTIVE (OK), 3: FAULT */
    } else {
        out_resp->status = (uint8_t)ch->state;    /* 0: UNCONFIGURED, 2: SUSPENDED */
    }
    out_resp->value         = ch->last_value;
    out_resp->timestamp_sec = ch->last_sample_ms / 1000;

    return true;
}

/**
 * @brief Định dạng và đóng gói dữ liệu bản chụp toàn trạm sang comm_payload_dynamic_telemetry_t (0x1A/0x9A).
 */
void channel_manager_get_dynamic_telemetry(channel_manager_t *mgr,
                                           uint8_t active_fault_count,
                                           uint8_t logging_state,
                                           comm_payload_dynamic_telemetry_t *out_payload,
                                           uint16_t *out_payload_len)
{
    if (mgr == NULL || out_payload == NULL || out_payload_len == NULL) return;

    memset(out_payload, 0, sizeof(comm_payload_dynamic_telemetry_t));

    out_payload->timestamp_sec        = k_uptime_get_32() / 1000;
    out_payload->logging_state        = logging_state;
    out_payload->active_fault_count   = active_fault_count;

    uint8_t count = 0;
    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        const channel_runtime_t *ch = &mgr->channels[i];
        if (ch->config.is_enabled != 0 && count < CHANNEL_MAX_COUNT) {
            out_payload->channels[count].channel_id = ch->config.channel_id;
            if (ch->state == CHANNEL_STATE_ACTIVE) {
                out_payload->channels[count].status = ch->is_valid ? 1 : 3;
            } else {
                out_payload->channels[count].status = (uint8_t)ch->state;
            }
            out_payload->channels[count].value      = ch->last_value;
            count++;
        }
    }
    out_payload->active_channel_count = count;

    *out_payload_len = 7 + (uint16_t)(count * sizeof(comm_channel_entry_t));
}

/**
 * @brief Quét kiểm tra sức khỏe phần cứng toàn bộ các kênh active và cập nhật vào Fault Manager.
 * @param mgr Con trỏ channel_manager_t
 * @return Không có
 */
void channel_manager_check_health(channel_manager_t *mgr)
{
    if (mgr == NULL) return;

    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        channel_runtime_t *ch = &mgr->channels[i];
        if (ch->state == CHANNEL_STATE_ACTIVE && ch->driver_ops != NULL && ch->driver_ops->health_check != NULL) {
            uint16_t hw_fault = FAULT_NONE;
            bool healthy = ch->driver_ops->health_check(i + 1, &hw_fault);
            if (!healthy) {
                ch->is_valid = false;
            }
            /* Chỉ cập nhật nhánh hw_fault_code (tự động set/clear) -> giữ nguyên alarm_fault_code */
            channel_update_faults(mgr, ch, true, healthy ? FAULT_NONE : hw_fault, false, FAULT_NONE);
        }
    }
}

/**
 * @brief Ép tạo hoặc xóa một mã lỗi giả lập trên kênh cụ thể (phục vụ Demo phản hồi cho AI).
 * @param mgr Con trỏ channel_manager_t
 * @param channel_id ID cổng cần inject lỗi (1 .. 18)
 * @param fault_code Mã lỗi cần ép sinh
 * @param enable true để bật lỗi, false để xóa lỗi
 * @return Không có
 */
void channel_manager_inject_fault(channel_manager_t *mgr, uint8_t channel_id, uint16_t fault_code, bool enable)
{
    if (mgr == NULL || channel_id < 1 || channel_id > CHANNEL_MAX_COUNT) return;

    channel_runtime_t *ch = &mgr->channels[channel_id - 1];
    if (ch->driver_ops != NULL && ch->driver_ops->inject_fault != NULL) {
        ch->driver_ops->inject_fault(channel_id, fault_code, enable);
        if (ch->state == CHANNEL_STATE_ACTIVE && ch->driver_ops->health_check != NULL) {
            uint16_t hw_fault = FAULT_NONE;
            bool healthy = ch->driver_ops->health_check(channel_id, &hw_fault);
            if (!healthy) {
                ch->is_valid = false;
            }
            channel_update_faults(mgr, ch, true, healthy ? FAULT_NONE : hw_fault, false, FAULT_NONE);
        }
    }
}

/**
 * @brief Xóa trắng phân vùng Flash NVS, dừng toàn bộ worker và reset cấu hình về mặc định nhà sản xuất.
 * @param mgr Con trỏ channel_manager_t
 * @return 0 nếu thành công, -EINVAL nếu mgr NULL
 */
int channel_manager_factory_reset(channel_manager_t *mgr)
{
    if (mgr == NULL) return -EINVAL;

    /* Hủy worker ghi hoãn TRƯỚC khi giữ config_lock để tránh deadlock */
    struct k_work_sync sync_save;
    k_work_cancel_delayable_sync(&mgr->deferred_save_work, &sync_save);

    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    k_work_cancel_delayable(&mgr->deferred_save_work);

    /* Dừng toàn bộ worker, deinit hw và giải trừ toàn bộ lỗi thuộc kênh */
    for (uint8_t i = 0; i < CHANNEL_MAX_COUNT; i++) {
        struct k_work_sync sync;
        k_work_cancel_delayable_sync(&mgr->channels[i].sample_work, &sync);
        driver_registry_deinit_channel_hw(i + 1);
        memset(&mgr->channels[i].config, 0, sizeof(ChannelConfig_t));
        mgr->channels[i].config.channel_id = i + 1;
        mgr->channels[i].state = CHANNEL_STATE_UNCONFIGURED;
        mgr->channels[i].is_valid = false;
        mgr->channels[i].driver_ops = NULL;
        mgr->channels[i].alarm_violation_start_ms = 0;
        mgr->channels[i].alarm_active = false;
        channel_update_faults(mgr, &mgr->channels[i], true, FAULT_NONE, true, FAULT_NONE);
    }

    /* Xóa toàn bộ phân vùng Flash Sector */
    if (mgr->flash_valid) {
        const struct flash_area *fa;
        int rc = flash_area_open(STORAGE_PARTITION_ID, &fa);
        if (rc == 0) {
            flash_area_erase(fa, 0, fa->fa_size);
            flash_area_close(fa);
            LOG_INF("Da erase toan bo Flash storage_partition");
        }
        mgr->current_slot_offset = 0;
    }

    mgr->header.magic_number = CHANNEL_CONFIG_MAGIC;
    mgr->header.config_version = 1;
    memset(mgr->system_pin, 0, sizeof(mgr->system_pin));
    strcpy(mgr->system_pin, "1234");
    memset(&mgr->cloud_cfg, 0, sizeof(mgr->cloud_cfg));
    mgr->cloud_cfg.protocol = CLOUD_PROTO_MQTT;
    strcpy(mgr->cloud_cfg.broker_host, "broker.emqx.io");
    mgr->cloud_cfg.broker_port = 1883;
    mgr->cloud_cfg.uplink_interval_s = 10;
    mgr->alarm_debounce_s = 3;
    mgr->screensaver_timeout_s = 300;
    mgr->logging_enabled = false;
    mgr->logging_interval_ms = 1000;
    mgr->header.crc32 = calc_mgr_ram_crc32_locked(mgr);
    mgr->is_dirty = false;

    LOG_INF("Factory reset thanh cong!");
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_get_pin(channel_manager_t *mgr, char *out_pin, size_t max_len)
{
    if (mgr == NULL || out_pin == NULL || max_len == 0) {
        return -EINVAL;
    }
    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    if (mgr->system_pin[0] == '\0') {
        strncpy(out_pin, "1234", max_len - 1);
    } else {
        strncpy(out_pin, mgr->system_pin, max_len - 1);
    }
    out_pin[max_len - 1] = '\0';
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_set_pin(channel_manager_t *mgr, const char *new_pin)
{
    if (mgr == NULL || new_pin == NULL) {
        return -EINVAL;
    }
    size_t len = strlen(new_pin);
    if (len < 4 || len > 6) {
        return -EINVAL;
    }
    for (size_t i = 0; i < len; i++) {
        if (new_pin[i] < '0' || new_pin[i] > '9') {
            return -EINVAL;
        }
    }

    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    const char *cur_pin = (mgr->system_pin[0] != '\0') ? mgr->system_pin : "1234";
    if (strcmp(cur_pin, new_pin) == 0) {
        k_mutex_unlock(&mgr->config_lock);
        return 0;
    }

    memset(mgr->system_pin, 0, sizeof(mgr->system_pin));
    strncpy(mgr->system_pin, new_pin, sizeof(mgr->system_pin) - 1);
    mark_config_dirty_locked(mgr);
    LOG_INF("Da doi ma PIN he thong tren RAM (hen ghi Flash sau %ds): %s",
            DEFERRED_SAVE_DELAY_SEC, mgr->system_pin);
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_get_cloud_config(channel_manager_t *mgr, cloud_config_t *out_cfg)
{
    if (mgr == NULL || out_cfg == NULL) {
        return -EINVAL;
    }
    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    *out_cfg = mgr->cloud_cfg;
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_set_cloud_config(channel_manager_t *mgr, const cloud_config_t *in_cfg)
{
    if (mgr == NULL || in_cfg == NULL) {
        return -EINVAL;
    }

    cloud_config_t clean_cfg;
    normalize_cloud_config(in_cfg, &clean_cfg);

    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    if (memcmp(&mgr->cloud_cfg, &clean_cfg, sizeof(cloud_config_t)) == 0) {
        k_mutex_unlock(&mgr->config_lock);
        return 0;
    }

    mgr->cloud_cfg = clean_cfg;
    mark_config_dirty_locked(mgr);
    LOG_INF("Da cap nhat Cloud Config tren RAM (hen ghi Flash sau %ds): Proto %u, Host %s:%u, Interval %us",
            DEFERRED_SAVE_DELAY_SEC,
            mgr->cloud_cfg.protocol, mgr->cloud_cfg.broker_host, mgr->cloud_cfg.broker_port, mgr->cloud_cfg.uplink_interval_s);
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_get_alarm_debounce(channel_manager_t *mgr, uint16_t *out_debounce_s)
{
    if (mgr == NULL || out_debounce_s == NULL) {
        return -EINVAL;
    }
    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    *out_debounce_s = mgr->alarm_debounce_s;
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_set_alarm_debounce(channel_manager_t *mgr, uint16_t in_debounce_s)
{
    if (mgr == NULL) {
        return -EINVAL;
    }
    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    if (mgr->alarm_debounce_s == in_debounce_s) {
        k_mutex_unlock(&mgr->config_lock);
        return 0;
    }

    mgr->alarm_debounce_s = in_debounce_s;
    mark_config_dirty_locked(mgr);
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_get_screensaver_timeout(channel_manager_t *mgr, uint16_t *out_timeout_s)
{
    if (mgr == NULL || out_timeout_s == NULL) {
        return -EINVAL;
    }
    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    *out_timeout_s = mgr->screensaver_timeout_s;
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_set_screensaver_timeout(channel_manager_t *mgr, uint16_t in_timeout_s)
{
    if (mgr == NULL) {
        return -EINVAL;
    }
    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    if (mgr->screensaver_timeout_s == in_timeout_s) {
        k_mutex_unlock(&mgr->config_lock);
        return 0;
    }

    mgr->screensaver_timeout_s = in_timeout_s;
    mark_config_dirty_locked(mgr);
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_get_logging_config(channel_manager_t *mgr, bool *out_enabled, uint16_t *out_interval_ms)
{
    if (mgr == NULL) {
        return -EINVAL;
    }
    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    if (out_enabled != NULL) {
        *out_enabled = mgr->logging_enabled;
    }
    if (out_interval_ms != NULL) {
        *out_interval_ms = mgr->logging_interval_ms;
    }
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}

int channel_manager_set_logging_config(channel_manager_t *mgr, bool enabled, uint16_t interval_ms)
{
    if (mgr == NULL) {
        return -EINVAL;
    }
    k_mutex_lock(&mgr->config_lock, K_FOREVER);
    uint16_t new_interval = (interval_ms >= 50U) ? interval_ms : mgr->logging_interval_ms;
    if (new_interval < 50U) {
        new_interval = 1000U;
    }
    if (mgr->logging_enabled == enabled && mgr->logging_interval_ms == new_interval) {
        k_mutex_unlock(&mgr->config_lock);
        return 0;
    }

    mgr->logging_enabled = enabled;
    mgr->logging_interval_ms = new_interval;
    mark_config_dirty_locked(mgr);
    LOG_INF("Da cap nhat Logging Config tren RAM (hen ghi Flash sau %ds): enable=%u, interval=%ums",
            DEFERRED_SAVE_DELAY_SEC, enabled ? 1U : 0U, new_interval);
    k_mutex_unlock(&mgr->config_lock);
    return 0;
}
