/*
 * tkWaylandInit.c --
 *
 *   GLFW/Wayland-specific interpreter initialization: context
 *   management, window mapping, drawing context lifecycle, color
 *   conversion, and platform init/cleanup. GLFW, NanoVG and libdecor
 *   provide the native platform on which Tk's widget set and event loop
 *   are deployed.
 *
 *
 * Copyright © 1995-1997 Sun Microsystems, Inc.
 * Copyright © 2026  Kevin Walzer
 * Copyright © 2026  Marc Culler
 *
 * See the file "license.terms" for information on usage and redistribution of
 * this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

/* Debugging.
#define DEBUG_CHANNEL stdout
#define DEBUG_LABEL "init"
*/

#define GL_GLEXT_PROTOTYPES
#define NANOVG_GLES3_IMPLEMENTATION

#include "tkInt.h"
#include "tkWaylandInt.h"
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_EGL
#include <GLFW/glfw3native.h>
#include <wayland-egl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <systemd/sd-bus.h>

/*
 * TKWL_EARLY_EXPOSE_QUEUED is set the first time TkWaylandBeginDraw queues
 * an early Expose for a window that has never been focused, so that the
 * request is made only once.  It belongs next to the other TKWL_* flags in
 * tkWaylandInt.h; this fallback definition uses a high bit so it cannot
 * collide with them.
 */
#ifndef TKWL_EARLY_EXPOSE_QUEUED
#define TKWL_EARLY_EXPOSE_QUEUED (1 << 30)
#endif

/*
 *----------------------------------------------------------------------
 *
 * Module-level state
 *
 *----------------------------------------------------------------------
 */

/*
 * GLFW requires all initialization and event polling to be done
 * on the main thread.
 */

static int GlfwIsInitialized = 0;

/*
 * Perf counters (TK_WAYLAND_PERF=1): printed to stderr at exit.
 * Flush reasons distinguish why the batched frame was ended early.
 */
enum {
    TKWL_FLUSH_EXTERNAL = 0, TKWL_FLUSH_WIDGET, TKWL_FLUSH_PIXMAP,
    TKWL_FLUSH_PRESENT, TKWL_FLUSH_CLIPRECT, TKWL_FLUSH_CAP512,
    TKWL_FLUSH_IMAGES, TKWL_FLUSH_INTERP, TKWL_FLUSH_NREASONS
};
static const char *tkwlFlushReasonNames[TKWL_FLUSH_NREASONS] = {
    "external", "widget-change", "pixmap", "present",
    "clip-rect", "cap-512", "image-table", "interp"
};
static long tkwlPerfFlush[TKWL_FLUSH_NREASONS];
static long tkwlPerfFlushTotal, tkwlPerfFlushCancelled;
static long tkwlPerfBeginWindow, tkwlPerfBeginFolded, tkwlPerfBeginPixmap;
static long tkwlPerfPixmapFrames, tkwlPerfPresents, tkwlPerfSwaps;
static long tkwlPerfSwapThrottled, tkwlPerfMaskDraws, tkwlPerfDrawsFlushed;
static double tkwlPerfTimeBegin, tkwlPerfTimeMask, tkwlPerfTimeEndFrame;
static double tkwlPerfTimeRender, tkwlPerfTimeClipRect, tkwlPerfTimeApplyGC;
static double tkwlPerfTimeUpdateClip, tkwlPerfTimeScissor, tkwlPerfTimeBeginFast, tkwlPerfTimeMaskDraw, tkwlPerfTimeBlit, tkwlPerfTimeSwap, tkwlPerfTimeBlitCall, tkwlPerfTimeFinish;
long tkwlPerfInvalidateCalls;
static long tkwlPerfClipRectCalls, tkwlPerfClipRectSkippedFlush;
static long tkwlPerfFlushClipDirty, tkwlPerfFlushZeroRects, tkwlPerfTotalClipRects;
static long tkwlPerfScissorFlushes;
void updateClipRects(TkWindow *winPtr, GLFWwindow *glfwWindow);
static inline double TkWaylandPerfNow(void)
{ struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts);
  return (double)ts.tv_sec+ts.tv_nsec/1e9; }
static void TkWaylandFlushOpenFrameReason(int reason);
static void
TkWaylandPerfPrint(void)
{
    int i;
    if (getenv("TK_WAYLAND_PERF") == NULL) return;
    fprintf(stderr, "[tkwl-perf] beginWindow=%ld folded=%ld beginPixmap=%ld "
            "pixmapFrames=%ld\n", tkwlPerfBeginWindow, tkwlPerfBeginFolded,
            tkwlPerfBeginPixmap, tkwlPerfPixmapFrames);
    fprintf(stderr, "[tkwl-perf] flushTotal=%ld cancelled=%ld maskDraws=%ld "
            "drawsFlushed=%ld avgDrawsPerFlush=%.2f\n",
            tkwlPerfFlushTotal, tkwlPerfFlushCancelled, tkwlPerfMaskDraws,
            tkwlPerfDrawsFlushed,
            tkwlPerfFlushTotal ? (double) tkwlPerfDrawsFlushed
                / (double) tkwlPerfFlushTotal : 0.0);
    for (i = 0; i < TKWL_FLUSH_NREASONS; i++) {
        if (tkwlPerfFlush[i]) {
            fprintf(stderr, "[tkwl-perf] flush[%s]=%ld\n",
                    tkwlFlushReasonNames[i], tkwlPerfFlush[i]);
        }
    }
    fprintf(stderr, "[tkwl-perf] presents=%ld swaps=%ld swapThrottled=%ld\n",
            tkwlPerfPresents, tkwlPerfSwaps, tkwlPerfSwapThrottled);
    fprintf(stderr, "[tkwl-perf] time_ms begin=%.1f applyGC=%.1f mask=%.1f "
            "endFrame=%.1f render=%.1f clipRect=%.1f\n",
            tkwlPerfTimeBegin*1e3, tkwlPerfTimeApplyGC*1e3,
            tkwlPerfTimeMask*1e3, tkwlPerfTimeEndFrame*1e3,
            tkwlPerfTimeRender*1e3, tkwlPerfTimeClipRect*1e3);
    fprintf(stderr, "[tkwl-perf] clipRectCalls=%ld skippedFlush=%ld "
            "flushClipDirty=%ld flushZeroRects=%ld avgClipRects=%.2f "
            "scissorFlushes=%ld updateClip_ms=%.1f invalidateCalls=%ld scissor_ms=%.1f beginFast_ms=%.1f maskDraw_ms=%.1f blit_ms=%.1f swap_ms=%.1f blitCall_ms=%.1f finish_ms=%.1f\n",
            tkwlPerfClipRectCalls, tkwlPerfClipRectSkippedFlush,
            tkwlPerfFlushClipDirty, tkwlPerfFlushZeroRects,
            tkwlPerfFlushTotal?(double)tkwlPerfTotalClipRects/tkwlPerfFlushTotal:0,
            tkwlPerfScissorFlushes, tkwlPerfTimeUpdateClip*1e3,
            tkwlPerfInvalidateCalls, tkwlPerfTimeScissor*1e3, tkwlPerfTimeBeginFast*1e3, tkwlPerfTimeMaskDraw*1e3, tkwlPerfTimeBlit*1e3, tkwlPerfTimeSwap*1e3, tkwlPerfTimeBlitCall*1e3, tkwlPerfTimeFinish*1e3);
}
static void
TkWaylandPerfInit(void)
{
    static int done = 0;
    if (!done) { done = 1; atexit(TkWaylandPerfPrint); }
}

/* Shape AA fringe is expensive on software GL; off unless opted in. */
static int TkWaylandShapeAA(void)
{
    static int aa = -1;
    if (aa < 0) aa = getenv("TK_WAYLAND_AA") != NULL;
    return aa;
}

/* glfwMakeContextCurrent is a no-op cost we can skip when already current. */
static inline void
TkWaylandMakeCurrent(GLFWwindow *window)
{
    if (glfwGetCurrentContext() != window) {
        glfwMakeContextCurrent(window);
    }
}
int shutdownInProgress = 0;

/*
 * Wayland app_id to apply to newly created toplevels - see
 * TkWaylandSetAppId / TkWaylandSyncAppId further down.
 */
static char *waylandAppId = NULL;
MODULE_SCOPE void TkWaylandSetAppId(const char *appId);
static void TkWaylandSyncAppId(Tcl_Interp *interp);
MODULE_SCOPE void TkWaylandForgetPendingImages(NVGcontext *vg);


/*
 * Global Wayland objects - defined here and shared with other modules.
 */
struct wl_display *waylandDisplay = NULL;
struct wl_compositor *waylandCompositor = NULL;
struct wl_subcompositor *waylandSubcompositor = NULL;
struct wl_shm *waylandShm = NULL;
struct xdg_wm_base *waylandWmBase = NULL;
struct wl_seat *waylandSeat = NULL;
EGLDisplay eglDisplay = EGL_NO_DISPLAY;
EGLContext eglContext = EGL_NO_CONTEXT;
EGLConfig  eglConfig  = NULL;


/*
 * Font data and functions for popup rendering - shared with tkWaylandPopup.c
 */
size_t sans_size = 0, bold_size = 0, mono_size = 0;
unsigned char *sans_data = NULL, *bold_data = NULL, *mono_data = NULL;

static unsigned char* readFont(
    const char* fontPath,
    size_t* size)
{
    size_t fileSize;
    FILE* file = fopen(fontPath, "rb");
    if (!file) {
        DEBUG_LOG("Could not open font file %s", fontPath);
        return NULL;
    }
    fseek(file, 0, SEEK_END);
    fileSize = ftell(file);
    fseek(file, 0, SEEK_SET);
    unsigned char* buffer = malloc(fileSize);
    if (!buffer) {
        fclose(file);
        Tcl_Panic("Could not allocate memory for font data.");
    }
    if (fileSize != fread(buffer, 1, fileSize, file)) {
	Tcl_Panic("Read failed on font file");
    }
    fclose(file);
    *size = fileSize;
    return buffer;
}

static void freeFonts()
{
    if (sans_data) {
        free(sans_data);
        sans_data = NULL;
        sans_size = 0;
    }
    if (bold_data) {
        free(bold_data);
        bold_data = NULL;
        bold_size = 0;
    }
    if (mono_data) {
        free(mono_data);
        mono_data = NULL;
        mono_size = 0;
    }
}

/*
 * The glfwWindow for the root window.
 */

GLFWwindow *mainGlfwWindow;

/* Quick GL test .*/
#if 0
static void GLtest(GLFWwindow *window) {
    int fbWidth = 0, fbHeight = 0;
    glfwGetWindowSize(window, &fbWidth, &fbHeight);
    glfwMakeContextCurrent(window);
    glViewport(0, 0, fbWidth, fbHeight); // Your expected new size
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    // Disable any potential state traps
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);

    // Draw a solid color screen-filling triangle
    glBegin(GL_TRIANGLES);
    glColor3f(1.0f, 0.0f, 0.0f); // Bright Red
    glVertex2f(-1.0f, -1.0f);    // Bottom-Left
    glVertex2f( 3.0f, -1.0f);    // Far Bottom-Right (extends past screen)
    glVertex2f(-1.0f,  3.0f);    // Far Top-Left (extends past screen)
    glEnd();
}
#endif

/*
 *----------------------------------------------------------------------
 * Tk info per GLFWwindow - data and functions
 *----------------------------------------------------------------------
 */

glfwTkInfo* glfwTkInfoList = NULL;

/*
 *----------------------------------------------------------------------
 *
 * createGlfwTkInfo --
 *
 *	Allocate and initialize a new glfwTkInfo record, link it into
 *	the global glfwTkInfoList, and create the associated NanoVG
 *	GLES3 context. Registers the bundled sans, sans-bold, and mono
 *	fonts with the newly created NanoVG context when their data is
 *	available.
 *
 *	On failure to create the NanoVG context, the given GLFW window
 *	is destroyed, the clipboard and GLFW are torn down, and NULL is
 *	returned. The partially constructed record is left on the list
 *	in that case; callers must not treat a NULL return as a usable
 *	info pointer.
 *
 * Results:
 *	Returns a pointer to the newly created glfwTkInfo record, or
 *	NULL if the NanoVG context could not be created.
 *
 * Side effects:
 *	Allocates memory via Tcl_Alloc, prepends the new record to the
 *	global glfwTkInfoList, creates a NanoVG context, and registers
 *	fonts with that context. On failure, destroys the GLFW window,
 *	cleans up the Wayland clipboard, and terminates GLFW.
 *
 *----------------------------------------------------------------------
 */

static glfwTkInfo* createGlfwTkInfo(
    GLFWwindow* glfwWindow,
    TkWindow* winPtr)
{
    glfwTkInfo *infoPtr = Tcl_Alloc(sizeof(glfwTkInfo));
    *infoPtr = (glfwTkInfo) {
	.glfwWindow = glfwWindow,
	.winPtr = winPtr,
	.flags = TKWL_NEVER_FOCUSED,
	.nextPtr = glfwTkInfoList};
    glfwTkInfoList = infoPtr;

    infoPtr->vg = nvgCreateGLES3(
        (getenv("TK_WAYLAND_NO_AA") ? 0 : NVG_ANTIALIAS)
        | NVG_STENCIL_STROKES);
    if (!infoPtr->vg) {
        DEBUG_LOG("createGlfwTkInfo: nvgCreateGLES3() failed");
        glfwDestroyWindow(glfwWindow);
        TkWaylandClipboardCleanup();	/* Before the display goes away. */
        glfwTerminate();
        return NULL;
    }
    /* Guard: readFont() can return NULL; nvgCreateFontMem derefs immediately. */
    if (sans_data && sans_size > 0) {
        nvgCreateFontMem(infoPtr->vg, "sans", sans_data, (int)sans_size, 0);
    } else {
        DEBUG_LOG("createGlfwTkInfo: sans_data missing, skipping");
    }
    if (bold_data && bold_size > 0) {
        nvgCreateFontMem(infoPtr->vg, "sans-bold", bold_data, (int)bold_size, 0);
    } else {
        DEBUG_LOG("createGlfwTkInfo: bold_data missing, skipping");
    }
    if (mono_data && mono_size > 0) {
        nvgCreateFontMem(infoPtr->vg, "mono", mono_data, (int)mono_size, 0);
    } else {
        DEBUG_LOG("createGlfwTkInfo: mono_data missing, skipping");
    }
    return infoPtr;
}

/*
 *----------------------------------------------------------------------
 *
 * destroyGlfwTkInfo --
 *
 *	Locate the glfwTkInfo record associated with the given GLFW
 *	window, unlink it from the global glfwTkInfoList, detach it
 *	from the font registry, and release its NanoVG context and
 *	memory.
 *
 *	The GLFW context is made current before the NanoVG context is
 *	deleted, and the window user pointer is cleared. The font
 *	registry is notified via TkWaylandFontContextDestroyed() so
 *	that no stale references to the NVGcontext remain; otherwise
 *	subsequent windows would render without text.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Makes the GLFW context current, clears the window user pointer,
 *	unlinks and frees the info record, destroys the NanoVG context,
 *	and updates the font registry. Panics via Tcl_Panic if no record
 *	matches the given window.
 *
 *----------------------------------------------------------------------
 */

