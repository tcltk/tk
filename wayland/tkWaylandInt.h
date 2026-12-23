/*
 * tkWaylandInt.h --
 *
 *	This file contains declarations that are shared among the
 *	GLFW/Wayland-specific parts of Tk.
 *
 * Copyright © 1995-1997 Sun Microsystems, Inc.
 * Copyright © 2026 Kevin Walzer
 * Copyright © 2026 Marc Culler
 *
 * See the file "license.terms" for information on usage and redistribution
 * of this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

#ifndef _TkWaylandINT_H
#define _TkWaylandINT_H

#include "tkInt.h"
#include "tkUnixInt.h"
#include "tkFont.h"
#include <GLFW/glfw3.h>
#include <GLES3/gl3.h>
#include <xkbcommon/xkbcommon.h>
#include "tkIntPlatDecls.h"
#include "tkWaylandDefault.h"
#include "tkWaylandDebug.h"

#include <fontconfig/fontconfig.h>
#include <hb.h>
#include <SheenBidi/SheenBidi.h>

#include <systemd/sd-bus.h>

#ifdef SD_BUS_ERROR_NULL
extern sd_bus *ibus_bus;
#endif

/*
 * NanoVG headers - MUST be included before any usage of NVGcontext or NVGcolor.
 */
#define NANOVG_GLES3 1
#include "nanovg.h"
#include "nanovg_gl.h"
#include "nanovg_gl_utils.h"

typedef struct NVGLUframebuffer NVGLUframebuffer;

/* Forward declarations for utils. */
NVGLUframebuffer* nvgluCreateFramebuffer(NVGcontext* ctx, int w, int h, int imageFlags);
void nvgluBindFramebuffer(NVGLUframebuffer* fb);
void nvgluDeleteFramebuffer(NVGLUframebuffer* fb);

/*
 * Opaque forward declaration for the Wayland subsurface popup primitive
 * (implemented in tkWaylandPopup.c).
 */
typedef struct TkWaylandPopup TkWaylandPopup;
extern int shutdownInProgress;

/*
 * Global Wayland objects - defined in tkWaylandInit.c and shared with other modules.
 */
extern struct wl_display *waylandDisplay;
extern struct wl_compositor *waylandCompositor;
extern struct wl_subcompositor *waylandSubcompositor;
extern struct wl_shm *waylandShm;
extern struct xdg_wm_base *waylandWmBase;
extern struct wl_seat *waylandSeat;

/*
 *----------------------------------------------------------------------
 *
 * Font System Structures (from tkWaylandFont.c)
 *
 *	Shared font structures for HarfBuzz shaping, Fontconfig fallback,
 *	and NanoVG rendering.
 *
 *----------------------------------------------------------------------
 */

/* Tuning constants for font shaping */
#define MAX_FACES           64      /* Max fallback faces per logical font.  */
#define MAX_GLYPHS          5120    /* Max glyphs per shaped buffer.         */
#define MAX_BIDI_RUNS       32      /* Max bidi level runs.                  */
#define MAX_CLUSTER_BREAKS  512     /* Max cluster break positions.          */
#define MAX_STRING_CACHE    1024    /* Max bytes stored in one cache slot.   */
#define CACHE_SLOTS         8       /* Number of LRU shaper cache entries.   */

/*
 * BidiRun
 *
 *   One bidirectional level run produced by SheenBidi.  Offsets are in
 *   UCS-4 character indices (not bytes); the shaper converts to bytes.
 */
typedef struct {
    int offset;     /* Character index of run start in the decoded array. */
    int len;        /* Length in characters.                              */
    int isRTL;      /* 1 = right-to-left, 0 = left-to-right.             */
} BidiRun;

/*
 * WaylandFtFace
 *
 *   One font face from Fontconfig, with lazily-loaded HarfBuzz state and
 *   the NanoVG font id for this face.
 */
typedef struct WaylandFtFace {
    FcPattern  *source;         /* FC pattern — owned by fontset, not us.   */
    FcCharSet  *charset;        /* Character coverage — owned by us.        */

    /* HarfBuzz state (loaded lazily on first shape call). */
    hb_font_t  *hbFont;
    hb_blob_t  *hbBlob;
    hb_face_t  *hbFace;
    int         isLoaded;       /* Non-zero once hbFont is ready.           */

    /* NanoVG handle for this face (loaded lazily on first draw). */
    char        nvgName[64];    /* Unique name used with nvgCreateFont.     */
    int         nvgFontId;      /* -1 until loaded.                         */
    char       *filePath;       /* Font file path (strdup'd).               */
    int         faceIndex;      /* Index within font file (for TTC etc.).   */

    /* Metrics (filled when hbFont is loaded). */
    double      unitsPerEm;
    double      ascender;
    double      descender;
} WaylandFtFace;

/*
 * Per-NVG-context font registration.
 * NanoVG font IDs are context-local.
 */
typedef struct NvgFontContext {
    NVGcontext *vg;
    int fontId;
    int *faceIds;		/* Ids of the faces in this context. */
    struct NvgFontContext *next;
} NvgFontContext;


