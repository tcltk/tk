/*
 * tkWaylandImage.c --
 *
 *      Image handling for Wayland backend using NanoVG.
 *      Provides conversion between Tk images and NanoVG images,
 *      and implements Xlib-compatible image functions for Wayland.
 *
 *
 * Copyright © 1995-1997 Sun Microsystems, Inc.
 * Copyright © 2001-2009 Apple Inc.
 * Copyright © 2005-2009 Daniel A. Steffen <das@users.sourceforge.net>
 * Copyright © 2017-2021 Marc Culler.
 * Copyright © 2026 Kevin Walzer
 *
 * See the file "license.terms" for information on usage and redistribution
 * of this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

#include "tkInt.h"
#include "tkPort.h"
#include "tkImgPhoto.h"
#include "tkColor.h"
#include "tkWaylandInt.h"
#include <GLES3/gl3.h>
#include <GLES3/gl3ext.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#define NANOVG_GLES3
#include "nanovg_gl_utils.h"

#ifdef XDestroyImage
#undef XDestroyImage
#endif

/*
 * Deferred image deletion lives in tkWaylandInit.c; also declare it in
 * tkWaylandInt.h.
 */
MODULE_SCOPE void       TkWaylandDeferImageDelete(NVGcontext *vg, int id);

/* Forward declarations for XImage function pointers. */
static int              DestroyImage(XImage *imagePtr);
static unsigned long    ImageGetPixel(XImage *image, int x, int y);
static int              PutPixel(XImage *image, int x, int y, unsigned long pixel);


/*
 *----------------------------------------------------------------------
 *
 * DestroyImage --
 *
 *      Releases the memory associated with an XImage structure and its
 *      associated pixel data. Both the structure and the data are freed.
 *
 * Results:
 *      Always returns 0 (success).
 *
 * Side effects:
 *      Deallocates the image structure and data.
 *
 *----------------------------------------------------------------------
 */

