/*
 * tkWaylandDecor.c --
 *
 *      Draft client-side decorations replacing libdecor.  See
 *      tkWaylandDecor.h for the model.  libdecor is disabled with the
 *      GLFW_WAYLAND_LIBDECOR init hint in TkWaylandInitialize; removing
 *      it from the build is a separate step.
 *
 *      The GLFW window carries a TKWL_CSD_SHADOW_MARGIN transparent
 *      margin on every side; the titlebar subsurface spans the whole
 *      window and paints the drop shadow into that margin.
 *      Needs GLFW_TRANSPARENT_FRAMEBUFFER under CSD.  The margin
 *      still receives pointer events (GLFW owns the surface, so no
 *      input region); the intercepts swallow them as resize edges.
 *
 *      Known draft limitations:
 *        - Button layout is fixed: minimize, maximize, close on the
 *          right.  GNOME's button-layout setting is not in the
 *          Settings portal and is not read.
 *        - A compositor that advertises xdg-decoration but answers
 *          client_side anyway gets GLFW's fallback frame, not ours:
 *          GLFW owns the decoration object, so we cannot observe the
 *          mode it negotiated.
 *        - Buttons are not Tk widgets, so AT-SPI does not see them
 *          (same as libdecor).
 */

#include "tkInt.h"
#include "tkWaylandInt.h"
#include "tkWaylandWm.h"
#include "tkWaylandDecor.h"
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WAYLAND
#include <GLFW/glfw3native.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"  /* adjust to the generated header name in-tree */
#include <string.h>
#include <stdlib.h>
#include <math.h>

#ifndef WM_NEVER_MAPPED
#define WM_NEVER_MAPPED (1<<0)
#endif

#define DECOR_BTN_SIZE   24
#define DECOR_BTN_GAP    8
#define DECOR_PAD        10
#define DECOR_EDGE       6      /* resize strip, logical px */

int tkWaylandServerDecorations = 0;

/* From tkWaylandInit.c / tkWaylandPopup.c / tkWaylandMenu.c. */
extern struct wl_display *waylandDisplay;
extern struct wl_seat *waylandSeat;
MODULE_SCOPE GLFWwindow *TkWaylandGetGLFWwindow(TkWindow *winPtr);
MODULE_SCOPE int TkWaylandMenubarOffset(TkWindow *winPtr);
MODULE_SCOPE TkWaylandPopup *TkWaylandSubsurfaceCreate(GLFWwindow *window,
        int x, int y, int width, int height);
MODULE_SCOPE int TkWaylandPopupResize(TkWaylandPopup *popup, int w, int h);
MODULE_SCOPE void TkWaylandPopupDestroy(TkWaylandPopup *popup);
MODULE_SCOPE void TkWaylandPopupGetSize(TkWaylandPopup *popup, int *w, int *h);
MODULE_SCOPE int TkWaylandPopupBeginDraw(TkWaylandPopup *popup);
MODULE_SCOPE void TkWaylandPopupEndDraw(TkWaylandPopup *popup);
MODULE_SCOPE NVGcontext *TkWaylandPopupGetNVGContext(TkWaylandPopup *popup);
MODULE_SCOPE void TkWaylandDrawMenuText(NVGcontext *vg, Tk_Font tkfont,
        float x, float y, const char *text, int len, NVGcolor color);
MODULE_SCOPE void TkWmProtocolEventProc(TkWindow *winPtr, XEvent *eventPtr);
MODULE_SCOPE void TkWaylandSetContentSize(GLFWwindow *glfwWindow,
        int width, int height);

/*
 * glfwGetWaylandWindow() returns the wl_surface, and stock GLFW has
 * no accessor for the xdg_toplevel it creates for the window, which
 * xdg_toplevel_move/resize/show_window_menu need.  Declare the
 * obvious accessor weak: with a GLFW carrying it (a few lines in
 * wl_window.c returning window->wl.xdg.toplevel) move/resize/menu
 * go through the compositor; without it, resize falls back to
 * client-driven resizing below and move/window-menu are unavailable.
 */
extern struct xdg_toplevel *glfwGetWaylandToplevel(GLFWwindow *window)
        __attribute__((weak));

static struct xdg_toplevel *
DecorToplevel(GLFWwindow *gw)
{
    return (glfwGetWaylandToplevel != NULL)
            ? glfwGetWaylandToplevel(gw) : NULL;
}

typedef enum { BTN_NONE, BTN_MIN, BTN_MAX, BTN_CLOSE } DecorButton;

