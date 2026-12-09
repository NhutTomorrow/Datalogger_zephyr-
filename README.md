# Datalogger Zephyr (BKIT STM32F407)

Hệ thống Datalogger công nghiệp phát triển trên nền tảng **Zephyr RTOS** cho bo mạch **BKIT STM32F407** (STM32F407ZGT6). Dự án hỗ trợ thu thập dữ liệu đa kênh (Analog, Digital Input, RS485 Modbus RTU), điều khiển ngõ ra (MOSFET/Buzzer), hiển thị LCD FSMC, lưu trữ cấu hình vào Flash nội và giao tiếp với **ESP32 Gateway** qua UART để đồng bộ Cloud / điều khiển từ xa.

---

## 1. Kiến trúc hệ thống

Mã nguồn được tổ chức theo mô hình phân lớp rõ ràng:

- **`src/main.c`**: Khởi tạo hệ thống (`Fault Manager`, `Channel Manager`, `App FSM`), chạy vòng lặp điều phối chính (chu kỳ 10 ms) và nhấp nháy Debug LED (`PE4`, chu kỳ 500 ms).
- **`src/app/`**: Máy trạng thái ứng dụng (`app_fsm.c/.h`) điều khiển luồng hiển thị, nhập liệu bàn phím và xử lý gói tin từ ESP32.
- **`src/services/`**: Tầng nghiệp vụ viết bằng Pure C99:
  - `channel_manager`, `channel_config`, `channel_hw_caps`, `driver_registry`: Quản lý tối đa 18 kênh động, kiểm tra ràng buộc phần cứng/xung đột chân và lưu cấu hình xuống Flash nội (Sector 11: `0x000e0000`, 128 KB).
  - `com_protocol`: Giao thức khung truyền nhị phân giao tiếp với ESP32 (`SOF: 0xAA 0x55`, `EOF: 0x0D`, payload tối đa 128 byte).
  - `fault_manager`: Quản lý và chẩn đoán mã lỗi phần cứng/truyền thông.
  - `button_manager`, `keypad_multitap`: Xử lý ma trận phím 16 nút và nhập liệu kiểu multi-tap.
- **`src/bsp/`**: Driver phần cứng trên Zephyr RTOS (`UART`, `RS485`, `ADC`, `DIN`, `DOUT`, `SPI 74HC165`, `FSMC LCD`).

> **Lưu ý về Debug Console**: Toàn bộ log hệ thống được chuyển qua **SEGGER RTT** (`CONFIG_USE_SEGGER_RTT=y`, `CONFIG_UART_CONSOLE=n`) nhằm tránh xung đột với các cổng UART giao tiếp ngoại vi (ESP32 và RS485).

---

## 2. Kết nối phần cứng với ESP32 Gateway

STM32F407 giao tiếp với ESP32 thông qua **USART6** ở mức logic **3.3V** (có thể nối trực tiếp không cần mạch chuyển mức áp).

### Bảng nối dây (STM32F407 ↔ ESP32)

| STM32F407 (BKIT) | Chức năng | Chiều tín hiệu | ESP32 (Ví dụ UART2) | Ghi chú |
| :--- | :--- | :---: | :--- | :--- |
| **PC6** | `USART6_TX` | ➔ | **RX** (vd: `GPIO16` / `RX2`) | STM32 truyền sang ESP32 |
| **PC7** | `USART6_RX` | ⬅ | **TX** (vd: `GPIO17` / `TX2`) | ESP32 truyền sang STM32 |

### Thông số cấu hình UART (`app.overlay`)
- **Port**: `usart6`
- **Baudrate**: `115200 bps`
- **Khung dữ liệu**: `8N1` (8 data bits, No parity, 1 stop bit)
- **Giao thức**: Binary Frame (`0xAA 0x55` ... `0x0D`) định nghĩa trong [`src/services/com_protocol.h`](src/services/com_protocol.h), hỗ trợ đọc telemetry động, cấu hình kênh từ xa, điều khiển ngõ ra DOUT, quản lý lỗi và đồng bộ Cloud/PIN.

---

## 3. Sơ đồ phân bổ chân phần cứng (STM32F407)

