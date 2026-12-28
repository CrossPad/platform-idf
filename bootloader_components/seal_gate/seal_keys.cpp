/* The release keys as the bootloader's verifier wants them: the last 64 bytes
 * of a P-256 SubjectPublicKeyInfo are the point, x || y. */
#include "fw_sign_pubkey.h"

static constexpr size_t kPointLen = 64;

extern "C" const uint8_t* seal_release_key(int i) {
    if (i < 0 || i >= FW_SIGN_KEY_COUNT) return nullptr;
    const FwSignKey& k = kFwSignKeys[i];
    return k.der + (k.len - kPointLen);
}
