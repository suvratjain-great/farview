#pragma once

/* Shared by the X11 source files only. */

#include "tr_x11.h"

#include <X11/Xlib.h>

/* Connect to $DISPLAY with errors reported rather than ending the process. */
Display *tr_x11_open(void);

/* The monitor named id, else the primary one, else the whole screen. */
void tr_x11_find_display(Display *dpy, const char *id, tr_display_t *out);
