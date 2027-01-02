#pragma once
/* Secrets in NVS that only the kind of firmware that wrote them can read.
 *
 * On a board with a seal key in eFuse the bootloader hands an official (signed)
 * image one key and any other image another one, so each keeps its own records
 * and neither can read the other's. Both run the same way, and switching
 * between them loses nothing. On a board without that key every record is
 * stored plain, as it always was. docs/subsystems/secret-storage.md */
#include <stddef.h>
#include "esp_err.h"
#include "nvs.h"

enum class SealClass : unsigned char { Plain = 0, Official = 1, Own = 2 };

/* First thing in app_main(): takes the key out of RTC memory. No heap, no NVS. */
void seal_init(void);
SealClass seal_class(void);
const char* seal_class_name(void);   // "plain" | "official" | "own"
inline bool seal_active(void) { return seal_class() != SealClass::Plain; }

/* What a sealed record adds to its plain text. */
static constexpr size_t kSealOverhead = 1 + 12 + 16;
/* The longest plain text and the longest key name seal_nvs_set() takes. */
static constexpr size_t kSealPlainMax = 1024;
static constexpr size_t kSealKeyMax = 13;   // NVS allows 15, two are the class suffix

/* nvs_get_blob()/nvs_set_blob()/nvs_erase_key() for this firmware's own record
 * of `key`; `ns` is the namespace `h` was opened with. A record that was written
 * by another class, moved from another key or altered reads as
 * ESP_ERR_INVALID_STATE. set/erase refuse once a restart has begun. */
esp_err_t seal_nvs_get(nvs_handle_t h, const char* ns, const char* key, void* out, size_t* len);
esp_err_t seal_nvs_set(nvs_handle_t h, const char* ns, const char* key, const void* data, size_t len);
esp_err_t seal_nvs_erase(nvs_handle_t h, const char* key);

/* RAM survives a restart, and the next image may be another class: this memory
 * is zeroed by esp_restart(). `p` must live as long as the firmware. A panic's
 * restart runs no handler. */
void seal_wipe_on_restart(void* p, size_t n);