/*
 * ShapedGlyphBuffer
 *
 *   Output of WaylandShaper_ShapeString.  Contains per-glyph advance and
 *   cluster information for measuring and rendering.
 */
typedef struct ShapedGlyphBuffer {
    struct {
        int          faceIndex;   /* Which WaylandFtFace produced this glyph. */
        unsigned int glyphId;     /* HarfBuzz glyph id.                       */
        int          x;           /* Visual X offset from string origin (px).  */
        int          y;           /* Vertical offset (pixels, usually 0).      */
        int          advanceX;    /* Width in pixels.                          */
        int          byteOffset;  /* Byte offset in source UTF-8 string.       */
        int          clusterLen;  /* Bytes in this cluster.                    */
        int          isRTL;       /* 1 if from an RTL run.                     */

        /* UTF-8 for this cluster (for nvgText rendering). */
        char         clusterUtf8[16];
        int          clusterUtf8Len;
    } glyphs[MAX_GLYPHS];
    int glyphCount;

    /* Visual index: sorted by screen X for cursor placement. */
    struct {
        int x;
        int advanceX;
        int byteStart;
        int byteEnd;
        int isRTL;
    } visualIndex[MAX_GLYPHS];
    int indexCount;

    int totalAdvance;            /* Total pixel width of the shaped string.   */

    /* Cluster break byte offsets for line fitting. */
    int clusterBreaks[MAX_CLUSTER_BREAKS];
    int clusterBreakCount;
} ShapedGlyphBuffer;

/*
 * WaylandShaper
 *
 *   Persistent per-font shaping state.
 */
typedef struct WaylandShaper {
    hb_buffer_t *buffer;        /* Reused HarfBuzz buffer.                  */

    /* Direct-mapped character → face cache (64 slots). */
    struct {
        FcChar32 uc;
        int      faceIdx;
    } charCache[64];

    /* Multi-entry string result cache (round-robin). */
    struct {
        char              text[MAX_STRING_CACHE];
        int               len;
        ShapedGlyphBuffer buffer;
        int               valid;
    } cache[CACHE_SLOTS];
    int cacheNext;

    int shapeErrors;
} WaylandShaper;

/*
 * WaylandFont
 *
 *   Main platform font structure.  TkFont MUST be first.
 */
typedef struct WaylandFont {
    TkFont          font;           /* Generic Tk font data — MUST be first. */

    /* Fontconfig multi-face array. */
    WaylandFtFace  *faces;
    int             nfaces;
    FcFontSet      *fontset;        /* Owned; destroyed in DeleteFont.       */
    FcPattern      *pattern;        /* Request pattern (owned).              */

    /* Convenience: nvgFontId of faces[0], set by EnsureNvgFont. */
    int             nvgFontId;

    /* Metrics (from the primary face via stbtt). */
    double          pixelSize;      /* Fractional, as [tk scaling] gives. */
    int             underlinePos;
    int             barHeight;

    /* Shaper. */
    WaylandShaper   shaper;

    /* Fonts are stored per context. */
    NvgFontContext *nvgContexts;
    int             nvgContextCount;

    /* The context whose ids faces[].nvgFontId are, or NULL if mixed. */
    NVGcontext     *faceIdsVg;

    /*
     * Bumped every time InitFont() (re)initializes this WaylandFont in
     * place (e.g. on "font configure" of a named font). Folded into
     * each face's nvgName so a reconfigured font can never collide
     * with the NanoVG font entry registered under its old content --
     * nvgFindFont()/fontstash has no font-removal API, so an unchanged
     * name would keep resolving to the stale glyph data forever.
     */
    unsigned int    generation;
} WaylandFont;

MODULE_SCOPE int TkWaylandClusterBoundaryAtOrBefore(Tk_Font tkfont,
	   const char *source, Tcl_Size numBytes, int bytePos);

/*
 *----------------------------------------------------------------------
 *
 * Core Context Structure
 *
 *	Global state for the GLFW/Wayland backend.
 *	This structure holds the shared GL context window, the global
 *	NanoVG context, and state tracking for nested drawing operations.
 *
 *----------------------------------------------------------------------
 */

typedef struct TkWaylandContext {
    GLFWwindow *mainWindow;      /* Hidden shared context window - all
                                   * application windows share this context */
    NVGcontext *vg;               /* Global NanoVG context - created once
                                   * and shared by all windows */
    int initialized;              /* GLFW initialized flag - 1 if glfwInit()
                                   * has been called successfully */
    /* The rest of these fields are probably not needed, but leave just in case. */
    int nvgFrameActive;           /* Flag indicating if a NanoVG frame is
                                   * currently active */
    GLFWwindow *activeWindow;     /* Window that has the current active
                                   * NanoVG frame (if any) */
    int fbWidth;                  /* Framebuffer width of mainWindow
                                   * (cached for performance) */
    int fbHeight;                 /* Framebuffer height of mainWindow
                                   * (cached for performance) */
} TkWaylandContext;

/*
 *----------------------------------------------------------------------
 *
 * WmAttributes – per-window wm attribute state.
 *
 *----------------------------------------------------------------------
 */