typedef struct DecorState {
    TkWindow *winPtr;
    TkWaylandPopup *popup;
    int focused;
    int maximized;
    DecorButton hover;
    DecorButton pressed;
    double lastClickTime;
    int lastClickX, lastClickY;
    int resizePending;          /* idle redraw/resize scheduled */
    uint32_t resizeEdge;        /* client-driven resize in progress */
    int resizeStartX, resizeStartY;     /* window coords at press */
    int resizeStartW, resizeStartH;     /* content size at press */
} DecorState;

static Tcl_HashTable decorTable;
static int decorTableReady = 0;
static int decorDark = -1;      /* -1 follow ::tk::appearance */

/*
 *----------------------------------------------------------------------
 * Probe
 *----------------------------------------------------------------------
 */

static void
RegistryGlobal(void *data, struct wl_registry *registry, uint32_t name,
        const char *interface, uint32_t version)
{
    (void) registry; (void) name; (void) version;
    if (strcmp(interface, "zxdg_decoration_manager_v1") == 0) {
        *(int *) data = 1;
    }
}
static void
RegistryRemove(void *data, struct wl_registry *registry, uint32_t name)
{ (void) data; (void) registry; (void) name; }

static const struct wl_registry_listener registryListener = {
    RegistryGlobal, RegistryRemove
};

MODULE_SCOPE void
TkWaylandDecorProbe(void)
{
    struct wl_registry *registry;
    int found = 0;

    if (waylandDisplay == NULL) {
        return;
    }
    registry = wl_display_get_registry(waylandDisplay);
    wl_registry_add_listener(registry, &registryListener, &found);
    wl_display_roundtrip(waylandDisplay);
    wl_registry_destroy(registry);
    tkWaylandServerDecorations = found;
    DEBUG_LOG("TkWaylandDecorProbe: server decorations %s",
            found ? "available" : "not offered, using CSD");
}

/*
 *----------------------------------------------------------------------
 * State table
 *----------------------------------------------------------------------
 */

static DecorState *
DecorGet(TkWindow *winPtr, int create)
{
    Tcl_HashEntry *hPtr;
    int isNew;

    if (!decorTableReady) {
        Tcl_InitHashTable(&decorTable, TCL_ONE_WORD_KEYS);
        decorTableReady = 1;
    }
    hPtr = Tcl_FindHashEntry(&decorTable, (char *) winPtr);
    if (hPtr != NULL) {
        return (DecorState *) Tcl_GetHashValue(hPtr);
    }
    if (!create) {
        return NULL;
    }
    hPtr = Tcl_CreateHashEntry(&decorTable, (char *) winPtr, &isNew);
    DecorState *st = (DecorState *) ckalloc(sizeof(DecorState));
    memset(st, 0, sizeof(DecorState));
    st->winPtr = winPtr;
    st->focused = 1;
    Tcl_SetHashValue(hPtr, st);
    return st;
}

MODULE_SCOPE int
TkWaylandDecorWanted(TkWindow *winPtr)
{
    WmInfo *wmPtr;

    if (tkWaylandServerDecorations || winPtr == NULL
            || !(winPtr->flags & TK_TOP_LEVEL)
            || (winPtr->flags & TK_ALREADY_DEAD)) {
        return 0;
    }
    if (Tk_Attributes((Tk_Window) winPtr)->override_redirect) {
        return 0;
    }
    wmPtr = (WmInfo *) winPtr->wmInfoPtr;
    if (wmPtr == NULL || wmPtr->attributes.fullscreen) {
        return 0;
    }
    return 1;
}

MODULE_SCOPE int
TkWaylandDecorHeight(TkWindow *winPtr)
{
    return TkWaylandDecorWanted(winPtr) ? TKWL_CSD_TITLEBAR_HEIGHT : 0;
}

MODULE_SCOPE int
TkWaylandShadowMargin(TkWindow *winPtr)
{
    DecorState *st;
    if (!TkWaylandDecorWanted(winPtr)) {
        return 0;
    }
    st = DecorGet(winPtr, 0);
    if (st != NULL && st->maximized) {
        return 0;
    }
    return TKWL_CSD_SHADOW_MARGIN;
}

MODULE_SCOPE int
TkWaylandChromeOffsetX(TkWindow *winPtr)
{
    return TkWaylandShadowMargin(winPtr);
}

MODULE_SCOPE int
TkWaylandChromeOffset(TkWindow *winPtr)
{
    return TkWaylandShadowMargin(winPtr) + TkWaylandDecorHeight(winPtr)
            + TkWaylandMenubarOffset(winPtr);
}

