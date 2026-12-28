#include "tr_x11_common.h"

#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TR_X11_MAX_MONITORS 16

bool tr_x11_session(void) {
    const char *wayland = getenv("WAYLAND_DISPLAY");
    const char *type = getenv("XDG_SESSION_TYPE");
    const char *display = getenv("DISPLAY");
    if (wayland && wayland[0]) return false;
    if (type && strcmp(type, "wayland") == 0) return false;
    return display && display[0];
}

/* Xlib's default handler exits. A monitor can change between asking for its size
 * and reading its pixels, and that must not end the host. */
static int on_x_error(Display *dpy, XErrorEvent *e) {
    char text[128] = {0};
    XGetErrorText(dpy, e->error_code, text, sizeof(text));
    fprintf(stderr, "[x11] %s (request %u.%u)\n", text,
            (unsigned)e->request_code, (unsigned)e->minor_code);
    return 0;
}

static void x11_init_once(void) {
    XInitThreads();
    XSetErrorHandler(on_x_error);
}

Display *tr_x11_open(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, x11_init_once);
    return XOpenDisplay(NULL);
}

static int refresh_of(Display *dpy, XRRScreenResources *res, RROutput output) {
    int hz = 0;
    XRROutputInfo *info = XRRGetOutputInfo(dpy, res, output);
    if (info && info->crtc) {
        XRRCrtcInfo *crtc = XRRGetCrtcInfo(dpy, res, info->crtc);
        for (int i = 0; crtc && i < res->nmode; i++) {
            const XRRModeInfo *m = &res->modes[i];
            if (m->id != crtc->mode || !m->hTotal || !m->vTotal) continue;
            double rate = (double)m->dotClock / ((double)m->hTotal * (double)m->vTotal);
            hz = (int)(rate + 0.5);
        }
        if (crtc) XRRFreeCrtcInfo(crtc);
    }
    if (info) XRRFreeOutputInfo(info);
    return hz;
}

static int list_monitors(Display *dpy, tr_display_t *out, int max_out) {
    Window root = DefaultRootWindow(dpy);
    XWindowAttributes attr;
    if (!XGetWindowAttributes(dpy, root, &attr)) return 0;

    int count = 0;
    XRRMonitorInfo *mons = XRRGetMonitors(dpy, root, True, &count);
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, root);
    int n = 0;
    for (int i = 0; mons && i < count && n < max_out; i++) {
        const XRRMonitorInfo *m = &mons[i];
        /* Keep the rectangle inside the screen: reading outside it is an X error. */
        int x = m->x < 0 ? 0 : m->x;
        int y = m->y < 0 ? 0 : m->y;
        int w = m->width, h = m->height;
        if (x + w > attr.width) w = attr.width - x;
        if (y + h > attr.height) h = attr.height - y;
        if (w <= 0 || h <= 0) continue;

        tr_display_t *d = &out[n++];
        memset(d, 0, sizeof(*d));
        char *name = m->name ? XGetAtomName(dpy, m->name) : NULL;
        snprintf(d->id, sizeof(d->id), "%s", name ? name : "X11");
        snprintf(d->name, sizeof(d->name), "%s", d->id);
        if (name) XFree(name);
        d->x = x;
        d->y = y;
        d->width = w;
        d->height = h;
        d->scale = 1.0f;
        d->primary = m->primary != 0;
        d->refresh_hz = (res && m->noutput > 0) ? refresh_of(dpy, res, m->outputs[0]) : 0;
        if (d->refresh_hz <= 0) d->refresh_hz = 60;
    }
    if (res) XRRFreeScreenResources(res);
    if (mons) XRRFreeMonitors(mons);

    if (n == 0 && max_out > 0 && attr.width > 0 && attr.height > 0) {
        tr_display_t *d = &out[n++];
        memset(d, 0, sizeof(*d));
        snprintf(d->id, sizeof(d->id), "X11");
        snprintf(d->name, sizeof(d->name), "X11");
        d->width = attr.width;
        d->height = attr.height;
        d->scale = 1.0f;
        d->refresh_hz = 60;
    }
    bool has_primary = false;
    for (int i = 0; i < n; i++) has_primary = has_primary || out[i].primary;
    if (n > 0 && !has_primary) out[0].primary = true;
    return n;
}

int tr_x11_list_displays(tr_display_t *out, int max_out) {
    Display *dpy = tr_x11_open();
    if (!dpy) return -1;
    int n = list_monitors(dpy, out, max_out);
    XCloseDisplay(dpy);
    return n;
}

void tr_x11_find_display(Display *dpy, const char *id, tr_display_t *out) {
    tr_display_t list[TR_X11_MAX_MONITORS];
    int n = list_monitors(dpy, list, TR_X11_MAX_MONITORS);
    memset(out, 0, sizeof(*out));
    if (n <= 0) return;
    int chosen = 0;
    for (int i = 0; i < n; i++) if (list[i].primary) chosen = i;
    for (int i = 0; id && id[0] && i < n; i++) if (strcmp(list[i].id, id) == 0) chosen = i;
    *out = list[chosen];
}
