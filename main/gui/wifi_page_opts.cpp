#ifdef USE_LVGL

#include "wifi_page_opts.h"

#include "acct_pair_overlay.h"
#include "cp_account.h"
#include "cp_remote.h"
#include "net_mode.h"
#include "wifi_fallback.h"
#include "wifi_ping.h"

static_assert(WIFI_PAGE_PAIR_ERROR_LEN == CPA_ERROR_LEN, "the page's refusal buffer is cp_account's");
static_assert(WIFI_PAGE_NO_LINK == WIFI_PING_NO_LINK, "the page tells no link from no answer as wifi_ping() does");

static void unlink(void) { cp_account_unlink(); }
static void offer(lv_group_t * group) { wifi_fallback_offer(NET_TAB_WIFI, group); }
static int ping(uint32_t * ms) { return wifi_ping(ms, nullptr); }

static const wifi_page_account_t kAccount = {
    .linked = cp_account_linked,
    .name = cp_account_name,
    .notice = cp_account_notice,
    .pairStart = cp_account_pair_start,
    .pairCancel = cp_account_pair_cancel,
    .unlink = unlink,
    .codeOpen = acct_pair_overlay_open,
    .codeClose = acct_pair_overlay_close,
    .remoteState = cp_remote_state_name,
    .remoteWanted = cp_remote_wanted,
    .remoteRetryNow = cp_remote_retry_now,
};

const wifi_page_opts_t kWifiPageSettings = {
    .holdLease = true, .offerNetworkMode = offer, .ping = ping, .account = &kAccount};
const wifi_page_opts_t kWifiPageNetMode = {
    .holdLease = false, .offerNetworkMode = nullptr, .ping = ping, .account = &kAccount};

#endif // USE_LVGL
