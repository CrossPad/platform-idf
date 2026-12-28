#include "include/msc_card_io.h"

#include <algorithm>
#include <atomic>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"
#include "soc/soc_caps.h"

static const char *TAG = "msc_card_io";

namespace {

constexpr uint32_t kSector     = 512;
#if SOC_SDMMC_PSRAM_DMA_CAPABLE
/* ESP32-P4: at high speed the card is the limit, and it wants long runs.
 * 128 kB of PSRAM, aligned to the cache line both DMAs need. */
constexpr uint32_t kRunSectors = 64;
constexpr uint32_t kRuns       = 2;
constexpr uint32_t kRunCaps    = MALLOC_CAP_SPIRAM | MALLOC_CAP_CACHE_ALIGNED;
#else
/* ESP32-S3: 48 kB of internal RAM, only in transfer mode, where the engines
 * and the radios that need it never start. */
constexpr uint32_t kRunSectors = 32;
constexpr uint32_t kRuns       = 3;
constexpr uint32_t kRunCaps    = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
#endif
static_assert(kRunSectors * kSector <= UINT16_MAX, "the USB driver counts a transfer in 16 bits");
static_assert(128 % kRunSectors == 0, "Windows moves files in commands of 128 sectors");
/* Leaves out the RTC memory the heap also hands out as internal. On a P4 short
 * of RAM the stack the heap gave, almost certainly from there, made every card
 * call 0.6-0.9 ms longer than one in main RAM. */
constexpr uint32_t kStackCaps  = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
/* A read this long is most likely followed by the next one. */
constexpr uint32_t kStreamBytes = 64 * 1024;
/* The SD driver gives a write 5 s and then 5 s to go idle; one that fails can
 * take a little longer still, see give_up(). */
#ifndef MSC_CARD_WAIT_MS
#define MSC_CARD_WAIT_MS 12000
#endif
constexpr TickType_t kCardWait = pdMS_TO_TICKS(MSC_CARD_WAIT_MS);

struct Run {
    uint8_t *data;
    uint32_t lba;
    uint32_t sectors;
    bool     write;
    esp_err_t err;
};

sdmmc_card_t *s_card;
msc_set_buffer_fn s_setBuffer;
bool          s_ready;           /* false: the plain path */
Run           s_run[kRuns];
QueueHandle_t s_todo;            /* Run* for the card task */
QueueHandle_t s_done;            /* Run* it has finished with, oldest first */
Run          *s_free[kRuns];
uint32_t      s_freeCount;
uint32_t      s_inFlight;
Run          *s_usb;             /* the run USB fills or sends, null once it is the card's */
std::atomic<bool> s_stalled;     /* the card is late with a run: what is queued is dropped */
esp_err_t     s_err;             /* the first failed write of this command */

uint32_t      s_nextRead;        /* the sector the oldest run in flight starts at */
uint32_t      s_nextFetch;       /* first sector not asked for yet */
bool          s_reading;         /* what is in flight are reads from s_nextRead on */

void card_task(void *)
{
    Run *r;
    for (;;) {
        if (xQueueReceive(s_todo, &r, portMAX_DELAY) != pdTRUE) continue;
        r->err = s_stalled ? ESP_ERR_TIMEOUT
               : r->write  ? sdmmc_write_sectors(s_card, r->data, r->lba, r->sectors)
                           : sdmmc_read_sectors(s_card, r->data, r->lba, r->sectors);
        xQueueSend(s_done, &r, portMAX_DELAY);
    }
}

void submit(Run *r)
{
    ++s_inFlight;
    xQueueSend(s_todo, &r, portMAX_DELAY);   /* as long as there are runs: never full */
}

/* The oldest run handed to the card, back from it. */
Run *collect()
{
    Run *r = nullptr;
    if (!s_inFlight || xQueueReceive(s_done, &r, kCardWait) != pdTRUE) return nullptr;
    --s_inFlight;
    if (r->write && r->err != ESP_OK && s_err == ESP_OK) s_err = r->err;
    return r;
}

void release(Run *r) { s_free[s_freeCount++] = r; }

bool drain()
{
    while (s_inFlight) {
        Run *r = collect();
        if (!r) return false;
        release(r);
    }
    return true;
}

void attach(Run *r)
{
    s_usb = r;
    s_setBuffer(r->data, (uint16_t)(kRunSectors * kSector));
}

/* The card is late with a run, and may still carry it out. The command fails,
 * the runs behind it are dropped, and nothing reaches the card until they are
 * all back: an old write must not land on top of a newer one. */
esp_err_t give_up()
{
    ESP_LOGE(TAG, "The card stopped answering");
    s_stalled = true;
    s_setBuffer(nullptr, 0);
    return ESP_ERR_TIMEOUT;
}

/* True once every run is back from a card that was late. Never waits. */
bool recover()
{
    Run *r;
    while (s_inFlight && xQueueReceive(s_done, &r, 0) == pdTRUE) {
        --s_inFlight;
        release(r);
    }
    if (s_inFlight) return false;
    ESP_LOGW(TAG, "The card answers again");
    s_stalled = false;
    s_reading = false;
    s_err     = ESP_OK;
    attach(s_usb ? s_usb : s_free[--s_freeCount]);
    return true;
}

void fetch_until(uint32_t end)
{
    while (s_freeCount && s_nextFetch < end) {
        Run *r = s_free[--s_freeCount];
        r->write   = false;
        r->lba     = s_nextFetch;
        r->sectors = std::min(kRunSectors, end - s_nextFetch);
        s_nextFetch += r->sectors;
        submit(r);
    }
}

} // namespace

