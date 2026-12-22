/*
 * tkWaylandSubwindows.c --
 *
 *	This module implements subwindow clipping regions for the Wayland port
 *	of Tk.  The implementation uses the OpenGL depth buffer associated with
 *	the backing store framebuffer of a toplevel window.
 *
 * Copyright © 2026 Marc Culler
 *
 * See the file "license.terms" for information on usage and redistribution of
 * this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

/* Debugging.
#define DEBUG_CHANNEL stdout
#define DEBUG_LABEL "subwindows"
*/

#include "tkInt.h"
#include "tkWaylandInt.h"

/*
 * The design of Tk takes advantage of a number of features provided by X11,
 * and expects these features to be replicated by any port to a different
 * windowing system.  One such feature is that X11 provides a clipping region
 * for each widget which masks the bounding box of any other widget displayed
 * inside of it.  This allows redrawing a widget without having to redraw all
 * of its descendents and siblings in the widget hierarchy.  While X11 and Tk
 * maintain independent hierarchies, Tk keeps its hierarchy in sync with the
 * X11 hierarchy.  (Tk adds a small amount of extra flexibility, allowing
 * a widget to be displayed inside of a sibling widget which is lower
 * in the stacking order.)
 *
 * Therefore, Tk assumes that any widget can be drawn at any time without
 * redrawing any other widget.  For example, a ttk::frame redraws itself
 * whenever a <Leave> or <Enter> event is received.  Without the clipping,
 * every <Leave> or <Enter> event would cause the ttk::frame to paint over all
 * of the widgets displayed inside of it with the background color of the
 * frame.
 *
 * This file contains an implementation of subwindow clipping regions for the
 * Wayland port of Tk.  The implementation uses the OpenGL depth buffer
 * associated to the backing store framebuffer of a toplevel.  (This requires
 * modifying nanoVG to ensure that an external framebuffer always has a depth
 * buffer.)  Before drawing any widget, rectangles corresponding to the
 * widget's clipping region are drawn at height z=-0.5 (depth 0.25), causing
 * them to have smaller depth than the plane z=0 (depth 0.5), where nanoVG
 * does all of its drawing.  The color buffer is disabled while drawing these
 * rectangles but the depth buffer is enabled, so every fragment inside a
 * clipping rectangle in the plane z=0 ends up above a fragment at a lower
 * depth.  Before calling nvgEndFrame the GL_LEQUAL depth test is enabled.
 * This causes every nanoVG fragment inside of a clipping rectangle * to be
 * discarded when the nanoVG fragment shader runs. (So this requires another
 * modification to nanoVG to prevent it from disabling the depth buffer
 * when drawing.)
 *
 * Each Tk window owns a VAO in the GL context of its toplevel window.  The
 * VAO manages a VBO that stores the vertices used to fill the rectangular
 * regions of the depth buffer corresponding to subwindows.  (Each rectangle is
 * triangulated with two triangles, described by 6 vertices in the VBO.)
 */

/*
 * The glsl shaders below are used to draw the clipping rectangles in the
 * plane z=-0.5. The vertex shader just transforms coordinates.  Since no
 * pixel color values are changed when drawing the clipping mask, the fragment
 * shader can be a no-op.  The framebuffer size is provided to the vertex
 * shader as a uniform value in location 0.
 */

static const char* clipVertexShader =
    "#version 300 es\n"
    "layout (location = 0) in vec2 aPos;\n"
    "uniform vec2 fbSize;\n"
    "void main() {\n"
    "   gl_Position = vec4((aPos.x / fbSize.x) * 2.0 - 1.0, \n"
    "                      1.0 - (aPos.y / fbSize.y) * 2.0, -0.5, 1.0);\n"
    "}\n";

static const char* clipFragmentShader =
    "#version 300 es\n"
    "precision highp float;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
        "fragColor = vec4((0.0, 0.0, 0.0, 0.0));\n"
    "}\n";

/*
 *----------------------------------------------------------------------
 *
 * createClipShaders --
 *
 *	Compiles and links the OpenGL shaders used to draw the clipping
 *	rectangles.  Also creates the vertex array and buffer objects for
 *	the window.  This function is called once per Tk window.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Allocates OpenGL resources associated with winPtr.
 *
 *----------------------------------------------------------------------
 */

