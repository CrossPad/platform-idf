#pragma once
#include <atomic>

/* When a boot's settings reach flash. NVS is one for both slots: what a trial
 * firmware writes there is what the firmware the bootloader goes back to
 * would find. So a trial writes nothing until it confirms itself, whether it
 * brought settings along or not.
 *
 * An import also has the `pending` key of the switch that brought it, which
 * makes the next boot import again: it goes only once the import is on flash.
 *
 * `Board` is what fw_slots.cpp does for real and main/tests/test_switch_settings.cpp
 * with an NVS in memory:
 *   hold(bool)       settings writes stay in RAM while held
 *   flush() -> bool  write them now; true when none is left
 *   lock(), unlock() what a switch is requested under
 *   erasePending() -> bool */
template <typename Board>
class SwitchSettings {
public:
    /* Before the first settings write of the boot. */
    static void boot(bool onTrial) { if (onTrial) Board::hold(true); }

    /* The image has confirmed itself. */
    static void confirmed() { Board::hold(false); }

    /* `pending` named this firmware and its settings were imported. */
    void imported() { owed_.store(true); }

    /* Under the lock: a new switch has written its own `pending`. */
    void switched() { owed_.store(false); }

    /* Never on a trial. False: not all of it is on flash, call again. */
    bool settle()
    {
        const bool written = Board::flush();
        if (!owed_.load()) return true;
        if (!written) return false;
        /* Not held during the flush: a switch reads the card under it. */
        Board::lock();
        const bool done = !owed_.load() || Board::erasePending();
        if (done) owed_.store(false);
        Board::unlock();
        return done;
    }

private:
    std::atomic<bool> owed_{false};
};