MODULE_SCOPE int
TkWaylandChromeExtraWidth(TkWindow *winPtr)
{
    return 2 * TkWaylandShadowMargin(winPtr);
}

MODULE_SCOPE int
TkWaylandChromeExtraHeight(TkWindow *winPtr)
{
    return TkWaylandChromeOffset(winPtr) + TkWaylandShadowMargin(winPtr);
}

static int
DecorResizable(TkWindow *winPtr)
{
    WmInfo *wmPtr = (WmInfo *) winPtr->wmInfoPtr;
    if (wmPtr == NULL || wmPtr->attributes.fullscreen) {
        return 0;
    }
    /* wm resizable 0 0 shows up as min == max in both dimensions. */
    if (wmPtr->minWidth > 0 && wmPtr->minWidth == wmPtr->maxWidth
            && wmPtr->minHeight > 0 && wmPtr->minHeight == wmPtr->maxHeight) {
        return 0;
    }
    return 1;
}

/*
 *----------------------------------------------------------------------
 * Drawing
 *----------------------------------------------------------------------
 */

typedef struct {
    NVGcolor bg, bgUnfocused, fg, fgUnfocused, btn, btnHover, btnPressed, border;
} DecorPalette;

static int
DecorIsDark(TkWindow *winPtr)
{
    const char *appearance;
    if (decorDark >= 0) {
        return decorDark;
    }
    appearance = Tcl_GetVar2(winPtr->mainPtr->interp, "::tk::appearance",
            NULL, TCL_GLOBAL_ONLY);
    return appearance != NULL && strcmp(appearance, "dark") == 0;
}

static DecorPalette
DecorGetPalette(TkWindow *winPtr)
{
    DecorPalette p;
    if (DecorIsDark(winPtr)) {          /* Adwaita dark, approx. */
        p.bg          = nvgRGB(56, 56, 56);
        p.bgUnfocused = nvgRGB(48, 48, 48);
        p.fg          = nvgRGB(255, 255, 255);
        p.fgUnfocused = nvgRGB(170, 170, 170);
        p.btn         = nvgRGBA(255, 255, 255, 26);
        p.btnHover    = nvgRGBA(255, 255, 255, 46);
        p.btnPressed  = nvgRGBA(255, 255, 255, 71);
        p.border      = nvgRGB(30, 30, 30);
    } else {                            /* Adwaita light, approx. */
        p.bg          = nvgRGB(235, 235, 235);
        p.bgUnfocused = nvgRGB(242, 242, 242);
        p.fg          = nvgRGB(46, 46, 46);
        p.fgUnfocused = nvgRGB(140, 140, 140);
        p.btn         = nvgRGBA(0, 0, 0, 20);
        p.btnHover    = nvgRGBA(0, 0, 0, 36);
        p.btnPressed  = nvgRGBA(0, 0, 0, 56);
        p.border      = nvgRGB(205, 205, 205);
    }
    return p;
}

/* Button rects, right-aligned: [min] [max] [close].  Returns count. */
static int
DecorButtonRects(TkWindow *winPtr, int width,
        DecorButton *btns, int *xs)
{
    int n = 0, x = width - DECOR_PAD;
    DecorButton order[3];
    int i;

    order[0] = BTN_CLOSE;
    order[1] = DecorResizable(winPtr) ? BTN_MAX : BTN_NONE;
    order[2] = BTN_MIN;
    for (i = 0; i < 3; i++) {
        if (order[i] == BTN_NONE) continue;
        x -= DECOR_BTN_SIZE;
        btns[n] = order[i];
        xs[n] = x;
        n++;
        x -= DECOR_BTN_GAP;
    }
    return n;
}

static DecorButton
DecorHitButton(TkWindow *winPtr, int width, int x, int y)
{
    DecorButton btns[3];
    int xs[3], n, i, top = (TKWL_CSD_TITLEBAR_HEIGHT - DECOR_BTN_SIZE) / 2;

    if (y < top || y >= top + DECOR_BTN_SIZE) {
        return BTN_NONE;
    }
    n = DecorButtonRects(winPtr, width, btns, xs);
    for (i = 0; i < n; i++) {
        if (x >= xs[i] && x < xs[i] + DECOR_BTN_SIZE) {
            return btns[i];
        }
    }
    return BTN_NONE;
}