typedef struct {
    double alpha;       /* 0.0 = transparent, 1.0 = opaque */
    int    topmost;
    int    zoomed;
    int    fullscreen;
} WmAttributes;

typedef enum {
    WMATT_ALPHA,
    WMATT_APPEARANCE,
    WMATT_FULLSCREEN,
    WMATT_TOPMOST,
    WMATT_TYPE,
    WMATT_ZOOMED,
    _WMATT_LAST_ATTRIBUTE
} WmAttribute;

extern const char *const WmAttributeNames[];

/*
 * Each GLFWwindow has its WindowUserPointer set to the address of one of the
 * following structs.  This allows finding the TkWindow which wraps a given
 * GLFWWindow, as well as accessing other Tk specific data about the window.
 * The structs are also stored in a linked list so the setupProc or checkProc
 * can iterate through all GLFW windows in the application.
 */

/* Flag values */
#define TKWL_NEEDS_DISPLAY       1
#define TKWL_DONT_SWAP           2
#define TKWL_NEVER_FOCUSED       4
#define TKWL_IS_DRAWING          8
#define TKWL_SHOWN               16	/* The window has been shown. */
#define TKWL_EARLY_EXPOSE_QUEUED (1 << 30)

typedef struct glfwTkInfo {
    GLFWwindow *glfwWindow;
    TkWindow *winPtr;
    NVGcontext *vg;
    unsigned int flags;
    struct glfwTkInfo *nextPtr;
    GLuint clipVAO;		/* Clip mask VAO of this GL context. */
} glfwTkInfo;

/*
 *----------------------------------------------------------------------
 *
 * Drawing Context Structure
 *
 *	Temporary structure used during drawing operations to maintain
 *	state and ensure proper cleanup.
 *
 *----------------------------------------------------------------------
 */

typedef struct {
    NVGcontext *vg;          /* NanoVG context for this draw */
    Drawable    drawable;    /* Target drawable */
    GLFWwindow *glfwWindow;  /* Associated GLFW window */
    int         width;       /* Drawable width */
    int         height;      /* Drawable height */
    int         offsetX;     /* Offset of child widget */
    int         offsetY;     /* Offset of child widget */
    int         nestedFrame; /* Frame within frame */
    int         isPixmap;   /* Set to 1 if drawing to an off-screen FBO, 0 for Window */
    GLuint      pixmapFbo;  /* Stores the active Pixmap FBO handle id */
    void		*winPtr;    /* TkWindow pointer. */
} TkWaylandDrawingContext;

/*
 *----------------------------------------------------------------------
 *
 * Minimal Graphics Context Structure
 *
 *	Internal GC used by all drawing operations.
 *
 *----------------------------------------------------------------------
 */

typedef struct TkWaylandGC {
    unsigned long foreground; /* Foreground color (pixel value) */
    unsigned long background; /* Background color (pixel value) */
    int           line_width; /* Line width in pixels */
    int           line_style; /* LineSolid, LineOnOffDash, etc. */
    int           cap_style;  /* CapButt, CapRound, CapProjecting */
    int           join_style; /* JoinMiter, JoinRound, JoinBevel */
    int           fill_rule;  /* EvenOddRule or WindingRule */
    int           arc_mode;   /* ArcChord or ArcPieSlice */
    void         *font;       /* Font handle (reserved) */
    int           fill_style; /* FillSolid, FillStippled, FillOpaqueStippled */
    Pixmap        stipple;    /* 1-bit stipple pixmap, or None */
    int           ts_x_origin;/* Stipple origin, drawable coordinates */
    int           ts_y_origin;
    unsigned char *dash_list; /* Dash lengths (Tcl_Alloc'd), or NULL for the
                               * X11 default of {4, 4} */
    int           dash_count; /* Entries in dash_list */
    int           dash_offset;/* Starting phase into the dash pattern */
} TkWaylandGC;

/*
 *----------------------------------------------------------------------
 *
 * Pixmap Structure
 *
 *	A Pixmap is a wrapper for an NVGLUframebuffer, with optional
 *	storage for 1‑bit bitmap data used by XCopyPlane.
 *
 *----------------------------------------------------------------------
 */

typedef struct TkWaylandPixmap {
    NVGLUframebuffer *fb;           /* OpenGL framebuffer object */
    GLFWwindow *glfwWindow;         /* Window whose GL context owns the fbo */
    int width;                      /* Pixmap width in pixels */
    int height;                     /* Pixmap height in pixels */
    int depth;                      /* Pixel depth (1 for bitmaps, 24/32 for colour) */
    int isBitmap;                   /* 1 if this is a 1‑bit bitmap pixmap */
    unsigned char *bitmapData;      /* Stored bitmap bits (only for isBitmap) */
    int bitmapBytesPerLine;         /* Bytes per row in bitmapData */
    int stippleImage;               /* Cached NanoVG stipple mask image id
                                     * (0 = none); see TkWaylandGetStippleImage */
    NVGcontext *stippleVg;          /* NanoVG context that owns stippleImage */
} TkWaylandPixmap;

