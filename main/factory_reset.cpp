#include "include/factory_reset.h"

#include "esp_log.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "factory_reset";

/* Internal stack: the task writes flash. */
static constexpr uint32_t kTaskStack = 4096;
static constexpr UBaseType_t kTaskPrio = 2;
static constexpr BaseType_t kTaskCore = 1;

/* Enough for the toast to be drawn: the erase holds up the display. */
static constexpr uint32_t kStartDelayMs = 400;

static void factory_reset_task(void *)
{
    vTaskDelay(pdMS_TO_TICKS(kStartDelayMs));

    /* Closes NVS before it erases, and nothing opens it again until the
     * restart: a writer that still holds an old value in RAM (the settings
     * queue, the updater, the WiFi list) is refused. */
    esp_err_t err = nvs_flash_erase();
    if (err != ESP_OK) ESP_LOGE(TAG, "nvs: %s", esp_err_to_name(err));

    const esp_partition_t *dump = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, nullptr);
    if (dump) {
        err = esp_partition_erase_range(dump, 0, dump->size);
        if (err != ESP_OK) ESP_LOGE(TAG, "coredump: %s", esp_err_to_name(err));
    }

    ESP_LOGW(TAG, "everything saved is erased, restarting");
    esp_restart();
}

bool factory_reset_start(void)
{
    if (xTaskCreatePinnedToCore(factory_reset_task, "factory_reset", kTaskStack, nullptr,
                                kTaskPrio, nullptr, kTaskCore) == pdPASS)
        return true;
    ESP_LOGE(TAG, "no task, nothing erased");
    return false;
}
