/* Screen capture for Xorg: MIT-SHM reads of one monitor, woken by XDamage, with the
 * pointer drawn in from XFixes when the viewer asks for it.
 *
 * Compositing window managers do not report damage for everything they draw, so
 * a quiet screen is still read a few times a second and compared. */

#include "tr_x11_common.h"
#include "capture/tr_capture_internal.h"

#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/dpms.h>

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>
#include <unistd.h>

#define SETTLE_STEPS 6
static const int k_settle_ms[SETTLE_STEPS] = {35, 50, 70, 95, 120, 150};
#define IDLE_POLL_US 100000LL
#define KEEP_AWAKE_US 25000000LL

typedef struct {
    XImage *img;
    XShmSegmentInfo seg;
    bool attached;
} x11_slot_t;

typedef struct {
    Display *dpy;
    Window root;
    tr_display_t mon;
    x11_slot_t slots[TR_BUF_SLOTS];
    Damage damage;
    int damage_event, fixes_event, randr_event;
    bool has_damage, has_fixes, has_randr;
    int pointer_x, pointer_y;
} x11_cap_t;

static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

/* Cursor theme names (CSS and the older X names) to the viewer's shape numbers. */
static uint8_t shape_from_name(const char *name) {
    static const struct { const char *name; uint8_t shape; } map[] = {
        {"none", 1},
        {"text", 2}, {"xterm", 2}, {"ibeam", 2}, {"vertical-text", 2},
        {"pointer", 3}, {"hand", 3}, {"hand1", 3}, {"hand2", 3}, {"pointing_hand", 3},
        {"ew-resize", 4}, {"e-resize", 4}, {"w-resize", 4}, {"col-resize", 4},
        {"sb_h_double_arrow", 4}, {"size_hor", 4}, {"h_double_arrow", 4},
        {"left_side", 4}, {"right_side", 4},
        {"ns-resize", 5}, {"n-resize", 5}, {"s-resize", 5}, {"row-resize", 5},
        {"sb_v_double_arrow", 5}, {"size_ver", 5}, {"v_double_arrow", 5},
        {"top_side", 5}, {"bottom_side", 5},
        {"nwse-resize", 6}, {"nw-resize", 6}, {"se-resize", 6}, {"size_fdiag", 6},
        {"top_left_corner", 6}, {"bottom_right_corner", 6}, {"bd_double_arrow", 6},
        {"nesw-resize", 7}, {"ne-resize", 7}, {"sw-resize", 7}, {"size_bdiag", 7},
        {"top_right_corner", 7}, {"bottom_left_corner", 7}, {"fd_double_arrow", 7},
        {"move", 8}, {"fleur", 8}, {"size_all", 8}, {"all-scroll", 8},
        {"wait", 9}, {"watch", 9},
        {"progress", 10}, {"left_ptr_watch", 10}, {"half-busy", 10},
        {"crosshair", 11}, {"cross", 11}, {"tcross", 11},
        {"not-allowed", 12}, {"crossed_circle", 12}, {"forbidden", 12}, {"no-drop", 12},
        {"grab", 13}, {"openhand", 13},
        {"grabbing", 14}, {"closedhand", 14}, {"dnd-move", 14},
    };
    if (!name) return 0;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (strcasecmp(name, map[i].name) == 0) return map[i].shape;
    return 0;
}

static void slot_free(x11_cap_t *x, tr_capture_t *cap, int i) {
    x11_slot_t *s = &x->slots[i];
    if (s->attached) {
        XShmDetach(x->dpy, &s->seg);
        XSync(x->dpy, False);
    }
    if (s->img) {
        s->img->data = NULL;
        XDestroyImage(s->img);
    }
    if (s->seg.shmaddr && s->seg.shmaddr != (char *)-1) shmdt(s->seg.shmaddr);
    memset(s, 0, sizeof(*s));
    cap->bufs[i].data = NULL;
    cap->bufs[i].size = 0;
    cap->bufs[i].width = cap->bufs[i].height = cap->bufs[i].stride = 0;
}

