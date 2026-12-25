/* Direct Network token, cookie, rate limit, unlock throttle and boot gate. */
#include "host/tr_boot_lock.h"
#include "host/tr_direct_auth.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_tokens(void) {
    char a[65], b[65];
    assert(tr_host_generate_direct_token(a, sizeof(a)) == 0);
    assert(tr_host_generate_direct_token(b, sizeof(b)) == 0);
    assert(strlen(a) == 26 && strcmp(a, b) != 0); /* 26 * 5 = 130 bits */
    assert(tr_host_is_generated_direct_token(a) && tr_host_is_strong_direct_token(a));
    char small[26];
    assert(tr_host_generate_direct_token(small, sizeof(small)) != 0);

    assert(!tr_host_is_strong_direct_token("K7M2Q9"));
    assert(!tr_host_is_strong_direct_token("abcdefghijklmnopqrstu")); /* 21 */
    assert(tr_host_is_strong_direct_token("abcdefghijklmnopqrstuv"));
    assert(!tr_host_is_strong_direct_token("abcdefghijklmnopqrstuv;rm"));

    const char *gen = "0123456789ABCDEFGHJKMNPQRS";
    assert(tr_host_direct_token_matches("oi23456789abcdefghjkmnpqrs", gen));
    assert(!tr_host_direct_token_matches("0123456789ABCDEFGHJKMNPQR", gen));
    assert(!tr_host_direct_token_matches("", gen));
    assert(!tr_host_direct_token_matches(gen, ""));
    /* Custom tokens are exact. */
    assert(!tr_host_direct_token_matches("ABCDEFGHIJKLMNOPQRSTUV", "abcdefghijklmnopqrstuv"));

    char url[256];
    tr_host_format_direct_share_url("192.168.1.2", 7444, gen, url, sizeof(url));
    assert(strcmp(url, "http://192.168.1.2:7444/t/0123456789ABCDEFGHJKMNPQRS") == 0);
    tr_host_format_direct_share_url("192.168.1.2", 7444, "abcdefghijklmnopqrstuv", url, sizeof(url));
    assert(strcmp(url, "http://192.168.1.2:7444/?token=abcdefghijklmnopqrstuv") == 0);

    tr_direct_settings_t ds = {0};
    ds.enabled = true;
    strcpy(ds.token, "K7M2Q9");
    assert(tr_direct_settings_retire_weak_token(&ds));
    assert(!ds.enabled && ds.has_enabled && !ds.token[0]);
    ds.enabled = true;
    strcpy(ds.token, gen);
    assert(!tr_direct_settings_retire_weak_token(&ds) && ds.enabled);

    uint8_t key[TR_DIRECT_COOKIE_KEY_BYTES] = {1}, key2[TR_DIRECT_COOKIE_KEY_BYTES] = {2};
    char c1[65], c2[65];
    assert(tr_direct_cookie_derive(key, gen, c1) && strlen(c1) == 64 && !strstr(c1, gen));
    assert(tr_direct_cookie_derive(key, gen, c2) && strcmp(c1, c2) == 0);
    assert(tr_direct_cookie_derive(key2, gen, c2) && strcmp(c1, c2) != 0);
    assert(tr_direct_cookie_derive(key, a, c2) && strcmp(c1, c2) != 0);
    assert(!tr_direct_cookie_derive(key, "", c2) && !c2[0]);
}