/*
 *----------------------------------------------------------------------
 *
 * Pixmap Helper Functions
 *
 *----------------------------------------------------------------------
 */

TkWaylandPixmap* TkWaylandPixmapFromPixmap(Pixmap pixmap);

/* Store bitmap data in a pixmap (called from XCreateBitmapFromData). */
MODULE_SCOPE void TkWaylandSetBitmapData(
    Pixmap pixmap,
    const char *data,
    int width,
    int height);

/* Stippling (X11 FillStippled / FillOpaqueStippled) support. */
MODULE_SCOPE int   TkWaylandGetStippleImage(NVGcontext *vg,
                       TkWaylandPixmap *pixmapPtr);
MODULE_SCOPE void  TkWaylandFreeStippleImage(TkWaylandPixmap *pixmapPtr);
MODULE_SCOPE float TkWaylandStippleDensity(GC gc);
/*
 * Exact stippled drawing (shapes and text): GCStippleOrigin reports
 * whether a GC is stippled and where its pattern origin is, in
 * drawable coordinates.  StipplePaintAt builds the pattern paint with
 * the origin given in the caller's current user space, so rotated
 * text can pass the drawable origin transformed into text space and
 * keep the pattern anchored to the drawable.
 */
MODULE_SCOPE int   TkWaylandGCStippleOrigin(GC gc,
                       float *xPtr, float *yPtr);
MODULE_SCOPE int   TkWaylandStipplePaintAt(NVGcontext *vg, GC gc,
                       float originX, float originY,
                       NVGpaint *paintPtr, NVGcolor *bgPtr,
                       int *opaquePtr);

/*
 *----------------------------------------------------------------------
 *
 * The TkWindow structure contains a pointer to a struct TkWindowPrivate for
 * storing information specific to a port of Tk.  We use it for GLFW and
 * OpenGL objects associated to the window and for storing a string
 * for TkpGetString.
 *
 *----------------------------------------------------------------------
 */

typedef struct {
    float x, y, w, h;
} clipRect;

/*
 * Flags for TkWindowPrivate.flags. Note this is a distinct namespace
 * from the TKWL_* flags above, which belong to glfwTkInfo (per-toplevel
 * state), not TkWindowPrivate (per-window state).
 */

#define TKWP_INPUT_ONLY		1	/* Like an X11 InputOnly window: gets
					 * pointer events, but is not drawn and
					 * does not clip other windows (the
					 * window of [tk busy]). */

typedef struct TkWindowPrivate {
    GLFWwindow *glfwWindow;
    NVGLUframebuffer *fb;
    Tcl_DString pendingText;
    /* Support for subwindow clipping. */
    clipRect *clipRectBuffer;
    int clipRectBufferSize;
    int clipRectCount;
    GLuint clipVBO;
    GLuint clipShader;
    GLint fbSizeUniform;
    int flags;
    int clipDirty;
    Window container;		/* ID of the window whose clipping rectangles
				 * include this one, or None.  Not a pointer,
				 * which would dangle once that window is
				 * destroyed: see TkWaylandGetContainer. */
    clipRect containerRect;
    clipRect boundsRect;
    GLuint scrollScratchFBO;
    GLuint scrollScratchTex;
    int scrollScratchW;
    int scrollScratchH;
} glfwData;

/*
 *----------------------------------------------------------------------
 *
 * GC value-mask constants (mirror X11 values for compatibility)
 *
 *----------------------------------------------------------------------
 */

#ifndef GCForeground
#define GCForeground    (1L<<2)
#endif
#ifndef GCBackground
#define GCBackground    (1L<<3)
#endif
#ifndef GCLineWidth
#define GCLineWidth     (1L<<4)
#endif
#ifndef GCLineStyle
#define GCLineStyle     (1L<<5)
#endif
#ifndef GCCapStyle
#define GCCapStyle      (1L<<6)
#endif
#ifndef GCJoinStyle
#define GCJoinStyle     (1L<<7)
#endif
#ifndef GCFillRule
#define GCFillRule      (1L<<9)
#endif
#ifndef GCArcMode
#define GCArcMode       (1L<<22)
#endif
#ifndef GCFont
#define GCFont          (1L<<14)
#endif

/*
 *----------------------------------------------------------------------
 *
 * Decoration constants
 *
 *----------------------------------------------------------------------
 */

#define TITLE_BAR_HEIGHT    30
#define BORDER_WIDTH        1
#define BUTTON_WIDTH        30
#define BUTTON_HEIGHT       30
#define BUTTON_SPACING      5
#define CORNER_RADIUS       6.0f
#define SHADOW_BLUR         20.0f

#define RESIZE_NONE     0
#define RESIZE_LEFT     (1 << 0)
#define RESIZE_RIGHT    (1 << 2)
#define RESIZE_TOP      (1 << 1)
#define RESIZE_BOTTOM   (1 << 3)

/*
 *----------------------------------------------------------------------
 *
 * Windows, Pixmaps, and Drawables
 *
 *----------------------------------------------------------------------
 */

