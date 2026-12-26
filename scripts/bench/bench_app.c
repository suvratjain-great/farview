/*
 * The "remote desktop" the benchmark watches: a fullscreen Wayland client that
 * paints a machine-readable counter across the top of the screen.
 *
 *   stdin   "mode idle" | "mode scroll" | "mode static" | "dump <file.ppm>"
 *   stdout  "C <frame> <keys> <realtime_us>"   a new picture was committed
 *           "K <keys> <realtime_us>"           a key press arrived
 *
 * idle    the counter changes every 150-350 ms, like a mostly static desktop
 * scroll  the whole screen scrolls and the counter changes every refresh
 * static  nothing changes until a key is pressed
 *
 * The strip is 40 black or white blocks, most significant bit first:
 * 16 bits frame counter, 16 bits key counter, 8 bits checksum.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "xdg-shell-client-protocol.h"

#define BLOCKS 40
#define BUFS 3

enum mode { MODE_IDLE, MODE_SCROLL, MODE_STATIC };

struct buf {
    struct wl_buffer *wl;
    uint32_t *px;
    int busy;
};

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm_base;
static struct wl_seat *seat;
static struct wl_surface *surface;
static struct buf bufs[BUFS];
static uint32_t *page; /* text-like backdrop, twice the screen height */
static int width, height, configured;
static int want_w = 1280, want_h = 720;
static enum mode mode = MODE_IDLE;
static uint32_t frame_no, key_no;
static int scroll_y;
static int need_paint = 1;
static int frame_pending;

static int64_t clock_us(clockid_t id) {
    struct timespec ts;
    clock_gettime(id, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static uint32_t rnd(void) {
    static uint32_t s = 0x2545f491u;
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

static void make_page(void) {
    int ph = height * 2;
    page = malloc((size_t)width * ph * 4);
    for (size_t i = 0; i < (size_t)width * ph; i++) page[i] = 0xffe8e8e4u;
    /* Rows of 6x10 pseudo glyphs: sharp edges, like a terminal or an editor. */
    for (int row = 0; row + 16 <= height; row += 16) {
        int len = 20 + (int)(rnd() % (width / 9));
        uint32_t ink = (rnd() % 5 == 0) ? 0xff1a4fb0u : 0xff202124u;
        for (int c = 0; c < len && 16 + c * 8 + 6 < width; c++) {
            if (rnd() % 7 == 0) continue;
            uint64_t bits = ((uint64_t)rnd() << 32) | rnd();
            for (int gy = 0; gy < 10; gy++)
                for (int gx = 0; gx < 6; gx++)
                    if ((bits >> (gy * 6 + gx)) & 1) {
                        page[(size_t)(row + 3 + gy) * width + 16 + c * 8 + gx] = ink;
                        page[(size_t)(row + 3 + gy + height) * width + 16 + c * 8 + gx] = ink;
                    }
        }
    }
}

static void buffer_release(void *data, struct wl_buffer *wl) {
    (void)wl;
    ((struct buf *)data)->busy = 0;
}
static const struct wl_buffer_listener buffer_listener = {buffer_release};

static void make_buffers(void) {
    size_t size = (size_t)width * height * 4;
    for (int i = 0; i < BUFS; i++) {
        int fd = memfd_create("fvbench", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, (off_t)size) != 0) exit(1);
        bufs[i].px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
        bufs[i].wl = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4,
                                               WL_SHM_FORMAT_XRGB8888);
        wl_buffer_add_listener(bufs[i].wl, &buffer_listener, &bufs[i]);
        wl_shm_pool_destroy(pool);
        close(fd);
    }
}

static struct buf *free_buffer(void) {
    for (int i = 0; i < BUFS; i++)
        if (!bufs[i].busy) return &bufs[i];
    return NULL;
}

static void draw(uint32_t *px) {
    int bw = width / BLOCKS;
    memcpy(px, page + (size_t)scroll_y * width, (size_t)width * height * 4);
    uint32_t f = frame_no & 0xffffu, k = key_no & 0xffffu;
    uint32_t check = (f ^ (f >> 8) ^ k ^ (k >> 8) ^ 0x5au) & 0xffu;
    uint64_t code = ((uint64_t)f << 24) | ((uint64_t)k << 8) | check;
    for (int y = 0; y < bw; y++) {
        uint32_t *row = px + (size_t)y * width;
        for (int b = 0; b < BLOCKS; b++) {
            uint32_t c = (code >> (BLOCKS - 1 - b)) & 1 ? 0xffffffffu : 0xff000000u;
            for (int x = 0; x < bw; x++) row[b * bw + x] = c;
        }
    }
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)data;
    (void)time;
    wl_callback_destroy(cb);
    frame_pending = 0;
    if (mode == MODE_SCROLL) {
        scroll_y = (scroll_y + 4) % height;
        frame_no++;
        need_paint = 1;
    }
}
static const struct wl_callback_listener frame_listener = {frame_done};

static void paint(struct wl_display *dpy) {
    static enum mode last_mode = MODE_STATIC;
    static int last_scroll = -1;
    struct buf *b = free_buffer();
    if (!b || !configured) return;
    draw(b->px);
    wl_surface_attach(surface, b->wl, 0, 0);
    if (mode != MODE_SCROLL && last_mode != MODE_SCROLL && last_scroll == scroll_y)
        wl_surface_damage_buffer(surface, 0, 0, width, width / BLOCKS);
    else
        wl_surface_damage_buffer(surface, 0, 0, width, height);
    last_mode = mode;
    last_scroll = scroll_y;
    if (mode == MODE_SCROLL && !frame_pending) {
        struct wl_callback *cb = wl_surface_frame(surface);
        wl_callback_add_listener(cb, &frame_listener, NULL);
        frame_pending = 1;
    }
    int64_t t = clock_us(CLOCK_REALTIME);
    wl_surface_commit(surface);
    b->busy = 1;
    wl_display_flush(dpy);
    need_paint = 0;
    printf("C %u %u %lld\n", frame_no & 0xffffu, key_no & 0xffffu, (long long)t);
}