static void destroyGlfwTkInfo(
    GLFWwindow* glfwWindow)
{
    DEBUG_LOG("destroyGlfwTkInfo");
    glfwTkInfo* prev = NULL;
    glfwTkInfo *infoPtr = glfwTkInfoList;
    while(infoPtr) {
	if (infoPtr->glfwWindow == glfwWindow) {
	    if (infoPtr == glfwTkInfoList) {
		glfwTkInfoList = infoPtr->nextPtr;
	    } else {
		prev->nextPtr = infoPtr->nextPtr;
	    }
	    glfwMakeContextCurrent(glfwWindow);
	    glfwSetWindowUserPointer(glfwWindow, NULL);
	    /*
	     * Remove all references to this NVGcontext from the font
	     * registry.  Without this, windows will be rendered without text!
	     */
	    TkWaylandFontContextDestroyed(infoPtr->vg);
	    GL_DEBUG_LOG("destroyGlfwTkInfo: before destroying vg for %s\n",
		infoPtr->winPtr ? Tk_PathName(infoPtr->winPtr) : "<bootstrap>");
	    TkWaylandForgetPendingImages(infoPtr->vg);
	    nvgDeleteGLES3(infoPtr->vg);
	    GL_DEBUG_LOG("destroyGlfwTkInfo: after destroying vg for %s\n",
		infoPtr->winPtr ? Tk_PathName(infoPtr->winPtr) : "<bootstrap>");
	    Tcl_Free(infoPtr);
	    return;
	}
	prev = infoPtr;
	infoPtr = infoPtr->nextPtr;
    }
    Tcl_Panic("DestroyGlfwTkInfo received unknown window");
}

/*
 *----------------------------------------------------------------------
 *
 * getGlfwTkInfo --
 *
 *	Search the global glfwTkInfoList for the record whose GLFW
 *	window matches the given window and return it.
 *
 * Results:
 *	Returns a pointer to the matching glfwTkInfo record. Panics via
 *	Tcl_Panic if no record matches the given window.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static glfwTkInfo*
getGlfwTkInfo(
    GLFWwindow *glfwWindow)
{
    for (glfwTkInfo* infoPtr = glfwTkInfoList;
	 infoPtr != NULL;
	 infoPtr = infoPtr->nextPtr) {
	if (infoPtr->glfwWindow == glfwWindow) {
	    return infoPtr;
	}
    }
    Tcl_Panic("GetGlfwTkInfo received unknown window");
}

/*
 *----------------------------------------------------------------------
 * isGlfwWindowValid --
 *
 *   True if win is a non-NULL GLFW window that is still registered in
 *   the glfwTkInfoList of live windows.  Callers use this to guard
 *   against acting on a GLFWwindow pointer that has already been
 *   destroyed or that never belonged to this interpreter; a stale
 *   pointer would otherwise be dereferenced or passed back into GLFW.
 *
 * Results:
 *   1 if win is non-NULL and present in glfwTkInfoList, 0 otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static int
isGlfwWindowValid(GLFWwindow *win)
{
    if (!win) return 0;
    for (glfwTkInfo *p=glfwTkInfoList; p; p=p->nextPtr)
	if (p->glfwWindow==win) return 1;
    return 0;
}

/*
 *----------------------------------------------------------------------
 * IsUnmappedEmptyRoot --
 *
 *   True if the toplevel containing winPtr is the interpreter's main
 *   window, has no children, and has not been mapped yet.  Such a window
 *   is not drawn or presented (this avoids painting a root that is about
 *   to be withdrawn).  Once TkWmMapWindow has set TK_MAPPED, an empty
 *   root must be drawn and presented like any other toplevel; otherwise
 *   no buffer is ever committed after glfwShowWindow and the compositor
 *   never displays it.
 *
 * Results:
 *   1 if window meets the specified condition, 0 otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static int
IsUnmappedEmptyRoot(TkWindow *winPtr)
{
    TkWindow *top = winPtr;

    while (top && !Tk_IsTopLevel(top)) {
        top = top->parentPtr;
    }
    if (top == NULL || top->childList != NULL || (top->flags & TK_MAPPED)) {
        return 0;
    }
    return top->mainPtr && top == top->mainPtr->winPtr;
}


/*
 * Batched NanoVG frame state --
 *
 * Batches NanoVG drawing across consecutive BeginDraw/EndDraw pairs for the
 * same widget (matching toplevel, clip window, scale, and size), instead of
 * opening a new frame per call. BeginDraw saves state and translates;
 * EndDraw restores. The clip mask is drawn once at flush time rather than
 * per frame.
 *
 * A frame flushes when the widget, toplevel, drawable, scale, or size
 * changes. Batching intentionally stops at widget boundaries because the
 * clip mask clears the whole depth buffer, so one held-open frame can only
 * carry one widget's mask. Additional flush points: renderFBO (present),
 * Tk_ClipDrawableToRect, and a safety check in EndDraw. Callers that read
 * back the FBO, resize/recreate it, or lose the GL context must call
 * TkWaylandFlushOpenFrame() first. Pixmap draws use a separate FBO and keep
 * their per-call frame; a pixmap BeginDraw flushes any open window frame
 * first.
 */

typedef struct TkWaylandOpenFrame {
    GLFWwindow *glfwWindow;
    TkWindow *toplevelPtr;
    TkWindow *clipWinPtr;
    void *clipPrivatePtr;
    NVGcontext *vg;
    Tcl_Interp *interp;
    float scale;
    int width;
    int height;
    int draws;
    Drawable drawable;
    float offsetX, offsetY;
    int childX, childY;
} TkWaylandOpenFrame;

/*
 * One open frame per thread, not one per process: Tk may run several
 * interpreters on one thread and several threads each with its own
 * interpreter, and a single static openFrame let one interpreter's
 * BeginDraw fold into, flush, or cancel another's frame. Tcl_GetThreadData
 * gives each thread its own slot; the interp field below separates
 * interpreters sharing a thread. Access only through OPEN_FRAME().
 */
static Tcl_ThreadDataKey openFrameKey;
#define OPEN_FRAME() \
    ((*(TkWaylandOpenFrame *) Tcl_GetThreadData(&openFrameKey, \
            sizeof(TkWaylandOpenFrame))))
/* Shorthand kept for the existing sites; all of them mean this thread's frame. */
#define openFrame OPEN_FRAME()

/*
 * Deferred NanoVG image deletion --
 *
 * nvgFill() with an image pattern only queues a draw call; the texture is
 * sampled later, inside nvgEndFrame(). A texture must therefore outlive
 * the frame that references it. Callers that create a temporary NanoVG
 * image (TkpPutRGBAImage, XCopyPlane) hand its id to
 * TkWaylandDeferImageDelete() instead of calling nvgDeleteImage(); the id
 * is freed by DrainPendingImages() once nvgEndFrame() or nvgCancelFrame()
 * has run on the same NanoVG context, so a path that silently skips the
 * frame flush can no longer free a texture that is still queued.
 *
 * The table is per thread, like the open frame above, because GL contexts
 * and NanoVG contexts belong to one thread.
 */

#define TKWL_MAX_PENDING_IMAGES 64

typedef struct TkWaylandPendingImage {
    NVGcontext *vg;
    int id;
} TkWaylandPendingImage;

typedef struct TkWaylandPendingImages {
    TkWaylandPendingImage list[TKWL_MAX_PENDING_IMAGES];
    int count;
} TkWaylandPendingImages;

static Tcl_ThreadDataKey pendingImagesKey;
#define PENDING_IMAGES() \
    ((*(TkWaylandPendingImages *) Tcl_GetThreadData(&pendingImagesKey, \
            sizeof(TkWaylandPendingImages))))

/*
 *----------------------------------------------------------------------
 *
 * DrainPendingImages --
 *
 *      Deletes every deferred NanoVG image that belongs to the given
 *      NanoVG context. Call it only immediately after nvgEndFrame() or
 *      nvgCancelFrame() on that context, when no queued draw call can
 *      still reference the textures.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Deletes GL textures through nvgDeleteImage(). Entries for other
 *      NanoVG contexts are kept. If no GL context is current, nothing is
 *      deleted and the entries stay pending for the next drain.
 *
 *----------------------------------------------------------------------
 */

