#pragma once

#include "crosspad/led/ILedStrip.hpp"
#include "led_strip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace crosspad {

/**
 * @brief ESP-IDF implementation of ILedStrip using RMT LED strip driver
 *
 * Supports optional pad-index -> physical-LED-index remapping and
 * FreeRTOS mutex for thread-safe lock/unlock.
 */
class EspLedStrip : public ILedStrip {
public:
    struct Config {
        int gpioPin;
        uint16_t ledCount;
        uint32_t rmtResolutionHz = 10 * 1000 * 1000;
        bool useDma = true;
        const uint8_t* padToLedMap = nullptr;  // optional remap table
        uint8_t padCount = 0;                  // entries in remap table
    };

    explicit EspLedStrip(const Config& config);
    ~EspLedStrip() override;

    void begin() override;
    void setPixel(uint16_t idx, RgbColor color) override;
    void refresh() override;

    /// Frames that never reached the strip. Reported by HIL LED_STATE:
    /// a non-zero count means the model was right and the wire was not.
    uint32_t getRefreshFailures() const { return refreshFailures_; }
    /// Frames sent since boot. With coalesced refresh, still at rest and
    /// at most 100 a second under play.
    uint32_t getRefreshes() const { return refreshes_; }
    /// On battery a frame is dimmed as a whole to kBatteryPadsMa
    /// (BatteryLimits.hpp); the frame on the pads is sent again at once.
    void setOnBattery(bool onBattery);
    uint16_t getPixelCount() const override;
    /// The colour last set, by pad. Without the lock: three bytes for a mirror.
    RgbColor getPixel(uint16_t idx) const override;
    void lock() override;
    void unlock() override;

    /// Direct access to underlying handle (escape hatch)
    led_strip_handle_t getHandle() const { return strip_; }

private:
    void writePixel(uint16_t idx, RgbColor color);

    Config config_;
    led_strip_handle_t strip_ = nullptr;
    SemaphoreHandle_t mutex_ = nullptr;
    bool initialized_ = false;
    uint32_t refreshFailures_ = 0;   ///< transmissions that failed twice
    uint32_t refreshes_ = 0;         ///< under the strip lock
    static constexpr uint16_t kKept = 16;
    RgbColor shown_[kKept] = {};
    bool onBattery_ = false;
    uint32_t scale_ = 256;           ///< what the strip's buffer holds, /256
};

} // namespace crosspad

/// Frames that never reached the pad strip on this platform (HIL LED_STATE);
/// with @p refreshes, also the frames sent.
uint32_t esp_led_strip_refresh_failures(uint32_t* refreshes = nullptr);
