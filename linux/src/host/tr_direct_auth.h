#pragma once

#include "tr_settings.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Direct Network access tokens, session cookies and login rate limiting.
 * Pure functions with no host state so they can be tested on their own. */

#define TR_DIRECT_TOKEN_LEN        26  /* Crockford base32: 130 random bits */
#define TR_DIRECT_TOKEN_MIN_CUSTOM 22  /* shortest accepted --token (URL-safe chars) */
#define TR_DIRECT_TOKEN_MAX        64
#define TR_DIRECT_COOKIE_LEN       64  /* hex HMAC-SHA256 */
#define TR_DIRECT_COOKIE_KEY_BYTES 32

#define TR_DIRECT_PLAINTEXT_WARNING \
    "WARNING: Direct Network is plain HTTP and is NOT encrypted. Anyone on the network path " \
    "can read the access link, and can intercept or take over the session. Use it only on a " \
    "LAN you trust or inside a VPN; never forward the port to the internet."

bool tr_csprng_bytes(uint8_t *buf, size_t len);
bool tr_host_generate_random_hex(char *out, size_t nbytes);

int tr_host_generate_direct_token(char *out, size_t cap);
/* True for tokens in the format tr_host_generate_direct_token() produces. */
bool tr_host_is_generated_direct_token(const char *token);
/* True for a generated token or a long enough URL-safe custom token. */
bool tr_host_is_strong_direct_token(const char *token);
bool tr_host_direct_token_matches(const char *candidate, const char *expected);
void tr_host_format_direct_share_url(const char *ip, uint16_t port, const char *token,
                                     char *out, size_t cap);
/* Settings written by an older build may hold a short passcode. Drops it and
 * turns Direct Network off so it has to be enabled again. Returns true if changed. */
bool tr_direct_settings_retire_weak_token(tr_direct_settings_t *ds);

/* Session cookie: HMAC(key, token). The key never leaves the host, so a cookie
 * guess says nothing about the token, and rotating the token revokes cookies. */
bool tr_direct_cookie_derive(const uint8_t key[TR_DIRECT_COOKIE_KEY_BYTES], const char *token,
                             char out[TR_DIRECT_COOKIE_LEN + 1]);

#define TR_AUTH_MAX_FAILS        5       /* per source address per window */
#define TR_AUTH_GLOBAL_MAX_FAILS 30      /* all untrusted sources per window */
#define TR_AUTH_WINDOW_MS        60000ULL
#define TR_AUTH_TRACK            128     /* > 2 * GLOBAL_MAX + TRUSTED, so never evicted early */
#define TR_AUTH_TRUSTED          16

typedef struct {
    char ip[64];
    int fails;
    uint64_t window_start_ms;
} tr_auth_source_t;

typedef struct {
    tr_auth_source_t sources[TR_AUTH_TRACK];
    char trusted[TR_AUTH_TRUSTED][64]; /* sources that have signed in */
    unsigned trusted_next;
    unsigned global_fails;
    uint64_t global_window_ms;
} tr_auth_limiter_t;

/* Seconds to wait before this source may try again, or 0. A token attempt is
 * also subject to the global budget unless the source has signed in before, so
 * the limit cannot be escaped by changing or flooding source addresses. */
int tr_auth_retry_after(const tr_auth_limiter_t *lim, const char *ip, uint64_t now_ms,
                        bool token_attempt);
void tr_auth_record_failure(tr_auth_limiter_t *lim, const char *ip, uint64_t now_ms);
void tr_auth_record_success(tr_auth_limiter_t *lim, const char *ip);
void tr_auth_reset(tr_auth_limiter_t *lim);

/* Failed remote-unlock passwords: lock out after every 5th failure, doubling
 * from one minute up to one hour, until a correct password. */
typedef struct {
    unsigned failures;
    uint64_t blocked_until_ms;
} tr_unlock_throttle_t;

bool tr_unlock_blocked(const tr_unlock_throttle_t *t, uint64_t now_ms);
void tr_unlock_record(tr_unlock_throttle_t *t, bool correct, uint64_t now_ms);
