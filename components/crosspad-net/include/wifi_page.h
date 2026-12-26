#pragma once

/**
 * @file wifi_page.h
 * @brief The WiFi page: WiFi allowed, status, find networks (scan list +
 *        password keyboard), test connection, saved networks (Connect/Forget),
 *        and the crosspad.app account when the firmware has one.
 */

#ifdef USE_LVGL
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

/** Room pairStart() needs for its refusal. */
#define WIFI_PAGE_PAIR_ERROR_LEN 24

/** ping()'s answer when there was no link to send over: -ESP_ERR_WIFI_NOT_CONNECT. */
#define WIFI_PAGE_NO_LINK (-(ESP_ERR_WIFI_BASE + 15))

/** The board's crosspad.app account, for the rows that show it. LVGL thread. */
typedef struct {
    bool (*linked)(void);
    void (*name)(char *out, size_t n);
    bool (*notice)(void);              /* "unlinked - link again" is to be shown */
    bool (*pairStart)(char *refusal, size_t n);
    void (*pairCancel)(void);
    void (*unlink)(void);
    void (*codeOpen)(void);            /* the screen with the pairing code */
    void (*codeClose)(void);
    const char *(*remoteState)(void);  /* remote management */
    bool (*remoteWanted)(void);
    void (*remoteRetryNow)(void);
} wifi_page_account_t;

typedef struct {
    bool holdLease;   /* hold a lease while the page exists; false where the screen around it holds its own */
    /* no_mem on this page's request offers a restart into network mode; null: the note says it failed */
    void (*offerNetworkMode)(lv_group_t *group);
    /* "Test connection", off the LVGL thread, under a lease: the HTTP status,
     * -(esp_err_t) or WIFI_PAGE_NO_LINK; *ms gets the round trip. Null: no such row. */
    int (*ping)(uint32_t *ms);
    const wifi_page_account_t *account;   /* null: no account and no remote management rows */
} wifi_page_opts_t;

/** Build into @p parent (rows added to @p group). LVGL thread; one page at a
 *  time. Everything the page owns goes when @p parent's children are deleted.
 *  @p opts is kept by reference. */
void wifi_page_build(lv_obj_t *parent, lv_group_t *group, const wifi_page_opts_t *opts);

#endif // USE_LVGL
