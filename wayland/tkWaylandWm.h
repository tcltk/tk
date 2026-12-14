/*
 * tkWaylandWm.h --
 *
 *      Declarations of Wayland-specific window manager structure.
 *
 * Copyright © 1991-1994 The Regents of the University of California.
 * Copyright © 1994-1997 Sun Microsystems, Inc.
 * Copyright © 2026      Kevin Walzer
 *
 * See the file "license.terms" for information on usage and redistribution of
 * this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

#ifndef _TKWAYLANDWM
#define _TKWAYLANDWM

#include "tkWaylandInt.h"
#include "tkMenu.h"
#include "tkMenubutton.h"

/*
 *----------------------------------------------------------------------
 *
 * ProtocolHandler – per-protocol Tcl command binding.
 * protocolName field stores original name for arbitrary protocols.
 *
 *----------------------------------------------------------------------
 */

typedef struct ProtocolHandler {
    int                    protocol;      /* Protocol identifier. */
    struct ProtocolHandler *nextPtr;
    Tcl_Interp            *interp;
    char                  *protocolName;  /* Original name, e.g. WM_DELETE_WINDOW or custom */
    char                   command[TKFLEXARRAY];
} ProtocolHandler;

#define HANDLER_SIZE(cmdLength) \
    (offsetof(ProtocolHandler, command) + 1 + (cmdLength))

/*
 *----------------------------------------------------------------------
 *
 * TkWmInfo – per-toplevel window manager state.
 *
 *----------------------------------------------------------------------
 */

typedef struct TkWmInfo {
    TkWindow    *winPtr;        /* Tk window. */
    GLFWwindow  *glfwWindow;    /* GLFW handle (NULL until first map). */
    char        *title;
    char        *iconName;
    char        *leaderName;
    TkWindow    *containerPtr;  /* Transient-for container. */
    Tk_Window    icon;
    Tk_Window    iconFor;
    int          withdrawn;
    int          initialState;  /* NormalState, IconicState, WithdrawnState */

    /* Wrapper / menubar. */
    TkWindow    *wrapperPtr;
    Tk_Window    menubar;
    int          menuHeight;
    int          menuOffset;	/* Height of the menubar above the toplevel
				 * in the GLFW window: the window is that much
				 * taller than the toplevel, whose contents
				 * are drawn below the menubar, as in the
				 * wrapper window on X11.  See
				 * TkWaylandUpdateMenubarOffset. */


    /* Subsurface popup for menu windows. */
    TkWaylandPopup *popup;          /* Active subsurface popup for OR
                                      * / menu windows; NULL otherwise. */
    TkWaylandPopup *menubarPopup;   /* Subsurface popup for the menubar
                                      * strip, if any. */
    int          overrideRedirect;  /* Mirrors wm overrideredirect /
                                      * TkpMakeMenuWindow. */
    TkMenu *menubarMenuPtr;

    /* Size hints. */
    int          sizeHintsFlags;
    int          minWidth, minHeight;
    int          maxWidth, maxHeight;
    Tk_Window    gridWin;
    int          widthInc, heightInc;
    struct { int x; int y; } minAspect, maxAspect;
    int          reqGridWidth, reqGridHeight;
    int          gravity;

    /* Position / size. */
    int          width, height;
    int          x, y;
    int          parentWidth, parentHeight;
    int          xInParent, yInParent;
    int          configWidth, configHeight;

    /*
     * Sizes of the content asked for by Tk which the compositor has not
     * answered yet, oldest first.  See TkWaylandWmSizeChanged().
     */
#define TKWL_MAX_SIZE_REQUESTS 4
    int          numSizeRequests;
    int          sizeRequestWidth[TKWL_MAX_SIZE_REQUESTS];
    int          sizeRequestHeight[TKWL_MAX_SIZE_REQUESTS];

    /*
     * Nonzero while Tk sets the size of this window: GLFW reports the new
     * size before glfwSetWindowSize() returns, and that is not an answer of
     * the compositor.
     */
    int          settingSize;

    /* Virtual root (compatibility). */
    int          vRootX, vRootY;
    int          vRootWidth, vRootHeight;

    /* Misc. */
    WmAttributes  attributes;
    WmAttributes  reqState;
    ProtocolHandler *protPtr;
    Tcl_Size      cmdArgc;
    Tcl_Obj     **cmdArgv;
    char         *clientMachine;
    int           activeFocus;	/* "wm focusmodel" is active. */
    int           iconPositionSet; /* "wm iconposition" was set: */
    int           iconX, iconY;	/* the position. */
    Pixmap        iconBitmap;	/* "wm iconbitmap", or None. */
    Pixmap        iconMask;	/* "wm iconmask", or None. */
    Tcl_Obj      *cmapList;	/* "wm colormapwindows", or NULL. */
    double        stackPos;	/* Position in the stacking order which Tk
				 * requested; higher is above. */
    int           flags;
    int           numTransients;
    int           iconDataSize;
    unsigned char *iconDataPtr;
    GLFWimage    *glfwIcon;
    int           glfwIconCount;
    int           isMapped;
    int           lastX, lastY;
    int           lastWidth, lastHeight;
    Tcl_TimerToken updateTimer;	/* Timer which runs UpdateGeometryInfo
				 * again while the window waits for its
				 * first focus, or NULL. */
    struct TkWmInfo *nextPtr;
} WmInfo;

MODULE_SCOPE void	TkWaylandWmSizeChanged(TkWindow *winPtr, int width,
			    int height);

/*
 * WmInfo flag bits.
 */
#define WM_NEVER_MAPPED             (1<<0)
#define WM_UPDATE_PENDING           (1<<1)
#define WM_NEGATIVE_X               (1<<2)
#define WM_NEGATIVE_Y               (1<<3)
#define WM_UPDATE_SIZE_HINTS        (1<<4)
#define WM_SYNC_PENDING             (1<<5)
#define WM_CREATE_PENDING           (1<<6)
#define WM_ABOUT_TO_MAP             (1<<9)
#define WM_MOVE_PENDING             (1<<10)
#define WM_COLORMAPS_EXPLICIT       (1<<11)
#define WM_ADDED_TOPLEVEL_COLORMAP  (1<<12)
#define WM_WIDTH_NOT_RESIZABLE      (1<<13)
#define WM_HEIGHT_NOT_RESIZABLE     (1<<14)
#define WM_WITHDRAWN                (1<<15)
#define WM_FULLSCREEN_PENDING       (1<<16)
#define WM_MAP_DEFERRED             (1<<17) /* Tk tried to map the window
					      * while it was withdrawn. */

/* Size-hint flags. */
#define WM_USPosition   (1<<0)
#define WM_USSize       (1<<1)
#define WM_PPosition    (1<<2)
#define WM_PSize        (1<<3)
#define WM_PMinSize     (1<<4)
#define WM_PMaxSize     (1<<5)
#define WM_PResizeInc   (1<<6)
#define WM_PAspect      (1<<7)
#define WM_PBaseSize    (1<<8)
#define WM_PWinGravity  (1<<9)

#endif /* _TKWAYLANDWM */

/*
 * Local Variables:
 * mode: objc
 * c-basic-offset: 4
 * fill-column: 79
 * coding: utf-8
 * End:
 */
