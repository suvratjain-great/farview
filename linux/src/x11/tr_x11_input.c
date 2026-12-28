/* Mouse and keyboard for Xorg through the XTEST extension. */

#include "tr_x11_common.h"
#include "input/tr_input_xkb.h"

#include <X11/XKBlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Wheel travel, in browser pixels, for one click of an X scroll button. */
#define WHEEL_STEP 60.0
#define MAX_SPARE 8

enum { EV_CTRL = 29, EV_SHIFT = 42, EV_RSHIFT = 54, EV_ALT = 56, EV_RCTRL = 97,
       EV_RALT = 100, EV_META = 125, EV_RMETA = 126 };

struct tr_x11_input {
    pthread_mutex_t mu;
    Display *dpy;
    char display_id[64];
    tr_display_t mon;
    bool keys[256];          /* by X key code */
    uint32_t buttons;        /* by browser button number */
    double wheel_x, wheel_y;
    bool magnify_ctrl;
    KeyCode spare[MAX_SPARE];
    KeySym spare_sym[MAX_SPARE];
    int spares, next_spare;
};

static void key_event(tr_x11_input_t *x, unsigned code, bool down) {
    if (code < 8 || code > 255) return;
    XTestFakeKeyEvent(x->dpy, code, down ? True : False, CurrentTime);
    x->keys[code] = down;
}

static void find_spare_keys(tr_x11_input_t *x) {
    int lo, hi, per = 0;
    XDisplayKeycodes(x->dpy, &lo, &hi);
    KeySym *map = XGetKeyboardMapping(x->dpy, (KeyCode)lo, hi - lo + 1, &per);
    if (!map) return;
    for (int code = hi; code >= lo && x->spares < MAX_SPARE; code--) {
        bool empty = true;
        for (int i = 0; i < per; i++)
            if (map[(code - lo) * per + i] != NoSymbol) empty = false;
        if (empty) x->spare[x->spares++] = (KeyCode)code;
    }
    XFree(map);
}

tr_x11_input_t *tr_x11_input_create(const char *display_id) {
    tr_x11_input_t *x = calloc(1, sizeof(*x));
    if (!x) return NULL;
    x->dpy = tr_x11_open();
    int ev, err, major, minor;
    if (!x->dpy || !XTestQueryExtension(x->dpy, &ev, &err, &major, &minor)) {
        fprintf(stderr, "[x11] cannot control this session: %s\n",
                x->dpy ? "the X server has no XTEST" : "cannot open the display");
        if (x->dpy) XCloseDisplay(x->dpy);
        free(x);
        return NULL;
    }
    pthread_mutex_init(&x->mu, NULL);
    if (display_id) snprintf(x->display_id, sizeof(x->display_id), "%s", display_id);
    tr_x11_find_display(x->dpy, x->display_id, &x->mon);
    find_spare_keys(x);
    return x;
}

static void release_all_locked(tr_x11_input_t *x) {
    for (unsigned code = 8; code < 256; code++)
        if (x->keys[code]) key_event(x, code, false);
    static const unsigned xbutton[5] = {1, 2, 3, 8, 9};
    for (unsigned i = 0; i < 5; i++)
        if (x->buttons & (1u << i)) XTestFakeButtonEvent(x->dpy, xbutton[i], False, CurrentTime);
    x->buttons = 0;
    x->magnify_ctrl = false;
    x->wheel_x = x->wheel_y = 0.0;
    XFlush(x->dpy);
}

void tr_x11_input_destroy(tr_x11_input_t *x) {
    if (!x) return;
    release_all_locked(x);
    /* Hand the borrowed key codes back. */
    for (int i = 0; i < x->spares; i++) {
        if (x->spare_sym[i] == NoSymbol) continue;
        KeySym none[2] = {NoSymbol, NoSymbol};
        XChangeKeyboardMapping(x->dpy, x->spare[i], 2, none, 1);
    }
    XSync(x->dpy, False);
    XCloseDisplay(x->dpy);
    pthread_mutex_destroy(&x->mu);
    free(x);
}

void tr_x11_input_set_output(tr_x11_input_t *x, const char *display_id) {
    pthread_mutex_lock(&x->mu);
    snprintf(x->display_id, sizeof(x->display_id), "%s", display_id ? display_id : "");
    tr_x11_find_display(x->dpy, x->display_id, &x->mon);
    pthread_mutex_unlock(&x->mu);
}

static void move_locked(tr_x11_input_t *x, double nx, double ny) {
    if (x->mon.width <= 0 || x->mon.height <= 0) return;
    int px = x->mon.x + (int)lround(nx * (x->mon.width - 1));
    int py = x->mon.y + (int)lround(ny * (x->mon.height - 1));
    XTestFakeMotionEvent(x->dpy, DefaultScreen(x->dpy), px, py, CurrentTime);
}