void createClipShaders(TkWindow *winPtr) {
    TkWindow* toplevelPtr;
    if (!winPtr) return;
    if (winPtr->flags & TK_ALREADY_DEAD) return;
    if (!winPtr->privatePtr) return;
    for (toplevelPtr = winPtr; toplevelPtr && !Tk_IsTopLevel(toplevelPtr);
         toplevelPtr = toplevelPtr->parentPtr) {
        if (!toplevelPtr) return;
        if (toplevelPtr->flags & TK_ALREADY_DEAD) return;
        if (!toplevelPtr->parentPtr && !Tk_IsTopLevel(toplevelPtr)) return;
    }
    if (!toplevelPtr) return;
    if (toplevelPtr->flags & TK_ALREADY_DEAD) return;
    if (!toplevelPtr->privatePtr) return;
    if (!toplevelPtr->privatePtr->glfwWindow) return;
    if (toplevelPtr->wmInfoPtr == NULL) return;
    glfwMakeContextCurrent(toplevelPtr->privatePtr->glfwWindow);
    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(vs, 1, &clipVertexShader, NULL);
    /* Compile the vertex shader. */
    glCompileShader(vs);
#if 0 // activate to debug compilation of the vertex shader
    GLint vertCompileStatus = GL_FALSE;
    glGetShaderiv(vs, GL_COMPILE_STATUS, &vertCompileStatus);
    if (vertCompileStatus == GL_FALSE) {
	GLint logLength = 0;
	glGetShaderiv(vs, GL_INFO_LOG_LENGTH, &logLength);
	if (logLength > 0) {
	    char logBuffer[logLength];
	    glGetShaderInfoLog(vs, logLength, NULL, logBuffer);
	    printf("VERTEX SHADER COMPILE ERROR:\n%s\n", logBuffer);
	}
    }
#endif
    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(fs, 1, &clipFragmentShader, NULL);
    /* Compile the no-op fragment shader. */
    glCompileShader(fs);
#if 0 // activate to debug compilation of the fragment shader
    GLint fragCompileStatus = GL_FALSE;
    glGetShaderiv(fs, GL_COMPILE_STATUS, &fragCompileStatus);
    if (fragCompileStatus == GL_FALSE) {
        GLint logLength = 0;
	glGetShaderiv(fs, GL_INFO_LOG_LENGTH, &logLength);
	if (logLength > 0) {
	    char logBuffer[logLength];
	    glGetShaderInfoLog(fs, logLength, NULL, logBuffer);
	    printf("FRAGMENT SHADER COMPILE ERROR:\n%s\n", logBuffer);
	}
    }
#endif
    winPtr->privatePtr->clipShader = glCreateProgram();
    glAttachShader(winPtr->privatePtr->clipShader, vs);
    glAttachShader(winPtr->privatePtr->clipShader, fs);
    /* Link the shaders into a program.*/
    glLinkProgram(winPtr->privatePtr->clipShader);
#if 0 // activate to debug linking
    GLint linkStatus = GL_FALSE;
    glGetProgramiv(winPtr->privatePtr->clipShader,
		   GL_LINK_STATUS, &linkStatus);
    if (linkStatus == GL_FALSE) {
        GLint logLength = 0;
	glGetProgramiv(winPtr->privatePtr->clipShader,
		       GL_INFO_LOG_LENGTH, &logLength);
	if (logLength > 0) {
	    char logBuffer[logLength];
	    glGetProgramInfoLog(winPtr->privatePtr->clipShader,
				logLength, NULL, logBuffer);
	    printf("GLSL LINKER FAILURE:\n%s\n", logBuffer);
	} else {
	    printf("GLSL Linker failed, but no reason was provided.\n");
	}
    }
#endif
    /* The shaders can be deleted once the program is linked. */
    glDeleteShader(vs);
    glDetachShader(winPtr->privatePtr->clipShader, vs);
    glDeleteShader(fs);
    glDetachShader(winPtr->privatePtr->clipShader, fs);

    /* Save the location of the framebuffer size uniform. */
    winPtr->privatePtr->fbSizeUniform = glGetUniformLocation(
        winPtr->privatePtr->clipShader, "fbSize");

    /*
     * Create the vertex buffer.  Buffers and programs are shared by all of
     * our GL contexts, but vertex array objects are not, so the VAO belongs
     * to the GLFW window, not to the Tk window: see tkWaylandDrawClipMask.
     */

    glGenBuffers(1, &(winPtr->privatePtr->clipVBO));

    winPtr->privatePtr->clipDirty = 1;
    winPtr->privatePtr->scrollScratchFBO = 0;
    winPtr->privatePtr->scrollScratchTex = 0;
    winPtr->privatePtr->scrollScratchW = 0;
    winPtr->privatePtr->scrollScratchH = 0;
}

