// SPDX-License-Identifier: GPL-3.0-or-later
// The mount attempts of components/bsp/crosspad/bsp_sdmmc.c over cards that
// fail on one bus and work on another, and what is said of the slot after.
#include <catch2/catch_test_macros.hpp>

#include "sd_fake.h"

#include "bsp_sdmmc.h"

#include <functional>
#include <string>
#include <vector>

namespace {

std::function<esp_err_t(int width, int khz)> s_card;   // what the card in the slot does
std::vector<std::string> s_tried;
sdmmc_card_t s_mounted;

const std::string kFast = "4-bit 40000", kSlow = "4-bit 20000", kNarrow = "1-bit 40000";
using Tried = std::vector<std::string>;

/** One bsp_sdcard_mount_ex() with this card in the slot, unmounted again. */
esp_err_t mountOf(std::function<esp_err_t(int, int)> card, bool thorough, bool &unreadable) {
    s_card = card;
    s_tried.clear();
    const esp_err_t ret = bsp_sdcard_mount_ex(thorough);
    unreadable = bsp_sdcard_unreadable();
    if (ret == ESP_OK) bsp_sdcard_unmount();
    return ret;
}

} // namespace

extern "C" {
esp_err_t esp_vfs_fat_sdmmc_mount(const char *, const sdmmc_host_t *host, const void *slot,
                                  const esp_vfs_fat_sdmmc_mount_config_t *, sdmmc_card_t **out) {
    const int width = static_cast<const sdmmc_slot_config_t *>(slot)->width;
    s_tried.push_back(std::to_string(width) + "-bit " + std::to_string(host->max_freq_khz));
    const esp_err_t ret = s_card(width, host->max_freq_khz);
    if (ret == ESP_OK) *out = &s_mounted;
    return ret;
}
esp_err_t esp_vfs_fat_sdcard_unmount(const char *, sdmmc_card_t *) { return ESP_OK; }
esp_err_t sdmmc_host_init_slot(int, const sdmmc_slot_config_t *) { return ESP_FAIL; }
esp_err_t sdmmc_card_init(const sdmmc_host_t *, sdmmc_card_t *) { return ESP_FAIL; }
esp_err_t sdmmc_host_deinit(void) { return ESP_OK; }
}

TEST_CASE("a good card mounts at the first attempt", "[sd]") {
    bool unreadable = true;
    CHECK(mountOf([](int, int) { return ESP_OK; }, true, unreadable) == ESP_OK);
    CHECK(s_tried == Tried{kFast});
    CHECK_FALSE(unreadable);
}

TEST_CASE("a card whose sectors come garbled on four wires mounts on one", "[sd]") {
    // It answers its commands and passes the init; f_mount() cannot read the
    // boot sector, and that is ESP_FAIL as well.
    const auto card = [](int width, int) { return width == 1 ? ESP_OK : ESP_FAIL; };
    bool unreadable = true;
    CHECK(mountOf(card, true, unreadable) == ESP_OK);
    CHECK(s_tried == Tried{kFast, kSlow, kNarrow});
    CHECK_FALSE(unreadable);

    CHECK(mountOf(card, false, unreadable) == ESP_OK);   // the hotplug probe
    CHECK(s_tried == Tried{kFast, kNarrow});
    CHECK_FALSE(unreadable);
}

TEST_CASE("a card marginal at 40 MHz mounts at 20", "[sd]") {
    bool unreadable = true;
    CHECK(mountOf([](int, int khz) { return khz <= 20000 ? ESP_OK : ESP_FAIL; }, true, unreadable) == ESP_OK);
    CHECK(s_tried == Tried{kFast, kSlow});
    CHECK_FALSE(unreadable);
}

TEST_CASE("a card without a FAT filesystem is unreadable, an empty slot is not", "[sd]") {
    bool unreadable = false;
    CHECK(mountOf([](int, int) { return ESP_FAIL; }, true, unreadable) != ESP_OK);
    CHECK(unreadable);
    CHECK(mountOf([](int, int) { return ESP_ERR_TIMEOUT; }, false, unreadable) != ESP_OK);
    CHECK_FALSE(unreadable);
    // It answered once: something is in the slot.
    CHECK(mountOf([](int width, int) { return width == 1 ? ESP_ERR_TIMEOUT : ESP_FAIL; }, false, unreadable) != ESP_OK);
    CHECK(unreadable);
}