static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size) {
    (void)d; (void)k; (void)fmt; (void)size;
    close(fd);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf,
                     struct wl_array *keys) {
    (void)d; (void)k; (void)s; (void)sf; (void)keys;
}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)k; (void)s; (void)sf;
}
static void kb_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key,
                   uint32_t state) {
    (void)d; (void)k; (void)serial; (void)time; (void)key;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    key_no++;
    need_paint = 1;
    printf("K %u %lld\n", key_no & 0xffffu, (long long)clock_us(CLOCK_REALTIME));
}
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b,
                    uint32_t c, uint32_t g) {
    (void)d; (void)k; (void)s; (void)a; (void)b; (void)c; (void)g;
}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) {
    (void)d; (void)k; (void)r; (void)dl;
}
static const struct wl_keyboard_listener kb_listener = {kb_keymap, kb_enter, kb_leave,
                                                        kb_key, kb_mods, kb_repeat};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
    static struct wl_keyboard *kb;
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kb) {
        kb = wl_seat_get_keyboard(s);
        wl_keyboard_add_listener(kb, &kb_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && kb) {
        wl_keyboard_destroy(kb);
        kb = NULL;
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = {seat_caps, seat_name};

static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) {
    (void)d;
    xdg_wm_base_pong(b, serial);
}
static const struct xdg_wm_base_listener wm_listener = {ping};

static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
    (void)d;
    xdg_surface_ack_configure(xs, serial);
    if (!configured) {
        width = want_w;
        height = want_h;
        make_page();
        make_buffers();
        configured = 1;
        need_paint = 1;
    }
}
static const struct xdg_surface_listener xs_listener = {xs_configure};

static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h,
                          struct wl_array *states) {
    (void)d; (void)t; (void)states;
    if (w > 0 && h > 0 && !configured) {
        want_w = w;
        want_h = h;
    }
}
static void top_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; exit(0); }
static const struct xdg_toplevel_listener top_listener = {
    .configure = top_configure, .close = top_close};

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    (void)d;
    if (!strcmp(iface, wl_compositor_interface.name))
        compositor = wl_registry_bind(r, name, &wl_compositor_interface, v < 4 ? v : 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, wl_seat_interface.name)) {
        seat = wl_registry_bind(r, name, &wl_seat_interface, v < 4 ? v : 4);
        wl_seat_add_listener(seat, &seat_listener, NULL);
    } else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        wm_base = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    }
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_listener = {global, global_remove};

static void command(const char *line) {
    if (!strncmp(line, "mode ", 5)) {
        const char *m = line + 5;
        mode = !strcmp(m, "scroll") ? MODE_SCROLL : !strcmp(m, "static") ? MODE_STATIC : MODE_IDLE;
        if (mode != MODE_SCROLL) scroll_y = 0;
        need_paint = 1;
    } else if (!strncmp(line, "dump ", 5) && configured) {
        uint32_t *px = malloc((size_t)width * height * 4);
        draw(px);
        FILE *f = fopen(line + 5, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", width, height);
            for (size_t i = 0; i < (size_t)width * height; i++) {
                uint8_t rgb[3] = {(uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i]};
                fwrite(rgb, 1, 3, f);
            }
            fclose(f);
        }
        free(px);
        printf("D\n");
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) {
        fprintf(stderr, "bench_app: no Wayland display\n");
        return 1;
    }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_listener, NULL);
    wl_display_roundtrip(dpy);
    if (!compositor || !shm || !wm_base) return 1;
    surface = wl_compositor_create_surface(compositor);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, surface);
    xdg_surface_add_listener(xs, &xs_listener, NULL);
    struct xdg_toplevel *top = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(top, &top_listener, NULL);
    xdg_toplevel_set_app_id(top, "fvbench");
    xdg_toplevel_set_fullscreen(top, NULL);
    wl_surface_commit(surface);

    int64_t next_tick = clock_us(CLOCK_MONOTONIC) + 200000;
    char line[512];
    size_t have = 0;
    for (;;) {
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        if (need_paint) {
            wl_display_cancel_read(dpy);
            paint(dpy);
            while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        }
        wl_display_flush(dpy);
        int64_t now = clock_us(CLOCK_MONOTONIC);
        int timeout = mode == MODE_IDLE ? (int)((next_tick - now + 999) / 1000) : 1000;
        if (timeout < 0) timeout = 0;
        struct pollfd p[2] = {{wl_display_get_fd(dpy), POLLIN, 0}, {0, POLLIN, 0}};
        if (poll(p, 2, timeout) < 0 && errno != EINTR) break;
        if (p[0].revents & POLLIN)
            wl_display_read_events(dpy);
        else
            wl_display_cancel_read(dpy);
        if (wl_display_dispatch_pending(dpy) < 0 || (p[0].revents & (POLLERR | POLLHUP))) break;
        if (p[1].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(0, line + have, sizeof(line) - 1 - have);
            if (n <= 0) break;
            have += (size_t)n;
            line[have] = 0;
            char *nl;
            while ((nl = strchr(line, '\n'))) {
                *nl = 0;
                command(line);
                have -= (size_t)(nl + 1 - line);
                memmove(line, nl + 1, have + 1);
            }
        }
        now = clock_us(CLOCK_MONOTONIC);
        if (mode == MODE_IDLE && now >= next_tick) {
            frame_no++;
            need_paint = 1;
            next_tick = now + 150000 + (int64_t)(rnd() % 200000);
        }
    }
    return 0;
}
