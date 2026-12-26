#pragma once
#include <atomic>
#include <cstdint>

#include "crosspad/fw/FwDownloader.hpp"

/* When a user may stop their download, and how core's downloader ends then.
 * Free of ESP-IDF for main/tests/test_fw_dl_cancel.cpp. */

/* Open from the start of a user's download to the step towards the slot. That
 * step and a press of "Cancel" are one decision: whichever comes first wins,
 * so a download said to be cancelled never erases a slot, and one that has
 * begun to never says it can be cancelled. In internal RAM (compare-exchange). */
class FwDlCancel {
public:
    void open() { s_.store(kOpen); }
    /* A user asks. False: there is nothing to stop, or it is too late. */
    bool ask() {
        uint8_t open = kOpen;
        return s_.compare_exchange_strong(open, kAsked) || open == kAsked;
    }
    bool asked() const { return s_.load() == kAsked; }
    /* The slot comes next. False: the user was first. */
    bool close() {
        uint8_t open = kOpen;
        return s_.compare_exchange_strong(open, kClosed) || open == kClosed;
    }
    /* The job is over, whatever became of it. */
    void end() { s_.store(kClosed); }

private:
    static constexpr uint8_t kClosed = 0, kOpen = 1, kAsked = 2;
    std::atomic<uint8_t> s_{kClosed};
};

/* The transport as core's downloader sees it once the user has asked: every
 * transfer ends without a status, which core reads as a lost network -- the
 * bytes on the card stay a .part, .complete is not written, and nothing is
 * taken for a bad signature or SHA, which would block the version. */
class FwCancelHttp final : public crosspad::IHttpStream {
public:
    FwCancelHttp(crosspad::IHttpStream& inner, const FwDlCancel& cancel) : inner_(inner), cancel_(cancel) {}

    bool getBuffer(const char* url, char* buf, size_t cap, size_t* len, crosspad::HttpStreamReply* out) override {
        *out = {};
        *len = 0;
        if (cancel_.asked()) return false;
        const bool ok = inner_.getBuffer(url, buf, cap, len, out);
        if (!cancel_.asked()) return ok;
        *out = {};
        return false;
    }

    bool getStream(const char* url, uint64_t offset, uint64_t expectedTotal, Sink sink, void* ctx, uint8_t* chunk,
                   size_t chunkLen, crosspad::HttpStreamReply* out) override {
        *out = {};
        if (cancel_.asked()) return false;
        Pass pass{sink, ctx, &cancel_};
        return inner_.getStream(url, offset, expectedTotal, through, &pass, chunk, chunkLen, out);
    }

private:
    struct Pass {
        Sink sink;
        void* ctx;
        const FwDlCancel* cancel;
    };
    /* Asked before the bytes are handed on: what is on the card is what was hashed. */
    static bool through(const uint8_t* data, size_t n, void* ctx) {
        const auto* p = static_cast<const Pass*>(ctx);
        return !p->cancel->asked() && p->sink(data, n, p->ctx);
    }

    crosspad::IHttpStream& inner_;
    const FwDlCancel& cancel_;
};
