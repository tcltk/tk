/*
 * tkWaylandNotify.c --
 *
 *      Tcl event source for integrating Wayland/GLFW event loop with Tk.
 *
 * Copyright © 2001-2009 Apple Inc.
 * Copyright © 2005-2009 Daniel A. Steffen <das@users.sourceforge.net>
 * Copyright © 2015 Marc Culler.
 * Copyright © 2026 Kevin Walzer
 *
 * See the file "license.terms" for information on usage and redistribution.
 *
 */

/*
 * This file contains the implementation of a Tcl Notifier for Wayland.
 *
 * The design is a single-threaded event loop integration grafting GLFW's
 * main-thread polling mechanics and native protocols (IBus/DBus) onto
 * the standard Tcl Notifier framework (Tcl_CreateEventSource).
 *
 * Architecture and Event Flow
 * ----------------------------
 *
 * Frame Presentation
 *   SetupProc applies pending resizes, drains idle events so display
 *   procs paint the new layout into the FBO, then calls
 *   TkWaylandDisplayAllWindows() to blit and swap.  Presentation is
 *   skipped while TkWaylandFirstConfigurePending() is true, so a frame
 *   drawn before the compositor's first configure is never presented at
 *   raw framebuffer size.  The idle drain is bounded and guarded by
 *   tkWaylandFlushingIdle against re-entrant ConfigureNotify display
 *   procs.
 *
 * Coalesced Resizing
 *   GLFW framebuffer-size callbacks only record the newest size;
 *   TkWaylandApplyPendingResizes() does one layout + FBO + damage pass
 *   per event-loop iteration.  The FBO grows with 1.5x headroom and is
 *   reused untouched on shrink or growth within headroom; only newly
 *   exposed strips are damaged.  The tree is re-laid-out only when the
 *   logical size actually changed, and a first-apply size seeded from
 *   raw framebuffer pixels is corrected via the content scale.
 *   Windows not yet ready keep their size pending and set
 *   resizeRetryNeeded so SetupProc wakes within one frame to retry.
 *
 * IPC Message Draining
 *   IBus/DBus messages are drained inline via sd_bus_process in
 *   CheckProc to prevent input starvation during redraw cycles;
 *   sd_bus_flush() follows to avoid D-Bus reply deadlocks.
 *
 * Wakeup Strategy
 *   File events on the Wayland and IBus sockets are the primary wakeup
 *   path (TkWaylandWatchFd; TkWaylandFdProc is a no-op that only wakes
 *   Tcl_WaitForEvent).  The ~16.7ms timer fallback fires only when a
 *   display was throttled, a key may be auto-repeating, outgoing
 *   requests need a retry flush, or a resize needs retrying.
 *
 * GLFW Event Polling
 *   SetupProc flushes requests, prepares a non-blocking read, and
 *   polls; socket activity or queued events force a zero block time.
 *   CheckProc runs glfwPollEvents() and drains popup-window events via
 *   wl_display_dispatch_pending(), since GLFW does not process them.
 *
 * IME / Key Gating
 *   IBus receives all presses except function keys and Ctrl/Alt/Super
 *   chords.  When IBus consumes a key, lastKeyWasImeHandled suppresses
 *   the duplicate codepoint in TkWaylandCharCallback (IME commit text
 *   arrives separately); otherwise the text would sit in pendingText
 *   until an unrelated key drained the backlog.  A 12ms scancode+time
 *   guard coalesces duplicate PRESS/REPEAT deliveries.
 *
 * Menu / Menubar Input Routing
 *   Every input callback first consults the menu layers.  The menubar
 *   strip is hit-tested explicitly even with no popup stack, because
 *   the first click on e.g. "File" must post a cascade before any stack
 *   exists.  While a popup stack is active, cursor motion, buttons, and
 *   scroll route exclusively to the menu hit-test / dismiss logic (menu
 *   subsurfaces have no GLFW window).  The key callback implements full
 *   keyboard menu navigation (arrows, Return/Space, Escape, F10).
 */


/* Debugging.
#define DEBUG_CHANNEL stdout
#define DEBUG_LABEL "notify"
*/

#include "tkInt.h"
#include "tkMenu.h"
#include "tkWaylandInt.h"
#include "tkWaylandWm.h"
#include <xkbcommon/xkbcommon.h>
#include <GLFW/glfw3.h>

/* Pointer cache - defined in tkWaylandMouseEvent.c */
extern int tkWaylandLastRootX;
extern int tkWaylandLastRootY;

#include <unistd.h>
#include <errno.h>
#include "GLFW/glfw3native.h"
#include <poll.h>

/*
 * Forward declarations for IBus integration (implemented in tkWaylandKey.c).
 * These wrappers accept Tk_Window so this file never needs to see IbusContext*.
 */
extern int  TkWaylandIbusCreateContext(Tcl_Interp *interp, Tk_Window tkwin);
extern void TkWaylandIbusFocusIn(Tk_Window tkwin);
extern void TkWaylandIbusFocusOut(Tk_Window tkwin);
extern bool  TkWaylandIbusProcessKey(Tk_Window tkwin, uint32_t keyval,
				     uint32_t keycode, uint32_t state);
extern void RemoveIbusContext(Tk_Window tkwin);
extern TkXKBState xkbState;

/*
 * Forward declarations for menu popup input routing (tkWaylandMenu.c).
 * These are called from the GLFW mouse callbacks below when the menu
 * stack is active, routing events to the menu system before Tk sees them.
 */
extern int  TkWaylandMenuPopupActive(void);
extern void TkWaylandMenuHandlePointerButton(int x, int y,
                                             int button, int state);
extern void TkWaylandMenuHandlePointerMotion(int x, int y);
extern void TkWaylandMenuRedrawActive(void);
extern void TkWaylandMenubarResize(TkWindow *winPtr);
extern int  TkWaylandMenubarHandleClick(TkWindow *winPtr, int x, int y,
					int button);
extern int  TkWaylandMenubarHandleMotion(TkWindow *winPtr, int x, int y);
extern int TkWaylandMenubarActivateFirst(TkWindow *winPtr);
extern void TkWaylandMenubarMove(TkWindow *winPtr, int direction);
extern int  TkWaylandMenuActive(void);
extern Tk_Window TkWaylandMenuGetTopmostWindow(void);
extern int  TkWaylandMenuGetDepth(void);
extern int  TkWaylandMenuStackRootIsMenubar(void);
extern void TkWaylandMenuPopToDepth(int depth);
extern Tk_Window TkWaylandMenuGetParentWindow(void);
extern void TkWaylandMenuOpenCascade(TkMenu *menuPtr, TkMenuEntry *mePtr);
extern void TkWaylandMenuHandleEscape(void);
extern void TkWaylandMenuDismissAll(void);
extern void TkWaylandActivateMenuEntry(TkMenu *menuPtr, int index);
extern void TkWaylandMenuInvokeTearoff(TkMenu *menuPtr);
static void GenerateConfigureNotify(TkWindow *winPtr, int includeWin);

static void TkWaylandApplyPendingResizes(void);

/*
 * Guard against re-entrant idle draining from inside SetupProc while
 * a ConfigureNotify display proc is itself running the event loop.
 */
static int tkWaylandFlushingIdle = 0;

/*
 * Set by TkWaylandApplyPendingResizes when a framebuffer size could not be
 * applied yet (window or NanoVG context not ready).  SetupProc then wakes
 * Tcl within one frame so the size is retried instead of being lost.
 */
static int resizeRetryNeeded = 0;

/*
 * Direct reference to the IBus bus so the notifier can drain it without
 * going through the file-handler path.  The bus is private to
 * tkWaylandKey.c; we declare it extern here rather than exposing it in a
 * header because only the notifier needs it.
 */
#include <systemd/sd-bus.h>
extern sd_bus *ibus_bus;      /* defined in tkWaylandKey.c */

/* Thread-specific data for the event loop. */

typedef struct ThreadSpecificData {
    bool           initialized;
    bool           waylandInitialized;
    int            shutdownInProgress; /* flag to prevent recursive shutdown */
} ThreadSpecificData;

static Tcl_ThreadDataKey dataKey;

#define TSD_INIT() ThreadSpecificData *tsdPtr = (ThreadSpecificData *)	\
	Tcl_GetThreadData(&dataKey, sizeof(ThreadSpecificData))

/*
 * Global state for mouse buttons and modifiers.
 * These are used across callbacks to maintain consistent state.
 */
unsigned int glfwButtonState = 0;
unsigned int glfwModifierState = 0;

/*
 * Set by TkWaylandKeyCallback whenever the most recent key-down was
 * consumed by IBus (imeHandled == true).  GLFW's char callback fires
 * independently of that decision -- it has no idea we intercepted the
 * key -- so TkWaylandCharCallback consults this flag to avoid storing
 * a character that will never be drained: with no KeyPress queued for
 * an IME-consumed key, nothing calls TkpGetString to clear pendingText,
 * and the character would just sit there until some later, unrelated
 * key (e.g. Return) falls through to Tk and dumps the whole backlog
 * at once. Reset to false on every path that does not hand the key to
 * IBus, so ordinary typing is never suppressed.
 */
