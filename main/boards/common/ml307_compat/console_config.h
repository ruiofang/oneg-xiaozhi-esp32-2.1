#pragma once

#include "sdkconfig.h"

// For ONE-G S3CAM 4G and V2.1, both wired to UART1 on GPIO43/44.
// UART1 is the modem transport; GPIO43/44 must not carry console/boot logs.
#if defined(CONFIG_ESP_CONSOLE_UART_DEFAULT) || \
    (defined(CONFIG_ESP_CONSOLE_UART_CUSTOM) && \
     (CONFIG_ESP_CONSOLE_UART_NUM == 1 || \
      CONFIG_ESP_CONSOLE_UART_TX_GPIO == 43 || CONFIG_ESP_CONSOLE_UART_TX_GPIO == 44 || \
      CONFIG_ESP_CONSOLE_UART_RX_GPIO == 43 || CONFIG_ESP_CONSOLE_UART_RX_GPIO == 44))
#error "ONE-G S3CAM: console conflicts with ML307. Select ESP System Settings -> Channel for console output -> USB Serial/JTAG Controller."
#endif
