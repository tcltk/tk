/*
 * tkWaylandDraw.c --
 *
 *	This file contains functions that draw to windows using Wayland,
 *	GLFW, and NanoVG. Many of these functions emulate Xlib functions
 *      for compatibility with Tk's traditional API.
 *
 * Copyright © 1995-1997 Sun Microsystems, Inc.
 * Copyright © 2026 Kevin Walzer
 *
 * See the file "license.terms" for information on usage and redistribution
 * of this file, and for a DISCLAIMER OF ALL WARRANTIES.
 *
 */

#include "tkInt.h"
#include "tkPort.h"
#include "tkWaylandInt.h"
#include <GLES3/gl3.h>
#include "nanovg.h"
#include <math.h>
#include <string.h>
#include <X11/Xutil.h>
#include "tkEntry.h"

#define radians(d) ((d) * (M_PI / 180.0))

/*
 * Minimal region representation for this Wayland port.
 *
 * `Region` is `struct _XRegion *`, but the public/dev X11 headers
 * included above only ever forward-declare that struct -- the real
 * body is private to libX11 and isn't installed anywhere this file can
 * see it. Since nothing outside this port's own region functions below
 * ever dereferences a Region, it's safe for this file to be the one
 * place that gives struct _XRegion a real body.
 *
 * ttk's only consumer of this (ttkLabel.c's TextDraw, for clipping
 * treeview/label cell text that overflows its cell) does XCreateRegion(),
 * exactly one XUnionRectWithRegion() with a single rect, then reads the
 * result back out via TkUnixSetXftClipRegion()/XClipBox(). A single
 * bounding-box rectangle is therefore all this needs to track -- no
 * general multi-rect region support required.
 */
struct _XRegion {
    XRectangle extents;
    int        valid;   /* 0 = empty region, 1 = extents holds a rect */
};

/*
 *----------------------------------------------------------------------
 *
 * Internal helpers
 *
 *----------------------------------------------------------------------
 */

/*
 *----------------------------------------------------------------------
 *
 * GetNVGFont --
 *
 *	Resolve a GC's font to an NVGcontext font id and pixel size.
 *	Falls back to the "sans" font registered during TkWaylandInitialize.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Sets the fontIdOut and fontSizeOut parameters with the resolved
 *	font identifier and size.
 *
 *----------------------------------------------------------------------
 */

static void
GetNVGFont(NVGcontext *vg, GC gc, int *fontIdOut, float *fontSizeOut)
{
    int   fid   = nvgFindFont(vg, "sans");
    float fsize = 12.0f;

    if (gc) {
        XGCValues v;
        if (TkWaylandGetGCValues(gc, GCFont, &v) && v.font != None) {
            Tk_Font     tkfont = (Tk_Font)(intptr_t)v.font;
            Tk_FontMetrics fm;
            if (tkfont) {
                Tk_GetFontMetrics(tkfont, &fm);
                if (fm.linespace > 0 && fm.linespace < 256)
                    fsize = (float)fm.linespace;

                const char *fname = Tk_NameOfFont(tkfont);
                if (fname) {
                    if (strstr(fname, "bold") || strstr(fname, "Bold")) {
                        int bid = nvgFindFont(vg, "sans-bold");
                        if (bid >= 0) fid = bid;
                    } else if (strstr(fname, "mono")   ||
                               strstr(fname, "Courier") ||
                               strstr(fname, "Fixed")) {
                        int mid = nvgFindFont(vg, "mono");
                        if (mid >= 0) fid = mid;
                    }
                }
            }
        }
    }

    if (fid < 0) fid = 0;
    *fontIdOut  = fid;
    *fontSizeOut = fsize;
}

/*
 *----------------------------------------------------------------------
 *
 * StippleTextColor --
 *
 *	Foreground color for text drawn with a stippled GC: the GC
 *	foreground with alpha scaled by the stipple density.
 *
 * Results:
 *	The stipple-weighted foreground color.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static NVGcolor
StippleTextColor(
    GC gc)
{
    NVGcolor c = TkWaylandPixelToNVG(((TkWaylandGC *)gc)->foreground);

    c.a *= TkWaylandStippleDensity(gc);
    return c;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawString --
 *
 *	Draw a string of characters using NanoVG text rendering.
 *	x, y are the X11 baseline position.
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders text at the specified position on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XDrawString(
    TCL_UNUSED(Display *),
    Drawable    drawable,
    GC          gc,
    int         x,
    int         y,
    const char *string,
    int         length)
{
    TkWaylandDrawingContext dc;
    int   fontId;
    float fontSize;
    char *buf;

    if (!string || length <= 0) return Success;

    /*
     * Stippled text is drawn exactly (pattern-filled glyph outlines)
     * by the font code; the glyph atlas used below can only scale the
     * alpha by the stipple density.  Delegate when the GC carries a
     * real Tk font to shape with.
     */
    if (TkWaylandGCStippleOrigin(gc, NULL, NULL)) {
	XGCValues v;
	if (TkWaylandGetGCValues(gc, GCFont, &v) && v.font != None) {
	    Tk_DrawChars(NULL, drawable, gc, (Tk_Font)(intptr_t)v.font,
			 string, length, x, y);
	    return Success;
	}
    }

    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    buf = (char *)Tcl_Alloc(length + 1);
    memcpy(buf, string, length);
    buf[length] = '\0';

    GetNVGFont(dc.vg, gc, &fontId, &fontSize);
    nvgFontFaceId(dc.vg, fontId);
    nvgFontSize(dc.vg, fontSize);
    nvgTextAlign(dc.vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);

    /* Foreground color is already set by TkWaylandBeginDraw via TkWaylandApplyGC. */
    if (TkWaylandStippleDensity(gc) < 1.0f) {
	nvgFillColor(dc.vg, StippleTextColor(gc));
    }
    nvgText(dc.vg, (float)x, (float)y, buf, NULL);

    Tcl_Free(buf);
    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawImageString --
 *
 *	Like XDrawString but fills the glyph background with the GC
 *	background color first ("opaque" text).  Used for selected
 *	listbox rows and other highlighted text.
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders text with background fill at the specified position.
 *
 *----------------------------------------------------------------------
 */

