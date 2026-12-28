#pragma once

/* X11 (Xorg) sessions: capture, cursor and input. Wayland sessions never come here.
 * No Xlib headers in this file: they define names that clash with the rest of the host. */

#include "tr_capture.h"
#include "tr_input.h"

#include <stdbool.h>

/* True for an Xorg session: DISPLAY is set and there is no Wayland compositor. */
bool tr_x11_session(void);

int tr_x11_list_displays(tr_display_t *out, int max_out);

/* Body of the capture thread; arg is the tr_capture_t. */
void *tr_x11_capture_thread(void *arg);

typedef struct tr_x11_input tr_x11_input_t;

tr_x11_input_t *tr_x11_input_create(const char *display_id);
void tr_x11_input_destroy(tr_x11_input_t *x);
void tr_x11_input_set_output(tr_x11_input_t *x, const char *display_id);
void tr_x11_input_mouse_move(tr_x11_input_t *x, double norm_x, double norm_y);
void tr_x11_input_mouse_button(tr_x11_input_t *x, uint32_t button_index, bool down);
void tr_x11_input_mouse_wheel(tr_x11_input_t *x, double dx, double dy);
void tr_x11_input_magnify(tr_x11_input_t *x, tr_magnify_phase_t phase,
                          bool has_pos, double norm_x, double norm_y, double amount);
/* evdev is the Linux key code; Xorg's key code for it is evdev + 8. */
void tr_x11_input_key(tr_x11_input_t *x, uint32_t evdev, bool down, uint8_t mods);
void tr_x11_input_text(tr_x11_input_t *x, const char *utf8_text);
void tr_x11_input_release_all(tr_x11_input_t *x);