### 3.1. Kênh Analog Input (`ADC1`)
| Channel ID | Chân MCU | Kênh ADC | Thiết bị / Mô tả trên mạch |
| :---: | :---: | :---: | :--- |
| **CH1** | `PC2` | `ADC1_IN12` | Cảm biến nhiệt độ LM35 (`10 mV/°C`) |
| **CH2** | `PC0` | `ADC1_IN10` | Quang trở LDR GL5528 qua Op-amp LM358 |
| **CH3** | `PB0` | `ADC1_IN8` | Cầu phân áp `15k / 1.5k` qua Op-amp LM358 |
| **CH4** | `PB1` | `ADC1_IN9` | Cảm biến dòng Hall ACS712-5B qua Op-amp |
| **CH5** | `PC1` | `ADC1_IN11` | Biến trở VR1 `10k` qua Op-amp LM358 |
| **CH6** | `PA4` | `ADC1_IN4` | Header mở rộng P11 (Pin 3) |
| **CH7** | `PA5` | `ADC1_IN5` | Header mở rộng P11 (Pin 1) *(Xung đột chân `PA5` với CH8)* |

### 3.2. Kênh Digital Input (Opto cách ly)
| Channel ID | Chân MCU | Chế độ hỗ trợ | Thiết bị / Mô tả |
| :---: | :---: | :--- | :--- |
| **CH8** | `PA5` | `DIGITAL_IN`, `PULSE_COUNTER` | Opto tốc độ cao HCPL-0630 X0 *(Xung đột chân `PA5` với CH7)* |
| **CH9** | `PA6` | `DIGITAL_IN`, `PULSE_COUNTER` | Opto tốc độ cao HCPL-0630 X1 |
| **CH10** | `PC4` | `DIGITAL_IN` | Opto tiêu chuẩn EL3H7 X2 |
| **CH11** | `PC5` | `DIGITAL_IN` | Opto tiêu chuẩn EL3H7 X3 |

### 3.3. Kênh Digital Output
| Channel ID | Chân MCU | Thiết bị / Mô tả |
| :---: | :---: | :--- |
| **CH12** | `PE5` | Opto EL3H7 kích MOSFET Open-Drain NCE6020AK (`Y0`) + LED10 |
| **CH13** | `PE6` | Opto EL3H7 kích MOSFET Open-Drain NCE6020AK (`Y1`) + LED11 |
| **CH14** | `PF8` | Transistor 2SC1815 điều khiển Buzzer |

### 3.4. Giao tiếp công nghiệp & Bus mở rộng
| Channel ID | Chân MCU | Ngoại vi | Chức năng |
| :---: | :---: | :--- | :--- |
| **CH15** | `PC10` (TX), `PC11` (RX), `PA15` (DE/RE) | `USART3` | RS485 Modbus RTU Master (`9600 bps`) |
| **CH16** | `PA9` (TX), `PA10` (RX) | `USART1` | RS232 cổng DB-9 (`CON5`) |
| **CH17** | `PB10` (SCL), `PB11` (SDA) | `I2C2` | I2C Bus trên Header P10 (Pins 5, 7) |
| **CH18** | `PC6` (TX), `PC7` (RX) | `USART6` | Giao tiếp ESP32 Gateway (`115200 bps`) |

### 3.5. Màn hình LCD (FSMC), Bàn phím (SPI1) & Debug
- **LCD FSMC 16-bit**:
  - Data `D0..D15`: `PD14`, `PD15`, `PD0`, `PD1`, `PE7..PE15`, `PD8..PD10`
  - Control: `PE3` (`A19`), `PD4` (`NOE`), `PD5` (`NWE`), `PD7` (`NE1`), `PA8` (`FSMC_BLK` - Backlight), `PC13` (`FSMC_RES` - Reset)
- **Bàn phím 16 nút (74HC165 qua `SPI1`)**:
  - `PB3` (`SCK`), `PB4` (`MISO`), `PB5` (`MOSI`), `PD3` (`BTN_LOAD`)
- **Debug LED**: `PE4` (`GPIO_ACTIVE_HIGH`)

---

## 4. Build & Debug nhanh

```bash
# Build firmware cho STM32F407 (trong môi trường Zephyr/west)
west build -b stm32f4_disco .

# Nạp firmware
west flash

# Xem log qua SEGGER RTT
./scripts/view_rtt.sh
```
