#include "stub.h"

#include <stdio.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "bsp/esp-bsp.h"
#include "stm32_hal_init.h"
#include "stm32_i2c.h"
#include "stm32_pwr_sync.h"
#include "stm32_reg_map.h"

static constexpr const char *kNs = "stub";

bool stub_fail_set(const char *who, Fail how, uint8_t times)
{
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_u16(h, who, (uint16_t)((uint8_t)how << 8 | times)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

Fail stub_fail_take(const char *who)
{
    nvs_handle_t h;
    uint16_t v = 0;
    if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return Fail::None;
    const bool set = nvs_get_u16(h, who, &v) == ESP_OK && (v & 0xFF) != 0;
    if (set) {
        nvs_set_u16(h, who, (uint16_t)(v - 1));
        nvs_commit(h);
    }
    nvs_close(h);
    return set ? (Fail)(v >> 8) : Fail::None;
}

void stub_fail_at(Fail f, Fail now)
{
    if (f != now) return;
    if (f == Fail::Crash) {
        printf("STUB: crashing on purpose\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(50));
        abort();
    }
    printf("STUB: hanging on purpose\n");
    while (true) vTaskDelay(portMAX_DELAY);
}

PowerGateWake stub_hardware(const PowerGateHooks &hooks)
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

    ESP_ERROR_CHECK_WITHOUT_ABORT(bsp_i2c_init());
    ESP_ERROR_CHECK_WITHOUT_ABORT(bsp_stm32_init());   // the heartbeat runs from here on
    power_gate_init(hooks);
    const PowerGateWake wake = power_gate_wait_for_wake();
    stm32_pwr_sync_ack();
    return wake;
}

bool stub_send_power_off() { return stm32_i2c_write_u8(REG_CMD_POWEROFF, 1) == ESP_OK; }

bool stub_power_off_pending()
{
    uint8_t state;
    return stm32_i2c_read_u8(REG_IN_PWR_STATE, &state) == ESP_OK &&
           (state == PWR_STATE_SLEEP_PENDING || state == PWR_STATE_SHIP_PENDING);
}

const char *stub_console_line()
{
    static char line[64];
    static size_t len = 0;
    uint8_t c;
    while (uart_read_bytes(UART_NUM_0, &c, 1, 0) == 1) {
        if (c == '\r' || c == '\n') {
            if (len == 0) continue;
            line[len] = '\0';
            len = 0;
            return line;
        }
        if (len < sizeof(line) - 1) line[len++] = (char)c;
    }
    return nullptr;
}

static const char *reason_name(esp_reset_reason_t r)
{
    switch (r) {
        case ESP_RST_POWERON:   return "POWERON";
        case ESP_RST_SW:        return "SW";
        case ESP_RST_PANIC:     return "PANIC";
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:       return "WDT";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:  return "BROWNOUT";
        default:                return "OTHER";
    }
}

void stub_boot_marker(const char *prefix)
{
    printf("\n%s: boot version=%s from=%s reset=%s at=%lld ms\n", prefix, esp_app_get_description()->version,
           esp_ota_get_running_partition()->label, reason_name(esp_reset_reason()), esp_timer_get_time() / 1000);
}