/*
 *----------------------------------------------------------------------
 *
 * tkWaylandInvalidateClipRects --
 *
 *	Marks the clipping rectangles for a window, its descendants, its
 *	ancestors, and its siblings and their descendants as dirty, forcing
 *	them to be recomputed before the next draw.  This should be called
 *	whenever the window's geometry or stacking order changes.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Sets the clipDirty flag on winPtr, its descendants, its ancestors,
 *	and its siblings and their descendants.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void tkWaylandInvalidateClipRectsForTree(TkWindow *winPtr);

MODULE_SCOPE void
tkWaylandInvalidateClipRects(TkWindow *winPtr)
{
    if (!winPtr) return;
    /* Descendants are clipped to winPtr, so their masks are stale too. */
    tkWaylandInvalidateClipRectsForTree(winPtr);
    TkWindow *parent = winPtr->parentPtr;
    while (parent) {
        if (parent->privatePtr) {
            parent->privatePtr->clipDirty = 1;
        }
        if (Tk_IsTopLevel(parent)) break;
        parent = parent->parentPtr;
    }
    /*
     * The siblings are clipped around winPtr, and so are their descendants,
     * which are clipped around the higher siblings of their ancestors.
     */
    if (winPtr->parentPtr) {
        for (TkWindow *sib = winPtr->parentPtr->childList; sib; sib = sib->nextPtr) {
            if (sib != winPtr) {
                tkWaylandInvalidateClipRectsForTree(sib);
            }
        }
    }
}

/*
 *----------------------------------------------------------------------
 *
 * tkWaylandInvalidateClipRectsForTree --
 *
 *	Marks the clipping rectangles for an entire subtree of windows as
 *	dirty, forcing them to be recomputed before the next draw.  This
 *	should be called when a major geometry change affects many windows.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Sets the clipDirty flag on winPtr and all of its descendants.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
tkWaylandInvalidateClipRectsForTree(TkWindow *winPtr)
{
    TkWindow *child;
    if (!winPtr) return;
    if (winPtr->flags & TK_ALREADY_DEAD) return;
    if (winPtr->privatePtr) winPtr->privatePtr->clipDirty = 1;
    for (child = winPtr->childList; child; ) {
        TkWindow *next = child->nextPtr;
        if (child->parentPtr == winPtr && !(child->flags & TK_ALREADY_DEAD)) {
            tkWaylandInvalidateClipRectsForTree(child);
        }
        child = next;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * getBounds --
 *
 *	Computes the absolute coordinates (in the toplevel's coordinate
 *	system) of a window, scaled by the content scale factor.
 *
 * Results:
 *	Returns a clipRect structure with x, y, w, h fields.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static inline clipRect
getBounds(
    TkWindow *winPtr,
    float scale)
{
    TkWindow *winPtr2 = winPtr;
    float x = 0, y = 0;
    /*
     * NULL-safe walk: the caller may hand us a window whose
     * ancestor chain no longer reaches a toplevel -- e.g. the
     * batched frame in tkWaylandInit.c flushes the clip mask of
     * a previous widget, and that widget may have been destroyed
     * between its EndDraw and this flush.  Walking past a NULL
     * parent dereferences NULL in Tk_IsTopLevel and segfaults
     * (this was the getBounds crash).  Stop at NULL and treat
     * the menubar offset as 0: the mask is then drawn for the
     * window's own bounds, which is the best we can do for a
     * window that is going away.
     */
    while (winPtr2 != NULL && !Tk_IsTopLevel(winPtr2)) {
        x += winPtr2->changes.x;
	y += winPtr2->changes.y;
	winPtr2 = winPtr2->parentPtr;
    }
    /* The toplevel is below its menubar in the GLFW window. */
    if (winPtr2 != NULL) {
        y += TkWaylandMenubarOffset(winPtr2);
    }
    return (clipRect) {
        .x = scale * x,
	.y = scale * y,
	.w = scale * Tk_Width(winPtr),
	.h = scale * Tk_Height(winPtr)};
}

/*
 *----------------------------------------------------------------------
 *
 * disjoint --
 *
 *	Determines whether two axis-aligned rectangles are disjoint.
 *
 * Results:
 *	Returns 1 (true) if the rectangles do not overlap, 0 (false) otherwise.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static bool disjoint(
    clipRect a,
    clipRect b)
{
    if (a.w <= 0 || a.h <= 0 || b.w <= 0 || b.h <= 0 ||
	a.x + a.w <= b.x || b.x + b.w <= a.x ||
	a.y + a.h <= b.y || b.y + b.h <= a.y) {
	return true;
    }
    return false;
}

/*
 *----------------------------------------------------------------------
 *
 * intersectRectWithRect --
 *
 *	Replaces the first clipRect by its intersection with the second.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Modifies the clipRect referenced by the first argument.
 *
 *----------------------------------------------------------------------
 */

void intersectRectWithRect(
    clipRect *rectPtr,
    clipRect rect)
{
    float xmaxFirst = rectPtr->x + rectPtr->w;
    float ymaxFirst = rectPtr->y + rectPtr->h;
    float xmaxSecond = rect.x + rect.w;
    float ymaxSecond = rect.y + rect.h;
    rectPtr->x = fmaxf(rectPtr->x, rect.x);
    rectPtr->y = fmaxf(rectPtr->y, rect.y);
    rectPtr->w = fminf(xmaxFirst, xmaxSecond) - rectPtr->x;
    rectPtr->h = fminf(ymaxFirst, ymaxSecond) - rectPtr->y;
}

