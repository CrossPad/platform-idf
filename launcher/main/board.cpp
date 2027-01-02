#include "board.h"

#include <stdio.h>

#include "driver/uart.h"
#include "sdkconfig.h"

#include "bsp/esp-bsp.h"
#include "stm32_hal_init.h"
#include "stm32_i2c.h"
#include "stm32_pwr_sync.h"
#include "stm32_reg_map.h"

static void console_start()
{
    const uart_config_t cfg = {
        .baud_rate = CONFIG_ESP_CONSOLE_UART_BAUDRATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
        .flags = {},
    };
    fflush(stdout);
    uart_wait_tx_idle_polling(UART_NUM_0);   // the next call empties the FIFO, and with it the lines before
    uart_param_config(UART_NUM_0, &cfg);
    uart_driver_install(UART_NUM_0, 512, 0, 0, nullptr, 0);
}

PowerGateWake board_start(const PowerGateHooks &hooks)
{
    console_start();
    ESP_ERROR_CHECK_WITHOUT_ABORT(bsp_i2c_init());
    ESP_ERROR_CHECK_WITHOUT_ABORT(bsp_stm32_init());   // the heartbeat runs from here on
    power_gate_init(hooks);
    const PowerGateWake wake = power_gate_wait_for_wake();
    stm32_pwr_sync_ack();
    return wake;
}

bool board_send_power_off() { return stm32_i2c_write_u8(REG_CMD_POWEROFF, 1) == ESP_OK; }

bool board_power_off_pending()
{
    uint8_t state;
    return stm32_i2c_read_u8(REG_IN_PWR_STATE, &state) == ESP_OK &&
           (state == PWR_STATE_SLEEP_PENDING || state == PWR_STATE_SHIP_PENDING);
}

void Inputs::read()
{
    uint8_t r[3];
    if (stm32_i2c_read(REG_IN_ENCODER, r, sizeof(r)) != ESP_OK) return;
    held = (uint32_t)r[1] << 8 | r[2] | (r[0] & 0x80 ? 1u << 16 : 0);
    detent = r[0] & 0x0F;
}

const char *board_console_line()
{
    static char line[96];
    static size_t len = 0;
    uint8_t c;
    while (uart_read_bytes(UART_NUM_0, &c, 1, 0) == 1) {
        if (c == '\r' || c == '\n') {
            if (len == 0) continue;
            line[len] = '\0';
            len = 0;
            stm32_i2c_write_u8(REG_CMD_USER_ACTIVITY, 1);
            return line;
        }
        if (len < sizeof(line) - 1) line[len++] = (char)c;
    }
    return nullptr;
}