static int
DestroyImage(
    XImage *imagePtr)
{
    if (imagePtr) {
        if (imagePtr->data) {
            Tcl_Free(imagePtr->data);
        }
        Tcl_Free((char *)imagePtr);
    }
    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * XDestroyImage --
 *
 *      Exported wrapper for DestroyImage to maintain Xlib compatibility layer.
 *
 * Results:
 *      Always returns 0 (success).
 *
 * Side effects:
 *      Frees heap memory via DestroyImage.
 *
 *----------------------------------------------------------------------
 */

int
XDestroyImage(
    XImage *image)
{
    return DestroyImage(image);
}

/*
 *----------------------------------------------------------------------
 *
 * ImageGetPixel --
 *
 *      Extracts a single pixel from the XImage buffer. Maps from the internal
 *      32-bit layout into a standard color pixel layout.
 *
 * Results:
 *      Returns the 32-bit pixel value.
 *
 * Side effects:
 *      None.
 *
 *----------------------------------------------------------------------
 */

static unsigned long
ImageGetPixel(
    XImage *image,
    int x, int y)
{
    unsigned char *srcPtr;
    size_t rowOff, colOff;

    if (!image || !image->data || x < 0 || y < 0
            || x >= image->width || y >= image->height) {
        return 0;
    }
    /* Overflow-safe offset calc */
    rowOff = (size_t)y * (size_t)image->bytes_per_line;
    colOff = (size_t)x * (size_t)image->bits_per_pixel / 8;
    if (rowOff + colOff >= (size_t)image->bytes_per_line * (size_t)image->height) {
        return 0;
    }
    srcPtr = (unsigned char *)image->data + rowOff + colOff;

    switch (image->bits_per_pixel) {
    case 32:
    case 24:
        /*
         * As on X11, the pixel 0xRRGGBB is stored in the LSBFirst byte
         * order of the image: blue, green, red (and alpha).  The generic
         * code (e.g. the canvas "image" command) reads the bytes directly
         * and decodes them with the masks of the visual.
         */
        return ((unsigned long)srcPtr[2] << 16)
             | ((unsigned long)srcPtr[1] << 8)
             |  (unsigned long)srcPtr[0];
    case 16:
        return (unsigned long)(*(unsigned short *)srcPtr);
    case 8:
        return srcPtr[0];
    case 1:
        return (srcPtr[0] & (1u << (x & 7))) ? 1 : 0;
    }
    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * PutPixel --
 *
 *      Writes a single pixel color value directly into the XImage memory buffer.
 *
 * Results:
 *      Always returns 0.
 *
 * Side effects:
 *      Modifies the raw data buffer of the target XImage.
 *
 *----------------------------------------------------------------------
 */

static int
PutPixel(
    XImage *image,
    int x, int y,
    unsigned long pixel)
{
    unsigned char *destPtr;
    size_t rowOff, colOff, need;

    if (!image || !image->data || x < 0 || y < 0
            || x >= image->width || y >= image->height) {
        return 0;
    }
    rowOff = (size_t)y * (size_t)image->bytes_per_line;
    colOff = (size_t)x * (size_t)image->bits_per_pixel / 8;
    need = (image->bits_per_pixel + 7) / 8;
    if (rowOff + colOff + need > (size_t)image->bytes_per_line * (size_t)image->height) {
        return 0;
    }
    destPtr = (unsigned char *)image->data + rowOff + colOff;

    switch (image->bits_per_pixel) {
    case 32:
        /* LSBFirst 0xRRGGBB, see ImageGetPixel. */
        destPtr[0] = (unsigned char)(pixel & 0xFF);         /* B */
        destPtr[1] = (unsigned char)((pixel >> 8)  & 0xFF); /* G */
        destPtr[2] = (unsigned char)((pixel >> 16) & 0xFF); /* R */
        destPtr[3] = 0xFF;
        break;
    case 24:
        destPtr[0] = (unsigned char)(pixel & 0xFF);
        destPtr[1] = (unsigned char)((pixel >> 8)  & 0xFF);
        destPtr[2] = (unsigned char)((pixel >> 16) & 0xFF);
        break;
    case 16:
        (*(unsigned short*)destPtr) = (unsigned short)pixel;
        break;
    case 8:
        *destPtr = (unsigned char) pixel;
        break;
    case 1: {
        unsigned char mask = (1u << (x & 7));
        if (pixel) {
            *destPtr |= mask;
        } else {
            *destPtr &= ~mask;
        }
        break;
    }
    }
    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * XCreateImage --
 *
 *      Allocates storage for a new XImage mirroring the Windows API
 *      implementation context.
 *
 * Results:
 *      Returns a newly allocated XImage.
 *
 * Side effects:
 *      Allocates memory for the XImage structure.
 *
 *----------------------------------------------------------------------
 */

XImage *
XCreateImage(
         TCL_UNUSED(Display *), /* display */
         TCL_UNUSED(Visual *), /* visual */
         unsigned int depth,
         int format,
         int offset,
         char *data,
         unsigned int width,
         unsigned int height,
         int bitmap_pad,
         int bytes_per_line)
{
    XImage* imagePtr;

    if (bitmap_pad <= 0) {
        bitmap_pad = 32;
    }
    imagePtr = (XImage*)Tcl_Alloc(sizeof(XImage));
    memset(imagePtr, 0, sizeof(XImage));

    imagePtr->width = width;
    imagePtr->height = height;
    imagePtr->xoffset = offset;
    imagePtr->format = format;
    imagePtr->data = data;
    imagePtr->byte_order = LSBFirst;
    imagePtr->bitmap_unit = 8;
    imagePtr->bitmap_bit_order = LSBFirst;
    imagePtr->bitmap_pad = bitmap_pad;
    imagePtr->bits_per_pixel = depth ? depth : 1;
    imagePtr->depth = depth;

    if (bytes_per_line) {
        imagePtr->bytes_per_line = bytes_per_line;
    } else {
        int unit = bitmap_pad / 8;
        if (unit <= 0) unit = 4;
        /* Standard Xlib formula: ((w*depth + pad-1)/pad) * unit */
        size_t bpl = ((size_t)depth * width + (size_t)bitmap_pad - 1)
                   / (size_t)bitmap_pad * (size_t)unit;
        if (bpl > (size_t)INT_MAX) bpl = INT_MAX;
        imagePtr->bytes_per_line = (int)bpl;
    }

    imagePtr->red_mask = 0xFF0000;
    imagePtr->green_mask = 0x00FF00;
    imagePtr->blue_mask = 0x0000FF;

    /* Bind internal function interfaces. */
    imagePtr->f.put_pixel = PutPixel;
    imagePtr->f.get_pixel = ImageGetPixel;
    imagePtr->f.destroy_image = DestroyImage;
    imagePtr->f.create_image = NULL;
    imagePtr->f.sub_image = NULL;
    imagePtr->f.add_pixel = NULL;

    return imagePtr;
}

/*
 *----------------------------------------------------------------------
 *
 * _XInitImageFuncPtrs --
 *
 *      Initializes the function pointers inside an XImage structure
 *      so the generic Tk framework knows how to manipulate it.
 *
 * Results:
 *      Returns 0 (standard Xlib convention for successful init).
 *
 * Side effects:
 *      Binds the image function hooks to our custom backend logic.
 *
 *----------------------------------------------------------------------
 */

int
_XInitImageFuncPtrs(
    XImage *image)
{
    if (image == NULL) {
        return -1;
    }
    image->f.destroy_image = DestroyImage;
    image->f.get_pixel     = ImageGetPixel;
    image->f.put_pixel     = PutPixel;
    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * TkpPutRGBAImage --
 *
 *      Accepts a raw image container from Tk, extracts the requested
 *      sub-region, converts pixel formats from Tk's XImage layout to
 *      native NanoVG RGBA, and draws it using NanoVG.
 *
 * Results:
 *      Returns 0 on success, TCL_ERROR on failure.
 *
 * Side effects:
 *      Draws the target image block onto the drawable surface. The
 *      temporary NanoVG texture is released through
 *      TkWaylandDeferImageDelete(), after the frame that draws it has
 *      been ended or cancelled.
 *
 *----------------------------------------------------------------------
 */

int
TkpPutRGBAImage(
                TCL_UNUSED(Display *), /* display */
                Drawable drawable,
                GC gc,
                XImage* image,
                int src_x,
                int src_y,
                int dst_x,
                int dst_y,
                unsigned int width,
                unsigned int height)
{
    TkWaylandDrawingContext dc;
    int imageId;
    NVGpaint imgPaint;
    size_t numPixels;
    unsigned char *rgbaData = NULL;

    if (!image || !image->data) {
        return 0;
    }

    /*
     * Validate source coordinates and size against image bounds to prevent
     * buffer overreads. All checks unsigned to avoid -1 -> huge unsigned wrap.
     */
    if (src_x < 0 || src_y < 0
            || image->width <= 0 || image->height <= 0
            || width == 0 || height == 0
            || width  > (unsigned int)image->width
            || height > (unsigned int)image->height
            || (unsigned int)src_x > (unsigned int)image->width  - width
            || (unsigned int)src_y > (unsigned int)image->height - height) {
        return TCL_ERROR;
    }
    if (width > (unsigned int)INT_MAX || height > (unsigned int)INT_MAX) {
        return TCL_ERROR;
    }
    if (image->bits_per_pixel != 32 && image->bits_per_pixel != 24) {
        return TCL_ERROR;
    }
    if ((size_t)image->bytes_per_line < (size_t)image->width * image->bits_per_pixel / 8) {
        return TCL_ERROR;
    }

    if (TkWaylandBeginDraw(drawable, gc, &dc) != TCL_OK) {
        return TCL_ERROR;
    }
    if (gc) {
        TkWaylandApplyGC(dc.vg, gc);
    }

    numPixels = (size_t)width * (size_t)height;
    if (numPixels > SIZE_MAX / 4) {
        TkWaylandEndDraw(&dc);
        return TCL_ERROR;
    }
    rgbaData = Tcl_Alloc(numPixels * 4);
    if (!rgbaData) {
        TkWaylandEndDraw(&dc);
        return TCL_ERROR;
    }

    /* Extract sub-region and map Tk XImage (RGBA) to NanoVG RGBA. */
    for (unsigned int j = 0; j < height; j++) {
        unsigned char *src_ptr = (unsigned char*)image->data
                               + (size_t)(src_y + j) * image->bytes_per_line
                               + (size_t)src_x * (image->bits_per_pixel / 8);
        unsigned char *dst_ptr = rgbaData + (size_t)j * width * 4;

        if (image->bits_per_pixel == 32) {
            memcpy(dst_ptr, src_ptr, (size_t)width * 4);
        } else { /* 24 -> 32 opaque */
            for (unsigned int i = 0; i < width; i++) {
                dst_ptr[i*4+0] = src_ptr[i*3+0];
                dst_ptr[i*4+1] = src_ptr[i*3+1];
                dst_ptr[i*4+2] = src_ptr[i*3+2];
                dst_ptr[i*4+3] = 0xFF;
            }
        }
    }

    /* Create the texture atlas inside the active GLES NanoVG context. */
    imageId = nvgCreateImageRGBA(dc.vg, width, height, NVG_IMAGE_NEAREST, rgbaData);
    Tcl_Free(rgbaData);

    if (imageId <= 0) {
        TkWaylandEndDraw(&dc);
        return TCL_ERROR;
    }

    /* Construct the texture pattern brush positioned relative to destination offsets. */
    imgPaint = nvgImagePattern(dc.vg, (float)dst_x, (float)dst_y,
                                (float)width, (float)height, 0.0f, imageId, 1.0f);

    /* Draw the texture path onto the active canvas window. */
    nvgBeginPath(dc.vg);
    nvgRect(dc.vg, (float)dst_x, (float)dst_y, (float)width, (float)height);
    nvgFillPaint(dc.vg, imgPaint);
    nvgFill(dc.vg);

    /*
     * As in XCopyPlane: nvgFill() only queues the draw, it doesn't
     * touch the GPU. The texture must stay alive until the frame has
     * been ended (nvgEndFrame()) or cancelled. TkWaylandFlushOpenFrame()
     * has early returns that do neither, so deleting here could free a
     * texture a queued draw still references (drawn black). Defer the
     * deletion; it happens right after the frame is ended or cancelled.
	 *
     * Defer BEFORE EndDraw/Flush: DrainPendingImages() runs inside
     * those calls, right after nvgEndFrame()/nvgCancelFrame().
     * Deferring afterwards left the entry pending into the next
     * redraw, where an unrelated drain (e.g. a pixmap EndDraw)
     * could delete the texture -- possibly a reused NanoVG image
     * id -- while a queued window frame still referenced it,
     * drawing the image black.
     */
    TkWaylandDeferImageDelete(dc.vg, imageId);
    TkWaylandEndDraw(&dc);

    /*
     * Do NOT flush the open frame here. The deferred delete above is
     * drained whenever the frame is eventually ended or cancelled
     * (widget change, present, safety valve), so the texture stays
     * alive as long as the queued draw needs it. Flushing here split
     * a widget's redraw into two frames at the image, and drawing
     * queued after the image (e.g. the disabled-button stipple) then
     * landed in a later frame than the image itself and did not
     * composite over it.
     */

    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * XGetImage --
 *
 *      Copies layout surface pixels back from the GPU to CPU memory storage
 *      via glReadPixels. Emulates standard Xlib fallback behaviors.
 *
 * Results:
 *      Returns a newly allocated XImage container, or NULL on absolute failure.
 *
 * Side effects:
 *      Allocates memory for a new XImage structure and its pixel buffer data.
 *
 *----------------------------------------------------------------------
 */

XImage*
XGetImage(
    Display *display,
    Drawable drawable,
    int x, int y,
    unsigned int width,
    unsigned int height,
    TCL_UNUSED(unsigned long), /*  plane_mask */
    TCL_UNUSED(int)) /* format */
{
    TkWaylandDrawingContext dc;
    XImage *imagePtr;
    size_t bpl, size;

    if (width == 0 || height == 0
            || width > (unsigned int)INT_MAX
            || height > (unsigned int)INT_MAX) {
        return NULL;
    }

    /* Check if this is a depth-1 pixmap with bitmapData. */
    if (TkWaylandDrawableIsPixmap(drawable)) {
        TkWaylandPixmap *pixmapPtr = TkWaylandPixmapFromPixmap(drawable);
        if (pixmapPtr && pixmapPtr->isBitmap && pixmapPtr->bitmapData) {
            /* Create a 1-bit XImage from the bitmap data. */
            imagePtr = XCreateImage(display, NULL, 1, XYPixmap, 0, NULL,
                                   width, height, 8, 0);
            if (!imagePtr) {
                return NULL;
            }

            bpl = imagePtr->bytes_per_line;
            size = bpl * height;
            imagePtr->data = (char *)Tcl_Alloc(size);
            memset(imagePtr->data, 0, size);

            /* Copy the requested region from bitmapData. */
            int srcBytesPerLine = pixmapPtr->bitmapBytesPerLine;
            unsigned char *srcData = pixmapPtr->bitmapData;

            for (unsigned int j = 0; j < height; j++) {
                int srcRow = y + j;
                if (srcRow < 0 || srcRow >= pixmapPtr->height) {
                    continue; /* Row stays zeroed. */
                }

                unsigned char *srcRowPtr = srcData + (size_t)srcRow * srcBytesPerLine;
                unsigned char *dstRow = (unsigned char *)imagePtr->data + j * bpl;

                for (unsigned int i = 0; i < width; i++) {
                    int srcCol = x + i;
                    if (srcCol < 0 || srcCol >= pixmapPtr->width) {
                        continue;
                    }

                    int byteIndex = srcCol / 8;
                    int bitIndex = srcCol % 8; /* LSB first */
                    int bit = (srcRowPtr[byteIndex] & (1 << bitIndex)) ? 1 : 0;

                    if (bit) {
                        int dstByteIndex = i / 8;
                        int dstBitIndex = i % 8;
                        dstRow[dstByteIndex] |= (1 << dstBitIndex);
                    }
                }
            }

            _XInitImageFuncPtrs(imagePtr);
            return imagePtr;
        }
    }

    /*
     * Otherwise read the pixels from the framebuffer: the backing store of
     * the toplevel containing the window, or the framebuffer of the pixmap.
     * The pixels are stored in the format of the visual (0xRRGGBB), which
     * the callers (generic code) decode with XGetPixel and the masks of
     * the visual.
     */
    imagePtr = XCreateImage(display, NULL, 32, ZPixmap, 0, NULL, width, height, 32, 0);
    if (!imagePtr) {
        return NULL;
    }

    bpl = imagePtr->bytes_per_line;
    size = bpl * height;
    imagePtr->data = (char *)Tcl_Alloc(size);
    memset(imagePtr->data, 0, size);
    _XInitImageFuncPtrs(imagePtr);

    GLFWwindow *glfwWindow = NULL;
    NVGLUframebuffer *fb = NULL;
    int fbW = 0, fbH = 0;
    float scale = 1.0f;
    int left = x, top = y;	/* In window coordinates. */

    if (TkWaylandDrawableIsPixmap(drawable)) {
        TkWaylandPixmap *pixmapPtr = TkWaylandPixmapFromDrawable(drawable);
        if (pixmapPtr) {
            glfwWindow = pixmapPtr->glfwWindow;
            fb = pixmapPtr->fb;
            fbW = pixmapPtr->width;
            fbH = pixmapPtr->height;
        }
    } else {
        TkWindow *winPtr = TkWaylandTkWindowFromDrawable(drawable);
        while (winPtr && !Tk_IsTopLevel(winPtr)) {
            left += winPtr->changes.x;
            top += winPtr->changes.y;
            winPtr = winPtr->parentPtr;
        }
        /* The toplevel is below its menubar in the GLFW window. */
        top += TkWaylandMenubarOffset(winPtr);
        if (winPtr && winPtr->privatePtr && Tk_Width(winPtr) > 0) {
            glfwWindow = winPtr->privatePtr->glfwWindow;
            fb = winPtr->privatePtr->fb;
            if (glfwWindow) {
                glfwGetFramebufferSize(glfwWindow, &fbW, &fbH);
                scale = (float)fbW / Tk_Width(winPtr);
            }
        }
    }

    if (glfwWindow && fb && fbW > 0 && fbH > 0) {
        /* The rectangle in framebuffer pixels, clipped to it. */
        int x0 = (int)(left * scale), y0 = (int)(top * scale);
        int x1 = (int)ceilf((left + (int)width) * scale);
        int y1 = (int)ceilf((top + (int)height) * scale);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > fbW) x1 = fbW;
        if (y1 > fbH) y1 = fbH;

        if (x1 > x0 && y1 > y0) {
            int rw = x1 - x0, rh = y1 - y0;
            unsigned char *glBuffer = Tcl_Alloc((size_t)rw * rh * 4);

            /*
             * Direct FBO read: flush any open frame first, or
             * glReadPixels returns the previous frame's pixels --
             * queued drawing is not in the backing store until
             * TkWaylandFlushOpenFrame() calls nvgEndFrame().
             */
            TkWaylandFlushOpenFrame();
            glfwMakeContextCurrent(glfwWindow);
            nvgluBindFramebuffer(fb);
            /* GL rows go from the bottom up. */
            glReadPixels(x0, fbH - y1, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE,
                    glBuffer);
            nvgluBindFramebuffer(NULL);

            for (unsigned int j = 0; j < height; j++) {
                int fy = (int)((top + (int)j) * scale);
                if (fy < y0 || fy >= y1) {
                    continue;
                }
                unsigned char *row = glBuffer + (size_t)(y1 - 1 - fy) * rw * 4;
                for (unsigned int i = 0; i < width; i++) {
                    int fx = (int)((left + (int)i) * scale);
                    if (fx < x0 || fx >= x1) {
                        continue;
                    }
                    unsigned char *p = row + (size_t)(fx - x0) * 4;
                    XPutPixel(imagePtr, (int)i, (int)j,
                            ((unsigned long)p[0] << 16)
                            | ((unsigned long)p[1] << 8) | p[2]);
                }
            }
            Tcl_Free(glBuffer);
        }
    }

    return imagePtr;
}

/*
 *----------------------------------------------------------------------
 *
 * XCopyArea --
 *
 *      Intercepts Tk's internal double‑buffering presentation sentinels
 *      and handles them without introducing raw OpenGL state mutations.
 *      All other calls are no‑ops; actual drawing is performed through
 *      the NanoVG‑based rendering pipeline.
 *
 * Results:
 *      Always returns Success.
 *
 * Side effects:
 *      None (the function is a synchronization pass‑through).
 *
 *----------------------------------------------------------------------
 */

int
XCopyArea(
          TCL_UNUSED(Display *), /* display */
          TCL_UNUSED(Drawable), /* src */
          TCL_UNUSED(Drawable), /* dst */
          TCL_UNUSED(GC), /* gc */
          TCL_UNUSED(int), /* src_x */
          TCL_UNUSED(int), /* src_y */
          unsigned int width,
          unsigned int height,
          TCL_UNUSED(int), /* dest_x */
          TCL_UNUSED(int)) /* dest_y */
{
    /*
     * Safely intercept and isolate Tk's internal presentation sentinels.
     * Returning Success here maintains stable startup window geometry.
     */
    if ((int)width == -1 && (int)height == -1) {
        return Success;
    }

    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * XCreateBitmapFromData --
 *
 *      Constructs a 1‑bit deep Pixmap from raw inline bitmap data.
 *      This is a compatibility wrapper that allocates a new pixmap
 *      of the requested size and depth 1, and stores the bitmap data.
 *
 * Results:
 *      Returns a new Pixmap handle on success, or None on failure.
 *
 * Side effects:
 *      Allocates a new pixmap resource and stores the bitmap data.
 *
 *----------------------------------------------------------------------
 */

Pixmap
XCreateBitmapFromData(
    Display      *display,
    Drawable      d,
    const char   *data,
    unsigned int  width,
    unsigned int  height)
{
    Pixmap pixmap;

    if (!data || width == 0 || height == 0) {
        return None;
    }

    /* Create a 1-bit deep pixmap. */
    pixmap = Tk_GetPixmap(display, d, (int)width, (int)height, 1);
    if (pixmap == None) {
        return None;
    }

    /* Store the bitmap data in the pixmap. */
    TkWaylandSetBitmapData(pixmap, data, width, height);

    return pixmap;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandGetStippleImage --
 *
 *	Return a NanoVG image id for a 1-bit stipple pixmap, creating and
 *	caching it on the pixmap on first use.  The image is a white RGBA
 *	mask: alpha is 255 where the stipple bit is 1 and 0 elsewhere.  It
 *	is created with NVG_IMAGE_REPEATX/REPEATY so that nvgImagePattern
 *	tiles it across the whole fill (the equivalent of a CGPattern on
 *	macOS), and NVG_IMAGE_NEAREST so the bits stay crisp.  The caller
 *	tints the mask by setting the paint's innerColor/outerColor to the
 *	GC foreground, so one texture serves every foreground color.
 *
 *	The image is cached because nvgFill only queues its draw; deleting
 *	it after each primitive would mean deferring the delete past
 *	nvgEndFrame every time.  The cache is freed by
 *	TkWaylandFreeStippleImage when the pixmap goes away.
 *
 * Results:
 *	A NanoVG image id (> 0), or 0 if the pixmap is not a bitmap or
 *	allocation fails.
 *
 * Side effects:
 *	May create a GL texture in the context of vg.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int
TkWaylandGetStippleImage(
    NVGcontext      *vg,
    TkWaylandPixmap *pixmapPtr)
{
    unsigned char *rgba;
    int w, h, x, y, id;

    if (vg == NULL || pixmapPtr == NULL || !pixmapPtr->isBitmap
	    || pixmapPtr->bitmapData == NULL) {
	return 0;
    }
    if (pixmapPtr->stippleImage > 0 && pixmapPtr->stippleVg == vg) {
	return pixmapPtr->stippleImage;
    }

    w = pixmapPtr->width;
    h = pixmapPtr->height;
    if (w <= 0 || h <= 0 || (size_t)w * (size_t)h > SIZE_MAX / 4) {
	return 0;
    }
    rgba = (unsigned char *)Tcl_Alloc((size_t)w * (size_t)h * 4);

    for (y = 0; y < h; y++) {
	const unsigned char *row = pixmapPtr->bitmapData
		+ (size_t)y * pixmapPtr->bitmapBytesPerLine;
	unsigned char *out = rgba + (size_t)y * w * 4;

	for (x = 0; x < w; x++, out += 4) {
	    out[0] = out[1] = out[2] = 0xFF;
	    /* X11 bitmaps are LSB-first, matching XCopyPlane. */
	    out[3] = (row[x >> 3] & (1 << (x & 7))) ? 0xFF : 0x00;
	}
    }

    id = nvgCreateImageRGBA(vg, w, h,
	    NVG_IMAGE_REPEATX | NVG_IMAGE_REPEATY | NVG_IMAGE_NEAREST, rgba);
    Tcl_Free(rgba);
    if (id <= 0) {
	return 0;
    }

    /*
     * If the pixmap was last used with a different NanoVG context, that
     * texture is not reachable from here; it is reclaimed when its
     * context is deleted.
     */

    pixmapPtr->stippleImage = id;
    pixmapPtr->stippleVg = vg;
    return id;
}

/*
 *----------------------------------------------------------------------
 *
 * TkWaylandStippleDensity --
 *
 *	Fraction of set bits (0..1) in the GC's stipple bitmap, or 1.0 if
 *	the GC is not stippled or the stipple is unusable.  Stippled text
 *	is normally drawn exactly, as pattern-filled glyph outlines; this
 *	density is only the fallback alpha for glyphs with no usable
 *	outline (color emoji), which NanoVG's glyph atlas / image quads
 *	cannot pattern-fill (gray50 gives 50% alpha there).
 *
 * Results:
 *	A float in (0, 1].
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE float
TkWaylandStippleDensity(
    GC gc)
{
    TkWaylandGC *gcPtr = (TkWaylandGC *)gc;
    TkWaylandPixmap *pm;
    long set = 0;
    int x, y;

    if (gcPtr == NULL || (gcPtr->fill_style != FillStippled
	    && gcPtr->fill_style != FillOpaqueStippled)
	    || gcPtr->stipple == None
	    || !TkWaylandDrawableIsPixmap(gcPtr->stipple)) {
	return 1.0f;
    }
    pm = TkWaylandPixmapFromPixmap(gcPtr->stipple);
    if (pm == NULL || !pm->isBitmap || pm->bitmapData == NULL
	    || pm->width <= 0 || pm->height <= 0) {
	return 1.0f;
    }
    for (y = 0; y < pm->height; y++) {
	const unsigned char *row = pm->bitmapData
		+ (size_t)y * pm->bitmapBytesPerLine;
	for (x = 0; x < pm->width; x++) {
	    if (row[x >> 3] & (1 << (x & 7))) {
		set++;
	    }
	}
    }
    return (float)set / (float)((long)pm->width * pm->height);
}

/*
 *----------------------------------------------------------------------
 *
 * XCopyPlane --
 *
 *      Copy a single bit plane from a source pixmap to a destination
 *      drawable, using the GC's foreground and background colors.
 *      This is the critical function for drawing 1-bit bitmaps.
 *
 *
 * Results:
 *      Returns Success on success, or BadDrawable/BadGC on failure.
 *
 * Side effects:
 *      Draws the bitmap using NanoVG with foreground/background colors.
 *      The temporary NanoVG texture is released through
 *      TkWaylandDeferImageDelete(), after the frame that draws it has
 *      been ended or cancelled.
 *
 *----------------------------------------------------------------------
 */

int
XCopyPlane(
    Display *display,
    Drawable src,
    Drawable dst,
    GC gc,
    int src_x,
    int src_y,
    unsigned int width,
    unsigned int height,
    int dest_x,
    int dest_y,
    unsigned long plane)
{
    TkWaylandPixmap *srcPixmap = NULL;
    TkWaylandDrawingContext dc;
    unsigned char *expandedData = NULL;
    int imageId = -1;
    NVGpaint imgPaint;
    unsigned char fg_r, fg_g, fg_b;
    size_t numPixels;

    /* Check if src is a valid pixmap with bitmap data. */
    if (!TkWaylandDrawableIsPixmap(src)) {
        return BadDrawable;
    }

    srcPixmap = TkWaylandPixmapFromPixmap(src);
    if (!srcPixmap || !srcPixmap->isBitmap || !srcPixmap->bitmapData) {
        return BadDrawable;
    }

    if (gc == NULL) {
        return BadGC;
    }

    if (width == 0 || height == 0
            || width  > (unsigned int)INT_MAX
            || height > (unsigned int)INT_MAX) {
        return BadValue;
    }

    /* Get foreground color from GC. */
    {
        TkWaylandGC *gcPtr = (TkWaylandGC *)gc;
        unsigned long fg = gcPtr->foreground;
        fg_r = (fg >> 16) & 0xFF;
        fg_g = (fg >> 8) & 0xFF;
        fg_b = fg & 0xFF;
    }

    /* Begin drawing context. */
    if (TkWaylandBeginDraw(dst, gc, &dc) != TCL_OK) {
        return BadDrawable;
    }

    /* Expand 1-bit bitmap to RGBA data. */
    numPixels = (size_t)width * (size_t)height;
    if (numPixels > SIZE_MAX / 4) {
        TkWaylandEndDraw(&dc);
        return BadAlloc;
    }
    expandedData = Tcl_Alloc(numPixels * 4);
    if (!expandedData) {
        TkWaylandEndDraw(&dc);
        return BadAlloc;
    }

    /* Extract the requested region from the bitmap data. */
    int srcBytesPerLine = srcPixmap->bitmapBytesPerLine;
    unsigned char *srcData = srcPixmap->bitmapData;

    for (unsigned int j = 0; j < height; j++) {
        int srcRow = src_y + j;
        if (srcRow < 0 || srcRow >= srcPixmap->height) {
            /* Out of bounds - fill with transparent background. */
            unsigned char *dstRow = expandedData + (size_t)j * width * 4;
            memset(dstRow, 0, (size_t)width * 4);
            continue;
        }

        unsigned char *srcRowPtr = srcData + (size_t)srcRow * srcBytesPerLine;
        unsigned char *dstRow = expandedData + (size_t)j * width * 4;

        for (unsigned int i = 0; i < width; i++) {
            int srcCol = src_x + i;
            if (srcCol < 0 || srcCol >= srcPixmap->width) {
                /* Out of bounds - transparent */
                dstRow[i*4+0] = 0;
                dstRow[i*4+1] = 0;
                dstRow[i*4+2] = 0;
                dstRow[i*4+3] = 0;
                continue;
            }

            int byteIndex = srcCol / 8;
            int bitIndex = srcCol % 8; /* LSB first */
            int bit = (srcRowPtr[byteIndex] & (1 << bitIndex)) ? 1 : 0;

            if (bit) {
                dstRow[i*4+0] = fg_r;
                dstRow[i*4+1] = fg_g;
                dstRow[i*4+2] = fg_b;
                dstRow[i*4+3] = 0xFF;
            } else {
                dstRow[i*4+0] = 0;
                dstRow[i*4+1] = 0;
                dstRow[i*4+2] = 0;
                dstRow[i*4+3] = 0;  /* Transparent */
            }
        }
    }

    /* Create NanoVG image from expanded RGBA data. */
    imageId = nvgCreateImageRGBA(dc.vg, width, height, 0, expandedData);
    Tcl_Free(expandedData);

    if (imageId <= 0) {
        TkWaylandEndDraw(&dc);
        return BadAlloc;
    }

    /* Draw the expanded image at the destination position. */
    imgPaint = nvgImagePattern(dc.vg, (float)dest_x, (float)dest_y,
                               (float)width, (float)height, 0.0f, imageId, 1.0f);

    nvgBeginPath(dc.vg);
    nvgRect(dc.vg, (float)dest_x, (float)dest_y, (float)width, (float)height);
    nvgFillPaint(dc.vg, imgPaint);
    nvgFill(dc.vg);

    /*
     * IMPORTANT: nvgFill() only queues this path/paint into NanoVG's
     * internal draw-call list -- it does not touch the GPU. The actual
     * texture bind and draw happen later, inside nvgEndFrame(), which
     * TkWaylandEndDraw() no longer calls: EndDraw only balances the
     * per-draw save, and drawing stays queued until
     * TkWaylandFlushOpenFrame(). That flush can return without ending
     * or cancelling the frame, so the image is deleted by
     * TkWaylandDeferImageDelete() once the frame really is over.
     * 
     * Defer BEFORE EndDraw/Flush: DrainPendingImages() runs inside
     * those calls, right after nvgEndFrame()/nvgCancelFrame().
     * Deferring afterwards left the entry pending into the next
     * redraw, where an unrelated drain (e.g. a pixmap EndDraw)
     * could delete the texture -- possibly a reused NanoVG image
     * id -- while a queued window frame still referenced it,
     * drawing the image black.
     */
    TkWaylandDeferImageDelete(dc.vg, imageId);
    TkWaylandEndDraw(&dc);

    /*
     * Do NOT flush the open frame here. The deferred delete above is
     * drained whenever the frame is eventually ended or cancelled
     * (widget change, present, safety valve), so the texture stays
     * alive as long as the queued draw needs it. Flushing here split
     * a widget's redraw into two frames at the image, and drawing
     * queued after the image (e.g. the disabled-button stipple) then
     * landed in a later frame than the image itself and did not
     * composite over it.
     */

    return Success;
}

/*
 *----------------------------------------------------------------------
 *
 * PutBitmapImage --
 *
 *	Draw a 1-bit (XYBitmap) XImage the way Xlib's XPutImage does: set
 *	bits in the GC foreground color, clear bits in the GC background
 *	color, both opaque.  Tk's photo code sends such an image when the
 *	image has "-palette 2".  TkpPutRGBAImage only takes 24 and 32 bits
 *	per pixel, so the bits are expanded to RGBA first.
 *
 * Results:
 *	Success, BadValue for a rectangle outside the image, or BadAlloc.
 *
 * Side effects:
 *	Draws the image.
 *
 *----------------------------------------------------------------------
 */

static int
PutBitmapImage(
    Display      *display,
    Drawable      drawable,
    GC            gc,
    XImage       *image,
    int           src_x,
    int           src_y,
    int           dest_x,
    int           dest_y,
    unsigned int  width,
    unsigned int  height)
{
    XGCValues v;
    unsigned char fg[3] = {0x00, 0x00, 0x00};
    unsigned char bg[3] = {0xFF, 0xFF, 0xFF};
    int unit = (image->bitmap_unit > 0) ? image->bitmap_unit : 8;
    int unitBytes = unit / 8;
    XImage rgba;
    unsigned int i, j;
    int rc;

    if (src_x < 0 || src_y < 0 || width == 0 || height == 0
	    || image->width <= 0 || image->height <= 0
	    || (unsigned int)src_x + width > (unsigned int)image->width
	    || (unsigned int)src_y + height > (unsigned int)image->height
	    || (size_t)image->bytes_per_line < (size_t)unitBytes
		* (((size_t)src_x + width + unit - 1) / unit)) {
	return BadValue;
    }

    if (gc && TkWaylandGetGCValues(gc, GCForeground | GCBackground, &v)) {
	NVGcolor c = TkWaylandPixelToNVG(v.foreground);

	fg[0] = (unsigned char)lroundf(c.r * 255.0f);
	fg[1] = (unsigned char)lroundf(c.g * 255.0f);
	fg[2] = (unsigned char)lroundf(c.b * 255.0f);
	c = TkWaylandPixelToNVG(v.background);
	bg[0] = (unsigned char)lroundf(c.r * 255.0f);
	bg[1] = (unsigned char)lroundf(c.g * 255.0f);
	bg[2] = (unsigned char)lroundf(c.b * 255.0f);
    }

    rgba = *image;
    rgba.width = (int)width;
    rgba.height = (int)height;
    rgba.format = ZPixmap;
    rgba.xoffset = 0;
    rgba.depth = 24;
    rgba.bits_per_pixel = 32;
    rgba.bytes_per_line = (int)(width * 4);
    rgba.data = (char *)Tcl_Alloc((size_t)width * height * 4);
    if (rgba.data == NULL) {
	return BadAlloc;
    }

    for (j = 0; j < height; j++) {
	const unsigned char *row = (const unsigned char *)image->data
		+ (size_t)(src_y + j) * image->bytes_per_line;
	unsigned char *dst = (unsigned char *)rgba.data + (size_t)j * width * 4;

	for (i = 0; i < width; i++, dst += 4) {
	    unsigned int x = (unsigned int)src_x + i;
	    unsigned int word = x / unit;
	    unsigned int bit = x % unit;
	    /* Position of the pixel's bit counted from the least significant
	     * bit of its unit, and the byte of the unit that holds it. */
	    unsigned int p = (image->bitmap_bit_order == MSBFirst)
		    ? (unsigned int)unit - 1 - bit : bit;
	    unsigned int byteIdx = (image->byte_order == LSBFirst)
		    ? p / 8 : (unsigned int)unitBytes - 1 - p / 8;
	    int set = (row[word * unitBytes + byteIdx] >> (p % 8)) & 1;
	    const unsigned char *color = set ? fg : bg;

	    dst[0] = color[0];
	    dst[1] = color[1];
	    dst[2] = color[2];
	    dst[3] = 0xFF;
	}
    }

    rc = TkpPutRGBAImage(display, drawable, gc, &rgba, 0, 0,
	    dest_x, dest_y, width, height);
    Tcl_Free(rgba.data);
    return (rc == 0) ? Success : BadAlloc;
}

/*
 *----------------------------------------------------------------------
 *
 * XPutImage --
 *
 *      Standard Xlib entry point for image drawing. This function
 *      dispatches directly to TkpPutRGBAImage.
 *
 * Results:
 *      Returns Success on success, or BadAlloc on allocation failure.
 *
 * Side effects:
 *      Draws the image onto the specified drawable.
 *
 *----------------------------------------------------------------------
 */

int
XPutImage(
    Display      *display,
    Drawable      drawable,
    GC            gc,
    XImage       *image,
    int           src_x,
    int           src_y,
    int           dest_x,
    int           dest_y,
    unsigned int  width,
    unsigned int  height)
{
    int rc;

    if (image && image->data && image->bits_per_pixel == 1) {
	return PutBitmapImage(display, drawable, gc, image, src_x, src_y,
		dest_x, dest_y, width, height);
    }
    if (image && image->data
	    && (image->bits_per_pixel == 32 || image->bits_per_pixel == 24)) {
	/*
	 * An XImage stores the pixels in the LSBFirst byte order of the
	 * visual (blue, green, red), but TkpPutRGBAImage() takes the RGBA
	 * data of a photo image.  Convert the pixels.
	 */

	XImage rgba = *image;
	size_t size = (size_t) image->bytes_per_line * image->height;
	int bpp = image->bits_per_pixel / 8;

	rgba.data = (char *) Tcl_Alloc(size);
	for (int j = 0; j < image->height; j++) {
	    unsigned char *src = (unsigned char *) image->data
		    + (size_t) j * image->bytes_per_line;
	    unsigned char *dst = (unsigned char *) rgba.data
		    + (size_t) j * image->bytes_per_line;

	    for (int i = 0; i < image->width; i++, src += bpp, dst += bpp) {
		dst[0] = src[2];
		dst[1] = src[1];
		dst[2] = src[0];
		if (bpp == 4) {
		    dst[3] = 0xFF;
		}
	    }
	}
	rc = TkpPutRGBAImage(display, drawable, gc, &rgba,
		src_x, src_y, dest_x, dest_y, width, height);
	Tcl_Free(rgba.data);
    } else {
	rc = TkpPutRGBAImage(display, drawable, gc, image,
		src_x, src_y, dest_x, dest_y, width, height);
    }
    return (rc == 0) ? Success : BadAlloc;
}


/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * End:
 */
