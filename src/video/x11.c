/*
 * This file is part of Moonlight Embedded.
 *
 * Copyright (C) 2017 Iwan Timmer
 *
 * Moonlight is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Moonlight is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Moonlight; if not, see <http://www.gnu.org/licenses/>.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xatom.h>
#include <X11/Xutil.h>
#ifdef HAVE_X11_XSS
#include <X11/extensions/scrnsaver.h>
#endif

#include "display.h"
#include "video.h"
#include "video_internal.h"
#include "../input/x11.h"
#include "../loop.h"

static Display *display = NULL;
static Window window;

static int screen_width, screen_height;

static bool startedMuiltiThreads = false;

static void x_multi_threads() {
  if (!startedMuiltiThreads) {
    XInitThreads();
    startedMuiltiThreads = true;
  }
}

static void* x_get_display(const char* *device) {
  x_multi_threads();
  if (display == NULL) {
    display = XOpenDisplay(*device);
  }

  if (display)
    *device = getenv("DISPLAY");

  return display;
}

static void x_close_display(void *data) {
  if (display != NULL) {
    struct _WINDOW_PROPERTIES *wp = data;
    XWindowAttributes wattr = {0};
    XGetWindowAttributes(display, window, &wattr);
    *(wp->configure) = (((int64_t)wattr.x) << 48) | (((int64_t)wattr.y) << 32) | (((int64_t)wattr.width) << 16) | (int64_t)wattr.height;
    XCloseDisplay(display);
    display = NULL;
  }
}

static void x_get_resolution (int *width, int *height, bool isfullscreen) {
  if (isfullscreen) {
    *width = screen_width;
    *height = screen_height;
  }
  else {
    x11_report_size(width, height);
  }
  return;
}

static int x_setup(int width, int height, int fps, int drFlags) {

  if (!display) {
    fprintf(stderr, "Error: failed to open X display.\n");
    return -1;
  }

  int x_display_width, x_display_height;
  Screen* screen = DefaultScreenOfDisplay(display);
  screen_width = WidthOfScreen(screen);
  screen_height = HeightOfScreen(screen);
  if (drFlags & DISPLAY_FULLSCREEN) {
    x_display_width = screen_width;
    x_display_height = screen_height;
  } else {
    x_display_width = width;
    x_display_height = height;
  }

  Window root = DefaultRootWindow(display);
  XSetWindowAttributes winattr = { .event_mask = StructureNotifyMask | FocusChangeMask | EnterWindowMask | LeaveWindowMask | PointerMotionMask | ButtonPressMask | ButtonReleaseMask | KeyPressMask | KeyReleaseMask };
  window = XCreateWindow(display, root, 0, 0, x_display_width, x_display_height, 0, CopyFromParent, InputOutput, CopyFromParent, CWEventMask, &winattr);

  XWMHints *hint = XAllocWMHints();
  if (hint) {
    hint->flags = InputHint;
    hint->input = true;
    XSetWMHints(display, window, hint);
    XFree(hint);
  }

  XMapWindow(display, window);
  XStoreName(display, window, "Moonlight");

  if (drFlags & DISPLAY_FULLSCREEN) {
    Atom wm_state = XInternAtom(display, "_NET_WM_STATE", False);
    Atom fullscreen = XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", False);

    XEvent xev = {0};
    xev.type = ClientMessage;
    xev.xclient.window = window;
    xev.xclient.message_type = wm_state;
    xev.xclient.format = 32;
    xev.xclient.data.l[0] = 1;
    xev.xclient.data.l[1] = fullscreen;
    xev.xclient.data.l[2] = 0;

    XSendEvent(display, DefaultRootWindow(display), False, SubstructureRedirectMask | SubstructureNotifyMask, &xev);
  }
  XFlush(display);

  x11_input_init(&display, window, x_display_width, x_display_height);

  return 0;
}

static void* x_get_window() {
  return &window;
}

static void x_setup_post(void *data) {
  struct _WINDOW_PROPERTIES *wp = data;
  int32_t size = *wp->configure & 0x00000000FFFFFFFF;
  int32_t offset = (*wp->configure & 0xFFFFFFFF00000000) >> 32;
  if (size != 0) {
    XResizeWindow(display, window, size >> 16, size & 0x0000FFFF);
  }
  if (offset != 0) {
    XMoveWindow(display, window, offset >> 16, offset & 0x0000FFFF);
  }

  return;
}
static void x_change_cursor(struct WINDOW_OP *op, int flags) {
  if (display == NULL)
    return;
  if (op->flags & INPUTING) {
    x11_change_input_stat(op->inputing);
    if ((op->flags & HIDE_CURSOR) && !op->hide_cursor && !op->inputing)
      x11_keep_display_cursor(true);
    else if ((op->flags & HIDE_CURSOR) && op->hide_cursor)
      x11_keep_display_cursor(false);
  }
#ifdef HAVE_X11_XSS
  int gamepadevent = flags & (HASGAMEPAD | NOGAMEPAD);
  if (gamepadevent > 0) {
    XScreenSaverSuspend(display, gamepadevent == HASGAMEPAD ? true : false);
    XFlush(display);
  }
#endif

  return;
}

static int x_put_to_screen(void *data, void *i) {
  return 0;
}

struct DISPLAY_CALLBACK display_callback_x11 = {
  .name = "x11",
  .egl_platform = 0x31D5,
  .format = NOT_CARE,
  .hdr_support = false,
  .display_get_display = x_get_display,
  .display_get_window = x_get_window,
  .display_close_display = x_close_display,
  .display_setup = x_setup,
  .display_setup_post = x_setup_post,
  .display_put_to_screen = x_put_to_screen,
  .display_get_resolution = x_get_resolution,
  .display_modify_window = x_change_cursor,
  .display_exported_buffer_info = NULL,
  .renders = (EGL_RENDER | X11_RENDER),
};