int
XDrawImageString(
    TCL_UNUSED(Display *),
    Drawable    drawable,
    GC          gc,
    int         x,
    int         y,
    const char *string,
    int         length)
{
    TkWaylandDrawingContext dc;
    int   fontId;
    float fontSize;
    float bounds[4];
    char *buf;
    Tk_Font stippleFont = NULL;

    if (!string || length <= 0) return Success;

    /* See XDrawString: stippled glyphs go through the font code. */
    if (TkWaylandGCStippleOrigin(gc, NULL, NULL)) {
	XGCValues v;
	if (TkWaylandGetGCValues(gc, GCFont, &v) && v.font != None) {
	    stippleFont = (Tk_Font)(intptr_t)v.font;
	}
    }

    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    buf = (char *)Tcl_Alloc(length + 1);
    memcpy(buf, string, length);
    buf[length] = '\0';

    GetNVGFont(dc.vg, gc, &fontId, &fontSize);
    nvgFontFaceId(dc.vg, fontId);
    nvgFontSize(dc.vg, fontSize);
    nvgTextAlign(dc.vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);

    /* Measure text extent so we can fill the background. */
    nvgTextBounds(dc.vg, (float)x, (float)y, buf, NULL, bounds);

    /* Fill background with GC background color. */
    {
        XGCValues v;
        if (TkWaylandGetGCValues(gc, GCBackground, &v)) {
            NVGcolor bg = TkWaylandPixelToNVG(v.background);
            nvgBeginPath(dc.vg);
            nvgRect(dc.vg, bounds[0], bounds[1],
                    bounds[2] - bounds[0], bounds[3] - bounds[1]);
            nvgFillColor(dc.vg, bg);
            nvgFill(dc.vg);
        }
    }

    if (stippleFont != NULL) {
	/* Background is filled above; draw exact stippled glyphs. */
	Tcl_Free(buf);
	TkWaylandEndDraw(&dc);
	Tk_DrawChars(NULL, drawable, gc, stippleFont, string, length, x, y);
	return Success;
    }

    /* Draw text in foreground color (restored by ApplyGC). */
    TkWaylandApplyGC(dc.vg, gc);
    nvgFontFaceId(dc.vg, fontId);
    nvgFontSize(dc.vg, fontSize);
    nvgTextAlign(dc.vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
    if (TkWaylandStippleDensity(gc) < 1.0f) {
	nvgFillColor(dc.vg, StippleTextColor(gc));
    }
    nvgText(dc.vg, (float)x, (float)y, buf, NULL);

    Tcl_Free(buf);
    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * AlignStroke --
 *
 *	X11 draws a line of odd width (or a thin line of width 0) through
 *	the centers of the pixels, so a 1-pixel line covers exactly one row
 *	or column of pixels.  NanoVG strokes the path itself, which at
 *	integer coordinates lies between two pixels and blurs a 1-pixel line
 *	over both.  Shift the path by half a pixel for such lines.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Translates the current NanoVG transform.
 *
 *----------------------------------------------------------------------
 */

static void
AlignStroke(
    NVGcontext *vg,
    GC gc)
{
    XGCValues v;
    int lineWidth = 0;

    if (gc && TkWaylandGetGCValues(gc, GCLineWidth, &v)) {
	lineWidth = v.line_width;
    }
    if (lineWidth <= 1 || (lineWidth & 1)) {
	nvgTranslate(vg, 0.5f, 0.5f);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * Stipple support --
 *
 *	X11 stippling: with fill_style FillStippled, only the pixels whose
 *	stipple bit is 1 are painted, in the GC foreground.  With
 *	FillOpaqueStippled the 0 bits are painted in the GC background.
 *	The stipple is anchored at (ts_x_origin, ts_y_origin) in drawable
 *	coordinates and repeats every width x height pixels, independent
 *	of the shape being drawn.
 *
 *	This is done with a repeating NanoVG image pattern built from the
 *	stipple pixmap's bitmap data (see TkWaylandGetStippleImage), the
 *	Wayland analogue of the CGPattern used on macOS.
 *
 *----------------------------------------------------------------------
 */

/*
 *----------------------------------------------------------------------
 *
 * StrokeBias --
 *
 *	The translation AlignStroke() applied to the transform, so the
 *	stipple origin can be corrected back to drawable pixels.
 *
 * Results:
 *	0.5 if AlignStroke() would shift the transform by half a pixel
 *	for this GC's line width, 0.0 otherwise.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static float
StrokeBias(
    GC gc)
{
    XGCValues v;
    int lineWidth = 0;

    if (gc && TkWaylandGetGCValues(gc, GCLineWidth, &v)) {
	lineWidth = v.line_width;
    }
    return (lineWidth <= 1 || (lineWidth & 1)) ? 0.5f : 0.0f;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGCStippleOrigin / TkWaylandStipplePaintAt / SetupStipple --
 *
 *	Build the paint for a stippled GC.  The pattern origin is given
 *	in the caller's current user space: shapes pass the GC's
 *	(ts_x_origin, ts_y_origin) (less the stroke bias), while rotated
 *	text passes that point transformed into text space, so the
 *	pattern stays anchored to the drawable while glyphs rotate.
 *	TkWaylandGCStippleOrigin only reports whether the GC is
 *	stippled (and where its origin is); PaintAt also requires a
 *	usable stipple image.
 *
 * Results:
 *	1 if gc is stippled and a usable stipple exists (paintPtr, bgPtr
 *	and opaquePtr are filled in), else 0 and the caller draws solid.
 *
 * Side effects:
 *	Fills the caller-supplied NVGpaint, NVGcolor, and int slots.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int
TkWaylandGCStippleOrigin(
    GC     gc,
    float *xPtr,
    float *yPtr)
{
    TkWaylandGC *gcPtr = (TkWaylandGC *)gc;

    if (gcPtr == NULL || (gcPtr->fill_style != FillStippled
	    && gcPtr->fill_style != FillOpaqueStippled)
	    || gcPtr->stipple == None
	    || !TkWaylandDrawableIsPixmap(gcPtr->stipple)) {
	return 0;
    }
    if (xPtr != NULL) {
	*xPtr = (float)gcPtr->ts_x_origin;
    }
    if (yPtr != NULL) {
	*yPtr = (float)gcPtr->ts_y_origin;
    }
    return 1;
}

MODULE_SCOPE int
TkWaylandStipplePaintAt(
    NVGcontext *vg,
    GC          gc,
    float       originX,
    float       originY,
    NVGpaint   *paintPtr,
    NVGcolor   *bgPtr,
    int        *opaquePtr)
{
    TkWaylandGC *gcPtr = (TkWaylandGC *)gc;
    TkWaylandPixmap *pm;
    NVGcolor fg;
    int image;

    if (!TkWaylandGCStippleOrigin(gc, NULL, NULL)) {
	return 0;
    }
    pm = TkWaylandPixmapFromPixmap(gcPtr->stipple);
    image = TkWaylandGetStippleImage(vg, pm);
    if (image <= 0) {
	return 0;
    }
    *paintPtr = nvgImagePattern(vg, originX, originY,
	    (float)pm->width, (float)pm->height, 0.0f, image, 1.0f);
    fg = TkWaylandPixelToNVG(gcPtr->foreground);
    paintPtr->innerColor = fg;	/* Tint the white mask with the foreground. */
    paintPtr->outerColor = fg;
    *bgPtr = TkWaylandPixelToNVG(gcPtr->background);
    *opaquePtr = (gcPtr->fill_style == FillOpaqueStippled);
    return 1;
}

static int
SetupStipple(
    NVGcontext *vg,
    GC          gc,
    float       bias,
    NVGpaint   *paintPtr,
    NVGcolor   *bgPtr,
    int        *opaquePtr)
{
    float originX, originY;

    if (!TkWaylandGCStippleOrigin(gc, &originX, &originY)) {
	return 0;
    }
    return TkWaylandStipplePaintAt(vg, gc, originX - bias, originY - bias,
	    paintPtr, bgPtr, opaquePtr);
}

/*
 *----------------------------------------------------------------------
 *
 * StippleFill / StippleStroke --
 *
 *	Fill or stroke the current NanoVG path with the GC's stipple.
 *
 * Results:
 *	1 if the path was painted, 0 if the GC is not stippled (the caller
 *	then does its ordinary nvgFill/nvgStroke).
 *
 * Side effects:
 *	Paints to the current NanoVG context, saving and restoring the
 *	context state around the stipple paint operations. For opaque
 *	stipples, also fills/strokes the gaps in the GC background first.
 *
 *----------------------------------------------------------------------
 */

static int
StippleFill(
    NVGcontext *vg,
    GC          gc)
{
    NVGpaint paint;
    NVGcolor bg;
    int opaque;

    if (!SetupStipple(vg, gc, 0.0f, &paint, &bg, &opaque)) {
	return 0;
    }
    nvgSave(vg);
    if (opaque) {
	nvgFillColor(vg, bg);
	nvgFill(vg);
    }
    nvgFillPaint(vg, paint);
    nvgFill(vg);
    nvgRestore(vg);
    return 1;
}

static int
StippleStroke(
    NVGcontext *vg,
    GC          gc)
{
    NVGpaint paint;
    NVGcolor bg;
    int opaque;

    if (!SetupStipple(vg, gc, StrokeBias(gc), &paint, &bg, &opaque)) {
	return 0;
    }
    nvgSave(vg);
    if (opaque) {
	nvgStrokeColor(vg, bg);
	nvgStroke(vg);
    }
    nvgStrokePaint(vg, paint);
    nvgStroke(vg);
    nvgRestore(vg);
    return 1;
}

/*
 *----------------------------------------------------------------------
 *
 * Dashed lines --
 *
 *	NanoVG strokes only solid paths, so LineOnOffDash and
 *	LineDoubleDash are done on the CPU: the polyline (arcs and
 *	ellipses are sampled first) is walked with the GC's dash pattern
 *	and each "on" run becomes one sub-path of a single nvgStroke, so
 *	caps and joins apply per dash.  LineDoubleDash first strokes the
 *	"off" runs in the GC background.  Stipples still apply, since
 *	StippleStroke only changes the paint.
 *
 *----------------------------------------------------------------------
 */

#define DASH_MAX 64

/*
 *----------------------------------------------------------------------
 *
 * IsDashed --
 *
 *	Check whether a GC uses one of X11's dashed line styles
 *	(LineOnOffDash or LineDoubleDash), which NanoVG cannot render
 *	directly and so must be emulated on the CPU.
 *
 * Results:
 *	1 if gc uses a dashed line style, 0 otherwise.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
IsDashed(
    GC gc)
{
    TkWaylandGC *g = (TkWaylandGC *)gc;

    return g != NULL && (g->line_style == LineOnOffDash
	    || g->line_style == LineDoubleDash);
}

/*
 *----------------------------------------------------------------------
 *
 * GetDashPattern --
 *
 *	Expand the GC's dash list into pat[] (even length, so "on"/"off"
 *	alternate), defaulting to {4, 4} like X11.  Returns the entry
 *	count and stores the normalised starting phase in *phasePtr.
 *
 * Results:
 *	The number of entries written to pat[], or 0 if the pattern has
 *	zero total length (unusable, caller should fall back to solid).
 *
 * Side effects:
 *	Fills pat[] with the expanded dash sequence and *phasePtr with
 *	the normalised starting phase.
 *
 *----------------------------------------------------------------------
 */

static int
GetDashPattern(
    GC     gc,
    float *pat,
    float *phasePtr)
{
    TkWaylandGC *g = (TkWaylandGC *)gc;
    int i, n = 0, count;
    float total = 0.0f, phase;

    if (g->dash_list == NULL || g->dash_count <= 0) {
	pat[0] = pat[1] = 4.0f;
	n = 2;
    } else {
	count = g->dash_count;
	if (count > DASH_MAX / 2) {
	    count = DASH_MAX / 2;
	}
	for (i = 0; i < count; i++) {
	    pat[n++] = (float)g->dash_list[i];
	}
	if (count & 1) {	/* Odd list: repeat so on/off swap. */
	    for (i = 0; i < count; i++) {
		pat[n++] = (float)g->dash_list[i];
	    }
	}
    }
    for (i = 0; i < n; i++) {
	total += pat[i];
    }
    if (total <= 0.0f) {
	return 0;
    }
    phase = fmodf((float)g->dash_offset, total);
    if (phase < 0.0f) {
	phase += total;
    }
    *phasePtr = phase;
    return n;
}

/*
 *----------------------------------------------------------------------
 *
 * DashRuns --
 *
 *	Append to the current NanoVG path the "on" (wantOn=1) or "off"
 *	(wantOn=0) runs of the polyline pts[0..n-1], closed or open.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Appends move-to and line-to operations to the current NanoVG
 *	path. The caller is responsible for stroking it.
 *
 *----------------------------------------------------------------------
 */

static void
DashRuns(
    NVGcontext  *vg,
    const float *pts,
    int          n,
    int          closed,
    const float *pat,
    int          npat,
    float        phase,
    int          wantOn)
{
    int idx = 0, seg, nseg, open = 0;
    float remaining;

    /* Advance to the dash containing the starting phase. */
    while (phase >= pat[idx]) {
	phase -= pat[idx];
	idx = (idx + 1) % npat;
    }
    remaining = pat[idx] - phase;

    nseg = closed ? n : n - 1;
    for (seg = 0; seg < nseg; seg++) {
	float x0 = pts[2 * seg], y0 = pts[2 * seg + 1];
	float x1 = pts[2 * ((seg + 1) % n)], y1 = pts[2 * ((seg + 1) % n) + 1];
	float dx = x1 - x0, dy = y1 - y0;
	float len = sqrtf(dx * dx + dy * dy), pos = 0.0f;

	if (len <= 0.0f) {
	    continue;
	}
	while (pos < len) {
	    float step = remaining < len - pos ? remaining : len - pos;
	    int on = !(idx & 1);

	    if (on == wantOn) {
		if (!open) {
		    nvgMoveTo(vg, x0 + dx * pos / len, y0 + dy * pos / len);
		    open = 1;
		}
		nvgLineTo(vg, x0 + dx * (pos + step) / len,
			y0 + dy * (pos + step) / len);
	    } else {
		open = 0;
	    }
	    pos += step;
	    remaining -= step;
	    if (remaining <= 0.0f) {
		idx = (idx + 1) % npat;
		remaining = pat[idx];
	    }
	}
    }
}

/*
 *----------------------------------------------------------------------
 *
 * StrokeDashed --
 *
 *	Stroke a polyline with the GC's dash pattern.  Returns 1 if drawn,
 *	0 if the pattern is unusable (caller falls back to a solid line).
 *
 * Results:
 *	1 if the polyline was drawn with the dash pattern, 0 if the
 *	pattern was unusable and the caller must stroke solid.
 *
 * Side effects:
 *	Paints the dashed polyline to the current NanoVG context. For
 *	LineDoubleDash, also strokes the gaps in the GC background.
 *
 *----------------------------------------------------------------------
 */

static int
StrokeDashed(
    NVGcontext  *vg,
    GC           gc,
    const float *pts,
    int          n,
    int          closed)
{
    float pat[DASH_MAX], phase;
    int npat = GetDashPattern(gc, pat, &phase);

    if (npat == 0 || n < 2) {
	return 0;
    }
    if (((TkWaylandGC *)gc)->line_style == LineDoubleDash) {
	nvgSave(vg);
	nvgBeginPath(vg);
	DashRuns(vg, pts, n, closed, pat, npat, phase, 0);
	nvgStrokeColor(vg, TkWaylandPixelToNVG(((TkWaylandGC *)gc)->background));
	nvgStroke(vg);
	nvgRestore(vg);
    }
    nvgBeginPath(vg);
    DashRuns(vg, pts, n, closed, pat, npat, phase, 1);
    if (!StippleStroke(vg, gc)) {
	nvgStroke(vg);
    }
    return 1;
}

/*
 *----------------------------------------------------------------------
 *
 * DashLines --
 *
 *	Resolve an XPoint array (interpreted according to mode,
 *	CoordModeOrigin or CoordModePrevious) into absolute drawable
 *	coordinates, then stroke it as a dashed polyline via
 *	StrokeDashed.
 *
 * Results:
 *	1 if the polyline was drawn with dashes, 0 if the GC's dash
 *	pattern is unusable, in which case the caller must draw the
 *	polyline solid itself.
 *
 * Side effects:
 *	Allocates and frees a temporary float coordinate buffer.
 *
 *----------------------------------------------------------------------
 */

static int
DashLines(
    NVGcontext *vg,
    GC          gc,
    XPoint     *points,
    int         npoints,
    int         mode)
{
    float *fp = (float *)Tcl_Alloc(sizeof(float) * 2 * (size_t)npoints);
    int i, px = points[0].x, py = points[0].y, rc;

    fp[0] = (float)px;
    fp[1] = (float)py;
    for (i = 1; i < npoints; i++) {
	if (mode == CoordModeOrigin) {
	    px = points[i].x;
	    py = points[i].y;
	} else {
	    px += points[i].x;
	    py += points[i].y;
	}
	fp[2 * i] = (float)px;
	fp[2 * i + 1] = (float)py;
    }
    rc = StrokeDashed(vg, gc, fp, npoints, 0);
    Tcl_Free(fp);
    return rc;
}

/*
 *----------------------------------------------------------------------
 *
 * DashRect --
 *
 *	Stroke a rectangle outline with the GC's dash pattern. The four
 *	corners are ordered to match X11's rectangle-outline rendering,
 *	which walks the outline starting at the top-left corner and
 *	proceeding clockwise.
 *
 * Results:
 *	1 if the rectangle was drawn with dashes, 0 if the GC's dash
 *	pattern is unusable, in which case the caller must stroke the
 *	rectangle solid itself.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
DashRect(
    NVGcontext *vg,
    GC          gc,
    float       x,
    float       y,
    float       w,
    float       h)
{
    /* X11 draws rectangle outlines starting top-left, clockwise. */
    float p[8] = { x, y, x + w, y, x + w, y + h, x, y + h };

    return StrokeDashed(vg, gc, p, 4, 1);
}

/*
 *----------------------------------------------------------------------
 *
 * DashArc --
 *
 *	Sample an X11 elliptical arc (X11 angle units: 1/64 degree,
 *	counter-clockwise with y up) into a polyline in drawable
 *	coordinates, then stroke it with the GC's dash pattern via
 *	StrokeDashed. The number of sample points scales with the arc's
 *	size so short arcs stay cheap and long arcs stay smooth, clamped
 *	to a sane range.
 *
 * Results:
 *	1 if the arc was drawn with dashes, 0 if the GC's dash pattern
 *	is unusable, in which case the caller must stroke the arc solid
 *	itself.
 *
 * Side effects:
 *	Allocates and frees a temporary float coordinate buffer.
 *
 *----------------------------------------------------------------------
 */

static int
DashArc(
    NVGcontext *vg,
    GC          gc,
    float       cx,
    float       cy,
    float       rx,
    float       ry,
    float       startAngle,
    float       endAngle)
{
    float da = endAngle - startAngle, *fp;
    int i, steps, rc;

    if (da > 2.0f * (float)M_PI) {
	da = 2.0f * (float)M_PI;
    } else if (da < -2.0f * (float)M_PI) {
	da = -2.0f * (float)M_PI;
    }
    steps = (int)ceilf(fabsf(da) * (rx > ry ? rx : ry) / 3.0f);
    if (steps < 8) {
	steps = 8;
    } else if (steps > 720) {
	steps = 720;
    }
    fp = (float *)Tcl_Alloc(sizeof(float) * 2 * (size_t)(steps + 1));
    for (i = 0; i <= steps; i++) {
	float a = startAngle + da * (float)i / (float)steps;

	fp[2 * i] = cx + rx * cosf(a);
	fp[2 * i + 1] = cy + ry * sinf(a);
    }
    rc = StrokeDashed(vg, gc, fp, steps + 1, 0);
    Tcl_Free(fp);
    return rc;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawPoint --
 *
 *	Draw a single point (filled 1×1 rectangle).
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders a single pixel at the specified coordinates.
 *
 *----------------------------------------------------------------------
 */

int
XDrawPoint(
    TCL_UNUSED(Display *),
    Drawable drawable,
    GC       gc,
    int      x,
    int      y)
{
    TkWaylandDrawingContext dc;
    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;
    nvgBeginPath(dc.vg);
    nvgRect(dc.vg, (float)x, (float)y, 1.0f, 1.0f);
    if (!StippleFill(dc.vg, gc)) {
        nvgFill(dc.vg);
    }
    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawPoints --
 *
 *	Draw multiple points.
 *
 * Results:
 *	Success on successful completion, BadDrawable or BadValue on failure.
 *
 * Side effects:
 *	Renders multiple pixels at the specified coordinates.
 *
 *----------------------------------------------------------------------
 */

int
XDrawPoints(
    TCL_UNUSED(Display *),
    Drawable  drawable,
    GC        gc,
    XPoint   *points,
    int       npoints,
    int       mode)
{
    TkWaylandDrawingContext dc;
    int i;

    if (!points || npoints <= 0) return BadValue;
    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    for (i = 0; i < npoints; i++) {
        float px = (float)points[i].x;
        float py = (float)points[i].y;
        if (mode == CoordModePrevious && i > 0) {
            px += points[i-1].x;
            py += points[i-1].y;
        }
        nvgBeginPath(dc.vg);
        nvgRect(dc.vg, px, py, 1.0f, 1.0f);
        if (!StippleFill(dc.vg, gc)) {
            nvgFill(dc.vg);
        }
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * DrawHorizOrVertDottedLine --
 *
 *	Draw a dotted line between two points using the NanoVG backend.
 *	Only horizontal and vertical lines are supported; diagonal
 *	lines are silently ignored (nothing is drawn). The dot pattern
 *	is a simple 1-pixel-on / 1-pixel-off alternation, offset by the
 *	GC's current dash offset.
 *
 * Results:
 *	Returns Success on success, or BadDrawable if the drawing
 *	context could not be initialized for the given drawable/GC.
 *
 * Side effects:
 *	Rendering occurs on the given drawable. The NanoVG drawing
 *	context is begun and ended within this function.
 *
 *----------------------------------------------------------------------
 */

static int
DrawHorizOrVertDottedLine(
    Display *display,
    Drawable drawable,
    GC gc,
    int x1,
    int y1,
    int x2,
    int y2)
{
    TkWaylandDrawingContext dc;
    TkWaylandGC *g = (TkWaylandGC *)gc;

    if (TkWaylandBeginDraw(drawable, gc, &dc) != TCL_OK) {
        return BadDrawable;
    }

    nvgBeginPath(dc.vg);

    if (y2 == y1) {					/* horizontal line */
	int x;
	float y = y1 + 0.5f;

	x1 += g->dash_offset;

	for (x = x1; x < x2; x += 2) {
	    /* Draw a point at the position (x, y) */
	    nvgMoveTo(dc.vg, x, y);
	    nvgLineTo(dc.vg, x + 1, y);
	}

        nvgStroke(dc.vg);
    } else if (x2 == x1) {				/* vertical line */
	int y;
	float x = x1 + 0.5f;

	y1 += g->dash_offset;

	for (y = y1; y < y2; y += 2) {
	    /* Draw a point at the position (x, y) */
	    nvgMoveTo(dc.vg, x, y);
	    nvgLineTo(dc.vg, x, y + 1);
	}

	nvgStroke(dc.vg);
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawLine --
 *
 *	Draw a line.
 *
 * Results:
 *	Success, or an error code.
 *
 * Side effects:
 *	Draws the line.
 *
 *----------------------------------------------------------------------
 */

int
XDrawLine(
    Display *display,
    Drawable drawable,
    GC gc,
    int x1,
    int y1,
    int x2,
    int y2)
{
    TkWaylandGC *g = (TkWaylandGC *)gc;

    if (g->line_style == LineOnOffDash && g->line_width == 1
	    && g->dash_list != NULL && g->dash_count == 2
	    && g->dash_list[0] == 1 && g->dash_list[1] == 1
	    && (y2 == y1 || x2 == x1)) {
	/* Horizontal or vertical dotted line: Use a special drawing function */

	return DrawHorizOrVertDottedLine(display, drawable, gc, x1, y1, x2, y2);
    } else {
	/* Generic case: Use the XDrawLines function */

	XPoint points[2];

	points[0].x = x1;
	points[0].y = y1;
	points[1].x = x2;
	points[1].y = y2;
	return XDrawLines(display, drawable, gc, points, 2, CoordModeOrigin);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawLines --
 *
 *	Draw connected line segments.
 *
 * Results:
 *	Success on successful completion, BadDrawable or BadValue on failure.
 *
 * Side effects:
 *	Renders connected line segments on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XDrawLines(
    TCL_UNUSED(Display *),
    Drawable drawable,
    GC       gc,
    XPoint  *points,
    int      npoints,
    int      mode)
{
    TkWaylandDrawingContext dc;
    int i;

    if (npoints < 2 || points == NULL) return BadValue;
    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    AlignStroke(dc.vg, gc);
    if (IsDashed(gc) && DashLines(dc.vg, gc, points, npoints, mode)) {
        TkWaylandEndDraw(&dc);
        return Success;
    }
    nvgBeginPath(dc.vg);
    int px = points[0].x, py = points[0].y;
    nvgMoveTo(dc.vg, px, py);

    for (i = 1; i < npoints; i++) {
        if (mode == CoordModeOrigin) {
            px = points[i].x;
            py = points[i].y;
        } else {
            /* Relative to the previous point. */
            px += points[i].x;
            py += points[i].y;
        }
        nvgLineTo(dc.vg, px, py);
    }
    if (!StippleStroke(dc.vg, gc)) {
        nvgStroke(dc.vg);
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawSegments --
 *
 *	Draw multiple unconnected line segments.
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders multiple unconnected line segments on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XDrawSegments(
    TCL_UNUSED(Display *),
    Drawable   drawable,
    GC         gc,
    XSegment  *segments,
    int        nsegments)
{
    TkWaylandDrawingContext dc;
    int i;

    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    AlignStroke(dc.vg, gc);
    for (i = 0; i < nsegments; i++) {
        if (IsDashed(gc)) {
            float p[4] = { (float)segments[i].x1, (float)segments[i].y1,
                           (float)segments[i].x2, (float)segments[i].y2 };
            if (StrokeDashed(dc.vg, gc, p, 2, 0)) {
                continue;
            }
        }
        nvgBeginPath(dc.vg);
        nvgMoveTo(dc.vg, segments[i].x1, segments[i].y1);
        nvgLineTo(dc.vg, segments[i].x2, segments[i].y2);
        if (!StippleStroke(dc.vg, gc)) {
            nvgStroke(dc.vg);
        }
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XFillPolygon --
 *
 *	Fill a polygon.
 *
 * Results:
 *	Success on successful completion, BadDrawable or BadValue on failure.
 *
 * Side effects:
 *	Renders a filled polygon on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XFillPolygon(
    TCL_UNUSED(Display *),
    Drawable drawable,
    GC       gc,
    XPoint  *points,
    int      npoints,
    TCL_UNUSED(int),   /* shape */
    int      mode)
{
    TkWaylandDrawingContext dc;
    XGCValues gcValues;
    int i;

    if (npoints < 3 || points == NULL) return BadValue;
    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    if (!TkWaylandGetGCValues(gc, GCFillRule, &gcValues))
        gcValues.fill_rule = WindingRule;

    nvgBeginPath(dc.vg);
    nvgMoveTo(dc.vg, points[0].x, points[0].y);

    for (i = 1; i < npoints; i++) {
        if (mode == CoordModeOrigin) {
            nvgLineTo(dc.vg, points[i].x, points[i].y);
        } else {
            nvgLineTo(dc.vg,
                      points[i-1].x + points[i].x,
                      points[i-1].y + points[i].y);
        }
    }
    nvgClosePath(dc.vg);

    if (gcValues.fill_rule == EvenOddRule)
        nvgPathWinding(dc.vg, NVG_HOLE);
    else
        nvgPathWinding(dc.vg, NVG_SOLID);

    if (!StippleFill(dc.vg, gc)) {
        nvgFill(dc.vg);
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawRectangle --
 *
 *	Draw a rectangle outline.
 *
 * Results:
 *	Success on successful completion, BadDrawable or BadValue on failure.
 *
 * Side effects:
 *	Renders a rectangle outline on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XDrawRectangle(
    TCL_UNUSED(Display *),
    Drawable     drawable,
    GC           gc,
    int          x, int y,
    unsigned int width,
    unsigned int height)
{
    TkWaylandDrawingContext dc;

    /* As on X11, a zero width or height draws a line. */
    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK) {
        return BadDrawable;
    }
    AlignStroke(dc.vg, gc);
    if (IsDashed(gc) && DashRect(dc.vg, gc, (float)x, (float)y,
            (float)width, (float)height)) {
        TkWaylandEndDraw(&dc);
        return Success;
    }
    nvgBeginPath(dc.vg);
    nvgRect(dc.vg, x, y, width, height);
    if (!StippleStroke(dc.vg, gc)) {
        nvgStroke(dc.vg);
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawRectangles --
 *
 *	Draw multiple rectangle outlines.
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders multiple rectangle outlines on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XDrawRectangles(
    TCL_UNUSED(Display *),
    Drawable     drawable,
    GC           gc,
    XRectangle  *rectArr,
    int          nRects)
{
    TkWaylandDrawingContext dc;
    int i;

    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    AlignStroke(dc.vg, gc);
    for (i = 0; i < nRects; i++) {
        if (IsDashed(gc) && DashRect(dc.vg, gc, (float)rectArr[i].x,
                (float)rectArr[i].y, (float)rectArr[i].width,
                (float)rectArr[i].height)) {
            continue;
        }
        nvgBeginPath(dc.vg);
        nvgRect(dc.vg, rectArr[i].x, rectArr[i].y,
                rectArr[i].width, rectArr[i].height);
        if (!StippleStroke(dc.vg, gc)) {
            nvgStroke(dc.vg);
        }
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XFillRectangles --
 *
 *	Fill multiple rectangles.
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders multiple filled rectangles on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XFillRectangles(
    Display *display,
    Drawable drawable,
    GC gc,
    XRectangle *rectangles,
    int nrectangles)
{
    TkWaylandDrawingContext dc;
    XGCValues v;
    NVGcolor color;
    int i;

    if (nrectangles < 1) return Success;

    /* Get color. */
    if (TkWaylandGetGCValues(gc, GCForeground, &v)) {
        color = TkWaylandPixelToNVG(v.foreground);
    } else {
	DEBUG_LOG("Failed to get color from gc - using white.\n");
        color = nvgRGB(255, 255, 255);
    }
    if (TkWaylandBeginDraw(drawable, gc, &dc) != TCL_OK) {
        return BadDrawable;
    }
    for (i = 0; i < nrectangles; i++) {
        nvgBeginPath(dc.vg);
        nvgRect(dc.vg,
                (float)rectangles[i].x,
                (float)rectangles[i].y,
                (float)rectangles[i].width,
                (float)rectangles[i].height);
	nvgFillColor(dc.vg, color);
	if (!StippleFill(dc.vg, gc)) {
	    nvgFill(dc.vg);
	}
    }
    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XFillRectangle --
 *
 *	Fill a rectangle.  Delegates to XFillRectangles.
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders a filled rectangle on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XFillRectangle(
    Display     *display,
    Drawable     d,
    GC           gc,
    int          x, int y,
    unsigned int width,
    unsigned int height)
{
    XRectangle rect;
    rect.x      = x;
    rect.y      = y;
    rect.width  = width;
    rect.height = height;

    /* Ensure width and height are at least 1. */
    if (width == 0) rect.width = 1;
    if (height == 0) rect.height = 1;

    return XFillRectangles(display, d, gc, &rect, 1);
}

/*
 *----------------------------------------------------------------------
 *
 * XClipBox --
 *
 *	Get bounding box of region.
 *
 * Results:
 *	1, with rect_return set to the region's bounding box (zeroed if
 *	the region is NULL or empty). Real Xlib returns a rect-vs-region
 *	shape flag here (Rectangle/Complex); since this port never tracks
 *	more than a bounding box to begin with, that distinction doesn't
 *	apply -- callers here (TkUnixSetXftClipRegion) only care about the
 *	rect.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

int
XClipBox(
    Region region,
    XRectangle *rect_return)
{
    if (rect_return == NULL) {
        return 0;
    }
    if (region != NULL && region->valid) {
        *rect_return = region->extents;
    } else {
        rect_return->x = rect_return->y = 0;
        rect_return->width = rect_return->height = 0;
    }
    return 1;
}

/*
 *----------------------------------------------------------------------
 *
 * XDestroyRegion --
 *
 *	Destroy a region allocated by XCreateRegion().
 *
 * Results:
 *	Always returns 0 (Success).
 *
 * Side effects:
 *	Frees region.
 *
 *----------------------------------------------------------------------
 */

int
XDestroyRegion(
    Region region)
{
    if (region != NULL) {
        Tcl_Free((char *)region);
    }
    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * XRectInRegion --
 *
 *	Tests whether a rectangle is inside a region. A region of this port
 *	is a single rectangle, its extents.
 *
 * Results:
 *	RectangleIn if the rectangle is inside the region, RectanglePart if
 *	it overlaps it, RectangleOut otherwise.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

int
XRectInRegion(
    Region region,
    int x, int y,
    unsigned int width, unsigned int height)
{
    long rx0, ry0, rx1, ry1;

    if (region == NULL || !region->valid || width == 0 || height == 0) {
	return RectangleOut;
    }
    rx0 = region->extents.x;
    ry0 = region->extents.y;
    rx1 = rx0 + region->extents.width;
    ry1 = ry0 + region->extents.height;
    if (x >= rx1 || y >= ry1 || (long) x + width <= rx0
	    || (long) y + height <= ry0) {
	return RectangleOut;
    }
    if (x >= rx0 && y >= ry0 && (long) x + width <= rx1
	    && (long) y + height <= ry1) {
	return RectangleIn;
    }
    return RectanglePart;
}

/*
 *----------------------------------------------------------------------
 *
 * XCreateRegion --
 *
 *	Create an empty region. See the struct _XRegion comment near the
 *	top of this file for why this port can define the struct body
 *	and allocate a real one here instead of returning NULL.
 *
 * Results:
 *	A newly allocated, empty Region. Caller must XDestroyRegion() it.
 *
 * Side effects:
 *	Allocates memory.
 *
 *----------------------------------------------------------------------
 */

Region
XCreateRegion(
    void)
{
    Region region = (Region)Tcl_Alloc(sizeof(struct _XRegion));

    region->extents.x = region->extents.y = 0;
    region->extents.width = region->extents.height = 0;
    region->valid = 0;
    return region;
}

/*
 *----------------------------------------------------------------------
 *
 * XUnionRectWithRegion --
 *
 *	Union a rectangle with a region, tracking only the resulting
 *	bounding box (see struct _XRegion comment near the top of this
 *	file). Handles srcRegion == dstRegion, which is how ttk's
 *	TextDraw() (ttkLabel.c) calls this -- union a single rect into a
 *	freshly created, still-empty region.
 *
 * Results:
 *	Always returns 1 (Success).
 *
 * Side effects:
 *	Updates dstRegion's extents/valid fields.
 *
 *----------------------------------------------------------------------
 */

int
XUnionRectWithRegion(
    XRectangle *rect,
    Region srcRegion,
    Region dstRegion)
{
    XRectangle r;
    int x0, y0, x1, y1;

    if (rect == NULL || dstRegion == NULL) {
        return 0;
    }
    r = *rect;

    if (srcRegion != NULL && srcRegion != dstRegion && srcRegion->valid) {
        x0 = (r.x < srcRegion->extents.x) ? r.x : srcRegion->extents.x;
        y0 = (r.y < srcRegion->extents.y) ? r.y : srcRegion->extents.y;
        x1 = (r.x + r.width > srcRegion->extents.x + srcRegion->extents.width)
                ? r.x + r.width
                : srcRegion->extents.x + srcRegion->extents.width;
        y1 = (r.y + r.height > srcRegion->extents.y + srcRegion->extents.height)
                ? r.y + r.height
                : srcRegion->extents.y + srcRegion->extents.height;
        r.x = x0; r.y = y0;
        r.width = x1 - x0; r.height = y1 - y0;
    }

    if (!dstRegion->valid) {
        dstRegion->extents = r;
    } else {
        x0 = (r.x < dstRegion->extents.x) ? r.x : dstRegion->extents.x;
        y0 = (r.y < dstRegion->extents.y) ? r.y : dstRegion->extents.y;
        x1 = (r.x + r.width > dstRegion->extents.x + dstRegion->extents.width)
                ? r.x + r.width
                : dstRegion->extents.x + dstRegion->extents.width;
        y1 = (r.y + r.height > dstRegion->extents.y + dstRegion->extents.height)
                ? r.y + r.height
                : dstRegion->extents.y + dstRegion->extents.height;
        dstRegion->extents.x = x0;
        dstRegion->extents.y = y0;
        dstRegion->extents.width = x1 - x0;
        dstRegion->extents.height = y1 - y0;
    }
    dstRegion->valid = 1;
    return 1;
}

/*
 *----------------------------------------------------------------------
 *
 * XSetRegion --
 *
 *	Set the clip region of a GC. A region of this port is a single
 *	rectangle, its extents (see struct _XRegion comment near the top of
 *	this file), so the clip is installed as one clip rectangle with a
 *	zero origin. An empty or NULL region clips everything out.
 *
 * Results:
 *	Always returns Success.
 *
 * Side effects:
 *	Changes the clip mask of gc.
 *
 *----------------------------------------------------------------------
 */

int
XSetRegion(
    Display *display,
    GC gc,
    Region region)
{
    XRectangle rect;

    if (gc == NULL) {
        return Success;
    }
    if (region != NULL && region->valid) {
        rect = region->extents;
    } else {
        rect.x = rect.y = 0;
        rect.width = rect.height = 0;
    }
    XSetClipRectangles(display, gc, 0, 0, &rect, 1, YXBanded);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XSubtractRegion --
 *
 *	Subtract region srb from region sra, storing the result in
 *	dr_return. Since a region of this port tracks only a bounding box,
 *	the result is the bounding box of the difference: if srb covers sra
 *	completely the result is empty; if srb spans sra's full width or
 *	height and overlaps it along one edge, sra is trimmed on that side;
 *	otherwise (no overlap, or srb punches a hole or corner that a single
 *	rectangle cannot express) the result is sra unchanged. The result is
 *	thus always a superset of the true difference, which is the safe
 *	direction for damage and clip regions. Handles dr_return being the
 *	same as sra or srb, as TkScrollWindow() does.
 *
 * Results:
 *	Always returns 1 (Success).
 *
 * Side effects:
 *	Updates dr_return's extents/valid fields.
 *
 *----------------------------------------------------------------------
 */

int
XSubtractRegion(
    Region sra,
    Region srb,
    Region dr_return)
{
    long ax0, ay0, ax1, ay1, bx0, by0, bx1, by1;
    XRectangle result;
    int valid;

    if (sra == NULL || dr_return == NULL) {
        return 0;
    }
    result = sra->extents;
    valid = sra->valid;

    if (valid && srb != NULL && srb->valid) {
        ax0 = sra->extents.x;
        ay0 = sra->extents.y;
        ax1 = ax0 + sra->extents.width;
        ay1 = ay0 + sra->extents.height;
        bx0 = srb->extents.x;
        by0 = srb->extents.y;
        bx1 = bx0 + srb->extents.width;
        by1 = by0 + srb->extents.height;

        if (bx0 < ax1 && bx1 > ax0 && by0 < ay1 && by1 > ay0) {
            int coversX = (bx0 <= ax0 && bx1 >= ax1);
            int coversY = (by0 <= ay0 && by1 >= ay1);

            if (coversX && coversY) {
                valid = 0;
            } else if (coversX) {
                if (by0 <= ay0) {
                    ay0 = by1;
                } else if (by1 >= ay1) {
                    ay1 = by0;
                }
            } else if (coversY) {
                if (bx0 <= ax0) {
                    ax0 = bx1;
                } else if (bx1 >= ax1) {
                    ax1 = bx0;
                }
            }
            if (valid) {
                result.x = (short)ax0;
                result.y = (short)ay0;
                result.width = (unsigned short)(ax1 - ax0);
                result.height = (unsigned short)(ay1 - ay0);
            }
        }
    }

    if (!valid) {
        result.x = result.y = 0;
        result.width = result.height = 0;
    }
    dr_return->extents = result;
    dr_return->valid = valid;
    return 1;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawArc --
 *
 *	Draw an arc outline.
 *
 * Results:
 *	Success on successful completion, BadDrawable or BadValue on failure.
 *
 * Side effects:
 *	Renders an arc outline on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XDrawArc(
    TCL_UNUSED(Display *),
    Drawable     drawable,
    GC           gc,
    int          x, int y,
    unsigned int width,
    unsigned int height,
    int          angle1,
    int          angle2)
{
    TkWaylandDrawingContext dc;
    float cx, cy, rx, ry, startAngle, endAngle;

    if (width == 0 || height == 0 || angle2 == 0) return BadValue;
    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    AlignStroke(dc.vg, gc);
    cx = x + width  / 2.0f;
    cy = y + height / 2.0f;
    rx = width  / 2.0f;
    ry = height / 2.0f;
    startAngle = -radians(angle1 / 64.0);
    endAngle   = -radians((angle1 + angle2) / 64.0);

    if (IsDashed(gc) && DashArc(dc.vg, gc, cx, cy, rx, ry,
            startAngle, endAngle)) {
        TkWaylandEndDraw(&dc);
        return Success;
    }

    nvgBeginPath(dc.vg);
    if (width == height) {
        nvgArc(dc.vg, cx, cy, rx, startAngle, endAngle,
                (angle2 > 0) ? NVG_CCW : NVG_CW);
    } else {
        nvgSave(dc.vg);
        nvgTranslate(dc.vg, cx, cy);
        nvgScale(dc.vg, 1.0f, ry / rx);
        nvgTranslate(dc.vg, -cx, -cy);
        nvgArc(dc.vg, cx, cy, rx, startAngle, endAngle,
                (angle2 > 0) ? NVG_CCW : NVG_CW);
        nvgRestore(dc.vg);
    }
    if (!StippleStroke(dc.vg, gc)) {
        nvgStroke(dc.vg);
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XDrawArcs --
 *
 *	Draw multiple arcs.
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders multiple arc outlines on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XDrawArcs(
    TCL_UNUSED(Display *),
    Drawable drawable,
    GC       gc,
    XArc    *arcArr,
    int      nArcs)
{
    TkWaylandDrawingContext dc;
    int i;

    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    AlignStroke(dc.vg, gc);
    for (i = 0; i < nArcs; i++) {
        float cx, cy, rx, ry, startAngle, endAngle;

        if (arcArr[i].width == 0 || arcArr[i].height == 0 ||
            arcArr[i].angle2 == 0) continue;

        cx = arcArr[i].x + arcArr[i].width  / 2.0f;
        cy = arcArr[i].y + arcArr[i].height / 2.0f;
        rx = arcArr[i].width  / 2.0f;
        ry = arcArr[i].height / 2.0f;
        startAngle = -radians(arcArr[i].angle1 / 64.0);
        endAngle   = -radians((arcArr[i].angle1 + arcArr[i].angle2) / 64.0);

        if (IsDashed(gc) && DashArc(dc.vg, gc, cx, cy, rx, ry,
                startAngle, endAngle)) {
            continue;
        }

        nvgBeginPath(dc.vg);
        if (arcArr[i].width == arcArr[i].height) {
            nvgArc(dc.vg, cx, cy, rx, startAngle, endAngle,
                (arcArr[i].angle2 > 0) ? NVG_CCW : NVG_CW);
        } else {
            nvgSave(dc.vg);
            nvgTranslate(dc.vg, cx, cy);
            nvgScale(dc.vg, 1.0f, ry / rx);
            nvgTranslate(dc.vg, -cx, -cy);
            nvgArc(dc.vg, cx, cy, rx, startAngle, endAngle,
                (arcArr[i].angle2 > 0) ? NVG_CCW : NVG_CW);
            nvgRestore(dc.vg);
        }
        if (!StippleStroke(dc.vg, gc)) {
            nvgStroke(dc.vg);
        }
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XFillArc --
 *
 *	Draw a filled arc (pie slice or chord).
 *
 * Results:
 *	Success on successful completion, BadDrawable or BadValue on failure.
 *
 * Side effects:
 *	Renders a filled arc on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XFillArc(
    TCL_UNUSED(Display *),
    Drawable     drawable,
    GC           gc,
    int          x, int y,
    unsigned int width,
    unsigned int height,
    int          angle1,
    int          angle2)
{
    TkWaylandDrawingContext dc;
    XGCValues gcValues;
    float cx, cy, rx, ry, startAngle, endAngle;

    if (width == 0 || height == 0 || angle2 == 0) return BadValue;
    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    if (!TkWaylandGetGCValues(gc, GCArcMode, &gcValues))
        gcValues.arc_mode = ArcPieSlice;

    cx = x + width  / 2.0f;
    cy = y + height / 2.0f;
    rx = width  / 2.0f;
    ry = height / 2.0f;
    startAngle = -radians(angle1 / 64.0);
    endAngle   = -radians((angle1 + angle2) / 64.0);

    nvgBeginPath(dc.vg);
    if (gcValues.arc_mode == ArcPieSlice)
        nvgMoveTo(dc.vg, cx, cy);

    if (width == height) {
        nvgArc(dc.vg, cx, cy, rx, startAngle, endAngle,
                (angle2 > 0) ? NVG_CCW : NVG_CW);
    } else {
        nvgSave(dc.vg);
        nvgTranslate(dc.vg, cx, cy);
        nvgScale(dc.vg, 1.0f, ry / rx);
        nvgTranslate(dc.vg, -cx, -cy);
        nvgArc(dc.vg, cx, cy, rx, startAngle, endAngle,
                (angle2 > 0) ? NVG_CCW : NVG_CW);
        nvgRestore(dc.vg);
    }

    if (gcValues.arc_mode == ArcPieSlice)
        nvgLineTo(dc.vg, cx, cy);

    nvgClosePath(dc.vg);
    if (!StippleFill(dc.vg, gc)) {
        nvgFill(dc.vg);
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XFillArcs --
 *
 *	Draw multiple filled arcs.
 *
 * Results:
 *	Success on successful completion, BadDrawable on failure.
 *
 * Side effects:
 *	Renders multiple filled arcs on the drawable.
 *
 *----------------------------------------------------------------------
 */

int
XFillArcs(
    TCL_UNUSED(Display *),
    Drawable drawable,
    GC       gc,
    XArc    *arcArr,
    int      nArcs)
{
    TkWaylandDrawingContext dc;
    XGCValues gcValues;
    int i;

    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK)
        return BadDrawable;

    if (!TkWaylandGetGCValues(gc, GCArcMode, &gcValues))
        gcValues.arc_mode = ArcPieSlice;

    for (i = 0; i < nArcs; i++) {
        float cx, cy, rx, ry, startAngle, endAngle;

        if (arcArr[i].width == 0 || arcArr[i].height == 0 ||
            arcArr[i].angle2 == 0) continue;

        cx = arcArr[i].x + arcArr[i].width  / 2.0f;
        cy = arcArr[i].y + arcArr[i].height / 2.0f;
        rx = arcArr[i].width  / 2.0f;
        ry = arcArr[i].height / 2.0f;
        startAngle = -radians(arcArr[i].angle1 / 64.0);
        endAngle   = -radians((arcArr[i].angle1 + arcArr[i].angle2) / 64.0);

        nvgBeginPath(dc.vg);
        if (gcValues.arc_mode == ArcPieSlice)
            nvgMoveTo(dc.vg, cx, cy);

        if (arcArr[i].width == arcArr[i].height) {
            nvgArc(dc.vg, cx, cy, rx, startAngle, endAngle,
                (arcArr[i].angle2 > 0) ? NVG_CCW : NVG_CW);
        } else {
            nvgSave(dc.vg);
            nvgTranslate(dc.vg, cx, cy);
            nvgScale(dc.vg, 1.0f, ry / rx);
            nvgTranslate(dc.vg, -cx, -cy);
            nvgArc(dc.vg, cx, cy, rx, startAngle, endAngle,
                (arcArr[i].angle2 > 0) ? NVG_CCW : NVG_CW);
            nvgRestore(dc.vg);
        }

        if (gcValues.arc_mode == ArcPieSlice)
            nvgLineTo(dc.vg, cx, cy);

        nvgClosePath(dc.vg);
        if (!StippleFill(dc.vg, gc)) {
            nvgFill(dc.vg);
        }
    }

    TkWaylandEndDraw(&dc);
    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * Tk_DrawHighlightBorder --
 *
 *	Draw the focus highlight ring around a widget.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Renders the focus highlight border on the drawable.
 *
 *----------------------------------------------------------------------
 */

void
Tk_DrawHighlightBorder(
    Tk_Window tkwin,
    GC        fgGC,
    GC        bgGC,
    int       highlightWidth,
    Drawable  drawable)
{
    if (highlightWidth <= 1) {
        TkDrawInsetFocusHighlight(tkwin, fgGC, 1, drawable, 0);
    } else {
        TkDrawInsetFocusHighlight(tkwin, bgGC, highlightWidth, drawable, 0);
        if (fgGC != bgGC) {
            TkDrawInsetFocusHighlight(tkwin, fgGC, highlightWidth - 1,
                                      drawable, 0);
        }
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkpDrawFrameEx --
 *
 *	Draw the rectangular frame area.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Renders the frame with the specified 3D border on the drawable.
 *
 *----------------------------------------------------------------------
 */

void
TkpDrawFrameEx(
    Tk_Window  tkwin,
    Drawable   drawable,
    Tk_3DBorder border,
    int        highlightWidth,
    int        borderWidth,
    int        relief)
{
    Tk_Fill3DRectangle(tkwin, drawable, border,
                       highlightWidth, highlightWidth,
                       Tk_Width(tkwin)  - 2 * highlightWidth,
                       Tk_Height(tkwin) - 2 * highlightWidth,
                       borderWidth, relief);
}

/*
 *--------------------------------------------------------------
 *
 * TkpDrawSpinboxButtons --
 *
 *      This procedure draws the buttons of a spinbox widget.  It overrides
 *      the generic spinbox button drawing code if the widget parameters
 *	are such that the native drawing is a good fit.
 *
 * Results:
 *      1 if it has drawn the buttons, 0 if not.
 *
 * Side effects:
 *      May draw the buttons into the drawable.
 *
 *--------------------------------------------------------------
 */

int
TkpDrawSpinboxButtons(
    Spinbox *sbPtr,
    Drawable drawable)
{
#define XPAD 1
    Tk_Window tkwin = sbPtr->entry.tkwin;
    Entry *entryPtr = (Entry *)sbPtr;
    int width = entryPtr->xWidth;
    int pad = XPAD + 1;

    /*
     * Only draw the arrow buttons if we have enough display space
     */
    if (width > 2*pad + 1) {
	int inset = entryPtr->inset - XPAD;
	int startx = Tk_Width(tkwin) - (width + inset);
	int height = (Tk_Height(tkwin) - 2*inset)/2;

	GC gc = entryPtr->textGC;
	TkWaylandDrawingContext dc;
	int arrowWidth = width - 2*pad;
	int arrowHeight, starty;
	int space = height - 2*pad;
	bool offset;

	Tk_Fill3DRectangle(tkwin, drawable, sbPtr->buttonBorder,
		startx, inset, width, height, 1,
		(sbPtr->selElement == SEL_BUTTONUP) ?
		TK_RELIEF_SUNKEN : TK_RELIEF_RAISED);
	Tk_Fill3DRectangle(tkwin, drawable, sbPtr->buttonBorder,
		startx, inset+height, width, height, 1,
		(sbPtr->selElement == SEL_BUTTONDOWN) ?
		TK_RELIEF_SUNKEN : TK_RELIEF_RAISED);

	if (TkWaylandBeginDraw(drawable, gc, &dc) != TCL_OK)
	    return 0;

	/*
	 * Ensure that the arrow width is odd to guarantee a sharp tip
	 */
	if ((arrowWidth & 1) == 0) {
	    arrowWidth++;
	}

	arrowHeight = (arrowWidth + 1) / 2;
	if (arrowHeight > space) {
	    arrowHeight = space;
	}

	space	= (space - arrowHeight) / 2;
	startx += pad;

	/*
	 * Draw the up arrow
	 */

	starty = inset + height - pad - space;
	offset = (sbPtr->selElement == SEL_BUTTONUP);

	nvgBeginPath(dc.vg);
	nvgMoveTo(dc.vg, startx + offset + 0.5f,
		starty - 1 + offset);
	nvgLineTo(dc.vg, startx + arrowWidth/2 + offset + 0.5f,
		starty - arrowHeight + offset);
	nvgLineTo(dc.vg, startx + arrowWidth - 1 + offset + 0.5f,
		starty -1 + offset);
	nvgClosePath(dc.vg);
	nvgFill(dc.vg);

	/*
	 * Draw the down arrow
	 */

	starty = inset + height + pad + space;
	offset = (sbPtr->selElement == SEL_BUTTONDOWN);

	nvgBeginPath(dc.vg);
	nvgMoveTo(dc.vg, startx + offset + 0.5f,
		starty + 1 + offset);
	nvgLineTo(dc.vg, startx + arrowWidth/2 + offset + 0.5f,
		starty + arrowHeight + offset);
	nvgLineTo(dc.vg, startx + arrowWidth - 1 + offset + 0.5f,
		starty + 1 + offset);
	nvgClosePath(dc.vg);
	nvgFill(dc.vg);

	TkWaylandEndDraw(&dc);

	return 1;
    } else {
	return 0;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * ScrollConsiderObscurer --
 *
 *	Helper for ScrollAddObscuredDamage.  obsPtr is a mapped window that
 *	lies above the scrolled window in the stacking order.  The blit in
 *	TkScrollWindow moves whatever is in the backing FBO, including
 *	obsPtr's pixels, so (1) the source area hidden under obsPtr has no
 *	valid content to move and its destination must be redrawn (what
 *	GraphicsExpose reports on X11), and (2) the destination area under
 *	obsPtr has had obsPtr's pixels overwritten, so obsPtr must repaint.
 *	All rectangles are in toplevel coordinates except the damage added
 *	to damageRgn, which is widget-local.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Adds any newly-revealed destination rectangle to damageRgn and
 *	re-exposes obsPtr for the pixels the blit overwrote.
 *
 *----------------------------------------------------------------------
 */

static void
ScrollConsiderObscurer(
    TkWindow *obsPtr,
    int ox, int oy,			/* obsPtr origin, toplevel coords. */
    int sx, int sy, int sw, int sh,	/* Source rect, toplevel coords. */
    int dx, int dy,
    int offX, int offY,		/* Scrolled window origin, toplevel coords. */
    Region damageRgn)
{
    int x0, y0, x1, y1;
    int ox1 = ox + Tk_Width(obsPtr), oy1 = oy + Tk_Height(obsPtr);
    XRectangle r;

    if (Tk_IsTopLevel(obsPtr) || !Tk_IsMapped(obsPtr)
	    || (obsPtr->flags & TK_ALREADY_DEAD)) {
	return;
    }

    /* Source pixels hidden under the obscurer. */

    x0 = (sx > ox) ? sx : ox;
    y0 = (sy > oy) ? sy : oy;
    x1 = (sx + sw < ox1) ? sx + sw : ox1;
    y1 = (sy + sh < oy1) ? sy + sh : oy1;
    if (x0 < x1 && y0 < y1) {
	r.x = (short)(x0 + dx - offX);
	r.y = (short)(y0 + dy - offY);
	r.width = (unsigned short)(x1 - x0);
	r.height = (unsigned short)(y1 - y0);
	XUnionRectWithRegion(&r, damageRgn, damageRgn);
    }

    /* Destination pixels under the obscurer, overwritten by the blit. */

    x0 = (sx + dx > ox) ? sx + dx : ox;
    y0 = (sy + dy > oy) ? sy + dy : oy;
    x1 = (sx + dx + sw < ox1) ? sx + dx + sw : ox1;
    y1 = (sy + dy + sh < oy1) ? sy + dy + sh : oy1;
    if (x0 < x1 && y0 < y1) {
	TkWaylandExposeOverlapping(obsPtr, ox, oy, NULL,
		x0, y0, x1 - x0, y1 - y0);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * ScrollAddObscuredDamage --
 *
 *	Add to damageRgn the destination of every part of the scroll source
 *	rectangle that is covered by a window above winPtr in the stacking
 *	order, and re-expose those windows where the blit overwrote them.
 *	The windows above winPtr are its mapped children plus the later
 *	siblings of winPtr and of each of its ancestors, which extends the
 *	rule updateClipRects uses to the whole ancestor chain.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Grows damageRgn with the widget-local destination of every hidden
 *	source region, and re-exposes every obscuring window whose pixels
 *	the blit overwrote.
 *
 *----------------------------------------------------------------------
 */

static void
ScrollAddObscuredDamage(
    TkWindow *winPtr,		/* The scrolled window. */
    int offX, int offY,		/* Its origin in toplevel coords. */
    int x, int y, int w, int h,	/* Widget-local source rect. */
    int dx, int dy,
    Region damageRgn)
{
    TkWindow *anc = winPtr, *sibPtr, *childPtr;
    int ax = offX, ay = offY;
    int sx = offX + x, sy = offY + y;

    for (childPtr = winPtr->childList; childPtr != NULL;
	    childPtr = childPtr->nextPtr) {
	ScrollConsiderObscurer(childPtr, offX + childPtr->changes.x,
		offY + childPtr->changes.y, sx, sy, w, h, dx, dy,
		offX, offY, damageRgn);
    }
    while (!Tk_IsTopLevel(anc) && anc->parentPtr != NULL) {
	int px = ax - anc->changes.x, py = ay - anc->changes.y;

	for (sibPtr = anc->nextPtr; sibPtr != NULL; sibPtr = sibPtr->nextPtr) {
	    ScrollConsiderObscurer(sibPtr, px + sibPtr->changes.x,
		    py + sibPtr->changes.y, sx, sy, w, h, dx, dy,
		    offX, offY, damageRgn);
	}
	ax = px;
	ay = py;
	anc = anc->parentPtr;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkScrollWindow --
 *
 *	Scroll a rectangular area of a window by copying the pixel
 *	content within the drawable's toplevel backing FBO, then
 *	reporting the newly-revealed strip as the damage region so Tk's
 *	generic display code redraws only that area.  Because the blit
 *	touches the backing FBO directly, it flushes any open batched
 *	frame first (see TkWaylandFlushOpenFrame in tkWaylandInit.c):
 *	queued drawing is not in the FBO until the frame is flushed.
 *
 * Results:
 *	Returns 1 (True) if the scroll was performed by copying pixels
 *	(so the caller should only redraw the region added to
 *	damageRgn); returns 0 (False) if the copy could not be done, so
 *	the caller must redraw the entire scrolled rectangle itself.
 *
 * Side effects:
 *	Copies pixel content within the drawable's backing store and
 *	fills in damageRgn with the region that still needs a fresh
 *	redraw.
 *
 *----------------------------------------------------------------------
 */

bool
TkScrollWindow(
    Tk_Window tkwin,
    TCL_UNUSED(GC),
    int       x, int y,
    int       width, int height,
    int       dx, int dy,
    Region  damageRgn)
{
    TkWindow  *childPtr = (TkWindow *)tkwin;
    TkWindow  *winPtr   = childPtr;
    float      offX = 0, offY = 0;
    XRectangle srcRect, dstRect;
    Region   coveredRgn;
    GLFWwindow *glfwWindow;
    NVGLUframebuffer *fb;
    GLuint scratchFbo = 0, scratchTex = 0;
    int fbX0, fbY0, fbX1, fbY1, fbW, fbH, fbDx, fbDy;
    int winFbWidth, winFbHeight;
    int srcGLY0, srcGLY1, dstGLY0, dstGLY1;
    float scale;

    if (width <= 0 || height <= 0 || (dx == 0 && dy == 0)) {
        return 0;
    }

    /*
     * Same walk TkWaylandBeginDraw does, to find the toplevel and this
     * widget's offset within it.
     */
    while (!Tk_IsTopLevel(winPtr)) {
        offX += winPtr->changes.x;
        offY += winPtr->changes.y;
        winPtr = winPtr->parentPtr;
    }
    /* The toplevel is below its menubar in the GLFW window. */
    offY += TkWaylandMenubarOffset(winPtr);

    if (!winPtr->privatePtr || !winPtr->privatePtr->fb) {
        return 0;               /* no backing store yet -- let caller redraw */
    }

    glfwWindow = winPtr->privatePtr->glfwWindow;
    fb         = winPtr->privatePtr->fb;

    /*
     * Direct FBO blit: flush any open frame first. Without this,
     * the blit would move the previous frame's pixels, and the
     * still-queued draws would then land on top of already-scrolled
     * content -- scrolled content drawn twice, shifted twice.
     * TkWaylandFlushOpenFrame() is a no-op when no frame is open.
     */
    TkWaylandFlushOpenFrame();
    glfwMakeContextCurrent(glfwWindow);
    glfwGetWindowContentScale(glfwWindow, &scale, NULL);
    glfwGetFramebufferSize(glfwWindow, &winFbWidth, &winFbHeight);

    /*
     * Convert widget-local logical coords to backing-store pixels,
     * computing each edge independently so rounding can't open a
     * seam between the blit rect and its own width/height.
     */
    fbX0 = (int)lroundf((offX + x) * scale);
    fbY0 = (int)lroundf((offY + y) * scale);
    fbX1 = (int)lroundf((offX + x + width)  * scale);
    fbY1 = (int)lroundf((offY + y + height) * scale);
    fbW  = fbX1 - fbX0;
    fbH  = fbY1 - fbY0;
    fbDx = (int)lroundf((offX + x + dx) * scale) - fbX0;
    fbDy = (int)lroundf((offY + y + dy) * scale) - fbY0;

    /*
     * Move the pixels within the toplevel's backing FBO. A direct
     * FBO->FBO blit with overlapping src/dst rects is undefined by the
     * GL spec (and for a scroll they normally do overlap), so
     * round-trip through a same-size scratch texture -- same
     * read-FBO/draw-FBO blit renderFBO() already uses, just targeting
     * an offscreen FBO instead of the default framebuffer.
     */
    {
        TkWindow *topPtr = winPtr;
        while (!Tk_IsTopLevel(topPtr)) topPtr = topPtr->parentPtr;
        if (topPtr->privatePtr->scrollScratchFBO == 0 ||
            topPtr->privatePtr->scrollScratchW < fbW ||
            topPtr->privatePtr->scrollScratchH < fbH) {
            if (topPtr->privatePtr->scrollScratchFBO) {
                glDeleteFramebuffers(1, &topPtr->privatePtr->scrollScratchFBO);
                glDeleteTextures(1, &topPtr->privatePtr->scrollScratchTex);
            }
            glGenTextures(1, &topPtr->privatePtr->scrollScratchTex);
            glBindTexture(GL_TEXTURE_2D, topPtr->privatePtr->scrollScratchTex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fbW, fbH, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &topPtr->privatePtr->scrollScratchFBO);
            topPtr->privatePtr->scrollScratchW = fbW;
            topPtr->privatePtr->scrollScratchH = fbH;
        } else {
            glBindTexture(GL_TEXTURE_2D, topPtr->privatePtr->scrollScratchTex);
        }
        scratchTex = topPtr->privatePtr->scrollScratchTex;
        scratchFbo = topPtr->privatePtr->scrollScratchFBO;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, scratchFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, scratchTex, 0);

    /*
     * NanoVG's own draw calls flip Tk's top-down (y=0 at top)
     * coordinates into GL's native bottom-up framebuffer space
     * internally, via the projection matrix set up in nvgBeginFrame --
     * see the same flip called out for the clip-rect vertex shader in
     * tkWaylandSubwindows.c's addClipRect(). glBlitFramebuffer is raw
     * GL and gets none of that, so do it by hand for the two touches
     * to the real backing store (the scratch texture has no such
     * convention to preserve, so it's left alone).
     */
    srcGLY0 = winFbHeight - fbY1;
    srcGLY1 = winFbHeight - fbY0;
    dstGLY0 = winFbHeight - (fbY1 + fbDy);
    dstGLY1 = winFbHeight - (fbY0 + fbDy);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb->fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scratchFbo);
    glBlitFramebuffer(fbX0, srcGLY0, fbX1, srcGLY1,
                       0, 0, fbW, fbH,
                       GL_COLOR_BUFFER_BIT, GL_NEAREST);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, scratchFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb->fbo);
    glBlitFramebuffer(0, 0, fbW, fbH,
                       fbX0 + fbDx, dstGLY0, fbX1 + fbDx, dstGLY1,
                       GL_COLOR_BUFFER_BIT, GL_NEAREST);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    /* Keep scratch FBO cached on toplevel - do not delete. */

    /*
     * This changes the backing store outside the normal
     * BeginDraw/EndDraw display-proc path, so nothing will otherwise
     * mark the toplevel dirty -- do that ourselves or the scrolled
     * content won't reach the screen until something else happens to
     * trigger a present.
     */
    {
        glfwTkInfo *infoPtr = glfwGetWindowUserPointer(glfwWindow);
        if (infoPtr) {
            infoPtr->flags |= TKWL_NEEDS_DISPLAY;
        }
    }

    /*
     * Report the newly-revealed strip -- source rect minus what the
     * shifted copy now covers -- in the same widget-local, unscaled
     * coordinates the caller passed in.
     */
    srcRect.x = (short)x;
    srcRect.y = (short)y;
    srcRect.width  = (unsigned short)width;
    srcRect.height = (unsigned short)height;

    dstRect = srcRect;
    dstRect.x = (short)(x + dx);
    dstRect.y = (short)(y + dy);

    coveredRgn = XCreateRegion();
    XUnionRectWithRegion(&dstRect, coveredRgn, coveredRgn);
    XUnionRectWithRegion(&srcRect, damageRgn, damageRgn);
    XSubtractRegion(damageRgn, coveredRgn, damageRgn);
    XDestroyRegion(coveredRgn);

    /*
     * This must come after XSubtractRegion: regions here are bounding boxes,
     * so the subtraction above would otherwise swallow this damage.
     */

    ScrollAddObscuredDamage(childPtr, (int)offX, (int)offY,
	    x, y, width, height, dx, dy, damageRgn);

    return 1;
}

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * coding: utf-8
 * End:
 */