static void
DecorDrawGlyph(NVGcontext *vg, DecorButton btn, float cx, float cy,
        NVGcolor color, int maximized)
{
    nvgStrokeColor(vg, color);
    nvgStrokeWidth(vg, 1.6f);
    nvgLineCap(vg, NVG_ROUND);
    nvgBeginPath(vg);
    switch (btn) {
    case BTN_CLOSE:
        nvgMoveTo(vg, cx - 4, cy - 4); nvgLineTo(vg, cx + 4, cy + 4);
        nvgMoveTo(vg, cx + 4, cy - 4); nvgLineTo(vg, cx - 4, cy + 4);
        break;
    case BTN_MIN:
        nvgMoveTo(vg, cx - 5, cy + 3); nvgLineTo(vg, cx + 5, cy + 3);
        break;
    case BTN_MAX:
        if (maximized) {        /* restore: two offset squares */
            nvgRect(vg, cx - 2, cy - 5, 7, 7);
            nvgRect(vg, cx - 5, cy - 2, 7, 7);
        } else {
            nvgRect(vg, cx - 4.5f, cy - 4.5f, 9, 9);
        }
        break;
    default:
        break;
    }
    nvgStroke(vg);
}

static void
DecorDraw(DecorState *st)
{
    TkWindow *winPtr = st->winPtr;
    WmInfo *wmPtr = (WmInfo *) winPtr->wmInfoPtr;
    NVGcontext *vg;
    DecorPalette p;
    DecorButton btns[3];
    int xs[3], n, i, w, h, top;
    const char *title;

    if (st->popup == NULL
            || TkWaylandPopupBeginDraw(st->popup) != TCL_OK) {
        return;
    }
    vg = TkWaylandPopupGetNVGContext(st->popup);
    if (vg == NULL) {
        TkWaylandPopupEndDraw(st->popup);
        return;
    }
    TkWaylandPopupGetSize(st->popup, &w, &h);
    p = DecorGetPalette(winPtr);

    /* Drop shadow in the transparent margin, then frame-local coords. */
    {
        int m = TkWaylandShadowMargin(winPtr);
        if (m > 0) {
            NVGpaint shadow = nvgBoxGradient(vg, m, m + 2,
                    w - 2 * m, h - 2 * m, 10, m,
                    nvgRGBA(0, 0, 0, st->focused ? 90 : 55),
                    nvgRGBA(0, 0, 0, 0));
            nvgBeginPath(vg);
            nvgRect(vg, 0, 0, w, h);
            nvgRoundedRect(vg, m, m, w - 2 * m, h - 2 * m, 10);
            nvgPathWinding(vg, NVG_HOLE);
            nvgFillPaint(vg, shadow);
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgRoundedRect(vg, m + 0.5f, m + 0.5f,
                    w - 2 * m - 1, h - 2 * m - 1, 10);
            nvgStrokeWidth(vg, 1.0f);
            nvgStrokeColor(vg, p.border);
            nvgStroke(vg);
        }
        nvgTranslate(vg, m, m);
        w -= 2 * m;
        h = TKWL_CSD_TITLEBAR_HEIGHT;
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, 0, 0, w, h + 10, 10); /* square off bottom */
    nvgFillColor(vg, st->focused ? p.bg : p.bgUnfocused);
    nvgFill(vg);

    /* Bottom separator. */
    nvgBeginPath(vg);
    nvgMoveTo(vg, 0, h - 0.5f);
    nvgLineTo(vg, w, h - 0.5f);
    nvgStrokeWidth(vg, 1.0f);
    nvgStrokeColor(vg, p.border);
    nvgStroke(vg);

    /* Title, left-aligned, clipped to the space left of the buttons. */
    title = (wmPtr != NULL && wmPtr->title != NULL)
            ? wmPtr->title : winPtr->nameUid;
    n = DecorButtonRects(winPtr, w, btns, xs);
    if (title != NULL) {
        /* TkCaptionFont is a generic family name in the Wayland font
         * code, not a named font, so it must go through font
         * description parsing: Tk_GetFontFromObj would look it up as
         * a named font and panic when it is not found. */
        Tk_Font font = Tk_GetFont(winPtr->mainPtr->interp,
                (Tk_Window) winPtr, "TkCaptionFont 10 bold");
        if (font != NULL) {
            Tk_FontMetrics fm;
            int avail = (n > 0 ? xs[n - 1] : w) - DECOR_PAD * 2;
            Tk_GetFontMetrics(font, &fm);
            nvgSave(vg);
            nvgScissor(vg, DECOR_PAD, 0, avail > 0 ? avail : 0, h);
            TkWaylandDrawMenuText(vg, font, DECOR_PAD,
                    (h - fm.linespace) / 2.0f, title, (int) strlen(title),
                    st->focused ? p.fg : p.fgUnfocused);
            nvgRestore(vg);
            Tk_FreeFont(font);
        }
    }

    top = (h - DECOR_BTN_SIZE) / 2;
    for (i = 0; i < n; i++) {
        float cx = xs[i] + DECOR_BTN_SIZE / 2.0f;
        float cy = top + DECOR_BTN_SIZE / 2.0f;
        nvgBeginPath(vg);
        nvgCircle(vg, cx, cy, DECOR_BTN_SIZE / 2.0f);
        nvgFillColor(vg, st->pressed == btns[i] ? p.btnPressed
                : st->hover == btns[i] ? p.btnHover : p.btn);
        nvgFill(vg);
        DecorDrawGlyph(vg, btns[i], cx, cy,
                st->focused ? p.fg : p.fgUnfocused, st->maximized);
    }
    TkWaylandPopupEndDraw(st->popup);
}