Drawable TkWaylandDrawableForTkWindow(TkWindow *winPtr);
TkWindow* TkWaylandTkWindowFromDrawable(Drawable drawable);
Drawable TkWaylandDrawableForPixmap(TkWaylandPixmap *pixmap);
TkWaylandPixmap* TkWaylandPixmapFromDrawable(Drawable drawable);
bool TkWaylandDrawableIsPixmap(Drawable drawable);
Tk_Window GetToplevelOfWidget(Tk_Window tkwin);

/*
 *----------------------------------------------------------------------
 *
 * GLFW Initialization and Cleanup
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int  TkWaylandInitialize(Tcl_Interp *interp);
MODULE_SCOPE void TkWaylandShutdown(void *clientData);
MODULE_SCOPE void TkWaylandClipboardCleanup(void);
MODULE_SCOPE int TkWaylandClipboardEarlyInit(void);

/*
 *----------------------------------------------------------------------
 *
 * Wayland app_id support
 *
 *	app_id tracks [tk appname] by pulling from Tk's own state at
 *	toplevel-creation time - see TkWaylandSyncAppId (static,
 *	tkWaylandInit.c only). No generic Tk code needs to change for
 *	this to work. The compositor resolves the icon itself from
 *	app_id against the matching installed .desktop file - Tk does
 *	not need to look up or load that icon itself.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void        TkWaylandSetAppId(const char *appId);
MODULE_SCOPE const char *TkWaylandGetAppId(void);

/*
 *----------------------------------------------------------------------
 *
 * Window Management
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE GLFWwindow *TkWaylandGetGLFWwindow(TkWindow *winPtr);
MODULE_SCOPE int	TkWaylandGetScreenSize(int *xPtr, int *yPtr,
			    int *widthPtr, int *heightPtr,
			    int *mmWidthPtr, int *mmHeightPtr);

MODULE_SCOPE GLFWwindow *TkWaylandCreateWindow(
    TkWindow   *tkWin,
    int         width,
    int         height,
    const char *title,
    Drawable   *drawableOut);


MODULE_SCOPE void        TkWaylandDestroyWindow(GLFWwindow *glfwWindow);
MODULE_SCOPE void        TkWaylandCursorPointerWindow(GLFWwindow *glfwWindow);
MODULE_SCOPE void        TkWaylandCursorForgetWindow(GLFWwindow *glfwWindow);
MODULE_SCOPE Drawable    TkWaylandGetDrawable(GLFWwindow *w);
MODULE_SCOPE TkWindow*   TkWaylandGetTkWindow(GLFWwindow *glfwWindow);
MODULE_SCOPE int	TkWaylandMenubarOffset(TkWindow *winPtr);
MODULE_SCOPE void	TkWaylandUpdateMenubarOffset(TkWindow *winPtr);
MODULE_SCOPE void	TkWaylandGetContentSize(GLFWwindow *glfwWindow,
			    int *widthPtr, int *heightPtr);
MODULE_SCOPE void	TkWaylandSetContentSize(GLFWwindow *glfwWindow,
			    int width, int height);
MODULE_SCOPE GLFWwindow* TkWaylandGetGLFWwindowFromDrawable(Drawable drawable);
MODULE_SCOPE void        TkWaylandUpdateWindowSize(GLFWwindow *glfwWindow,
						int width, int height);
MODULE_SCOPE void        TkWaylandResizeWindow(GLFWwindow *w,
					    int width, int height);


/*
 *----------------------------------------------------------------------
 *
 * Drawing Context Management
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int         TkWaylandBeginDraw(Drawable drawable, GC gc, TkWaylandDrawingContext *dcPtr);
MODULE_SCOPE void        TkWaylandEndDraw(TkWaylandDrawingContext *dcPtr);
MODULE_SCOPE void        TkWaylandFlushOpenFrame(void);
MODULE_SCOPE NVGcontext *TkWaylandGetNVGContext(Drawable drawable);
MODULE_SCOPE void TkWaylandCancelOpenFrame(void);
MODULE_SCOPE void TkWaylandCancelOpenFrameForWindow(TkWindow *winPtr);
MODULE_SCOPE NVGcontext *TkWaylandGetNVGContextForMeasure(void);
MODULE_SCOPE void        TkWaylandFlushConfigures(void);
MODULE_SCOPE int         tkWaylandServerDecorations;
MODULE_SCOPE void        createClipShaders(TkWindow *winPtr);

/*
 *----------------------------------------------------------------------
 *
 * GC Internals
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE GC   TkWaylandCreateGC(unsigned long valuemask, XGCValues *values);
MODULE_SCOPE void TkWaylandFreeGC(GC gc);
MODULE_SCOPE bool  TkWaylandGetGCValues(GC gc, unsigned long valuemask, XGCValues *values);
MODULE_SCOPE bool  TkWaylandChangeGC(GC gc, unsigned long valuemask, XGCValues *values);
MODULE_SCOPE bool  TkWaylandCopyGC(GC src, unsigned long valuemask, GC dst);

/*
 *----------------------------------------------------------------------
 *
 * Event Processing
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void TkWaylandProcessEvents(void);
MODULE_SCOPE void TkWaylandSetupCallbacks(GLFWwindow *glfwWindow);
MODULE_SCOPE void TkWaylandClearCallbacks(GLFWwindow *glfwWindow);
MODULE_SCOPE void Tk_WaylandSetupTkNotifier(void);
MODULE_SCOPE void TkWaylandQueueExposeEvent(TkWindow *winPtr, int x, int y,
					    int width, int height);
MODULE_SCOPE TkWindow *	TkWaylandGetContainer(TkWindow *winPtr);
MODULE_SCOPE void TkWaylandWakeupGLFW(void);
MODULE_SCOPE void TkWaylandPresentWindow(GLFWwindow *glfwWindow);
MODULE_SCOPE int TkWaylandDisplayAllWindows(void);
MODULE_SCOPE KeySym TkWaylandGetKeysymFromScancode(int scancode);
void TkWaylandIbusSetCursorLocation(Tk_Window tkwin, int x, int y, int w, int h);

/*
 * Hit-testing and pointer-serial support for popup/menu dispatch.
 * Implemented in tkWaylandInit.c.
 */
