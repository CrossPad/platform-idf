// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file usb_transfer_state.h
 * @brief What the host has done with the USB drive, and the state that makes.
 *
 * The part of main/usb_transfer.cpp that is pure rule, free of ESP and
 * TinyUSB includes so main/tests/test_usb_transfer_state.cpp can build it.
 * The MSC callbacks (TinyUSB task) write, the LVGL timer and the CDC loop
 * read; every field is an atomic and none depends on another being current.
 */
#pragma once

#include <atomic>
#include <cstdint>

#include "usb_transfer.h"

class UsbDriveActivity {
public:
    /** A write this recent means the host may still have more on the way. */
    static constexpr int64_t kBusyUs = 2 * 1000 * 1000;

    /**
     * START STOP UNIT. An eject takes the medium out of the drive, as a card
     * reader's does, until the host loads it or comes back (onConfigured).
     * A host goes on reading a drive it ejected for as long as the medium
     * answers — Linux re-reads the partition table within the second — so
     * "ejected" is only true of a drive that refuses.
     */
    void onStartStop(bool start, bool loadEject)
    {
        if (start) hostIsBack();
        else if (loadEject) m_ejected.store(true, std::memory_order_relaxed);
    }

    /**
     * The host configured the device: a cable plugged in again, a wake from
     * sleep, a port power cycle. The medium is back in the drive for it.
     * Losing the configuration is no such sign — a host that ejects and then
     * powers the port off does exactly that, and the drive stays ejected.
     */
    void onConfigured() { hostIsBack(); }

    void onRead(uint32_t sectors)
    {
        m_readSectors.fetch_add(sectors, std::memory_order_relaxed);
    }

    void onWrite(uint32_t sectors, int64_t nowUs)
    {
        m_writeSectors.fetch_add(sectors, std::memory_order_relaxed);
        m_lastWriteUs.store(nowUs, std::memory_order_relaxed);
    }

    /** False from an eject on: TEST UNIT READY, READ and WRITE must refuse. */
    bool mediumPresent() const { return !m_ejected.load(std::memory_order_relaxed); }

    uint32_t readSectors() const { return m_readSectors.load(std::memory_order_relaxed); }
    uint32_t writeSectors() const { return m_writeSectors.load(std::memory_order_relaxed); }

    usb_transfer_state_t state(bool cardPresent, bool configured, int64_t nowUs) const
    {
        const uint32_t read = readSectors();
        const uint32_t written = writeSectors();
        if (!cardPresent) return USB_TRANSFER_NO_CARD;
        if (!mediumPresent()) return USB_TRANSFER_EJECTED;
        /* The timestamp starts at zero, so "no write yet" has to be excluded
         * explicitly or the first two seconds of every boot read as busy. */
        if (written && nowUs - m_lastWriteUs.load(std::memory_order_relaxed) < kBusyUs)
            return USB_TRANSFER_BUSY;
        if (configured && (read || written)) return USB_TRANSFER_MOUNTED;
        return USB_TRANSFER_WAITING;
    }

private:
    void hostIsBack() { m_ejected.store(false, std::memory_order_relaxed); }

    /* Sectors rather than bytes so the counters stay 32-bit and lock-free. */
    std::atomic<uint32_t> m_readSectors{0};
    std::atomic<uint32_t> m_writeSectors{0};
    std::atomic<int64_t>  m_lastWriteUs{0};
    std::atomic<bool>     m_ejected{false};
};