static void
DrainPendingImages(
    NVGcontext *vg)
{
    TkWaylandPendingImages *pendPtr = &PENDING_IMAGES();
    int i, kept = 0;

    if (vg == NULL || pendPtr->count == 0 || glfwGetCurrentContext() == NULL) {
        return;
    }
    for (i = 0; i < pendPtr->count; i++) {
        if (pendPtr->list[i].vg == vg) {
            nvgDeleteImage(vg, pendPtr->list[i].id);
        } else {
            pendPtr->list[kept++] = pendPtr->list[i];
        }
    }
    pendPtr->count = kept;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandDeferImageDelete --
 *
 *      Schedules a temporary NanoVG image for deletion once the frame
 *      that may still reference it has been ended or cancelled. Use this
 *      instead of nvgDeleteImage() for images created while drawing.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Records the image in the per-thread pending table. If the table
 *      is full, flushes the open frame (which drains the table); if that
 *      still frees no slot, the oldest entry is deleted at once (or just
 *      dropped, leaking its texture, when no GL context is current).
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandDeferImageDelete(
    NVGcontext *vg,
    int id)
{
    TkWaylandPendingImages *pendPtr = &PENDING_IMAGES();

    if (vg == NULL || id <= 0) {
        return;
    }
    if (pendPtr->count == TKWL_MAX_PENDING_IMAGES) {
        TkWaylandFlushOpenFrameReason(TKWL_FLUSH_IMAGES);
    }
    if (pendPtr->count == TKWL_MAX_PENDING_IMAGES) {
        if (glfwGetCurrentContext() != NULL) {
            nvgDeleteImage(pendPtr->list[0].vg, pendPtr->list[0].id);
        }
        memmove(&pendPtr->list[0], &pendPtr->list[1],
                (TKWL_MAX_PENDING_IMAGES - 1) * sizeof(pendPtr->list[0]));
        pendPtr->count--;
    }
    pendPtr->list[pendPtr->count].vg = vg;
    pendPtr->list[pendPtr->count].id = id;
    pendPtr->count++;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandForgetPendingImages --
 *
 *      Discards the pending-image entries of a NanoVG context that is
 *      about to be destroyed. nvgDeleteGLES3() releases the textures the
 *      context owns, so they must not be deleted again afterwards.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Removes entries from the per-thread pending table.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandForgetPendingImages(
    NVGcontext *vg)
{
    TkWaylandPendingImages *pendPtr = &PENDING_IMAGES();
    int i, kept = 0;

    for (i = 0; i < pendPtr->count; i++) {
        if (pendPtr->list[i].vg != vg) {
            pendPtr->list[kept++] = pendPtr->list[i];
        }
    }
    pendPtr->count = kept;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWindowIsInTree --
 *
 *      Is target still a live window in the tree rooted at root?
 *      Walks childList/nextPtr starting at root, comparing pointer
 *      values only. It NEVER dereferences target: target may be a
 *      dangling pointer to a window freed since BeginDraw stored it,
 *      and even reading target->flags would segfault (that was the
 *      crash in the previous version of this guard, which walked
 *      target's parentPtr chain). Every pointer this function
 *      dereferences is reachable from the live root, so it is live.
 *
 * Results:
 *      1 if target is found in the tree rooted at root, 0 otherwise.
 *
 * Side effects:
 *      None.
 *
 *----------------------------------------------------------------------
 */

static int
TkWaylandWindowIsInTree(
    TkWindow *root,
    TkWindow *target)
{
    TkWindow *child;

    if (root == NULL || target == NULL) {
        return 0;
    }
    if (root == target) {
        return 1;
    }

    for (child = root->childList; child != NULL; child = child->nextPtr) {
        if (TkWaylandWindowIsInTree(child, target)) {
            return 1;
        }
    }

    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandCancelOpenFrame --
 *
 *      Cancel the open frame without drawing its clip mask. Used when
 *      the frame's window is going away: drawing the mask would touch
 *      a window that is dead, half-built, or a different window that
 *      reused the same address.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Clears TKWL_IS_DRAWING on the frame's GLFW info and resets
 *      the open-frame state. Deferred NanoVG images of the frame's
 *      context are deleted once the frame is cancelled.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandCancelOpenFrame(void)
{
    glfwTkInfo *infoPtr;
    if (openFrame.glfwWindow == NULL || openFrame.vg == NULL) {
        return;
    }
    if (!isGlfwWindowValid(openFrame.glfwWindow)) {
        /* Info record (and its NanoVG context) already destroyed;
         * nothing to cancel, just drop the stale frame state. */
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        openFrame.toplevelPtr = NULL;
        openFrame.clipWinPtr = NULL;
        openFrame.clipPrivatePtr = NULL;
        openFrame.interp = NULL;
        openFrame.draws = 0;
        return;
    }
    infoPtr = getGlfwTkInfo(openFrame.glfwWindow);
    if (infoPtr != NULL) {
        infoPtr->flags &= ~TKWL_IS_DRAWING;
    }
    nvgCancelFrame(openFrame.vg);
    DrainPendingImages(openFrame.vg);
    openFrame.glfwWindow = NULL;
    openFrame.vg = NULL;
    openFrame.toplevelPtr = NULL;
    openFrame.clipWinPtr = NULL;
    openFrame.clipPrivatePtr = NULL;
    openFrame.interp = NULL;
    openFrame.draws = 0;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandCancelOpenFrameForWindow --
 *
 *      If winPtr is the open frame's clip window or its toplevel,
 *      cancel the frame. Call this from every window-destroy path
 *      (toplevel via TkWaylandDestroyWindow, child windows via
 *      TkWaylandWindowDestroyed() called from TkpDestroyWindow in
 *      tkWaylandWindow.c) BEFORE the
 *      TkWindow is freed or unlinked, while winPtr is still live.
 *      Equality is enough here: this runs at destroy time, not at
 *      flush time, so the pointer cannot yet have been reused.
 *      Cancelling on any destroy of an ancestor is also correct,
 *      because destroying an ancestor frees the clip window too;
 *      callers that destroy a subtree should pass the subtree root.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May cancel the open frame.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandCancelOpenFrameForWindow(
    TkWindow *winPtr)
{
    TkWindow *ancestor;

    if (winPtr == NULL || openFrame.glfwWindow == NULL) {
        return;
    }
    if (openFrame.clipWinPtr == winPtr
            || openFrame.toplevelPtr == winPtr) {
        TkWaylandCancelOpenFrame();
        return;
    }
    /*
     * Destroying an ancestor frees the clip window too. The clip
     * window is still live at destroy time (this hook runs before
     * Tk frees it), so walking its parent chain is safe here --
     * unlike at flush time, where the stored pointer may dangle.
     */
    for (ancestor = openFrame.clipWinPtr; ancestor != NULL;
            ancestor = ancestor->parentPtr) {
        if (ancestor == winPtr) {
            TkWaylandCancelOpenFrame();
            return;
        }
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWindowDestroyed --
 *
 *      Destroy-time hook for child windows. Call this from
 *      TkpDestroyWindow() in tkWaylandWindow.c (the one-line
 *      wiring is shown below) BEFORE Tk frees or unlinks winPtr:
 *
 *          TkWaylandWindowDestroyed(winPtr);
 *
 *      Toplevels keep their existing TkWaylandDestroyWindow()
 *      path, which calls TkWaylandCancelOpenFrameForWindow()
 *      directly; this entry point exists so child destroys --
 *      which have no GLFW window and never reach that path --
 *      cancel the frame too. Without it, a destroyed child's
 *      address can be reused by an already-mapped window before
 *      the flush, and the old widget's draws are clipped to
 *      the new window (Serhiy's issue 1).
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May cancel the open frame.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandWindowDestroyed(
    TkWindow *winPtr)
{
    TkWaylandCancelOpenFrameForWindow(winPtr);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandFlushOpenFrame --
 *
 *      Flushes any frame held open by the batched NanoVG draw path.
 *      Validates the stored toplevel and clip window, then draws the
 *      clip mask once and ends the frame. If anything has gone stale
 *      (dead toplevel, destroyed clip window, unmapped root, invalid
 *      FBO), the frame is cancelled instead.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May draw the clip mask, end the NanoVG frame, clear the open
 *      frame state, and clear TKWL_IS_DRAWING. Leaves no framebuffer
 *      bound. After nvgEndFrame() or nvgCancelFrame() it deletes the
 *      temporary NanoVG images deferred for that context (see
 *      TkWaylandDeferImageDelete). Early returns that neither end nor
 *      cancel the frame leave those images pending, because queued draw
 *      calls may still reference them.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandFlushOpenFrameReason(int reason)
{
    glfwTkInfo *infoPtr;
    GLFWwindow *glfwWindow;
    TkWindow *toplevelPtr, *clipWinPtr;
    NVGcontext *vg;
    int fbWidth, fbHeight, status;

    if (openFrame.glfwWindow == NULL || openFrame.vg == NULL) {
        return;
    }
    tkwlPerfFlush[reason]++;
    tkwlPerfFlushTotal++;
    tkwlPerfDrawsFlushed += openFrame.draws;

    glfwWindow = openFrame.glfwWindow;
    toplevelPtr = openFrame.toplevelPtr;
    clipWinPtr = openFrame.clipWinPtr;
    vg = openFrame.vg;
    if (!isGlfwWindowValid(glfwWindow)) {
        /* Info record and NanoVG context already destroyed. */
        tkwlPerfFlushCancelled++;
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        openFrame.draws = 0;
        return;
    }
    infoPtr = getGlfwTkInfo(glfwWindow);

    /*
     * Validate the toplevel without trusting the stored pointer:
     * the GLFW window's own TkWindow must still be this toplevel.
     * Only after that match is it safe to dereference toplevelPtr.
     */
    if (!isGlfwWindowValid(glfwWindow)
            || toplevelPtr == NULL
            || infoPtr == NULL
            || infoPtr->winPtr != toplevelPtr
            || (toplevelPtr->flags & TK_ALREADY_DEAD)
            || !toplevelPtr->privatePtr
            || !toplevelPtr->privatePtr->glfwWindow) {
        nvgCancelFrame(vg); tkwlPerfFlushCancelled++;
        DrainPendingImages(vg);
        if (infoPtr != NULL) {
            infoPtr->flags &= ~TKWL_IS_DRAWING;
        }
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        return;
    }

    if (!(infoPtr->flags & TKWL_IS_DRAWING)) {
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        return;
    }

    /*
     * The clip window is a raw pointer stored at BeginDraw time,
     * and the flush runs later -- in the next widget's BeginDraw,
     * in a present, or in a direct FBO read. Generic Tk code runs
     * in between and can destroy that widget while its toplevel
     * lives on. Before batching, the mask was drawn immediately
     * inside EndDraw, while the widget was guaranteed alive; now
     * it is not.
     *
     * DO NOT validate it by reading clipWinPtr->flags or walking
     * its parentPtr chain: if the window was freed, the pointer
     * is dangling and even that read segfaults -- that was the
     * crash in the previous version of this guard. Instead,
     * prove it is still live by finding the same pointer value
     * in the toplevel's live window tree
     * (TkWaylandWindowIsInTree), which dereferences only live
     * windows reachable from the toplevel. If it is not found,
     * the queued draws belong to a widget that is going away:
     * cancel the frame instead of handing a stale window to
     * tkWaylandDrawClipMask/getBounds.
     */
    if (!TkWaylandWindowIsInTree(toplevelPtr, clipWinPtr)) {
        nvgCancelFrame(vg); tkwlPerfFlushCancelled++;
        DrainPendingImages(vg);
        infoPtr->flags &= ~TKWL_IS_DRAWING;
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        return;
    }

    /*
     * IsInTree only proves the pointer value is in the live tree.
     * It does NOT prove this is the same window BeginDraw saw:
     * button.test destroys .l and creates a new .l at the same
     * address, so the new window passes IsInTree while it is still
     * half-built (privatePtr == NULL, not yet mapped/created).
     * The mask path (tkWaylandDrawClipMask/getBounds) dereferences
     * clipWinPtr->privatePtr, so a half-built window segfaults
     * here. The privatePtr snapshot proves it is the SAME window
     * BeginDraw saw: a new window reusing the clip window's address
     * gets a fresh privatePtr, so a mismatch means the old widget's
     * draws would be clipped to the new window -- even when the new
     * window is already mapped. This is the backstop for a destroy
     * path that missed TkWaylandWindowDestroyed(); it is not
     * airtight on its own (a freed privatePtr can itself be reused
     * at the same address), which is why the destroy-time cancel
     * above is the real fix.
     *
     * Because IsInTree just proved the pointer is live, dereferencing
     * it now is safe -- unlike before the check.
     */
    if ((void *) clipWinPtr->privatePtr != openFrame.clipPrivatePtr
            || (clipWinPtr->flags & TK_ALREADY_DEAD)
            || clipWinPtr->privatePtr == NULL
            || !Tk_IsMapped(clipWinPtr)) {
        nvgCancelFrame(vg); tkwlPerfFlushCancelled++;
        DrainPendingImages(vg);
        infoPtr->flags &= ~TKWL_IS_DRAWING;
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        return;
    }

    if (IsUnmappedEmptyRoot(toplevelPtr)) {
        nvgCancelFrame(vg); tkwlPerfFlushCancelled++;
        DrainPendingImages(vg);
        infoPtr->flags &= ~TKWL_IS_DRAWING;
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        return;
    }

    TkWaylandMakeCurrent(glfwWindow);
    /* The backing store's own size is authoritative; asking GLFW
     * again per flush is pure overhead. */
    nvgImageSize(vg, toplevelPtr->privatePtr->fb->image,
            &fbWidth, &fbHeight);
    if (fbWidth <= 0 || fbHeight <= 0) {
        nvgCancelFrame(vg); tkwlPerfFlushCancelled++;
        DrainPendingImages(vg);
        infoPtr->flags &= ~TKWL_IS_DRAWING;
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        return;
    }

    nvgluBindFramebuffer(toplevelPtr->privatePtr->fb);
    glViewport(0, 0, fbWidth, fbHeight);

    (void) status; /* FBO completeness is checked at creation/resize. */
    /* Rectangular clip (no exclusion rects) needs no depth mask:
     * glScissor around nvgEndFrame does it, skipping the full
     * depth clear and mask draw. */
    int useScissor = 0;
    int scX = 0, scY = 0, scW = 0, scH = 0;
    { double t0 = TkWaylandPerfNow();
      if (clipWinPtr->privatePtr->clipDirty) {
          tkwlPerfFlushClipDirty++;
          { double tu=TkWaylandPerfNow();
            updateClipRects(clipWinPtr, glfwWindow);
            tkwlPerfTimeUpdateClip += TkWaylandPerfNow()-tu; }
          clipWinPtr->privatePtr->clipDirty = 0;
      }
      if (clipWinPtr->privatePtr->clipRectCount == 0) {
          tkwlPerfFlushZeroRects++;
      }
      tkwlPerfTotalClipRects += clipWinPtr->privatePtr->clipRectCount;
      if (clipWinPtr->privatePtr->clipRectCount == 0
              && !(clipWinPtr->flags & TK_EMBEDDED)) {
          /* Scissor path disabled: computed rect was wrong for
           * nested widgets (scroll smearing, unpainted strip). */
          float scale; int ox = 0, oy = 0;
          TkWindow *w = clipWinPtr;
          float x0, y0, x1, y1;
          glfwGetWindowContentScale(glfwWindow, &scale, NULL);
          while (w != NULL && !Tk_IsTopLevel(w)) {
              ox += w->changes.x; oy += w->changes.y;
              w = w->parentPtr;
          }
          int menubar = (w != NULL) ? TkWaylandMenubarOffset(w) : 0;
          oy += menubar;
          x0 = ox; y0 = oy;
          x1 = ox + Tk_Width(clipWinPtr);
          y1 = oy + Tk_Height(clipWinPtr);
          /* Intersect every ancestor. */
          { int ax = ox, ay = oy; TkWindow *a = clipWinPtr;
            while (a != NULL && !Tk_IsTopLevel(a)) {
                ax -= a->changes.x; ay -= a->changes.y;
                a = a->parentPtr;
                if (a != NULL) {
                    /* Ancestor origins are in toplevel coords;
                     * every ancestor rect sits below the menubar,
                     * not just the toplevel's. Omitting it shifted
                     * the scissor up by the menubar height and
                     * clipped a strip off the bottom. */
                    int atop = ay + menubar;
                    if (ax > x0) x0 = ax;
                    if (atop > y0) y0 = atop;
                    if (ax + Tk_Width(a) < x1) x1 = ax + Tk_Width(a);
                    if (atop + Tk_Height(a) < y1) y1 = atop + Tk_Height(a);
                }
            } }
          { clipRect br = clipWinPtr->privatePtr->boundsRect;
            if (br.w > 0 && br.h > 0) {
                if (ox + br.x > x0) x0 = ox + br.x;
                if (oy + br.y > y0) y0 = oy + br.y;
                if (ox + br.x + br.w < x1) x1 = ox + br.x + br.w;
                if (oy + br.y + br.h < y1) y1 = oy + br.y + br.h;
            } }
          if (x1 > x0 && y1 > y0) {
              useScissor = 1;
              scX = (int)(x0 * scale); scW = (int)((x1 - x0) * scale);
              scH = (int)((y1 - y0) * scale);
              scY = fbHeight - (int)(y1 * scale);
          }
      }
      if (!useScissor) {
          tkwlPerfMaskDraws++;
          { double tm=TkWaylandPerfNow();
            tkWaylandDrawClipMask(clipWinPtr, glfwWindow);
            tkwlPerfTimeMaskDraw += TkWaylandPerfNow()-tm; }
      } else {
          tkwlPerfScissorFlushes++;
      }
      tkwlPerfTimeMask += TkWaylandPerfNow() - t0; }

    if (useScissor) {
        /* Clip is per-draw nvgScissor; only depth mask is skipped. */
        glDisable(GL_DEPTH_TEST);
    } else {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
    }
    infoPtr->flags &= ~TKWL_IS_DRAWING;
    { double t0 = TkWaylandPerfNow();
      nvgEndFrame(vg);
      tkwlPerfTimeEndFrame += TkWaylandPerfNow() - t0; }
    if (useScissor) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
    }
    DrainPendingImages(vg);
    nvgluBindFramebuffer(NULL);

    /*
     * Balance nvgBeginFrame's own nvgSave; per-draw saves are
     * balanced by EndDraw.
     */
    nvgRestore(vg);

    openFrame.glfwWindow = NULL;
    openFrame.vg = NULL;
    openFrame.toplevelPtr = NULL;
    openFrame.clipWinPtr = NULL;
    openFrame.clipPrivatePtr = NULL;
    openFrame.interp = NULL;
    openFrame.draws = 0;
}

MODULE_SCOPE void
TkWaylandFlushOpenFrame(void)
{
    TkWaylandFlushOpenFrameReason(TKWL_FLUSH_EXTERNAL);
}

/*
 *----------------------------------------------------------------------
 *
 * renderFBO --

 *
 *      This static function is called to draw the current contents of the
 *      backing store framebuffer of a glfwWindow on the screen.  It uses the
 *      glBlitFramebuffer to blit the framebuffer to the back buffer in the
 *      window's OpenGL context and then calls glfwSwapBuffers to swap the
 *      back buffer to the screen.  The backing store FBO is left unchanged
 *      for subsequent drawing functions to modify.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      The current state of the window's backing store framebuffer
 *      is rendered on the screen.
 * ----------------------------------------------------------------------
 */

static int renderFBO(
    GLFWwindow *glfwWindow,
    int force)			/* Swap even if the last swap was recent. */
{
    if (shutdownInProgress) return 1;
    if (!glfwWindow) return 1;
    if (!isGlfwWindowValid(glfwWindow)) return 1;
    if (glfwWindowShouldClose(glfwWindow)) return 1;
    if (!glfwGetWindowAttrib(glfwWindow, GLFW_VISIBLE)) return 1;
    if (glfwGetWindowAttrib(glfwWindow, GLFW_ICONIFIED)) return 1;
    glfwTkInfo *infoPtr = glfwGetWindowUserPointer(glfwWindow);
    if (!infoPtr || !infoPtr->winPtr || !infoPtr->winPtr->privatePtr) return 1;
    NVGLUframebuffer *fb = infoPtr->winPtr->privatePtr->fb;
    if (!fb || fb->fbo==0) return 1;
    if (IsUnmappedEmptyRoot(infoPtr->winPtr)) return 1;
    int fbW,fbH;
    /* Present is a flush point: queued drawing is not in the FBO until nvgEndFrame. */
    static struct { GLFWwindow *window; double lastSwap; } swapTimes[16];
    static int swapTimeCount = 0;
    int slot; double now=glfwGetTime();
    for (slot=0;slot<swapTimeCount;slot++)
        if (swapTimes[slot].window==glfwWindow) break;
    if (slot==swapTimeCount && swapTimeCount<16) {
        swapTimes[slot].window=glfwWindow; swapTimes[slot].lastSwap=0;
        swapTimeCount++;
    }
    if (!force && slot<swapTimeCount && now-swapTimes[slot].lastSwap<0.008) {
        tkwlPerfSwapThrottled++; return 0;
    }
    tkwlPerfPresents++;
    { double t0=TkWaylandPerfNow();
      TkWaylandFlushOpenFrameReason(TKWL_FLUSH_PRESENT);
      tkwlPerfTimeRender += TkWaylandPerfNow()-t0; }
    double tblit=TkWaylandPerfNow();
    TkWaylandMakeCurrent(glfwWindow);
    /* Blit exactly the backing store; its size is authoritative. */
    nvgImageSize(infoPtr->vg, fb->image, &fbW, &fbH);
    if (fbW<=0||fbH<=0) return 1;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb->fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    { static int once=0;
      if (!once && getenv("TK_WAYLAND_PERF")) { once=1;
        fprintf(stderr,"[tkwl-perf] renderer=%s fb=%dx%d\n",
            (const char*)glGetString(GL_RENDERER), fbW, fbH); }
      double tb=TkWaylandPerfNow();
      glBlitFramebuffer(0,0,fbW,fbH,0,0,fbW,fbH,GL_COLOR_BUFFER_BIT,GL_NEAREST);
      tkwlPerfTimeBlitCall += TkWaylandPerfNow()-tb; }
    if (!isGlfwWindowValid(glfwWindow)) return 1;
    if (!glfwGetWindowAttrib(glfwWindow, GLFW_VISIBLE)) return 1;
    { double tsw=TkWaylandPerfNow();
      glfwSwapBuffers(glfwWindow);
      tkwlPerfTimeSwap += TkWaylandPerfNow()-tsw; }
    tkwlPerfTimeBlit += TkWaylandPerfNow()-tblit;
    tkwlPerfSwaps++;
    if (slot < swapTimeCount) swapTimes[slot].lastSwap=glfwGetTime();
    return 1;
}


/*
 *----------------------------------------------------------------------
 *
 * Tk_ClipDrawableToRect --
 *
 *      There are a number of places in the generic Tk code where a complex
 *      drawing operation is "double-buffered" copying a rectangle in
 *      a window to a pixmap, drawing into the pixmap, and then copying
 *      the pixmap back onto the original screen rectangle.  Platforms
 *      such macOS and Wayland, for which drawing to a window is already
 *      double-buffered, can opt out of this behavior by defining
 *      NO_DOUBLE_BUFFERING.  The alternative code first calls this
 *      function with arguments describing the rectangle, then draws
 *      directly to the screen (i.e. to the backing store for the window)
 *      and then calls this function again with an infinite rectangle
 *      having width and height -1.
 *
 *      To make this work correctly in this port we avoid calling
 *      glfwSwapBuffers between the two calls.  In the second call
 *      we blit the rectange from our backing store framebuffer and
 *      the call glfwSwapBuffers.  We don't bother clipping the
 *      drawing operations.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Calls to glfwSwapBuffers are blocked when a finite rectangle
 *      is passed, and when an infinite rectangle is passed the original
 *      rectangle is blitted to the backing store framebuffer and
 *      glfwSwapBuffers is called.
 *
 *----------------------------------------------------------------------
 */

void
Tk_ClipDrawableToRect(
    TCL_UNUSED(Display *),
    Drawable drawable,
    int x, int y,
    int width, int height)
{
    if (TkWaylandDrawableIsPixmap(drawable)) {
	/* No-op for pixmaps. */
	return;
    }
    GLFWwindow *glfwWindow = TkWaylandGetGLFWwindowFromDrawable(drawable);
    if (!glfwWindow) {
        DEBUG_LOG("Tk_ClipDrawableToRect: no glfwWindow for drawable");
        return;
    }
    glfwTkInfo *glfwInfoPtr = glfwGetWindowUserPointer(glfwWindow);
    if (!glfwInfoPtr) {
        DEBUG_LOG("Tk_ClipDrawableToRect: no infoPtr");
        return;
    }
    TkWindow *winPtr = TkWaylandTkWindowFromDrawable(drawable);
    if (!winPtr) {
        DEBUG_LOG("Tk_ClipDrawableToRect: no winPtr");
        return;
    }
    if (!winPtr->privatePtr) {
        DEBUG_LOG("Tk_ClipDrawableToRect: no privatePtr for %s", Tk_PathName(winPtr));
        return;
    }
    /*
     * The backing-store framebuffer lives on the TOPLEVEL's privatePtr,
     * not on each individual child widget's -- only InitializeGlfwWindow
     * (called for toplevels) ever populates ->fb.  A non-toplevel widget
     * such as a Text widget always has privatePtr->fb == NULL, so
     * checking winPtr->privatePtr->fb directly made every clip Begin/End
     * call for a child widget fall into the "not ready" branch below.
     * Walk up to the toplevel here so he readiness check
     * matches where ->fb actually lives.
     */
    TkWindow *toplevelPtr = winPtr;
    while (!Tk_IsTopLevel(toplevelPtr)) {
        toplevelPtr = toplevelPtr->parentPtr;
    }
    if (!toplevelPtr->privatePtr || !toplevelPtr->privatePtr->fb) {
        DEBUG_LOG("Tk_ClipDrawableToRect: no fb for toplevel of %s - skipping",
                Tk_PathName(winPtr));
        /* Still clear/set flags to avoid stale DONT_SWAP state */
        if (width == -1 || height == -1) {
            glfwInfoPtr->flags &= ~TKWL_DONT_SWAP;
            glfwInfoPtr->flags &= ~TKWL_NEEDS_DISPLAY;
        }
        return;
    }
    DEBUG_LOG("Tk_ClipDrawableToRect: %s %dx%d+%d+%d",
	Tk_PathName(winPtr), width, height, x, y);

    if (width == -1 || height == -1) {
	DEBUG_LOG("Clearing clipRect for %s", Tk_PathName(winPtr));
	glfwInfoPtr->flags &= ~TKWL_DONT_SWAP;
	glfwInfoPtr->flags |= TKWL_NEEDS_DISPLAY;
	/* deferred to DisplayAllWindows */
    } else {
	DEBUG_LOG("Adding clipRect for %s", Tk_PathName(winPtr));
	if (winPtr == toplevelPtr) {
	    glfwInfoPtr->flags |= TKWL_DONT_SWAP;
	    glfwInfoPtr->flags &= ~TKWL_NEEDS_DISPLAY;
	}
    }
    tkwlPerfClipRectCalls++;
    /* boundsRect is enforced by per-draw nvgScissor and no longer
     * folded into the depth mask, so a change needs neither a
     * flush nor clipDirty, even on the mask path. */
    if (openFrame.glfwWindow != NULL) {
        tkwlPerfClipRectSkippedFlush++;
    }
    winPtr->privatePtr->boundsRect=(clipRect){.x=x,.y=y,.w=width,.h=height};
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandPresentWindow --
 *
 *	Show the backing store framebuffer of a window at once, without
 *	throttling, e.g. to commit a new size.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Swaps the buffers of the window.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandPresentWindow(
    GLFWwindow *glfwWindow)
{
    glfwTkInfo *infoPtr;

    if (!glfwWindow || !isGlfwWindowValid(glfwWindow)) {
	return;
    }
    infoPtr = (glfwTkInfo *) glfwGetWindowUserPointer(glfwWindow);
    if (renderFBO(glfwWindow, 1) && infoPtr) {
	infoPtr->flags &= ~TKWL_NEEDS_DISPLAY;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * PresentOverridePopup --
 *
 *	Copies the backing store of an override-redirect toplevel to its
 *	wl_subsurface popup (see the comment on override-redirect toplevels
 *	in tkWaylandWm.c).  The backing store is that of the toplevel's
 *	hidden GLFW window, and is read in that window's GL context, which
 *	owns the framebuffer object.  This is a direct FBO read, so it
 *	flushes any open frame first (see TkWaylandFlushOpenFrame).
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Commits a new buffer on the popup surface.
 *
 *----------------------------------------------------------------------
 */

static void
PresentOverridePopup(
    glfwTkInfo *infoPtr)
{
    TkWindow *winPtr = infoPtr->winPtr;
    TkWaylandPopup *popup = TkWaylandWmGetOverridePopup(winPtr);
    GLFWwindow *glfwWindow = infoPtr->glfwWindow;
    NVGLUframebuffer *fb;
    unsigned char *pixels;
    int fbW = 0, fbH = 0;

    if (popup == NULL || shutdownInProgress
	    || (winPtr->flags & (TK_ALREADY_DEAD | TK_MAPPED)) != TK_MAPPED
	    || !winPtr->privatePtr || !isGlfwWindowValid(glfwWindow)) {
	return;
    }
    fb = winPtr->privatePtr->fb;
    if (fb == NULL || fb->fbo == 0) {
	return;
    }
    glfwMakeContextCurrent(glfwWindow);
    glfwGetFramebufferSize(glfwWindow, &fbW, &fbH);
    if (fbW <= 0 || fbH <= 0) {
	return;
    }
    pixels = (unsigned char *) malloc((size_t) fbW * fbH * 4);
    if (pixels == NULL) {
	return;
    }
    /*
     * Direct FBO read: queued drawing is not in the backing store
     * until TkWaylandFlushOpenFrame() ends the frame. Read before
     * flushing and the popup shows the previous frame's pixels.
     */
    TkWaylandFlushOpenFrame();
    glFlush();
    glBindFramebuffer(GL_FRAMEBUFFER, fb->fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, fbW, fbH, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    TkWaylandPopupPresentPixels(popup, pixels, fbW, fbH);
    free(pixels);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandDisplayAllWindows --
 *
 *	Called by TkWaylandSetupProc to display any "dirty" windows whose
 *      backing store framebuffer has been changed by a display proc run by
 *      Tcl_DoOneEvent since the last call to the SetupProc.  The framebuffer
 *      is blitted to the GL back buffer and then gflwSwapBuffers is called.
 *
 * Results:
 *	1 if a visible window was left undisplayed because the last display
 *	or swap was too recent, so that the caller must call again soon;
 *	0 otherwise.
 *
 * Side effects:
 *	Updates windows on the screen.
 *----------------------------------------------------------------------
 */

static int
NeedsDisplaySoon(void)
{
    for (glfwTkInfo *p=glfwTkInfoList; p; p=p->nextPtr) {
        if ((p->flags & TKWL_NEEDS_DISPLAY) && p->glfwWindow
                && glfwGetWindowAttrib(p->glfwWindow, GLFW_VISIBLE)
                && !glfwGetWindowAttrib(p->glfwWindow, GLFW_ICONIFIED)) {
            return 1;
        }
    }
    return 0;
}

MODULE_SCOPE int
TkWaylandDisplayAllWindows()
{
    static double lastDisplay=0;
    int retry=0;
    double nowDisp=glfwGetTime();
    if (shutdownInProgress) return 0;
    /* Only real displays count: a call with nothing to show must not delay the next one. */
    if (nowDisp-lastDisplay<0.005) return NeedsDisplaySoon();
    if (glfwTkInfoList==NULL) return 0;

    /*
     * Override-redirect toplevels are shown in subsurfaces, not by
     * swapping the buffers of their (hidden) GLFW window, so they are
     * presented first and skipped by the loops below.
     */
    for (glfwTkInfo *p=glfwTkInfoList; p; p=p->nextPtr) {
        if (!(p->flags & TKWL_NEEDS_DISPLAY) || !p->winPtr) continue;
        if (TkWaylandWmGetOverridePopup(p->winPtr) != NULL) {
            p->flags &= ~TKWL_NEEDS_DISPLAY;
            PresentOverridePopup(p);
            lastDisplay=nowDisp;
        }
    }

    int anyMappable=0;
    for (glfwTkInfo *p=glfwTkInfoList; p; p=p->nextPtr) {
        if (!p->glfwWindow) continue;
        if (glfwWindowShouldClose(p->glfwWindow)) continue;
        if (!p->winPtr || !p->winPtr->privatePtr || !p->winPtr->privatePtr->fb) continue;
        if (!glfwGetWindowAttrib(p->glfwWindow, GLFW_VISIBLE)) continue;
        if (glfwGetWindowAttrib(p->glfwWindow, GLFW_ICONIFIED)) continue;
        anyMappable=1; break;
    }
    if (!anyMappable) {
        for (glfwTkInfo *p=glfwTkInfoList; p; p=p->nextPtr) {
            if (!p->glfwWindow) continue;
            if (!glfwGetWindowAttrib(p->glfwWindow, GLFW_VISIBLE) || glfwGetWindowAttrib(p->glfwWindow, GLFW_ICONIFIED)) {
                p->flags &= ~TKWL_NEEDS_DISPLAY;
            }
        }
        return 0;
    }
    for (glfwTkInfo *infoPtr=glfwTkInfoList; infoPtr; infoPtr=infoPtr->nextPtr) {
        if (!(infoPtr->flags & TKWL_NEEDS_DISPLAY)) continue;
        if (!infoPtr->winPtr || !infoPtr->winPtr->privatePtr || !infoPtr->winPtr->privatePtr->fb) { infoPtr->flags &= ~TKWL_NEEDS_DISPLAY; continue; }
        GLFWwindow *glfwWindow=infoPtr->glfwWindow;
        if (!glfwWindow || glfwWindowShouldClose(glfwWindow)) { infoPtr->flags &= ~TKWL_NEEDS_DISPLAY; continue; }
        if (!glfwGetWindowAttrib(glfwWindow, GLFW_VISIBLE) || glfwGetWindowAttrib(glfwWindow, GLFW_ICONIFIED)) {
            if (glfwWindow==mainGlfwWindow) infoPtr->flags &= ~TKWL_NEEDS_DISPLAY;
            continue;
        }
        if (infoPtr->winPtr && IsUnmappedEmptyRoot(infoPtr->winPtr)) {
            infoPtr->flags &= ~TKWL_NEEDS_DISPLAY;
            continue;
        }
        /* If the swap was throttled, leave NEEDS_DISPLAY set and retry. */
        if (renderFBO(glfwWindow, 0)) {
            infoPtr->flags &= ~TKWL_NEEDS_DISPLAY;
            lastDisplay=nowDisp;
        } else {
            retry=1;
        }
    }
    return retry;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandErrorCallback --
 *
 *	GLFW error callback that prints errors to stderr.
 *	Silences errors during shutdown.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Prints error messages to stderr.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandErrorCallback(int error, const char *desc)
{
    /* Don't print errors during shutdown. */
    if (shutdownInProgress) return;

    DEBUG_LOG("GLFW Error %d: %s", error, desc);
}


/*
 *----------------------------------------------------------------------
 *
 * TkWaylandPortalRead --
 *
 *      Read one setting from the XDG desktop portal Settings
 *      interface over a transient session-bus connection.  On
 *      success the reply message is returned positioned inside the
 *      inner variant, ready for sd_bus_message_read() of the value;
 *      the caller unrefs reply and bus.  Returns 1 on success.
 *
 * Results:
 *      1 if the setting was read, 0 otherwise (no portal, no such
 *      setting, no session bus).  Failure is never fatal: callers
 *      simply keep the default appearance.
 *
 * Side effects:
 *      Opens and (via the caller) closes a D-Bus connection.
 *
 *----------------------------------------------------------------------
 */

static int
TkWaylandPortalRead(const char *namespace, const char *key,
        sd_bus **busPtr, sd_bus_message **replyPtr)
{
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus *bus = NULL;
    sd_bus_message *reply = NULL;
    int r;

    *busPtr = NULL;
    *replyPtr = NULL;
    if (sd_bus_open_user(&bus) < 0) {
        DEBUG_LOG("sd_bus_open_user failed");
        return 0;
    }
    r = sd_bus_call_method(bus, "org.freedesktop.portal.Desktop",
            "/org/freedesktop/portal/desktop",
            "org.freedesktop.portal.Settings", "Read", &error, &reply,
            "ss", namespace, key);
    if (r < 0) {
        DEBUG_LOG("portal Read %s/%s failed: %s", namespace, key,
                error.message ? error.message : "(no message)");
    }
    sd_bus_error_free(&error);
    if (r < 0) {
        sd_bus_unref(bus);
        return 0;
    }
    /* Reply is a variant containing a variant containing the value. */
    if (sd_bus_message_enter_container(reply, 'v', NULL) < 0
            || sd_bus_message_enter_container(reply, 'v', NULL) < 0) {
        DEBUG_LOG("portal Read %s/%s: unexpected reply signature %s",
                namespace, key, sd_bus_message_get_signature(reply, 1));
        sd_bus_message_unref(reply);
        sd_bus_unref(bus);
        return 0;
    }
    *busPtr = bus;
    *replyPtr = reply;
    return 1;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandPropagateColorScheme --
 *
 *      Bridge the desktop color scheme to the libdecor GTK plugin.
 *      That plugin is a GTK 3 client, and GTK 3 never learned about
 *      the portal color scheme, so on a dark desktop its titlebar
 *      stays light (the same reason Geany stays light).  If the
 *      portal reports prefer-dark and the user has not chosen a GTK
 *      theme themselves, set GTK_THEME to the dark variant of the
 *      configured GTK theme before glfwInit() loads libdecor.
 *
 *      This is evaluated once, at startup: changing the desktop
 *      color scheme afterwards takes effect on the next start of
 *      the application, as with other GTK 3 applications.  The
 *      plugin cannot be rethemed under live windows.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      May set GTK_THEME in the process environment.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandPropagateColorScheme(void)
{
    sd_bus *bus = NULL;
    sd_bus_message *reply = NULL;
    uint32_t scheme = 0;
    char theme[256];

    DEBUG_LOG("entered, GTK_THEME=%s", getenv("GTK_THEME") ? getenv("GTK_THEME") : "(unset)");
    if (getenv("GTK_THEME") != NULL) {
        return;                 /* The user knows best. */
    }
    if (!TkWaylandPortalRead("org.freedesktop.appearance",
            "color-scheme", &bus, &reply)) {
        return;
    }
    if (sd_bus_message_read(reply, "u", &scheme) < 0) {
        scheme = 0;
    }
    sd_bus_message_unref(reply);
    sd_bus_unref(bus);
    bus = NULL;
    reply = NULL;
    DEBUG_LOG("portal color-scheme = %u", scheme);
    if (scheme != 1) {
        return;                 /* 1 is prefer-dark; 0/2 need nothing. */
    }

    /*
     * Dark variant of the configured GTK theme, Adwaita if none is
     * configured.  A theme name already carrying a variant ("X:dark")
     * or already a dark theme ("X-dark") is left alone by not
     * setting GTK_THEME at all.
     */
    strcpy(theme, "Adwaita");
    if (TkWaylandPortalRead("org.gnome.desktop.interface", "gtk-theme",
            &bus, &reply)) {
        const char *name = NULL;

        if (sd_bus_message_read(reply, "s", &name) >= 0
                && name != NULL && *name != '\0'
                && strlen(name) < sizeof(theme) - 6) {
            strcpy(theme, name);
        }
        sd_bus_message_unref(reply);
        sd_bus_unref(bus);
    }
    if (strchr(theme, ':') != NULL
            || (strlen(theme) > 5
                && strcmp(theme + strlen(theme) - 5, "-dark") == 0)) {
        return;
    }
    strcat(theme, ":dark");
    DEBUG_LOG("setting GTK_THEME=%s", theme);
    setenv("GTK_THEME", theme, 0);
    DEBUG_LOG("TkWaylandPropagateColorScheme: GTK_THEME=%s", theme);
}


/*
 * Run the color-scheme bridge at load time, before main().  Setting
 * GTK_THEME in TkWaylandInitialize is too late: accessibility/ATK
 * initialization has by then loaded GTK and frozen its settings, so
 * the libdecor plugin sees the light theme regardless.  The call in
 * TkWaylandInitialize remains as a no-op fallback (it sees GTK_THEME
 * already set and returns).
 */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void
TkWaylandColorSchemeConstructor(void)
{
    TkWaylandPropagateColorScheme();
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandInitialize --
 *
 *  Initializes the GLFW library, and the Wayland protocols.
 *  Creates a GFLWWindow to be used for the root window and its
 *  NanoVG context.
 *
 *  Takes the interpreter so it can derive a default Wayland app_id
 *  from argv0 (see TkWaylandSetAppId) before that root window is
 *  created - the only point at which the root window's app_id can be
 *  set, since stock GLFW cannot change a toplevel's app_id after
 *  creation. interp may be NULL (falls back to app_id "tk").
 *
 * Results:
 *	TCL_OK on success, TCL_ERROR on failure.
 *
 * Side effects:
 *	Initializes GLFW, creates a GFLWwindow for the root,
 *	and its NanoVG context.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int
TkWaylandInitialize(Tcl_Interp *interp)
{
    if (GlfwIsInitialized) return TCL_OK;

    glfwSetErrorCallback(TkWaylandErrorCallback);

    /* Before glfwInit(): libdecor and its GTK plugin load there. */
    TkWaylandPropagateColorScheme();

    if (!glfwInit()) {
        DEBUG_LOG("TkWaylandInitialize: glfwInit() failed");
        return TCL_ERROR;
    }

    /*
     * Do not force EGL here.
     * GLFW on Wayland will choose EGL automatically.
     */
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WAYLAND);
    glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_ES_API);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);

    /*
     * The desktop identity (Wayland app_id) of the root window.
     * By design, every wish invocation without "-name" ("wish",
     * "wish9.2", "wish foo.tcl") gets "tk", the basename of the
     * installed tk.desktop, so its taskbar grouping and .desktop
     * file matching (and therefore its Icon=) follow tk.desktop.
     * The application name itself (as returned by [tk appname])
     * is unchanged. See TkWaylandSyncAppId.  A later explicit
     * [tk appname newName] is still honored for subsequently
     * created toplevels.
     *
     * Stock GLFW cannot change a toplevel's app_id after creation, so
     * this is the only point at which the root window's app_id can be set.
     */
    TkWaylandSetAppId("tk");
    TkWaylandSyncAppId(interp);

	/* Display first, global assigned, then clipboard, then any window. */
	waylandDisplay = glfwGetWaylandDisplay();
	if (!waylandDisplay) {
		DEBUG_LOG("TkWaylandInitialize: glfwGetWaylandDisplay() failed");
		glfwTerminate();
		return TCL_ERROR;
	}

	if (!TkWaylandClipboardEarlyInit()) {
		DEBUG_LOG("TkWaylandInitialize: clipboard early-init not ready");
		/* non-fatal: lazy path retries on first clipboard op */
	}

    /*
     * Create the bootstrap window invisible.  Showing it here (even
     * briefly) produces a visible flash of an empty / garbage frame on
     * many Wayland compositors before Tk has drawn anything.  A hidden
     * window is still sufficient to obtain a valid GLES context.
     */
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_TRUE);
    glfwWindowHint(GLFW_AUTO_ICONIFY, GLFW_FALSE);
    glfwWindowHint(GLFW_SCALE_FRAMEBUFFER, GLFW_TRUE);
    if (waylandAppId) {
        glfwWindowHintString(GLFW_WAYLAND_APP_ID, waylandAppId);
    }

    mainGlfwWindow = glfwCreateWindow(200, 200, "Tk", NULL, NULL);
    if (!mainGlfwWindow) {
        DEBUG_LOG("TkWaylandInitialize: failed to create root window");
        glfwTerminate();
        return TCL_ERROR;
    }

    /*
     *  Make context current BEFORE any GL/EGL assumptions.
     */
    glfwMakeContextCurrent(mainGlfwWindow);
    glfwPollEvents();

    /*
     * Load fonts BEFORE bootstrap - createGlfwTkInfo dereferences sans_data
     */
    sans_data = readFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                         &sans_size);
    if (!sans_data) {
        sans_data = readFont("/usr/share/fonts/TTF/DejaVuSans.ttf", &sans_size);
    }
    if (!sans_data) {
        sans_data = readFont("/usr/share/fonts/dejavu/DejaVuSans.ttf", &sans_size);
    }
    bold_data = readFont("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                         &bold_size);
    if (!bold_data) {
        bold_data = readFont("/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", &bold_size);
    }
    mono_data = readFont("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                         &mono_size);
    if (!mono_data) {
        mono_data = readFont("/usr/share/fonts/TTF/DejaVuSansMono.ttf", &mono_size);
    }

    /*
     * Attach a real glfwTkInfo (and therefore a working NVG context) to
     * the bootstrap window right away. winPtr is filled in once
     * the real Tk root window exists; TkWaylandCreateWindow() updates
     * it in place rather than creating a second NVG context.
     */
    {
        glfwTkInfo *bootstrapInfo = createGlfwTkInfo(mainGlfwWindow, NULL);
        if (!bootstrapInfo) {
            DEBUG_LOG("TkWaylandInitialize: createGlfwTkInfo() failed for bootstrap window");
            glfwTerminate();
            return TCL_ERROR;
        }
        glfwSetWindowUserPointer(mainGlfwWindow, bootstrapInfo);
    }

    /*
     * Now GL is guaranteed valid.
     */
    DEBUG_LOG("GL_VENDOR   = %s", glGetString(GL_VENDOR));
    DEBUG_LOG("GL_RENDERER = %s", glGetString(GL_RENDERER));
    DEBUG_LOG("GL_VERSION  = %s", glGetString(GL_VERSION));

    /*
     * Clear the default framebuffer so the first swap (when the window
     * is eventually mapped) presents a known blank colour rather than
     * uninitialised GPU memory.
     */
    glClearColor(0.831f, 0.815f, 0.784f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFlush();

    /*
     * Popup system only needs:
     * - wl_display (from GLFW)
     * - current GL context (implicit via GLFW)
     */
    TkWaylandPopupSetMainWindow(mainGlfwWindow);

    glfwSwapInterval(0);

    GlfwIsInitialized = 1;
    shutdownInProgress = 0;

    Tcl_CreateExitHandler(TkWaylandShutdown, NULL);
    return TCL_OK;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandShutdown --
 *
 *	Orderly cleanup of GLFW resources on app shutdown.
 *	Now safely handles both exit command and root window closure.
 *
 * Results:
 *	GLFW is closed.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandShutdown(TCL_UNUSED(void *))
{
    if (shutdownInProgress) return;
    shutdownInProgress = 1;

    if (!GlfwIsInitialized) {
        shutdownInProgress = 0;
        return;
    }

    /*
     * Remove the IBus file handler first so the event loop stops
     * delivering stale signals after windows begin to be destroyed.
     */
    extern sd_bus *ibus_bus;
    TkWaylandIbusFdClose();
    if (ibus_bus) {
        sd_bus_unref(ibus_bus);
        ibus_bus = NULL;
    }

    /*
     * Destroy all NanoVG contexts BEFORE freeing font data.
     * nvgCreateFontMem does not copy the buffer, it keeps the pointer,
     * so freeing sans_data/bold_data/mono_data while vg is alive is
     * use-after-free.
     */
    {
        glfwTkInfo *infoPtr = glfwTkInfoList;
        while (infoPtr) {
            glfwTkInfo *next = infoPtr->nextPtr;
            if (infoPtr->glfwWindow) {
                glfwMakeContextCurrent(infoPtr->glfwWindow);
                glfwSetWindowUserPointer(infoPtr->glfwWindow, NULL);
                TkWaylandClearCallbacks(infoPtr->glfwWindow);
                if (infoPtr->vg) {
                    TkWaylandFontContextDestroyed(infoPtr->vg);
                    TkWaylandForgetPendingImages(infoPtr->vg);
                    nvgDeleteGLES3(infoPtr->vg);
                }
            }
            Tcl_Free(infoPtr);
            infoPtr = next;
        }
        glfwTkInfoList = NULL;
    }

    if (mainGlfwWindow) {
        glfwMakeContextCurrent(NULL);
        glfwSetErrorCallback(NULL);
        mainGlfwWindow = NULL;
    } else {
        glfwMakeContextCurrent(NULL);
        glfwSetErrorCallback(NULL);
    }

    /*
     * The clipboard owns Wayland proxies on GLFW's wl_display; they must
     * be destroyed before glfwTerminate() closes the display.
     */
    TkWaylandClipboardCleanup();

    if (GlfwIsInitialized) {
        glfwTerminate();
        GlfwIsInitialized = 0;
    }
    freeFonts();
    TkWaylandKeyCleanup();
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandCreateWindow --
 *
 *	Create a new GLFW window sharing the global GL context.
 *	Waits for the compositor's first configure event before returning
 *	so that BeginDraw always has valid dimensions.
 *
 * Results:
 *	Returns the GLFWwindow pointer on success, NULL on failure.
 *
 * Side effects:
 *	Creates a new GLFW window and its associated GlfwTkInfo.
 *
 *----------------------------------------------------------------------
 */


MODULE_SCOPE GLFWwindow *
TkWaylandCreateWindow(
    TkWindow   *winPtr,
    int         width,
    int         height,
    const char *title,
    Drawable   *drawableOut)
{
    DEBUG_LOG("TkWaylandCreateWindow");
    if (winPtr == NULL) {
        Tcl_Panic("TkWaylandCreateWindow called with null winPtr");
    }

    /* Don't create windows during shutdown. */
    if (shutdownInProgress) {
        return NULL;
    }
    if (!GlfwIsInitialized) {
        if (TkWaylandInitialize(winPtr->mainPtr->interp) != TCL_OK) {
            return NULL;
        }
    }

    if (width  <= 1) width  = 200;
    if (height <= 1) height = 200;

    GLFWwindow *glfwWindow = NULL;

    glfwTkInfo *mainInfoTmp = NULL;
    if (mainGlfwWindow) {
        mainInfoTmp = glfwGetWindowUserPointer(mainGlfwWindow);
    }
    /*
     * Compare with mainPtr->winPtr, not Tk_MainWindow(): that sets an
     * error result when the application is not (or no longer) registered,
     * which would replace the error of a failed main window creation.
     */
    if (winPtr == winPtr->mainPtr->winPtr
        && mainGlfwWindow != NULL
        && mainInfoTmp && mainInfoTmp->winPtr
        && mainInfoTmp->winPtr->mainPtr == winPtr->mainPtr) {
        /*
         * Root window: ensure we have a GL ES context and that it is current.
         * If this is the first time, create mainGlfwWindow here.
         * Only reuse mainGlfwWindow when it belongs to the same TkMainInfo
         * (same interp). Child interps that load Tk get their own GLFWwindow.
         */
        if (mainGlfwWindow == NULL) {
            glfwWindowHint(GLFW_CLIENT_API,            GLFW_OPENGL_ES_API);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
            glfwWindowHint(GLFW_VISIBLE,               GLFW_FALSE);
            glfwWindowHint(GLFW_RESIZABLE,             GLFW_TRUE);
            glfwWindowHint(GLFW_FOCUS_ON_SHOW,         GLFW_TRUE);
            glfwWindowHint(GLFW_AUTO_ICONIFY,          GLFW_FALSE);
            glfwWindowHint(GLFW_SCALE_FRAMEBUFFER,     GLFW_TRUE);
            TkWaylandSyncAppId(winPtr->mainPtr->interp);
            if (waylandAppId) {
                glfwWindowHintString(GLFW_WAYLAND_APP_ID, waylandAppId);
            }
            mainGlfwWindow = glfwCreateWindow(width, height,
                                              title ? title : "",
                                              NULL, NULL);
            if (!mainGlfwWindow) {
                return NULL;
            }
        }

        glfwWindow = mainGlfwWindow;


	   /* Make sure the root window's context is current and configured.
	    * Keep the window hidden; TkWmMapWindow is responsible for the
	    * first show so the user never sees an unpainted frame. */

	glfwMakeContextCurrent(glfwWindow);
        glfwSwapInterval(0);
        glfwSetWindowTitle(glfwWindow, title ? title : "");
        glfwHideWindow(glfwWindow);
    } else {
        /*
         * A toplevel other than the root.
         * Share the GL context with the main window for efficient rendering.
         * Create hidden; visibility is controlled by TkWmMapWindow.
         */
        glfwWindowHint(GLFW_CLIENT_API,            GLFW_OPENGL_ES_API);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
        glfwWindowHint(GLFW_VISIBLE,               GLFW_FALSE);
        glfwWindowHint(GLFW_RESIZABLE,             GLFW_TRUE);
        glfwWindowHint(GLFW_FOCUS_ON_SHOW,         GLFW_TRUE);
        glfwWindowHint(GLFW_AUTO_ICONIFY,          GLFW_FALSE);
        glfwWindowHint(GLFW_SCALE_FRAMEBUFFER,     GLFW_TRUE);
        TkWaylandSyncAppId(winPtr->mainPtr->interp);
        if (waylandAppId) {
            glfwWindowHintString(GLFW_WAYLAND_APP_ID, waylandAppId);
        }

        glfwWindow = glfwCreateWindow(width, height,
                                      title ? title : "",
                                      NULL, mainGlfwWindow);
        if (!glfwWindow) {
            return NULL;
        }

        glfwMakeContextCurrent(glfwWindow);
        glfwSwapInterval(0);
    }

    glfwTkInfo *infoPtr = glfwGetWindowUserPointer(glfwWindow);
    if (infoPtr) {
        /*
         * glfwWindow is the bootstrap mainGlfwWindow, which already has
         * a glfwTkInfo (and NVG context) attached from
         * TkWaylandInitialize(). Just fill in winPtr now that the real
         * root TkWindow exists.
         */
        infoPtr->winPtr = winPtr;
    } else {
        infoPtr = createGlfwTkInfo(glfwWindow, winPtr);
        glfwSetWindowUserPointer(glfwWindow, infoPtr);
    }
    DEBUG_LOG("nvgContext for %s is at %p",
            Tk_PathName(winPtr), infoPtr);

    TkWaylandSetupCallbacks(glfwWindow);

    winPtr->privatePtr->glfwWindow = glfwWindow;
    winPtr->changes.width  = width;
    winPtr->changes.height = height;

    /* Set the initial pixel ratio for this window. */
    int fbWidth, fbHeight;
    float scale;
    glfwGetWindowContentScale(glfwWindow, &scale, NULL);
    DEBUG_LOG("Initial pixel ratio for %s is %f",
            Tk_PathName(winPtr), scale);

    /* Create a framebuffer for the backing store of the window. */
    glfwMakeContextCurrent(glfwWindow);
    glfwGetFramebufferSize(glfwWindow, &fbWidth, &fbHeight);
    winPtr->privatePtr->fb = nvgluCreateFramebuffer(infoPtr->vg,
                                                     fbWidth, fbHeight, 0);
    if (winPtr->privatePtr->fb == NULL) {
        DEBUG_LOG("Could not create NanoVG framebuffer");
        /* Clean up and fail - don't leave window with NULL fb to crash later */
        TkWaylandClearCallbacks(glfwWindow);
        glfwSetWindowUserPointer(glfwWindow, NULL);
        /* destroyGlfwTkInfo will free vg */
        destroyGlfwTkInfo(glfwWindow);
        if (glfwWindow != mainGlfwWindow) {
            glfwDestroyWindow(glfwWindow);
        }
        return NULL;
    }

    DEBUG_LOG("Window %s has glfwWindow %p and framebuffer %p",
            Tk_PathName(winPtr), glfwWindow, winPtr->privatePtr->fb);

    nvgluBindFramebuffer(winPtr->privatePtr->fb);

    /* Check FBO completeness for now. */
    int status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        DEBUG_LOG("FBO is incomplete (status=0x%x)", status);
    } else {
        DEBUG_LOG("Window %s has a complete framebuffer @ %p",
                Tk_PathName(winPtr), winPtr->privatePtr->fb);

        /*
         * nvgluCreateFramebuffer does not clear the color attachment it
         * allocates -- it starts out as whatever the GPU driver happened
         * to hand back, which shows up as visible static/noise in any
         * region no widget's own draw call has painted yet (e.g. toplevel
         * area outside of packed widgets). Clear it once here so newly
         * created windows start from a known, blank state instead of
         * garbage.
         */
        glClearColor(0.831f, 0.815f, 0.784f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    /*
     * Also clear the default framebuffer and present it while the window
     * is still hidden.  When TkWmMapWindow later calls glfwShowWindow the
     * compositor already has a clean buffer, so an empty root window no
     * longer flashes garbage / black on startup.
     */
    nvgluBindFramebuffer(NULL);
    glViewport(0, 0, fbWidth, fbHeight);
    glClearColor(0.831f, 0.815f, 0.784f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glfwSwapBuffers(glfwWindow);

    if (drawableOut) {
        *drawableOut = TkWaylandDrawableForTkWindow(winPtr);
    }

    TkWaylandQueueExposeEvent(winPtr, 0, 0, width, height);

    return glfwWindow;
}

/*
 *----------------------------------------------------------------------
 *
 * GlfwNeedsFractionalScaleDrain --
 *
 *	GLFW 3.4 never destroys window->wl.fractionalScale in
 *	_glfwDestroyWindowWayland() (fixed upstream in commit 42dc1ffaee,
 *	first released in GLFW 3.5).  The wp_fractional_scale_v1 object
 *	then outlives the freed _GLFWwindow, and a queued preferred_scale
 *	event writes into freed memory.
 *
 * Results:
 *	Nonzero if the GLFW library in use is 3.4.x and needs the
 *	workaround in TkWaylandDestroyWindow.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
GlfwNeedsFractionalScaleDrain(void)
{
    static int cached = -1;

    if (cached < 0) {
        int major = 0, minor = 0, rev = 0;

        glfwGetVersion(&major, &minor, &rev);
        cached = (major == 3 && minor == 4);
    }
    return cached;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandDestroyWindow --
 *
 *	Destroy a GLFW window and clean up associated resources.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Removes the window from the mapping list and destroys the GLFW window.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandDestroyWindow(GLFWwindow *glfwWindow)
{
    DEBUG_LOG("TkWaylandDestroyWindow");
    if (!glfwWindow) {
	return;
    }
    if (shutdownInProgress) {
	return;
    }
    /* Cancel any open frame for this toplevel BEFORE its info/GL
     * objects go away; flushing it would draw into a dead window. */
    {
        glfwTkInfo *infoPtr = getGlfwTkInfo(glfwWindow);
        if (infoPtr != NULL && infoPtr->winPtr != NULL) {
            TkWaylandCancelOpenFrameForWindow(infoPtr->winPtr);
        }
    }
    /* Drop cursor-module references before the handle goes stale. */
    TkWaylandCursorForgetWindow(glfwWindow);
    destroyGlfwTkInfo(glfwWindow);

    /*
     * Workaround for GLFW 3.4 leaking the fractional scale object:
     * dispatch everything the compositor has already sent (notably
     * wp_fractional_scale_v1.preferred_scale) while the _GLFWwindow is
     * still valid, so no stale event can reach freed memory later.
     * Tk callbacks are cleared first so only GLFW's internal listeners
     * run and nothing re-enters Tk for a window being torn down.
     */
    if (waylandDisplay && GlfwNeedsFractionalScaleDrain()) {
        TkWaylandClearCallbacks(glfwWindow);
        wl_display_roundtrip(waylandDisplay);
    }
    glfwDestroyWindow(glfwWindow);

    /*
     * GLFW is not shut down when the last main window is destroyed: the
     * process can create a new main window later (e.g. in another
     * interpreter).  TkWaylandShutdown runs as an exit handler.
     */
}


/* Set NanoVG scissor to widget's visible rect in local coords:
 * widget rect intersect boundsRect intersect every ancestor.
 * Must be per-draw nvgScissor: NanoVG renderer overrides GL
 * scissor state per call, so external glScissor is ignored. */
static void
TkWaylandSetDrawScissor(NVGcontext *vg, TkWindow *winPtr)
{
    double t0 = TkWaylandPerfNow();
    float x0 = 0, y0 = 0;
    float x1 = Tk_Width(winPtr), y1 = Tk_Height(winPtr);
    if (winPtr->privatePtr) {
        clipRect br = winPtr->privatePtr->boundsRect;
        if (br.w > 0 && br.h > 0) {
            if (br.x > x0) x0 = br.x;
            if (br.y > y0) y0 = br.y;
            if (br.x + br.w < x1) x1 = br.x + br.w;
            if (br.y + br.h < y1) y1 = br.y + br.h;
        }
    }
    int ox = 0, oy = 0;
    TkWindow *w = winPtr;
    while (w != NULL && !Tk_IsTopLevel(w) && w->parentPtr != NULL) {
        ox += w->changes.x; oy += w->changes.y;
        w = w->parentPtr;
        if (-ox > x0) x0 = -ox;
        if (-oy > y0) y0 = -oy;
        if (Tk_Width(w) - ox < x1) x1 = Tk_Width(w) - ox;
        if (Tk_Height(w) - oy < y1) y1 = Tk_Height(w) - oy;
    }
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    nvgScissor(vg, x0, y0, x1 - x0, y1 - y0);
    tkwlPerfTimeScissor += TkWaylandPerfNow() - t0;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandBeginDraw --
 *
 *	Prepares the NanoVG context for drawing. Uses the provided
 *      dcPtr to store context-specific state.
 *
 * Results:
 *	TCL_OK if drawing can proceed, TCL_ERROR otherwise.
 *
 * Side effects:
 *      Changes nvg and gl state.
 *
 *----------------------------------------------------------------------
 */

static int
TkWaylandBeginDrawImpl(
		   Drawable drawable,
		   GC gc,
		   TkWaylandDrawingContext *dcPtr)
{
    if (TkWaylandDrawableIsPixmap(drawable)) {
	TkWaylandPixmap *pixmap = TkWaylandPixmapFromDrawable(drawable);
	if (!pixmap || !pixmap->glfwWindow || !pixmap->fb || pixmap->fb->fbo==0) return TCL_ERROR;
	if (!isGlfwWindowValid(pixmap->glfwWindow)) return TCL_ERROR;
	glfwTkInfo *infoPtr = getGlfwTkInfo(pixmap->glfwWindow);
	if (!infoPtr) return TCL_ERROR;
	DEBUG_LOG("BeginDraw: received pixmap %p", pixmap);
	/* Pixmaps use a different FBO: flush any open window frame. */
	TkWaylandPerfInit();
	tkwlPerfBeginPixmap++;
	TkWaylandFlushOpenFrameReason(TKWL_FLUSH_PIXMAP);

	dcPtr->vg = infoPtr->vg;
	dcPtr->drawable = drawable;
	dcPtr->glfwWindow = pixmap->glfwWindow;
	dcPtr->width = pixmap->width;
	dcPtr->height = pixmap->height;
	dcPtr->offsetX = dcPtr->offsetY = 0;
	dcPtr->nestedFrame = 0;
	dcPtr->isPixmap = 1;
	dcPtr->pixmapFbo = pixmap->fb ? pixmap->fb->fbo : 0;
	dcPtr->winPtr = NULL;

	/*
	 * Bind the pixmap's FBO so reads (XGetImage) and the flush in
	 * TkWaylandEndDraw both target the off-screen surface.
	 */
	TkWaylandMakeCurrent(pixmap->glfwWindow);
	nvgluBindFramebuffer(pixmap->fb);
	glViewport(0, 0, pixmap->width, pixmap->height);
	nvgResetTransform(dcPtr->vg);

	/*
	 * Use the real window content scale here, not a hardcoded 1.0.
	 * devicePxRatio determines the resolution at which a (font, size)
	 * pair gets baked into the shared glyph atlas the first time it's
	 * used, and fontstash does not re-bake at a different resolution
	 * later. If text is first drawn via a pixmap with scale 1.0 while
	 * real window draws use the display's actual content scale (e.g.
	 * 1.25/1.5/2.0 on HiDPI), that font's advances permanently disagree
	 * between the two, producing visible spacing drift wherever it's
	 * drawn to a window afterward.
	 */
	float pixmapScale;
	glfwGetWindowContentScale(pixmap->glfwWindow, &pixmapScale, NULL);
	infoPtr->flags |= TKWL_IS_DRAWING;
	tkwlPerfPixmapFrames++;
	nvgBeginFrame(dcPtr->vg, pixmap->width, pixmap->height, pixmapScale);
	TkWaylandApplyGC(dcPtr->vg, gc);
	return TCL_OK;
    }

    TkWaylandPerfInit();
    tkwlPerfBeginWindow++;
    if (openFrame.glfwWindow != NULL && openFrame.vg != NULL
            && openFrame.drawable == drawable
            && openFrame.clipWinPtr != NULL
            && !(openFrame.clipWinPtr->flags & TK_ALREADY_DEAD)
            && Tk_IsMapped(openFrame.clipWinPtr)
            && openFrame.clipWinPtr->changes.x == openFrame.childX
            && openFrame.clipWinPtr->changes.y == openFrame.childY) {
        double tf = TkWaylandPerfNow();
        dcPtr->vg = openFrame.vg;
        dcPtr->drawable = drawable;
        dcPtr->glfwWindow = openFrame.glfwWindow;
        dcPtr->winPtr = openFrame.clipWinPtr;
        TkWaylandMakeCurrent(openFrame.glfwWindow);
        nvgResetTransform(dcPtr->vg);
        nvgSave(dcPtr->vg);
        nvgShapeAntiAlias(dcPtr->vg, TkWaylandShapeAA());
        { double t0=TkWaylandPerfNow();
          TkWaylandApplyGC(dcPtr->vg, gc);
          tkwlPerfTimeApplyGC += TkWaylandPerfNow()-t0; }
        nvgTranslate(dcPtr->vg, openFrame.offsetX, openFrame.offsetY);
        TkWaylandSetDrawScissor(dcPtr->vg, openFrame.clipWinPtr);
        openFrame.draws++;
        tkwlPerfBeginFolded++;
        tkwlPerfTimeBeginFast += TkWaylandPerfNow() - tf;
        return TCL_OK;
    }
    TkWindow *childPtr = TkWaylandTkWindowFromDrawable(drawable);
    TkWindow *winPtr = childPtr;
    float x = 0, y = 0;
    while (winPtr != NULL && !Tk_IsTopLevel(winPtr)) {
	/*
	 * Nothing is drawn in a window which is not viewable (it or one of
	 * its ancestors is unmapped), as on X11.  For example, a text widget
	 * leaves its embedded windows mapped when it is unmapped itself.
	 */
	if (!Tk_IsMapped(winPtr)) {
	    return TCL_ERROR;
	}
        x += winPtr->changes.x;
	y += winPtr->changes.y;
	winPtr = winPtr->parentPtr;
    }
    if (winPtr == NULL) {
        return TCL_ERROR;
    }
    /* The toplevel is below its menubar in the GLFW window. */
    y += TkWaylandMenubarOffset(winPtr);

    /*
     * Now winPtr is the containing toplevel and the offsets of
     * the child are given by x and y.
     */
    if (!winPtr->privatePtr || !winPtr->privatePtr->glfwWindow) return TCL_ERROR;
    if (winPtr->flags & TK_ALREADY_DEAD) return TCL_ERROR;
    GLFWwindow *glfwWindow = winPtr->privatePtr->glfwWindow;
    if (!isGlfwWindowValid(glfwWindow)) return TCL_ERROR;
    if (Tk_Width(winPtr)<=0||Tk_Height(winPtr)<=0) return TCL_ERROR;
    if (IsUnmappedEmptyRoot(winPtr)) return TCL_ERROR;
    glfwTkInfo *infoPtr = getGlfwTkInfo(glfwWindow);
    if (!infoPtr) return TCL_ERROR;
    if ((infoPtr->flags & TKWL_NEVER_FOCUSED)
	    && !(infoPtr->flags & TKWL_EARLY_EXPOSE_QUEUED)) {
	/*
	 * It may be too early to be drawing in this window.  It may not have
	 * a GL context yet.  Schedule a redraw.  Keep the single-shot guard
	 * but make it clearable by TkWmMapWindow (see ReExposeIdle) so that
	 * a toplevel that maps children after the first expose can still
	 * request a second early expose.
	 */
	infoPtr->flags |= TKWL_EARLY_EXPOSE_QUEUED;
	TkWaylandQueueExposeEvent(winPtr, 0, 0, Tk_Width(winPtr),
				  Tk_Height(winPtr));
        /* Also expose mapped children - fixes initial empty frame */
        for (TkWindow *c = winPtr->childList; c != NULL; c = c->nextPtr) {
            if (c->flags & TK_MAPPED) {
                TkWaylandQueueExposeEvent(c, 0, 0, Tk_Width(c), Tk_Height(c));
            }
        }
    }

    /* Set up the nanoVG drawing context for this nvgFrame. */
    dcPtr->vg = infoPtr->vg;
    dcPtr->drawable = drawable;
    dcPtr->glfwWindow = glfwWindow;

    /*
     * Make this toplevel's context current before any drawing call.
     * Most NanoVG calls only queue, but nvgCreateImageRGBA (photo and
     * bitmap images, stipple masks) uploads a texture immediately, in
     * the current context. Without this, an image drawn after another
     * toplevel (e.g. a tooltip) presented is created in that window's
     * context and samples black when the frame flushes here.
     */
    TkWaylandMakeCurrent(glfwWindow);

    nvgResetTransform(dcPtr->vg);

    /*
     * Start a NanoVG frame for drawing on the backing store.
     * The width and height here should be the window dimensions,
     * not the framebuffer dimensions.
     */
    float scale;
    glfwGetWindowContentScale(glfwWindow, &scale, NULL);

    /* Check if the clipRect for the child is correct. */
    if (! Tk_IsTopLevel(childPtr)) {
	clipRect clip = childPtr->privatePtr->containerRect;
	if (x * scale != clip.x || y * scale != clip.y) {
	    /*
	     * The child was moved after its container was drawn,
	     * so its clipping rectangle is now in the wrong place.
	     * It is not clear to me why this happens, and I wish
	     * there were an alternative to this crude workaround.
	     */
	    if (TkWaylandGetContainer(childPtr) != NULL) {
		DEBUG_LOG("==============> Bad ClipRects for child %s contained in %s: ",
		       Tk_PathName(childPtr),
		       Tk_PathName(TkWaylandGetContainer(childPtr)));
		DEBUG_LOG("clip xy = %.0f, %0.f: win xy = %.0f, %.0f",
		       clip.x, clip.y, scale * x, scale * y);
#if 0
		TkWindow *container = TkWaylandGetContainer(childPtr);
		TkWaylandQueueExposeEvent(container, 0, 0, Tk_Width(container),
					  Tk_Height(container));
#endif
	    }
	}
    }

    /*
     * Batched frame: fold into the open frame if it is for this
     * exact widget (same toplevel, clip window, scale, size).
     * Anything else flushes first: the depth-buffer mask is
     * per-widget and must never be shared across widgets.
     */
    if (openFrame.glfwWindow != NULL && openFrame.vg != NULL
            && (infoPtr->flags & TKWL_IS_DRAWING)) {
        if (openFrame.glfwWindow == glfwWindow
                && openFrame.toplevelPtr == winPtr
                && openFrame.clipWinPtr == childPtr
                && openFrame.clipPrivatePtr == (void *) childPtr->privatePtr
                && openFrame.scale == scale
                && openFrame.width == Tk_Width(winPtr)
                && openFrame.height == Tk_Height(winPtr)
                        + TkWaylandMenubarOffset(winPtr)) {
            dcPtr->vg = infoPtr->vg;
            dcPtr->drawable = drawable;
            dcPtr->glfwWindow = glfwWindow;
            dcPtr->winPtr = childPtr;
            nvgSave(dcPtr->vg);
        nvgShapeAntiAlias(dcPtr->vg, TkWaylandShapeAA());
            { double t0=TkWaylandPerfNow(); TkWaylandApplyGC(dcPtr->vg,gc);
              tkwlPerfTimeApplyGC+=TkWaylandPerfNow()-t0; }
            nvgTranslate(dcPtr->vg, x, y);
            TkWaylandSetDrawScissor(dcPtr->vg, childPtr);
            openFrame.draws++;
            tkwlPerfBeginFolded++;
            return TCL_OK;
        }
        TkWaylandFlushOpenFrameReason(TKWL_FLUSH_WIDGET);
    }
    infoPtr->flags |= TKWL_IS_DRAWING;
    nvgBeginFrame(dcPtr->vg, Tk_Width(winPtr),
            Tk_Height(winPtr) + TkWaylandMenubarOffset(winPtr), scale);
    TkWaylandApplyGC(dcPtr->vg, gc);
    nvgTranslate(dcPtr->vg, x, y);
    TkWaylandSetDrawScissor(dcPtr->vg, childPtr);
    /*
     * One nvgSave per BeginDraw, balanced by one nvgRestore per
     * EndDraw. nvgBeginFrame's own save is balanced in
     * TkWaylandFlushOpenFrame. Without this, EndDraw's restore
     * would pop BeginFrame's save and corrupt the next folded draw.
     */
    nvgSave(dcPtr->vg);
        nvgShapeAntiAlias(dcPtr->vg, TkWaylandShapeAA());
    /*
     * Same thread, different interpreter: the previous frame belongs
     * to another interp and must not absorb this draw.
     */
    if (openFrame.glfwWindow != NULL && openFrame.interp != NULL
            && winPtr->mainPtr != NULL
            && openFrame.interp != winPtr->mainPtr->interp) {
        TkWaylandFlushOpenFrameReason(TKWL_FLUSH_INTERP);
    }
    openFrame.glfwWindow = glfwWindow;
    openFrame.vg = dcPtr->vg;
    openFrame.toplevelPtr = winPtr;
    openFrame.clipWinPtr = childPtr;
    openFrame.clipPrivatePtr = (void *) childPtr->privatePtr;
    openFrame.interp = (winPtr->mainPtr != NULL)
            ? winPtr->mainPtr->interp : NULL;
    openFrame.scale = scale;
    openFrame.width = Tk_Width(winPtr);
    openFrame.height = Tk_Height(winPtr) + TkWaylandMenubarOffset(winPtr);
    openFrame.draws = 1;
    openFrame.drawable = drawable;
    openFrame.offsetX = x; openFrame.offsetY = y;
    openFrame.childX = childPtr->changes.x;
    openFrame.childY = childPtr->changes.y;
    dcPtr->winPtr = childPtr;
    return TCL_OK;
}

MODULE_SCOPE int
TkWaylandBeginDraw(
		   Drawable drawable,
		   GC gc,
		   TkWaylandDrawingContext *dcPtr)
{
    double t0=TkWaylandPerfNow();
    int r=TkWaylandBeginDrawImpl(drawable,gc,dcPtr);
    tkwlPerfTimeBegin+=TkWaylandPerfNow()-t0;
    return r;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandEndDraw --
 *
 *      End a drawing operation.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Pops NanoVG state.
 *      Unbinds pixmap FBO if drawing to pixmap, ending its frame and
 *      deleting that context's deferred NanoVG images.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandEndDraw(TkWaylandDrawingContext *dcPtr)
{
    if (!dcPtr || !dcPtr->vg) {
	DEBUG_LOG("No drawing context!");
	return;
    }
    /* Drawable is pixmap. */
    if (TkWaylandDrawableIsPixmap(dcPtr->drawable)) {
	TkWaylandPixmap *pixmap = TkWaylandPixmapFromDrawable(dcPtr->drawable);
	TkWaylandMakeCurrent(pixmap->glfwWindow);
	nvgluBindFramebuffer(pixmap->fb);
	glViewport(0, 0, pixmap->width, pixmap->height);
	nvgEndFrame(dcPtr->vg);
	DrainPendingImages(dcPtr->vg);
	{
	    glfwTkInfo *infoPtr = getGlfwTkInfo(pixmap->glfwWindow);
	    if (infoPtr != NULL) {
		infoPtr->flags &= ~TKWL_IS_DRAWING;
	    }
	}
	nvgluBindFramebuffer(NULL);
	nvgRestore(dcPtr->vg);
	return;
    }
    /* Drawable is window. */
    TkWindow *winPtr = TkWaylandTkWindowFromDrawable(dcPtr->drawable);
    TkWindow *toplevelPtr = winPtr;
    while (!Tk_IsTopLevel(toplevelPtr)) {
        toplevelPtr = toplevelPtr->parentPtr;
    }
    if (!toplevelPtr->privatePtr || !toplevelPtr->privatePtr->glfwWindow) return;
    if (toplevelPtr->flags & TK_ALREADY_DEAD) return;
    GLFWwindow *glfwWindow = toplevelPtr->privatePtr->glfwWindow;
    if (!isGlfwWindowValid(glfwWindow)) return;
    glfwTkInfo *infoPtr = getGlfwTkInfo(glfwWindow);
    if (!infoPtr) return;
    if (!(infoPtr->flags & TKWL_IS_DRAWING)) return;
    if (openFrame.glfwWindow != glfwWindow) {
        /* Frame was flushed mid-draw (e.g. by a present or a
         * clip change): balance this BeginDraw's nvgSave. */
        nvgRestore(dcPtr->vg);
        return;
    }
    if (IsUnmappedEmptyRoot(toplevelPtr)) {
        nvgCancelFrame(infoPtr->vg);
        DrainPendingImages(infoPtr->vg);
        infoPtr->flags &= ~TKWL_IS_DRAWING;
        openFrame.glfwWindow = NULL;
        openFrame.vg = NULL;
        return;
    }
    /*
     * Deferred flush: balance this BeginDraw's nvgSave, but do
     * NOT draw the clip mask or call nvgEndFrame here. Drawing
     * stays queued; the next BeginDraw for the same widget folds
     * into the same frame, and the mask is drawn exactly once
     * when the frame is flushed.
     */
    nvgRestore(dcPtr->vg);
    /* Safety valve: bound one frame's queued vertex buffer. */
    if (openFrame.draws >= 2048) {
        TkWaylandFlushOpenFrameReason(TKWL_FLUSH_CAP512);
    }
    if (!(infoPtr->flags & TKWL_DONT_SWAP)) {
        infoPtr->flags |= TKWL_NEEDS_DISPLAY;
    } else {
        DEBUG_LOG("dontSwap was set - waiting");
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetNVGContext --
 *
 *	Return the NanoVG context for a drawable.
 *
 * Results:
 *	The NVGcontext pointer, or NULL if shutting down.
 *
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE NVGcontext*
TkWaylandGetNVGContext(
    Drawable drawable)
{
    if (TkWaylandDrawableIsPixmap(drawable)) {
	DEBUG_LOG("Contexts not available for pixmaps yet.");
	return NULL;
    }
    GLFWwindow *glfwWindow = TkWaylandGetGLFWwindowFromDrawable(drawable);
    glfwTkInfo *infoPtr = glfwGetWindowUserPointer(glfwWindow);
    if (!infoPtr || shutdownInProgress) {
	DEBUG_LOG("TkWaylandGetNVContext: No UserPointer");
	return NULL;
    }
    return infoPtr->vg;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandFlushConfigures --
 *
 *	Make a roundtrip to the compositor before the client resizes a
 *	window.  The compositor answers a commit of a new window size with a
 *	configure event carrying that size, and GLFW resizes the window to
 *	the size of each configure event.  If such an answer to an earlier
 *	commit arrived after a new resize, it would undo the resize.  The
 *	roundtrip dispatches these answers before the resize.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Dispatches pending Wayland events.
 *
 *----------------------------------------------------------------------
 */

void
TkWaylandFlushConfigures(void)
{
    if (waylandDisplay != NULL && !shutdownInProgress) {
	wl_display_roundtrip(waylandDisplay);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWaitForWindowSize --
 *
 *	Wait until the compositor has configured a window to the given size.
 *	glfwSetWindowSize is asynchronous: GLFW only reports the new size,
 *	and the FramebufferSizeCallback only runs, when the configure event
 *	answering the commit arrives.  X11 Tk programs, and the Tk tests,
 *	assume that a resize is done when "update" returns.
 *
 *	The wait is bounded, because the compositor may legitimately choose
 *	another size (tiling, minimum size of the decorations).
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Dispatches pending Wayland events, which can call the GLFW callbacks
 *	of any window.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandWaitForWindowSize(
    GLFWwindow *glfwWindow,
    int width,
    int height)
{
    int i, w, h;

    if (glfwWindow == NULL || waylandDisplay == NULL || shutdownInProgress) {
	return;
    }
    for (i = 0; i < 20; i++) {
	glfwGetWindowSize(glfwWindow, &w, &h);
	if (w == width && h == height) {
	    return;
	}
	wl_display_roundtrip(waylandDisplay);
	glfwGetWindowSize(glfwWindow, &w, &h);
	if (w == width && h == height) {
	    return;
	}
	Tcl_Sleep(5);
    }
    DEBUG_LOG("TkWaylandWaitForWindowSize: gave up waiting for %dx%d, got %dx%d",
	    width, height, w, h);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandWaitForWindowVisible --
 *
 *	Wait until GLFW reports a window as visible, which happens when the
 *	compositor has configured it for the first time.  The wait is
 *	bounded.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Dispatches pending Wayland events.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandWaitForWindowVisible(
    GLFWwindow *glfwWindow)
{
    int i;

    if (glfwWindow == NULL || waylandDisplay == NULL || shutdownInProgress) {
	return;
    }
    for (i = 0; i < 20; i++) {
	if (glfwGetWindowAttrib(glfwWindow, GLFW_VISIBLE)) {
	    return;
	}
	wl_display_roundtrip(waylandDisplay);
	if (glfwGetWindowAttrib(glfwWindow, GLFW_VISIBLE)) {
	    return;
	}
	Tcl_Sleep(5);
    }
    DEBUG_LOG("TkWaylandWaitForWindowVisible: gave up waiting");
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetNVGContextForMeasure --
 *
 *	Return the NanoVG context with the shared GL context current,
 *	suitable for font measurement outside a draw frame.
 *
 * Results:
 *	Returns the NanoVG context or NULL on failure.
 *
 * Side effects:
 *	Makes the GL context for the root window current.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE NVGcontext *
TkWaylandGetNVGContextForMeasure(void)
{
    if (!GlfwIsInitialized || shutdownInProgress || !mainGlfwWindow) {
        return NULL;
	}

    glfwTkInfo *glfwInfoPtr = glfwGetWindowUserPointer(mainGlfwWindow);
    if (!glfwInfoPtr) {
        return NULL;
    }

    /*
     * Read the NVGcontext straight off glfwTkInfo instead of round-tripping
     * through winPtr -> Drawable -> TkWaylandGetNVGContext(), which just
     * re-derives this same field.
     */
    NVGcontext *vg = glfwInfoPtr->vg;
    if (!vg) {
        return NULL;
    }

    glfwMakeContextCurrent(mainGlfwWindow);

    /*
     * Text metrics (nvgTextBounds / nvgTextGlyphPositions) depend on the
     * devicePxRatio a (font, size) pair was FIRST baked into the shared
     * atlas at -- fontstash does not re-bake at a different resolution
     * later. TkWaylandBeginDraw() always starts its real frame with the
     * target window's actual content scale; without this, a font measured
     * here before it's ever been drawn for real gets baked with no scale
     * set (effectively 1.0) and its advances permanently disagree with
     * what later gets drawn on a HiDPI display. Bracket measurement in a
     * matching-scale frame so whichever path -- measuring or drawing --
     * touches a given (font, size) first bakes it identically.
     *
     * Skip this if a real frame is already active on this window (e.g.
     * measurement invoked reentrantly from inside a draw callback):
     * nvgBeginFrame must never nest (see TKWL_IS_DRAWING elsewhere), and
     * the active frame's scale already applies in that case.
     */
    if (!(glfwInfoPtr->flags & TKWL_IS_DRAWING)) {
        float scale;
        int   winW, winH;
        glfwGetWindowContentScale(mainGlfwWindow, &scale, NULL);
        glfwGetWindowSize(mainGlfwWindow, &winW, &winH);
        nvgResetTransform(vg);
        nvgBeginFrame(vg, winW, winH, scale);
        nvgEndFrame(vg);
        DrainPendingImages(vg);
        /* nvgEndFrame doesn't pop nvgBeginFrame's internal nvgSave --
         * see the matching nvgRestore() in TkWaylandEndDraw(). */
        nvgRestore(vg);
    }

    return vg;
}

/*
 *----------------------------------------------------------------------
 *
 * Color / GC utilities
 *
 *----------------------------------------------------------------------
 */

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandXColorToNVG --
 *
 *	Convert an XColor structure to an NVGcolor.
 *
 * Results:
 *	Returns an NVGcolor value.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE NVGcolor
TkWaylandXColorToNVG(XColor *xcolor)
{
    if (!xcolor) return nvgRGBA(0, 0, 0, 255);
    return nvgRGBA(xcolor->red >> 8, xcolor->green >> 8, xcolor->blue >> 8, 255);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandPixelToNVG --
 *
 *	Convert a 24-bit RGB pixel value to an NVGcolor.
 *
 * Results:
 *	Returns an NVGcolor value.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE NVGcolor
TkWaylandPixelToNVG(unsigned long pixel)
{
    return nvgRGBA((pixel>>16)&0xFF, (pixel>>8)&0xFF, pixel&0xFF, 255);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandApplyGC --
 *
 *	Apply settings from a graphics context to the NanoVG context.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Modifies the NanoVG context's fill color, stroke color, line
 *	width, line caps, and line joins based on the GC values.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandApplyGC(NVGcontext *vg, GC gc)
{
    XGCValues v;
    NVGcolor  c;

    if (!vg || !gc || shutdownInProgress) return;

    TkWaylandGetGCValues(gc,
        GCForeground|GCLineWidth|GCLineStyle|GCCapStyle|GCJoinStyle, &v);
    c = TkWaylandPixelToNVG(v.foreground);
    nvgFillColor(vg, c);
    nvgStrokeColor(vg, c);
    nvgStrokeWidth(vg, v.line_width > 0 ? (float)v.line_width : 1.0f);
    switch (v.cap_style) {
        case CapRound:      nvgLineCap(vg, NVG_ROUND);  break;
        case CapProjecting: nvgLineCap(vg, NVG_SQUARE); break;
        default:            nvgLineCap(vg, NVG_BUTT);   break;
    }
    switch (v.join_style) {
        case JoinRound: nvgLineJoin(vg, NVG_ROUND); break;
        case JoinBevel: nvgLineJoin(vg, NVG_BEVEL); break;
        default:        nvgLineJoin(vg, NVG_MITER); break;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * Tk platform entry points
 *
 *----------------------------------------------------------------------
 */

/*
 *----------------------------------------------------------------------
 *
 * TkpInit --
 *
 *	Initialize the Tk platform-specific layer for Wayland/GLFW.
 *	Called during interpreter initialization.
 *
 * Results:
 *	TCL_OK on success, TCL_ERROR on failure.
 *
 * Side effects:
 *	Initializes GLFW, Wayland protocols, NanoVG, and various
 *	Tk extensions (tray, system notifications, printing, accessibility).
 *
 *----------------------------------------------------------------------
 */

int
TkpInit(Tcl_Interp *interp)
{
    if (TkWaylandInitialize(interp) != TCL_OK) return TCL_ERROR;
    Tk_WaylandSetupTkNotifier();
    Tktray_Init(interp);
    SysNotify_Init(interp);
    Portal_Init(interp);
    Cups_Init(interp);
    Icu_Init(interp);
    TkWaylandAccessibility_Init(interp);
    TkWaylandKeyInit();
    TkWaylandMenuInit();

    return TCL_OK;
}

/*
 *----------------------------------------------------------------------
 *
 * TkpGetAppName --
 *
 *	Extract the application name from argv0 for use in window titles.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Appends the application name to the Tcl_DString.
 *
 *----------------------------------------------------------------------
 */

void
TkpGetAppName(Tcl_Interp *interp, Tcl_DString *namePtr)
{
    const char *p, *name = Tcl_GetVar2(interp, "argv0", NULL, TCL_GLOBAL_ONLY);
    if (!name || !*name) name = "tk";
    else { p = strrchr(name, '/'); if (p) name = p+1; }
    Tcl_DStringAppend(namePtr, name, TCL_INDEX_NONE);
}

/*
 *----------------------------------------------------------------------
 *
 * Wayland app_id support
 *
 *	The wl app_id is the desktop identity of a toplevel on
 *	Wayland: the compositor uses it for taskbar/dock grouping
 *	and matches it against an installed .desktop file's basename
 *	(and secondarily StartupWMClass) to draw that file's icon.
 *
 *	By design, the app_id is "tk" (the installed tk.desktop
 *	basename) for a wish invocation without "-name", also when
 *	it is a versioned binary such as "wish9.2" or runs a script.
 *	Otherwise the app_id is the application name, like res_name
 *	of WM_CLASS on X11. The application name itself is unchanged
 *	by the "tk" rule. See TkWaylandSyncAppId.  Toplevels created
 *	after [tk appname] changes the name get the new app_id.
 *
 *----------------------------------------------------------------------
 */

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandSetAppId --
 *
 *	Records the desired Wayland app_id and arranges for it to be
 *	applied to toplevels created from this point on.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Sets the GLFW_WAYLAND_APP_ID window hint, which GLFW applies to
 *	windows it creates from this point on.  Stock GLFW has no call
 *	to change the app_id of an already-created toplevel, so windows
 *	mapped before this is called keep whatever app_id they were
 *	created with.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandSetAppId(const char *appId)
{
    if (appId == NULL || *appId == '\0') {
        return;
    }
    if (waylandAppId && strcmp(waylandAppId, appId) == 0) {
        return;
    }
    if (waylandAppId) {
        Tcl_Free(waylandAppId);
    }
    waylandAppId = (char *)Tcl_Alloc(strlen(appId) + 1);
    strcpy(waylandAppId, appId);

    glfwWindowHintString(GLFW_WAYLAND_APP_ID, waylandAppId);

    if (mainGlfwWindow != NULL) {
        DEBUG_LOG("TkWaylandSetAppId: root window already exists; "
                "app_id '%s' will apply to new toplevels only",
                waylandAppId);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetAppId --
 *
 *	Returns the current Wayland app_id, or NULL if none has been set.
 *
 * Results:
 *	The app_id string, or NULL.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE const char *
TkWaylandGetAppId(void)
{
    return waylandAppId;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandSyncAppId --
 *
 *	Pulls the current Tk application name by invoking the existing
 *	generic [tk appname] query form and reading its result, then
 *	applies it as the Wayland app_id via TkWaylandSetAppId.  A
 *	no-op if there's no main window yet or the query fails.
 *	Saves/restores the interpreter's result and error state.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	See TkWaylandSetAppId.
 *
 *----------------------------------------------------------------------
 */

static void
TkWaylandSyncAppId(Tcl_Interp *interp)
{
    Tcl_InterpState state;
    const char *name;

    if (interp == NULL) {
        return;
    }

    /*
     * Save the state before calling Tk_MainWindow(): it sets an error
     * result when the application is not (or no longer) registered.
     */
    state = Tcl_SaveInterpState(interp, TCL_OK);
    if (Tk_MainWindow(interp) != NULL
	    && Tcl_EvalEx(interp, "tk appname", -1, TCL_EVAL_GLOBAL) == TCL_OK) {
        name = Tcl_GetStringResult(interp);
        if (name != NULL && *name != '\0') {
	    Tcl_DString defaultName;

	    const char *exe = Tcl_GetNameOfExecutable(), *p;
	    Tcl_DString nameDs;

	    /*
	     * Drop a suffix such as " #2" which makes the name unique among
	     * the applications on the display: it is not part of the name of
	     * the application.
	     */
	    Tcl_DStringInit(&nameDs);
	    p = strstr(name, " #");
	    Tcl_DStringAppend(&nameDs, name,
		    p ? (Tcl_Size)(p - name) : TCL_INDEX_NONE);
	    name = Tcl_DStringValue(&nameDs);

	    /*
	     * Keep the desktop identity (app_id) "tk" (see
	     * TkWaylandInitialize) while the application has the
	     * default name of the interpreter itself: the tail of
	     * argv0, which is the executable (such as "wish9.2")
	     * when no script is run and the script otherwise.  By
	     * design, every such wish invocation is grouped and
	     * matched as "tk", except one with "-name" (or a later
	     * "tk appname"): that name is used as it is.  So is the
	     * name of another executable which loads Tk, such as
	     * tclsh: it is not wish.  This is the rule of
	     * IsWishMainWindow() in tkUnixWm.c.
	     */
	    Tcl_DStringInit(&defaultName);
	    TkpGetAppName(interp, &defaultName);
	    if (exe != NULL) {
		p = strrchr(exe, '/');
		exe = p ? p + 1 : exe;
	    }
	    if (strcmp(name, Tcl_DStringValue(&defaultName)) == 0
		    && exe != NULL && strncmp(exe, "wish", 4) == 0) {
		name = "tk";
	    }
	    TkWaylandSetAppId(name);
	    Tcl_DStringFree(&defaultName);
	    Tcl_DStringFree(&nameDs);
        }
    }
    Tcl_RestoreInterpState(interp, state);
}

/*
 *----------------------------------------------------------------------
 *
 * TkpDisplayWarning --
 *
 *	Display a warning message to stderr.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes the warning message to the standard error channel.
 *
 *----------------------------------------------------------------------
 */

void
TkpDisplayWarning(const char *msg, const char *title)
{
    Tcl_Channel ch = Tcl_GetStdChannel(TCL_STDERR);
    if (ch) {
        Tcl_WriteChars(ch, title, TCL_INDEX_NONE);
        Tcl_WriteChars(ch, ": ", 2);
        Tcl_WriteChars(ch, msg,  TCL_INDEX_NONE);
        Tcl_WriteChars(ch, "\n", 1);
    }
}


/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetGLFWwindow --
 *
 *	Retrieves the GLFW window associated with a Tk window.
 *
 * Results:
 *	Window pointer returned.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE GLFWwindow*
TkWaylandGetGLFWwindow(
    TkWindow *winPtr)
{
    TkWindow *toplevelPtr = winPtr;
    while (!Tk_IsTopLevel(toplevelPtr)) {
	toplevelPtr = toplevelPtr->parentPtr;
    }
    if (toplevelPtr->privatePtr) {
	return toplevelPtr->privatePtr->glfwWindow;
    }
    return NULL;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetGLFWwindowFromDrawable --
 *
 *	Retrieves the GLFW window associated with a Drawable.
 *
 * Results:
 *	Window pointer returned.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE GLFWwindow *
TkWaylandGetGLFWwindowFromDrawable(Drawable drawable)
{
    TkWindow *winPtr = TkWaylandTkWindowFromDrawable(drawable);
    return TkWaylandGetGLFWwindow(winPtr);
}


/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetTkWindow --
 *
 *	Retrieves the Tk window associated with a GLFW window.
 *
 * Results:
 *	Window pointer returned.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE TkWindow*
TkWaylandGetTkWindow(GLFWwindow *glfwWindow)
{
    glfwTkInfo *infoPtr = glfwGetWindowUserPointer(glfwWindow);
    if (!infoPtr) {
	DEBUG_LOG("TkWaylandGetTkWindow: No UserPointer.");
	return NULL;
    }
    if (!infoPtr->winPtr) {
	DEBUG_LOG("TkWaylandGetTkWindow: No winPtr in User data.");
	return NULL;
    }

    return infoPtr->winPtr;
}

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * End:
 */