MODULE_SCOPE TkWindow  *TkWaylandWindowAtPos(GLFWwindow *glfwWindow,
					     int x, int y);
MODULE_SCOPE void        TkWaylandRegisterPointerListener(void);

/*
 * Post a virtual event (e.g. "<<MenuDone>>") to a Tk window's event
 * queue.  Used to defer Tk-level cleanup (menu unposting, etc.) from
 * Wayland protocol callbacks to the normal Tcl event loop.  Implemented
 * in tkWaylandInit.c.
 */
MODULE_SCOPE void TkWaylandPostVirtualEvent(TkWindow *winPtr,
					    const char *eventName);

/* XKB keyboard state for key translation. */
typedef struct {
    struct xkb_context *context;
    struct xkb_keymap *keymap;
    struct xkb_state *state;
    struct xkb_compose_table *compose_table;
    struct xkb_compose_state *compose_state;
    uint32_t modifiers_depressed;
    uint32_t modifiers_latched;
    uint32_t modifiers_locked;
    uint32_t group;
} TkXKBState;

/* Variable for IME. */
extern sd_bus *ibus_bus;
/*
 *----------------------------------------------------------------------
 *
 * Font Functions (from tkWaylandFont.c)
 *
 *----------------------------------------------------------------------
 */

/* Ensure all faces of a font are loaded into NanoVG and return primary ID. */
MODULE_SCOPE int EnsureNvgFont(WaylandFont *fontPtr, NVGcontext *vg);

/* Shape a string into a ShapedGlyphBuffer with full HarfBuzz + Bidi support. */
MODULE_SCOPE bool WaylandShaper_ShapeString(
    WaylandShaper     *shaper,
    WaylandFont       *fontPtr,
    const char        *source,
    int                numBytes,
    ShapedGlyphBuffer *buffer
);

/* Initialize a shaper structure. */
MODULE_SCOPE void WaylandShaper_Init(WaylandShaper *s);

/* Destroy a shaper structure and free resources. */
MODULE_SCOPE void WaylandShaper_Destroy(WaylandShaper *s);
MODULE_SCOPE void TkWaylandFontContextDestroyed(NVGcontext *vg);

/* Get the pixel size of a WaylandFont. */
MODULE_SCOPE int TkpGetFontPixelSize(Tk_Font tkfont);


/*
 *----------------------------------------------------------------------
 *
 * Color Conversion Utilities
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE NVGcolor TkWaylandXColorToNVG(XColor *xcolor);
MODULE_SCOPE NVGcolor TkWaylandPixelToNVG(unsigned long pixel);
MODULE_SCOPE void     TkWaylandApplyGC(NVGcontext *vg, GC gc);

/*
 *----------------------------------------------------------------------
 *
 * Keyboard Handling
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE bool  TkWaylandKeyInit();
MODULE_SCOPE void  TkWaylandKeyCleanup();
MODULE_SCOPE void  TkWaylandIbusFdClose(void);
MODULE_SCOPE void  TkWaylandUpdateKeyboardModifiers(int glfw_mods);
MODULE_SCOPE void  TkWaylandStoreText(TkWindow *winPtr, unsigned int codepoint);
char* TkWaylandGetStoredText(TkWindow *winPtr);
void TkWaylandSetStoredText(TkWindow *winPtr, const char *text);
MODULE_SCOPE void  TkWaylandClearStoredText(TkWindow *winPtr);

/*
 *----------------------------------------------------------------------
 *
 * Popup Support (wl_subsurface only)
 *
 *	Native Wayland subsurface primitive (tkWaylandPopup.c). This is the
 *	base object used by menus, combobox dropdowns, tooltips, and any
 *	other override-redirect surface. The TkWaylandPopup struct itself is
 *	opaque; all access goes through these functions.
 *
 *----------------------------------------------------------------------
 */

/* Lifecycle */
MODULE_SCOPE int   TkWaylandPopupInit(void);
MODULE_SCOPE void  TkWaylandPopupDestroyAll(void);
MODULE_SCOPE void  TkWaylandPopupSetMainWindow(GLFWwindow *window);
void Tk_InitWaylandPopupSupport(Tcl_Interp *interp);