static bool slot_create(x11_cap_t *x, tr_capture_t *cap, int i) {
    x11_slot_t *s = &x->slots[i];
    int screen = DefaultScreen(x->dpy);
    s->img = XShmCreateImage(x->dpy, DefaultVisual(x->dpy, screen),
                             (unsigned)DefaultDepth(x->dpy, screen), ZPixmap, NULL,
                             &s->seg, (unsigned)x->mon.width, (unsigned)x->mon.height);
    if (!s->img || s->img->bits_per_pixel != 32 || s->img->byte_order != LSBFirst) return false;
    size_t size = (size_t)s->img->bytes_per_line * (size_t)s->img->height;
    s->seg.shmid = shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
    if (s->seg.shmid < 0) return false;
    s->seg.shmaddr = shmat(s->seg.shmid, NULL, 0);
    if (s->seg.shmaddr != (char *)-1) {
        s->img->data = s->seg.shmaddr;
        s->seg.readOnly = False;
        s->attached = XShmAttach(x->dpy, &s->seg) != 0;
        XSync(x->dpy, False);
    }
    /* The segment goes away by itself once both sides have let go of it. */
    shmctl(s->seg.shmid, IPC_RMID, NULL);
    if (!s->attached) return false;

    cap->bufs[i].data = (uint8_t *)s->seg.shmaddr;
    cap->bufs[i].size = size;
    cap->bufs[i].width = (uint32_t)x->mon.width;
    cap->bufs[i].height = (uint32_t)x->mon.height;
    cap->bufs[i].stride = (uint32_t)s->img->bytes_per_line;
    cap->bufs[i].drm_format = TR_DRM_FORMAT_XRGB8888;
    return true;
}

/* Wait until the encoder is done, then drop every buffer. */
static void slots_release(x11_cap_t *x, tr_capture_t *cap) {
    pthread_mutex_lock(&cap->mb_mu);
    cap->mb_has_new = false;
    cap->mb_has_frame = false;
    cap->mb_idx = -1;
    while (cap->worker_idx >= 0 && !cap->mb_stop) pthread_cond_wait(&cap->mb_cv, &cap->mb_mu);
    pthread_mutex_unlock(&cap->mb_mu);
    for (int i = 0; i < TR_BUF_SLOTS; i++) slot_free(x, cap, i);
}

static bool slots_setup(x11_cap_t *x, tr_capture_t *cap) {
    tr_x11_find_display(x->dpy, cap->display_id, &x->mon);
    if (x->mon.width <= 0 || x->mon.height <= 0) return false;
    for (int i = 0; i < TR_BUF_SLOTS; i++) {
        if (!slot_create(x, cap, i)) {
            fprintf(stderr, "[x11] cannot create a shared-memory image\n");
            return false;
        }
    }
    return true;
}

/* Draw the pointer into a captured image. XFixes pixels are premultiplied ARGB,
 * one per unsigned long. */
static void draw_cursor(const x11_cap_t *x, const XFixesCursorImage *c, x11_slot_t *s) {
    int left = c->x - (int)c->xhot - x->mon.x;
    int top = c->y - (int)c->yhot - x->mon.y;
    for (int row = 0; row < (int)c->height; row++) {
        int y = top + row;
        if (y < 0 || y >= s->img->height) continue;
        uint8_t *line = (uint8_t *)s->img->data + (size_t)y * (size_t)s->img->bytes_per_line;
        for (int col = 0; col < (int)c->width; col++) {
            int px = left + col;
            if (px < 0 || px >= s->img->width) continue;
            uint32_t src = (uint32_t)c->pixels[(size_t)row * c->width + (size_t)col];
            uint32_t a = src >> 24;
            if (!a) continue;
            uint8_t *d = line + (size_t)px * 4;
            for (int ch = 0; ch < 3; ch++) {
                uint32_t v = ((src >> (8 * ch)) & 0xffu) + (d[ch] * (255u - a) + 127u) / 255u;
                d[ch] = (uint8_t)(v > 255u ? 255u : v);
            }
        }
    }
}

static bool cursor_invisible(const XFixesCursorImage *c) {
    for (size_t i = 0; i < (size_t)c->width * c->height; i++)
        if ((uint32_t)c->pixels[i] >> 24) return false;
    return true;
}

static void update_shape(x11_cap_t *x, tr_capture_t *cap) {
    XFixesCursorImage *c = XFixesGetCursorImage(x->dpy);
    if (!c) return;
    atomic_store(&cap->x11_cursor_shape, cursor_invisible(c) ? 1 : shape_from_name(c->name));
    XFree(c);
}

/* Read the screen into a free slot and hand it to the encoder if it differs from
 * the last one, or if force is set. */
