#include "tr_boot_lock.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define TR_BOOT_CONF  "/etc/tailremote/boot-login.conf"
#define TR_BOOT_DONE  "/run/tailremote/boot-login.done"
#define TR_BOOT_STAMP "tailremote-boot-lock.ok"

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool tr_boot_lock_pending(const char *root, uid_t uid) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s" TR_BOOT_CONF, root ? root : "");
    FILE *f = fopen(path, "re");
    if (!f) return errno != ENOENT && errno != ENOTDIR;

    char line[256];
    bool have_uid = false;
    unsigned long conf_uid = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "UID=", 4) != 0) continue;
        char *end = NULL;
        conf_uid = strtoul(line + 4, &end, 10);
        have_uid = end != line + 4 && (*end == '\n' || *end == '\0');
    }
    fclose(f);
    if (!have_uid) return true;
    if (conf_uid != (unsigned long)uid) return false;

    snprintf(path, sizeof(path), "%s" TR_BOOT_DONE, root ? root : "");
    if (file_exists(path)) return false;
    snprintf(path, sizeof(path), "%s/run/user/%lu/" TR_BOOT_STAMP, root ? root : "",
             (unsigned long)uid);
    return !file_exists(path);
}