static double unit(double v) {
    if (!isfinite(v) || v < 0.0) return 0.0;
    return v > 1.0 ? 1.0 : v;
}

void tr_x11_input_mouse_move(tr_x11_input_t *x, double norm_x, double norm_y) {
    pthread_mutex_lock(&x->mu);
    move_locked(x, unit(norm_x), unit(norm_y));
    XFlush(x->dpy);
    pthread_mutex_unlock(&x->mu);
}

void tr_x11_input_mouse_button(tr_x11_input_t *x, uint32_t button_index, bool down) {
    static const unsigned xbutton[5] = {1, 2, 3, 8, 9};
    if (button_index > 4u) return;
    pthread_mutex_lock(&x->mu);
    if (down) x->buttons |= 1u << button_index;
    else x->buttons &= ~(1u << button_index);
    XTestFakeButtonEvent(x->dpy, xbutton[button_index], down ? True : False, CurrentTime);
    XFlush(x->dpy);
    pthread_mutex_unlock(&x->mu);
}

static void click(tr_x11_input_t *x, unsigned button) {
    XTestFakeButtonEvent(x->dpy, button, True, CurrentTime);
    XTestFakeButtonEvent(x->dpy, button, False, CurrentTime);
}

/* Add travel to one axis and turn whole steps into clicks. */
static void scroll_axis(tr_x11_input_t *x, double *acc, double delta,
                        unsigned negative, unsigned positive) {
    if (!isfinite(delta) || delta == 0.0) return;
    if (delta > 1000.0) delta = 1000.0;
    if (delta < -1000.0) delta = -1000.0;
    if (*acc * delta < 0.0) *acc = 0.0; /* changed direction */
    *acc += delta;
    while (*acc >= WHEEL_STEP) {
        click(x, positive);
        *acc -= WHEEL_STEP;
    }
    while (*acc <= -WHEEL_STEP) {
        click(x, negative);
        *acc += WHEEL_STEP;
    }
}

void tr_x11_input_mouse_wheel(tr_x11_input_t *x, double dx, double dy) {
    pthread_mutex_lock(&x->mu);
    scroll_axis(x, &x->wheel_y, dy, 4, 5);
    scroll_axis(x, &x->wheel_x, dx, 6, 7);
    XFlush(x->dpy);
    pthread_mutex_unlock(&x->mu);
}

static void magnify_ctrl_locked(tr_x11_input_t *x, bool active) {
    unsigned ctrl = EV_CTRL + 8;
    if (active && !x->magnify_ctrl && !x->keys[ctrl]) {
        key_event(x, ctrl, true);
        x->magnify_ctrl = true;
    } else if (!active && x->magnify_ctrl) {
        key_event(x, ctrl, false);
        x->magnify_ctrl = false;
    }
}

void tr_x11_input_magnify(tr_x11_input_t *x, tr_magnify_phase_t phase,
                          bool has_pos, double norm_x, double norm_y, double amount) {
    pthread_mutex_lock(&x->mu);
    if (phase == TR_MAGNIFY_END) {
        magnify_ctrl_locked(x, false);
    } else {
        if (has_pos && isfinite(norm_x) && isfinite(norm_y))
            move_locked(x, unit(norm_x), unit(norm_y));
        magnify_ctrl_locked(x, true);
        if (isfinite(amount)) {
            if (amount < -4.0) amount = -4.0;
            if (amount > 4.0) amount = 4.0;
            scroll_axis(x, &x->wheel_y, -amount * 100.0, 4, 5);
        }
    }
    XFlush(x->dpy);
    pthread_mutex_unlock(&x->mu);
}

static bool held(const tr_x11_input_t *x, unsigned left, unsigned right) {
    return x->keys[left + 8] || x->keys[right + 8];
}

static bool is_modifier(uint32_t ev) {
    return ev == EV_CTRL || ev == EV_RCTRL || ev == EV_SHIFT || ev == EV_RSHIFT ||
           ev == EV_ALT || ev == EV_RALT || ev == EV_META || ev == EV_RMETA;
}

