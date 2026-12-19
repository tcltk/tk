/*
 * tkWaylandButton.c --
 *
 *      This file implements the Wayland specific portion of the button widgets.
 *
 *  Copyright © 1996-1997 Sun Microsystems, Inc.
 *  Copyright © 2026 Kevin Walzer
 *
 * See the file "license.terms" for information on usage and redistribution
 * of this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

/* Debugging
#define DEBUG_CHANNEL stdout
#define DEBUG_LABEL "button"
*/

#include "tkInt.h"
#include "tkButton.h"
#include "tk3d.h"
#include "tkWaylandInt.h"
#include <GLES2/gl2.h>
#include "nanovg.h"
#include <X11/Xlib.h>

/*
 * Shared with menu widget.
 */
extern void TkpDrawCheckIndicator(Tk_Window tkwin,
    Display *display, Drawable d, int x, int y,
    Tk_3DBorder bgBorder, XColor *indicatorColor,
    XColor *selectColor, XColor *disColor, int indicatorSize,
    int on, int disabled, int mode);

static void TkpButtonWorldChanged(void *instanceData);

/*
 * Class function table.
 */
const Tk_ClassProcs tkpButtonProcs = {
    sizeof(Tk_ClassProcs),
    TkpButtonWorldChanged,
    NULL,
    NULL
};

/*
 * Indicator draw modes.
 */
#define CHECK_BUTTON  0
#define CHECK_MENU    1
#define RADIO_BUTTON  2
#define RADIO_MENU    3

/*
 * -------------------------------------------------------------------------
 * TkpCreateButton --
 *
 *      Create Wayland-specific button structure.
 *      For Wayland, we just use the base TkButton structure.
 *
 * Results:
 *      Returns pointer to newly allocated TkButton.
 *
 * Side effects:
 *      Allocates memory.
 * ------------------------------------------------------------------------
*/

TkButton *
TkpCreateButton(
    TCL_UNUSED(Tk_Window))
{
    TkButton* ButtonPtr = Tcl_Alloc(sizeof(TkButton));
    return ButtonPtr;
}

/*
 * -------------------------------------------------------------------------
 * ShiftByOffset --
 *
 *      Apply visual offset for non-strict Motif buttons.
 *
 * Results:
 *      Modifies x and y coordinates.
 *
 * Side effects:
 *      None.
 * ------------------------------------------------------------------------
*/

static void
ShiftByOffset(
    TkButton *butPtr,
    int relief,
    int *x,
    int *y,
    int width,
    int height)
{
    DEBUG_LOG("ShiftByOffset: %s", Tk_PathName(butPtr->tkwin));
    if (relief != TK_RELIEF_RAISED && butPtr->type == TYPE_BUTTON &&
        !Tk_StrictMotif(butPtr->tkwin)) {
        int shiftX = (relief == TK_RELIEF_SUNKEN) ? 2 : 1;
        int shiftY = shiftX;

        if (relief != TK_RELIEF_RIDGE) {
            if ((Tk_Width(butPtr->tkwin) - width) % 2 == 0)  shiftX--;
            if ((Tk_Height(butPtr->tkwin) - height) % 2 == 0) shiftY--;
        }
        *x += shiftX;
        *y += shiftY;
    }
}

/*
 * -------------------------------------------------------------------------
 * DrawButtonBitmap --
 *
 *      Draw a Tk bitmap using NanoVG. Converts the 1‑bit bitmap to an
 *      RGBA image using the GC’s foreground color and draws it.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Draws bitmap at specified location.
 * ------------------------------------------------------------------------
*/

static void
DrawButtonBitmap(
    TkButton *butPtr,
    int x,
    int y,
    int width,
    int height)
{
    Drawable d = TkWaylandDrawableForTkWindow((TkWindow*) butPtr->tkwin);
    GC currentGC;
    if (!butPtr->bitmap) {
        DEBUG_LOG("DrawButtonBitmap: no bitmap for %s", Tk_PathName(butPtr));
        goto fallback_rect;
    }
    /* Get the appropriate graphics context for the button state. */
    if (butPtr->state == STATE_DISABLED && butPtr->disabledFg) {
	currentGC = butPtr->disabledGC;
    } else if (butPtr->state == STATE_ACTIVE && !Tk_StrictMotif(butPtr->tkwin)) {
	currentGC = butPtr->activeTextGC;
    } else {
	currentGC = butPtr->normalTextGC;
    }
    if (currentGC) {
        XCopyPlane(butPtr->display, butPtr->bitmap, d, currentGC, 0, 0,
		   width, height, x, y, 1);
	return;
    } else {
        DEBUG_LOG("No graphics context for drawing bitmap");
	goto fallback_rect;
    }

fallback_rect:
    NVGcontext *vg = TkWaylandGetNVGContext(d);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillColor(vg, nvgRGBA(192, 192, 192, 255));
    nvgFill(vg);
    return;
}

