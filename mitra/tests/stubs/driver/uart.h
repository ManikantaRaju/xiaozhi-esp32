// PC stand-in for ESP-IDF's UART driver: only what mitra_motion.h names (tests never start the link task).
#pragma once
#include <cstddef>
#include <cstdint>
typedef int uart_port_t;
enum { UART_NUM_1 = 1, UART_DATA_8_BITS = 3, UART_PARITY_DISABLE = 0, UART_STOP_BITS_1 = 1, UART_HW_FLOWCTRL_DISABLE = 0,
       UART_SCLK_DEFAULT = 0, UART_PIN_NO_CHANGE = -1 };
struct uart_config_t { int baud_rate, data_bits, parity, stop_bits, flow_ctrl, source_clk; };
inline int uart_driver_install(int, int, int, int, void*, int) { return 0; }
inline int uart_param_config(int, const uart_config_t*) { return 0; }
inline int uart_set_pin(int, int, int, int, int) { return 0; }
inline int uart_write_bytes(int, const void*, size_t n) { return (int)n; }
inline int uart_read_bytes(int, void*, uint32_t, uint32_t) { return 0; }