void tr_x11_input_key(tr_x11_input_t *x, uint32_t evdev, bool down, uint8_t mods) {
    if (evdev == 0 || evdev + 8 > 255) return;
    unsigned code = evdev + 8;
    pthread_mutex_lock(&x->mu);
    if (evdev == EV_CTRL && down) x->magnify_ctrl = false;

    /* The browser can keep a modifier's own key press to itself, so the event
     * also says which modifiers are down. Press any that are missing. */
    unsigned added[4];
    int n = 0;
    if (down && !is_modifier(evdev)) {
        if ((mods & TR_MOD_SHIFT) && !held(x, EV_SHIFT, EV_RSHIFT)) added[n++] = EV_SHIFT + 8;
        if ((mods & TR_MOD_CTRL) && !held(x, EV_CTRL, EV_RCTRL) && !x->magnify_ctrl)
            added[n++] = EV_CTRL + 8;
        if ((mods & TR_MOD_ALT) && !held(x, EV_ALT, EV_RALT)) added[n++] = EV_ALT + 8;
        if ((mods & TR_MOD_META) && !held(x, EV_META, EV_RMETA)) added[n++] = EV_META + 8;
    }
    for (int i = 0; i < n; i++) key_event(x, added[i], true);
    /* A repeat from the browser: X wants a release before the next press. */
    if (down && x->keys[code] && !is_modifier(evdev)) key_event(x, code, false);
    key_event(x, code, down);
    for (int i = n - 1; i >= 0; i--) key_event(x, added[i], false);
    XFlush(x->dpy);
    pthread_mutex_unlock(&x->mu);
}

static KeySym keysym_for(uint32_t cp) {
    if (cp == '\n' || cp == '\r') return XK_Return;
    if (cp == '\t') return XK_Tab;
    if (cp == '\b') return XK_BackSpace;
    if ((cp >= 0x20 && cp <= 0x7e) || (cp >= 0xa0 && cp <= 0xff)) return (KeySym)cp;
    if (cp < 0x100) return NoSymbol;
    return (KeySym)(0x01000000u | cp);
}

/* A key that types sym in the current layout, with or without Shift. */
static bool layout_key(tr_x11_input_t *x, KeySym sym, KeyCode *code, bool *shift) {
    XkbStateRec state;
    unsigned group = XkbGetState(x->dpy, XkbUseCoreKbd, &state) == Success ? state.group : 0;
    KeyCode c = XKeysymToKeycode(x->dpy, sym);
    if (!c) return false;
    for (int level = 0; level < 2; level++) {
        if (XkbKeycodeToKeysym(x->dpy, c, (int)group, level) == sym) {
            *code = c;
            *shift = level == 1;
            return true;
        }
    }
    return false;
}

/* Lend an unused key code to a character the layout cannot type. */
static KeyCode borrowed_key(tr_x11_input_t *x, KeySym sym) {
    for (int i = 0; i < x->spares; i++)
        if (x->spare_sym[i] == sym) return x->spare[i];
    if (!x->spares) return 0;
    int i = x->next_spare++ % x->spares;
    KeySym both[2] = {sym, sym};
    XChangeKeyboardMapping(x->dpy, x->spare[i], 2, both, 1);
    XSync(x->dpy, False);
    x->spare_sym[i] = sym;
    /* Give programs time to read the new keyboard map before the key arrives. */
    struct timespec nap = {.tv_nsec = 20 * 1000 * 1000};
    nanosleep(&nap, NULL);
    return x->spare[i];
}

void tr_x11_input_text(tr_x11_input_t *x, const char *utf8_text) {
    static const unsigned mods[] = {EV_CTRL, EV_RCTRL, EV_SHIFT, EV_RSHIFT,
                                    EV_ALT, EV_RALT, EV_META, EV_RMETA};
    pthread_mutex_lock(&x->mu);
    bool lifted[sizeof(mods) / sizeof(mods[0])] = {false};
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
        if (x->keys[mods[i] + 8]) {
            key_event(x, mods[i] + 8, false);
            lifted[i] = true;
        }
    }
    const char *p = utf8_text;
    for (int sent = 0; *p && sent < 4096;) {
        uint32_t cp = 0;
        if (!tr_xkb_utf8_next(&p, &cp)) continue;
        if (cp == '\r' && *p == '\n') p++;
        KeySym sym = keysym_for(cp);
        if (sym == NoSymbol) continue;
        KeyCode code = 0;
        bool shift = false;
        if (!layout_key(x, sym, &code, &shift)) code = borrowed_key(x, sym);
        if (!code) continue;
        if (shift) key_event(x, EV_SHIFT + 8, true);
        key_event(x, code, true);
        key_event(x, code, false);
        if (shift) key_event(x, EV_SHIFT + 8, false);
        sent++;
    }
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); i++)
        if (lifted[i]) key_event(x, mods[i] + 8, true);
    XFlush(x->dpy);
    pthread_mutex_unlock(&x->mu);
}

void tr_x11_input_release_all(tr_x11_input_t *x) {
    pthread_mutex_lock(&x->mu);
    release_all_locked(x);
    pthread_mutex_unlock(&x->mu);
}
