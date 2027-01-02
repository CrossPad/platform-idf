#pragma once
#include "crosspad/fw/FwCatalog.hpp"
#include "crosspad/fw/FwDownloader.hpp"
#include "fw_dl_cancel.h"

/* One catalog version -> /sdcard/crosspad/firmware/<kit>-<version>/ (spec §3):
 * crosspad::FwDownloader on the board's card, HTTP, SHA-256 accelerator and
 * the keys in components/crosspad-fw/fw_sign_pubkey.h. A bad signature or a second SHA mismatch
 * blocks the version until reboot. Blocking, SD- and network-heavy: the
 * updater's job task only. */

using FwDlResult = crosspad::FwDlResult;
using FwDlProgress = crosspad::FwDlProgress;
/* "ok" "no_card" "card_full" "network" "http" "signature" "mismatch" "sha" "io" "blocked" "no_mem" */
inline const char* fw_dl_result_name(FwDlResult r) { return crosspad::fwDlResultName(r); }

/* slotA / slotB: the package names in the two slots, which the cleanup keeps.
 * Every name taken from the catalog (kit, version, tag, file names) is checked
 * before it reaches a path or a URL; one that fails is Mismatch. Once `cancel`
 * is asked it ends as Network (or as Ok, when the last byte was in already),
 * once the request in flight has ended, which on a dead network takes its timeouts. */
class FwHttpKeep;   // fw_http.h: the connection every file comes over

FwDlResult fw_download_run(const char* baseUrl, const char* kit, const crosspad::FwCatalogVersion& v,
                           FwDlProgress& progress, const char* slotA, const char* slotB, const FwDlCancel& cancel,
                           FwHttpKeep& keep);

/* .complete is there and the manifest on the card still verifies and matches. */
bool fw_download_verify_on_card(const char* kit, const char* version);

bool fw_download_blocked(const char* kit, const char* version);
