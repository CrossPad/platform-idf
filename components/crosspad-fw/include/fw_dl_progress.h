#pragma once
#include <cstdint>

/* A download's byte counters as the 0..100 the views show. One pair of
 * counters serves every download of a boot and a finished one leaves them
 * equal, so a job clears them before it is published as downloading: the card
 * check, the WiFi lease and the catalog fetch all come before its first byte.
 * `Progress` is crosspad::FwDlProgress; a template so that this header needs
 * neither core's downloader nor ArduinoJson in main/tests/test_fw_dl_progress.cpp. */

/* `total` is 0 until the catalog has said how big the package is. `done` goes
 * first: a reader between the two stores sees 0, never the old count against
 * the new size. */
template <typename Progress>
void fw_dl_progress_begin(Progress& p, uint32_t total = 0) {
    p.done.store(0);
    p.total.store(total);
}

struct FwDlBytes {
    uint32_t done, total;   // total 0: not known yet
};

/* Both of the same download, also while the next one begins. */
template <typename Progress>
FwDlBytes fw_dl_progress_bytes(const Progress& p) {
    FwDlBytes b;
    uint32_t total = p.total.load();
    do {
        b.total = total;
        b.done = p.done.load();
        total = p.total.load();
    } while (total != b.total);
    if (b.done > b.total) b.done = b.total;
    return b;
}

inline uint8_t fw_dl_percent(const FwDlBytes& b) {
    constexpr uint32_t kPercent = 100;
    return b.total ? static_cast<uint8_t>(static_cast<uint64_t>(b.done) * kPercent / b.total) : 0;
}

template <typename Progress>
uint8_t fw_dl_progress_percent(const Progress& p) {
    return fw_dl_percent(fw_dl_progress_bytes(p));
}
