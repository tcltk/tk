/*
 * tkWaylandDecor.h --
 *
 *      Client-side window decorations for compositors that do not offer
 *      zxdg_decoration_manager_v1 (in practice Mutter/GNOME), replacing
 *      libdecor.  On compositors that do offer it, GLFW requests
 *      server-side decorations and everything here is a no-op.
 *
 *      The titlebar is a wl_subsurface at the top of the GLFW window,
 *      exactly like the menubar: the GLFW window is decorHeight taller
 *      than the Tk toplevel, the menubar (if any) sits below the
 *      titlebar, and the toplevel content below that.  Root coordinates
 *      are GLFW-window coordinates, so the root y of the toplevel is
 *      TkWaylandChromeOffset().
 */

#ifndef _TKWAYLANDDECOR
#define _TKWAYLANDDECOR

#include "tkInt.h"
#include <GLFW/glfw3.h>

#ifndef TKWL_CSD_TITLEBAR_HEIGHT
#define TKWL_CSD_TITLEBAR_HEIGHT 40
#endif
/* Transparent margin around the window frame holding the drop shadow.
 * 0 under SSD, and 0 while maximized/fullscreen. */
#define TKWL_CSD_SHADOW_MARGIN 20

/* Defined in tkWaylandDecor.c; declared in tkWaylandInt.h if preferred. */
extern int tkWaylandServerDecorations;

/*
 * Probe the registry on GLFW's display for zxdg_decoration_manager_v1
 * and set tkWaylandServerDecorations.  Call after glfwInit() and
 * glfwGetWaylandDisplay(), before creating any window.  GLFW owns the
 * per-toplevel decoration object, so this only binds the manager global
 * long enough to learn that it exists; it never calls
 * get_toplevel_decoration.
 */
MODULE_SCOPE void TkWaylandDecorProbe(void);

/* 1 if this toplevel should get our titlebar right now. */
MODULE_SCOPE int TkWaylandDecorWanted(TkWindow *winPtr);

/* Height of our titlebar for winPtr (0 under SSD / override-redirect /
 * fullscreen).  Pure query: safe before the subsurface exists, which
 * the geometry code relies on. */
MODULE_SCOPE int TkWaylandDecorHeight(TkWindow *winPtr);

MODULE_SCOPE int TkWaylandShadowMargin(TkWindow *winPtr);
/* Offset of toplevel content in the GLFW window: X is the shadow
 * margin, Y is margin + decorHeight + menubar height. */
MODULE_SCOPE int TkWaylandChromeOffsetX(TkWindow *winPtr);
MODULE_SCOPE int TkWaylandChromeOffset(TkWindow *winPtr);
/* Total size the GLFW window exceeds the toplevel by. */
MODULE_SCOPE int TkWaylandChromeExtraWidth(TkWindow *winPtr);
MODULE_SCOPE int TkWaylandChromeExtraHeight(TkWindow *winPtr);

/* Create/resize/redraw the titlebar subsurface.  Call wherever the
 * menubar equivalent is called (map, framebuffer-size).  Deferred to
 * idle internally, like MenubarResizeIdleProc, so it is safe to call
 * from inside a GLFW callback. */
MODULE_SCOPE void TkWaylandDecorResize(TkWindow *winPtr);
MODULE_SCOPE void TkWaylandDecorRedraw(TkWindow *winPtr);
MODULE_SCOPE void TkWaylandDecorDestroy(TkWindow *winPtr);

/* State changes that only need a redraw. */
MODULE_SCOPE void TkWaylandDecorSetFocused(TkWindow *winPtr, int focused);
MODULE_SCOPE void TkWaylandDecorSetMaximized(TkWindow *winPtr, int maximized);

/*
 * Pointer intercepts, in GLFW-window (root) coordinates, mirroring
 * TkWaylandMenubarHandleMotion/Click.  Return 1 if the event was
 * consumed by the titlebar or a resize edge and must not be delivered
 * to Tk widgets.  button is the GLFW button, action GLFW_PRESS/RELEASE.
 * Call before the menubar and menu-popup intercepts.
 */
MODULE_SCOPE int TkWaylandDecorHandleMotion(TkWindow *winPtr, int x, int y);
MODULE_SCOPE int TkWaylandDecorHandleButton(TkWindow *winPtr, int x, int y,
        int button, int action);

/*
 * Theme.  dark: 1 dark, 0 light, -1 follow ::tk::appearance.
 * Portal code should call this from its Settings Read/SettingChanged
 * handling (org.freedesktop.appearance color-scheme: 1 = prefer dark,
 * 2 = prefer light, 0 = no preference -> -1).  Redraws all titlebars.
 */
MODULE_SCOPE void TkWaylandDecorSetDark(int dark);

#endif /* _TKWAYLANDDECOR */