/*
 * -------------------------------------------------------------------------
 * DrawButtonImage --
 *
 *      Helper function to draw an image or bitmap using NanoVG.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Draws image at specified location.
 * ------------------------------------------------------------------------
*/

static void
DrawButtonImage(
    TkButton *butPtr,
    int x,
    int y,
    int width,
    int height,
    int selected)
{
    if (butPtr->image) {
        Drawable drawable = TkWaylandDrawableForTkWindow((TkWindow *) butPtr->tkwin);
        if (selected && butPtr->selectImage) {
            Tk_RedrawImage(butPtr->selectImage, 0, 0, width, height,
                           drawable, x, y);
        } else if ((butPtr->flags & TRISTATED) && butPtr->tristateImage) {
            Tk_RedrawImage(butPtr->tristateImage, 0, 0, width, height,
                           drawable, x, y);
        } else {
            Tk_RedrawImage(butPtr->image, 0, 0, width, height,
                           drawable, x, y);
        }
    } else if (butPtr->bitmap != None) {
        /* Bitmap drawing – convert to RGBA and draw with NanoVG. */
        DrawButtonBitmap(butPtr, x, y, width, height);
    }
}

/*
 * -------------------------------------------------------------------------
 * DrawButtonText --
 *
 *      Helper function to draw text layout using NanoVG.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Draws text at specified location.
 * ------------------------------------------------------------------------
*/

static void
DrawButtonText(
    TkButton *butPtr,
    int x,
    int y)
{
    GC currentGC;
    Drawable drawable = TkWaylandDrawableForTkWindow((TkWindow *) butPtr->tkwin);

    /* Select appropriate GC based on button state. */
    if (butPtr->state == STATE_DISABLED && butPtr->disabledFg) {
        currentGC = butPtr->disabledGC;
    } else if (butPtr->state == STATE_ACTIVE &&
	       !Tk_StrictMotif(butPtr->tkwin)) {
        currentGC = butPtr->activeTextGC;
    } else {
        currentGC = butPtr->normalTextGC;
    }

    if (butPtr->type == TYPE_LABEL && butPtr->angle != 0.0) {
	TkDrawAngledTextLayout(butPtr->display, drawable, currentGC,
		butPtr->textLayout, x + butPtr->xoffset,
		y + butPtr->yoffset, butPtr->angle, 0, -1);
	TkUnderlineAngledTextLayout(butPtr->display, drawable, currentGC,
		butPtr->textLayout, x + butPtr->xoffset,
		y + butPtr->yoffset, butPtr->angle, butPtr->underline);
	return;
    }

    /* Draw the text layout. */
    Tk_DrawTextLayout(butPtr->display, drawable, currentGC,
		      butPtr->textLayout, x, y, 0, -1);

    /* Draw underline if needed. */
    Tk_UnderlineTextLayout(butPtr->display, drawable, currentGC,
			   butPtr->textLayout, x, y, butPtr->underline);
}

/*
 * -------------------------------------------------------------------------
 * TkpDisplayButton --
 *
 *      Main drawing routine for Wayland buttons and labels using NanoVG.
 *
 * Results:
 *      Button is drawn to window.
 *
 * Side effects:
 *      Draws to window surface.
 * ------------------------------------------------------------------------
 */

