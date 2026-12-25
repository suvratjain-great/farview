#include "tr_direct_auth.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <stdio.h>
#include <string.h>
#ifdef __linux__
#include <sys/random.h>
#endif
#include <unistd.h>

static const char TR_CROCKFORD_ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

bool tr_csprng_bytes(uint8_t *buf, size_t len) {
    size_t got = 0;
#ifdef __linux__
    while (got < len) {
        ssize_t r = getrandom(buf + got, len - got, 0);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == ENOSYS) break;
        return false;
    }
    if (got == len) return true;
#endif
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

static void hex_encode(const uint8_t *in, size_t n, char *out) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        out[i * 2]     = hex[in[i] >> 4];
        out[i * 2 + 1] = hex[in[i] & 0xF];
    }
    out[n * 2] = '\0';
}

bool tr_host_generate_random_hex(char *out, size_t nbytes) {
    uint8_t raw[32];
    if (!out || nbytes == 0 || nbytes > sizeof(raw) || !tr_csprng_bytes(raw, nbytes)) {
        if (out) out[0] = '\0';
        return false;
    }
    hex_encode(raw, nbytes, out);
    return true;
}

int tr_host_generate_direct_token(char *out, size_t cap) {
    uint8_t raw[TR_DIRECT_TOKEN_LEN];
    if (!out || cap < TR_DIRECT_TOKEN_LEN + 1 || !tr_csprng_bytes(raw, sizeof(raw))) {
        if (out && cap > 0) memset(out, 0, cap);
        return -1;
    }
    for (size_t i = 0; i < TR_DIRECT_TOKEN_LEN; ++i) {
        out[i] = TR_CROCKFORD_ALPHABET[raw[i] & 31];
    }
    out[TR_DIRECT_TOKEN_LEN] = '\0';
    return 0;
}

bool tr_host_is_generated_direct_token(const char *token) {
    if (!token || strlen(token) != TR_DIRECT_TOKEN_LEN) return false;
    return strspn(token, TR_CROCKFORD_ALPHABET) == TR_DIRECT_TOKEN_LEN;
}

bool tr_host_is_strong_direct_token(const char *token) {
    if (!token) return false;
    size_t len = strlen(token);
    if (len < TR_DIRECT_TOKEN_MIN_CUSTOM || len > TR_DIRECT_TOKEN_MAX) return false;
    return strspn(token, "0123456789abcdefghijklmnopqrstuvwxyz"
                         "ABCDEFGHIJKLMNOPQRSTUVWXYZ-_") == len;
}

static bool const_time_eq(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    size_t maxl = la > lb ? la : lb;
    volatile uint8_t diff = (uint8_t)(la != lb);
    for (size_t i = 0; i < maxl; ++i) {
        uint8_t ca = i < la ? (uint8_t)a[i] : 0;
        uint8_t cb = i < lb ? (uint8_t)b[i] : 0;
        diff |= (uint8_t)(ca ^ cb);
    }
    return diff == 0 && la > 0;
}

bool tr_host_direct_token_matches(const char *candidate, const char *expected) {
    if (!candidate || !expected || !expected[0]) return false;
    if (!tr_host_is_generated_direct_token(expected)) {
        return const_time_eq(candidate, expected);
    }
    /* Generated tokens may be typed by hand: ignore case, spacing and look-alikes. */
    char norm[64];
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)candidate; *p; ++p) {
        unsigned char c = *p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '-') continue;
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
        if (c == 'O') c = '0';
        else if (c == 'I' || c == 'L') c = '1';
        if (n + 1 >= sizeof(norm)) return false;
        norm[n++] = (char)c;
    }
    norm[n] = '\0';
    return const_time_eq(norm, expected);
}

void tr_host_format_direct_share_url(const char *ip, uint16_t port, const char *token,
                                     char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (tr_host_is_generated_direct_token(token)) {
        snprintf(out, cap, "http://%s:%u/t/%s", ip, (unsigned)port, token);
    } else {
        snprintf(out, cap, "http://%s:%u/?token=%s", ip, (unsigned)port, token);
    }
}

bool tr_direct_settings_retire_weak_token(tr_direct_settings_t *ds) {
    if (!ds || !ds->token[0] || tr_host_is_strong_direct_token(ds->token)) return false;
    memset(ds->token, 0, sizeof(ds->token));
    ds->enabled = false;
    ds->has_enabled = true;
    return true;
}

bool tr_direct_cookie_derive(const uint8_t key[TR_DIRECT_COOKIE_KEY_BYTES], const char *token,
                             char out[TR_DIRECT_COOKIE_LEN + 1]) {
    static const char label[] = "tailremote-direct-cookie-v1:";
    uint8_t msg[sizeof(label) + TR_DIRECT_TOKEN_MAX + 1];
    size_t tlen = token ? strlen(token) : 0;
    if (!key || !out || tlen == 0 || tlen > TR_DIRECT_TOKEN_MAX) {
        if (out) out[0] = '\0';
        return false;
    }
    memcpy(msg, label, sizeof(label) - 1);
    memcpy(msg + sizeof(label) - 1, token, tlen);
    uint8_t mac[EVP_MAX_MD_SIZE];
    unsigned int mac_len = 0;
    if (!HMAC(EVP_sha256(), key, TR_DIRECT_COOKIE_KEY_BYTES, msg, sizeof(label) - 1 + tlen,
              mac, &mac_len) || mac_len != TR_DIRECT_COOKIE_LEN / 2) {
        out[0] = '\0';
        return false;
    }
    hex_encode(mac, mac_len, out);
    return true;
}