/*
 * Create/resize/destroy the subsurface to match current state.
 * Runs at idle: recreating an EGL subsurface inside a GLFW callback
 * corrupts GL state mid-resize (same reason as MenubarResizeIdleProc).
 */
static void
DecorIdleProc(void *clientData)
{
    TkWindow *winPtr = (TkWindow *) clientData;
    DecorState *st = DecorGet(winPtr, 0);
    GLFWwindow *gw;
    int w = 0, h = 0, curW = 0, curH = 0;

    Tcl_Release(winPtr);
    if (st == NULL) {
        return;
    }
    st->resizePending = 0;
    if (!TkWaylandDecorWanted(winPtr)
            || ((WmInfo *) winPtr->wmInfoPtr)->flags & WM_NEVER_MAPPED) {
        if (st->popup != NULL) {
            TkWaylandPopupDestroy(st->popup);
            st->popup = NULL;
        }
        return;
    }
    gw = TkWaylandGetGLFWwindow(winPtr);
    if (gw == NULL) {
        return;
    }
    glfwGetWindowSize(gw, &w, &h);   /* shadow subsurface: whole window */
    if (w <= 0) {
        return;
    }
    if (st->popup != NULL) {
        TkWaylandPopupGetSize(st->popup, &curW, &curH);
        if (curW != w || curH != h) {
            if (TkWaylandPopupResize(st->popup, w, h) != TCL_OK) {
                TkWaylandPopupDestroy(st->popup);
                st->popup = NULL;
            }
        }
    }
    if (st->popup == NULL) {
        st->popup = TkWaylandSubsurfaceCreate(gw, 0, 0, w, h);
    }
    DecorDraw(st);
}

static void
DecorSchedule(TkWindow *winPtr)
{
    DecorState *st = DecorGet(winPtr, 1);
    if (!st->resizePending) {
        st->resizePending = 1;
        Tcl_Preserve(winPtr);
        Tcl_DoWhenIdle(DecorIdleProc, winPtr);
    }
}

MODULE_SCOPE void
TkWaylandDecorResize(TkWindow *winPtr)
{
    if (winPtr != NULL && (winPtr->flags & TK_TOP_LEVEL)) {
        DecorSchedule(winPtr);
    }
}

MODULE_SCOPE void
TkWaylandDecorRedraw(TkWindow *winPtr)
{
    DecorState *st = winPtr ? DecorGet(winPtr, 0) : NULL;
    if (st != NULL && st->popup != NULL) {
        DecorDraw(st);
    } else if (winPtr != NULL) {
        DecorSchedule(winPtr);
    }
}

MODULE_SCOPE void
TkWaylandDecorDestroy(TkWindow *winPtr)
{
    Tcl_HashEntry *hPtr;
    DecorState *st = winPtr ? DecorGet(winPtr, 0) : NULL;

    if (st == NULL) {
        return;
    }
    if (st->resizePending) {
        Tcl_CancelIdleCall(DecorIdleProc, winPtr);
        Tcl_Release(winPtr);
    }
    if (st->popup != NULL) {
        TkWaylandPopupDestroy(st->popup);
    }
    hPtr = Tcl_FindHashEntry(&decorTable, (char *) winPtr);
    if (hPtr != NULL) {
        Tcl_DeleteHashEntry(hPtr);
    }
    ckfree((char *) st);
}

MODULE_SCOPE void
TkWaylandDecorSetFocused(TkWindow *winPtr, int focused)
{
    DecorState *st = winPtr ? DecorGet(winPtr, 0) : NULL;
    if (st != NULL && st->focused != focused) {
        st->focused = focused;
        if (!focused) {
            st->hover = st->pressed = BTN_NONE;
        }
        DecorDraw(st);
    }
}