void
TkpDisplayButton(void *clientData)
{
    TkButton *butPtr = clientData;
    Tk_Window tkwin = butPtr->tkwin;
    Drawable drawable = TkWaylandDrawableForTkWindow((TkWindow *)tkwin);
    Tk_3DBorder border = butPtr->normalBorder;
    int winWidth = Tk_Width(tkwin);
    int winHeight = Tk_Height(tkwin);
    int x = 0, y = 0, relief;
    int width = 0, height = 0;
    int fullWidth = 0, fullHeight = 0;
    int textXOffset = 0, textYOffset = 0;
    int haveImage = 0, haveText = 0;
    int imageXOffset = 0, imageYOffset = 0;
    int padX, padY, bd, hl;

    /*
     * Clear this before any early return: if it stays set, no later Expose
     * or configure can ever schedule another redraw.
     */
    butPtr->flags &= ~REDRAW_PENDING;

    if (!tkwin || !Tk_IsMapped(tkwin)) {
        return;
    }

    /* Background fill. */
    if (butPtr->state == STATE_ACTIVE && !Tk_StrictMotif(butPtr->tkwin)) {
	border = butPtr->activeBorder;
    }
    Tk_Fill3DRectangle(tkwin, drawable, border, 0, 0,
		       winWidth, winHeight, 0, TK_RELIEF_FLAT);

    relief = butPtr->relief;
    /* Check buttons without an indicator show their state by the relief. */
    if (butPtr->type >= TYPE_CHECK_BUTTON && !butPtr->indicatorOn) {
      if (butPtr->flags & SELECTED) {
            relief = TK_RELIEF_SUNKEN;
        } else if (butPtr->overRelief != relief) {
            relief = butPtr->offRelief;
        }
    }

    /* Get padding and  border and highlight widths. */
    Tk_GetPixelsFromObj(NULL, tkwin, butPtr->padXObj, &padX);
    Tk_GetPixelsFromObj(NULL, tkwin, butPtr->padYObj, &padY);
    Tk_GetPixelsFromObj(NULL, tkwin, butPtr->borderWidthObj, &bd);
    Tk_GetPixelsFromObj(NULL, tkwin, butPtr->highlightWidthObj, &hl);

    /* Determine image/bitmap size. */
    if (butPtr->image) {
        Tk_SizeOfImage(butPtr->image, &width, &height);
        haveImage = 1;
    } else if (butPtr->bitmap != None) {
        Tk_SizeOfBitmap(Tk_Display(butPtr->tkwin), butPtr->bitmap,
			&width, &height);
	haveImage = 1;
    }
    haveText = (butPtr->textWidth > 0 && butPtr->textHeight > 0);

    /* Handle compound button (image + text). */
    if (butPtr->compound != COMPOUND_NONE && haveImage && haveText) {
        switch (butPtr->compound) {
        case COMPOUND_TOP:
            textYOffset = height + padY;
            fullHeight = height + butPtr->textHeight + padY;
            fullWidth = (width > butPtr->textWidth) ? width : butPtr->textWidth;
            textXOffset = (fullWidth - butPtr->textWidth) / 2;
            imageXOffset = (fullWidth - width) / 2;
            break;
        case COMPOUND_BOTTOM:
            imageYOffset = butPtr->textHeight + padY;
            fullHeight = height + butPtr->textHeight + padY;
            fullWidth = (width > butPtr->textWidth) ? width : butPtr->textWidth;
            textXOffset = (fullWidth - butPtr->textWidth) / 2;
            imageXOffset = (fullWidth - width) / 2;
            break;
        case COMPOUND_LEFT:
            textXOffset = width + padX;
            fullWidth = butPtr->textWidth + padX + width;
            fullHeight = (height > butPtr->textHeight) ? height : butPtr->textHeight;
            textYOffset = (fullHeight - butPtr->textHeight) / 2;
            imageYOffset = (fullHeight - height) / 2;
            break;
        case COMPOUND_RIGHT:
            imageXOffset = butPtr->textWidth + padX;
            fullWidth = butPtr->textWidth + padX + width;
            fullHeight = (height > butPtr->textHeight) ? height : butPtr->textHeight;
            textYOffset = (fullHeight - butPtr->textHeight) / 2;
            imageYOffset = (fullHeight - height) / 2;
            break;
        case COMPOUND_CENTER:
            fullWidth = (width > butPtr->textWidth) ? width : butPtr->textWidth;
            fullHeight = (height > butPtr->textHeight) ? height : butPtr->textHeight;
            textXOffset = (fullWidth - butPtr->textWidth) / 2;
            imageXOffset = (fullWidth - width) / 2;
            textYOffset = (fullHeight - butPtr->textHeight) / 2;
            imageYOffset = (fullHeight - height) / 2;
            break;
        default:
            break;
        }

        TkComputeAnchor(butPtr->anchor, tkwin, padX, padY,
                        butPtr->indicatorSpace + fullWidth,
                        fullHeight, &x, &y);

        x += butPtr->indicatorSpace;
        ShiftByOffset(butPtr, relief, &x, &y, width, height);

        /* Draw image with offset. */
        DrawButtonImage(butPtr, x + imageXOffset, y + imageYOffset,
                        width, height, (butPtr->flags & SELECTED));

        /* Draw text with offset. */
        DrawButtonText(butPtr, x + textXOffset, y + textYOffset);

        /*
         * Disabled with no -disabledforeground: stipple over the
         * image and text, as on X11. StippleFill in tkWaylandDraw.c
         * renders the gray50 pattern from the disabled GC.
         */
        if (butPtr->state == STATE_DISABLED) {
            XFillRectangle(butPtr->display, drawable, butPtr->stippleGC,
                    x + imageXOffset, y + imageYOffset,
                    (unsigned int) width, (unsigned int) height);
            if (!butPtr->disabledFg) {
                XFillRectangle(butPtr->display, drawable,
                        butPtr->disabledGC,
                        x + textXOffset, y + textYOffset,
                        (unsigned int) butPtr->textWidth,
                        (unsigned int) butPtr->textHeight);
            }
        }
    }

    /* Image only. */
    else if (haveImage) {
        TkComputeAnchor(butPtr->anchor, tkwin, 0, 0,
                        butPtr->indicatorSpace + width,
                        height, &x, &y);

        x += butPtr->indicatorSpace;

        ShiftByOffset(butPtr, relief, &x, &y, width, height);

        DrawButtonImage(butPtr, x, y, width, height,
                        (butPtr->flags & SELECTED));

        if (butPtr->state == STATE_DISABLED) {
            XFillRectangle(butPtr->display, drawable, butPtr->stippleGC,
                    x, y, (unsigned int) width, (unsigned int) height);
        }
    }

    /* Text only. */
    else if (haveText) {
        TkComputeAnchor(butPtr->anchor, tkwin, padX, padY,
                        butPtr->indicatorSpace + butPtr->textWidth,
                        butPtr->textHeight, &x, &y);
        x += butPtr->indicatorSpace;
        ShiftByOffset(butPtr, relief, &x, &y,
                      butPtr->textWidth, butPtr->textHeight);
        DrawButtonText(butPtr, x, y);

        if (butPtr->state == STATE_DISABLED && !butPtr->disabledFg) {
            XFillRectangle(butPtr->display, drawable, butPtr->disabledGC,
                    x, y, (unsigned int) butPtr->textWidth,
                    (unsigned int) butPtr->textHeight);
        }
    }

    /* Draw indicator (check/radio button). */
    if ((butPtr->type == TYPE_CHECK_BUTTON ||
        butPtr->type == TYPE_RADIO_BUTTON) &&
        butPtr->indicatorOn &&
        butPtr->indicatorDiameter > 2 * bd) {

        TkBorder *selBd = (TkBorder *)butPtr->selectBorder;
        int indType = (butPtr->type == TYPE_CHECK_BUTTON)
          ? CHECK_BUTTON : RADIO_BUTTON;

	/* Centered in the space reserved for it, as on X11. */
	int ind_x = padX
		+ (butPtr->indicatorSpace - butPtr->indicatorDiameter) / 2;
	int ind_y = winHeight / 2 - butPtr->indicatorDiameter / 2;
	DEBUG_LOG("height: %d, fullHeight = %d, winHeight = %d, "
		  "diam = %d, padY = %d, ind_y = %d",
		  height, fullHeight, winHeight, butPtr->indicatorDiameter,
		  padY, ind_y);

	XColor checkBG, checkFG, checkDisBG;
	TkParseColor(Tk_Display(butPtr->tkwin), None, "white", &checkBG);
	TkParseColor(Tk_Display(butPtr->tkwin), None, "black", &checkFG);
	TkParseColor(Tk_Display(butPtr->tkwin), None, "gray90", &checkDisBG);
        TkpDrawCheckIndicator(tkwin, butPtr->display,
	    drawable,
	    ind_x, ind_y, butPtr->normalBorder,
	    &checkBG,
	    &checkFG,
	    &checkDisBG,
	    butPtr->indicatorDiameter,
	    (butPtr->flags & SELECTED) ? 1 :
	    (butPtr->flags & TRISTATED) ? 2 : 0,
	    butPtr->state == STATE_DISABLED,
	    indType);
    }

    /* Draw border with 3D effects. */
    if (relief != TK_RELIEF_FLAT) {
        int inset = hl;
        if (butPtr->defaultState == DEFAULT_ACTIVE) {
            /* Draw default ring for active default button. */
            Tk_Draw3DRectangle(tkwin, drawable,
                               butPtr->highlightBorder,
                               inset, inset,
                               winWidth - 2*inset,
                               winHeight - 2*inset,
                               2, TK_RELIEF_FLAT);
            inset += 2;
            Tk_Draw3DRectangle(tkwin, drawable,
                               butPtr->highlightBorder,
                               inset, inset,
                               winWidth - 2*inset,
                               winHeight - 2*inset,
                               1, TK_RELIEF_SUNKEN);
            inset += 3;

        } else if (butPtr->defaultState == DEFAULT_NORMAL) {
            /* Draw extra space for normal default button. */
            Tk_Draw3DRectangle(tkwin, drawable,
                               butPtr->highlightBorder,
                               0, 0,
                               winWidth,
                               winHeight,
                               5, TK_RELIEF_FLAT);
            inset += 5;
        }

        /* Draw main button border. */
        Tk_Draw3DRectangle(tkwin, drawable,
                           butPtr->normalBorder,
                           inset, inset,
                           winWidth - 2*inset,
                           winHeight - 2*inset,
                           bd, relief);
    }

    /* Draw focus highlight. */
    if (hl > 0 && butPtr->flags & GOT_FOCUS) {
        if (butPtr->defaultState == DEFAULT_NORMAL) {
            TkDrawInsetFocusHighlight(tkwin, butPtr->normalTextGC, hl, drawable, 5);
        } else  {
	    Tk_DrawFocusHighlight(tkwin, butPtr->normalTextGC, hl, drawable);
        }
    }
}