/*
 * Create a subsurface popup.
 *
 *   parentGlfw  – GLFW window whose wl_surface is the parent.
 *   x, y        – position relative to parent surface (logical pixels).
 *   width, height – requested popup size.
 */
MODULE_SCOPE TkWaylandPopup *TkWaylandSubsurfaceCreate(
    GLFWwindow *parentGlfw,
    int x, int y, int width, int height);

/* Destroy a popup. */
MODULE_SCOPE void TkWaylandPopupDestroy(TkWaylandPopup *popup);

/* Reconfigure a subsurface (move/resize). */
MODULE_SCOPE void TkWaylandSubsurfaceReconfigure(
    TkWaylandPopup *popup,
    int x, int y, int width, int height);

/* Place this subsurface above another (or above the parent). */
MODULE_SCOPE void TkWaylandSubsurfacePlaceAbove(
    TkWaylandPopup *popup, TkWaylandPopup *sibling);

/* Resize an existing subsurface popup (recreates renderer and buffer). */
MODULE_SCOPE int TkWaylandPopupResize(TkWaylandPopup *popup, int width, int height);

/* Rendering. */
MODULE_SCOPE NVGcontext *TkWaylandPopupGetNVGContext(TkWaylandPopup *popup);
MODULE_SCOPE int          TkWaylandPopupBeginDraw(TkWaylandPopup *popup);
MODULE_SCOPE void         TkWaylandPopupEndDraw(TkWaylandPopup *popup);
MODULE_SCOPE void         TkWaylandPopupDrawBorderWithShadow(TkWaylandPopup *popup);
MODULE_SCOPE void         TkWaylandPopupPresentPixels(TkWaylandPopup *popup,
    const unsigned char *rgba, int srcW, int srcH);

/*
 * Override-redirect toplevels ("wm overrideredirect") are shown as
 * subsurfaces; implemented in tkWaylandWm.c.
 */
MODULE_SCOPE TkWaylandPopup *TkWaylandWmGetOverridePopup(TkWindow *winPtr);
MODULE_SCOPE Tk_Window    TkWaylandPointerTarget(int x, int y, Tk_Window tkwin);
MODULE_SCOPE Tk_Window    TkWaylandCoordsToWindowIn(int x, int y,
			    Tk_Window toplevel);
MODULE_SCOPE void        TkWaylandUpdatePointerState(int rootX, int rootY,
			    int winX, int winY, unsigned int buttonState,
			    TkWindow *winPtr);
MODULE_SCOPE void         TkWaylandPopupSetBorder(
    TkWaylandPopup *popup,
    int enabled,
    unsigned char r, unsigned char g, unsigned char b, unsigned char a,
    int shadow);

/* Query size and position. */
MODULE_SCOPE void TkWaylandPopupGetSize(TkWaylandPopup *popup, int *widthOut, int *heightOut);
MODULE_SCOPE void TkWaylandPopupGetPosition(TkWaylandPopup *popup, int *xOut, int *yOut);

/*
 *----------------------------------------------------------------------
 *
 * Menu Support
 *
 *	Dropdown/cascade menus are implemented as a stack of
 *	wl_subsurface-backed popups (TkWaylandSubsurfaceCreate) with empty
 *	input regions, so all pointer/keyboard input continues to arrive at
 *	the toplevel in toplevel-surface-local coordinates.  Those
 *	listeners call the Handle* functions below, which perform hit
 *	testing against the menu stack and dispatch to the appropriate
 *	TkMenu, or dismiss the stack on an outside click / Escape.
 *
 *	This design is self-contained: it does not depend on or interact
 *	with GLFW's own per-window callbacks (registered elsewhere via
 *	TkGlfwSetupCallbacks).
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void TkWaylandMenuInit(void);
MODULE_SCOPE void TkWaylandMenubarForget(TkWindow *winPtr);

/* Non-zero if one or more menu popups are currently posted. */
MODULE_SCOPE int  TkWaylandMenuPopupActive(void);
MODULE_SCOPE void TkWaylandMenuRedrawActive(void);

/*
 * Pointer/button management.
 * Scrolling support added: axis (wheel) handler and scroll state queries
 * for clipped menus.
 */
MODULE_SCOPE void TkWaylandMenuHandlePointerMotion(int x, int y);
MODULE_SCOPE void TkWaylandMenuHandlePointerButton(int x, int y,
                                   int button, int state);
MODULE_SCOPE void TkWaylandMenuHandlePointerAxis(int x, int y,
                                   double axisX, double axisY);
MODULE_SCOPE void TkWaylandMenuHandleEscape(void);

/* Scroll state - for menus clipped by window size */
MODULE_SCOPE int  TkWaylandMenuHandleScroll(int level, int delta);
MODULE_SCOPE int  TkWaylandMenuGetScrollInfo(int level,
                                   int *offsetPtr,
                                   int *contentHPtr,
                                   int *viewportHPtr);