static void test_limiter(void) {
    static tr_auth_limiter_t lim;
    uint64_t now = 100000;
    tr_auth_record_success(&lim, "192.168.1.10");

    for (int i = 0; i < TR_AUTH_MAX_FAILS; ++i) {
        assert(tr_auth_retry_after(&lim, "192.168.1.66", now, true) == 0);
        tr_auth_record_failure(&lim, "192.168.1.66", now);
    }
    assert(tr_auth_retry_after(&lim, "192.168.1.66", now, true) > 0);
    assert(tr_auth_retry_after(&lim, "192.168.1.66", now + TR_AUTH_WINDOW_MS, true) == 0);

    /* A new address for every guess runs into the global budget. */
    char ip[64];
    int allowed = 0;
    for (int i = 0; i < 5000; ++i) {
        snprintf(ip, sizeof(ip), "10.%d.%d.%d", i >> 16, (i >> 8) & 255, i & 255);
        if (tr_auth_retry_after(&lim, ip, now, true) != 0) continue;
        allowed++;
        tr_auth_record_failure(&lim, ip, now);
    }
    assert(allowed <= TR_AUTH_GLOBAL_MAX_FAILS);
    /* Flooding did not flush the source that was already blocked. */
    assert(tr_auth_retry_after(&lim, "192.168.1.66", now, true) > 0);
    /* Someone who has signed in, or holds a cookie, is not caught by it. */
    assert(tr_auth_retry_after(&lim, "192.168.1.10", now, true) == 0);
    assert(tr_auth_retry_after(&lim, "192.168.1.11", now, false) == 0);
    assert(tr_auth_retry_after(&lim, "192.168.1.11", now, true) > 0);
    assert(tr_auth_retry_after(&lim, "192.168.1.11", now + TR_AUTH_WINDOW_MS, true) == 0);
    tr_auth_reset(&lim);
    assert(tr_auth_retry_after(&lim, "192.168.1.66", now, true) == 0);
}

static void test_unlock_throttle(void) {
    tr_unlock_throttle_t t = {0};
    uint64_t now = 1000;
    for (int i = 0; i < 4; ++i) {
        tr_unlock_record(&t, false, now);
        assert(!tr_unlock_blocked(&t, now));
    }
    tr_unlock_record(&t, false, now);
    assert(tr_unlock_blocked(&t, now + 59000) && !tr_unlock_blocked(&t, now + 60000));
    uint64_t last = 60000;
    for (int round = 0; round < 10; ++round) {
        for (int i = 0; i < 5; ++i) tr_unlock_record(&t, false, now);
        uint64_t wait = t.blocked_until_ms - now;
        assert(wait >= last && wait <= 3600000);
        last = wait;
    }
    assert(last == 3600000);
    tr_unlock_record(&t, true, now);
    assert(!tr_unlock_blocked(&t, now) && t.failures == 0);
}

static void put(const char *root, const char *rel, const char *content) {
    char path[512];
    snprintf(path, sizeof(path), "%s%s", root, rel);
    for (char *p = path + strlen(root) + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(path, 0700);
            *p = '/';
        }
    }
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs(content, f);
    fclose(f);
}

static void drop(const char *root, const char *rel) {
    char path[512];
    snprintf(path, sizeof(path), "%s%s", root, rel);
    assert(unlink(path) == 0);
}

static void test_boot_gate(void) {
    char root[] = "/tmp/tr-boot-gate-XXXXXX";
    assert(mkdtemp(root) != NULL);
    assert(!tr_boot_lock_pending(root, 1000)); /* boot login not set up */

    put(root, "/etc/tailremote/boot-login.conf", "USER=kim\nUID=1000\nDM=gdm\n");
    assert(tr_boot_lock_pending(root, 1000));
    assert(!tr_boot_lock_pending(root, 1001));

    put(root, "/run/user/1000/tailremote-boot-lock.ok", "ok\n");
    assert(!tr_boot_lock_pending(root, 1000));
    drop(root, "/run/user/1000/tailremote-boot-lock.ok");
    put(root, "/run/tailremote/boot-login.done", "");
    assert(!tr_boot_lock_pending(root, 1000));
    drop(root, "/run/tailremote/boot-login.done");

    /* Unreadable state counts as not locked yet. */
    put(root, "/etc/tailremote/boot-login.conf", "UID=abc\n");
    assert(tr_boot_lock_pending(root, 1000));
    put(root, "/etc/tailremote/boot-login.conf", "");
    assert(tr_boot_lock_pending(root, 1000));
}

int main(void) {
    test_tokens();
    test_limiter();
    test_unlock_throttle();
    test_boot_gate();
    printf("test_direct_auth: PASS\n");
    return 0;
}