/*
 * -------------------------------------------------------------------------
 * TkpComputeButtonGeometry --
 *
 *      Calculate button geometry requirements.
 *
 * Results:
 *      Sets geometry request for button window.
 *
 * Side effects:
 *      May request window resize.
 * ------------------------------------------------------------------------
 */

void
TkpComputeButtonGeometry(
    TkButton *butPtr)	/* Button whose geometry may have changed. */
{
    int width = 0, height = 0, avgWidth = 0, txtWidth = 0, txtHeight = 0;
    int haveImage = 0, haveText = 0;
    Tk_FontMetrics fm;
    int padX, padY, borderWidth, highlightWidth, wrapLength;
    int butPtrWidth, butPtrHeight;
    Tk_GetPixelsFromObj(NULL, butPtr->tkwin, butPtr->highlightWidthObj,
			&highlightWidth);
    Tk_GetPixelsFromObj(NULL, butPtr->tkwin, butPtr->borderWidthObj,
			&borderWidth);
    Tk_GetPixelsFromObj(NULL, butPtr->tkwin, butPtr->padXObj, &padX);
    Tk_GetPixelsFromObj(NULL, butPtr->tkwin, butPtr->padYObj, &padY);
    Tk_GetPixelsFromObj(NULL, butPtr->tkwin, butPtr->wrapLengthObj,
			&wrapLength);
    Tk_GetPixelsFromObj(NULL, butPtr->tkwin, butPtr->widthObj, &butPtrWidth);
    Tk_GetPixelsFromObj(NULL, butPtr->tkwin, butPtr->heightObj, &butPtrHeight);

    butPtr->inset = highlightWidth + borderWidth;
    /*
     * Leave room for the default ring if needed.
     */
    if (butPtr->defaultState != DEFAULT_DISABLED) {
        butPtr->inset += 5;
    }
    /*
     * Set the initialwidth and height to the image dimensions,
     * if there is an image.
     */
    butPtr->indicatorSpace = 0;
    if (butPtr->image != NULL) {
        Tk_SizeOfImage(butPtr->image, &width, &height);
        haveImage = 1;
    } else if (butPtr->bitmap != None) {
        Tk_SizeOfBitmap(Tk_Display(butPtr->tkwin), butPtr->bitmap,
			&width, &height);
        haveImage = 1;
    }
    /* Compute the text layout for buttons with text. */
    if (haveImage == 0 || butPtr->compound != COMPOUND_NONE) {
        Tk_FreeTextLayout(butPtr->textLayout);

        butPtr->textLayout = Tk_ComputeTextLayout(butPtr->tkfont,
                Tcl_GetString(butPtr->textPtr), TCL_INDEX_NONE, wrapLength,
                butPtr->justify, 0, &butPtr->textWidth, &butPtr->textHeight);
	if (butPtr->type == TYPE_LABEL && butPtr->angle != 0.0) {
	    TkAdjustAngledTextLayout(butPtr->angle, &butPtr->textWidth,
		    &butPtr->textHeight, &butPtr->xoffset, &butPtr->yoffset);
	}

        txtWidth = butPtr->textWidth;
        txtHeight = butPtr->textHeight;
        avgWidth = Tk_TextWidth(butPtr->tkfont, "0", 1);
        Tk_GetFontMetrics(butPtr->tkfont, &fm);
        haveText = (txtWidth != 0 && txtHeight != 0);
    }
    if (butPtr->compound != COMPOUND_NONE && haveImage && haveText) {
    /*
     * Buttons with both image and text.
     *
     * If a button has both an image and text the arrangement of
     * those components is controlled by the value of the compound
     * option which must not be COMPOUND_NONE.
     *
     * If a compound option is specified for a button which
     * does not have both image and text we ignore it.
     *
     * Currently width and height are set to the image size. Now we
     * adjust the dimensions by adding text dimensions according to
     * the value of the compound option.
     *
     */
        switch ((enum compound) butPtr->compound) {
        case COMPOUND_TOP:
        case COMPOUND_BOTTOM:
            /*
             * Image is above or below text.
             */
            height += txtHeight + padY;
            width = (width > txtWidth ? width : txtWidth);
            break;
        case COMPOUND_LEFT:
        case COMPOUND_RIGHT:
            /*
             * Image is left or right of text.
             */
            width += txtWidth + padX;
            height = (height > txtHeight ? height : txtHeight);
            break;
        case COMPOUND_CENTER:
            /*
             * Image and text are superimposed.
             */
            width = (width > txtWidth ? width : txtWidth);
            height = (height > txtHeight ? height : txtHeight);
            break;
        case COMPOUND_NONE:
            break;
        }
	/*
	 * For compound buttons, the user-specified width or height
	 * is given in pixels.
	 */
        if (butPtrWidth > 0) {
            width = butPtrWidth;
        }
        if (butPtrHeight > 0) {
            height = butPtrHeight;
        }
	/*
	 * For check buttons or radio buttons which have an indicator
	 * compute the additional space needed by the indicator and
	 * record the indicator diameter in the button struct.
	 */
        if ((butPtr->type >= TYPE_CHECK_BUTTON) && butPtr->indicatorOn) {
	    /* The indicator is sized from the height, as on X11. */
	    butPtr->indicatorSpace = height;
            if (butPtr->type == TYPE_CHECK_BUTTON) {
		butPtr->indicatorDiameter = (65*height)/100;
            } else {
		butPtr->indicatorDiameter = (75*height)/100;
            }
        }
        width += 2 * padX;
        height += 2 * padY;
    } else {
        if (haveImage) {
	    /*
	     * For image-only buttons the width and height options are
	     * given in pixels.
	     */
            if (butPtrWidth > 0) {
                width = butPtrWidth;
            }
            if (butPtrHeight > 0) {
                height = butPtrHeight;
            }
            if ((butPtr->type >= TYPE_CHECK_BUTTON) && butPtr->indicatorOn) {
		/* The indicator is sized from the height, as on X11. */
		butPtr->indicatorSpace = height;
                if (butPtr->type == TYPE_CHECK_BUTTON) {
		    butPtr->indicatorDiameter = (65*height)/100;
                } else {
		    butPtr->indicatorDiameter = (75*height)/100;
		}
            }
        } else {
	   /* For text-only buttons the user-specified width or height
	    * the distance unit is the average width of a character in
	    * the current font, and we want the indicator of a check
	    * or radio button to be the same as the linespace value for
	    * the current font.
	    */
            width = txtWidth;
            height = txtHeight;
            if (butPtrWidth > 0) {
                width = butPtrWidth * avgWidth;
            }
            if (butPtrHeight > 0) {
                height = butPtrHeight * fm.linespace;
            }
	    if (butPtrWidth > 0 && butPtrHeight > 0 &&
		    butPtr->type == TYPE_LABEL && butPtr->angle != 0.0) {
		TkAdjustAngledTextLayout(butPtr->angle, &width, &height,
			NULL, NULL);
	    }
            if ((butPtr->type >= TYPE_CHECK_BUTTON) && butPtr->indicatorOn) {
                butPtr->indicatorDiameter = fm.linespace;
                butPtr->indicatorSpace = butPtr->indicatorDiameter + avgWidth;
            }
        }
    }

    /*
     * When issuing the geometry request, add extra space for the indicator,
     * if any, and for the border and padding, plus two extra pixels so the
     * display can be offset by 1 pixel in either direction for the raised or
     * lowered effect.
     */

    if ((butPtr->image == NULL) && (butPtr->bitmap == None)) {
        width += 2 * padX;
        height += 2 * padY;
    }
    if ((butPtr->type == TYPE_BUTTON) && !Tk_StrictMotif(butPtr->tkwin)) {
        width += 2;
        height += 2;
    }
    Tk_GeometryRequest(butPtr->tkwin, (int) (width + butPtr->indicatorSpace
            + 2 * butPtr->inset), (int) (height + 2 * butPtr->inset));
    Tk_SetInternalBorder(butPtr->tkwin, butPtr->inset);
}