MODULE_SCOPE int  TkWaylandMenuGetDepth(void);
MODULE_SCOPE void TkWaylandMenuPopToDepth(int depth);

/*
 * Minimum width of a toplevel with client-side (libdecor) decorations; see
 * ApplyPendingGeometry() in tkWaylandWm.c.
 */
#define TK_WAYLAND_CSD_MIN_WIDTH          180

#define TK_WAYLAND_MENU_SCROLL_ARROW_H     16
#define TK_WAYLAND_MENU_SCROLL_STEP        32
#define TK_WAYLAND_MENU_SCROLLBAR_WIDTH     6
#define TK_WAYLAND_MENU_SCROLL_EDGE_ZONE   22

/*
 * Returns and clears a one-shot flag set when the most recent button
 * press dismissed the menu stack via an outside click.  Whatever file
 * registers the GLFW mouse-button callback may call this to swallow that
 * click rather than also activating a widget underneath.
 */
MODULE_SCOPE int  TkWaylandMenuConsumeDismissClick(void);

/*
 * Additional menu functions for keyboard navigation.
 * These allow the key callback to route key events to the active menu
 * without involving IBus or normal focus.
 */
MODULE_SCOPE int TkWaylandMenuActive(void);
MODULE_SCOPE Tk_Window TkWaylandMenuGetTopmostWindow(void);

/*
 *----------------------------------------------------------------------
 *
 * Error Handling
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void TkWaylandErrorCallback(int error, const char *description);

/*
 *----------------------------------------------------------------------
 *
 * Xlib Emulation Layer
 *
 *	The following functions provide an Xlib-compatible API over the
 *	GLFW/NanoVG backend.  They are implemented in tkWaylandXlib.c.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE Window XCreateSimpleWindow(
    Display     *display,
    Window       parent,
    int          x,
    int          y,
    unsigned int width,
    unsigned int height,
    unsigned int border_width,
    unsigned long border,
    unsigned long background);

MODULE_SCOPE int XDestroySubwindows(Display *display, Window window);
MODULE_SCOPE int XMapRaised(Display *display, Window window);
MODULE_SCOPE int XMapSubwindows(Display *display, Window window);
MODULE_SCOPE int XUnmapSubwindows(Display *display, Window window);
MODULE_SCOPE int XCirculateSubwindowsUp(Display *display, Window window);
MODULE_SCOPE int XCirculateSubwindowsDown(Display *display, Window window);
MODULE_SCOPE int XRestackWindows(Display *display, Window *windows, int nwindows);

MODULE_SCOPE void XSetWMName(Display *display, Window window, XTextProperty *text_prop);
MODULE_SCOPE void XSetWMIconName(Display *display, Window window, XTextProperty *text_prop);

/*
 *----------------------------------------------------------------------
 *
 * Functions from the tkUnix source tree
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int Tktray_Init(Tcl_Interp *interp);
MODULE_SCOPE int SysNotify_Init(Tcl_Interp *interp);
MODULE_SCOPE int Portal_Init(Tcl_Interp *interp);
MODULE_SCOPE int Cups_Init(Tcl_Interp *interp);
MODULE_SCOPE int TkWaylandAccessibility_Init(Tcl_Interp *interp);
MODULE_SCOPE  void       Icu_Init(Tcl_Interp* interp);
void TkWaylandMenuInit(void);

/*
 *----------------------------------------------------------------------
 *
 * Support for clipping subwindows.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void tkWaylandDrawClipMask(TkWindow* winPtr,
					GLFWwindow* glfwWindow);
MODULE_SCOPE void tkWaylandInvalidateClipRects(TkWindow *winPtr);
MODULE_SCOPE void tkWaylandInvalidateClipRectsForTree(TkWindow *winPtr);
MODULE_SCOPE void TkWaylandExposeOverlapping(TkWindow *winPtr, int ox, int oy,
					     TkWindow *skipPtr, int rx, int ry,
					     int rw, int rh);
void updateClipRects(TkWindow* winPtr, GLFWwindow* glfwWindow);
/*
 *----------------------------------------------------------------------
 *
 * Stub functions which are not declared elsewhere.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void TkpSetCursor(Cursor cursor);

/*
 *----------------------------------------------------------------------
 *
 * Upper bound for the size of the feathering halo around an anti-aliased
 * shape.  NanoVG adds a 0.5 pixel halo around the floating point shape and
 * then adjusts the color of all pixels whose center is contained in the
 * expanded region.  But that can include pixels which are surprisingly
 * far from the floating point shape, especially when there is a very
 * sharp mitered join in a stroked path.  NanoVG does replace the miter
 * by a bevel if it is too sharp, but nonethless the bound is larger
 * than one would expect.
 *
 *----------------------------------------------------------------------
 */

#define AA_PAD 6

/*
 * eglMakeCurrent() is expensive in Mesa even when the context is already
 * current, so only call it when the context really changes.
 */

static inline void
TkWaylandMakeCurrent(GLFWwindow *window)
{
    if (glfwGetCurrentContext() != window) {
	glfwMakeContextCurrent(window);
    }
}

#endif /* _TkWaylandINT_H */

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * End:
 */