static bool grab(x11_cap_t *x, tr_capture_t *cap, bool force) {
    pthread_mutex_lock(&cap->mb_mu);
    int idx = -1;
    for (int i = 0; i < TR_BUF_SLOTS; i++) {
        if (i != cap->mb_idx && i != cap->worker_idx) {
            idx = i;
            break;
        }
    }
    int last = cap->mb_has_frame ? cap->mb_idx : -1;
    pthread_mutex_unlock(&cap->mb_mu);
    if (idx < 0) return false;

    x11_slot_t *s = &x->slots[idx];
    if (!XShmGetImage(x->dpy, x->root, s->img, x->mon.x, x->mon.y, AllPlanes)) return false;
    if (x->has_fixes && atomic_load(&cap->show_cursor)) {
        XFixesCursorImage *c = XFixesGetCursorImage(x->dpy);
        if (c) {
            draw_cursor(x, c, s);
            XFree(c);
        }
    }
    if (!force && last >= 0 && cap->bufs[last].size == cap->bufs[idx].size &&
        memcmp(cap->bufs[last].data, cap->bufs[idx].data, cap->bufs[idx].size) == 0) {
        return false;
    }

    pthread_mutex_lock(&cap->mb_mu);
    cap->mb_idx = idx;
    cap->mb_is_dmabuf = false;
    cap->mb_was_flipped = false;
    cap->mb_is_settle = false;
    cap->mb_pts_us = now_us();
    cap->mb_has_frame = true;
    cap->mb_has_new = true;
    pthread_cond_signal(&cap->mb_cv);
    pthread_mutex_unlock(&cap->mb_mu);
    return true;
}

static void wake_screen(Display *dpy) {
    int ev, err;
    if (DPMSQueryExtension(dpy, &ev, &err) && DPMSCapable(dpy)) {
        CARD16 level = DPMSModeOn;
        BOOL enabled = False;
        if (DPMSInfo(dpy, &level, &enabled) && enabled && level != DPMSModeOn)
            DPMSForceLevel(dpy, DPMSModeOn);
    }
    XResetScreenSaver(dpy);
    XFlush(dpy);
}