MODULE_SCOPE void
TkWaylandDecorSetMaximized(TkWindow *winPtr, int maximized)
{
    DecorState *st = winPtr ? DecorGet(winPtr, 0) : NULL;
    if (st != NULL && st->maximized != maximized) {
        st->maximized = maximized;
        DecorDraw(st);
    }
}

MODULE_SCOPE void
TkWaylandDecorSetDark(int dark)
{
    Tcl_HashSearch search;
    Tcl_HashEntry *hPtr;

    if (decorDark == dark) {
        return;
    }
    decorDark = dark;
    if (!decorTableReady) {
        return;
    }
    for (hPtr = Tcl_FirstHashEntry(&decorTable, &search); hPtr != NULL;
            hPtr = Tcl_NextHashEntry(&search)) {
        DecorDraw((DecorState *) Tcl_GetHashValue(hPtr));
    }
}

/*
 *----------------------------------------------------------------------
 * Pointer serial, for xdg_toplevel_move/resize/show_window_menu.
 * GLFW does not expose it, so track it with our own wl_pointer on
 * the shared seat.  Multiple wl_pointer objects per seat are fine.
 *----------------------------------------------------------------------
 */

static struct wl_pointer *decorPointer = NULL;
static uint32_t decorSerial = 0;

static void
PointerButton(void *data, struct wl_pointer *pointer, uint32_t serial,
        uint32_t time, uint32_t button, uint32_t state)
{
    (void) data; (void) pointer; (void) time; (void) button;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        decorSerial = serial;
    }
}
static void PointerEnter(void *d, struct wl_pointer *p, uint32_t s,
        struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y)
{ (void)d;(void)p;(void)s;(void)sf;(void)x;(void)y; }
static void PointerLeave(void *d, struct wl_pointer *p, uint32_t s,
        struct wl_surface *sf)
{ (void)d;(void)p;(void)s;(void)sf; }
static void PointerMotion(void *d, struct wl_pointer *p, uint32_t t,
        wl_fixed_t x, wl_fixed_t y)
{ (void)d;(void)p;(void)t;(void)x;(void)y; }
static void PointerAxis(void *d, struct wl_pointer *p, uint32_t t,
        uint32_t a, wl_fixed_t v)
{ (void)d;(void)p;(void)t;(void)a;(void)v; }
static void PointerFrame(void *d, struct wl_pointer *p)
{ (void)d;(void)p; }
static void PointerAxisSource(void *d, struct wl_pointer *p, uint32_t s)
{ (void)d;(void)p;(void)s; }
static void PointerAxisStop(void *d, struct wl_pointer *p, uint32_t t,
        uint32_t a)
{ (void)d;(void)p;(void)t;(void)a; }
static void PointerAxisDiscrete(void *d, struct wl_pointer *p, uint32_t a,
        int32_t v)
{ (void)d;(void)p;(void)a;(void)v; }
static void PointerAxisValue120(void *d, struct wl_pointer *p, uint32_t a,
        int32_t v)
{ (void)d;(void)p;(void)a;(void)v; }
static void PointerAxisRelativeDirection(void *d, struct wl_pointer *p,
        uint32_t a, uint32_t dir)
{ (void)d;(void)p;(void)a;(void)dir; }

static const struct wl_pointer_listener pointerListener = {
    .enter = PointerEnter, .leave = PointerLeave, .motion = PointerMotion,
    .button = PointerButton, .axis = PointerAxis, .frame = PointerFrame,
    .axis_source = PointerAxisSource, .axis_stop = PointerAxisStop,
    .axis_discrete = PointerAxisDiscrete,
    .axis_value120 = PointerAxisValue120,
    .axis_relative_direction = PointerAxisRelativeDirection,
};

static uint32_t
DecorSerial(void)
{
    if (decorPointer == NULL && waylandSeat != NULL) {
        decorPointer = wl_seat_get_pointer(waylandSeat);
        if (decorPointer != NULL) {
            wl_pointer_add_listener(decorPointer, &pointerListener, NULL);
        }
    }
    return decorSerial;
}

/*
 *----------------------------------------------------------------------
 * Input
 *----------------------------------------------------------------------
 */