/*
 * -------------------------------------------------------------------------
 * TkpButtonWorldChanged --
 *
 *      Wayland replacement for TkButtonWorldChanged. Sets up GCs for text
 *      and image drawing. The disabled GC carries a gray50 stipple when
 *      no -disabledforeground is set, as on X11; the stipple is rendered
 *      by StippleFill in tkWaylandDraw.c.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      GCs reallocated; display list redraw scheduled.
 * ------------------------------------------------------------------------
 */

void
TkpButtonWorldChanged(void *instanceData)
{
    XGCValues gcValues;
    GC newGC;
    unsigned long mask;
    TkButton *butPtr = (TkButton *) instanceData;

    /* Normal text GC. */
    gcValues.foreground = butPtr->normalFg->pixel;
    gcValues.background = Tk_3DBorderColor(butPtr->normalBorder)->pixel;
    gcValues.font = Tk_FontId(butPtr->tkfont);
    gcValues.graphics_exposures = False;
    mask = GCForeground | GCBackground | GCFont | GCGraphicsExposures;
    newGC = Tk_GetGC(butPtr->tkwin, mask, &gcValues);
    if (butPtr->normalTextGC != NULL) {
        Tk_FreeGC(butPtr->display, butPtr->normalTextGC);
	butPtr->normalTextGC = NULL;
    }
    butPtr->normalTextGC = newGC;

    /* Active text GC. */
    gcValues.foreground = butPtr->activeFg->pixel;
    gcValues.background = Tk_3DBorderColor(butPtr->activeBorder)->pixel;
    mask = GCForeground | GCBackground | GCFont;
    newGC = Tk_GetGC(butPtr->tkwin, mask, &gcValues);
    if (butPtr->activeTextGC != NULL) {
        Tk_FreeGC(butPtr->display, butPtr->activeTextGC);
	butPtr->activeTextGC = NULL;
    }
    butPtr->activeTextGC = newGC;

    /*
     * Disabled GC.
     *
     * With -disabledforeground, text is drawn in that color. Without
     * it, the GC carries a gray50 stipple whose foreground is the
     * button background color: TkpDisplayButton draws the image/text
     * normally, then fills over it with this GC, erasing alternate
     * pixels. This is the X11 mechanism; StippleFill in
     * tkWaylandDraw.c renders the pattern with NanoVG.
     */
    /*
     * Stipple GC for disabled images/bitmaps: always created, as on
     * X11, regardless of -disabledforeground. That option only
     * controls how disabled text is drawn.
     */
    gcValues.foreground = Tk_3DBorderColor(butPtr->normalBorder)->pixel;
    gcValues.background = butPtr->normalFg->pixel;
    gcValues.fill_style = FillStippled;
    gcValues.stipple = Tk_GetBitmap(NULL, butPtr->tkwin,
            Tk_GetUid("gray50"));
    mask = GCForeground | GCBackground | GCFont
            | GCFillStyle | GCStipple;
    newGC = Tk_GetGC(butPtr->tkwin, mask, &gcValues);
    if (butPtr->gray != None) {
        Tk_FreeBitmap(butPtr->display, butPtr->gray);
    }
    butPtr->gray = gcValues.stipple;
    if (butPtr->stippleGC != NULL) {
        Tk_FreeGC(butPtr->display, butPtr->stippleGC);
    }
    butPtr->stippleGC = newGC;

    if (butPtr->disabledFg != NULL) {
        gcValues.foreground = butPtr->disabledFg->pixel;
        gcValues.background = Tk_3DBorderColor(butPtr->normalBorder)->pixel;
        mask = GCForeground | GCBackground | GCFont;
        newGC = Tk_GetGC(butPtr->tkwin, mask, &gcValues);
    } else {
        gcValues.foreground = Tk_3DBorderColor(butPtr->normalBorder)->pixel;
        gcValues.background = butPtr->normalFg->pixel;
        gcValues.fill_style = FillStippled;
        gcValues.stipple = Tk_GetBitmap(NULL, butPtr->tkwin,
                Tk_GetUid("gray50"));
        mask = GCForeground | GCBackground | GCFont
                | GCFillStyle | GCStipple;
        newGC = Tk_GetGC(butPtr->tkwin, mask, &gcValues);
    }

    if (butPtr->disabledGC != NULL) {
        Tk_FreeGC(butPtr->display, butPtr->disabledGC);
        butPtr->disabledGC = NULL;
    }
    butPtr->disabledGC = newGC;

    /* Recompute geometry with new settings. */
    TkpComputeButtonGeometry(butPtr);

    /* Schedule redraw if needed. */
    if ((butPtr->tkwin != NULL) && Tk_IsMapped(butPtr->tkwin)
            && !(butPtr->flags & REDRAW_PENDING)) {
        Tcl_DoWhenIdle(TkpDisplayButton, butPtr);
        butPtr->flags |= REDRAW_PENDING;
    }
}