void *tr_x11_capture_thread(void *arg) {
    tr_capture_t *cap = arg;
    x11_cap_t x;
    memset(&x, 0, sizeof(x));

    x.dpy = tr_x11_open();
    if (!x.dpy || !XShmQueryExtension(x.dpy)) {
        fprintf(stderr, "[x11] cannot capture: %s\n",
                x.dpy ? "the X server has no MIT-SHM" : "cannot open the display");
        if (x.dpy) XCloseDisplay(x.dpy);
        atomic_store(&cap->active, false);
        return NULL;
    }
    x.root = DefaultRootWindow(x.dpy);

    int err, major, minor;
    x.has_damage = XDamageQueryExtension(x.dpy, &x.damage_event, &err) &&
                   XDamageQueryVersion(x.dpy, &major, &minor);
    if (x.has_damage) x.damage = XDamageCreate(x.dpy, x.root, XDamageReportNonEmpty);
    x.has_fixes = XFixesQueryExtension(x.dpy, &x.fixes_event, &err) &&
                  XFixesQueryVersion(x.dpy, &major, &minor);
    if (x.has_fixes) XFixesSelectCursorInput(x.dpy, x.root, XFixesDisplayCursorNotifyMask);
    x.has_randr = XRRQueryExtension(x.dpy, &x.randr_event, &err);
    if (x.has_randr) XRRSelectInput(x.dpy, x.root, RRScreenChangeNotifyMask);

    pthread_mutex_lock(&cap->mb_mu);
    cap->mb_stop = false;
    cap->mb_has_frame = cap->mb_has_new = cap->mb_is_settle = false;
    cap->mb_idx = cap->worker_idx = -1;
    pthread_mutex_unlock(&cap->mb_mu);

    if (!slots_setup(&x, cap) ||
        pthread_create(&cap->worker_thread, NULL, tr_capture_encode_worker, cap) != 0) {
        for (int i = 0; i < TR_BUF_SLOTS; i++) slot_free(&x, cap, i);
        XCloseDisplay(x.dpy);
        atomic_store(&cap->active, false);
        return NULL;
    }
    cap->worker_started = true;
    if (x.has_fixes) update_shape(&x, cap);
    wake_screen(x.dpy);

    bool dirty = true, force = true;
    int settle_left = 0;
    int64_t last_grab = 0, last_emit = 0, last_awake = now_us();

    while (!atomic_load(&cap->stop_req)) {
        bool resized = false;
        while (XPending(x.dpy)) {
            XEvent ev;
            XNextEvent(x.dpy, &ev);
            if (x.has_damage && ev.type == x.damage_event + XDamageNotify) {
                XDamageSubtract(x.dpy, x.damage, None, None);
                dirty = true;
            } else if (x.has_fixes && ev.type == x.fixes_event + XFixesCursorNotify) {
                update_shape(&x, cap);
                /* A new shape has to reach the viewer even if no pixel moved. */
                dirty = force = true;
            } else if (x.has_randr && ev.type == x.randr_event + RRScreenChangeNotify) {
                XRRUpdateConfiguration(&ev);
                resized = true;
            }
        }
        if (resized) {
            slots_release(&x, cap);
            if (!slots_setup(&x, cap)) break;
            tr_capture_invalidate_displays();
            dirty = force = true;
        }
        if (atomic_exchange(&cap->cursor_dirty, false)) dirty = force = true;
        if (atomic_exchange(&cap->settle_req, false)) {
            settle_left = SETTLE_STEPS;
            last_emit = now_us() - (int64_t)k_settle_ms[0] * 1000;
        }

        if (atomic_load(&cap->show_cursor)) {
            Window r, c;
            int rx, ry, wx, wy;
            unsigned mask;
            if (XQueryPointer(x.dpy, x.root, &r, &c, &rx, &ry, &wx, &wy, &mask) &&
                (rx != x.pointer_x || ry != x.pointer_y)) {
                x.pointer_x = rx;
                x.pointer_y = ry;
                dirty = true;
            }
        }

        int fps = atomic_load(&cap->target_fps);
        if (fps <= 0) fps = 60;
        int64_t interval = 1000000LL / fps;
        int64_t t = now_us();

        bool due = (dirty && t - last_grab >= interval - 1000) || t - last_grab >= IDLE_POLL_US;
        if (due) {
            bool sent = grab(&x, cap, force);
            last_grab = t;
            dirty = false;
            if (sent) {
                force = false;
                last_emit = t;
                settle_left = SETTLE_STEPS;
            }
        }

        if (settle_left > 0) {
            int i = SETTLE_STEPS - settle_left;
            if (t - last_emit >= (int64_t)k_settle_ms[i] * 1000) {
                pthread_mutex_lock(&cap->mb_mu);
                if (cap->mb_has_frame && !cap->mb_has_new && cap->worker_idx < 0) {
                    cap->mb_is_settle = true;
                    cap->mb_pts_us = t;
                    cap->mb_has_new = true;
                    pthread_cond_signal(&cap->mb_cv);
                }
                pthread_mutex_unlock(&cap->mb_mu);
                settle_left--;
                last_emit = t;
            }
        }

        if (t - last_awake >= KEEP_AWAKE_US) {
            XResetScreenSaver(x.dpy);
            last_awake = t;
        }

        XFlush(x.dpy);
        /* The pointer has no event without XInput, so look again after one frame. */
        int64_t wait_us = atomic_load(&cap->show_cursor) || dirty ? interval : IDLE_POLL_US;
        if (dirty) wait_us = last_grab + interval - now_us();
        if (settle_left > 0 && wait_us > 10000) wait_us = 10000;
        if (wait_us < 1000) wait_us = 1000;
        if (XPending(x.dpy)) continue;
        struct pollfd fds[2] = {
            {.fd = ConnectionNumber(x.dpy), .events = POLLIN},
            {.fd = cap->wake_fd, .events = POLLIN},
        };
        int rc = poll(fds, 2, (int)((wait_us + 999) / 1000));
        if (rc < 0 && errno != EINTR) break;
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if (rc > 0 && (fds[1].revents & POLLIN)) {
            uint64_t v;
            ssize_t ignored = read(cap->wake_fd, &v, sizeof(v));
            (void)ignored;
        }
    }

    tr_capture_stop_encode_worker(cap);
    for (int i = 0; i < TR_BUF_SLOTS; i++) slot_free(&x, cap, i);
    if (x.has_damage) XDamageDestroy(x.dpy, x.damage);
    XCloseDisplay(x.dpy);
    atomic_store(&cap->active, false);
    return NULL;
}
