#pragma once
#include <cstdint>
#include <mutex>

namespace crosspad {
/* Who may use the BLE control service. A peer gets nothing until a person at
 * the device allows it, and the answer holds for that one connection: without
 * bonding an address proves nothing, so it is not remembered past the link.
 * request() runs on the main loop, answer() on the LVGL thread. */
class BleControlGate {
public:
    enum class State : uint8_t {
        Ask,      ///< put the question on the screen; returned once per connection
        Waiting,  ///< the question is up
        Allowed,
        Denied,
    };
    enum class Answer : uint8_t { Allow, Deny, None };  ///< None: timed out, or nothing to ask on

    /// After a Deny no peer raises the question again for this long.
    static constexpr uint32_t kQuietAfterDenyMs = 60000;

    State request(uint32_t connection, uint32_t nowMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (known_ && connection_ == connection) return state_;
        known_ = true;
        connection_ = connection;
        if (quiet_ && nowMs - deniedAtMs_ < kQuietAfterDenyMs) return state_ = State::Denied;
        quiet_ = false;
        state_ = State::Waiting;
        return State::Ask;
    }

    /// An answer to a question about an earlier connection changes nothing
    /// for the current one.
    void answer(uint32_t connection, Answer answer, uint32_t nowMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (answer == Answer::Deny) { quiet_ = true; deniedAtMs_ = nowMs; }
        if (!known_ || connection_ != connection || state_ != State::Waiting) return;
        state_ = answer == Answer::Allow ? State::Allowed : State::Denied;
    }

private:
    std::mutex mutex_;
    uint32_t connection_ = 0;
    uint32_t deniedAtMs_ = 0;
    State state_ = State::Denied;
    bool known_ = false;
    bool quiet_ = false;
};
}