static bool auth_is_trusted(const tr_auth_limiter_t *lim, const char *ip) {
    for (int i = 0; i < TR_AUTH_TRUSTED; ++i) {
        if (lim->trusted[i][0] && strcmp(lim->trusted[i], ip) == 0) return true;
    }
    return false;
}

static int auth_wait_seconds(uint64_t window_start, uint64_t now) {
    uint64_t elapsed = now - window_start;
    uint64_t rem = elapsed < TR_AUTH_WINDOW_MS ? TR_AUTH_WINDOW_MS - elapsed : 1000ULL;
    int s = (int)((rem + 999ULL) / 1000ULL);
    return s > 60 ? 60 : s;
}

int tr_auth_retry_after(const tr_auth_limiter_t *lim, const char *ip, uint64_t now_ms,
                        bool token_attempt) {
    for (int i = 0; i < TR_AUTH_TRACK; ++i) {
        const tr_auth_source_t *e = &lim->sources[i];
        if (e->ip[0] && strcmp(e->ip, ip) == 0) {
            if (now_ms - e->window_start_ms < TR_AUTH_WINDOW_MS && e->fails >= TR_AUTH_MAX_FAILS) {
                return auth_wait_seconds(e->window_start_ms, now_ms);
            }
            break;
        }
    }
    if (token_attempt && lim->global_fails >= TR_AUTH_GLOBAL_MAX_FAILS &&
        now_ms - lim->global_window_ms < TR_AUTH_WINDOW_MS && !auth_is_trusted(lim, ip)) {
        return auth_wait_seconds(lim->global_window_ms, now_ms);
    }
    return 0;
}

void tr_auth_record_failure(tr_auth_limiter_t *lim, const char *ip, uint64_t now_ms) {
    if (lim->global_fails == 0 || now_ms - lim->global_window_ms >= TR_AUTH_WINDOW_MS) {
        lim->global_window_ms = now_ms;
        lim->global_fails = 0;
    }
    bool over_budget = lim->global_fails >= TR_AUTH_GLOBAL_MAX_FAILS;
    if (!over_budget) lim->global_fails++;

    tr_auth_source_t *slot = NULL, *oldest = &lim->sources[0];
    for (int i = 0; i < TR_AUTH_TRACK; ++i) {
        tr_auth_source_t *e = &lim->sources[i];
        bool live = e->ip[0] && now_ms - e->window_start_ms < TR_AUTH_WINDOW_MS;
        if (live && strcmp(e->ip, ip) == 0) {
            e->fails++;
            return;
        }
        if (!live && !slot) slot = e;
        if (e->window_start_ms < oldest->window_start_ms) oldest = e;
    }
    /* Past the global budget new sources are refused anyway: do not let them
     * push tracked sources out of the table. */
    if (over_budget && !auth_is_trusted(lim, ip)) return;
    if (!slot) slot = oldest;
    snprintf(slot->ip, sizeof(slot->ip), "%s", ip);
    slot->fails = 1;
    slot->window_start_ms = now_ms;
}

void tr_auth_record_success(tr_auth_limiter_t *lim, const char *ip) {
    for (int i = 0; i < TR_AUTH_TRACK; ++i) {
        if (lim->sources[i].ip[0] && strcmp(lim->sources[i].ip, ip) == 0) {
            lim->sources[i].ip[0] = '\0';
            lim->sources[i].fails = 0;
            break;
        }
    }
    if (!auth_is_trusted(lim, ip)) {
        snprintf(lim->trusted[lim->trusted_next], sizeof(lim->trusted[0]), "%s", ip);
        lim->trusted_next = (lim->trusted_next + 1) % TR_AUTH_TRUSTED;
    }
}

void tr_auth_reset(tr_auth_limiter_t *lim) {
    memset(lim, 0, sizeof(*lim));
}

bool tr_unlock_blocked(const tr_unlock_throttle_t *t, uint64_t now_ms) {
    return now_ms < t->blocked_until_ms;
}

void tr_unlock_record(tr_unlock_throttle_t *t, bool correct, uint64_t now_ms) {
    if (correct) {
        t->failures = 0;
        t->blocked_until_ms = 0;
        return;
    }
    t->failures++;
    if (t->failures % 5 != 0) return;
    unsigned step = t->failures / 5 - 1;
    uint64_t wait_ms = step >= 6 ? 3600000ULL : (60000ULL << step);
    if (wait_ms > 3600000ULL) wait_ms = 3600000ULL;
    t->blocked_until_ms = now_ms + wait_ms;
}
