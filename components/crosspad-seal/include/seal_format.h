#pragma once
/* What the bootloader's seal gate (bootloader_components/seal_gate), the
 * firmware (seal.cpp) and tools/fw_sign.py agree on.
 * docs/subsystems/secret-storage.md */
#include <stdint.h>

/* Appended to an official image, right after its SHA-256: ECDSA P-256 (r || s,
 * big endian) over SHA-256(SEAL_IMAGE_DOMAIN || the image's SHA-256). */
#define SEAL_TRAILER_MAGIC   0x47535043u   /* "CPSG" */
#define SEAL_TRAILER_VERSION 1u
#define SEAL_SIG_LEN         64
#define SEAL_IMAGE_DOMAIN    "CrossPad image 1"   /* 16 bytes, no NUL: never the start of a manifest */
#define SEAL_IMAGE_DOMAIN_LEN 16

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint8_t sig[SEAL_SIG_LEN];
} seal_trailer_t;

/* What HMAC-SHA256 with the board's eFuse key is taken over, one per class. */
#define SEAL_KDF_OFFICIAL "CrossPad seal 1 official"
#define SEAL_KDF_OWN      "CrossPad seal 1 own"

#define SEAL_KEY_LEN 32

enum {
    SEAL_CLASS_PLAIN = 0,      /* no eFuse key, or a bootloader without the gate */
    SEAL_CLASS_OFFICIAL = 1,   /* the image carries our signature */
    SEAL_CLASS_OWN = 2,        /* anything else */
};

/* Bootloader -> firmware, in the RTC memory CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC
 * reserves. The gate writes or clears it on every boot, seal_init() clears it. */
#define SEAL_HANDOFF_MAGIC 0x31485043u     /* "CPH1" */

typedef struct {
    uint32_t magic;
    uint32_t cls;
    uint8_t key[SEAL_KEY_LEN];
    uint32_t crc;              /* esp_rom_crc32_le(0, everything before it) */
} seal_handoff_t;

#ifdef __cplusplus
static_assert(sizeof(seal_trailer_t) == 72 && sizeof(seal_handoff_t) == 44, "the layout is a contract");
#else
_Static_assert(sizeof(seal_trailer_t) == 72 && sizeof(seal_handoff_t) == 44, "the layout is a contract");
#endif