/* Resize edge at (x,y), or 0.  Coordinates are GLFW-window local. */
static uint32_t
DecorResizeEdge(TkWindow *winPtr, int x, int y)
{
    GLFWwindow *gw = TkWaylandGetGLFWwindow(winPtr);
    DecorState *st = DecorGet(winPtr, 0);
    int w = 0, h = 0;
    uint32_t edge = 0;

    if (gw == NULL || !DecorResizable(winPtr)
            || (st != NULL && st->maximized)) {
        return 0;
    }
    glfwGetWindowSize(gw, &w, &h);
    {
        int m = TkWaylandShadowMargin(winPtr);
        if (x < m + DECOR_EDGE)      edge |= XDG_TOPLEVEL_RESIZE_EDGE_LEFT;
        if (x >= w - m - DECOR_EDGE) edge |= XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
        if (y < m + DECOR_EDGE)      edge |= XDG_TOPLEVEL_RESIZE_EDGE_TOP;
        if (y >= h - m - DECOR_EDGE) edge |= XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;
        if (y >= m && y < m + TKWL_CSD_TITLEBAR_HEIGHT
                && !(edge & XDG_TOPLEVEL_RESIZE_EDGE_TOP)) {
            edge &= ~(XDG_TOPLEVEL_RESIZE_EDGE_LEFT
                    | XDG_TOPLEVEL_RESIZE_EDGE_RIGHT);
        }
    }
    return edge;
}

static void
DecorSetCursor(GLFWwindow *gw, uint32_t edge)
{
    static GLFWcursor *cursors[16];
    int shape;

    switch (edge) {
    case XDG_TOPLEVEL_RESIZE_EDGE_LEFT:
    case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT:       shape = GLFW_HRESIZE_CURSOR; break;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP:
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM:      shape = GLFW_VRESIZE_CURSOR; break;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT:
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT: shape = GLFW_RESIZE_NWSE_CURSOR; break;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT:
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT: shape = GLFW_RESIZE_NESW_CURSOR; break;
    default:                                    shape = GLFW_ARROW_CURSOR; break;
    }
    if (cursors[edge] == NULL) {
        cursors[edge] = glfwCreateStandardCursor(shape);
    }
    glfwSetCursor(gw, cursors[edge]);
}

MODULE_SCOPE int
TkWaylandDecorHandleMotion(TkWindow *winPtr, int x, int y)
{
    DecorState *st;
    GLFWwindow *gw;
    int w = 0, h = 0;
    uint32_t edge;
    DecorButton hover;

    if (!TkWaylandDecorWanted(winPtr)) {
        return 0;
    }
    st = DecorGet(winPtr, 1);
    gw = TkWaylandGetGLFWwindow(winPtr);
    if (gw == NULL) {
        return 0;
    }
    if (st->resizeEdge != 0) {
        /* Client-driven resize fallback (no xdg_toplevel access).
         * Left/top edges grow/shrink from a fixed origin, since the
         * compositor owns placement; right/bottom behave normally. */
        int nw = st->resizeStartW, nh = st->resizeStartH;
        if (st->resizeEdge & XDG_TOPLEVEL_RESIZE_EDGE_RIGHT) {
            nw += x - st->resizeStartX;
        }
        if (st->resizeEdge & XDG_TOPLEVEL_RESIZE_EDGE_LEFT) {
            nw -= x - st->resizeStartX;
        }
        if (st->resizeEdge & XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM) {
            nh += y - st->resizeStartY;
        }
        if (st->resizeEdge & XDG_TOPLEVEL_RESIZE_EDGE_TOP) {
            nh -= y - st->resizeStartY;
        }
        if (nw < 50) nw = 50;
        if (nh < 50) nh = 50;
        TkWaylandSetContentSize(gw, nw, nh);
        return 1;
    }
    glfwGetWindowSize(gw, &w, &h);
    edge = DecorResizeEdge(winPtr, x, y);
    x -= TkWaylandShadowMargin(winPtr);
    y -= TkWaylandShadowMargin(winPtr);
    w -= 2 * TkWaylandShadowMargin(winPtr);
    hover = (y >= 0 && y < TKWL_CSD_TITLEBAR_HEIGHT)
            ? DecorHitButton(winPtr, w, x, y) : BTN_NONE;
    if (hover != st->hover) {
        st->hover = hover;
        DecorDraw(st);
    }
    if (edge != 0 || y < TKWL_CSD_TITLEBAR_HEIGHT
            || x < 0 || x >= w) {
        DecorSetCursor(gw, edge);
        return 1;
    }
    return 0;
}

static void
DecorCloseIdleProc(void *clientData)
{
    TkWindow *winPtr = (TkWindow *) clientData;
    if (!(winPtr->flags & TK_ALREADY_DEAD) && winPtr->wmInfoPtr != NULL) {
        TkWmProtocolEventProc(winPtr, NULL);    /* WM_DELETE_WINDOW */
    }
    Tcl_Release(winPtr);
}