/*
 *----------------------------------------------------------------------
 *
 * getVisibleBounds --
 *
 *	Like getBounds, but clipped to every ancestor up to the toplevel,
 *	which is the part of the window that can actually appear on screen.
 *
 * Results:
 *	The clipped rectangle; its width or height is 0 if nothing shows.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static clipRect
getVisibleBounds(
    TkWindow *winPtr,
    float scale)
{
    clipRect rect = getBounds(winPtr, scale);
    TkWindow *p;

    for (p = winPtr; p != NULL && !Tk_IsTopLevel(p) && p->parentPtr != NULL;
	    p = p->parentPtr) {
	intersectRectWithRect(&rect, getBounds(p->parentPtr, scale));
    }
    rect.w = fmaxf(rect.w, 0);
    rect.h = fmaxf(rect.h, 0);
    return rect;
}

/*
 *----------------------------------------------------------------------
 *
 * addClipRect --
 *
 *	Adds a clipping rectangle for a subwindow to the buffer of the
 *	parent window.  Reallocates the buffer if needed.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	May reallocate the clipRectBuffer; updates clipRectCount.
 *
 *----------------------------------------------------------------------
 */

static inline void
addClipRect(
    TkWindow* subwinPtr,
    TkWindow* winPtr,
    float scale)
{
    glfwData *data = winPtr->privatePtr;

    /*
     * Allocate a larger buffer if necessary.
     */
    if (data->clipRectCount >= data->clipRectBufferSize - 1) {
	DEBUG_LOG("    Reallocating clipRects for %s", Tk_PathName(winPtr));
        data->clipRectBufferSize *= 2;
        data->clipRectBuffer = (clipRect *)Tcl_Realloc(data->clipRectBuffer,
	    data->clipRectBufferSize * sizeof(clipRect));
    }
    /*
     * The vertex shader used when drawing the clipping rectangles
     * flips the y coordinate, so we should not do that here.  We
     * can use Tk coordinates with origin at the upper left corner.
     */
    int n = data->clipRectCount;
    data->clipRectBuffer[data->clipRectCount++] =
	    getVisibleBounds(subwinPtr, scale);
    DEBUG_LOG("    Adding clipRect for %s in %s: %.0fx%.0f+%.0f+%.0f",
	   Tk_PathName(subwinPtr), Tk_PathName(winPtr),
	   data->clipRectBuffer[n].w, data->clipRectBuffer[n].h,
	   data->clipRectBuffer[n].x, data->clipRectBuffer[n].y);
    /*
     * Record the container and the clipRect that will be used for the
     * subwindow when drawing the container in the private data of the
     * subwindow.
     */

    /*
     * Do not let a larger outer window overwrite a tighter container
     * already recorded for this subwindow.  For pack -in windows the
     * visual container is not the Tk parent.
     */
    {
        TkWindow *existing = TkWaylandGetContainer(subwinPtr);
        int keepExisting = 0;
        if (existing != NULL && existing != winPtr) {
            clipRect eb = getBounds(existing, scale);
            clipRect wb = getBounds(winPtr, scale);
            /* Existing container is inside (tighter than) this window. */
            if (eb.x >= wb.x && eb.y >= wb.y
                    && eb.x + eb.w <= wb.x + wb.w
                    && eb.y + eb.h <= wb.y + wb.h) {
                keepExisting = 1;
            }
        }
        if (!keepExisting) {
            subwinPtr->privatePtr->container = Tk_WindowId(winPtr);
            subwinPtr->privatePtr->containerRect = getBounds(subwinPtr, scale);
        }
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetContainer --
 *
 *	The window whose clipping rectangles include winPtr, as recorded by
 *	addClipRect.  It is looked up by its ID: it need not be the parent
 *	of winPtr (pack -in), so it can be destroyed before winPtr.
 *
 * Results:
 *	The container, or NULL if there is none or it was destroyed.
 *
 *----------------------------------------------------------------------
 */

TkWindow *
TkWaylandGetContainer(
    TkWindow *winPtr)
{
    if (winPtr->privatePtr == NULL || winPtr->privatePtr->container == None) {
	return NULL;
    }
    return (TkWindow *)Tk_IdToWindow(winPtr->display,
	    winPtr->privatePtr->container);
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandExposeOverlapping --
 *
 *	Queue an Expose for every mapped non-toplevel window in the subtree
 *	rooted at winPtr that overlaps the rectangle (rx, ry, rw, rh), which
 *	is given in toplevel coordinates.  (ox, oy) is winPtr's origin in the
 *	same coordinates.  The subtree rooted at skipPtr (a window that is
 *	going away) is ignored.  updateClipRects clips every child to its
 *	parent, so a subtree that misses the rectangle can be pruned.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Queues Expose events, each restricted to the overlapping part of the
 *	window.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandExposeOverlapping(
    TkWindow *winPtr,
    int ox, int oy,
    TkWindow *skipPtr,
    int rx, int ry, int rw, int rh)
{
    TkWindow *childPtr;
    int x0, y0, x1, y1, wx1, wy1;

    if (winPtr == NULL || winPtr == skipPtr
	    || (winPtr->flags & TK_ALREADY_DEAD)) {
	return;
    }
    wx1 = ox + Tk_Width(winPtr);
    wy1 = oy + Tk_Height(winPtr);
    x0 = (rx > ox) ? rx : ox;
    y0 = (ry > oy) ? ry : oy;
    x1 = (rx + rw < wx1) ? rx + rw : wx1;
    y1 = (ry + rh < wy1) ? ry + rh : wy1;
    if (x0 >= x1 || y0 >= y1) {
	return;
    }
    if (Tk_IsTopLevel(winPtr) || Tk_IsMapped(winPtr)) {
	TkWaylandQueueExposeEvent(winPtr, x0 - ox, y0 - oy,
		x1 - x0, y1 - y0);
    }
    for (childPtr = winPtr->childList; childPtr != NULL;
	    childPtr = childPtr->nextPtr) {
	if (childPtr->parentPtr == winPtr && !Tk_IsTopLevel(childPtr)
		&& Tk_IsMapped(childPtr)) {
	    TkWaylandExposeOverlapping(childPtr,
		    ox + childPtr->changes.x, oy + childPtr->changes.y,
		    skipPtr, rx, ry, rw, rh);
	}
    }
}

/*
 *----------------------------------------------------------------------
 *
 * updateClipRects --
 *
 *	Rebuilds the list of clipping rectangles for a window based on the
 *	current geometry of its mapped children and higher siblings.  The
 *	rectangles are stored in the window's private data and uploaded to
 *	the VBO.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Updates clipRectCount, clipRectBuffer, and the VBO contents.
 *
 *----------------------------------------------------------------------
 */

/*
 * Static helper function.
 * Subdivides a rectangle into two clockwise oriented triangles
 * and adds the 6 vertices of those triangles to a buffer of
 * vertices at the specified index. Returns the index of the
 * vertex following the last one, which was just added.
 *   0       1
 *    o-----o
 *    |    /|
 *    | 1 / |
 *    |  /  |
 *    | / 2 |
 *    |/    |
 *    o-----o
 *   2       3
 *
 */

typedef struct {float x; float y} vertex;
static inline int
appendVerticesForRect(
    clipRect rect,
    vertex *vertices,
    int n)
{
    /* Calculate the four bounds of the rectangles. */
    float xmin = rect.x;
    float xmax = rect.x + rect.w;
    float ymin = rect.y;
    float ymax = rect.y + rect.h;

    vertices[n++] = (vertex) {xmin, ymin};  /* 0 */
    vertices[n++] = (vertex) {xmax, ymin};  /* 1 */
    vertices[n++] = (vertex) {xmin, ymax};  /* 2 */

    vertices[n++] = (vertex) {xmin, ymax};  /* 2 */
    vertices[n++] = (vertex) {xmax, ymin};  /* 1 */
    vertices[n++] = (vertex) {xmax, ymax};  /* 3 */

    /* Return the updated vertex count */
    return n;
}

/*
 * Is the window viewable: it and all its ancestors up to the toplevel are
 * mapped?  A mapped window with an unmapped ancestor (such as an embedded
 * window of an unmapped text widget) is not drawn, so other windows are
 * not clipped around it.
 */

static int
WindowIsViewable(
    TkWindow *winPtr)
{
    for (; winPtr != NULL && !Tk_IsTopLevel(winPtr);
	    winPtr = winPtr->parentPtr) {
	if (!Tk_IsMapped(winPtr)) {
	    return 0;
	}
    }
    return 1;
}


/*
 * Is the window input-only (TKWP_INPUT_ONLY): not drawn, so other windows
 * are not clipped around it?
 */

static inline int
IsInputOnly(
    TkWindow *winPtr)
{
    return winPtr->privatePtr != NULL
	    && (winPtr->privatePtr->flags & TKWP_INPUT_ONLY);
}

/*
 *----------------------------------------------------------------------
 *
 * updateClipRects --
 *
 *	Rebuilds the list of clipping rectangles for a window based on the
 *	current geometry of its mapped children and higher siblings.  The
 *	rectangles are stored in the window's private data and uploaded to
 *	the VBO.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Updates clipRectCount, clipRectBuffer, and the VBO contents.
 *
 *----------------------------------------------------------------------
 */

void updateClipRects(
     TkWindow* winPtr,       /* The window to be updated. */
     GLFWwindow* glfwWindow) /* The glfwWindow for its toplevel. */
{
    DEBUG_LOG("    updateClipRects: %s", Tk_PathName(winPtr));
    float scale;
    glfwGetWindowContentScale(glfwWindow, &scale, NULL);
    int fbWidth, fbHeight;
    glfwGetFramebufferSize(glfwWindow, &fbWidth, &fbHeight);
    /* Reset the buffer. */
    winPtr->privatePtr->clipRectCount = 0;
    clipRect bounds = getBounds(winPtr, scale);
    clipRect effectiveBounds = bounds;

    /* Own extraRect (Tk_ClipDrawableToRect) */
    clipRect extraRect = winPtr->privatePtr->boundsRect;
    if (extraRect.w > 0 && extraRect.h > 0) {
        TkWindow *winPtr2 = winPtr;
        while (winPtr2 != NULL && !Tk_IsTopLevel(winPtr2)) {
            extraRect.x += winPtr2->changes.x;
            extraRect.y += winPtr2->changes.y;
            winPtr2 = winPtr2->parentPtr;
        }
        /* The toplevel is below its menubar in the GLFW window. */
        if (winPtr2 != NULL) {
            extraRect.y += TkWaylandMenubarOffset(winPtr2);
        }
        extraRect.x *= scale;
        extraRect.y *= scale;
        extraRect.w *= scale;
        extraRect.h *= scale;
        intersectRectWithRect(&effectiveBounds, extraRect);
    }

    /*
     * If the window is a non-toplevel child, clip to the bounds of its
     * logical Tk parent.  A window which lies entirely outside its parent
     * (such as an embedded window of a text widget on a line which is only
     * partially visible) is not drawn at all, as on X11.
     */
    int outsideParent = 0;
    if (!Tk_IsTopLevel(winPtr) && winPtr->parentPtr != NULL) {
        TkWindow *parentPtr = winPtr->parentPtr;
        clipRect parentBounds = getVisibleBounds(parentPtr, scale);
        if (Tk_IsMapped(parentPtr) && Tk_Width(parentPtr) > 1
                && Tk_Height(parentPtr) > 1 && bounds.w > 0 && bounds.h > 0
                && disjoint(bounds, parentBounds)) {
            outsideParent = 1;
        }
        intersectRectWithRect(&effectiveBounds, parentBounds);
    }

    /*
     * If the window is embedded (-container/-use), its visual container is
     * not its logical Tk parent -- an embedded window is itself a toplevel,
     * so the check above does not apply to it at all.  Tk_GetOtherWindow()
     * looks up the other half of a container/embedded pair when both
     * windows belong to this application, so use it to find the container
     * and clip to its bounds too.  (If the container lives in a different
     * application, Tk_GetOtherWindow() returns NULL and we have no way to
     * find its geometry, so no clipping against it is possible here.)
     */
    if (winPtr->flags & TK_EMBEDDED) {
        Tk_Window containerTkwin = Tk_GetOtherWindow((Tk_Window) winPtr);
        if (containerTkwin != NULL) {
            TkWindow *containerPtr = (TkWindow *) containerTkwin;
            clipRect containerBounds = getBounds(containerPtr, scale);
            DEBUG_LOG("    updateClipRects: %s is embedded, clipping to container %s",
                Tk_PathName(winPtr), Tk_PathName(containerPtr));
            intersectRectWithRect(&effectiveBounds, containerBounds);
        }
    }
    bounds = effectiveBounds;
    DEBUG_LOG("effectiveBounds for %s: %.0fx%.0f+%.0f+%.0f (fb %dx%d)",
        Tk_PathName(winPtr), bounds.w, bounds.h, bounds.x, bounds.y, fbWidth, fbHeight);
    if (outsideParent) {
	/* Clip everything away. */
	bounds = (clipRect) {.x = 0, .y = 0, .w = 0, .h = 0};
    } else if (bounds.w <= 0 || bounds.h <= 0) {
        DEBUG_LOG("COLLAPSED effectiveBounds for %s: %.0fx%.0f+%.0f+%.0f - using full bounds fallback",
            Tk_PathName(winPtr), effectiveBounds.w, effectiveBounds.h, effectiveBounds.x, effectiveBounds.y);
        bounds = getBounds(winPtr, scale);
    }
    /* Add clipRects for children that overlap the window. */
    for (TkWindow *childPtr = winPtr->childList;
	 childPtr != NULL;
	 childPtr = childPtr->nextPtr) {
	if (!Tk_IsMapped(childPtr) || IsInputOnly(childPtr)) {
	     DEBUG_LOG("    UpdateClipRects: Not clipping unmapped child %s",
		 Tk_PathName(childPtr));
	     continue;
	    }
	if (!disjoint(bounds, getVisibleBounds(childPtr, scale))) {
	    addClipRect(childPtr, winPtr, scale);
	} else {
	     DEBUG_LOG("    UpdateClipRects: Not clipping disjoint child %s",
		 Tk_PathName(childPtr));
	}
    }
    /*
     * Pack -in windows: a window can be visually inside this window
     * without being a Tk child of it. The children loop
     * above therefore never clips this window around it, so this
     * window's background can paint over it.  Scan the whole
     * toplevel subtree for mapped windows whose bounds are contained
     * in this window's bounds and which are not already Tk children
     * of it, and clip around them too.  Containment (not mere
     * overlap) is required so unrelated overlapping windows are not
     * clipped here; those are handled by the sibling loop below.
     */
    {
        TkWindow *topPtr = winPtr;
        while (topPtr != NULL && !Tk_IsTopLevel(topPtr)) {
            topPtr = topPtr->parentPtr;
        }
        if (topPtr != NULL) {
            /* Walk the toplevel subtree iteratively via recursion helper:
             * reuse childList traversal with an explicit stack-free
             * depth-first walk implemented as a nested function is not
             * possible in C89, so do a simple recursive scan by
             * calling a local lambda-equivalent: fall through to the
             * helper below via a static forward declaration is
             * avoided by inlining the walk with a small manual stack. */
            TkWindow *stack[256];
            int sp = 0;
            stack[sp++] = topPtr;
            while (sp > 0) {
                TkWindow *cur = stack[--sp];
                TkWindow *ch;
                for (ch = cur->childList; ch != NULL; ch = ch->nextPtr) {
                    if (sp < 256) stack[sp++] = ch;
                }
                if (cur == winPtr || cur == topPtr) continue;
                if (cur->parentPtr == winPtr) continue; /* already handled */
                /*
                 * Never clip an ancestor out of its descendant.  A child
                 * that exactly fills its parent (a scrollbar in a frame
                 * of the same size, a label in a status-bar frame) has
                 * bounds "contained" in the ancestor's bounds, and the
                 * containment test below is not strict, so without this
                 * the ancestor is masked out of the child's whole area
                 * and the child can never draw anything.
                 */
                {
                    TkWindow *anc;
                    int isAncestor = 0;

                    for (anc = winPtr->parentPtr; anc != NULL;
                            anc = anc->parentPtr) {
                        if (anc == cur) {
                            isAncestor = 1;
                            break;
                        }
                    }
                    if (isAncestor) continue;
                }
                if (Tk_IsTopLevel(cur) || !WindowIsViewable(cur)
                        || IsInputOnly(cur)) continue;
                {
                    clipRect cb = getVisibleBounds(cur, scale);
                    if (cb.x >= bounds.x && cb.y >= bounds.y
                            && cb.x + cb.w <= bounds.x + bounds.w
                            && cb.y + cb.h <= bounds.y + bounds.h
                            && !disjoint(bounds, cb)) {
                        addClipRect(cur, winPtr, scale);
                    }
                }
            }
        }
    }
    /*
     * Add clipRects for non-toplevel siblings higher in the stacking order
     * that overlap the window, both the siblings of the window itself and
     * those of each of its ancestors below the toplevel: a window placed
     * over the parent of a text widget hides that text widget too.
     */
    for (TkWindow *ancPtr = winPtr;
	 ancPtr != NULL && !Tk_IsTopLevel(ancPtr);
	 ancPtr = ancPtr->parentPtr) {
        for (TkWindow *sibPtr = ancPtr->nextPtr;
	     sibPtr != NULL;
	     sibPtr = sibPtr->nextPtr) {
	    if (!Tk_IsTopLevel(sibPtr) &&
		Tk_IsMapped(sibPtr) && !IsInputOnly(sibPtr) &&
		!disjoint(bounds, getVisibleBounds(sibPtr, scale))) {
	        addClipRect(sibPtr, winPtr, scale);
	    }
	}
    }

    /*
     * Create an array of vertices to be uploaded to the window's VBO.  We are
     * not using an EBO, which allows specifying just the vertex indices to
     * draw the triangles.  If we used an int EBO we would store 6 ints and 4
     * vertices (56 bytes) per rect, instead of 6 vertices (48 bytes).  So the
     * EBO is actually less efficient.  We could use short indices, but why
     * bother?
     *
     * We include 4 clipRects for clipping all drawing to the window bounds.
     */

    vertex vertices[6 * (winPtr->privatePtr->clipRectCount + 4)];
    int n = 0;

    /*
     * Add the vertices of all of the clipRects in the clipRect buffer
     * to the vertex array.
     */
    clipRect *clipRects = winPtr->privatePtr->clipRectBuffer;
    for (int i = 0; i < winPtr->privatePtr->clipRectCount; i++) {
	n = appendVerticesForRect(clipRects[i], vertices, n);
    }

    /* Generate 4 additional clipRects to clip all drawing to the bounds
     * rectangle, which has been intersected with the extra rectangle added by
     * TkClipDrawableToRect, if there was one.
     *
     *   (0,0) o ------------------------o
     *         |           top           |
     *         o--------o--------o-------o
     *         | left   | bounds | right |
     *         o--------o--------o-------o
     *         |          bottom         |
     *         o-------------------------o (fbWidth, fbHeight)
     *
     */
    clipRect top = (clipRect) {
	.x = 0, .y = 0, .w = fbWidth, .h = bounds.y};
    clipRect left = (clipRect) {
	.x = 0, .y = bounds.y, .w = bounds.x, .h = bounds.h};
    clipRect right = (clipRect) {
	.x = bounds.x + bounds.w, .y = bounds.y,
	.w = fbWidth - bounds.x - bounds.w, .h = bounds.h};
    clipRect bottom = (clipRect) {
	.x = 0, .y = bounds.y + bounds.h,
	.w = fbWidth, .h = fbHeight - bounds.y - bounds.h};
    /* Add the vertices of these 4 clipRects to the vertex array. */
    n = appendVerticesForRect(top, vertices, n);
    n = appendVerticesForRect(left, vertices, n);
    n = appendVerticesForRect(right, vertices, n);
    n = appendVerticesForRect(bottom, vertices, n);

    /* Upload the vertex array to the VBO. */
    glfwMakeContextCurrent(glfwWindow);
    glBindBuffer(GL_ARRAY_BUFFER, winPtr->privatePtr->clipVBO);
    glBufferData(GL_ARRAY_BUFFER, n * sizeof(vertex), (float*)vertices,
	GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

/*
 *----------------------------------------------------------------------
 *
 * tkWaylandDrawClipMask --
 *
 *	Draws the clipping mask for the given window into the depth buffer
 *	of the toplevel's framebuffer.  The mask consists of filled rectangles
 *	at depth 0.25, which occlude the nanoVG drawing plane at depth 0.5
 *	when GL_LEQUAL depth testing is used.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Modifies the depth buffer; the color buffer is untouched.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE
void tkWaylandDrawClipMask(
    TkWindow* winPtr,
    GLFWwindow* glfwWindow)
{
    if (winPtr->privatePtr && winPtr->privatePtr->clipDirty) {
        updateClipRects(winPtr, glfwWindow);
        winPtr->privatePtr->clipDirty = 0;
    }
    DEBUG_LOG("Drawing ClipMask for %s with %d clipRects",
	   Tk_PathName(winPtr), winPtr->privatePtr->clipRectCount + 4);
    glfwTkInfo *infoPtr = glfwGetWindowUserPointer(glfwWindow);
    /* Bind the backing store framebuffer for this glfwWindow. */
    nvgluBindFramebuffer(infoPtr->winPtr->privatePtr->fb);
    /* Enable drawing to the depth buffer. */
    glDepthMask(GL_TRUE);
    /*
     * Clear all depths to 0.5, which is where nanoVG draws.  We need to do
     * this even if there are no clipRects because there may be detritis left
     * in the buffer from a previous draw.  Note that clearing the entire
     * buffer is faster than just clearing the bounding rectangle of this
     * widget.  Note also that clearing the entire buffer cannot affect
     * drawing any other widget, because every draw reconstructs the entire
     * depth buffer.
     */
    glClearDepthf(0.5f);
    glClear(GL_DEPTH_BUFFER_BIT);
    /* Get the framebuffer size to save in the fbSize uniform. */
    int fbWidth;
    int fbHeight;
    glfwGetFramebufferSize(glfwWindow, &fbWidth, &fbHeight);
    /* Don't change any colors. */
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    /* Clipping rectangles are drawn at z = -0.5, i.e. depth 0.25 */
    glUseProgram(winPtr->privatePtr->clipShader);
    glUniform2f(winPtr->privatePtr->fbSizeUniform,
		(float)fbWidth, (float)fbHeight);
    /*
     * A Tk window can move to another toplevel ("wm manage", "wm forget"),
     * so bind its buffer to the VAO of the context we are drawing in now.
     */

    if (infoPtr->clipVAO == 0) {
	glGenVertexArrays(1, &infoPtr->clipVAO);
    }
    glBindVertexArray(infoPtr->clipVAO);
    glBindBuffer(GL_ARRAY_BUFFER, winPtr->privatePtr->clipVBO);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    /*
     * 6 vertices per rect (two triangles, no EBO) -- matches exactly what
     * updateClipRects allocates and uploads (vertices[6 * (clipRectCount +
     * 4)]).
     */
    glDrawArrays(GL_TRIANGLES, 0, 6 * (winPtr->privatePtr->clipRectCount + 4));
    /* Restore defaults. */
    glBindVertexArray(0);
    glUseProgram(0);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * End:
 */
