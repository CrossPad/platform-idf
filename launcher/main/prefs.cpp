#include "prefs.h"

#include <string.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "launcher";
static constexpr char kNs[] = "launcher";

EXT_RAM_BSS_ATTR static Prefs s_stored;

void prefs_load(Prefs &p)
{
    p = Prefs{};
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "view", &p.view);
        size_t n = sizeof(p.recent);
        if (nvs_get_str(h, "recent", p.recent, &n) != ESP_OK) p.recent[0] = '\0';
        n = sizeof(p.pads);
        if (nvs_get_str(h, "pads", p.pads, &n) != ESP_OK) p.pads[0] = '\0';
        nvs_close(h);
    }
    s_stored = p;
}

void prefs_save(const Prefs &p)
{
    const bool view = p.view != s_stored.view, recent = strcmp(p.recent, s_stored.recent) != 0,
               pads = strcmp(p.pads, s_stored.pads) != 0;
    if (!view && !recent && !pads) return;
    nvs_handle_t h;
    esp_err_t err = nvs_open(kNs, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        if (view) err = nvs_set_u8(h, "view", p.view);
        if (err == ESP_OK && recent) err = nvs_set_str(h, "recent", p.recent);
        if (err == ESP_OK && pads) err = nvs_set_str(h, "pads", p.pads);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err == ESP_OK) s_stored = p;
    else ESP_LOGW(TAG, "the home screen's choices are not saved: 0x%x", (unsigned)err);
}