esp_err_t msc_card_io_start(sdmmc_card_t *card, msc_set_buffer_fn setBuffer)
{
    s_card = card;
    s_setBuffer = setBuffer;
    if (card->csd.sector_size != (int)kSector) return ESP_ERR_NOT_SUPPORTED;
    s_todo = xQueueCreate(kRuns, sizeof(Run *));
    s_done = xQueueCreate(kRuns, sizeof(Run *));
    bool room = s_todo && s_done;
    for (uint32_t i = 0; room && i < kRuns; ++i) {
        s_run[i].data = (uint8_t *)heap_caps_malloc(kRunSectors * kSector, kRunCaps);
        room = s_run[i].data != nullptr;
    }
    /* Below the TinyUSB task and on its core: USB comes first, and the card
     * works in the gaps. */
    if (!room || xTaskCreatePinnedToCoreWithCaps(card_task, "msc_card", 4096, nullptr, 4, nullptr, 1, kStackCaps) != pdPASS) {
        ESP_LOGW(TAG, "No room for the card task, plain transfers");
        for (Run &r : s_run) { heap_caps_free(r.data); r.data = nullptr; }
        if (s_todo) vQueueDelete(s_todo);
        if (s_done) vQueueDelete(s_done);
        return ESP_ERR_NO_MEM;
    }
    for (uint32_t i = 1; i < kRuns; ++i) release(&s_run[i]);
    attach(&s_run[0]);
    s_ready = true;
    return ESP_OK;
}

esp_err_t msc_card_io_write(uint32_t lba, const void *src, uint32_t sectors, uint32_t done, uint32_t total)
{
    if (!s_ready) return sdmmc_write_sectors(s_card, src, lba, sectors);
    if (s_stalled) {
        if (!recover()) return ESP_ERR_TIMEOUT;
        memcpy(s_usb->data, src, sectors * kSector);   /* it came in the driver's own buffer */
    }
    if (done == 0) {
        if (!drain()) return give_up();
        s_reading = false;
        s_err = ESP_OK;
    }
    s_usb->write   = true;
    s_usb->lba     = lba;
    s_usb->sectors = sectors;
    submit(s_usb);
    s_usb = nullptr;

    /* USB fills the next run while the card takes this one; the last piece
     * waits for all of them. */
    if (done + sectors * kSector >= total && !drain()) return give_up();
    if (!s_freeCount) {
        Run *r = collect();
        if (!r) return give_up();
        release(r);
    }
    attach(s_free[--s_freeCount]);
    return s_err;
}

esp_err_t msc_card_io_read(uint32_t lba, void *dst, uint32_t sectors, uint32_t done, uint32_t total)
{
    if (!s_ready) return sdmmc_read_sectors(s_card, dst, lba, sectors);
    if (s_stalled && !recover()) return ESP_ERR_TIMEOUT;
    const uint32_t end = lba + (total - done) / kSector;
    if (done == 0 && !(s_reading && lba == s_nextRead)) {
        if (!drain()) return give_up();
        s_nextFetch = lba;
        s_reading   = true;
    }
    fetch_until(end);

    Run *r = collect();
    if (!r) return give_up();
    release(s_usb);              /* its data has left */
    attach(r);
    s_nextRead = r->lba + r->sectors;
    if (r->err != ESP_OK || r->lba != lba || r->sectors < sectors) {
        s_reading = false;       /* what is ahead of this one is dropped */
        return r->err != ESP_OK ? r->err : ESP_ERR_INVALID_STATE;
    }
    /* What follows a long read is fetched while its status and the next command
     * are on the wire. A command for anything else drops it. */
    fetch_until(total >= kStreamBytes ? (uint32_t)s_card->csd.capacity : end);
    return ESP_OK;
}