/*
 * -------------------------------------------------------------------------
 * TkpDrawCheckIndicator --
 *
 *      Called by DisplayButton to draw the indicator for a check
 *      button or radio button.  In spite of the name, this is not
 *      a stub function and it is not called from generic code.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      Draws indicator on the specified drawable.
 * ------------------------------------------------------------------------
 */

void
TkpDrawCheckIndicator(
    Tk_Window tkwin,
    TCL_UNUSED(Display *),
    Drawable d,
    int x,
    int y,
    TCL_UNUSED(Tk_3DBorder),  /* bgBorder */
    XColor *indicatorColor,   /* Color of background square or circle. */
    XColor *selectColor,      /* Color of center dot or checkmark. */
    XColor *disColor,         /* Color of background for a disabled widget. */
    int indicatorSize,        /* Diameter of circle, side of square. */
    int on,
    int disabled,
    int mode)                 /* Check or radio */
{
    int size = indicatorSize;

    TkWaylandDrawingContext dc = {0};

    if (TkWaylandBeginDraw(d, NULL, &dc) != TCL_OK) {
        return;
    }

    /* Background square/circle. */
    nvgBeginPath(dc.vg);
    if (mode == RADIO_BUTTON || mode == RADIO_MENU) {
	nvgCircle(dc.vg, x + size*0.5f, y + size*0.5f, (size-1)*0.5f);
    } else {
	nvgRoundedRect(dc.vg, x + 0.5f, y + 0.5f, size-1, size-1, 2.5f);
    }

    if (disabled && disColor) {
        nvgFillColor(dc.vg, TkWaylandXColorToNVG(disColor));
    } else {
        nvgFillColor(dc.vg, TkWaylandXColorToNVG(indicatorColor));
    }
    nvgFill(dc.vg);
    nvgStrokeColor(dc.vg, TkWaylandXColorToNVG(selectColor));
    nvgStrokeWidth(dc.vg, 1.0f);
    nvgStroke(dc.vg);

    /* Draw check / radio dot / tristate. */
    if (on == 1) {
        if (mode == CHECK_BUTTON || mode == CHECK_MENU) {
            nvgBeginPath(dc.vg);
            nvgMoveTo(dc.vg, x + size*0.25f, y + size*0.5f);
            nvgLineTo(dc.vg, x + size*0.5f,  y + size*0.75f);
            nvgLineTo(dc.vg, x + size*0.75f, y + size*0.25f);
            nvgStrokeColor(dc.vg, TkWaylandXColorToNVG(selectColor));
            nvgStrokeWidth(dc.vg, 2.0f);
	    nvgLineCap(dc.vg, NVG_ROUND);
	    nvgLineJoin(dc.vg, NVG_ROUND);
            nvgStroke(dc.vg);
        } else {
            nvgBeginPath(dc.vg);
            nvgCircle(dc.vg, x + size*0.5f, y + size*0.5f, size*0.25f);
            nvgFillColor(dc.vg, TkWaylandXColorToNVG(selectColor));
            nvgFill(dc.vg);
        }
    } else if (on == 2) {  /* tristate */
        nvgBeginPath(dc.vg);
        nvgMoveTo(dc.vg, x + size*0.25f, y + size*0.5f);
        nvgLineTo(dc.vg, x + size*0.75f, y + size*0.5f);
        nvgStrokeColor(dc.vg, TkWaylandXColorToNVG(selectColor));
        nvgStrokeWidth(dc.vg, 2.0f);
        nvgStroke(dc.vg);
    }

    TkWaylandEndDraw(&dc);
}

/*
 *----------------------------------------------------------------------
 *
 * TkpButtonSetDefaults --
 *
 *	This procedure is invoked before option tables are created for buttons.
 *	It modifies some of the default values to match the current values
 *	defined for this platform.
 *
 * Results:
 *	Some of the default values in *specPtr are modified.
 *
 * Side effects:
 *	No-op on Wayland.
 *
 *----------------------------------------------------------------------
 */

void
TkpButtonSetDefaults()
{
    /*No-op.*/
}

/*
 *----------------------------------------------------------------------
 *
 * TkpDestroyButton --
 *
 *	Free data structures associated with the button control.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Restores the default control state.
 *
 *----------------------------------------------------------------------
 */

void
TkpDestroyButton(
    TkButton *butPtr)
{
 /* no-op */
}

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 */