static void
DecorActivate(TkWindow *winPtr, DecorButton btn)
{
    GLFWwindow *gw = TkWaylandGetGLFWwindow(winPtr);
    DecorState *st = DecorGet(winPtr, 0);

    if (gw == NULL) {
        return;
    }
    switch (btn) {
    case BTN_CLOSE:
        Tcl_Preserve(winPtr);
        Tcl_DoWhenIdle(DecorCloseIdleProc, winPtr);
        break;
    case BTN_MIN:
        glfwIconifyWindow(gw);
        break;
    case BTN_MAX:
        if (st != NULL && st->maximized) {
            glfwRestoreWindow(gw);
        } else {
            glfwMaximizeWindow(gw);
        }
        break;
    default:
        break;
    }
}

MODULE_SCOPE int
TkWaylandDecorHandleButton(TkWindow *winPtr, int x, int y,
        int button, int action)
{
    DecorState *st;
    GLFWwindow *gw;
    struct xdg_toplevel *toplevel;
    int w = 0, h = 0;
    uint32_t edge;

    if (!TkWaylandDecorWanted(winPtr)) {
        return 0;
    }
    st = DecorGet(winPtr, 1);
    gw = TkWaylandGetGLFWwindow(winPtr);
    if (gw == NULL) {
        return 0;
    }
    glfwGetWindowSize(gw, &w, &h);
    {
        int m = TkWaylandShadowMargin(winPtr);
        edge = DecorResizeEdge(winPtr, x, y);
        x -= m; y -= m; w -= 2 * m; h -= 2 * m;
    }

    if (action == GLFW_RELEASE && st->resizeEdge != 0) {
        st->resizeEdge = 0;
        return 1;
    }
    /* Release of a button press we took: act if still over it. */
    if (action == GLFW_RELEASE && st->pressed != BTN_NONE) {
        DecorButton btn = st->pressed;
        st->pressed = BTN_NONE;
        DecorDraw(st);
        if (DecorHitButton(winPtr, w, x, y) == btn) {
            DecorActivate(winPtr, btn);
        }
        return 1;
    }
    if (action != GLFW_PRESS) {
        return y < TKWL_CSD_TITLEBAR_HEIGHT;
    }

    if (button == GLFW_MOUSE_BUTTON_LEFT && edge != 0) {
        toplevel = DecorToplevel(gw);
        if (toplevel != NULL && waylandSeat != NULL) {
            xdg_toplevel_resize(toplevel, waylandSeat, DecorSerial(), edge);
        } else {
            st->resizeEdge = edge;
            st->resizeStartX = x + TkWaylandShadowMargin(winPtr);
            st->resizeStartY = y + TkWaylandShadowMargin(winPtr);
            st->resizeStartW = w;
            st->resizeStartH = h - TkWaylandDecorHeight(winPtr)
                    - TkWaylandMenubarOffset(winPtr);
        }
        return 1;
    }
    if (y >= TKWL_CSD_TITLEBAR_HEIGHT) {
        return (x < 0 || x >= w || y >= h);
    }
    if (y < 0 || x < 0 || x >= w) {
        return 1;
    }
    if (button == GLFW_MOUSE_BUTTON_RIGHT) {
        toplevel = DecorToplevel(gw);
        if (toplevel != NULL && waylandSeat != NULL) {
            xdg_toplevel_show_window_menu(toplevel, waylandSeat,
                    DecorSerial(), x, y);
        }
        return 1;
    }
    if (button != GLFW_MOUSE_BUTTON_LEFT) {
        return 1;
    }
    st->pressed = DecorHitButton(winPtr, w, x, y);
    if (st->pressed != BTN_NONE) {
        DecorDraw(st);
        return 1;
    }

    /* Titlebar drag, with double-click to maximize/restore. */
    {
        double now = glfwGetTime();
        if (now - st->lastClickTime < 0.4
                && abs(x - st->lastClickX) < 5
                && abs(y - st->lastClickY) < 5
                && DecorResizable(winPtr)) {
            st->lastClickTime = 0;
            DecorActivate(winPtr, BTN_MAX);
            return 1;
        }
        st->lastClickTime = now;
        st->lastClickX = x;
        st->lastClickY = y;
    }
    if (!st->maximized) {
        toplevel = DecorToplevel(gw);
        if (toplevel != NULL && waylandSeat != NULL) {
            xdg_toplevel_move(toplevel, waylandSeat, DecorSerial());
        }
    }
    return 1;
}
