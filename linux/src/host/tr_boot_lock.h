#pragma once

#include <stdbool.h>
#include <sys/types.h>

/* True while "log in at boot, then lock" (tailremote-boot-login) is configured
 * for this user and the lock of this boot's session has not been confirmed.
 * The host refuses viewers while this holds. Anything unreadable or malformed
 * counts as pending. root is "" outside tests. */
bool tr_boot_lock_pending(const char *root, uid_t uid);