static bool lastKeyWasImeHandled = false;

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandUpdateKeyboardModifiers --
 *
 *      Update the internal modifier state from GLFW modifier bits.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Updates the global glfwModifierState variable.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandUpdateKeyboardModifiers(int glfw_mods)
{
    glfwModifierState = 0;

    if (glfw_mods & GLFW_MOD_SHIFT)     glfwModifierState |= ShiftMask;
    if (glfw_mods & GLFW_MOD_CONTROL)   glfwModifierState |= ControlMask;
    if (glfw_mods & GLFW_MOD_ALT)       glfwModifierState |= Mod1Mask;
    if (glfw_mods & GLFW_MOD_SUPER)     glfwModifierState |= Mod4Mask;
    if (glfw_mods & GLFW_MOD_CAPS_LOCK) glfwModifierState |= LockMask;
    if (glfw_mods & GLFW_MOD_NUM_LOCK)  glfwModifierState |= Mod2Mask;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandStoreTextInput --
 *
 *      Converts a codepoint to UTF-8 and appends the Utf-8 string to the
 *      pendingText DString stored in the window's TkWindowPrivate struct.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Stores text for later retrieval.
 *
 *----------------------------------------------------------------------
 */

void
TkWaylandStoreText(TkWindow *winPtr, unsigned int codepoint)
{
    char buffer[7];
    int length = Tcl_UniCharToUtf(codepoint, buffer);
    Tcl_DStringAppend(&winPtr->privatePtr->pendingText, buffer, length);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandSetStoredText --
 *
 *      Stores pending text on a toplevel window for retrieval by
 *      TkpGetString.  Replaces any previously stored text.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Updates the pendingText DString on winPtr->privatePtr.
 *
 *----------------------------------------------------------------------
 */

void
TkWaylandSetStoredText(TkWindow *winPtr, const char *text)
{
    Tcl_DStringFree(&winPtr->privatePtr->pendingText);
    Tcl_DStringAppend(&winPtr->privatePtr->pendingText, text, TCL_INDEX_NONE);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetStoredText --
 *
 *      Retrieves a pointer to the stored pending text for a toplevel.
 *
 * Results:
 *      Returns a pointer to the pending text.
 *
 * Side effects:
 *      None.
 *
 *----------------------------------------------------------------------
 */

char*
TkWaylandGetStoredText(TkWindow *winPtr)
{
    return Tcl_DStringValue(&winPtr->privatePtr->pendingText);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandClearStoredTextInput --
 *
 *      Clears the DString holding pending text for a window.
 *
 * Results:
 *      None
 *
 * Side effects:
 *      Clears the pending text.
 *
 *----------------------------------------------------------------------
 */

void
TkWaylandClearStoredText(TkWindow *winPtr)
{
    Tcl_DStringSetLength(&winPtr->privatePtr->pendingText, 0);
}

/*
 * Notifier / event loop functions.
 */

static void TkWaylandNotifyExitHandler(void *clientData);
static void TkWaylandFdProc(void *clientData, int mask);
static void TkWaylandWatchFd(int *slot, int fd);

/*
 * Descriptors registered with Tcl's notifier so that Tcl_WaitForEvent wakes
 * as soon as the Wayland socket or the IBus connection has data, instead of
 * waiting out the block time below. -1 means none registered.
 */
static int watchedWaylandFd = -1;
static int watchedIBusFd = -1;

/*
 * GLFW generates the repeats of a held key from a timer of its own, which
 * it only checks in glfwPollEvents() and which Tcl cannot watch.  While a
 * key may be repeating, wake up once per display frame to let it fire.
 */
static int keyRepeatPossible = 0;
static void TkWaylandSetupProc(void *clientData, int flags);
static void TkWaylandCheckProc(void *clientData, int flags);
static int TkWaylandFirstConfigurePending(void);

/* Idle loop presentation architecture. */

static int displayIdleQueued = 0;

static void
TkWaylandDisplayIdleCallback(TCL_UNUSED(void *))
{
    displayIdleQueued = 0;
    if (!TkWaylandFirstConfigurePending()) {
	TkWaylandDisplayAllWindows();
    }
}

/*
 * Dummy function for pending redraw check - can be extended later.
 */
static inline int TkWaylandHasPendingRedraw(void) {
    return 0;  /* currently we redraw synchronously in every iteration */
}

/*
 *----------------------------------------------------------------------
 *
 * Tk_WaylandSetupTkNotifier --
 *
 *      Called during Tk initialization to install the Wayland/GLFW
 *      event source.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Installs TkWaylandSetupProc and TkWaylandCheckProc as a Tcl
 *      event source via Tcl_CreateEventSource, and registers
 *      TkWaylandNotifyExitHandler as a Tk exit handler.  File handlers
 *      for the Wayland and IBus sockets are registered later, on the
 *      first SetupProc pass, once those descriptors are known
 *      (TkWaylandWatchFd).  Marks the thread-specific state as
 *      initialized.
 *
 *----------------------------------------------------------------------
 */
void
Tk_WaylandSetupTkNotifier(void)
{
    TSD_INIT();

    if (!tsdPtr->initialized) {
        tsdPtr->initialized   = true;
        tsdPtr->shutdownInProgress = 0;

        /* Create the Tcl event source. */
        Tcl_CreateEventSource(TkWaylandSetupProc,
                              TkWaylandCheckProc, NULL);
        TkCreateExitHandler(TkWaylandNotifyExitHandler, NULL);
    }

}

/*
 * No-op: the file handler exists only to wake Tcl_WaitForEvent.
 * This is still a required parameter. The CheckProc
 * drains the sockets on every pass through the loop.
 */
static void
TkWaylandFdProc(TCL_UNUSED(void *),
	TCL_UNUSED(int))
{
}

/* Keep one descriptor registered with Tcl (re-register only on change). */
static void
TkWaylandWatchFd(int *slot, int fd)
{
    if (*slot == fd) {
        return;
    }
    if (*slot >= 0) {
        Tcl_DeleteFileHandler(*slot);
    }
    if (fd >= 0) {
        Tcl_CreateFileHandler(fd, TCL_READABLE, TkWaylandFdProc, NULL);
    }
    *slot = fd;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandSetupProc --
 *
 *      Tell Tcl how long it should block before calling TkWaylandCheckProc.
 *      Called by Tcl_DoOneEvent if it has processed all events, run
 *      all pending idle tasks, and run all expired timer tasks.
 *
 *      Updated to poll D-Bus file descriptors alongside the Wayland
 *      display socket to prevent event loop stalls when Accerciser or
 *      Orca sends a D-Bus query.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Processes all queued GLFW events, displays windows as
 *      needed and sets a block time if there are no GLFW events.
 *
 *----------------------------------------------------------------------
 */


static void
TkWaylandSetupProc(TCL_UNUSED(void *),
	TCL_UNUSED(int))
{
    TSD_INIT();
    Tcl_Time noBlock = {0, 0};        /* secs, microsecs */
    Tcl_Time oneRefresh = {0, 16667}; /* ~ 1/60 sec */

    /*
     * The Tcl event loop will have run all pending display procs
     * before calling this function.  Now we can swap the GL buffers
     * for any window on which some drawing has been done.
     *
     * Apply any coalesced framebuffer-size changes first.  That queues
     * ConfigureNotify (and strip exposes) as idle work.  Drain those
     * idle tasks here so the new layout is painted into the FBO before
     * we present; otherwise the content trails the outer edge by one
     * frame on every drag tick.
     */
    TkWaylandApplyPendingResizes();
    if (tkWaylandFlushingIdle) {
        DEBUG_LOG("TkWaylandSetupProc: skipping idle drain (re-entrant)");
    }
    if (!tkWaylandFlushingIdle) {
	int idleRuns;
	tkWaylandFlushingIdle = 1;
	for (idleRuns = 0; idleRuns < 200; idleRuns++) {
	    if (Tcl_DoOneEvent(TCL_IDLE_EVENTS | TCL_DONT_WAIT) == 0) {
		break;
	    }
	}
	tkWaylandFlushingIdle = 0;
    }

    /*
     * Do not present a frame that was drawn before the compositor's
     * first configure.  The idle display procs have already run by
     * now (Tcl runs them before SetupProc), so a pre-configure frame
     * may already be sitting in the FBO -- presenting it is exactly
     * the huge first frame.  Skipping the present here is safe: the
     * first ApplyPendingResizes() above ran MenubarResize +
     * ExposeSubtree() for the newly configured window, so the next
     * pass redraws it at the correct logical size and presents that.
     * Still run DisplayAllWindows() once everything is configured,
     * so normal frames are never throttled.
     */
    int displayPending = 0;
    if (!TkWaylandFirstConfigurePending()) {
	displayPending = TkWaylandDisplayAllWindows();
    }

    struct wl_display *display = glfwGetWaylandDisplay();
    if (!display) {
        glfwPollEvents();
        Tcl_SetMaxBlockTime(&noBlock);
        return;
    }
    /* Set up poll descriptors for Wayland and IBus sockets */
    struct pollfd pfds[3];
    int nfds = 0;

    pfds[nfds].fd = wl_display_get_fd(display);
    pfds[nfds].events = POLLIN;
    pfds[nfds].revents = 0;
    nfds++;

    if (ibus_bus && sd_bus_get_fd(ibus_bus) >= 0) {
        pfds[nfds].fd = sd_bus_get_fd(ibus_bus);
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }

    /*
     * Wake Tcl immediately on Wayland/IBus socket activity rather than
     * only when the block time below expires. This removes up to one frame
     * (~16ms) of input latency, and lets IBus replies be handled promptly.
     */
    TkWaylandWatchFd(&watchedWaylandFd, pfds[0].fd);
    TkWaylandWatchFd(&watchedIBusFd,
	    (ibus_bus && sd_bus_get_fd(ibus_bus) >= 0)
	    ? sd_bus_get_fd(ibus_bus) : -1);

    /*
     * Send the requests made since the last glfwPollEvents(), so that the
     * compositor gets them (and can reply) before Tcl blocks.
     */
    int flushed = wl_display_flush(display) >= 0 || errno != EAGAIN;

    /*
     * Events already read into the default queue (for example while
     * waiting for a reply) do not make the socket readable.
     */
    int queued = wl_display_prepare_read(display) != 0;
    if (!queued) {
	wl_display_cancel_read(display);
    }

    int r = poll(pfds, nfds, 0);
    if (r > 0 || queued) {
        /* Socket activity detected - process without blocking. */
        Tcl_SetMaxBlockTime(&noBlock);
    } else if (displayPending || keyRepeatPossible || !flushed
	    || resizeRetryNeeded) {
        /*
         * Display the windows whose display was throttled, let GLFW's key
         * repeat fire, or retry sending requests.
         */
        Tcl_SetMaxBlockTime(&oneRefresh);
    }
    /* Otherwise block until a socket, a file or a timer needs Tcl. */
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandCheckProc --
 *
 *      Called by Tcl_DoOneEvent after calling Tcl_WaitForEvent, which
 *      will call tclNotifierHooks.waitForEventProc if it is defined.
 *      We are using the default waitForEventProc (I think).
 *
 *      The SetupProc already processed all events that were in the
 *      queue.  If there were none then it will have requested a block
 *      for a few milliseconds.  So there could be some events in the
 *      queue by now.
 *
 *      Updated to explicitly flush outgoing message buffers to prevent
 *      D-Bus reply deadlocks.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May generate some X events when callbacks are called.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandCheckProc(TCL_UNUSED(void *), int flags)
{
    /*
     * Drain IME/IBus messages unconditionally.
     * Flush outgoing buffers to ensure queued packets are written to the wire
     * immediately, preventing D-Bus reply deadlocks.
     */
    if (ibus_bus) {
        while (sd_bus_process(ibus_bus, NULL) > 0) {}
        sd_bus_flush(ibus_bus); /* Flush queued IBus replies/signals. */
    }

    /* Process events for GLFW windows. */
    glfwPollEvents();
    TkWaylandApplyPendingResizes();

    /* Process events for popup windows. */
    struct wl_display *display = glfwGetWaylandDisplay();
    if (display) {
        wl_display_dispatch_pending(display);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandNotifyExitHandler --
 *
 *      Clean up at exit. Removes the event source, deletes the
 *      heartbeat timer and file handler, and marks the notifier as
 *      uninitialized.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Removes the Wayland event source from Tcl's event loop.
 *      Cancels the heartbeat timer and file handler if active.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandNotifyExitHandler(TCL_UNUSED(void *))
{
    TSD_INIT();

    if (!tsdPtr->initialized)
        return;

    /* Prevent re-entrancy. */
    if (tsdPtr->shutdownInProgress == 1) {
	return;
    }

    /* Remove event source. */
    Tcl_DeleteEventSource(TkWaylandSetupProc,
                          TkWaylandCheckProc, NULL);
    TkWaylandWatchFd(&watchedWaylandFd, -1);
    TkWaylandWatchFd(&watchedIBusFd, -1);

    tsdPtr->initialized = false;

    /*
     * Note: We don't call TkWaylandShutdown here because that is the LAST exit handler,
     * running after this function.
     */
}

/* XEvents. */

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandQueueExposeEvent --
 *
 *      Queue a single Expose event for the given rectangle of a window.
 *      This does not expose the window's children; see ExposeSubtree
 *      (here) and TkWaylandExposeOverlapping (tkWaylandSubwindows.c).
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Queues an expose event for processing.
 *
 *----------------------------------------------------------------------
 */

/*
 * The rules for geometry managers are designed so that drawing all widgets in
 * the stacking order, which by definition is the depth-first order of the
 * pathname hierarchy determined by the ordering of children, is guaranteed to
 * produce a correctly rendered window, even though the containment hierarchy
 * can be different from the pathname hierarchy.  The default convention is
 * that the children of a widget are displayed inside of it and have higher
 * stacking order.  The -in option allows deviations from this, but they are
 * limited.  First, a container specified with the -in option must be a
 * descendant of the parent of the content.  That is enforced at the API level
 * but does not guarantee correct display because it allows a container to be
 * a descendent of a sibling of the content's parent which appears later in
 * the parent's list of children.  However, an additional unenforced rule is
 * that the container must actually be lower in the stacking order than its
 * content.  Callers that need a widget and its descendents exposed in
 * stacking order must queue one event per window; this function queues
 * only the one event.
 */

void
TkWaylandQueueExposeEvent(
    TkWindow *winPtr,
    int x,
    int y,
    int width,
    int height)
{
    XEvent event;
    DEBUG_LOG("TkWaylandQueueExposeEvent for %s", Tk_PathName(winPtr));

    if (!winPtr) return;
    if (winPtr->flags & TK_ALREADY_DEAD) return;
    if (width <= 0 || height <= 0) return;
    if (!Tk_IsMapped(winPtr) && !(winPtr->flags & TK_TOP_LEVEL)) {
        /*
         * For non-toplevels, don't queue expose if not mapped.
         * Top-levels may need expose even if not yet mapped for
         * initial draw.
         */
    }

    /* Create expose event. */
    memset(&event, 0, sizeof(XEvent));
    event.type = Expose;
    event.xexpose.serial = LastKnownRequestProcessed(winPtr->display)++;
    event.xexpose.send_event = False;
    event.xexpose.display = winPtr->display;
    event.xexpose.window = Tk_WindowId(winPtr);
    event.xexpose.x = x;
    event.xexpose.y = y;
    event.xexpose.width = width;
    event.xexpose.height = height;
    event.xexpose.count = 0;    /* This forces ttk to handle the event. */

    /* Queue it. */
    DEBUG_LOG("Queuing Expose(%lu) for %s in %dx%d",
        event.xexpose.serial,
        Tk_PathName(winPtr), width, height);
    Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);
}


/*
 * GLFW callbacks. These functions integrate the native GFLW events
 * with Tk's event loop.
 */


static void TkWaylandWindowCloseCallback(GLFWwindow *window);
static void TkWaylandFramebufferSizeCallback(GLFWwindow *window,
					     int width, int height);
static void TkWaylandWindowPosCallback(GLFWwindow *window, int xpos, int ypos);
static void TkWaylandWindowFocusCallback(GLFWwindow *window, int focused);
static void TkWaylandWindowIconifyCallback(GLFWwindow *window, int iconified);
static void TkWaylandWindowMaximizeCallback(GLFWwindow *window, int maximized);
static void TkWaylandCursorPosCallback(GLFWwindow *window,
				       double xpos, double ypos);
static void TkWaylandMouseButtonCallback(GLFWwindow *window,
					 int button, int action, int mods);
static void TkWaylandScrollCallback(GLFWwindow *window,
				    double xoffset, double yoffset);
static void TkWaylandKeyCallback(GLFWwindow *window, int key,
				 int scancode, int action, int mods);
static void TkWaylandCharCallback(GLFWwindow *window, unsigned int codepoint);
static void TkWaylandWindowRefreshCallback(GLFWwindow *window);
static void ExposeSubtree(TkWindow *winPtr);
static void TkWaylandCursorEnterCallback(GLFWwindow *window, int entered);

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandSetupCallbacks, TkWaylandClearCallbacks --
 *
 *      Register/clear the standard GLFW callbacks for a window.  Called by
 *      glfwCreateWindow.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Registers/clears all standard callbacks.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandSetupCallbacks(
			GLFWwindow *glfwWindow)
{
    glfwSetWindowCloseCallback     (glfwWindow, TkWaylandWindowCloseCallback);
    glfwSetFramebufferSizeCallback (glfwWindow, TkWaylandFramebufferSizeCallback);
    glfwSetWindowFocusCallback     (glfwWindow, TkWaylandWindowFocusCallback);
    glfwSetWindowIconifyCallback   (glfwWindow, TkWaylandWindowIconifyCallback);
    glfwSetWindowMaximizeCallback  (glfwWindow, TkWaylandWindowMaximizeCallback);
    glfwSetCursorPosCallback       (glfwWindow, TkWaylandCursorPosCallback);
    glfwSetCursorEnterCallback     (glfwWindow, TkWaylandCursorEnterCallback);
    glfwSetMouseButtonCallback     (glfwWindow, TkWaylandMouseButtonCallback);
    glfwSetScrollCallback          (glfwWindow, TkWaylandScrollCallback);
    glfwSetWindowRefreshCallback   (glfwWindow, TkWaylandWindowRefreshCallback);
    glfwSetKeyCallback             (glfwWindow, TkWaylandKeyCallback);
    glfwSetCharCallback            (glfwWindow, TkWaylandCharCallback);
}

MODULE_SCOPE void
TkWaylandClearCallbacks(
			GLFWwindow *glfwWindow)
{
    glfwSetWindowCloseCallback        (glfwWindow, NULL);
    glfwSetFramebufferSizeCallback    (glfwWindow, NULL);
    glfwSetWindowFocusCallback        (glfwWindow, NULL);
    glfwSetWindowIconifyCallback      (glfwWindow, NULL);
    glfwSetWindowMaximizeCallback     (glfwWindow, NULL);
    glfwSetCursorPosCallback          (glfwWindow, NULL);
    glfwSetCursorEnterCallback        (glfwWindow, NULL);
    glfwSetMouseButtonCallback        (glfwWindow, NULL);
    glfwSetScrollCallback             (glfwWindow, NULL);
    glfwSetWindowRefreshCallback      (glfwWindow, NULL);
    glfwSetKeyCallback                (glfwWindow, NULL);
    glfwSetCharCallback               (glfwWindow, NULL);
}


/*
 * Idle-time close dispatch. Deferring keeps user handlers (which commonly
 * call "destroy .") from running re-entrantly inside GLFW's callback.
 */
static void
CloseRequestIdleProc(void *clientData)
{
    TkWindow *winPtr = (TkWindow *)clientData;

    if (!(winPtr->flags & TK_ALREADY_DEAD) && winPtr->wmInfoPtr != NULL) {
        /*
         * NULL event => WM_DELETE_WINDOW: runs the [wm protocol] handler
         * if one is registered, otherwise falls back to the default
         * destroy (see TkWmProtocolEventProc in tkWaylandWm.c).
         */
        TkWmProtocolEventProc(winPtr, NULL);
    }
    Tcl_Release(winPtr);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWindowCloseCallback --
 *
 *      Called when user requests window close.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Destroys the Tk window.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandWindowCloseCallback(GLFWwindow *window)
{
    DEBUG_LOG("TkWaylandWindowCloseCallback");
    TkWindow *winPtr = TkWaylandGetTkWindow(window);

    /* Never let GLFW close the window itself; Tk decides. */
    glfwSetWindowShouldClose(window, GLFW_FALSE);

    if (winPtr) {
        Tcl_Preserve(winPtr);
        Tcl_DoWhenIdle(CloseRequestIdleProc, winPtr);
    }
}

/*
 * Coalesced resize state: GLFW/Wayland can deliver many configures
 * per drag tick.  The callback below only records the newest size;
 * TkWaylandApplyPendingResizes() (called once per event-loop pass, in
 * CheckProc/SetupProc) does the one layout + FBO + damage pass for it.
 * This is the Gtk model: one frame of work per frame, never one per tick.
 */
#define TKWL_MAX_RESIZE_WINDOWS 32
typedef struct {
    GLFWwindow *window;
    int pendingFbW, pendingFbH; /* newest framebuffer size, -1 = none */
    int appliedFbW, appliedFbH; /* size the FBO/layout were last built for */
} TkWaylandResizeState;
static TkWaylandResizeState resizeStates[TKWL_MAX_RESIZE_WINDOWS];

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandResizeStateFor --
 *
 *      Look up (or optionally create) the resize state entry for a
 *      given GLFW window.  Each entry tracks the newest pending
 *      framebuffer size reported by GLFW and the framebuffer size for
 *      which the FBO and layout were last built.  When create is
 *      non-zero and no entry exists for the window, a free slot is
 *      claimed and initialized with pending and applied sizes set to
 *      -1 (meaning "none").
 *
 * Results:
 *      Returns a pointer to the TkWaylandResizeState entry for the
 *      given window, or NULL if no entry exists and either create is
 *      zero or no free slot is available.
 *
 * Side effects:
 *      When create is non-zero and a free slot is found, the slot is
 *      claimed for the window and its fields are initialized.  A
 *      diagnostic message is logged when no free slot is available.
 *
 *----------------------------------------------------------------------
 */

static TkWaylandResizeState *
TkWaylandResizeStateFor(GLFWwindow *window, int create)
{
    int i, freeSlot = -1;
    for (i = 0; i < TKWL_MAX_RESIZE_WINDOWS; i++) {
        if (resizeStates[i].window == window) {
	    return &resizeStates[i];
	}
        if (freeSlot < 0 && resizeStates[i].window == NULL) {
	    freeSlot = i;
	}
    }
    if (!create || freeSlot < 0) {
        DEBUG_LOG("TkWaylandResizeStateFor: no free slot (create=%d)", create);
	return NULL;
    }
    resizeStates[freeSlot].window = window;
    resizeStates[freeSlot].pendingFbW = resizeStates[freeSlot].pendingFbH = -1;
    resizeStates[freeSlot].appliedFbW = resizeStates[freeSlot].appliedFbH = -1;
    return &resizeStates[freeSlot];
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandFirstConfigurePending --
 *
 *      True if some live toplevel has a GLFW window but has not yet
 *      had its first framebuffer size applied by
 *      TkWaylandApplyPendingResizes().  Until that first apply, the
 *      window has no trustworthy logical size: Tk's changes.width /
 *      changes.height are still the requested size, the FBO may have
 *      been sized from the raw framebuffer size, and any frame drawn
 *      now is drawn at framebuffer pixels as if they were logical
 *      pixels -- on a HiDPI / fractional-scale output that may be
 *      too large.
 *
 *      Popups / menus have no resize-state entry, so they are never
 *      blocked by this: the earlier regression where menus stopped
 *      drawing came from gating on a per-window flag that popups
 *      never cleared.
 *
 * Results:
 *      True if a first configure is still outstanding, false otherwise.
 *
 * Side effects:
 *      None.
 *
 *----------------------------------------------------------------------
 */

static int
TkWaylandFirstConfigurePending(void)
{
    int i;

    for (i = 0; i < TKWL_MAX_RESIZE_WINDOWS; i++) {
	TkWaylandResizeState *st = &resizeStates[i];
	TkWindow *winPtr;

	if (!st->window || st->appliedFbW >= 0) {
	    continue;
	}
	/*
	 * No entry / already applied: nothing outstanding.  An entry
	 * with applied < 0 is a live window waiting for its first
	 * configure -- but only if the Tk window still exists.  A
	 * stale entry for a destroyed window must not block presentation
	 * forever.
	 */
	winPtr = TkWaylandGetTkWindow(st->window);
	if (!winPtr) {
	    st->window = NULL;
	    st->pendingFbW = st->pendingFbH = -1;
	    continue;
	}
	return 1;
    }
    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandFramebufferSizeCallback --
 *
 *      Called by GLFW when the framebuffer size of a window changes.
 *      Only records the newest size in the window's resize state
 *      entry; no layout, GL, or damage work is done here.  Layout,
 *      FBO, and damage work is coalesced into
 *      TkWaylandApplyPendingResizes(), which runs once per event-loop
 *      iteration.  The GLFW callback can fire many times per drag
 *      tick, re-entrantly, mid-event-loop, so doing work here would
 *      be both wasteful and unsafe.  Intermediate sizes are dropped
 *      in favor of the newest one.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Records the pending framebuffer size in the resize state for
 *      the window.  Invalid (non-positive) sizes are ignored.  A
 *      diagnostic message is logged when the size is invalid or when
 *      no resize state slot is available.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandFramebufferSizeCallback(
    GLFWwindow *window,
    int width,
    int height)
{
    TkWaylandResizeState *st;

    if (width <= 0 || height <= 0) {
        DEBUG_LOG("FramebufferSizeCallback: invalid size %dx%d",
                  width, height);
        return;
    }
    /*
     * Never do layout / GL work inside the GLFW callback: it can fire
     * many times per drag tick, re-entrantly, mid-event-loop.  Just
     * remember the newest size; intermediates are dropped.
     */
    st = TkWaylandResizeStateFor(window, 1);
    if (!st) {
        DEBUG_LOG("FramebufferSizeCallback: no resize state slot for %dx%d",
                  width, height);
	return;
    }
    DEBUG_LOG("FramebufferSizeCallback: recording pending size %dx%d",
              width, height);
    st->pendingFbW = width;
    st->pendingFbH = height;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandEnsureFboSize --
 *
 *      Make sure the toplevel's backing-store FBO is at least fbW x fbH
 *      pixels.  Grows with 1.5x headroom, copies the old pixels top-anchored
 *      and clears only the fresh allocation.  Shrinks and growth inside the
 *      existing allocation reuse the FBO untouched.  The caller must have
 *      made window's GL context current.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May replace winPtr->privatePtr->fb.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandEnsureFboSize(
    TkWindow *winPtr,
    glfwTkInfo *infoPtr,
    GLFWwindow *window,
    int fbW,
    int fbH)
{
	    NVGLUframebuffer *oldFb = winPtr->privatePtr->fb;
	    int allocW = 0, allocH = 0;

	    if (oldFb) {
		nvgImageSize(infoPtr->vg, oldFb->image, &allocW, &allocH);
	    }
	    if (!oldFb || fbW > allocW || fbH > allocH) {
		/*
		 * Grow (with headroom) or first FBO: realloc once, copy
		 * old pixels top-anchored (NanoVG is y-down), clear only
		 * the fresh allocation so the new strip never shows raw
		 * GPU memory.
		 */
		int growW = fbW, growH = fbH;
		NVGLUframebuffer *newFb;

		if (oldFb) {
		    if (growW < allocW * 3 / 2) {
			growW = allocW * 3 / 2;
		    }
		    if (growH < allocH * 3 / 2) {
			growH = allocH * 3 / 2;
		    }
		    if (growW < fbW) {
			growW = fbW;
		    }
		    if (growH < fbH) {
			growH = fbH;
		    }
		}
		DEBUG_LOG("TkWaylandApplyPendingResizes: growing FBO %dx%d -> %dx%d "
			  "(requested %dx%d) for %s",
			  allocW, allocH, growW, growH, fbW, fbH,
			  Tk_PathName(winPtr));
		winPtr->privatePtr->fb = NULL;
		newFb = nvgluCreateFramebuffer(infoPtr->vg, growW, growH, 0);
		if (newFb) {
		    nvgluBindFramebuffer(newFb);
		    if (glCheckFramebufferStatus(GL_FRAMEBUFFER)
			    == GL_FRAMEBUFFER_COMPLETE) {
			GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);

			if (scissor) {
			    glDisable(GL_SCISSOR_TEST);
			}
			glClearColor(0.831f, 0.815f, 0.784f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			if (oldFb && oldFb->fbo != 0) {
			    int oldW = 0, oldH = 0, copyW, copyH;

			    nvgImageSize(infoPtr->vg, oldFb->image,
				    &oldW, &oldH);
			    copyW = oldW < fbW ? oldW : fbW;
			    copyH = oldH < fbH ? oldH : fbH;
			    if (copyW > 0 && copyH > 0) {
				/*
				 * Top-anchored blit: both buffers are drawn
				 * top-left origin (nvgBeginFrame uses y-down).
				 * In GL's bottom-left coordinates the content
				 * is therefore anchored at the top edge.
				 */
				glBindFramebuffer(GL_READ_FRAMEBUFFER,
					oldFb->fbo);
				glBindFramebuffer(GL_DRAW_FRAMEBUFFER,
					newFb->fbo);
				glBlitFramebuffer(0, oldH - copyH, copyW, oldH,
					0, growH - copyH, copyW, growH,
					GL_COLOR_BUFFER_BIT, GL_NEAREST);
			    }
			    if (scissor) {
				glEnable(GL_SCISSOR_TEST);
			    }
			}
			nvgluBindFramebuffer(newFb);
			winPtr->privatePtr->fb = newFb;
		    } else {
			DEBUG_LOG("FBO incomplete, keeping the old one");
			nvgluDeleteFramebuffer(newFb);
			winPtr->privatePtr->fb = oldFb;
		    }
		    nvgluBindFramebuffer(NULL);
		} else {
		    DEBUG_LOG("TkWaylandApplyPendingResizes: "
			      "FBO resize failed; keeping old FBO");
		    winPtr->privatePtr->fb = oldFb;
		}
		if (oldFb && winPtr->privatePtr->fb != oldFb) {
		    nvgluDeleteFramebuffer(oldFb);
		}
	    } else {
		DEBUG_LOG("TkWaylandApplyPendingResizes: reusing FBO %dx%d "
			  "for %dx%d (shrink or within headroom) for %s",
			  allocW, allocH, fbW, fbH, Tk_PathName(winPtr));
	    }
	    /*
	     * Else: shrink, or grow inside the headroom allocation:
	     * reuse the FBO untouched.  No copy, no clear, no realloc.
	     * The delta expose below repaints the new strip.
	     */
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandSyncFramebuffer --
 *
 *      Called by TkWaylandBeginDraw before a frame is started.  GLFW reports
 *      the new framebuffer size (and content scale) immediately, but the FBO
 *      is only resized later by TkWaylandApplyPendingResizes().  A frame
 *      drawn in between used a viewport larger than the FBO, which magnified
 *      everything (text first) until the resize was applied.  This brings
 *      only the FBO up to date, early; layout, ConfigureNotify and exposes
 *      stay deferred to TkWaylandApplyPendingResizes().
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May replace the toplevel's FBO.  Does nothing while a frame is
 *      in progress on this window.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandSyncFramebuffer(
    TkWindow *toplevelPtr)
{
    GLFWwindow *window;
    glfwTkInfo *infoPtr;
    int fbW = 0, fbH = 0, allocW = 0, allocH = 0;

    if (!toplevelPtr || !toplevelPtr->privatePtr) {
	return;
    }
    window = toplevelPtr->privatePtr->glfwWindow;
    if (!window) {
	return;
    }
    infoPtr = glfwGetWindowUserPointer(window);
    if (!infoPtr || !infoPtr->vg || (infoPtr->flags & TKWL_IS_DRAWING)) {
	return;
    }
    glfwGetFramebufferSize(window, &fbW, &fbH);
    if (fbW <= 0 || fbH <= 0) {
	return;
    }
    glfwMakeContextCurrent(window);
    if (toplevelPtr->privatePtr->fb) {
	nvgImageSize(infoPtr->vg, toplevelPtr->privatePtr->fb->image,
		&allocW, &allocH);
	if (fbW <= allocW && fbH <= allocH) {
	    return;
	}
    }
    DEBUG_LOG("TkWaylandSyncFramebuffer: FBO %dx%d -> at least %dx%d for %s",
	      allocW, allocH, fbW, fbH, Tk_PathName(toplevelPtr));
    TkWaylandEnsureFboSize(toplevelPtr, infoPtr, window, fbW, fbH);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandApplyPendingResizes --
 *
 *      One coalesced resize pass per event-loop iteration.  For each
 *      window with a pending framebuffer size, applies the newest size
 *      using a grow-only FBO with headroom (realloc only when the
 *      window outgrows the allocated FBO, and then by 1.5x, not by
 *      1px), preserving old pixels and damaging only the newly exposed
 *      strips.  On shrink, or on growth within the existing headroom,
 *      the FBO is reused untouched, since the old pixels are already
 *      correct.  Presenting happens later in DisplayAllWindows; the
 *      preserved buffer is presentable immediately.  Only re-lays-out
 *      the widget tree when the logical window size actually changed,
 *      so that a scale-only framebuffer change does not ping-pong.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May reallocate, clear, and blit the window's NanoVG
 *      framebuffer; updates the applied framebuffer size in the
 *      resize state; updates the Tk window's changes width and height;
 *      and, when the logical size changed, invokes
 *      TkWaylandMenubarResize(), GenerateConfigureNotify(), and queues
 *      expose events for the newly exposed strips (or the whole window
 *      on shrink).  Diagnostic messages are logged at various points.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandApplyPendingResizes(void)
{
    int i;

    resizeRetryNeeded = 0;

    for (i = 0; i < TKWL_MAX_RESIZE_WINDOWS; i++) {
	TkWaylandResizeState *st = &resizeStates[i];
	GLFWwindow *window;
	TkWindow *winPtr;
	glfwTkInfo *infoPtr;
	int firstApply, fbW, fbH, oldWinW, oldWinH, newWinW, newWinH;

	if (!st->window || st->pendingFbW < 0) {
	    continue;
	}
	window = st->window;
	fbW = st->pendingFbW;
	fbH = st->pendingFbH;
	st->pendingFbW = st->pendingFbH = -1;
	if (fbW == st->appliedFbW && fbH == st->appliedFbH) {
	    continue;
	}
	winPtr = TkWaylandGetTkWindow(window);
	if (!winPtr) {
	    DEBUG_LOG("TkWaylandApplyPendingResizes: No Tk window!");
	    continue;		/* Window is gone: drop the size. */
	}
	infoPtr = glfwGetWindowUserPointer(window);
	if (!winPtr->privatePtr || !infoPtr || !infoPtr->vg) {
	    /*
	     * The window exists but is not fully set up yet (GLFW reports
	     * the initial framebuffer size during creation).  Keep the size
	     * pending and retry on the next pass; dropping it here left
	     * appliedFb at -1 so the first layout/menubar pass only ran on
	     * the first user resize.
	     */
	    DEBUG_LOG("TkWaylandApplyPendingResizes: %s not ready, retrying",
		      Tk_PathName(winPtr));
	    st->pendingFbW = fbW;
	    st->pendingFbH = fbH;
	    resizeRetryNeeded = 1;
	    continue;
	}
	firstApply = (st->appliedFbW < 0);
	DEBUG_LOG("TkWaylandApplyPendingResizes: applying %dx%d to %s",
		  fbW, fbH, Tk_PathName(winPtr));

	oldWinW = winPtr->changes.width;
	oldWinH = winPtr->changes.height;
	glfwGetWindowSize(window, &newWinW, &newWinH);
	/*
	 * First apply only: if Tk's stored size is (nearly) the raw
	 * framebuffer size, it was seeded from the framebuffer before
	 * the compositor configure arrived. Recover the logical
	 * size from the content scale instead of trusting it, so the
	 * layout that follows is built for logical pixels.  GLFW
	 * returns the scale the compositor actually assigned; on a
	 * 1x output this is a no-op (fb / 1 == fb, and GetWindowSize
	 * already agrees).
	 */
	if (firstApply) {
	    float xscale = 1.0f, yscale = 1.0f;
	    glfwGetWindowContentScale(window, &xscale, &yscale);
	    if (xscale > 0.0f && yscale > 0.0f) {
		int scaledW = (int)(fbW / xscale + 0.5f);
		int scaledH = (int)(fbH / yscale + 0.5f);
		/*
		 * Only correct when the stored size looks like raw
		 * framebuffer pixels, not a real logical size.
		 */
		if (newWinW == fbW && newWinH == fbH
			&& (scaledW != newWinW || scaledH != newWinH)) {
		    DEBUG_LOG("TkWaylandApplyPendingResizes: first apply, "
			      "correcting framebuffer-seeded logical %dx%d -> "
			      "%dx%d (scale %g x %g)",
			      newWinW, newWinH, scaledW, scaledH,
			      (double)xscale, (double)yscale);
		    newWinW = scaledW;
		    newWinH = scaledH;
		}
	    }
	}
	if (newWinW <= 0 || newWinH <= 0) {
	    DEBUG_LOG("TkWaylandApplyPendingResizes: invalid logical size %dx%d",
		      newWinW, newWinH);
	    st->pendingFbW = fbW;
	    st->pendingFbH = fbH;
	    resizeRetryNeeded = 1;
	    continue;
	}
	DEBUG_LOG("TkWaylandApplyPendingResizes: logical size %dx%d "
		  "(was %dx%d) for %s",
		  newWinW, newWinH, oldWinW, oldWinH, Tk_PathName(winPtr));

	glfwMakeContextCurrent(window);
	TkWaylandEnsureFboSize(winPtr, infoPtr, window, fbW, fbH);
	st->appliedFbW = fbW;
	st->appliedFbH = fbH;

	winPtr->changes.width = newWinW;
	winPtr->changes.height = newWinH;
	/*
	 * Only re-lay-out when the logical size actually changed
	 * (a scale-only framebuffer change must not ping-pong).
	 */
	if (newWinW != oldWinW || newWinH != oldWinH) {
	    DEBUG_LOG("TkWaylandApplyPendingResizes: configuring %s",
		      Tk_PathName(winPtr));
	    TkWaylandMenubarResize(winPtr);
	    GenerateConfigureNotify(winPtr, 1);
	    /*
	     * Damage only the newly exposed strips.  Everything else
	     * is preserved pixels; ExposeSubtree() over the whole tree
	     * forced every widget to re-render (NanoVG text included)
	     * on every drag tick, which was most of the lag.  Children
	     * whose allocation changed repaint via their own
	     * ConfigureNotify/display procs.
	     */
	    if (winPtr->privatePtr->fb) {
		tkWaylandInvalidateClipRectsForTree(winPtr);
		DEBUG_LOG("TkWaylandApplyPendingResizes: damaging strips for %s",
			  Tk_PathName(winPtr));
		if (newWinW > oldWinW) {
		    TkWaylandQueueExposeEvent(winPtr, oldWinW, 0,
			    newWinW - oldWinW, newWinH);
		}
		if (newWinH > oldWinH) {
		    TkWaylandQueueExposeEvent(winPtr, 0, oldWinH,
			    newWinW, newWinH - oldWinH);
		}
		if (newWinW <= oldWinW && newWinH <= oldWinH) {
		    TkWaylandQueueExposeEvent(winPtr, 0, 0, newWinW, newWinH);
		}
	    }
	}
	/*
	 * First application with an unchanged logical size: the block above
	 * did not run, so the menubar was never laid out and nothing was
	 * exposed.  Do both now so menus draw without needing a resize.
	 */
	if (firstApply && newWinW == oldWinW && newWinH == oldWinH
		&& winPtr->privatePtr->fb) {
	    DEBUG_LOG("TkWaylandApplyPendingResizes: initial layout for %s",
		      Tk_PathName(winPtr));
	    TkWaylandMenubarResize(winPtr);
	    tkWaylandInvalidateClipRectsForTree(winPtr);
	    ExposeSubtree(winPtr);
	}
	/*
	 * Scale-only change (e.g. the fractional scale arriving after the
	 * first configure): the logical size is the same, so nothing above
	 * repainted, but the FBO now has a different pixel size and the old
	 * pixels were drawn at the old scale.  Repaint everything.
	 */
	if (!firstApply && newWinW == oldWinW && newWinH == oldWinH
		&& winPtr->privatePtr->fb) {
	    DEBUG_LOG("TkWaylandApplyPendingResizes: scale-only change for %s",
		      Tk_PathName(winPtr));
	    tkWaylandInvalidateClipRectsForTree(winPtr);
	    ExposeSubtree(winPtr);
	}
    }
}

/*
 *----------------------------------------------------------------------
 *
 * GenerateConfigureNotify --
 *
 *      Recursively deliver ConfigureNotify events for a window and its
 *      mapped, non-toplevel descendants.  The traversal visits
 *      children first (depth-first) and then, when includeWin is
 *      non-zero, issues a TkDoConfigureNotify() for the window itself.
 *      Mapped toplevel children are skipped, since their configuration
 *      is handled through their own paths.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Calls TkDoConfigureNotify() for winPtr when includeWin is
 *      non-zero, and for each mapped non-toplevel descendant
 *      encountered during the recursive traversal.  A diagnostic
 *      message is logged for each window notified.
 *
 *----------------------------------------------------------------------
 */

static void
GenerateConfigureNotify(
    TkWindow *winPtr,
    int includeWin)
{
    TkWindow *childPtr;

    for (childPtr = winPtr->childList; childPtr != NULL;
            childPtr = childPtr->nextPtr) {
        if (!Tk_IsMapped(childPtr) || Tk_IsTopLevel(childPtr)) {
            continue;
        }
        GenerateConfigureNotify(childPtr, 1);
    }
    if (includeWin) {
	DEBUG_LOG("GenerateConfigureNotify:  %s", Tk_PathName(winPtr));
        TkDoConfigureNotify(winPtr);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWindowFocusCallback --
 *
 *      Called when window gains or loses focus.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Generates FocusIn/FocusOut events.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandWindowFocusCallback(
    GLFWwindow *window,
    int focused)
{
    glfwTkInfo *infoPtr = glfwGetWindowUserPointer(window);
    TkWindow *winPtr = TkWaylandGetTkWindow(window);

    if (!focused) {
	keyRepeatPossible = 0;	/* GLFW stops repeating on keyboard leave. */
    }
    DEBUG_LOG("TkWaylandWindowFocusCallback: %s for %s",
	      focused ? "focus" : "unfocus",
	      Tk_PathName(winPtr));

    XEvent event;

    if (!winPtr) {
        return;
    }

    if (focused) {
        /*
         * Create an IBus input context for this toplevel if one does not
         * exist yet.  This is the correct point to do it: the window is
         * mapped and the compositor has given it focus, so the IBus daemon
         * can associate the context with the correct surface.
         * TkWaylandIbusCreateContext is idempotent (returns TCL_OK if the
         * context already exists).
         */
        TkMainInfo *info = TkGetMainInfoList();
        if (info) {
            TkWaylandIbusCreateContext(info->interp, (Tk_Window)winPtr);
        }
        TkWaylandIbusFocusIn((Tk_Window)winPtr);
    } else {
        TkWaylandIbusFocusOut((Tk_Window)winPtr);
    }

    memset(&event, 0, sizeof(XEvent));
    event.type = focused ? FocusIn : FocusOut;
    event.xfocus.serial      = LastKnownRequestProcessed(winPtr->display)++;
    event.xfocus.send_event  = False;
    event.xfocus.display     = winPtr->display;
    event.xfocus.window      = Tk_WindowId((Tk_Window)winPtr);
    event.xfocus.mode        = NotifyNormal;
    event.xfocus.detail      = NotifyAncestor;

    Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);
    TkGenerateActivateEvents(winPtr, focused);
    if (infoPtr->flags & TKWL_NEVER_FOCUSED) {
	DEBUG_LOG("FocusCallback: generating Expose for %s",
	       Tk_PathName(winPtr));
	TkWaylandQueueExposeEvent(winPtr,
	    0, 0, Tk_Width(winPtr), Tk_Height(winPtr));
    }
    infoPtr->flags &= ~TKWL_NEVER_FOCUSED;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWindowIconifyCallback --
 *
 *      Called when window is iconified or restored.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Generates Map/Unmap events.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandWindowIconifyCallback(
			       GLFWwindow *window,
			       int iconified)
{
    TkWindow *winPtr = TkWaylandGetTkWindow(window);
    DEBUG_LOG("TkWaylandWindowIconifyCallback: %s", Tk_PathName(winPtr));

    XEvent event;

    if (!winPtr) {
        return;
    }

    if (iconified) {
        memset(&event, 0, sizeof(XEvent));
        event.type = UnmapNotify;
        event.xunmap.serial     = LastKnownRequestProcessed(winPtr->display)++;
        event.xunmap.send_event  = False;
        event.xunmap.display     = winPtr->display;
        event.xunmap.event       = Tk_WindowId((Tk_Window)winPtr);
        event.xunmap.window      = Tk_WindowId((Tk_Window)winPtr);
        event.xunmap.from_configure = False;

        Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);
        winPtr->flags &= ~TK_MAPPED;
    } else {
        memset(&event, 0, sizeof(XEvent));
        event.type = MapNotify;
        event.xmap.serial       = LastKnownRequestProcessed(winPtr->display)++;
        event.xmap.send_event    = False;
        event.xmap.display       = winPtr->display;
        event.xmap.event         = Tk_WindowId((Tk_Window)winPtr);
        event.xmap.window        = Tk_WindowId((Tk_Window)winPtr);
        event.xmap.override_redirect = winPtr->atts.override_redirect;

        Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);
        winPtr->flags |= TK_MAPPED;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWindowMaximizeCallback --
 *
 *      Called when window is maximized or restored.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Updates window state in WmInfo.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandWindowMaximizeCallback(
				GLFWwindow *window,
				int maximized)
{

    TkWindow *winPtr = TkWaylandGetTkWindow(window);

    if (!winPtr) {
        return;
    }

    /* Update WmInfo zoomed state if WM info exists. */
    if (winPtr->wmInfoPtr) {
        WmInfo *wmPtr = (WmInfo *)winPtr->wmInfoPtr;
        wmPtr->attributes.zoomed = maximized;
        wmPtr->reqState.zoomed = maximized;
    }

    /* Note: No X event needed for maximize state changes. */
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandCursorEnterCallback --
 *
 *      Called by GLFW when the cursor enters or leaves the GLFW window
 *      client area.  Feeds the transition to the generic pointer module
 *      (tkPointer.c), which generates the proper Enter/Leave event chains
 *      and, on leave.
 *
 *      This is distinct from the widget-level crossing logic in
 *      Tk_UpdatePointer (called by TkWaylandCursorPosCallback), which tracks
 *      transitions between child widgets while the pointer is already inside
 *      the GLFW window.  This callback handles the coarser, compositor-level
 *      event that GLFW delivers when the pointer crosses the window border.
 *
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Queues an EnterNotify or LeaveNotify XEvent.
 *
 *----------------------------------------------------------------------
 */


static void
TkWaylandCursorEnterCallback(
			     GLFWwindow *window,
			     int entered)		/* GLFW_TRUE if entered, GLFW_FALSE if left */
{
    TkWindow *winPtr = TkWaylandGetTkWindow(window);
    double xpos, ypos;
    int winX = 0, winY = 0;
    Tk_Window target = NULL;
    XEvent event;

    if (!winPtr) {
        return;
    }

    glfwGetCursorPos(window, &xpos, &ypos);

    /*
     * Menubar intercept: the always-visible menubar strip is not part of
     * the popup stack and has no window of its own to receive motion
     * events, so it must be hit-tested explicitly here, regardless of
     * whether a popup menu is currently active.
     */
    TkWaylandMenubarHandleMotion(winPtr, (int)xpos, (int)ypos);

    /*
     * Menu intercept: while a popup menu stack is active, cursor enter/leave
     * events are forwarded to the menu hit-test logic. This ensures that
     * menu highlights update even if the cursor briefly leaves the GLFW
     * window and re-enters.
     */
    if (TkWaylandMenuPopupActive()) {
        TkWaylandMenuHandlePointerMotion((int)xpos, (int)ypos);
        /* Force immediate redraw of the menu to show highlight changes. */
        TkWaylandMenuRedrawActive();
    }

    /*
     * Tell the cursor module which GLFW window (if any) contains the
     * pointer, so TkpSetCursor applies cursors to the right surface.
     */
    TkWaylandCursorPointerWindow(entered ? window : NULL);

    if (entered) {
        target = TkWaylandPointerTarget((int) xpos, (int) ypos, (Tk_Window) winPtr);
    }

    memset(&event, 0, sizeof(XEvent));
    event.type = entered ? EnterNotify : LeaveNotify;
    event.xcrossing.serial      = LastKnownRequestProcessed(winPtr->display)++;
    event.xcrossing.send_event  = False;
    event.xcrossing.display     = winPtr->display;
    event.xcrossing.window      = Tk_WindowId((Tk_Window)winPtr);
    event.xcrossing.root        = RootWindow(winPtr->display, winPtr->screenNum);
    event.xcrossing.subwindow   = None;
    event.xcrossing.time        = (Time)(glfwGetTime() * 1000.0);
    event.xcrossing.x           = (int)xpos;
    event.xcrossing.y           = (int)ypos;
    event.xcrossing.x_root      = winX + (int)xpos;
    event.xcrossing.y_root      = winY + (int)ypos;
    event.xcrossing.mode        = NotifyNormal;
    event.xcrossing.detail      = NotifyAncestor;
    event.xcrossing.same_screen = True;
    event.xcrossing.focus       = True;
    event.xcrossing.state       = glfwButtonState | glfwModifierState;

    Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);

    /*
     * On leave, clear lastWinPtr so TkWaylandCursorPosCallback generates a
     * fresh EnterNotify for the correct child widget when the pointer
     * re-enters, rather than suppressing it because lastWinPtr still
     * matches the stale target from before the pointer left.
     */
    Tk_UpdatePointer(target, (int) xpos, (int) ypos,
		     glfwButtonState | glfwModifierState);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandCursorPosCallback --
 *
 *       Called when cursor position changes.  Hands the position to the
 *       generic pointer module (tkPointer.c), which owns the generation of
 *       MotionNotify, EnterNotify and LeaveNotify events, applies
 *       grab/restrict routing, and updates the cursor via TkpSetCursor.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Generates MotionNotify, EnterNotify, and LeaveNotify events.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandCursorPosCallback(
			   GLFWwindow *window,
			   double xpos,
			   double ypos)
{
    TkWindow *winPtr = TkWaylandGetTkWindow(window);
    XEvent event;

    /*
     * Menubar intercept: same reasoning as TkWaylandCursorEnterCallback --
     * the menubar strip needs hover updates regardless of whether a menu
     * popup is currently posted, and it isn't reachable through
     * TkWaylandMenuHandlePointerMotion() below (that only hit-tests
     * menuStack[] entries, and the menubar itself is never pushed onto
     * that stack).
     */
    TkWaylandMenubarHandleMotion(winPtr, (int)xpos, (int)ypos);

    /*
     * Menu intercept: while a popup menu stack is active all pointer motion
     * is forwarded to the menu hit-test logic.  The menu subsurfaces have no
     * GLFW window and receive no direct input, so this callback is their sole
     * source of motion events.
     */
    if (TkWaylandMenuPopupActive()) {
        TkWaylandMenuHandlePointerMotion((int)xpos, (int)ypos);
        /* Force immediate redraw of the menu to show highlight changes. */
        TkWaylandMenuRedrawActive();
        return;
    }

    if (!winPtr) {
        return;
    }

    TkWaylandCursorPointerWindow(window);

    /*
     * The toplevel coordinates are the same as the root coordinates since
     * every toplevel is treated as having position (0, 0).
     */
    Tk_UpdatePointer(TkWaylandPointerTarget((int) xpos, (int) ypos,
				       (Tk_Window) winPtr), (int) xpos, (int) ypos,
		     glfwButtonState | glfwModifierState);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandMouseButtonCallback --
 *
 *      Called when mouse button is pressed or released.  Updates the
 *      tracked button state and hands it to the generic pointer module
 *      (tkPointer.c), which generates the ButtonPress/ButtonRelease
 *      events and manages the implicit button grab (restrict window).
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May queue button events and change the grab state.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandMouseButtonCallback(
			     GLFWwindow *window,
			     int button,
			     int action,
			     int mods)
{
    TkWindow *winPtr = TkWaylandGetTkWindow(window);
    double xpos, ypos;
    unsigned int buttonMask = 0;

    if (!winPtr) {
        return;
    }

    /* Get cursor position. */
    glfwGetCursorPos(window, &xpos, &ypos);

    /*
     * Menubar intercept: a click on the menubar strip itself is handled
     * here first, *before* the popup-stack check below. The menubar is
     * always-visible toplevel chrome, not a posted popup, so it is never
     * part of the menu popup stack and TkWaylandMenuPopupActive() is false
     * the first time a user clicks e.g. "File" (no stack posted yet). If
     * we only checked TkWaylandMenuPopupActive() here, that first click
     * would fall straight through to Tk_CoordsToWindow() below and be
     * delivered as an ordinary click to whatever widget is underneath the
     * menubar, and no cascade would ever post.
     */
    if (action == GLFW_PRESS &&
        TkWaylandMenubarHandleClick(winPtr, (int)xpos, (int)ypos, 1)) {
        return;
    }

    /*
     * Menu intercept: while a popup menu stack is active, button presses
     * are routed exclusively to the menu hit-test / dismiss logic.
     * TkWaylandMenuHandlePointerButton only acts on press (not release);
     * releases are swallowed so they don't also activate a widget under
     * the now-dismissed stack.
     *
     * evdev button codes: left=0x110, right=0x111, middle=0x112.
     * wl_pointer delivers these directly; we map from GLFW here.
     */
    if (TkWaylandMenuPopupActive()) {
        if (action == GLFW_PRESS) {
            int evdevBtn = (button == GLFW_MOUSE_BUTTON_LEFT)   ? 0x110 :
		(button == GLFW_MOUSE_BUTTON_RIGHT)  ? 0x111 : 0x112;
            TkWaylandMenuHandlePointerButton(
					     (int)xpos, (int)ypos,
					     evdevBtn,
					     WL_POINTER_BUTTON_STATE_PRESSED);
            /* Force redraw after button click to update state. */
            TkWaylandMenuRedrawActive();
        }
        /* Swallow both press and release -- do not deliver to Tk widgets. */
        return;
    }
    Tk_Window target = TkWaylandPointerTarget((int) xpos, (int) ypos,
					 (Tk_Window) winPtr);

    /* Update modifier state. */
    glfwModifierState = 0;
    if (mods & GLFW_MOD_SHIFT)
        glfwModifierState |= ShiftMask;
    if (mods & GLFW_MOD_CONTROL)
        glfwModifierState |= ControlMask;
    if (mods & GLFW_MOD_ALT)
        glfwModifierState |= Mod1Mask;
    if (mods & GLFW_MOD_SUPER)
        glfwModifierState |= Mod4Mask;


    /*
     * Map GLFW button to an X11 button mask. X buttons 4-7 are the wheel
     * axes and arrive via TkWaylandScrollCallback instead, so back/forward
     * are X buttons 8/9, which Tk 9 carries as Button4Mask/Button5Mask in
     * the state (see Tk_GetButtonMask and the win port's XBUTTON mapping);
     * tkPointer.c's Button1..Button9 diff loop then delivers them as
     * <Button-8>/<Button-9>. GLFW buttons 6-8 have no Tk mask or button
     * number and are dropped, matching the other ports' five-button limit.
     */
    switch (button) {
    case GLFW_MOUSE_BUTTON_LEFT:
	buttonMask = Button1Mask;
	break;

    case GLFW_MOUSE_BUTTON_MIDDLE:
	buttonMask = Button2Mask;
	break;

    case GLFW_MOUSE_BUTTON_RIGHT:
	buttonMask = Button3Mask;
	break;

    case GLFW_MOUSE_BUTTON_4:	/* back -> X button 8 */
	buttonMask = Button4Mask;
	break;

    case GLFW_MOUSE_BUTTON_5:	/* forward -> X button 9 */
	buttonMask = Button5Mask;
	break;

    default:
	return;
    }

    /* Update button state. */
    if (action == GLFW_PRESS) {
        glfwButtonState |= buttonMask;
	/* Clicking on a widget should give it focus. */
	if (target) {
	    TkSetFocusWin((TkWindow *)target, 0);
	}
    } else {
        glfwButtonState &= ~buttonMask;
    }

    /*
     * tkPointer.c diffs the button bits in this state against its last
     * known state and queues the ButtonPress/ButtonRelease itself, with
     * implicit-grab (restrict window) routing.
     */
    Tk_UpdatePointer(target, (int) xpos, (int) ypos,
		     glfwButtonState | glfwModifierState);
}


/*
 *----------------------------------------------------------------------
 *
 * TkWaylandScrollCallback --
 *
 *      Called when scroll wheel is used. Generates MouseWheelEvent
 *      for <MouseWheel> bindings and ButtonPress 4/5 for compat.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Queues MouseWheel events.
 *
 *----------------------------------------------------------------------
 */

#define MouseWheelEvent 38

static void
TkWaylandScrollCallback(
            GLFWwindow *window,
            double xoffset,
            double yoffset)
{
    TkWindow *winPtr = TkWaylandGetTkWindow(window);
    if (!winPtr) {
        return;
    }

    double xpos, ypos;
    glfwGetCursorPos(window, &xpos, &ypos);

    if (TkWaylandMenuPopupActive()) {
        /* Let menu handle scroll if active - could dismiss or scroll. */
        return;
    }

    /* Coords to child window. */
    Tk_Window target = TkWaylandPointerTarget((int)xpos, (int)ypos, (Tk_Window)winPtr);
    if (!target) {
        target = (Tk_Window)winPtr;
    }
    TkWindow *targetPtr = (TkWindow *)target;
    int tgtRootX = 0, tgtRootY = 0;
    Tk_GetRootCoords(target, &tgtRootX, &tgtRootY);

    /* GLFW gives fractional offsets for high-res touchpads.
     * Accumulate remainder so small deltas aren't lost.
     * Use thread-local static for simplicity - one pointer per thread.
     */
    static double yRemainder = 0.0;
    static double xRemainder = 0.0;

    yRemainder += yoffset;
    xRemainder += xoffset;

    /* Process vertical scroll. */
    while (fabs(yRemainder) >= 0.01) {
        /* Clamp to one notch per event to match Tk expectations */
        double use = yRemainder;
        if (use > 1.0) use = 1.0;
        if (use < -1.0) use = -1.0;

        long delta = (long)(use * 120.0); /* Tk: 120 per detent */

        /* MouseWheelEvent for <MouseWheel>. */
        XEvent event;
        memset(&event, 0, sizeof(XEvent));
        event.type = MouseWheelEvent;
        event.xbutton.serial = LastKnownRequestProcessed(targetPtr->display)++;
        event.xbutton.send_event = False;
        event.xbutton.display = targetPtr->display;
        event.xbutton.window = Tk_WindowId(targetPtr);
        event.xbutton.root = RootWindow(targetPtr->display, targetPtr->screenNum);
        event.xbutton.subwindow = None;
        event.xbutton.time = (Time)(glfwGetTime() * 1000.0);
        event.xbutton.x = (int)xpos - tgtRootX;
        event.xbutton.y = (int)ypos - tgtRootY;
        event.xbutton.x_root = (int)xpos;
        event.xbutton.y_root = (int)ypos;
        event.xbutton.state = glfwButtonState | glfwModifierState;
        event.xbutton.button = delta;
        event.xbutton.same_screen = True;
        Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);

        /* Compat Button-4/5 for <Button-4>/<Button-5> bindings. */
        XEvent bevent;
        memset(&bevent, 0, sizeof(XEvent));
        bevent.type = ButtonPress;
        bevent.xbutton.serial = LastKnownRequestProcessed(targetPtr->display)++;
        bevent.xbutton.send_event = False;
        bevent.xbutton.display = targetPtr->display;
        bevent.xbutton.window = Tk_WindowId(targetPtr);
        bevent.xbutton.root = RootWindow(targetPtr->display, targetPtr->screenNum);
        bevent.xbutton.subwindow = None;
        bevent.xbutton.time = (Time)(glfwGetTime() * 1000.0);
        bevent.xbutton.x = (int)xpos - tgtRootX;
        bevent.xbutton.y = (int)ypos - tgtRootY;
        bevent.xbutton.x_root = (int)xpos;
        bevent.xbutton.y_root = (int)ypos;
        bevent.xbutton.state = glfwButtonState | glfwModifierState;
        bevent.xbutton.button = (delta > 0 ? 4 : 5);
        bevent.xbutton.same_screen = True;
        Tk_QueueWindowEvent(&bevent, TCL_QUEUE_TAIL);

        bevent.type = ButtonRelease;
        bevent.xbutton.serial = LastKnownRequestProcessed(targetPtr->display)++;
        Tk_QueueWindowEvent(&bevent, TCL_QUEUE_TAIL);

        yRemainder -= use;
        /*
         * Only one notch per callback to avoid flooding;
         * remainder will be processed on next axis event.
         */
        break;
    }

    /* Process horizontal scroll - generates Shift+MouseWheel style. */
    while (fabs(xRemainder) >= 0.01) {
        double use = xRemainder;
        if (use > 1.0) use = 1.0;
        if (use < -1.0) use = -1.0;

        long delta = (long)(use * 120.0);

        XEvent event;
        memset(&event, 0, sizeof(XEvent));
        event.type = MouseWheelEvent;
        event.xbutton.serial = LastKnownRequestProcessed(targetPtr->display)++;
        event.xbutton.send_event = False;
        event.xbutton.display = targetPtr->display;
        event.xbutton.window = Tk_WindowId(targetPtr);
        event.xbutton.root = RootWindow(targetPtr->display, targetPtr->screenNum);
        event.xbutton.subwindow = None;
        event.xbutton.time = (Time)(glfwGetTime() * 1000.0);
        event.xbutton.x = (int)xpos - tgtRootX;
        event.xbutton.y = (int)ypos - tgtRootY;
        event.xbutton.x_root = (int)xpos;
        event.xbutton.y_root = (int)ypos;
        /*
         *  Mark horizontal: Tk convention is to add Shift or use separate handling.
         * We set state with ShiftMask already if user holds Shift, but for
         * pure horizontal we queue with Button 6/7 compat and MouseWheel with
         * horizontal flag in state. Use bit 1 for horizontal (matching X11).
         */
        event.xbutton.state = glfwButtonState | glfwModifierState;
        event.xbutton.button = delta;
        event.xbutton.same_screen = True;
        /*
         * For horizontal, Tk's generic handling checks xoffset separately;
         * we queue as MouseWheel and also as Button 6/7.
         */
        Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);

        XEvent bevent;
        memset(&bevent, 0, sizeof(XEvent));
        bevent.type = ButtonPress;
        bevent.xbutton.serial = LastKnownRequestProcessed(targetPtr->display)++;
        bevent.xbutton.display = targetPtr->display;
        bevent.xbutton.window = Tk_WindowId(targetPtr);
        bevent.xbutton.root = RootWindow(targetPtr->display, targetPtr->screenNum);
        bevent.xbutton.x = (int)xpos - tgtRootX;
        bevent.xbutton.y = (int)ypos - tgtRootY;
        bevent.xbutton.x_root = (int)xpos;
        bevent.xbutton.y_root = (int)ypos;
        bevent.xbutton.state = glfwButtonState | glfwModifierState;
        bevent.xbutton.button = (delta > 0 ? 6 : 7);
        bevent.xbutton.same_screen = True;
        Tk_QueueWindowEvent(&bevent, TCL_QUEUE_TAIL);
        bevent.type = ButtonRelease;
        bevent.xbutton.serial = LastKnownRequestProcessed(targetPtr->display)++;
        Tk_QueueWindowEvent(&bevent, TCL_QUEUE_TAIL);

        xRemainder -= use;
        break;
    }
}


/*
 *----------------------------------------------------------------------
 *
 * TkWaylandKeyCallback --
 *
 *      Called whenever a key is pressed or released.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Generates KeyPress/KeyRelease events + full menu keyboard navigation.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandKeyCallback(GLFWwindow *window,
                     int key,
                     int scancode,
                     int action,
                     int mods)
{
    TkWindow *winPtr = TkWaylandGetTkWindow(window);

    /*
     * GLFW repeats the last pressed key while it is held, if the keymap
     * says it repeats; any other key event stops the repeat.
     */
    keyRepeatPossible = action != GLFW_RELEASE && (xkbState.state == NULL
	    || xkb_keymap_key_repeats(xkb_state_get_keymap(xkbState.state),
		    scancode + 8));
    if (!winPtr) return;

    /*
     * Duplicate-event guard.
     *
     * Something is delivering a second key-down for the same physical
     * actuation of Control-v -- and, in principle, for every other
     * Ctrl-combo, just less visibly. Earlier this guard only coalesced
     * two back-to-back events with an *identical* action (PRESS+PRESS).
     * That didn't fix it, which means the second delivery is most
     * likely arriving as PRESS followed almost immediately by REPEAT --
     * a different `action` value -- so the action-matching check let it
     * straight through. Broadened here to coalesce any PRESS/REPEAT for
     * the same scancode that arrives within the window, regardless of
     * which of the two actions it is tagged with. 12ms is comfortably
     * below any real OS auto-repeat interval (even fast repeat-rate
     * settings top out well above that), so genuine held-key repeat for
     * navigation/deletion keys is unaffected.
     */
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        static int    lastScancode = -1;
        static double lastTime     = -1.0;
        double now = glfwGetTime();

        if (scancode == lastScancode &&
            lastTime >= 0.0 && (now - lastTime) < 0.012) {
            lastTime = now;
            return;
        }

        lastScancode = scancode;
        lastTime     = now;
    }

    TkWaylandUpdateKeyboardModifiers(mods);

    uint32_t xkb_keycode = (uint32_t)(scancode + 8);
    KeySym keysym = xkb_state_key_get_one_sym(xkbState.state, xkb_keycode);

    int isFunctionKey = (keysym >= XKB_KEY_F1 && keysym <= XKB_KEY_F35);
    int isAccelChord  = (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT |
                                 GLFW_MOD_SUPER)) != 0;

    if (isAccelChord && action != GLFW_RELEASE) {
        DEBUG_LOG("TkWaylandKeyCallback: "
	  "AccelChord: scancode=%d action=%d mods=0x%x keysym=0x%lx time=%f",
	  scancode, action, mods, (unsigned long)keysym, glfwGetTime());
    }

    bool imeHandled = false;

    /*
     * IME gating:
     * - IME receives ALL keys except:
     *     * function keys
     *     * accelerator chords (Ctrl/Alt/Super)
     * - If IME handles the key, stop.
     * - Otherwise ALWAYS fall through to Tk/menu.
     */
    if (action == GLFW_PRESS) {
        uint32_t keyval = (uint32_t)keysym;

        uint32_t state = 0;
        if (mods & GLFW_MOD_SHIFT)     state |= ShiftMask;
        if (mods & GLFW_MOD_CONTROL)   state |= ControlMask;
        if (mods & GLFW_MOD_ALT)       state |= Mod1Mask;
        if (mods & GLFW_MOD_SUPER)     state |= Mod4Mask;
        if (mods & GLFW_MOD_CAPS_LOCK) state |= LockMask;
        if (mods & GLFW_MOD_NUM_LOCK)  state |= Mod2Mask;

        if (!isFunctionKey && !isAccelChord) {
            imeHandled = TkWaylandIbusProcessKey((Tk_Window)winPtr,
                                                 keyval, xkb_keycode, state);
        }

        lastKeyWasImeHandled = imeHandled;

        if (imeHandled) {
            return;
        }
    } else if (action == GLFW_RELEASE) {
        /*
         * A release can't be IME-consumed under this gating (only
         * GLFW_PRESS is forwarded to IBus above), and clearing the
         * flag here ensures a stray release never leaves a stale
         * "suppress the next char" state hanging around.
         */
        lastKeyWasImeHandled = false;
    }

    /* F10 toggles menubar. */
    if (action == GLFW_PRESS && keysym == XKB_KEY_F10) {
        if (!TkWaylandMenuActive()) {
            TkWaylandMenubarActivateFirst(winPtr);
        } else {
            TkWaylandMenuDismissAll();
        }
        return;
    }

    /* Menu navigation. */
    if (TkWaylandMenuActive()) {
        Tk_Window menuWin = TkWaylandMenuGetTopmostWindow();
        if (!menuWin) return;

        TkWindow *tkwin = (TkWindow *)menuWin;
        TkMenu *menuPtr = (TkMenu *)tkwin->instanceData;
        if (!menuPtr) return;

        int stackDepth = TkWaylandMenuGetDepth();
        bool isMenubar = (menuPtr->menuType == MENUBAR);

        if (action == GLFW_PRESS || action == GLFW_REPEAT) {

            if (keysym == XKB_KEY_Escape) {
                TkWaylandMenuHandleEscape();
                return;
            }

            switch (keysym) {

            case XKB_KEY_Up:
            case XKB_KEY_KP_Up:
            case XKB_KEY_Down:
            case XKB_KEY_KP_Down: {
                int dir = (keysym == XKB_KEY_Up || keysym == XKB_KEY_KP_Up) ? -1 : 1;
                int current = menuPtr->active;
                int count = menuPtr->numEntries;
                int newIdx = current;

                for (int i = 1; i <= count; i++) {
                    int idx = (current + dir * i + count) % count;
                    TkMenuEntry *me = menuPtr->entries[idx];
                    if (me && me->type != SEPARATOR_ENTRY && me->state != ENTRY_DISABLED) {
                        newIdx = idx;
                        break;
                    }
                }

                if (newIdx != current) {
                    /*
                     * Use the wrapper, not TkActivateMenuEntry() directly --
                     * mouse hover (MenuMouseMotion) and Left/Right menubar
                     * moves (TkWaylandMenubarMove) already go through
                     * WaylandActivateMenuEntry() to fire <<MenuSelect>>.
                     */
                    TkWaylandActivateMenuEntry(menuPtr, newIdx);
                    TkWaylandMenuRedrawActive();
                }
                break;
            }

            case XKB_KEY_Left:
            case XKB_KEY_KP_Left:
                if (stackDepth == 0) break;

                if (isMenubar) {
                    TkWaylandMenubarMove(winPtr, -1);
                } else {
                    if (stackDepth > 1) {
                        TkWaylandMenuPopToDepth(stackDepth - 1);
                        TkWaylandMenuRedrawActive();
                    } else if (TkWaylandMenuStackRootIsMenubar()) {
                        TkWaylandMenubarMove(winPtr, -1);
                    }
                }
                break;

            case XKB_KEY_Right:
            case XKB_KEY_KP_Right:
                if (stackDepth == 0) break;

                if (isMenubar) {
                    TkWaylandMenubarMove(winPtr, +1);
                } else {
                    TkMenuEntry *mePtr = (menuPtr->active >= 0) ?
                        menuPtr->entries[menuPtr->active] : NULL;

                    if (mePtr && mePtr->type == CASCADE_ENTRY && mePtr->namePtr) {
                        TkWaylandMenuOpenCascade(menuPtr, mePtr);
                    } else if (stackDepth == 1 && TkWaylandMenuStackRootIsMenubar()) {
                        TkWaylandMenubarMove(winPtr, +1);
                    }
                }
                break;

            case XKB_KEY_Return:
            case XKB_KEY_KP_Enter:
            case XKB_KEY_space:
                if (menuPtr->active >= 0) {
                    TkMenuEntry *mePtr = menuPtr->entries[menuPtr->active];
                    if (mePtr) {
                        if (mePtr->type == CASCADE_ENTRY && mePtr->namePtr) {
                            TkWaylandMenuOpenCascade(menuPtr, mePtr);
                        } else if (mePtr->type == TEAROFF_ENTRY) {
                            /*
                             * TkInvokeMenu() is a no-op for tearoff
                             * entries; run ::tk::TearOffMenu (which also
                             * dismisses the menu stack).
                             */
                            TkWaylandMenuInvokeTearoff(menuPtr);
                        } else if (mePtr->type != SEPARATOR_ENTRY) {
                            TkInvokeMenu(menuPtr->interp, menuPtr, menuPtr->active);
                            TkWaylandMenuDismissAll();
                        }
                    }
                }
                break;

            default: {
                XEvent event = {0};
                event.type = KeyPress;
                event.xkey.serial = LastKnownRequestProcessed(winPtr->display)++;
                event.xkey.send_event = False;
                event.xkey.display = winPtr->display;
                event.xkey.window = Tk_WindowId(menuWin);
                event.xkey.root = RootWindow(winPtr->display, winPtr->screenNum);
                event.xkey.time = CurrentTime;
                event.xkey.state = glfwModifierState;
                event.xkey.keycode = (KeyCode)scancode;
                event.xkey.same_screen = True;

                Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);
                break;
            }
            }
        }
        return;
    }

    /* Normal Tk keypress. */
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        TkWindow *focusWin = winPtr->dispPtr ? winPtr->dispPtr->focusPtr : winPtr;
        if (!focusWin) focusWin = winPtr;

        XEvent event;
        memset(&event, 0, sizeof(XEvent));
        event.type = KeyPress;
        event.xkey.serial      = LastKnownRequestProcessed(winPtr->display)++;
        event.xkey.send_event  = False;
        event.xkey.display     = winPtr->display;
        event.xkey.window      = Tk_WindowId((Tk_Window)focusWin);
        event.xkey.root        = RootWindow(winPtr->display, winPtr->screenNum);
        event.xkey.time        = CurrentTime;

        double xpos, ypos;
        glfwGetCursorPos(window, &xpos, &ypos);
        event.xkey.x           = (int)xpos;
        event.xkey.y           = (int)ypos;
        event.xkey.x_root      = winPtr->changes.x + (int)xpos;
        event.xkey.y_root      = winPtr->changes.y + (int)ypos;
        event.xkey.state       = glfwModifierState;
        event.xkey.keycode     = (KeyCode)scancode;
        event.xkey.same_screen = True;

        Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);
    }

    /* Normal Tk keyrelease. */
    if (action == GLFW_RELEASE) {
        TkWindow *focusWin = winPtr->dispPtr ? winPtr->dispPtr->focusPtr : winPtr;
        if (!focusWin) focusWin = winPtr;

        XEvent event;
        memset(&event, 0, sizeof(XEvent));
        event.type = KeyRelease;
        event.xkey.serial      = LastKnownRequestProcessed(winPtr->display)++;
        event.xkey.send_event  = False;
        event.xkey.display     = winPtr->display;
        event.xkey.window      = Tk_WindowId((Tk_Window)focusWin);
        event.xkey.root        = RootWindow(winPtr->display, winPtr->screenNum);
        event.xkey.time        = CurrentTime;

        double xpos, ypos;
        glfwGetCursorPos(window, &xpos, &ypos);
        event.xkey.x           = (int)xpos;
        event.xkey.y           = (int)ypos;
        event.xkey.x_root      = winPtr->changes.x + (int)xpos;
        event.xkey.y_root      = winPtr->changes.y + (int)ypos;
        event.xkey.state       = glfwModifierState;
        event.xkey.keycode     = (KeyCode)scancode;
        event.xkey.same_screen = True;

        Tk_QueueWindowEvent(&event, TCL_QUEUE_TAIL);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandCharCallback --
 *
 *      Called with a 32-bit unicode codepoint when a composition
 *      sequence has been completed and produced a unicode codepoint.
 *      (This is not called for dead keys, or action keys like Return
 *      or Backspace, or modifiers.)
 *
 *      The codepoint is passed to TkWaylandStoreText to be converted
 *      to UTF-8 and stored for use by TkpGetString.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Stores codepoint for the next TkpGetString() call.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandCharCallback(GLFWwindow *window, unsigned int codepoint)
{
    TkWindow *winPtr = TkWaylandGetTkWindow(window);
    if (!winPtr) return;

    /* Do not store text if a menu is active. */
    if (TkWaylandMenuActive()) {
        return;
    }

    /*
     * If the key-down that produced this codepoint was consumed by
     * IBus, do NOT also store it here. Composed/committed text arrives
     * exclusively through OnCommitText -> TkWaylandSendUnicodeString,
     * which stores the string and queues its own synthetic KeyPress
     * together, atomically. Storing the codepoint again in this path
     * -- with no KeyPress ever queued to consume it via TkpGetString --
     * would leave it stuck in pendingText until an unrelated later key
     * (e.g. Return) falls through to Tk and drains the whole backlog
     * at once, which is exactly the "text doesn't appear until Return"
     * bug this guard exists to prevent.
     */
    if (lastKeyWasImeHandled) {
        DEBUG_LOG("CharCallback: codepoint U+%04X suppressed (IME consumed the key)",
                  codepoint);
        return;
    }

    TkWaylandStoreText(winPtr, codepoint);
}


/*
 *----------------------------------------------------------------------
 *
 * ExposeSubtree --
 *
 *      Queues an Expose event for a window and all of its mapped
 *      non-toplevel descendants.  Child toplevels are skipped: they have
 *      their own GLFW window and backing store.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Queues Expose events.
 *
 *----------------------------------------------------------------------
 */

static void
ExposeSubtree(TkWindow *winPtr)
{
    TkWindow *childPtr;
    int w, h;

    if (winPtr == NULL || (winPtr->flags & TK_ALREADY_DEAD)) {
        return;
    }
    w = Tk_Width(winPtr);
    h = Tk_Height(winPtr);
    if (w <= 0 || h <= 0) return;
    TkWaylandQueueExposeEvent(winPtr, 0, 0, w, h);
    for (childPtr = winPtr->childList; childPtr != NULL; ) {
        TkWindow *nextPtr = childPtr->nextPtr;
        if (childPtr->parentPtr == winPtr
                && !(childPtr->flags & TK_ALREADY_DEAD)
                && Tk_IsMapped(childPtr)
                && !Tk_IsTopLevel(childPtr)) {
            ExposeSubtree(childPtr);
        }
        childPtr = nextPtr;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWindowRefreshCallback --
 *
 *      Called by GLFW when window needs redraw. Generates Expose events
 *      for the window and all of its mapped children.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Queues Expose events for the whole window.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandWindowRefreshCallback(GLFWwindow *window)
{
    TkWindow *winPtr = TkWaylandGetTkWindow(window);
    if (!winPtr) {
	return;
    }

    DEBUG_LOG("TkWaylandWindowRefreshCallback: Exposing %s",
	    Tk_PathName(winPtr));

    tkWaylandInvalidateClipRectsForTree(winPtr);
    ExposeSubtree(winPtr);
}


/*
 *----------------------------------------------------------------------
 *
 * TkpGetEventTime --
 *
 * Returns current time.
 *
 * Results:
 *	Number of milliseconds.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

unsigned long
TkpGetEventTime(void)
{
    return TkGetMS();
}

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * coding: utf-8
 * End:
 */
