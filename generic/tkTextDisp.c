/*
 * tkTextDisp.c --
 *
 *	This module provides facilities to display text widgets. It is the
 *	only place where information is kept about the screen layout of text
 *	widgets. (Well, strictly, each TkTextLine and B-tree node caches its
 *	last observed pixel height, but that information originates here).
 *
 * Copyright © 1992-1994 The Regents of the University of California.
 * Copyright © 1994-1997 Sun Microsystems, Inc.
 *
 * See the file "license.terms" for information on usage and redistribution of
 * this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

#include "tkInt.h"
#include "tkText.h"
#include "tk3d.h"
#include <mojibake.h>

#ifdef _WIN32
#include "tkWinInt.h"
#elif defined(MAC_OSX_TK)
#include "tkMacOSXInt.h"
#elif defined(TK_USE_WAYLAND)
#include "tkWaylandInt.h"
#else
#include "tkUnixInt.h"
#endif

/*
 * "Calculations of line pixel heights and the size of the vertical
 * scrollbar."
 *
 * Given that tag, font and elide changes can happen to large numbers of
 * diverse chunks in a text widget containing megabytes of text, it is not
 * possible to recalculate all affected height information immediately any
 * such change takes place and maintain a responsive user-experience. Yet, for
 * an accurate vertical scrollbar to be drawn, we must know the total number
 * of vertical pixels shown on display versus the number available to be
 * displayed.
 *
 * The way the text widget solves this problem is by maintaining cached line
 * pixel heights (in the BTree for each logical line), and having asynchronous
 * timer callbacks (i) to iterate through the logical lines recalculating
 * their heights, and (ii) to recalculate the vertical scrollbar's position
 * and size.
 *
 * Typically this works well but there are some situations where the overall
 * functional design of this file causes some problems. These problems can
 * only arise because the calculations used to display lines on screen are not
 * connected to those in the iterating-line- recalculation-process.
 *
 * The reason for this disconnect is that the display calculations operate in
 * display lines, and the iteration and cache operates in logical lines.
 * Given that the display calculations both need not contain complete logical
 * lines (at top or bottom of display), and that they do not actually keep
 * track of logical lines (for simplicity of code and historical design), this
 * means a line may be known and drawn with a different pixel height to that
 * which is cached in the BTree, and this might cause some temporary
 * undesirable mismatch between display and the vertical scrollbar.
 *
 * All such mismatches should be temporary, however, since the asynchronous
 * height calculations will always catch up eventually.
 *
 * For further details see the comments before and within the following
 * functions below: LayoutDLine, AsyncUpdateLineMetrics, GetYView,
 * GetYPixelCount, TkTextUpdateOneLine, TkTextUpdateLineMetrics.
 *
 * For details of the way in which the BTree keeps track of pixel heights, see
 * tkTextBTree.c. Basically the BTree maintains two pieces of information: the
 * logical line indices and the pixel height cache.
 */

/*
 * TK_LAYOUT_WITH_BASE_CHUNKS:
 *
 *	With this macro set, collect all char chunks that have no holes
 *	between them, that are on the same line and use the same font and font
 *	size. Allocate the chars of all these chunks, the so-called "stretch",
 *	in a DString in the first chunk, the so-called "base chunk". Use the
 *	base chunk string for measuring and drawing, so that these actions are
 *	always performed with maximum context.
 *
 *	This is necessary for text rendering engines that provide ligatures
 *	and sub-pixel layout, like CoreText on macOS. If we don't do this, the
 *	measuring will change all the time, leading to an ugly "tremble and
 *	shiver" effect. This is because of the continuous splitting and
 *	re-merging of chunks that goes on in a text widget, when the cursor or
 *	the selection move.
 *
 * Side effects:
 *
 *	Memory management changes. Instead of attaching the character data to
 *	the clientData structures of the char chunks, an additional DString is
 *	used. The collection process will even lead to resizing this DString
 *	for large stretches (> TCL_DSTRING_STATIC_SIZE == 200). We could
 *	reduce the overall memory footprint by copying the result to a plain
 *	char array after the line breaking process, but that would complicate
 *	the code and make performance even worse speedwise. See also TODOs.
 *
 * TODOs:
 *
 *    -	Move the character collection process from the LayoutProc into
 *	LayoutDLine(), so that the collection can be done before actual
 *	layout. In this way measuring can look at the following text, too,
 *	right from the beginning. Memory handling can also be improved with
 *	this. Problem: We don't easily know which chunks are adjacent until
 *	all the other chunks have calculated their width. Apparently marks
 *	would return width==0. A separate char collection loop would have to
 *	know these things.
 *
 *    -	Use a new context parameter to pass the context from LayoutDLine() to
 *	the LayoutProc instead of using a global variable like now. Not
 *	pressing until the previous point gets implemented.
 */

/*
 * The following structure describes how to display a range of characters.
 * The information is generated by scanning all of the tags associated with
 * the characters and combining that with default information for the overall
 * widget. These structures form the hash keys for dInfoPtr->styleTable.
 */

typedef struct StyleValues {
    Tk_3DBorder border;		/* Used for drawing background under text.
				 * NULL means use widget background. */
    int borderWidth;		/* Width of 3-D border for background. */
    int relief;			/* 3-D relief for background. */
    Pixmap bgStipple;		/* Stipple bitmap for background. None means
				 * draw solid. */
    XColor *fgColor;		/* Foreground color for text. */
    Tk_Font tkfont;		/* Font for displaying text. */
    Pixmap fgStipple;		/* Stipple bitmap for text and other
				 * foreground stuff. None means draw solid.*/
    int justify;		/* Justification style for text. */
    int lMargin1;		/* Left margin, in pixels, for first display
				 * line of each text line. */
    int lMargin2;		/* Left margin, in pixels, for second and
				 * later display lines of each text line. */
    Tk_3DBorder lMarginColor;	/* Color of left margins (1 and 2). */
    int offset;			/* Offset in pixels of baseline, relative to
				 * baseline of line. */
    int overstrike;		/* Non-zero means draw overstrike through
				 * text. */
    XColor *overstrikeColor;	/* Foreground color for overstrike through
				 * text. */
    int rMargin;		/* Right margin, in pixels. */
    Tk_3DBorder rMarginColor;	/* Color of right margin. */
    int spacing1;		/* Spacing above first dline in text line. */
    int spacing2;		/* Spacing between lines of dline. */
    int spacing3;		/* Spacing below last dline in text line. */
    TkTextTabArray *tabArrayPtr;/* Locations and types of tab stops (may be
				 * NULL). */
    TkTextTabStyle tabStyle;	/* One of TK_TEXT_TABSTYLE_TABULAR
				 * or TK_TEXT_TABSTYLE_WORDPROCESSOR. */
    int underline;		/* Non-zero means draw underline underneath
				 * text. */
    XColor *underlineColor;	/* Foreground color for underline underneath
				 * text. */
    int elide;			/* Zero means draw text, otherwise not. */
    TkWrapMode wrapMode;	/* How to handle wrap-around for this tag.
				 * One of TEXT_WRAPMODE_CHAR,
				 * TEXT_WRAPMODE_NONE or TEXT_WRAPMODE_WORD.*/
    char locale[8];
} StyleValues;

/*
 * The following structure extends the StyleValues structure above with
 * graphics contexts used to actually draw the characters. The entries in
 * dInfoPtr->styleTable point to structures of this type.
 */

typedef struct TextStyle {
    Tcl_Size refCount;		/* Number of times this structure is
				 * referenced in Chunks. */
    GC bgGC;			/* Graphics context for background. None means
				 * use widget background. */
    GC fgGC;			/* Graphics context for foreground. */
    GC ulGC;			/* Graphics context for underline. */
    GC ovGC;			/* Graphics context for overstrike. */
    StyleValues *sValuePtr;	/* Raw information from which GCs were
				 * derived. */
    Tcl_HashEntry *hPtr;	/* Pointer to entry in styleTable. Used to
				 * delete entry. */
} TextStyle;

/*
 * The following macro determines whether two styles have the same background
 * so that, for example, no beveled border should be drawn between them.
 */

#define SAME_BACKGROUND(s1, s2) \
    (((s1)->sValuePtr->border == (s2)->sValuePtr->border) \
	&& ((s1)->sValuePtr->borderWidth == (s2)->sValuePtr->borderWidth) \
	&& ((s1)->sValuePtr->relief == (s2)->sValuePtr->relief) \
	&& ((s1)->sValuePtr->bgStipple == (s2)->sValuePtr->bgStipple))

/*
 * The following macro is used to compare two floating-point numbers to within
 * a certain degree of scale. Direct comparison fails on processors where the
 * processor and memory representations of FP numbers of a particular
 * precision is different (e.g. Intel)
 */

#define FP_EQUAL_SCALE(double1, double2, scaleFactor) \
    (fabs((double1)-(double2))*((scaleFactor)+1.0) < 0.3)

/*
 * Macros to make debugging/testing logging a little easier.
 */

#define LOG(toVar,what)							\
    Tcl_SetVar2(textPtr->interp, toVar, NULL, (what),			\
		TCL_GLOBAL_ONLY|TCL_APPEND_VALUE|TCL_LIST_ELEMENT)
#define CLEAR(var)							\
    Tcl_SetVar2(interp, var, NULL, "", TCL_GLOBAL_ONLY)

/*
 * The following structure describes one line of the display, which may be
 * either part or all of one line of the text.
 */

typedef struct DLine {
    TkTextIndex index;		/* Identifies first character in text that is
				 * displayed on this line. */
    Tcl_Size byteCount;		/* Number of bytes accounted for by this
				 * display line, including a trailing space or
				 * newline that isn't actually displayed. */
    int logicalLinesMerged;	/* Number of extra logical lines merged into
				 * this one due to elided newlines. */
    int y;			/* Y-position at which line is supposed to be
				 * drawn (topmost pixel of rectangular area
				 * occupied by line). */
    int oldY;			/* Y-position at which line currently appears
				 * on display. This is used to move lines by
				 * scrolling rather than re-drawing. If
				 * 'flags' have the OLD_Y_INVALID bit set,
				 * then we will never examine this field
				 * (which means line isn't currently visible
				 * on display and must be redrawn). */
    int height;			/* Height of line, in pixels. */
    int baseline;		/* Offset of text baseline from y, in
				 * pixels. */
    int spaceAbove;		/* How much extra space was added to the top
				 * of the line because of spacing options.
				 * This is included in height and baseline. */
    int spaceBelow;		/* How much extra space was added to the
				 * bottom of the line because of spacing
				 * options. This is included in height. */
    Tk_3DBorder lMarginColor;	/* Background color of the area corresponding
				 * to the left margin of the display line. */
    int lMarginWidth;		/* Pixel width of the area corresponding to
				 * the left margin. */
    Tk_3DBorder rMarginColor;	/* Background color of the area corresponding
				 * to the right margin of the display line. */
    int rMarginWidth;		/* Pixel width of the area corresponding to
				 * the right margin. */
    int length;			/* Total length of line, in pixels. */
    TkTextDispChunk *chunkPtr;	/* Pointer to first chunk in list of all of
				 * those that are displayed on this line of
				 * the screen. */
    struct DLine *nextPtr;	/* Next in list of all display lines for this
				 * window. The list is sorted in order from
				 * top to bottom. Note: the next DLine doesn't
				 * always correspond to the next line of text:
				 * (a) can have multiple DLines for one text
				 * line (wrapping), (b) can have elided newlines,
				 * and (c) can have gaps where DLine's
				 * have been deleted because they're out of
				 * date. */
    int flags;			/* Various flag bits: see below for values. */
} DLine;

/*
 * Flag bits for DLine structures:
 *
 * HAS_3D_BORDER -		Non-zero means that at least one of the chunks
 *				in this line has a 3D border, so it
 *				potentially interacts with 3D borders in
 *				neighboring lines (see DisplayLineBackground).
 * NEW_LAYOUT -			Non-zero means that the line has been
 *				re-layed out since the last time the display
 *				was updated.
 * TOP_LINE -			Non-zero means that this was the top line in
 *				in the window the last time that the window
 *				was laid out. This is important because a line
 *				may be displayed differently if it's at the top
 *				or bottom than if it's in the middle
 *				(e.g. beveled edges aren't displayed for
 *				middle lines if the adjacent line has a
 *				similar background).
 * BOTTOM_LINE -		Non-zero means that this was the bottom line
 *				in the window the last time that the window
 *				was laid out.
 * OLD_Y_INVALID -		The value of oldY in the structure is not
 *				valid or useful and should not be examined.
 *				'oldY' is only useful when the DLine is
 *				currently displayed at a different position
 *				and we wish to re-display it via scrolling, so
 *				this means the DLine needs redrawing.
 */

#define HAS_3D_BORDER	1
#define NEW_LAYOUT	2
#define TOP_LINE	4
#define BOTTOM_LINE	8
#define OLD_Y_INVALID  16

/*
 * Overall display information for a text widget:
 */

typedef struct TextDInfo {
    Tcl_HashTable styleTable;	/* Hash table that maps from StyleValues to
				 * TextStyles for this widget. */
    DLine *dLinePtr;		/* First in list of all display lines for this
				 * widget, in order from top to bottom. */
    int topPixelOffset;		/* Identifies first pixel in top display line
				 * to display in window. */
    int newTopPixelOffset;	/* Desired first pixel in top display line to
				 * display in window. */
    GC copyGC;			/* Graphics context for copying from off-
				 * screen pixmaps onto screen. */
    GC scrollGC;		/* Graphics context for copying from one place
				 * in the window to another (scrolling):
				 * differs from copyGC in that we need to get
				 * GraphicsExpose events. */
    int x;			/* First x-coordinate that may be used for
				 * actually displaying line information.
				 * Leaves space for border, etc. */
    int y;			/* First y-coordinate that may be used for
				 * actually displaying line information.
				 * Leaves space for border, etc. */
    int maxX;			/* First x-coordinate to right of available
				 * space for displaying lines. */
    int maxY;			/* First y-coordinate below available space
				 * for displaying lines. */
    int topOfEof;		/* Top-most pixel (lowest y-value) that has
				 * been drawn in the appropriate fashion for
				 * the portion of the window after the last
				 * line of the text. This field is used to
				 * figure out when to redraw part or all of
				 * the eof field. */

    /*
     * Information used for scrolling:
     */

    int newXPixelOffset;	/* Desired x scroll position, measured as the
				 * number of pixels off-screen to the left for
				 * a line with no left margin. */
    int curXPixelOffset;	/* Actual x scroll position, measured as the
				 * number of pixels off-screen to the left. */
    int maxLength;		/* Length in pixels of longest line that's
				 * visible in window (length may exceed window
				 * size). If there's no wrapping, this will be
				 * zero. */
    double xScrollFirst, xScrollLast;
				/* Most recent values reported to horizontal
				 * scrollbar; used to eliminate unnecessary
				 * reports. */
    double yScrollFirst, yScrollLast;
				/* Most recent values reported to vertical
				 * scrollbar; used to eliminate unnecessary
				 * reports. */

    /*
     * The following information is used to implement scanning:
     */

    int scanMarkXPixel;		/* Pixel index of left edge of the window when
				 * the scan started. */
    int scanMarkX;		/* X-position of mouse at time scan started. */
    int scanTotalYScroll;	/* Total scrolling (in screen pixels) that has
				 * occurred since scanMarkY was set. */
    int scanMarkY;		/* Y-position of mouse at time scan started. */

    /*
     * Miscellaneous information:
     */

    int dLinesInvalidated;	/* This value is set to 1 whenever something
				 * happens that invalidates information in
				 * DLine structures; if a redisplay is in
				 * progress, it will see this and abort the
				 * redisplay. This is needed because, for
				 * example, an embedded window could change
				 * its size when it is first displayed,
				 * invalidating the DLine that is currently
				 * being displayed. If redisplay continues, it
				 * will use freed memory and could dump
				 * core. */
    int flags;			/* Various flag values: see below for
				 * definitions. */
    /*
     * Information used to handle the asynchronous updating of the y-scrollbar
     * and the vertical height calculations:
     */

    int lineMetricUpdateEpoch;	/* Stores a number which is incremented each
				 * time the text widget changes in a
				 * significant way (e.g. resizing or
				 * geometry-influencing tag changes). */
    Tcl_Size currentMetricUpdateLine;/* Stores a counter which is used to iterate
				 * over the logical lines contained in the
				 * widget and update their geometry
				 * calculations, if they are out of date. */
    TkTextIndex metricIndex;	/* If the current metric update line wraps
				 * into very many display lines, then this is
				 * used to keep track of what index we've got
				 * to so far... */
    int metricPixelHeight;	/* ...and this is for the height calculation
				 * so far...*/
    Tcl_Size metricEpoch;		/* ...and this for the epoch of the partial
				 * calculation so it can be cancelled if
				 * things change once more. This field will be
				 * -1 if there is no long-line calculation in
				 * progress, and take a non-negative value if
				 * there is such a calculation in progress. */
    Tcl_Size lastMetricUpdateLine;	/* When the current update line reaches this
				 * line, we are done and should stop the
				 * asychronous callback mechanism. */
    Tcl_TimerToken lineUpdateTimer;
				/* A token pointing to the current line metric
				 * update callback. */
    Tcl_TimerToken scrollbarTimer;
				/* A token pointing to the current scrollbar
				 * update callback. */
} TextDInfo;

/*
 * In TkTextDispChunk structures for character segments, the clientData field
 * points to one of the following structures:
 */

#ifndef TK_LAYOUT_WITH_BASE_CHUNKS

typedef struct CharInfo {
    Tcl_Size numBytes;		/* Number of bytes to display. */
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    char *chars;		/* Pointer to UTF characters to display. */
#else
    char chars[TKFLEXARRAY];		/* UTF characters to display.
				 * Allocated as large as necessary. THIS MUST BE THE LAST
				 * FIELD IN THE STRUCTURE. */
#endif
} CharInfo;

#else /* TK_LAYOUT_WITH_BASE_CHUNKS */

typedef struct CharInfo {
    TkTextDispChunk *baseChunkPtr;
    int baseOffset;		/* Starting offset in base chunk baseChars. */
    Tcl_Size numBytes;		/* Number of bytes that belong to this chunk. */
    int isRtl;			/* Non-zero if this chunk is right-to-left. */
    const char *chars;		/* UTF characters to display. Actually points
				 * into the baseChars of the base chunk. Only
				 * valid after FinalizeBaseChunk(). */
} CharInfo;

/*
 * The BaseCharInfo is a CharInfo with some additional data added.
 */

typedef struct BaseCharInfo {
    CharInfo ci;
    Tcl_DString baseChars;	/* Actual characters for the stretch of text
				 * represented by this base chunk. */
    int width;			/* Width in pixels of the whole string, if
				 * known, else -1. Valid during
				 * LayoutDLine(). */
    bool placed;		/* True once BidiReorderChunks() has assigned
				 * the visual position of the whole string. */
    int originX;		/* Valid if placed: x of the left edge of the
				 * whole string, i.e. the point at which the
				 * string is drawn and measured from. This is
				 * NOT the x of the base chunk once the chunks of
				 * an RTL string have been mirrored. */
    int unitWidth;		/* Valid if placed: pixel width of the whole
				 * string (sum of the widths of its chunks). */
} BaseCharInfo;

/*
 * The base chunk of the stretch being laid out. Layout may run concurrently
 * in several threads, each with its own interpreter and text widgets.
 */

typedef struct {
    TkTextDispChunk *baseCharChunkPtr;
#ifdef _WIN32
    int paraDirClass;		/* Direction class (BIDI_LTR/BIDI_RTL) of the
				 * paragraph of the display line being laid
				 * out, 0 while not known. */
    int lastDirClass;		/* Direction class of the last run laid out on
				 * the display line, 0 if none. */
    int baseDirClass;		/* Direction class of the current base chunk. */
#endif
#ifndef _WIN32
    int paraDirClass;		/* X11/macOS: same meaning as on Windows, see
				 * BidiRunLength. */
    int lastDirClass;
    int baseDirClass;
#endif
} ThreadSpecificData;
static Tcl_ThreadDataKey dataKey;

/*
 * BaseOriginX --
 *
 *	Returns the x coordinate from which the whole string of the base chunk
 *	of ciPtr is drawn and measured.  Until BidiReorderChunks() has placed
 *	the string this is the x of the base chunk.  Afterwards it is the left
 *	edge of the string, which differs from the x of the base chunk when the
 *	chunks of a right-to-left string were mirrored (the base chunk is the
 *	logically first chunk, which is then the rightmost one).  Drawing and
 *	measuring must never depend on where the base chunk itself lies, or the
 *	glyphs jump when a tag splits the string into several chunks.
 */

static inline int
BaseOriginX(
    const CharInfo *ciPtr)
{
    const BaseCharInfo *bciPtr = (const BaseCharInfo *)
	    ciPtr->baseChunkPtr->clientData;

    if (bciPtr != NULL && bciPtr->placed) {
	return bciPtr->originX;
    }
    return ciPtr->baseChunkPtr->x;
}

/*
 * ChunkIsRtl --
 *
 *	Determine if a string of UTF-8 text has RTL base direction, by
 *	scanning for the first Unicode character with a strong bidi category.
 *	RTL strong categories: R (Arabic Letter excluded), AL, RLE, RLO, RLI.
 *	LTR strong categories: L, LRE, LRO, LRI.
 *	This is the Unicode P2/P3 paragraph-direction algorithm applied at
 *	chunk level, which is sufficient for the single-script chunks that
 *	TkTextCharLayoutProc produces.
 *
 * Results:
 *	true if the chunk is RTL, false if LTR or neutral.
 *
 * Side effects:
 *  None.
 */

static bool
ChunkIsRtl(const char *chars, Tcl_Size numBytes)
{
    const char *p = chars;
    const char *end = chars + numBytes;

    while (p < end) {
	int ch;
	Tcl_Size chLen = Tcl_UtfToUniChar(p, &ch);

	if (chLen <= 0) {
	    break;
	}

	/*
	 * Combining marks are not strong characters: UAX #9 rule P2
	 * skips nonspacing marks when searching for the first strong
	 * character, and rule W1 resolves a mark to the class of the
	 * preceding character (to the embedding level at the start of
	 * the text).  Their category is taken from the mojibake Unicode
	 * tables (General_Category Mn, Mc or Me) so that no code-point
	 * ranges are hand-maintained here.  This makes a base-less
	 * vowel point such as an orphan Hebrew nikkud (U+05B0) neutral,
	 * instead of letting it flip the direction of a whole chunk
	 * that actually starts with strong LTR text. [8504cdc7c8]
	 */

	if (mjb_codepoint_is_combining(ch)) {
	    p += chLen;
	    continue;
	}

	/*
	 * Strong RTL ranges (Unicode 15).  We check these first, then LTR.
	 * The first strong character determines the chunk direction (P2/P3).
	 *
	 *   U+0590..U+08FF  Hebrew, Arabic, Syriac, NKo, Samaritan, Mandaic,
	 *                   Arabic Extended-A/B and all related supplements.
	 *                   (Note: 0x0700-0x074F Syriac and 0x07C0-0x07FF NKo
	 *                    are already contained in this single range.)
	 *   U+0780..U+07BF  Thaana  (falls inside the range above; listed
	 *                    separately in comments for clarity)
	 *   U+FB1D..U+FEFF  Hebrew/Arabic Presentation Forms A and B
	 *   U+10800..U+10FFF Historical RTL scripts (Phoenician, Aramaic, …)
	 */

	/* Hebrew, Arabic, Syriac, NKo, Thaana, Samaritan and all supplements */
	if (ch >= 0x0590 && ch <= 0x08FF) {
	    return true;
	}
	/* Hebrew and Arabic presentation forms */
	if (ch >= 0xFB1D && ch <= 0xFEFF) {
	    return true;
	}
	/* Historical RTL scripts */
	if (ch >= 0x10800 && ch <= 0x10FFF) {
	    return true;
	}

	/*
	 * Strong LTR: Basic Latin letters, Latin Extended, Greek, Cyrillic,
	 * CJK Unified, Hangul, Hiragana/Katakana.  Anything alphabetic that
	 * is not caught by the RTL ranges above is LTR for our purposes.
	 */
	if ((ch >= 0x0041 && ch <= 0x005A) ||   /* A-Z */
	    (ch >= 0x0061 && ch <= 0x007A) ||   /* a-z */
	    (ch >= 0x00C0 && ch <= 0x02AF) ||   /* Latin Extended */
	    (ch >= 0x0370 && ch <= 0x03FF) ||   /* Greek */
	    (ch >= 0x0400 && ch <= 0x04FF) ||   /* Cyrillic */
	    (ch >= 0x4E00 && ch <= 0x9FFF) ||   /* CJK Unified */
	    (ch >= 0xAC00 && ch <= 0xD7AF) ||   /* Hangul */
	    (ch >= 0x3040 && ch <= 0x30FF)) {   /* Hiragana/Katakana */
	    return false;
	}

	/* Neutral character (digit, punctuation, whitespace) — keep scanning */
	p += chLen;
    }

    return false; /* neutral / unknown: treat as LTR */
}

#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */

/*
 * Flag values for TextDInfo structures:
 *
 * DINFO_OUT_OF_DATE:		Non-zero means that the DLine structures for
 *				this window are partially or completely out of
 *				date and need to be recomputed.
 * REDRAW_PENDING:		Means that a when-idle handler has been
 *				scheduled to update the display.
 * REDRAW_BORDERS:		Means window border or pad area has
 *				potentially been damaged and must be redrawn.
 * REPICK_NEEDED:		1 means that the widget has been modified in a
 *				way that could change the current character (a
 *				different character might be under the mouse
 *				cursor now). Need to recompute the current
 *				character before the next redisplay.
 * OUT_OF_SYNC			1 means that the last <<WidgetViewSync>> event had
 *				value 0, indicating that the widget is out of sync.
 * LINE_UPDATE_AFTER_REDRAW:	Means that the asynchronous line metrics update
 *				waits for the pending redisplay, and DisplayText
 *				will restart it (used instead of lineUpdateTimer).
 */

#define DINFO_OUT_OF_DATE	1
#define REDRAW_PENDING		2
#define REDRAW_BORDERS		4
#define REPICK_NEEDED		8
#define OUT_OF_SYNC		16
#define LINE_UPDATE_AFTER_REDRAW 32

/*
 * Non-zero if an asynchronous line metrics update is scheduled, either as a
 * timer or waiting for the pending redisplay.
 */

#define LineUpdatePending(dInfoPtr) \
    (((dInfoPtr)->lineUpdateTimer != NULL) \
	    || ((dInfoPtr)->flags & LINE_UPDATE_AFTER_REDRAW))
/*
 * Action values for FreeDLines:
 *
 * DLINE_FREE:		Free the lines, but no need to unlink them from the
 *			current list of actual display lines.
 * DLINE_UNLINK:	Free and unlink from current display.
 * DLINE_FREE_TEMP:	Free, but don't unlink, and also don't set
 *			'dLinesInvalidated'.
 */

#define DLINE_FREE	  0
#define DLINE_UNLINK	  1
#define DLINE_FREE_TEMP	  2

/*
 * The following counters keep statistics about redisplay that can be checked
 * to see how clever this code is at reducing redisplays.
 */

#if 0
static int numRedisplays;	/* Number of calls to DisplayText. */
static int linesRedrawn;	/* Number of calls to DisplayDLine. */
static int numCopies;		/* Number of calls to XCopyArea to copy part
				 * of the screen. */
static int lineHeightsRecalculated;
				/* Number of line layouts purely for height
				 * calculation purposes.*/
#endif

/*
 * Forward declarations for functions defined later in this file:
 */

static void		AdjustForTab(TkText *textPtr,
			    TkTextTabArray *tabArrayPtr, int index,
			    TkTextDispChunk *chunkPtr);
static void		CharBboxProc(TkText *textPtr,
			    TkTextDispChunk *chunkPtr, Tcl_Size index, int y,
			    int lineHeight, int baseline, int *xPtr,
			    int *yPtr, int *widthPtr, int *heightPtr);
static Tcl_Size		CharChunkMeasureChars(TkTextDispChunk *chunkPtr,
			    const char *chars, Tcl_Size charsLen,
			    Tcl_Size start, Tcl_Size end, int startX, int maxX,
			    int flags, int *nextX);
static void		CharDisplayProc(TkText *textPtr,
			    TkTextDispChunk *chunkPtr, int x, int y,
			    int height, int baseline, Display *display,
			    Drawable dst, int screenY);
static Tcl_Size	CharMeasureProc(TkTextDispChunk *chunkPtr, int x);
static void		CharUndisplayProc(TkText *textPtr,
			    TkTextDispChunk *chunkPtr);
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
static void		FinalizeBaseChunk(TkTextDispChunk *additionalChunkPtr);
static void		FreeBaseChunk(TkTextDispChunk *baseChunkPtr);
static bool		IsSameFGStyle(TextStyle *style1, TextStyle *style2);
static void		RemoveFromBaseChunk(TkTextDispChunk *chunkPtr);
static bool	      ChunkIsRtl(const char *chars, Tcl_Size numBytes);

#endif
/*
 * Definitions of elided procs. Compiler can't inline these since we use
 * pointers to these functions. ElideDisplayProc and ElideUndisplayProc are
 * special-cased for speed, as potentially many elided DLine chunks if large,
 * tag toggle-filled elided region.
 */
static void		ElideBboxProc(TkText *textPtr,
			    TkTextDispChunk *chunkPtr, Tcl_Size index, int y,
			    int lineHeight, int baseline, int *xPtr,
			    int *yPtr, int *widthPtr, int *heightPtr);
static Tcl_Size	ElideMeasureProc(TkTextDispChunk *chunkPtr, int x);
static void		DisplayDLine(TkText *textPtr, DLine *dlPtr,
			    DLine *prevPtr, Pixmap pixmap);
static void		DisplayLineBackgroundInner(TkText *textPtr, DLine *dlPtr,
			    DLine *prevPtr, Pixmap pixmap);
static void		DisplayLineBackground(TkText *textPtr, DLine *dlPtr,
			    DLine *prevPtr, Pixmap pixmap);
static void		DisplayText(void *clientData);
static DLine *		FindDLine(TkText *textPtr, DLine *dlPtr,
			    const TkTextIndex *indexPtr);
static void		FreeDLines(TkText *textPtr, DLine *firstPtr,
			    DLine *lastPtr, int action);
static void		FreeStyle(TkText *textPtr, TextStyle *stylePtr);
static TextStyle *	GetStyle(const TkText *textPtr, const TkTextIndex *indexPtr);
static void		GetXView(Tcl_Interp *interp, const TkText *textPtr,
			    int report);
static void		GetYView(Tcl_Interp *interp, TkText *textPtr,
			    int report);
static int		GetYPixelCount(TkText *textPtr, DLine *dlPtr);
static DLine *		LayoutDLine(TkText *textPtr,
			    const TkTextIndex *indexPtr);
static Tcl_Size	MeasureChars(Tk_Font tkfont, const char *source,
			    Tcl_Size maxBytes, Tcl_Size rangeStart, Tcl_Size rangeLength,
			    int startX, int maxX, int flags, int *nextXPtr);
static void		MeasureUp(TkText *textPtr,
			    const TkTextIndex *srcPtr, int distance,
			    TkTextIndex *dstPtr, int *overlap);
static int		NextTabStop(Tk_Font tkfont, int x, int tabOrigin);
static void		UpdateDisplayInfo(TkText *textPtr);
static void		YScrollByLines(TkText *textPtr, int offset);
static void		YScrollByPixels(TkText *textPtr, int offset);
static int		SizeOfTab(TkText *textPtr, TkTextTabStyle tabStyle,
			    TkTextTabArray *tabArrayPtr, int *indexPtr, int x,
			    int maxX);
static void		TextChanged(TkText *textPtr,
			    const TkTextIndex *index1Ptr,
			    const TkTextIndex *index2Ptr);
static void		TextInvalidateRegion(TkText *textPtr, Region region);
static void		TextRedrawTag(TkText *textPtr,
			    TkTextIndex *index1Ptr, TkTextIndex *index2Ptr,
			    TkTextTag *tagPtr, bool withTag);
static void		TextInvalidateLineMetrics(TkText *textPtr,
			    TkTextLine *linePtr, Tcl_Size lineCount, TkTextInvalidateAction action);
static int		CalculateDisplayLineHeight(TkText *textPtr,
			    const TkTextIndex *indexPtr, int *byteCountPtr,
			    int *mergedLinePtr);
static void		DlineIndexOfX(TkText *textPtr,
			    DLine *dlPtr, int x, TkTextIndex *indexPtr);
static int		DlineXOfIndex(TkText *textPtr,
			    DLine *dlPtr, Tcl_Size byteIndex);
static int		TextGetScrollInfoObj(Tcl_Interp *interp,
			    TkText *textPtr, Tcl_Size objc,
			    Tcl_Obj *const objv[], double *dblPtr,
			    int *intPtr);
static void		AsyncUpdateLineMetrics(void *clientData);
static void		RestartLineMetricsUpdate(TkText *textPtr);
static void		GenerateWidgetViewSyncEvent(TkText *textPtr, Bool InSync);
static void		AsyncUpdateYScrollbar(void *clientData);
static bool		IsStartOfNotMergedLine(const TkText *textPtr,
			    const TkTextIndex *indexPtr);

/*
 * Result values returned by TextGetScrollInfoObj:
 */

#define TKTEXT_SCROLL_MOVETO	1
#define TKTEXT_SCROLL_PAGES	2
#define TKTEXT_SCROLL_UNITS	3
#define TKTEXT_SCROLL_ERROR	4
#define TKTEXT_SCROLL_PIXELS	5

/*
 *----------------------------------------------------------------------
 *
 * TkTextCreateDInfo --
 *
 *	This function is called when a new text widget is created. Its job is
 *	to set up display-related information for the widget.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	A TextDInfo data structure is allocated and initialized and attached
 *	to textPtr.
 *
 *----------------------------------------------------------------------
 */

void
TkTextCreateDInfo(
    TkText *textPtr)		/* Overall information for text widget. */
{
    TextDInfo *dInfoPtr;
    XGCValues gcValues;

    dInfoPtr = (TextDInfo *)Tcl_Alloc(sizeof(TextDInfo));
    Tcl_InitHashTable(&dInfoPtr->styleTable, sizeof(StyleValues)/sizeof(int));
    dInfoPtr->dLinePtr = NULL;
    dInfoPtr->copyGC = NULL;
    gcValues.graphics_exposures = True;
    dInfoPtr->scrollGC = Tk_GetGC(textPtr->tkwin, GCGraphicsExposures,
	    &gcValues);
    dInfoPtr->topOfEof = 0;
    dInfoPtr->newXPixelOffset = 0;
    dInfoPtr->curXPixelOffset = 0;
    dInfoPtr->maxLength = 0;
    dInfoPtr->xScrollFirst = -1;
    dInfoPtr->xScrollLast = -1;
    dInfoPtr->yScrollFirst = -1;
    dInfoPtr->yScrollLast = -1;
    dInfoPtr->scanMarkXPixel = 0;
    dInfoPtr->scanMarkX = 0;
    dInfoPtr->scanTotalYScroll = 0;
    dInfoPtr->scanMarkY = 0;
    dInfoPtr->dLinesInvalidated = 0;
    dInfoPtr->flags = 0;
    dInfoPtr->topPixelOffset = 0;
    dInfoPtr->newTopPixelOffset = 0;
    dInfoPtr->currentMetricUpdateLine = -1;
    dInfoPtr->lastMetricUpdateLine = -1;
    dInfoPtr->lineMetricUpdateEpoch = 1;
    dInfoPtr->metricEpoch = -1;
    dInfoPtr->metricIndex.textPtr = NULL;
    dInfoPtr->metricIndex.linePtr = NULL;
    dInfoPtr->lineUpdateTimer = NULL;
    dInfoPtr->scrollbarTimer = NULL;

    textPtr->dInfoPtr = dInfoPtr;
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextFreeDInfo --
 *
 *	This function is called to free up all of the private display
 *	information kept by this file for a text widget.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Lots of resources get freed.
 *
 *----------------------------------------------------------------------
 */

void
TkTextFreeDInfo(
    TkText *textPtr)		/* Overall information for text widget. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;

    /*
     * Be careful to free up styleTable *after* freeing up all the DLines, so
     * that the hash table is still intact to free up the style-related
     * information from the lines. Once the lines are all free then styleTable
     * will be empty.
     */

    FreeDLines(textPtr, dInfoPtr->dLinePtr, NULL, DLINE_UNLINK);
    Tcl_DeleteHashTable(&dInfoPtr->styleTable);
    if (dInfoPtr->copyGC != NULL) {
	Tk_FreeGC(textPtr->display, dInfoPtr->copyGC);
    }
    Tk_FreeGC(textPtr->display, dInfoPtr->scrollGC);
    if (dInfoPtr->flags & REDRAW_PENDING) {
	Tcl_CancelIdleCall(DisplayText, textPtr);
    }
    if (dInfoPtr->lineUpdateTimer != NULL) {
	Tcl_DeleteTimerHandler(dInfoPtr->lineUpdateTimer);
	textPtr->refCount--;
	dInfoPtr->lineUpdateTimer = NULL;
    }
    if (dInfoPtr->flags & LINE_UPDATE_AFTER_REDRAW) {
	textPtr->refCount--;
	dInfoPtr->flags &= ~LINE_UPDATE_AFTER_REDRAW;
    }
    if (dInfoPtr->scrollbarTimer != NULL) {
	Tcl_DeleteTimerHandler(dInfoPtr->scrollbarTimer);
	textPtr->refCount--;
	dInfoPtr->scrollbarTimer = NULL;
    }
    Tcl_Free(dInfoPtr);
}

/*
 *----------------------------------------------------------------------
 *
 * GetStyle --
 *
 *	This function creates all the information needed to display text at a
 *	particular location.
 *
 * Results:
 *	The return value is a pointer to a TextStyle structure that
 *	corresponds to *sValuePtr.
 *
 * Side effects:
 *	A new entry may be created in the style table for the widget.
 *
 *----------------------------------------------------------------------
 */

static TextStyle *
GetStyle(
    const TkText *textPtr,		/* Overall information about text widget. */
    const TkTextIndex *indexPtr)/* The character in the text for which display
				 * information is wanted. */
{
    TkTextTag **tagPtrs;
    TkTextTag *tagPtr;
    StyleValues styleValues;
    TextStyle *stylePtr;
    Tcl_HashEntry *hPtr;
    Tcl_Size numTags, i;
    int isNew;
    int isSelected;
    XGCValues gcValues;
    unsigned long mask;
    /*
     * The variables below keep track of the highest-priority specification
     * that has occurred for each of the various fields of the StyleValues.
     */
    Tcl_Size borderPrio, borderWidthPrio, reliefPrio, bgStipplePrio;
    Tcl_Size fgPrio, fontPrio, fgStipplePrio;
    Tcl_Size underlinePrio, elidePrio, justifyPrio, offsetPrio;
    Tcl_Size lMargin1Prio, lMargin2Prio, rMarginPrio;
    Tcl_Size lMarginColorPrio, rMarginColorPrio, localePrio;
    Tcl_Size spacing1Prio, spacing2Prio, spacing3Prio;
    Tcl_Size overstrikePrio, tabPrio, tabStylePrio, wrapPrio;

    /*
     * Find out what tags are present for the character, then compute a
     * StyleValues structure corresponding to those tags (scan through all of
     * the tags, saving information for the highest-priority tag).
     */

    tagPtrs = TkBTreeGetTags(indexPtr, textPtr, &numTags);
    borderPrio = borderWidthPrio = reliefPrio = bgStipplePrio = -1;
    fgPrio = fontPrio = fgStipplePrio = -1;
    underlinePrio = elidePrio = justifyPrio = offsetPrio = -1;
    lMargin1Prio = lMargin2Prio = rMarginPrio = -1;
    lMarginColorPrio = rMarginColorPrio = localePrio = -1;
    spacing1Prio = spacing2Prio = spacing3Prio = -1;
    overstrikePrio = tabPrio = tabStylePrio = wrapPrio = -1;
    memset(&styleValues, 0, sizeof(StyleValues));
    styleValues.relief = TK_RELIEF_FLAT;
    styleValues.fgColor = textPtr->fgColor;
    styleValues.underlineColor = textPtr->fgColor;
    styleValues.overstrikeColor = textPtr->fgColor;
    styleValues.tkfont = textPtr->tkfont;
    styleValues.justify = TK_JUSTIFY_LEFT;
    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->spacing1Obj, &styleValues.spacing1);
    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->spacing2Obj, &styleValues.spacing2);
    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->spacing3Obj, &styleValues.spacing3);
    styleValues.tabArrayPtr = textPtr->tabArrayPtr;
    styleValues.tabStyle = textPtr->tabStyle;
    styleValues.wrapMode = textPtr->wrapMode;
    styleValues.elide = 0;
    if (textPtr->locale[0]) {
	memcpy(styleValues.locale, textPtr->locale, sizeof(styleValues.locale));
    }
    isSelected = 0;

    for (i = 0 ; i < numTags; i++) {
	if (textPtr->selTagPtr == tagPtrs[i]) {
	    isSelected = 1;
	    break;
	}
    }

    for (i = 0 ; i < numTags; i++) {
	Tk_3DBorder border;
	XColor *fgColor;

	tagPtr = tagPtrs[i];
	border = tagPtr->border;
	fgColor = tagPtr->fgColor;

	/*
	 * If this is the selection tag, and inactiveSelBorder is NULL (the
	 * default on Windows), then we need to skip it if we don't have the
	 * focus.
	 */

	if ((tagPtr == textPtr->selTagPtr) && !(textPtr->flags & GOT_FOCUS)) {
	    if (textPtr->inactiveSelBorder == NULL
#ifdef MAC_OSX_TK
		    /* Don't show inactive selection in disabled widgets. */
		    || textPtr->state == TK_TEXT_STATE_DISABLED
#endif
	    ) {
		continue;
	    }
	    border = textPtr->inactiveSelBorder;
	}

	if ((tagPtr->selBorder != NULL) && (isSelected)) {
	    border = tagPtr->selBorder;
	}

	if ((tagPtr->selFgColor != NULL) && isSelected) {
	    fgColor = tagPtr->selFgColor;
	}

	if ((border != NULL) && (tagPtr->priority > borderPrio)) {
	    styleValues.border = border;
	    borderPrio = tagPtr->priority;
	}
	if (!TkObjIsEmpty(tagPtr->borderWidthObj)
		&& (tagPtr->priority > borderWidthPrio)) {
	    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, tagPtr->borderWidthObj, &styleValues.borderWidth);
	    borderWidthPrio = tagPtr->priority;
	}
	if ((tagPtr->relief != TK_RELIEF_NULL)
		&& (tagPtr->priority > reliefPrio)) {
	    if (styleValues.border == NULL) {
		styleValues.border = textPtr->border;
	    }
	    styleValues.relief = tagPtr->relief;
	    reliefPrio = tagPtr->priority;
	}
	if ((tagPtr->bgStipple != None)
		&& (tagPtr->priority > bgStipplePrio)) {
	    styleValues.bgStipple = tagPtr->bgStipple;
	    bgStipplePrio = tagPtr->priority;
	}
	if ((fgColor != NULL) && (tagPtr->priority > fgPrio)) {
	    styleValues.fgColor = fgColor;
	    fgPrio = tagPtr->priority;
	}
	if ((tagPtr->tkfont != NULL) && (tagPtr->priority > fontPrio)) {
	    styleValues.tkfont = tagPtr->tkfont;
	    fontPrio = tagPtr->priority;
	}
	if ((tagPtr->fgStipple != None)
		&& (tagPtr->priority > fgStipplePrio)) {
	    styleValues.fgStipple = tagPtr->fgStipple;
	    fgStipplePrio = tagPtr->priority;
	}
	if ((tagPtr->justify != TK_JUSTIFY_NULL)
		&& (tagPtr->priority > justifyPrio)) {
	    styleValues.justify = tagPtr->justify;
	    justifyPrio = tagPtr->priority;
	}
	if ((tagPtr->lMargin1Obj != NULL)
		&& (tagPtr->priority > lMargin1Prio)) {
	    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, tagPtr->lMargin1Obj, &styleValues.lMargin1);
	    lMargin1Prio = tagPtr->priority;
	}
	if ((tagPtr->lMargin2Obj != NULL)
		&& (tagPtr->priority > lMargin2Prio)) {
	    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, tagPtr->lMargin2Obj, &styleValues.lMargin2);
	    lMargin2Prio = tagPtr->priority;
	}
	if ((tagPtr->lMarginColor != NULL)
		&& (tagPtr->priority > lMarginColorPrio)) {
	    styleValues.lMarginColor = tagPtr->lMarginColor;
	    lMarginColorPrio = tagPtr->priority;
	}
	if ((tagPtr->offsetObj != NULL)
		&& (tagPtr->priority > offsetPrio)) {
	    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, tagPtr->offsetObj, &styleValues.offset);
	    offsetPrio = tagPtr->priority;
	}
	if ((tagPtr->overstrike >= 0)
		&& (tagPtr->priority > overstrikePrio)) {
	    styleValues.overstrike = tagPtr->overstrike > 0;
	    overstrikePrio = tagPtr->priority;
	    if (tagPtr->overstrikeColor != NULL) {
		styleValues.overstrikeColor = tagPtr->overstrikeColor;
	    } else if (fgColor != NULL) {
		styleValues.overstrikeColor = fgColor;
	    }
	}
	if ((tagPtr->rMarginObj != NULL)
		&& (tagPtr->priority > rMarginPrio)) {
	    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, tagPtr->rMarginObj, &styleValues.rMargin);
	    rMarginPrio = tagPtr->priority;
	}
	if ((tagPtr->rMarginColor != NULL)
		&& (tagPtr->priority > rMarginColorPrio)) {
	    styleValues.rMarginColor = tagPtr->rMarginColor;
	    rMarginColorPrio = tagPtr->priority;
	}
	if ((tagPtr->spacing1Obj != NULL)
		&& (tagPtr->priority > spacing1Prio)) {
	    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, tagPtr->spacing1Obj, &styleValues.spacing1);
	    spacing1Prio = tagPtr->priority;
	}
	if ((tagPtr->spacing2Obj != NULL)
		&& (tagPtr->priority > spacing2Prio)) {
	    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, tagPtr->spacing2Obj, &styleValues.spacing2);
	    spacing2Prio = tagPtr->priority;
	}
	if ((tagPtr->spacing3Obj != NULL)
		&& (tagPtr->priority > spacing3Prio)) {
	    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, tagPtr->spacing3Obj, &styleValues.spacing3);
	    spacing3Prio = tagPtr->priority;
	}
	if ((tagPtr->tabStringPtr != NULL)
		&& (tagPtr->priority > tabPrio)) {
	    styleValues.tabArrayPtr = tagPtr->tabArrayPtr;
	    tabPrio = tagPtr->priority;
	}
	if (((tagPtr->tabStyle == TK_TEXT_TABSTYLE_TABULAR)
		|| (tagPtr->tabStyle == TK_TEXT_TABSTYLE_WORDPROCESSOR))
		&& (tagPtr->priority > tabStylePrio)) {
	    styleValues.tabStyle = tagPtr->tabStyle;
	    tabStylePrio = tagPtr->priority;
	}
	if ((tagPtr->underline >= 0)
		&& (tagPtr->priority > underlinePrio)) {
	    styleValues.underline = tagPtr->underline > 0;
	    underlinePrio = tagPtr->priority;
	    if (tagPtr->underlineColor != NULL) {
		 styleValues.underlineColor = tagPtr->underlineColor;
	    } else if (fgColor != NULL) {
		 styleValues.underlineColor = fgColor;
	    }
	}
	if ((tagPtr->elide >= 0)
		&& (tagPtr->priority > elidePrio)) {
	    styleValues.elide = tagPtr->elide > 0;
	    elidePrio = tagPtr->priority;
	}
	if (((tagPtr->wrapMode == TEXT_WRAPMODE_CHAR) || (tagPtr->wrapMode == TEXT_WRAPMODE_NONE)
		|| (tagPtr->wrapMode == TEXT_WRAPMODE_WORD)) && (tagPtr->priority > wrapPrio)) {
	    styleValues.wrapMode = tagPtr->wrapMode;
	    wrapPrio = tagPtr->priority;
	}
	if ((tagPtr->locale[0])
		&& (tagPtr->priority > localePrio)) {
	    memcpy(styleValues.locale, tagPtr->locale, sizeof(styleValues.locale));
	    localePrio = tagPtr->priority;
	}
    }
    if (tagPtrs != NULL) {
	Tcl_Free(tagPtrs);
    }

    /*
     * Use an existing style if there's one around that matches.
     */

    hPtr = Tcl_CreateHashEntry(&textPtr->dInfoPtr->styleTable,
	    (char *) &styleValues, &isNew);
    if (!isNew) {
	stylePtr = (TextStyle *)Tcl_GetHashValue(hPtr);
	stylePtr->refCount++;
	return stylePtr;
    }

    /*
     * No existing style matched. Make a new one.
     */

    stylePtr = (TextStyle *)Tcl_Alloc(sizeof(TextStyle));
    stylePtr->refCount = 1;
    if (styleValues.border != NULL) {
	gcValues.foreground = Tk_3DBorderColor(styleValues.border)->pixel;
	mask = GCForeground;
	if (styleValues.bgStipple != None) {
	    gcValues.stipple = styleValues.bgStipple;
	    gcValues.fill_style = FillStippled;
	    mask |= GCStipple|GCFillStyle;
	}
	stylePtr->bgGC = Tk_GetGC(textPtr->tkwin, mask, &gcValues);
    } else {
	stylePtr->bgGC = NULL;
    }
    mask = GCFont;
    gcValues.font = Tk_FontId(styleValues.tkfont);
    mask |= GCForeground;
    gcValues.foreground = styleValues.fgColor->pixel;
    if (styleValues.fgStipple != None) {
	gcValues.stipple = styleValues.fgStipple;
	gcValues.fill_style = FillStippled;
	mask |= GCStipple|GCFillStyle;
    }
    stylePtr->fgGC = Tk_GetGC(textPtr->tkwin, mask, &gcValues);
    mask = GCForeground;
    gcValues.foreground = styleValues.underlineColor->pixel;
    stylePtr->ulGC = Tk_GetGC(textPtr->tkwin, mask, &gcValues);
    gcValues.foreground = styleValues.overstrikeColor->pixel;
    stylePtr->ovGC = Tk_GetGC(textPtr->tkwin, mask, &gcValues);
    stylePtr->sValuePtr = (StyleValues *)
	    Tcl_GetHashKey(&textPtr->dInfoPtr->styleTable, hPtr);
    stylePtr->hPtr = hPtr;
    Tcl_SetHashValue(hPtr, stylePtr);
    return stylePtr;
}

/*
 *----------------------------------------------------------------------
 *
 * FreeStyle --
 *
 *	This function is called when a TextStyle structure is no longer
 *	needed. It decrements the reference count and frees up the space for
 *	the style structure if the reference count is 0.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The storage and other resources associated with the style are freed up
 *	if no-one's still using it.
 *
 *----------------------------------------------------------------------
 */

static void
FreeStyle(
    TkText *textPtr,		/* Information about overall widget. */
    TextStyle *stylePtr)
				/* Information about style to free. */
{
    if (stylePtr->refCount-- <= 1) {
	if (stylePtr->bgGC != NULL) {
	    Tk_FreeGC(textPtr->display, stylePtr->bgGC);
	}
	if (stylePtr->fgGC != NULL) {
	    Tk_FreeGC(textPtr->display, stylePtr->fgGC);
	}
	if (stylePtr->ulGC != NULL) {
	    Tk_FreeGC(textPtr->display, stylePtr->ulGC);
	}
	if (stylePtr->ovGC != NULL) {
	    Tk_FreeGC(textPtr->display, stylePtr->ovGC);
	}
	Tcl_DeleteHashEntry(stylePtr->hPtr);
	Tcl_Free(stylePtr);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * IsEntirelyElidedLine --
 *
 *	Determine whether the logical line containing the given index, which
 *	must be at the start of the line, is elided from its beginning to its
 *	end, so that it is laid out as a single zero-height display line.
 *
 * Results:
 *	Returns true if the line is entirely elided, in which case the number
 *	of bytes in the line is stored at *bytesPtr.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static bool
IsEntirelyElidedLine(
    TkText *textPtr,		/* Widget record for text widget. */
    const TkTextIndex *indexPtr,/* Index at the start of a logical line. */
    Tcl_Size *bytesPtr)		/* Where to store the number of bytes in the
				 * line. */
{
    TkTextElideInfo info;
    TkTextSegment *segPtr;
    Tcl_Size maxBytes = 0;
    bool elide;

    if (indexPtr->byteIndex != 0) {
	return false;
    }
    elide = TkTextIsElided(textPtr, indexPtr, &info);
    if (elide) {
	for (segPtr = info.segPtr; segPtr != NULL; segPtr = segPtr->nextPtr) {
	    if (segPtr->size > 0) {
		if (elide == 0) {
		    /*
		     * We toggled a tag and the elide state changed to
		     * visible, and we have something of non-zero size.
		     * Therefore we must bail out.
		     */

		    break;
		}
		maxBytes += segPtr->size;

		/*
		 * Reset tag elide priority, since we're on a new character.
		 */

	    } else if ((segPtr->typePtr == &tkTextToggleOffType)
		    || (segPtr->typePtr == &tkTextToggleOnType)) {
		TkTextTag *tagPtr = segPtr->body.toggle.tagPtr;

		/*
		 * The elide state only changes if this tag is either the
		 * current highest priority tag (and is therefore being
		 * toggled off), or it's a new tag with higher priority.
		 */

		if (tagPtr->elide >= 0) {
		    info.tagCnts[tagPtr->priority]++;
		    if (info.tagCnts[tagPtr->priority] & 1) {
			info.tagPtrs[tagPtr->priority] = tagPtr;
		    }
		    if (tagPtr->priority >= info.elidePriority) {
			if (segPtr->typePtr == &tkTextToggleOffType) {
			    /*
			     * If it is being toggled off, and it has an elide
			     * string, it must actually be the current highest
			     * priority tag, so this check is redundant:
			     */

			    if (tagPtr->priority != info.elidePriority) {
				Tcl_Panic("Bad tag priority being toggled off");
			    }

			    /*
			     * Find previous elide tag, if any (if not then
			     * elide will be zero, of course).
			     */

			    elide = 0;
			    while (--info.elidePriority > 0) {
				if (info.tagCnts[info.elidePriority] & 1) {
				    elide = info.tagPtrs[info.elidePriority]
					    ->elide > 0;
				    break;
				}
			    }
			} else {
			    elide = tagPtr->elide > 0;
			    info.elidePriority = tagPtr->priority;
			}
		    }
		}
	    }
	}
    }
    TkTextFreeElideInfo(&info);
    if (elide) {
	*bytesPtr = maxBytes;
    }
    return elide;
}

/*
 *----------------------------------------------------------------------
 *
 * ChunkBidiDir --
 *
	Tri-state version of ChunkIsRtl: returns the strong bidi direction
	of a chunk.  0 = neutral (no strong direction), 1 = LTR, 2 = RTL.
	The strong ranges mirror ChunkIsRtl.
 *
 * Results:
	0, 1 or 2 as described above.
 *
 * Side effects:
 *  None.
 *
 *----------------------------------------------------------------------
 */

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
static int
ChunkBidiDir(
    const char *chars,
    Tcl_Size numBytes)
{
    const char *p = chars;
    const char *end = chars + numBytes;

    if (chars == NULL) {
	return 0;
    }
    while (p < end) {
	int ch;
	Tcl_Size chLen = Tcl_UtfToUniChar(p, &ch);

	if (chLen <= 0) {
	    break;
	}
	/* Hebrew, Arabic, Syriac, NKo, Thaana, Samaritan and supplements */
	if (ch >= 0x0590 && ch <= 0x08FF) {
	    return 2;
	}
	/* Hebrew and Arabic presentation forms */
	if (ch >= 0xFB1D && ch <= 0xFEFF) {
	    return 2;
	}
	/* Historical RTL scripts */
	if (ch >= 0x10800 && ch <= 0x10FFF) {
	    return 2;
	}
	/* Any other letter is a strong LTR for our purposes. */
	if (Tcl_UniCharIsAlpha(ch)) {
	    return 1;
	}
	p += chLen;
    }
    return 0;
}
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */

#if defined(_WIN32) || defined(TK_LAYOUT_WITH_BASE_CHUNKS)
/*
 *----------------------------------------------------------------------
 *
 * BidiClusterClass, BidiParagraphClass, BidiRunLength, ChunkHasDigit --
 *
 *	The font backends (Uniscribe on Windows, HarfBuzz/SheenBidi on
 *	X11, CoreText on macOS) shape and draw a whole base string in
 *	visual order, whereas the geometry of the text widget (the chunk
 *	extents the "sel" background, hit testing and insertion cursor
 *	are computed from) is that of one direction: logical order, or
 *	mirrored for a string that starts with right-to-left text.  For
 *	a string that mixes directions ("abc <hebrew> 123") the two do
 *	not agree: the geometry of the right-to-left part is a mirror
 *	image of what is drawn, the highlight jumps about as the
 *	selection grows, and on X11/macOS the logical-prefix
 *	measurements are not monotonic in x, so glyphs appear to change
 *	order while the selection grows.
 *
 *	The cure is to never hand the font engine, and never describe
 *	the geometry of, a string with more than one resolved direction:
 *	LayoutDLine ends the chunk, and the base chunk, wherever the
 *	(resolved) direction changes.  BidiReorderChunks then puts the
 *	runs in visual order (UAX #9, L2), one unit per base chunk,
 *	exactly as it does for the chunks of a string with different
 *	styles.  Text with one direction (all pure left-to-right and all
 *	pure right-to-left text) is not split at all.
 *
 *	The direction of a run is resolved like UAX #9 does it: letters
 *	and digits are strong left to right, Hebrew and Arabic letters
 *	strong right to left; a combining mark or a joiner follows its
 *	grapheme cluster; neutrals between two runs of the same direction
 *	take it, else the one of the paragraph, which is that of the
 *	first strong character.
 *
 *	Fast path: a chunk / display line with no strong RTL character
 *	cannot contain a direction change, so LayoutDLine and
 *	BidiReorderChunks skip the paragraph / run scans and the
 *	ChunkHasDigit rescan for it (BidiTextHasRtl).  The one
 *	exception is a chunk that starts with a dangling combining
 *	mark, which still goes through BidiRunLength so the mark
 *	stays with its base.  Pure LTR text -- ASCII, Thai, Lao,
 *	Khmer, Myanmar, ... -- therefore pays one cheap scan
 *	instead of the full bidi machinery on every chunk.
 *
 *----------------------------------------------------------------------
 */

enum { BIDI_NEUTRAL = 0, BIDI_LTR = 1, BIDI_RTL = 2 };
#define BIDI_RUN_WINDOW 1024

static int
BidiClusterClass(
    const char *s,
    Tcl_Size n,
    Tcl_Size pos,
    Tcl_Size *endPtr)
{
    unsigned char b = (unsigned char) s[pos];
    int ch = 0;
    Tcl_Size len;
    size_t end;
    mjb_character c;

    if (b < 0x80 && (pos + 1 >= n || (unsigned char) s[pos + 1] < 0x80)) {
	*endPtr = pos + 1;
	return ((b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')
		|| (b >= '0' && b <= '9')) ? BIDI_LTR : BIDI_NEUTRAL;
    }
    len = Tcl_UtfToUniChar(s + pos, &ch);
    if (len <= 0) {
	len = 1;
    }
    *endPtr = pos + len;
    if (mojibake_grapheme_next(s, (size_t) n, (size_t) pos, &end)
	    && end > (size_t) (pos + len) && end <= (size_t) n) {
	*endPtr = (Tcl_Size) end;
    }
    if (ch < 0x80) {
	return ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
		|| (ch >= '0' && ch <= '9')) ? BIDI_LTR : BIDI_NEUTRAL;
    }
    if (mjb_codepoint_info((mjb_codepoint) ch, &c) == MJB_STATUS_OK) {
	if (c.bidirectional == MJB_PR_BIDI_CLASS_L) {
	    return BIDI_LTR;
	}
	if (c.bidirectional == MJB_PR_BIDI_CLASS_R
		|| c.bidirectional == MJB_PR_BIDI_CLASS_AL) {
	    return BIDI_RTL;
	}
    }
    if (Tcl_UniCharIsAlpha(ch) || Tcl_UniCharIsDigit(ch)) {
	return BIDI_LTR;
    }
    return BIDI_NEUTRAL;
}

/* Direction of the first strong letter in s[0..n), 0 if there is none. */

static int
BidiParagraphClass(
    const char *s,
    Tcl_Size n)
{
    Tcl_Size pos = 0, end;

    while (pos < n && pos < BIDI_RUN_WINDOW) {
	int c = BidiClusterClass(s, n, pos, &end);

	if (c != BIDI_NEUTRAL) {
	    const char *q = s + pos;
	    int ch;

	    /* Digits are strong here, but they do not give the paragraph its
	     * direction (UAX #9, P2). */
	    if (c == BIDI_LTR && Tcl_UtfToUniChar(q, &ch) > 0
		    && Tcl_UniCharIsDigit(ch)) {
		pos = end;
		continue;
	    }
	    return c;
	}
	pos = end;
    }
    return BIDI_NEUTRAL;
}

/*
 *----------------------------------------------------------------------
 * BidiTextHasRtl --
 *
 *	Fast-path gate for the whole bidi split: true if s[0..n) contains
 *	a strong RTL character.  A single pass over Tcl chars, no
 *	mojibake calls, no grapheme work.  ASCII bytes are skipped
 *	inline, so pure ASCII / Thai / Lao / Khmer / Myanmar text --
 *	which has no RTL -- costs one cheap scan instead of a
 *	BidiParagraphClass + BidiRunLength scan with a
 *	mojibake_grapheme_next call per cluster, plus a ChunkHasDigit
 *	rescan.  The ranges mirror ChunkBidiDir, so a line this reports
 *	as RTL-free is one BidiRunLength would also report as
 *	single-direction LTR.  Must stay in sync with ChunkBidiDir.
 *
 * Results:
 *	True if any strong RTL character is present.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static bool
BidiTextHasRtl(
    const char *s,
    Tcl_Size n)
{
    Tcl_Size pos = 0;

    while (pos < n) {
	unsigned char b = (unsigned char) s[pos];
	int ch;
	Tcl_Size len;

	if (b < 0x80) {
	    pos++;
	    continue;
	}
	len = Tcl_UtfToUniChar(s + pos, &ch);
	if (len <= 0) {
	    pos++;
	    continue;
	}
	if ((ch >= 0x0590 && ch <= 0x08FF)
		|| (ch >= 0xFB1D && ch <= 0xFEFF)
		|| (ch >= 0x10800 && ch <= 0x10FFF)) {
	    return true;
	}
	pos += len;
    }
    return false;
}

/*
 *----------------------------------------------------------------------
 * BidiHasStrongLetter --
 *
 *	True if s[0..n) contains a strong letter (alphabetic, not a
 *	digit).  Used by the fast path to set the paragraph direction:
 *	digits do not give a paragraph its direction (UAX #9, P2), and
 *	a neutral-only chunk must leave paraDirClass at NEUTRAL so a
 *	later RTL chunk can still set it.  Since the fast path has
 *	already established there is no RTL in s, any strong letter
 *	here is LTR.
 *
 * Results:
 *	True if a strong letter is present.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static bool
BidiHasStrongLetter(
    const char *s,
    Tcl_Size n)
{
    Tcl_Size pos = 0;

    while (pos < n) {
	unsigned char b = (unsigned char) s[pos];
	int ch;
	Tcl_Size len;

	if (b < 0x80) {
	    if ((b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')) {
		return true;
	    }
	    pos++;
	    continue;
	}
	len = Tcl_UtfToUniChar(s + pos, &ch);
	if (len <= 0) {
	    pos++;
	    continue;
	}
	if (Tcl_UniCharIsAlpha(ch)) {
	    return true;
	}
	pos += len;
    }
    return false;
}

/*
 *----------------------------------------------------------------------
 * BidiLeadingMarksLength --
 *
 *	Length in bytes of the first character of s if it is a dangling
 *	combining mark / joiner / variation selector, or 0 if s does
 *	not start with one.  This is the one piece of BidiRunLength
 *	that must still run on an RTL-free line: a chunk can start in
 *	the middle of a grapheme cluster (a Thai tone mark, an Arabic
 *	harakat, the ZWJ in an emoji sequence) when a tag / selection /
 *	cursor boundary falls between Tcl chars of one grapheme, and
 *	that mark must stay in the previous base chunk to be shaped
 *	with its base.  Checking only the first character here keeps
 *	the fast path cheap: the common case (first char is not a
 *	mark) is a single Tcl_UtfToUniChar call.
 *
 * Results:
 *	Byte length of the first char if it is a leading mark, else 0.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static Tcl_Size
BidiLeadingMarksLength(
    const char *s,
    Tcl_Size n)
{
    int ch;
    Tcl_Size len;

    if (n <= 0) {
	return 0;
    }
    len = Tcl_UtfToUniChar(s, &ch);
    if (len <= 0) {
	return 0;
    }
    if (!mjb_codepoint_is_combining(ch) && ch != 0x200D
	    && ch != 0xFE0E && ch != 0xFE0F) {
	return 0;
    }
    return len;
}

/*
 * BidiEndsStretch --
 *
 *	True if a chunk of direction runCls cannot join a base chunk of
 *	direction baseCls. Zero means that no direction was determined, which
 *	is the case for text without any RTL: such a stretch is LTR. Comparing
 *	it literally ended the stretch before a combining mark whenever the
 *	insertion cursor split a cluster, so the mark was shaped on its own.
 */

static bool
BidiEndsStretch(
    int baseCls,
    int runCls)
{
    return runCls != 0 && runCls != (baseCls != 0 ? baseCls : BIDI_LTR);
}

/*
 *----------------------------------------------------------------------
 * BidiRunLength --
 *
 * Returns the length in bytes of the run which starts at s, at a cluster
 * boundary, and stores its direction in *clsPtr.  prev is the direction of
 * the run laid out before it, para that of the paragraph (0 if not known).
 *
 * Results:
 *	Byte length of run.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static Tcl_Size
BidiRunLength(
    const char *s,
    Tcl_Size n,
    int prev,
    int para,
    int *clsPtr)
{
    Tcl_Size pos = 0, end, lead, uEnd;
    int cls = BIDI_NEUTRAL, c;

    if (para == BIDI_NEUTRAL) {
	para = BIDI_LTR;
    }
    if (prev == BIDI_NEUTRAL) {
	prev = para;
    }

    /*
     * A chunk can start in the middle of a grapheme cluster: the
     * insertion cursor, a tag boundary, or a selection edge splits the
     * segment there, so the first cluster of this chunk is a dangling
     * combining mark / joiner / variation selector whose base is in
     * the previous chunk -- e.g. the U+0304 in a + U+0304, an Arabic
     * harakat, a Thai tone mark, or the ZWJ in an emoji sequence.
     * UAX #9 W1 resolves such a mark to the class of the preceding
     * character, i.e. to the previous run, not to the strong character
     * that happens to follow it in this chunk.  Classifying it as
     * neutral (as BidiClusterClass does) lets BidiRunLength hand it
     * to the following run, or strand it as its own neutral run:
     * LayoutDLine then finalizes the base chunk there, the mark is
     * shaped on its own by the backend, and it jumps to a different
     * x / reshapes every time the cursor moves across it.  Consume
     * the whole leading run of dangling marks here and return it as
     * a run of the previous direction, so it stays in the previous
     * base chunk and is shaped with its base.  The next chunk then
     * starts at a real strong cluster and is classified on its own
     * merits.
     */
    {
	Tcl_Size markEnd = 0;
	while (markEnd < n) {
	    int mch;
	    Tcl_Size mLen = Tcl_UtfToUniChar(s + markEnd, &mch);
	    Tcl_Size mClusterEnd;
	    if (mLen <= 0) {
		break;
	    }
	    if (!mjb_codepoint_is_combining(mch) && mch != 0x200D
		    && mch != 0xFE0E && mch != 0xFE0F) {
		break;
	    }
	    if (BidiClusterClass(s, n, markEnd, &mClusterEnd) == BIDI_NEUTRAL
		    || mClusterEnd <= markEnd) {
		mClusterEnd = markEnd + mLen;
	    }
	    markEnd = mClusterEnd;
	}
	if (markEnd > 0) {
	    *clsPtr = prev;
	    return markEnd;
	}
    }

    /* Leading neutrals, then the first strong cluster. */

    while (pos < n) {
	c = BidiClusterClass(s, n, pos, &end);
	if (c != BIDI_NEUTRAL) {
	    cls = c;
	    break;
	}
	pos = end;
	if (pos >= BIDI_RUN_WINDOW) {
	    break;
	}
    }
    if (cls == BIDI_NEUTRAL) {
	*clsPtr = para;
	return (pos > 0) ? pos : n;
    }
    lead = pos;
    if (lead > 0 && prev != cls && para == prev) {
	/* The neutrals take the direction of the previous run. */
	*clsPtr = prev;
	return lead;
    }

    uEnd = lead;
    while (pos < n) {
	c = BidiClusterClass(s, n, pos, &end);
	if (c == BIDI_NEUTRAL) {
	    pos = end;
	} else if (c == cls) {
	    pos = end;
	    uEnd = end;
	} else {
	    /* Strong text of the other direction: the neutrals before it
	     * take the paragraph direction. */
	    *clsPtr = cls;
	    return (para == cls) ? pos : uEnd;
	}
	if (pos >= BIDI_RUN_WINDOW) {
	    break;
	}
    }
    *clsPtr = cls;
    if (pos >= n) {
	return (para == cls) ? n : uEnd;
    }
    return pos;
}

/*
 *----------------------------------------------------------------------
 * ChunkHasDigit--
 *
 * Determines if a chunk has contains a digit.
 *
 * Results:
 *	True if yes, otherwise false.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static bool
ChunkHasDigit(
    const char *chars,
    Tcl_Size numBytes)
{
    const char *p = chars, *end = chars + numBytes;

    while (p < end) {
	int ch;
	Tcl_Size chLen = Tcl_UtfToUniChar(p, &ch);

	if (chLen <= 0) {
	    break;
	}
	if (Tcl_UniCharIsDigit(ch)) {
	    return true;
	}
	p += chLen;
    }
    return false;
}

#ifndef _WIN32
/*
 *----------------------------------------------------------------------
 * BidiLookaheadText --
 *
 *	Collect the text a run is classified from: the rest of this chunk
 *	(maxBytes of segPtr, from byteOffset) followed by the text of the
 *	char segments that follow it directly.  Tags (the "sel" tag in
 *	particular) cut the text into segments at arbitrary places, and the
 *	direction given to neutrals at a cut depends on what lies beyond it.
 *	Classifying one segment at a time therefore changes the placement of
 *	neutrals (and of the paragraph direction, when the first segment has
 *	no strong letter) whenever the selection edge moves, which is a
 *	highlight that shimmers while dragging.  Classifying across the cut
 *	gives the same runs wherever the text is split.  A tab, a newline or
 *	any non-text segment ends the context.
 *
 * Results:
 *	Classifies segment.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static void
BidiLookaheadText(
    TkTextSegment *segPtr,
    Tcl_Size byteOffset,
    Tcl_Size maxBytes,
    bool gotTab,
    Tcl_DString *dsPtr)
{
    TkTextSegment *nextSegPtr;

    /*
     * Cap the lookahead at BIDI_RUN_WINDOW bytes from the chunk start:
     * BidiParagraphClass and BidiRunLength both stop at the window, so
     * text beyond it cannot change this chunk's run classification.
     * Appending the whole remainder (maxBytes, up to the rest of an
     * 81000-char segment in wrap_time.tcl) and then scanning it in
     * BidiTextHasRtl made the fast-path gate O(remainder) per display
     * line -- quadratic overall, and slower than the capped scans it
     * replaced.  The following-segment walk is likewise capped at the
     * window total, not at maxBytes + window.
     */
    {
	Tcl_Size first = maxBytes < BIDI_RUN_WINDOW ? maxBytes : BIDI_RUN_WINDOW;

	Tcl_DStringAppend(dsPtr, segPtr->body.chars + byteOffset, first);
    }
    if (gotTab || (maxBytes > 0
	    && segPtr->body.chars[byteOffset + maxBytes - 1] == '\n')
	    || byteOffset + maxBytes < segPtr->size
	    || maxBytes >= BIDI_RUN_WINDOW) {
	return;
    }
    for (nextSegPtr = segPtr->nextPtr; nextSegPtr != NULL
	    && Tcl_DStringLength(dsPtr) < BIDI_RUN_WINDOW;
	    nextSegPtr = nextSegPtr->nextPtr) {
	const char *q, *e;

	if (nextSegPtr->size == 0) {
	    continue;		/* Mark or the like. */
	}
	if (nextSegPtr->typePtr != &tkTextCharType) {
	    break;
	}
	q = nextSegPtr->body.chars;
	e = q + nextSegPtr->size;

	while (q < e && *q != '\t' && *q != '\n') {
	    q++;
	}
	Tcl_DStringAppend(dsPtr, nextSegPtr->body.chars,
		q - nextSegPtr->body.chars);
	if (q < e) {
	    break;
	}
    }
}
#endif /* !_WIN32 */
#endif /* _WIN32 || TK_LAYOUT_WITH_BASE_CHUNKS */


/*
 *----------------------------------------------------------------------
 *
 * BidiReorderChunks --
 *
 *	Assign the visual x positions of the chunks of a display line.
 *	LayoutDLine lays chunks out left-to-right in logical order.  The font
 *	backends draw the whole string of a base chunk (the stretch of
 *	consecutive chunks with the same font, whatever their tags) in context
 *	and in visual order, so what must be fixed up is where each chunk
 *	*lies*, because its x is used for the background (the "sel" highlight
 *	included), for hit testing and for the bounding boxes.
 *
 *	Two levels are handled, both independent of how tags split the text
 *	into chunks, so that a tag boundary never changes the picture:
 *
 *	1. Inside a string (all chunks sharing one base chunk) whose own
 *	   direction is RTL the chunks are mirrored: the logically first chunk
 *	   is the rightmost one.  The glyphs are not moved: they are drawn from
 *	   the left edge of the string (BaseCharInfo.originX), which is never
 *	   changed by the mirroring.
 *
 *	2. The strings (units) of the line are reordered per UAX #9 (rule L2)
 *	   using the paragraph direction of the line (first strong unit), so
 *	   that strings with different fonts also follow the reading order.
 *
 *	Embedded windows and images, and tab stops, never move: they delimit
 *	groups that are reordered independently.  Zero-width chunks (the
 *	insertion cursor) follow the string they are attached to.
 *
 *	Simplification: European numbers are treated as neutrals.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The x positions of the chunks of dlPtr are reassigned, and the origin
 *	and width of each string are recorded in its BaseCharInfo.  Total
 *	width and chunk widths are unchanged.  Lines without any chunk that
 *	starts with RTL text are left untouched.
 *
 *----------------------------------------------------------------------
 */

typedef struct BidiUnit {
    int first, last;		/* Range of indices in the chunk array. */
    TkTextDispChunk *base;	/* Base chunk of the string, NULL for a
				 * barrier (window, image, ...). */
    int x0, width;		/* Logical x and width of the unit. */
    int dir;			/* Direction of the string itself: 0 neutral,
				 * 1 LTR, 2 RTL (see ChunkBidiDir). */
    int resolved;		/* 1 or 2: direction used for placement. */
    int level;			/* Embedding level. */
    int newX;			/* Resulting left edge. */
    bool endsGroup;		/* Nothing may be reordered across the end of
				 * this unit (barrier, or ends in a tab). */
    bool weakL;			/* Windows: the unit has digits but no letter;
				 * it is left to right whatever surrounds it. */
} BidiUnit;


static void
BidiReorderChunks(
    DLine *dlPtr)		/* Display line to reorder. */
{
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    TkTextDispChunk *chunkPtr, **chunks;
    BidiUnit *units;
    int *order;
    int nChunks = 0, nUnits = 0, i, j, k, g, gEnd, paraLevel = 0;
    bool anyRtl = false, haveStrong = false;

    for (chunkPtr = dlPtr->chunkPtr; chunkPtr != NULL;
	    chunkPtr = chunkPtr->nextPtr) {
	nChunks++;
    }

    if (nChunks == 0) {
	return;
    }

    chunks = (TkTextDispChunk **)Tcl_Alloc(nChunks * sizeof(*chunks));
    units = (BidiUnit *)Tcl_Alloc(nChunks * sizeof(*units));
    order = (int *)Tcl_Alloc(nChunks * sizeof(int));

    i = 0;
    for (chunkPtr = dlPtr->chunkPtr; chunkPtr != NULL;
	    chunkPtr = chunkPtr->nextPtr) {
	chunks[i++] = chunkPtr;
    }

    /*
     * Build the units: consecutive char chunks of the same base chunk;
     * zero-width chunks are attached to the preceding char unit; any other
     * chunk is a barrier of its own.
     */

    for (i = 0; i < nChunks; i++) {
	CharInfo *ciPtr = (CharInfo *)chunks[i]->clientData;
	TkTextDispChunk *base = NULL;

	if (chunks[i]->displayProc == CharDisplayProc && ciPtr != NULL
		&& ciPtr->baseChunkPtr != NULL
		&& ciPtr->baseChunkPtr->clientData != NULL) {
	    base = ciPtr->baseChunkPtr;
	}
	if (base != NULL && nUnits > 0 && units[nUnits-1].base == base) {
	    units[nUnits-1].last = i;
	} else if (base != NULL && nUnits > 0 && units[nUnits-1].base == NULL
		&& units[nUnits-1].first == units[nUnits-1].last
		&& chunks[units[nUnits-1].first]->width == 0
		&& chunks[units[nUnits-1].first]->x == chunks[i]->x) {
	    /*
	     * A zero-width chunk at the start of the line (typically the
	     * insertion cursor at index 0, before the first character of the
	     * string) is attached to the FOLLOWING string, not to a previous
	     * one.  Otherwise it would become a barrier of its own and stay
	     * at its logical (left) position, so the caret at the start of a
	     * pure RTL cluster could never sit at the right margin, which is
	     * where the logically first character of RTL text is inserted.
	     * By adopting the string's base chunk, the caret is mirrored
	     * together with the string and lands on its right edge.
	     */

	    units[nUnits-1].base = base;
	    units[nUnits-1].last = i;
	} else if (base == NULL && chunks[i]->width == 0 && nUnits > 0
		&& units[nUnits-1].base != NULL) {
	    units[nUnits-1].last = i;
	} else {
	    units[nUnits].first = units[nUnits].last = i;
	    units[nUnits].base = base;
	    nUnits++;
	}
    }

    for (i = 0; i < nUnits; i++) {
	BidiUnit *u = &units[i];
	TkTextDispChunk *lastPtr = chunks[u->last];
	int endX = lastPtr->x + lastPtr->width;

	u->x0 = chunks[u->first]->x;
	u->width = endX - u->x0;
	u->endsGroup = (u->base == NULL);
	u->dir = 0;
	u->weakL = false;
	if (u->base != NULL) {
	    BaseCharInfo *bciPtr = (BaseCharInfo *)u->base->clientData;

	    u->dir = ChunkBidiDir(Tcl_DStringValue(&bciPtr->baseChars),
		    Tcl_DStringLength(&bciPtr->baseChars));
		if (u->dir == 2) {
		    anyRtl = true;
		}
	    /* weakL is deliberately NOT computed here: ChunkHasDigit
	     * rescans the whole unit, and it is only needed if the
	     * line contains RTL at all (see below).  On RTL-free
	     * lines -- ASCII, Thai, Lao, ... -- that rescan was pure
	     * overhead on every unit of every display line. */
	    for (j = u->last; j >= u->first; j--) {
		CharInfo *ciPtr = (CharInfo *)chunks[j]->clientData;

		if (chunks[j]->displayProc == CharDisplayProc
			&& ciPtr != NULL && ciPtr->numBytes > 0) {
		    const char *p = ciPtr->chars;

		    if (p != NULL && p[ciPtr->numBytes - 1] == '\t') {
			u->endsGroup = true;
		    }
		    break;
		}
	    }
	    if (!haveStrong && u->dir != 0) {
		haveStrong = true;
		paraLevel = (u->dir == 2) ? 1 : 0;	/* P2, P3 */
	    }
	}
    }

    if (!anyRtl) {
	Tcl_Free(chunks);
	Tcl_Free(units);
	Tcl_Free(order);
	return;
    }

    /*
     * Only now that RTL is known to be present is ChunkHasDigit
     * worth paying for: weakL (a neutral unit with digits but no
     * letter) only matters to the neutral-resolution below.
     */

    for (i = 0; i < nUnits; i++) {
	BidiUnit *u = &units[i];

	if (u->base != NULL && u->dir == 0) {
	    BaseCharInfo *bciPtr = (BaseCharInfo *)u->base->clientData;

	    u->weakL = ChunkHasDigit(
		    Tcl_DStringValue(&bciPtr->baseChars),
		    Tcl_DStringLength(&bciPtr->baseChars));
	}
    }

    /*
     * Resolve neutrals (N1/N2) and assign levels, group by group.  The
     * sos/eos of a group is the paragraph direction.
     */

    for (g = 0; g < nUnits; g = gEnd + 1) {
	int pdir = paraLevel ? 2 : 1, maxLevel = 0, minOdd = 255;

	for (gEnd = g; gEnd < nUnits - 1 && !units[gEnd].endsGroup; gEnd++) {
	    ;
	}
	for (i = g; i <= gEnd; i++) {
	    if (units[i].base == NULL) {
		units[i].resolved = pdir;		/* Barrier. */
	    } else if (units[i].dir != 0) {
		units[i].resolved = units[i].dir;
	    } else if (units[i].weakL) {
		units[i].resolved = 1;
	    } else {
		int before = (i > g) ? units[i-1].resolved : pdir;
		int after = pdir;

		for (k = i; k <= gEnd && units[k].base != NULL
			&& units[k].dir == 0; k++) {
		    ;
		}
		if (k <= gEnd && units[k].base != NULL) {
		    after = units[k].dir;
		}
		units[i].resolved = (before == after) ? before : pdir;
	    }
	    units[i].level = (units[i].resolved == 2) ? 1 : (paraLevel ? 2 : 0);
	    if (units[i].level > maxLevel) {
		maxLevel = units[i].level;
	    }
	    if ((units[i].level & 1) && units[i].level < minOdd) {
		minOdd = units[i].level;
	    }
	}
	if (paraLevel && minOdd > 1) {
	    minOdd = 1;
	}

	/*
	 * Rule L2: from the highest level down to the lowest odd level,
	 * reverse every maximal run of units at that level or higher.
	 */

	for (i = g; i <= gEnd; i++) {
	    order[i] = i;
	}
	for (k = maxLevel; k >= minOdd && k > 0; k--) {
	    for (i = g; i <= gEnd; i++) {
		if (units[order[i]].level < k) {
		    continue;
		}
		for (j = i; j < gEnd && units[order[j+1]].level >= k; j++) {
		    ;
		}
		for (int lo = i, hi = j; lo < hi; lo++, hi--) {
		    int t = order[lo];

		    order[lo] = order[hi];
		    order[hi] = t;
		}
		i = j;
	    }
	}

	/*
	 * The group keeps its left edge and its total width.
	 */

	{
	    int x = units[g].x0;

	    for (i = g; i <= gEnd; i++) {
		units[order[i]].newX = x;
		x += units[order[i]].width;
	    }
	}
    }

    /*
     * Place the chunks.  Inside a string whose own direction is RTL the
     * chunk positions are mirrored within the extent of the string.
     */

    for (i = 0; i < nUnits; i++) {
	BidiUnit *u = &units[i];
	bool mirror = (u->dir == 2);

	if (u->base != NULL) {
	    BaseCharInfo *bciPtr = (BaseCharInfo *)u->base->clientData;

	    bciPtr->placed = true;
	    bciPtr->originX = u->newX;
	    bciPtr->unitWidth = u->width;
	    if (mirror) {
		/*
		 * The width of the chunks can exceed that of the text: the
		 * last chunk gets the space left on a wrapped line, or the
		 * space up to a tab stop.  That slack belongs to the logical
		 * end, which is the visual left end of an RTL string, so the
		 * text itself is flush with the right end of the extent.
		 * Draw and measure it from there, using its real width.
		 */

		int realWidth = 0;

		MeasureChars(chunks[u->first]->stylePtr->sValuePtr->tkfont,
			Tcl_DStringValue(&bciPtr->baseChars),
			Tcl_DStringLength(&bciPtr->baseChars), 0,
			Tcl_DStringLength(&bciPtr->baseChars), 0, -1, 0,
			&realWidth);
		if (realWidth > 0 && realWidth < u->width) {
		    bciPtr->originX = u->newX + u->width - realWidth;
		    bciPtr->unitWidth = realWidth;
		}
	    }
	}

	/*
	 * Note: there is deliberately NO platform-specific chunk placement
	 * here.  Even on Windows, where Uniscribe shapes the whole base
	 * chunk string into visual glyph order, the glyphs themselves are
	 * never placed through the chunk x positions: they are drawn and
	 * measured from the left edge of the string (BaseCharInfo.originX,
	 * see BaseOriginX).  The chunk x positions are used only for the
	 * background (the "sel" highlight included), for hit testing and for
	 * the bounding boxes, and all of those go through the mirroring
	 * anchored at originX/unitWidth (see CharBboxProc,
	 * CharMeasureProc).  A separate, run-based placement of the chunks
	 * on Windows breaks exactly that invariant: the backgrounds and the
	 * bboxes are then computed from a different placement than the one
	 * the mirroring math assumes, which made the highlighted text
	 * shimmer and the selection background appear in mirrored order
	 * when dragging over right-to-left text.  Therefore all platforms
	 * share the placement below.
	 */

	if (mirror) {
	    /*
	     * The chunks were measured while the line was laid out, when the
	     * string only extended to the end of each chunk, so the shaping
	     * of the last characters of a chunk could differ from that in
	     * the whole string (e.g. the final form of a joining Arabic
	     * letter instead of its medial form).  Place them by the
	     * advances in the whole string, as CharBboxProc measures them.
	     * The slack goes to the logically last chunk, at the left end.
	     */

	    BaseCharInfo *bciPtr = (BaseCharInfo *)u->base->clientData;
	    Tk_Font tkfont = chunks[u->first]->stylePtr->sValuePtr->tkfont;
	    const char *chars = Tcl_DStringValue(&bciPtr->baseChars);
	    Tcl_Size len = Tcl_DStringLength(&bciPtr->baseChars);
	    int right = bciPtr->originX + bciPtr->unitWidth;
	    int lastChar = -1, advance = 0;

	    for (j = u->first; j <= u->last; j++) {
		if (chunks[j]->displayProc == CharDisplayProc
			&& chunks[j]->clientData != NULL) {
		    lastChar = j;
		}
	    }
	    for (j = u->first; j <= u->last; j++) {
		CharInfo *ciPtr = (CharInfo *)chunks[j]->clientData;
		int endAdvance;

		if (chunks[j]->displayProc != CharDisplayProc
			|| ciPtr == NULL) {
		    chunks[j]->x = right - advance;
		    continue;
		}
		ciPtr->isRtl = true;
		MeasureChars(tkfont, chars, len, 0,
			ciPtr->baseOffset + ciPtr->numBytes, 0, -1, 0,
			&endAdvance);
		if (endAdvance < advance) {
		    endAdvance = advance;
		}
		chunks[j]->x = (j == lastChar) ? u->newX : right - endAdvance;
		chunks[j]->width = right - advance - chunks[j]->x;
		advance = endAdvance;
	    }
	    continue;
	}

	for (j = u->first; j <= u->last; j++) {
	    CharInfo *ciPtr = (CharInfo *)chunks[j]->clientData;
	    int off = chunks[j]->x - u->x0;

	    if (u->base == NULL) {
		chunks[j]->x = u->newX;
		continue;
	    }
	    if (chunks[j]->displayProc == CharDisplayProc && ciPtr != NULL) {
		ciPtr->isRtl = false;
	    }
	    chunks[j]->x = u->newX + off;
	}
    }

    Tcl_Free(chunks);
    Tcl_Free(units);
    Tcl_Free(order);
#else
    (void)dlPtr;
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
}

/*
 *----------------------------------------------------------------------
 *
 * LayoutDLine --
 *
 *	This function generates a single DLine structure for a display line
 *	whose leftmost character is given by indexPtr.
 *
 * Results:
 *	The return value is a pointer to a DLine structure describing the
 *	display line. All fields are filled in and correct except for y and
 *	nextPtr.
 *
 * Side effects:
 *	Storage is allocated for the new DLine.
 *
 *	See the comments in 'GetYView' for some thoughts on what the side-
 *	effects of this call (or its callers) should be; the synchronisation
 *	of TkTextLine->pixelHeight with the sum of the results of this
 *	function operating on all display lines within each logical line.
 *	Ideally the code should be refactored to ensure the cached pixel
 *	height is never behind what is known when this function is called
 *	elsewhere.
 *
 *	Unfortunately, this function is currently called from many different
 *	places, not just to layout a display line for actual display, but also
 *	simply to calculate some metric or other of one or more display lines
 *	(typically the height). It would be a good idea to do some profiling
 *	of typical text widget usage and the way in which this is called and
 *	see if some optimization could or should be done.
 *
 *----------------------------------------------------------------------
 */

static DLine *
LayoutDLine(
    TkText *textPtr,		/* Overall information about text widget. */
    const TkTextIndex *indexPtr)/* Beginning of display line. May not
				 * necessarily point to a character
				 * segment. */
{
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    ThreadSpecificData *tsdPtr = (ThreadSpecificData *)
	    Tcl_GetThreadData(&dataKey, sizeof(ThreadSpecificData));
#endif
    DLine *dlPtr;	/* New display line. */
    TkTextSegment *segPtr;	/* Current segment in text. */
    TkTextDispChunk *lastChunkPtr;
				/* Last chunk allocated so far for line. */
    TkTextDispChunk *chunkPtr;	/* Current chunk. */
    TkTextIndex curIndex;
    TkTextDispChunk *breakChunkPtr;
				/* Chunk containing best word break point, if
				 * any. */
    TkTextIndex breakIndex;	/* Index of first character in
				 * breakChunkPtr. */
    Tcl_Size breakByteOffset;	/* Byte offset of character within
				 * breakChunkPtr just to right of best break
				 * point. */
    int justify;		/* How to justify line: taken from style for
				 * the first character in line. */
    int jIndent;		/* Additional indentation (beyond margins) due
				 * to justification. */
    int rMargin;		/* Right margin width for line. */
    TkWrapMode wrapMode;	/* Wrap mode to use for this line. */
    int x = 0, maxX = 0;	/* Initializations needed only to stop
				 * compiler warnings. */
    int tabIndex;		/* Index of the current tab stop. */
    bool noCharsYet;		/* True means that no characters have been
				 * placed on the line yet. */
    bool paragraphStart;		/* True means that we are on the first
				 * line of a paragraph (used to choose between
				 * lmargin1, lmargin2). */
    bool wholeLine;		/* Non-zero means this display line runs to
				 * the end of the text line. */
    bool gotTab;			/* True means the current chunk contains a
				 * tab. */
    TkTextDispChunk *tabChunkPtr;
				/* Pointer to the chunk containing the
				 * previous tab stop. */
    Tcl_Size maxBytes;		/* Maximum number of bytes to include in this
				 * chunk. */
    TkTextTabArray *tabArrayPtr;/* Tab stops for line; taken from style for
				 * the first character on line. */
    TkTextTabStyle tabStyle;	/* One of TK_TEXT_TABSTYLE_TABULAR
				 * or TK_TEXT_TABSTYLE_WORDPROCESSOR. */
    int tabSize;		/* Number of pixels consumed by current tab
				 * stop. */
    TkTextDispChunk *lastCharChunkPtr;
				/* Pointer to last chunk in display lines with
				 * numBytes > 0. Used to drop 0-sized chunks
				 * from the end of the line. */
    Tcl_Size byteOffset;
#ifdef _WIN32
    int runCls = 0;		/* Direction class of the run being laid out. */
#endif
#if defined(TK_LAYOUT_WITH_BASE_CHUNKS) && !defined(_WIN32)
    int runCls = 0;		/* Direction class of the run being laid out. */
#endif
    int ascent, descent, code;
	Tcl_Size elidesize;
    bool elide;
    StyleValues *sValuePtr;

    /*
     * Create and initialize a new DLine structure.
     */

    dlPtr = (DLine *)Tcl_Alloc(sizeof(DLine));
    dlPtr->index = *indexPtr;
    dlPtr->byteCount = 0;
    dlPtr->y = 0;
    dlPtr->oldY = 0;		/* Only set to avoid compiler warnings. */
    dlPtr->height = 0;
    dlPtr->baseline = 0;
    dlPtr->chunkPtr = NULL;
    dlPtr->nextPtr = NULL;
    dlPtr->flags = NEW_LAYOUT | OLD_Y_INVALID;
    dlPtr->logicalLinesMerged = 0;
    dlPtr->lMarginColor = NULL;
    dlPtr->lMarginWidth = 0;
    dlPtr->rMarginColor = NULL;
    dlPtr->rMarginWidth = 0;
#if defined(TK_LAYOUT_WITH_BASE_CHUNKS) && defined(_WIN32)
    tsdPtr->paraDirClass = tsdPtr->lastDirClass = tsdPtr->baseDirClass = 0;
#endif
#if defined(TK_LAYOUT_WITH_BASE_CHUNKS) && !defined(_WIN32)
    tsdPtr->paraDirClass = tsdPtr->lastDirClass = tsdPtr->baseDirClass = 0;
#endif

    /*
     * This is not necessarily totally correct, where we have merged logical
     * lines. Fixing this would require a quite significant overhaul, though,
     * so currently we make do with this.
     */

    paragraphStart = (indexPtr->byteIndex == 0);

    /*
     * Special case entirely elide line as there may be 1000s or more.
     */

    if (IsEntirelyElidedLine(textPtr, indexPtr, &maxBytes)) {
	dlPtr->byteCount = maxBytes;
	dlPtr->spaceAbove = dlPtr->spaceBelow = dlPtr->length = 0;

	/*
	 * Elided state goes from beginning to end of an entire logical
	 * line. This means we can update the line's pixel height, and
	 * bring its pixel calculation up to date.
	 */

	TkBTreeLinePixelEpoch(textPtr, dlPtr->index.linePtr)
		= textPtr->dInfoPtr->lineMetricUpdateEpoch;

	if (TkBTreeLinePixelCount(textPtr,dlPtr->index.linePtr) != 0) {
	    TkBTreeAdjustPixelHeight(textPtr, dlPtr->index.linePtr, 0, 0);
	}
	return dlPtr;
    }

    /*
     * Each iteration of the loop below creates one TkTextDispChunk for the
     * new display line. The line will always have at least one chunk (for the
     * newline character at the end, if there's nothing else available).
     */

    curIndex = *indexPtr;
    lastChunkPtr = NULL;
    chunkPtr = NULL;
    noCharsYet = true;
    elide = 0;
    breakChunkPtr = NULL;
    breakByteOffset = 0;
    justify = TK_JUSTIFY_LEFT;
    tabIndex = -1;
    tabChunkPtr = NULL;
    tabArrayPtr = NULL;
    tabStyle = TK_TEXT_TABSTYLE_TABULAR;
    rMargin = 0;
    wrapMode = TEXT_WRAPMODE_CHAR;
    tabSize = 0;
    lastCharChunkPtr = NULL;

    /*
     * Find the first segment to consider for the line. Can't call
     * TkTextIndexToSeg for this because it won't return a segment with zero
     * size (such as the insertion cursor's mark).
     */

  connectNextLogicalLine:
    byteOffset = curIndex.byteIndex;
    segPtr = curIndex.linePtr->segPtr;
    while ((byteOffset > 0) && (byteOffset >= segPtr->size)) {
	byteOffset -= segPtr->size;
	segPtr = segPtr->nextPtr;

	if (segPtr == NULL) {
	    /*
	     * Two logical lines merged into one display line through eliding
	     * of a newline.
	     */

	    TkTextLine *linePtr = TkBTreeNextLine(NULL, curIndex.linePtr);
	    if (linePtr == NULL) {
		break;
	    }

	    dlPtr->logicalLinesMerged++;
	    curIndex.byteIndex = 0;
	    curIndex.linePtr = linePtr;
	    segPtr = curIndex.linePtr->segPtr;
	}
    }

    while (segPtr != NULL) {
	/*
	 * Every logical line still gets at least one chunk due to
	 * expectations in the rest of the code, but we are able to skip
	 * elided portions of the line quickly.
	 *
	 * If current chunk is elided and last chunk was too, coalesce.
	 *
	 * This also means that each logical line which is entirely elided
	 * still gets laid out into a DLine, but with zero height. This isn't
	 * particularly a problem, but it does seem somewhat unnecessary. We
	 * may wish to redesign the code to remove these zero height DLines in
	 * the future.
	 */

	if (elide && (lastChunkPtr != NULL)
		&& (lastChunkPtr->displayProc == NULL /*ElideDisplayProc*/)) {
	    elidesize = segPtr->size - byteOffset;
	    if (segPtr->size > byteOffset) {
		curIndex.byteIndex += elidesize;
		lastChunkPtr->numBytes += elidesize;
		breakByteOffset = lastChunkPtr->breakIndex
			= lastChunkPtr->numBytes;

		/*
		 * If have we have a tag toggle, there is a chance that
		 * invisibility state changed, so bail out.
		 */
	    } else if ((segPtr->typePtr == &tkTextToggleOffType)
		    || (segPtr->typePtr == &tkTextToggleOnType)) {
		if (segPtr->body.toggle.tagPtr->elide >= 0) {
		    elide = (segPtr->typePtr == &tkTextToggleOffType)
			    ^ (segPtr->body.toggle.tagPtr->elide > 0);
		}
	    }

	    byteOffset = 0;
	    segPtr = segPtr->nextPtr;

	    if (segPtr == NULL) {
		/*
		 * Two logical lines merged into one display line through
		 * eliding of a newline.
		 */

		TkTextLine *linePtr = TkBTreeNextLine(NULL, curIndex.linePtr);

		if (linePtr != NULL) {
		    dlPtr->logicalLinesMerged++;
		    curIndex.byteIndex = 0;
		    curIndex.linePtr = linePtr;
		    goto connectNextLogicalLine;
		}
	    }

	    /*
	     * Code no longer needed, now that we allow logical lines to merge
	     * into a single display line.
	     *
	    if (segPtr == NULL && chunkPtr != NULL) {
		Tcl_Free(chunkPtr);
		chunkPtr = NULL;
	    }
	     */

	    continue;
	}

	if (segPtr->typePtr->layoutProc == NULL) {
	    segPtr = segPtr->nextPtr;
	    byteOffset = 0;
	    continue;
	}
	if (chunkPtr == NULL) {
	    chunkPtr = (TkTextDispChunk *)Tcl_Alloc(sizeof(TkTextDispChunk));
	    chunkPtr->nextPtr = NULL;
	    chunkPtr->clientData = NULL;
	}
	chunkPtr->stylePtr = GetStyle(textPtr, &curIndex);
	elide = chunkPtr->stylePtr->sValuePtr->elide;

	/*
	 * Save style information such as justification and indentation, up
	 * until the first character is encountered, then retain that
	 * information for the rest of the line.
	 */

	if (!elide && noCharsYet) {
	    tabArrayPtr = chunkPtr->stylePtr->sValuePtr->tabArrayPtr;
	    tabStyle = chunkPtr->stylePtr->sValuePtr->tabStyle;
	    justify = chunkPtr->stylePtr->sValuePtr->justify;
	    rMargin = chunkPtr->stylePtr->sValuePtr->rMargin;
	    wrapMode = chunkPtr->stylePtr->sValuePtr->wrapMode;

	    /*
	     * See above - this test may not be entirely correct where we have
	     * partially elided lines (and therefore merged logical lines).
	     * In such a case a byteIndex of zero doesn't necessarily mean the
	     * beginning of a logical line.
	     */

	    if (paragraphStart) {
		/*
		 * Beginning of logical line.
		 */

		x = chunkPtr->stylePtr->sValuePtr->lMargin1;
	    } else {
		/*
		 * Beginning of display line.
		 */

		x = chunkPtr->stylePtr->sValuePtr->lMargin2;
	    }
	    dlPtr->lMarginWidth = x;
	    if (wrapMode == TEXT_WRAPMODE_NONE) {
		maxX = -1;
	    } else {
		maxX = textPtr->dInfoPtr->maxX - textPtr->dInfoPtr->x
			- rMargin;
		if (maxX < x) {
		    maxX = x;
		}
	    }
	}

	gotTab = false;
#ifdef _WIN32
	runCls = 0;
#endif
#if defined(TK_LAYOUT_WITH_BASE_CHUNKS) && !defined(_WIN32)
	runCls = 0;
#endif
	maxBytes = segPtr->size - byteOffset;
	if (segPtr->typePtr == &tkTextCharType) {

	    /*
	     * See if there is a tab in the current chunk; if so, only layout
	     * characters up to (and including) the tab.
	     */

	    if (!elide && !(justify == TK_JUSTIFY_RIGHT || justify == TK_JUSTIFY_CENTER)) {
		char *p;

		for (p = segPtr->body.chars + byteOffset; *p != 0; p++) {
		    if (*p == '\t') {
			maxBytes = (p + 1 - segPtr->body.chars) - byteOffset;
			gotTab = true;
			break;
		    }
		}
	    }

#if defined(TK_LAYOUT_WITH_BASE_CHUNKS) && defined(_WIN32)
	    /*
	     * Never let a chunk, nor a base chunk, hold text of more than one
	     * (resolved) direction: see BidiRunLength.
	     */

	    if (!elide && maxBytes > 0) {
		const char *runText = segPtr->body.chars + byteOffset;

		if (!BidiTextHasRtl(runText,
			maxBytes < BIDI_RUN_WINDOW ? maxBytes : BIDI_RUN_WINDOW)) {
		    /*
		     * Fast path: no RTL in this chunk, so it cannot
		     * contain a direction change.  Skip the
		     * BidiParagraphClass + BidiRunLength scans (with
		     * a mojibake_grapheme_next call per cluster) and
		     * keep the chunk whole -- except for a leading
		     * dangling mark, which must still stay with its
		     * base in the previous base chunk (Thai tone
		     * mark, Arabic harakat, ZWJ, ...).  That case
		     * is rare, so fall back to the full scan there.
		     */

		    if (tsdPtr->paraDirClass == BIDI_NEUTRAL
			    && BidiHasStrongLetter(runText,
				maxBytes < BIDI_RUN_WINDOW ? maxBytes : BIDI_RUN_WINDOW)) {
			/*
			 * First strong letter of the paragraph, and
			 * there is no RTL in this chunk, so it is LTR.
			 * A neutral-only chunk leaves paraDirClass
			 * at NEUTRAL: e.g. "   <hebrew>" must still
			 * get an RTL paragraph from the Hebrew chunk.
			 */

			tsdPtr->paraDirClass = BIDI_LTR;
		    }
		    runCls = 0;
		    if (BidiLeadingMarksLength(runText, maxBytes) > 0) {
			Tcl_Size runLen = BidiRunLength(runText, maxBytes,
				tsdPtr->lastDirClass, tsdPtr->paraDirClass,
				&runCls);

			if (runLen > 0 && runLen < maxBytes) {
			    maxBytes = runLen;
			    gotTab = false;
			}
		    }
		} else {
		    Tcl_Size runLen;

		    if (tsdPtr->paraDirClass == BIDI_NEUTRAL) {
			tsdPtr->paraDirClass = BidiParagraphClass(runText, maxBytes);
		    }
		    runLen = BidiRunLength(runText, maxBytes,
			    tsdPtr->lastDirClass, tsdPtr->paraDirClass, &runCls);
		    if (runLen > 0 && runLen < maxBytes) {
			maxBytes = runLen;
			gotTab = false;
		    }
		}
	    }
#endif

#if defined(TK_LAYOUT_WITH_BASE_CHUNKS) && !defined(_WIN32)
	    /*
	     * X11/macOS: never let a chunk, nor a base chunk, hold text of more
	     * than one (resolved) direction.  See BidiClusterClass.  The
	     * classification looks across the cuts that tags make in the text
	     * (see BidiLookaheadText), so that it does not depend on them.
	     */

	    if (!elide && maxBytes > 0) {
		Tcl_DString la;
		Tcl_Size runLen;

		Tcl_DStringInit(&la);
		BidiLookaheadText(segPtr, byteOffset, maxBytes, gotTab, &la);
		if (!BidiTextHasRtl(Tcl_DStringValue(&la),
			Tcl_DStringLength(&la))) {
		    /*
		     * Fast path: no RTL in this chunk or in the
		     * text that follows it in this display line,
		     * so it cannot contain a direction change.
		     * Skip the BidiParagraphClass + BidiRunLength
		     * scans (with a mojibake_grapheme_next call
		     * per cluster) and keep the chunk whole --
		     * except for a leading dangling mark, which
		     * must still stay with its base in the
		     * previous base chunk (Thai tone mark, Arabic
		     * harakat, ZWJ, ...).  That case is rare, so
		     * fall back to the full scan there.
		     */

		    if (tsdPtr->paraDirClass == BIDI_NEUTRAL
			    && BidiHasStrongLetter(Tcl_DStringValue(&la),
			    Tcl_DStringLength(&la))) {
			/*
			 * First strong letter of the paragraph, and
			 * there is no RTL in the lookahead, so it is
			 * LTR.  A neutral-only chunk leaves paraDirClass
			 * at NEUTRAL: e.g. "   <hebrew>" must still
			 * get an RTL paragraph from the Hebrew chunk.
			 * The lookahead spans the tag cuts, so this
			 * sees the strong letter even if it is in a
			 * later segment of the same display line.
			 */

			tsdPtr->paraDirClass = BIDI_LTR;
		    }
		    runCls = 0;
		    if (BidiLeadingMarksLength(Tcl_DStringValue(&la),
			    Tcl_DStringLength(&la)) > 0) {
			runLen = BidiRunLength(Tcl_DStringValue(&la),
				Tcl_DStringLength(&la), tsdPtr->lastDirClass,
				tsdPtr->paraDirClass, &runCls);
			if (runLen > 0 && runLen < maxBytes) {
			    maxBytes = runLen;
			    gotTab = false;
			}
		    }
		} else {
		    if (tsdPtr->paraDirClass == BIDI_NEUTRAL) {
			tsdPtr->paraDirClass = BidiParagraphClass(
				Tcl_DStringValue(&la), Tcl_DStringLength(&la));
		    }
		    runLen = BidiRunLength(Tcl_DStringValue(&la),
			    Tcl_DStringLength(&la), tsdPtr->lastDirClass,
			    tsdPtr->paraDirClass, &runCls);
		    if (runLen > 0 && runLen < maxBytes) {
			maxBytes = runLen;
			gotTab = false;
		    }
		}
		Tcl_DStringFree(&la);
	    }
#endif

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    if (tsdPtr->baseCharChunkPtr != NULL) {
#ifdef _WIN32
		/* Windows Uniscribe needs full baseChars. sel changes bg only,
		 * so keep full stretch on Windows when FG same. */
		if (!IsSameFGStyle(
			    tsdPtr->baseCharChunkPtr->stylePtr, chunkPtr->stylePtr)
			|| BidiEndsStretch(tsdPtr->baseDirClass, runCls)) {
		    FinalizeBaseChunk(NULL);
		}
#else
		int expectedX =
			((BaseCharInfo *) tsdPtr->baseCharChunkPtr->clientData)->width
			+ tsdPtr->baseCharChunkPtr->x;

		if ((expectedX != x) || !IsSameFGStyle(
			    tsdPtr->baseCharChunkPtr->stylePtr, chunkPtr->stylePtr)
			|| BidiEndsStretch(tsdPtr->baseDirClass, runCls)) {
		    FinalizeBaseChunk(NULL);
		}
#endif
	    }
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
	}
	chunkPtr->x = x;
	if (elide /*&& maxBytes*/) {
	    /*
	     * Don't free style here, as other code expects to be able to do
	     * that.
	     */

	    /* breakByteOffset =*/
	    chunkPtr->breakIndex = chunkPtr->numBytes = maxBytes;
	    chunkPtr->width = 0;
	    chunkPtr->minAscent = chunkPtr->minDescent
		    = chunkPtr->minHeight = 0;

	    /*
	     * Would just like to point to canonical empty chunk.
	     */

	    chunkPtr->displayProc = NULL;
	    chunkPtr->undisplayProc = NULL;
	    chunkPtr->measureProc = ElideMeasureProc;
	    chunkPtr->bboxProc = ElideBboxProc;

	    code = 1;
	} else {
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    /*
	     * An embedded window or image is a hole in the base-char stretch:
	     * end the stretch, or the chars after the hole would join it.  A
	     * mark takes no room and the stretch goes on across it: the text on
	     * both sides of the insertion cursor is shaped and placed as one
	     * string, and does not move when the cursor moves.
	     */
	    if (segPtr->typePtr != &tkTextCharType && segPtr->size > 0) {
		FinalizeBaseChunk(NULL);
	    }
#endif
	    code = segPtr->typePtr->layoutProc(textPtr, &curIndex, segPtr,
		    byteOffset, maxX-tabSize, maxBytes, noCharsYet, wrapMode,
		    chunkPtr);
	}
	if (code <= 0) {
	    FreeStyle(textPtr, chunkPtr->stylePtr);
	    if (code < 0) {
		/*
		 * This segment doesn't wish to display itself (e.g. most
		 * marks).
		 */

		segPtr = segPtr->nextPtr;
		byteOffset = 0;
		continue;
	    }

	    /*
	     * No characters from this segment fit in the window: this means
	     * we're at the end of the display line.
	     */

	    if (chunkPtr != NULL) {
		Tcl_Free(chunkPtr);
	    }
	    break;
	}

#if defined(TK_LAYOUT_WITH_BASE_CHUNKS) && defined(_WIN32)
	if (runCls != 0) {
	    tsdPtr->lastDirClass = tsdPtr->baseDirClass = runCls;
	}
#endif
#if defined(TK_LAYOUT_WITH_BASE_CHUNKS) && !defined(_WIN32)
	if (runCls != 0) {
	    tsdPtr->lastDirClass = tsdPtr->baseDirClass = runCls;
	}
#endif

	/*
	 * We currently say we have some characters (and therefore something
	 * from which to examine tag values for the first character of the
	 * line) even if those characters are actually elided. This behavior
	 * is not well documented, and it might be more consistent to
	 * completely ignore such elided characters and their tags. To do so
	 * change this to:
	 *
	 * if (!elide && chunkPtr->numBytes > 0).
	 */

	if (!elide && chunkPtr->numBytes > 0) {
	    noCharsYet = false;
	    lastCharChunkPtr = chunkPtr;
	}
	if (lastChunkPtr == NULL) {
	    dlPtr->chunkPtr = chunkPtr;
	} else {
	    lastChunkPtr->nextPtr = chunkPtr;
	}
	lastChunkPtr = chunkPtr;
	x += chunkPtr->width;
	if (chunkPtr->breakIndex > 0) {
	    breakByteOffset = chunkPtr->breakIndex;
	    breakIndex = curIndex;
	    breakChunkPtr = chunkPtr;
	}
	if (chunkPtr->numBytes != maxBytes) {
	    break;
	}

	/*
	 * RTL overflow check: the platform font back-ends (Uniscribe on
	 * Windows, HarfBuzz/Xft on X11) shape RTL runs as a unit and may
	 * return the full run width even when x now exceeds maxX.  They
	 * report bytesThatFit == maxBytes so the numBytes != maxBytes test
	 * above never fires, the LayoutDLine loop continues, and x
	 * accumulates without bound — producing a line that runs off the
	 * right edge of the window with no wrap.
	 *
	 * If x has overshot maxX after accepting this chunk, treat it as an
	 * end-of-display-line condition exactly as if layoutProc had returned
	 * a short chunk.  The break-chunk machinery above has already recorded
	 * the best word-break point found so far, so the caller's trim pass
	 * will re-lay the chunk at that break boundary.
	 *
	 * We only do this when maxX >= 0 (i.e., wrapping is on) and we are
	 * not eliding; elided chunks have zero width and cannot overshoot.
	 */
	if (!elide && (maxX >= 0) && (x > maxX)) {
	    break;
	}

	/*
	 * If we're at a new tab, adjust the layout for all the chunks
	 * pertaining to the previous tab. Also adjust the amount of space
	 * left in the line to account for space that will be eaten up by the
	 * tab.
	 */

	if (gotTab) {
	    if (tabIndex >= 0) {
		AdjustForTab(textPtr, tabArrayPtr, tabIndex, tabChunkPtr);
		x = chunkPtr->x + chunkPtr->width;
	    }
	    tabChunkPtr = chunkPtr;
	    tabSize = SizeOfTab(textPtr, tabStyle, tabArrayPtr, &tabIndex, x,
		    maxX);
	    if ((maxX >= 0) && (tabSize >= maxX - x)) {
		break;
	    }
	}
	curIndex.byteIndex += chunkPtr->numBytes;
	byteOffset += chunkPtr->numBytes;
	if (byteOffset >= segPtr->size) {
	    byteOffset = 0;
	    segPtr = segPtr->nextPtr;
	    if (elide && segPtr == NULL) {
		/*
		 * An elided section started on this line, and carries on
		 * until the newline. Hence the newline is actually elided,
		 * and we want to merge the display of the next logical line
		 * with this one.
		 */

		TkTextLine *linePtr = TkBTreeNextLine(NULL, curIndex.linePtr);

		if (linePtr != NULL) {
		    dlPtr->logicalLinesMerged++;
		    curIndex.byteIndex = 0;
		    curIndex.linePtr = linePtr;
		    chunkPtr = NULL;
		    goto connectNextLogicalLine;
		}
	    }
	}

	chunkPtr = NULL;
    }

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    FinalizeBaseChunk(NULL);
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
    if (noCharsYet) {
	dlPtr->spaceAbove = 0;
	dlPtr->spaceBelow = 0;
	dlPtr->length = 0;

	/*
	 * We used to Tcl_Panic here, saying that LayoutDLine couldn't place
	 * any characters on a line, but I believe a more appropriate response
	 * is to return a DLine with zero height. With elided lines, tag
	 * transitions and asynchronous line height calculations, it is hard
	 * to avoid this situation ever arising with the current code design.
	 */

	return dlPtr;
    }
    wholeLine = (segPtr == NULL);

    /*
     * We're at the end of the display line. Throw away everything after the
     * most recent word break, if there is one; this may potentially require
     * the last chunk to be layed out again.
     */

    if (breakChunkPtr == NULL) {
	/*
	 * This code makes sure that we don't accidentally display chunks with
	 * no characters at the end of the line (such as the insertion
	 * cursor). These chunks belong on the next line. So, throw away
	 * everything after the last chunk that has characters in it.
	 */

	breakChunkPtr = lastCharChunkPtr;
	breakByteOffset = breakChunkPtr->numBytes;
    }
    if ((breakChunkPtr != NULL) && ((lastChunkPtr != breakChunkPtr)
	    || (breakByteOffset != lastChunkPtr->numBytes))) {
	while (true) {
	    chunkPtr = breakChunkPtr->nextPtr;
	    if (chunkPtr == NULL) {
		break;
	    }
	    FreeStyle(textPtr, chunkPtr->stylePtr);
	    breakChunkPtr->nextPtr = chunkPtr->nextPtr;
	    if (chunkPtr->undisplayProc != NULL) {
		chunkPtr->undisplayProc(textPtr, chunkPtr);
	    }
	    if (chunkPtr == tabChunkPtr) {
		tabChunkPtr = NULL;	/* The tab moved to the next line. */
	    }
	    Tcl_Free(chunkPtr);
	}
	if (breakByteOffset != breakChunkPtr->numBytes) {
#if 0
	    if (breakChunkPtr->undisplayProc != NULL) {
		breakChunkPtr->undisplayProc(textPtr, breakChunkPtr);
	    }
	    segPtr = TkTextIndexToSeg(&breakIndex, &byteOffset);
	    segPtr->typePtr->layoutProc(textPtr, &breakIndex, segPtr,
		    byteOffset, maxX, breakByteOffset, 0, wrapMode,
		    breakChunkPtr);
#endif
	    if (breakByteOffset <= 0) {
		/*
		 * A zero-length break would make this display line
		 * advance zero bytes: every caller that loops on
		 * LayoutDLine + byteCount (TkTextFindDisplayLineEnd,
		 * MeasureUp, ...) would spin on the same index
		 * forever.  Do not re-layout to zero; keep the chunk
		 * whole -- the line is one break too long, but it
		 * makes progress, and the next line starts after it.
		 */
		breakByteOffset = breakChunkPtr->numBytes;
	    } else {
		if (breakChunkPtr->undisplayProc != NULL) {
		    breakChunkPtr->undisplayProc(textPtr, breakChunkPtr);
		}
		segPtr = TkTextIndexToSeg(&breakIndex, &byteOffset);
		segPtr->typePtr->layoutProc(textPtr, &breakIndex, segPtr,
		    byteOffset, maxX, breakByteOffset, 0, wrapMode,
		    breakChunkPtr);
	    }
	}
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	/*
	 * RemoveFromBaseChunk put back the stretch of the removed chunks: end it
	 * even when the break chunk is kept as it is.
	 */

	FinalizeBaseChunk(NULL);
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
	lastChunkPtr = breakChunkPtr;
	wholeLine = false;
    }

    /*
     * Make tab adjustments for the last tab stop, if there is one.
     */

    if ((tabIndex >= 0) && (tabChunkPtr != NULL)) {
	AdjustForTab(textPtr, tabArrayPtr, tabIndex, tabChunkPtr);
    }

    /*
     * Make one more pass over the line to recompute various things like its
     * height, length, and total number of bytes. Also modify the x-locations
     * of chunks to reflect justification. If we're not wrapping, I'm not sure
     * what is the best way to handle right and center justification: should
     * the total length, for purposes of justification, be (a) the window
     * width, (b) the length of the longest line in the window, or (c) the
     * length of the longest line in the text? (c) isn't available, (b) seems
     * weird, since it can change with vertical scrolling, so (a) is what is
     * implemented below.
     */

    if (wrapMode == TEXT_WRAPMODE_NONE) {
	maxX = textPtr->dInfoPtr->maxX - textPtr->dInfoPtr->x - rMargin;
    }
    dlPtr->length = lastChunkPtr->x + lastChunkPtr->width;
    if (justify == TK_JUSTIFY_CENTER) {
	jIndent = (maxX - dlPtr->length)/2;
    } else if (justify == TK_JUSTIFY_RIGHT) {
	jIndent = maxX - dlPtr->length;
    } else {
	jIndent = 0;
    }
    ascent = descent = 0;
    for (chunkPtr = dlPtr->chunkPtr; chunkPtr != NULL;
	    chunkPtr = chunkPtr->nextPtr) {
	chunkPtr->x += jIndent;
	dlPtr->byteCount += chunkPtr->numBytes;
	if (chunkPtr->minAscent > ascent) {
	    ascent = chunkPtr->minAscent;
	}
	if (chunkPtr->minDescent > descent) {
	    descent = chunkPtr->minDescent;
	}
	if (chunkPtr->minHeight > dlPtr->height) {
	    dlPtr->height = chunkPtr->minHeight;
	}
	sValuePtr = chunkPtr->stylePtr->sValuePtr;
	if ((sValuePtr->borderWidth > 0)
		&& (sValuePtr->relief != TK_RELIEF_FLAT)) {
	    dlPtr->flags |= HAS_3D_BORDER;
	}
    }
    if (dlPtr->height < (ascent + descent)) {
	dlPtr->height = ascent + descent;
	dlPtr->baseline = ascent;
    } else {
	dlPtr->baseline = ascent + (dlPtr->height - ascent - descent)/2;
    }
    sValuePtr = dlPtr->chunkPtr->stylePtr->sValuePtr;
    if (dlPtr->index.byteIndex == 0) {
	dlPtr->spaceAbove = sValuePtr->spacing1;
    } else {
	dlPtr->spaceAbove = sValuePtr->spacing2 - sValuePtr->spacing2/2;
    }
    if (wholeLine) {
	dlPtr->spaceBelow = sValuePtr->spacing3;
    } else {
	dlPtr->spaceBelow = sValuePtr->spacing2/2;
    }
    dlPtr->height += dlPtr->spaceAbove + dlPtr->spaceBelow;
    dlPtr->baseline += dlPtr->spaceAbove;
    dlPtr->lMarginColor = sValuePtr->lMarginColor;
    dlPtr->rMarginColor = sValuePtr->rMarginColor;
    if (wrapMode != TEXT_WRAPMODE_NONE) {
	dlPtr->rMarginWidth = rMargin;
    }

    /*
     * Recompute line length: may have changed because of justification.
     */

    dlPtr->length = lastChunkPtr->x + lastChunkPtr->width;

    /*
     * Reorder the chunks of the line according to the bidi levels, so
     * that tag-split RTL chunks are placed in visual order (see
     * [e7c85cd941] for the revised text widget equivalent).  No chunk
     * width changes, so the line length remains valid.
     */

    BidiReorderChunks(dlPtr);
    return dlPtr;
}

/*
 *----------------------------------------------------------------------
 *
 * UpdateDisplayInfo --
 *
 *	This function is invoked to recompute some or all of the DLine
 *	structures for a text widget. At the time it is called the DLine
 *	structures still left in the widget are guaranteed to be correct
 *	except that (a) the y-coordinates aren't necessarily correct, (b)
 *	there may be missing structures (the DLine structures get removed as
 *	soon as they are potentially out-of-date), and (c) DLine structures
 *	that don't start at the beginning of a line may be incorrect if
 *	previous information in the same line changed size in a way that moved
 *	a line boundary (DLines for any info that changed will have been
 *	deleted, but not DLines for unchanged info in the same text line).
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Upon return, the DLine information for textPtr correctly reflects the
 *	positions where characters will be displayed. However, this function
 *	doesn't actually bring the display up-to-date.
 *
 *----------------------------------------------------------------------
 */

static void
UpdateDisplayInfo(
    TkText *textPtr)		/* Text widget to update. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *dlPtr, *prevPtr;
    TkTextIndex index;
    TkTextLine *lastLinePtr;
    int y, maxY, xPixelOffset, maxOffset, lineHeight;

    if (!(dInfoPtr->flags & DINFO_OUT_OF_DATE)) {
	return;
    }
    dInfoPtr->flags &= ~DINFO_OUT_OF_DATE;

    /*
     * Delete any DLines that are now above the top of the window.
     */

    index = textPtr->topIndex;
    dlPtr = FindDLine(textPtr, dInfoPtr->dLinePtr, &index);
    if ((dlPtr != NULL) && (dlPtr != dInfoPtr->dLinePtr)) {
	FreeDLines(textPtr, dInfoPtr->dLinePtr, dlPtr, DLINE_UNLINK);
    }
    if (index.byteIndex == 0) {
	lineHeight = 0;
    } else {
	lineHeight = -1;
    }

    /*
     * Scan through the contents of the window from top to bottom, recomputing
     * information for lines that are missing.
     */

    lastLinePtr = TkBTreeFindLine(textPtr->sharedTextPtr->tree, textPtr,
	    TkBTreeNumLines(textPtr->sharedTextPtr->tree, textPtr));
    dlPtr = dInfoPtr->dLinePtr;
    prevPtr = NULL;
    y = dInfoPtr->y - dInfoPtr->newTopPixelOffset;
    maxY = dInfoPtr->maxY;
    while (true) {
	DLine *newPtr;

	if (index.linePtr == lastLinePtr) {
	    break;
	}

	/*
	 * There are three possibilities right now:
	 * (a) the next DLine (dlPtr) corresponds exactly to the next
	 *     information we want to display: just use it as-is.
	 * (b) the next DLine corresponds to a different line, or to a segment
	 *     that will be coming later in the same line: leave this DLine
	 *     alone in the hopes that we'll be able to use it later, then
	 *     create a new DLine in front of it.
	 * (c) the next DLine corresponds to a segment in the line we want,
	 *     but it's a segment that has already been processed or will
	 *     never be processed. Delete the DLine and try again.
	 *
	 * One other twist on all this. It's possible for 3D borders to
	 * interact between lines (see DisplayLineBackground) so if a line is
	 * relayed out and has styles with 3D borders, its neighbors have to
	 * be redrawn if they have 3D borders too, since the interactions
	 * could have changed (the neighbors don't have to be relayed out,
	 * just redrawn).
	 */

	if ((dlPtr == NULL) || (dlPtr->index.linePtr != index.linePtr)) {
	    /*
	     * Case (b) -- must make new DLine.
	     */

	makeNewDLine:
	    if (tkTextDebug) {
		char string[TK_POS_CHARS];

		/*
		 * Debugging is enabled, so keep a log of all the lines that
		 * were re-layed out. The test suite uses this information.
		 */

		TkTextPrintIndex(textPtr, &index, string);
		LOG("tk_textRelayout", string);
	    }
	    newPtr = LayoutDLine(textPtr, &index);
	    if (prevPtr == NULL) {
		dInfoPtr->dLinePtr = newPtr;
	    } else {
		prevPtr->nextPtr = newPtr;
		if (prevPtr->flags & HAS_3D_BORDER) {
		    prevPtr->flags |= OLD_Y_INVALID;
		}
	    }
	    newPtr->nextPtr = dlPtr;
	    dlPtr = newPtr;
	} else {
	    /*
	     * DlPtr refers to the line we want. Next check the index within
	     * the line.
	     */

	    if (index.byteIndex == dlPtr->index.byteIndex) {
		/*
		 * Case (a) - can use existing display line as-is.
		 */

		if ((dlPtr->flags & HAS_3D_BORDER) && (prevPtr != NULL)
			&& (prevPtr->flags & (NEW_LAYOUT))) {
		    dlPtr->flags |= OLD_Y_INVALID;
		}
		goto lineOK;
	    }
	    if (index.byteIndex < dlPtr->index.byteIndex) {
		goto makeNewDLine;
	    }

	    /*
	     * Case (c) - dlPtr is useless. Discard it and start again with
	     * the next display line.
	     */

	    newPtr = dlPtr->nextPtr;
	    FreeDLines(textPtr, dlPtr, newPtr, DLINE_FREE);
	    dlPtr = newPtr;
	    if (prevPtr != NULL) {
		prevPtr->nextPtr = newPtr;
	    } else {
		dInfoPtr->dLinePtr = newPtr;
	    }
	    continue;
	}

	/*
	 * Advance to the start of the next line.
	 */

    lineOK:
	dlPtr->y = y;
	y += dlPtr->height;
	if (lineHeight != -1) {
	    lineHeight += dlPtr->height;
	}
	TkTextIndexForwBytes(textPtr, &index, dlPtr->byteCount, &index);
	prevPtr = dlPtr;
	dlPtr = dlPtr->nextPtr;

	/*
	 * If we switched text lines, delete any DLines left for the old text
	 * line.
	 */

	if (index.linePtr != prevPtr->index.linePtr) {
	    DLine *nextPtr;

	    nextPtr = dlPtr;
	    while ((nextPtr != NULL)
		    && (nextPtr->index.linePtr == prevPtr->index.linePtr)) {
		nextPtr = nextPtr->nextPtr;
	    }
	    if (nextPtr != dlPtr) {
		FreeDLines(textPtr, dlPtr, nextPtr, DLINE_FREE);
		prevPtr->nextPtr = nextPtr;
		dlPtr = nextPtr;
	    }

	    if ((lineHeight != -1) && (TkBTreeLinePixelCount(textPtr,
		    prevPtr->index.linePtr) != lineHeight)) {
		/*
		 * The logical line height we just calculated is actually
		 * different to the currently cached height of the text line.
		 * That is fine (the text line heights are only calculated
		 * asynchronously), but we must update the cached height so
		 * that any counts made with DLine pointers are the same as
		 * counts made through the BTree. This helps to ensure that
		 * the scrollbar size corresponds accurately to that displayed
		 * contents, even as the window is re-sized.
		 */

		TkBTreeAdjustPixelHeight(textPtr, prevPtr->index.linePtr,
			lineHeight, 0);

		/*
		 * I believe we can be 100% sure that we started at the
		 * beginning of the logical line, so we can also adjust the
		 * 'pixelCalculationEpoch' to mark it as being up to date.
		 * There is a slight concern that we might not have got this
		 * right for the first line in the re-display.
		 */

		TkBTreeLinePixelEpoch(textPtr, prevPtr->index.linePtr) =
			dInfoPtr->lineMetricUpdateEpoch;
	    }
	    lineHeight = 0;
	}

	/*
	 * It's important to have the following check here rather than in the
	 * while statement for the loop, so that there's always at least one
	 * DLine generated, regardless of how small the window is. This keeps
	 * a lot of other code from breaking.
	 */

	if (y >= maxY) {
	    break;
	}
    }

    /*
     * Delete any DLine structures that don't fit on the screen.
     */

    FreeDLines(textPtr, dlPtr, NULL, DLINE_UNLINK);

    /*
     * If there is extra space at the bottom of the window (because we've hit
     * the end of the text), then bring in more lines at the top of the
     * window, if there are any, to fill in the view.
     *
     * Since the top line may only be partially visible, we try first to
     * simply show more pixels from that line (newTopPixelOffset). If that
     * isn't enough, we have to layout more lines.
     */

    if (y < maxY) {
	/*
	 * This counts how many vertical pixels we have left to fill by
	 * pulling in more display pixels either from the first currently
	 * displayed, or the lines above it.
	 */

	int spaceLeft = maxY - y;

	if (spaceLeft <= dInfoPtr->newTopPixelOffset) {
	    /*
	     * We can fill up all the needed space just by showing more of the
	     * current top line.
	     */

	    dInfoPtr->newTopPixelOffset -= spaceLeft;
	    y += spaceLeft;
	    spaceLeft = 0;
	} else {
	    Tcl_Size lineNum, bytesToCount;
	    DLine *lowestPtr;

	    /*
	     * Add in all of the current top line, which won't be enough to
	     * bring y up to maxY (if it was we would be in the 'if' block
	     * above).
	     */

	    y += dInfoPtr->newTopPixelOffset;
	    dInfoPtr->newTopPixelOffset = 0;

	    /*
	     * Layout an entire text line (potentially > 1 display line), then
	     * link in as many display lines as fit without moving the bottom
	     * line out of the window. Repeat this until all the extra space
	     * has been used up or we've reached the beginning of the text.
	     */

	    spaceLeft = maxY - y;
	    if (dInfoPtr->dLinePtr == NULL) {
		/*
		 * No lines have been laid out. This must be an empty peer
		 * widget.
		 */

		lineNum = TkBTreeNumLines(textPtr->sharedTextPtr->tree,
			textPtr) - 1;
		bytesToCount = INT_MAX;
	    } else {
		lineNum = TkBTreeLinesTo(textPtr,
			dInfoPtr->dLinePtr->index.linePtr);
		bytesToCount = dInfoPtr->dLinePtr->index.byteIndex;
		if (bytesToCount == 0) {
		    bytesToCount = INT_MAX;
		    lineNum--;
		}
	    }
	    for ( ; (lineNum >= 0) && (spaceLeft > 0); lineNum--) {
		int pixelHeight = 0;

		index.linePtr = TkBTreeFindLine(textPtr->sharedTextPtr->tree,
			textPtr, lineNum);
		index.byteIndex = 0;
		lowestPtr = NULL;

		do {
		    dlPtr = LayoutDLine(textPtr, &index);
		    pixelHeight += dlPtr->height;
		    dlPtr->nextPtr = lowestPtr;
		    lowestPtr = dlPtr;
		    if (dlPtr->length == 0 && dlPtr->height == 0) {
			bytesToCount--;
			break;
		    }	/* elide */
		    TkTextIndexForwBytes(textPtr, &index, dlPtr->byteCount,
			    &index);
		    bytesToCount -= dlPtr->byteCount;
		} while ((bytesToCount > 0)
			&& (index.linePtr == lowestPtr->index.linePtr));

		/*
		 * We may not have examined the entire line (depending on the
		 * value of 'bytesToCount', so we only want to set this if it
		 * is genuinely bigger).
		 */

		if (pixelHeight > TkBTreeLinePixelCount(textPtr,
			lowestPtr->index.linePtr)) {
		    TkBTreeAdjustPixelHeight(textPtr,
			    lowestPtr->index.linePtr, pixelHeight, 0);
		    if (index.linePtr != lowestPtr->index.linePtr) {
			/*
			 * We examined the entire line, so can update the
			 * epoch.
			 */

			TkBTreeLinePixelEpoch(textPtr,
				lowestPtr->index.linePtr) =
				dInfoPtr->lineMetricUpdateEpoch;
		    }
		}

		/*
		 * Scan through the display lines from the bottom one up to
		 * the top one.
		 */

		while (lowestPtr != NULL) {
		    dlPtr = lowestPtr;
		    spaceLeft -= dlPtr->height;
		    lowestPtr = dlPtr->nextPtr;
		    dlPtr->nextPtr = dInfoPtr->dLinePtr;
		    dInfoPtr->dLinePtr = dlPtr;
		    if (tkTextDebug) {
			char string[TK_POS_CHARS];

			TkTextPrintIndex(textPtr, &dlPtr->index, string);
			LOG("tk_textRelayout", string);
		    }
		    if (spaceLeft <= 0) {
			break;
		    }
		}
		FreeDLines(textPtr, lowestPtr, NULL, DLINE_FREE);
		bytesToCount = INT_MAX;
	    }

	    /*
	     * We've either filled in the space we wanted to or we've run out
	     * of display lines at the top of the text. Note that we already
	     * set dInfoPtr->newTopPixelOffset to zero above.
	     */

	    if (spaceLeft < 0) {
		/*
		 * We've laid out a few too many vertical pixels at or above
		 * the first line. Therefore we only want to show part of the
		 * first displayed line, so that the last displayed line just
		 * fits in the window.
		 */

		dInfoPtr->newTopPixelOffset = -spaceLeft;
		if (dInfoPtr->newTopPixelOffset>=dInfoPtr->dLinePtr->height) {
		    /*
		     * Somehow the entire first line we laid out is shorter
		     * than the new offset. This should not occur and would
		     * indicate a bad problem in the logic above.
		     */

		    Tcl_Panic("Error in pixel height consistency while filling in spacesLeft");
		}
	    }
	}

	/*
	 * Now we're all done except that the y-coordinates in all the DLines
	 * are wrong and the top index for the text is wrong. Update them.
	 */

	if (dInfoPtr->dLinePtr != NULL) {
	    textPtr->topIndex = dInfoPtr->dLinePtr->index;
	    y = dInfoPtr->y - dInfoPtr->newTopPixelOffset;
	    for (dlPtr = dInfoPtr->dLinePtr; dlPtr != NULL;
		    dlPtr = dlPtr->nextPtr) {
		if (y > dInfoPtr->maxY) {
		    Tcl_Panic("Added too many new lines in UpdateDisplayInfo");
		}
		dlPtr->y = y;
		y += dlPtr->height;
	    }
	}
    }

    /*
     * If the old top or bottom line has scrolled elsewhere on the screen, we
     * may not be able to re-use its old contents by copying bits (e.g., a
     * beveled edge that was drawn when it was at the top or bottom won't be
     * drawn when the line is in the middle and its neighbor has a matching
     * background). Similarly, if the new top or bottom line came from
     * somewhere else on the screen, we may not be able to copy the old bits.
     */

    dlPtr = dInfoPtr->dLinePtr;
    if (dlPtr != NULL) {
	if ((dlPtr->flags & HAS_3D_BORDER) && !(dlPtr->flags & TOP_LINE)) {
	    dlPtr->flags |= OLD_Y_INVALID;
	}
	while (true) {
	    if ((dlPtr->flags & TOP_LINE) && (dlPtr != dInfoPtr->dLinePtr)
		    && (dlPtr->flags & HAS_3D_BORDER)) {
		dlPtr->flags |= OLD_Y_INVALID;
	    }

	    /*
	     * If the old top-line was not completely showing (i.e. the
	     * pixelOffset is non-zero) and is no longer the top-line, then we
	     * must re-draw it.
	     */

	    if ((dlPtr->flags & TOP_LINE) &&
		    dInfoPtr->topPixelOffset!=0 && dlPtr!=dInfoPtr->dLinePtr) {
		dlPtr->flags |= OLD_Y_INVALID;
	    }
	    if ((dlPtr->flags & BOTTOM_LINE) && (dlPtr->nextPtr != NULL)
		    && (dlPtr->flags & HAS_3D_BORDER)) {
		dlPtr->flags |= OLD_Y_INVALID;
	    }
	    if (dlPtr->nextPtr == NULL) {
		if ((dlPtr->flags & HAS_3D_BORDER)
			&& !(dlPtr->flags & BOTTOM_LINE)) {
		    dlPtr->flags |= OLD_Y_INVALID;
		}
		dlPtr->flags &= ~TOP_LINE;
		dlPtr->flags |= BOTTOM_LINE;
		break;
	    }
	    dlPtr->flags &= ~(TOP_LINE|BOTTOM_LINE);
	    dlPtr = dlPtr->nextPtr;
	}
	dInfoPtr->dLinePtr->flags |= TOP_LINE;
	dInfoPtr->topPixelOffset = dInfoPtr->newTopPixelOffset;
    }

    /*
     * Arrange for scrollbars to be updated.
     */

    textPtr->flags |= UPDATE_SCROLLBARS;

    /*
     * Deal with horizontal scrolling:
     * 1. If there's empty space to the right of the longest line, shift the
     *	  screen to the right to fill in the empty space.
     * 2. If the desired horizontal scroll position has changed, force a full
     *	  redisplay of all the lines in the widget.
     * 3. If the wrap mode isn't "none" then re-scroll to the base position.
     */

    dInfoPtr->maxLength = 0;
    for (dlPtr = dInfoPtr->dLinePtr; dlPtr != NULL;
	    dlPtr = dlPtr->nextPtr) {
	if (dlPtr->length > dInfoPtr->maxLength) {
	    dInfoPtr->maxLength = dlPtr->length;
	}
    }
    maxOffset = dInfoPtr->maxLength - (dInfoPtr->maxX - dInfoPtr->x);

    xPixelOffset = dInfoPtr->newXPixelOffset;
    if (xPixelOffset > maxOffset) {
	xPixelOffset = maxOffset;
    }
    if (xPixelOffset < 0) {
	xPixelOffset = 0;
    }

    /*
     * Here's a problem: see the tests textDisp-29.2.1-4
     *
     * If the widget is being created, but has not yet been configured it will
     * have a maxY of 1 above, and we won't have examined all the lines
     * (just the first line, in fact), and so maxOffset will not be a true
     * reflection of the widget's lines. Therefore we must not overwrite the
     * original newXPixelOffset in this case.
     */

    if (!(((Tk_FakeWin *) (textPtr->tkwin))->flags & TK_NEED_CONFIG_NOTIFY)) {
	dInfoPtr->newXPixelOffset = xPixelOffset;
    }

    if (xPixelOffset != dInfoPtr->curXPixelOffset) {
	dInfoPtr->curXPixelOffset = xPixelOffset;
	for (dlPtr = dInfoPtr->dLinePtr; dlPtr != NULL;
		dlPtr = dlPtr->nextPtr) {
	    dlPtr->flags |= OLD_Y_INVALID;
	}
    }
}

/*
 *----------------------------------------------------------------------
 *
 * FreeDLines --
 *
 *	This function is called to free up all of the resources associated
 *	with one or more DLine structures.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Memory gets freed and various other resources are released.
 *
 *----------------------------------------------------------------------
 */

static void
FreeDLines(
    TkText *textPtr,		/* Information about overall text widget. */
    DLine *firstPtr,	/* Pointer to first DLine to free up. */
    DLine *lastPtr,		/* Pointer to DLine just after last one to
				 * free (NULL means everything starting with
				 * firstPtr). */
    int action)			/* DLINE_UNLINK means DLines are currently
				 * linked into the list rooted at
				 * textPtr->dInfoPtr->dLinePtr and they have
				 * to be unlinked. DLINE_FREE means just free
				 * without unlinking. DLINE_FREE_TEMP means
				 * the DLine given is just a temporary one and
				 * we shouldn't invalidate anything for the
				 * overall widget. */
{
    TkTextDispChunk *chunkPtr, *nextChunkPtr;
    DLine *nextDLinePtr;

    if (action == DLINE_FREE_TEMP) {
#if 0
	lineHeightsRecalculated++;
#endif
	if (tkTextDebug) {
	    char string[TK_POS_CHARS];

	    /*
	     * Debugging is enabled, so keep a log of all the lines whose
	     * height was recalculated. The test suite uses this information.
	     */

	    TkTextPrintIndex(textPtr, &firstPtr->index, string);
	    LOG("tk_textHeightCalc", string);
	}
    } else if (action == DLINE_UNLINK) {
	if (textPtr->dInfoPtr->dLinePtr == firstPtr) {
	    textPtr->dInfoPtr->dLinePtr = lastPtr;
	} else {
	    DLine *prevPtr;

	    for (prevPtr = textPtr->dInfoPtr->dLinePtr;
		    prevPtr->nextPtr != firstPtr; prevPtr = prevPtr->nextPtr) {
		/* Empty loop body. */
	    }
	    prevPtr->nextPtr = lastPtr;
	}
    }
    while (firstPtr != lastPtr) {
	nextDLinePtr = firstPtr->nextPtr;
	for (chunkPtr = firstPtr->chunkPtr; chunkPtr != NULL;
		chunkPtr = nextChunkPtr) {
	    if (chunkPtr->undisplayProc != NULL) {
		chunkPtr->undisplayProc(textPtr, chunkPtr);
	    }
	    FreeStyle(textPtr, chunkPtr->stylePtr);
	    nextChunkPtr = chunkPtr->nextPtr;
	    Tcl_Free(chunkPtr);
	}
	Tcl_Free(firstPtr);
	firstPtr = nextDLinePtr;
    }
    if (action != DLINE_FREE_TEMP) {
	textPtr->dInfoPtr->dLinesInvalidated = 1;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * DisplayDLine --
 *
 *	This function is invoked to draw a single line on the screen.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The line given by dlPtr is drawn at its correct position in textPtr's
 *	window. Note that this is one *display* line, not one *text* line.
 *
 *----------------------------------------------------------------------
 */

static void
DisplayDLine(
    TkText *textPtr,		/* Text widget in which to draw line. */
    DLine *dlPtr,		/* Information about line to draw. */
    DLine *prevPtr,		/* Line just before one to draw, or NULL if
				 * dlPtr is the top line. */
    Pixmap pixmap)		/* Pixmap to use for double-buffering. Caller
				 * must make sure it's large enough to hold
				 * line. */
{
    TkTextDispChunk *chunkPtr, tmpChunk, *otherChunkPtr = NULL;
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    Display *display;
    int height, y_off;
    struct TextStyle tmpStyle;
    TkBorder *borderPtr;
    bool blockCursor = textPtr->insertCursorType;
    bool haveFocus = (textPtr->flags & GOT_FOCUS) != 0;
    bool showInsertCursor = (textPtr->flags & INSERT_ON) != 0;
    bool solidUnfocussed =
	    textPtr->insertUnfocussed == TK_TEXT_INSERT_NOFOCUS_SOLID;
#ifndef TK_NO_DOUBLE_BUFFERING
    const int y = 0;
#else
    const int y = dlPtr->y;
#endif /* TK_NO_DOUBLE_BUFFERING */
    CharInfo ci;

    if (dlPtr->chunkPtr == NULL) return;

    display = Tk_Display(textPtr->tkwin);

    height = dlPtr->height;
    if ((height + dlPtr->y) > dInfoPtr->maxY) {
	height = dInfoPtr->maxY - dlPtr->y;
    }
    if (dlPtr->y < dInfoPtr->y) {
	y_off = dInfoPtr->y - dlPtr->y;
	height -= y_off;
    } else {
	y_off = 0;
    }

#ifdef TK_NO_DOUBLE_BUFFERING
    Tk_ClipDrawableToRect(display, pixmap, dInfoPtr->x, y + y_off,
	    dInfoPtr->maxX - dInfoPtr->x, height);
#endif /* TK_NO_DOUBLE_BUFFERING */

    /*
     * First, clear the area of the line to the background color for the text
     * widget.
     */

    Tk_Fill3DRectangle(textPtr->tkwin, pixmap, textPtr->border, 0, y,
	    Tk_Width(textPtr->tkwin), dlPtr->height, 0, TK_RELIEF_FLAT);

    /*
     * Second, draw background information for the whole line.
     */

    DisplayLineBackground(textPtr, dlPtr, prevPtr, pixmap);

    /*
     * Third, draw the background color of the left and right margins.
     */
    if (dlPtr->lMarginColor != NULL) {
	Tk_Fill3DRectangle(textPtr->tkwin, pixmap, dlPtr->lMarginColor, 0, y,
		dlPtr->lMarginWidth + dInfoPtr->x - dInfoPtr->curXPixelOffset,
		dlPtr->height, 0, TK_RELIEF_FLAT);
    }
    if (dlPtr->rMarginColor != NULL) {
	Tk_Fill3DRectangle(textPtr->tkwin, pixmap, dlPtr->rMarginColor,
		dInfoPtr->maxX - dlPtr->rMarginWidth + dInfoPtr->curXPixelOffset,
		y, dlPtr->rMarginWidth, dlPtr->height, 0, TK_RELIEF_FLAT);
    }

    /*
     * Make another pass through all of the chunks to redraw the insertion
     * cursor, if it is visible on this line. Must do it here rather than in
     * the foreground pass below because otherwise a wide insertion cursor
     * will obscure the character to its left.
     */

    if (textPtr->state != TK_TEXT_STATE_DISABLED) {
	for (chunkPtr = dlPtr->chunkPtr; (chunkPtr != NULL);
		chunkPtr = chunkPtr->nextPtr) {
	    if (chunkPtr->displayProc == TkTextInsertDisplayProc) {
		int x = chunkPtr->x + dInfoPtr->x - dInfoPtr->curXPixelOffset;

		chunkPtr->displayProc(textPtr, chunkPtr, x,
			y + dlPtr->spaceAbove,
			dlPtr->height - dlPtr->spaceAbove - dlPtr->spaceBelow,
			dlPtr->baseline - dlPtr->spaceAbove, display, pixmap,
			dlPtr->y + dlPtr->spaceAbove);
	    }
	}
    }

    /*
     * Make yet another pass through all of the chunks to redraw all of
     * foreground information. Note: we have to call the displayProc even for
     * chunks that are off-screen. This is needed, for example, so that
     * embedded windows can be unmapped in this case.
     */

    for (chunkPtr = dlPtr->chunkPtr; (chunkPtr != NULL);
	    chunkPtr = chunkPtr->nextPtr) {
	if (chunkPtr->displayProc == TkTextInsertDisplayProc) {
	    /*
	     * Already displayed the insertion cursor above. Don't do it again
	     * here.
	     */

	    if (blockCursor &&
		    ((haveFocus && showInsertCursor) ||
			(!haveFocus && solidUnfocussed)) &&
		    (chunkPtr->nextPtr != NULL) &&
		    (chunkPtr->nextPtr->displayProc == CharDisplayProc) &&
		    (chunkPtr->nextPtr->numBytes > 0)) {
		/*
		 * Make a temporary chunk for displaying the text
		 * within the block cursor later on.
		 */

		TkTextIndex index;
		int ix, iy, iw, ih, charWidth, cursorWidth;
		int endX;
		Tcl_Size numBytes;

		otherChunkPtr = &tmpChunk;
		*otherChunkPtr = *(chunkPtr->nextPtr);
		TkTextMarkSegToIndex(textPtr, textPtr->insertMarkPtr, &index);
		TkTextIndexBbox(textPtr, &index, &ix, &iy, &iw, &ih,
			&charWidth, &cursorWidth);
		numBytes = CharChunkMeasureChars(otherChunkPtr, NULL, 0,
			0, -1, otherChunkPtr->x,
			otherChunkPtr->x + cursorWidth, 0, &endX);
		if (numBytes > 0) {
		    XGCValues gcValues;
		    unsigned long mask;

		    otherChunkPtr->undisplayProc = NULL;
		    tmpStyle = *otherChunkPtr->stylePtr;
		    otherChunkPtr->stylePtr = &tmpStyle;
		    tmpStyle.bgGC = NULL;
		    mask = GCFont;
		    gcValues.font = Tk_FontId(tmpStyle.sValuePtr->tkfont);
		    mask |= GCForeground;
		    borderPtr = (TkBorder *) textPtr->border;
		    gcValues.foreground = borderPtr->bgColorPtr->pixel;
		    tmpStyle.fgGC = Tk_GetGC(textPtr->tkwin, mask, &gcValues);
		    /*
		     * With base chunks the copy keeps the base chunk: the text
		     * under the cursor is drawn in context, over the line.
		     */

		    ci = *((CharInfo *) (otherChunkPtr->clientData));
		    ci.numBytes = numBytes;
		    otherChunkPtr->clientData = &ci;
		    otherChunkPtr->numBytes = ci.numBytes;
		} else {
		    otherChunkPtr = NULL;
		}
	    }
	    continue;
	}

	/*
	 * Don't call if elide. This tax OK since not very many visible DLines
	 * in an area, but potentially many elide ones.
	 */

	if (chunkPtr->displayProc != NULL) {
	    int x = chunkPtr->x + dInfoPtr->x - dInfoPtr->curXPixelOffset;

	    if ((x + chunkPtr->width <= 0) || (x >= dInfoPtr->maxX)) {
		/*
		 * Note: we have to call the displayProc even for chunks that
		 * are off-screen. This is needed, for example, so that
		 * embedded windows can be unmapped in this case. Display the
		 * chunk at a coordinate that can be clearly identified by the
		 * displayProc as being off-screen to the left (the
		 * displayProc may not be able to tell if something is off to
		 * the right).
		 */

		x = -chunkPtr->width;
	    }
	    chunkPtr->displayProc(textPtr, chunkPtr, x,
		    y + dlPtr->spaceAbove, dlPtr->height - dlPtr->spaceAbove -
		    dlPtr->spaceBelow, dlPtr->baseline - dlPtr->spaceAbove,
		    display, pixmap, dlPtr->y + dlPtr->spaceAbove);
	}

	if (otherChunkPtr != NULL) {
	    if ((textPtr->tkwin != NULL) && !(textPtr->flags & DESTROYED)) {
		/*
		 * Draw text within (i.e. "under") the block cursor.
		 */

		int x = otherChunkPtr->x + dInfoPtr->x -
			dInfoPtr->curXPixelOffset;

		if ((x + otherChunkPtr->width <= 0) || (x >= dInfoPtr->maxX)) {
		    /*
		     * See note above.
		     */

		    x = -otherChunkPtr->width;
		}
		otherChunkPtr->displayProc(textPtr, otherChunkPtr, x,
			y + dlPtr->spaceAbove, dlPtr->height -
			dlPtr->spaceAbove - dlPtr->spaceBelow,
			dlPtr->baseline - dlPtr->spaceAbove,
			display, pixmap, dlPtr->y + dlPtr->spaceAbove);
	    }
	    if (otherChunkPtr->stylePtr->fgGC != NULL) {
		Tk_FreeGC(textPtr->display, otherChunkPtr->stylePtr->fgGC);
	    }
	    otherChunkPtr = NULL;
	}

	if ((textPtr->tkwin == NULL) || (textPtr->flags & DESTROYED)) {
	    /*
	     * A displayProc called in the loop above invoked a binding
	     * that caused the widget to be deleted. Don't do anything.
	     */
	    return;
	}
	if (dInfoPtr->dLinesInvalidated) {
	    return;
	}
    }

#ifndef TK_NO_DOUBLE_BUFFERING
    /*
     * Copy the pixmap onto the screen. If this is the first or last line on
     * the screen then copy a piece of the line, so that it doesn't overflow
     * into the border area. Another special trick: copy the padding area to
     * the left of the line; this is because the insertion cursor sometimes
     * overflows onto that area and we want to get as much of the cursor as
     * possible.
     */

    XCopyArea(display, pixmap, Tk_WindowId(textPtr->tkwin), dInfoPtr->copyGC,
	    dInfoPtr->x, y + y_off, (unsigned) (dInfoPtr->maxX - dInfoPtr->x),
	    (unsigned) height, dInfoPtr->x, dlPtr->y + y_off);
#else
    Tk_ClipDrawableToRect(display, pixmap, 0, 0, -1, -1);
#endif /* TK_NO_DOUBLE_BUFFERING */
#if 0
    linesRedrawn++;
#endif
}

/*
 *--------------------------------------------------------------
 *
 * DisplayLineBackground --
 *
 *	This function is called to fill in the background for a display line.
 *	It draws 3D borders cleverly so that adjacent chunks with the same
 *	style (whether on the same line or different lines) have a single 3D
 *	border around the whole region.
 *
 * Results:
 *	There is no return value. Pixmap is filled in with background
 *	information for dlPtr.
 *
 * Side effects:
 *	None.
 *
 *--------------------------------------------------------------
 */

static void
DisplayLineBackgroundInner(
    TkText *textPtr,		/* Text widget containing line. */
    DLine *dlPtr,	/* Information about line to draw. */
    DLine *prevPtr,		/* Line just above dlPtr, or NULL if dlPtr is
				 * the top-most line in the window. */
    Pixmap pixmap)		/* Pixmap to use for double-buffering. Caller
				 * must make sure it's large enough to hold
				 * line. Caller must also have filled it with
				 * the background color for the widget. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    TkTextDispChunk *chunkPtr;	/* Pointer to chunk in the current line. */
    TkTextDispChunk *chunkPtr2;	/* Pointer to chunk in the line above or below
				 * the current one. NULL if we're to the left
				 * of or to the right of the chunks in the
				 * line. */
    TkTextDispChunk *nextPtr2;	/* Next chunk after chunkPtr2 (it's not the
				 * same as chunkPtr2->nextPtr in the case
				 * where chunkPtr2 is NULL because the line is
				 * indented). */
    int leftX;			/* The left edge of the region we're currently
				 * working on. */
    int leftXIn;		/* 1 means beveled edge at leftX slopes right
				 * as it goes down, 0 means it slopes left as
				 * it goes down. */
    int rightX;			/* Right edge of chunkPtr. */
    int rightX2;		/* Right edge of chunkPtr2. */
    int matchLeft;		/* Does the style of this line match that of
				 * its neighbor just to the left of the
				 * current x coordinate? */
    int matchRight;		/* Does line's style match its neighbor just
				 * to the right of the current x-coord? */
    int minX, maxX, xOffset, bw;
    StyleValues *sValuePtr;
    Display *display;
#ifndef TK_NO_DOUBLE_BUFFERING
    const int y = 0;
#else
    const int y = dlPtr->y;
#endif /* TK_NO_DOUBLE_BUFFERING */

    /*
     * Pass 1: scan through dlPtr from left to right. For each range of chunks
     * with the same style, draw the main background for the style plus the
     * vertical parts of the 3D borders (the left and right edges).
     */

    display = Tk_Display(textPtr->tkwin);
    minX = dInfoPtr->curXPixelOffset;
    xOffset = dInfoPtr->x - minX;
    maxX = minX + dInfoPtr->maxX - dInfoPtr->x;
    chunkPtr = dlPtr->chunkPtr;

    /*
     * Note A: in the following statement, and a few others later in this file
     * marked with "See Note A above", the right side of the assignment was
     * replaced with 0 on 6/18/97. This has the effect of highlighting the
     * empty space to the left of a line whenever the leftmost character of
     * the line is highlighted. This way, multi-line highlights always line up
     * along their left edges. However, this may look funny in the case where
     * a single word is highlighted. To undo the change, replace "leftX = 0"
     * with "leftX = chunkPtr->x" and "rightX2 = 0" with "rightX2 =
     * nextPtr2->x" here and at all the marked points below. This restores the
     * old behavior where empty space to the left of a line is not
     * highlighted, leaving a ragged left edge for multi-line highlights.
     */

    leftX = 0;
    for (; leftX < maxX; chunkPtr = chunkPtr->nextPtr) {
	if ((chunkPtr->nextPtr != NULL)
		&& SAME_BACKGROUND(chunkPtr->nextPtr->stylePtr,
		chunkPtr->stylePtr)) {
	    continue;
	}
	sValuePtr = chunkPtr->stylePtr->sValuePtr;
	rightX = chunkPtr->x + chunkPtr->width;
	if ((chunkPtr->nextPtr == NULL) && (rightX < maxX)) {
	    rightX = maxX;
	}
	if (chunkPtr->stylePtr->bgGC != NULL) {
	    /*
	     * Not visible - bail out now.
	     */

	    if (rightX + xOffset <= 0) {
		leftX = rightX;
		continue;
	    }

	    /*
	     * Trim the start position for drawing to be no further away than
	     * -borderWidth. The reason is that on many X servers drawing from
	     * -32768 (or less) to +something simply does not display
	     * correctly. [Patch #541999]
	     */

	    if ((leftX + xOffset) < -(sValuePtr->borderWidth)) {
		leftX = -sValuePtr->borderWidth - xOffset;
	    }
	    if ((rightX - leftX) > 32767) {
		rightX = leftX + 32767;
	    }

	    /*
	     * Prevent the borders from leaking on adjacent characters,
	     * which would happen for too large border width.
	     */

	    bw = sValuePtr->borderWidth;
	    if (leftX + sValuePtr->borderWidth > rightX) {
		bw = rightX - leftX;
	    }

	    XFillRectangle(display, pixmap, chunkPtr->stylePtr->bgGC,
		    leftX + xOffset, y, (unsigned int) (rightX - leftX),
		    (unsigned int) dlPtr->height);
	    if (sValuePtr->relief != TK_RELIEF_FLAT) {
		Tk_3DVerticalBevel(textPtr->tkwin, pixmap, sValuePtr->border,
			leftX + xOffset, y, bw, dlPtr->height, 1,
			sValuePtr->relief);
		Tk_3DVerticalBevel(textPtr->tkwin, pixmap, sValuePtr->border,
			rightX - bw + xOffset, y, bw, dlPtr->height, 0,
			sValuePtr->relief);
	    }
	}
	leftX = rightX;
    }

    /*
     * Pass 2: draw the horizontal bevels along the top of the line. To do
     * this, scan through dlPtr from left to right while simultaneously
     * scanning through the line just above dlPtr. ChunkPtr2 and nextPtr2
     * refer to two adjacent chunks in the line above.
     */

    chunkPtr = dlPtr->chunkPtr;
    leftX = 0;				/* See Note A above. */
    leftXIn = 1;
    rightX = chunkPtr->x + chunkPtr->width;
    if ((chunkPtr->nextPtr == NULL) && (rightX < maxX)) {
	rightX = maxX;
    }
    chunkPtr2 = NULL;
    if (prevPtr != NULL && prevPtr->chunkPtr != NULL) {
	/*
	 * Find the chunk in the previous line that covers leftX.
	 */

	nextPtr2 = prevPtr->chunkPtr;
	rightX2 = 0;			/* See Note A above. */
	while (rightX2 <= leftX) {
	    chunkPtr2 = nextPtr2;
	    if (chunkPtr2 == NULL) {
		break;
	    }
	    nextPtr2 = chunkPtr2->nextPtr;
	    rightX2 = chunkPtr2->x + chunkPtr2->width;
	    if (nextPtr2 == NULL) {
		rightX2 = INT_MAX;
	    }
	}
    } else {
	nextPtr2 = NULL;
	rightX2 = INT_MAX;
    }

    while (leftX < maxX) {
	matchLeft = (chunkPtr2 != NULL)
		&& SAME_BACKGROUND(chunkPtr2->stylePtr, chunkPtr->stylePtr);
	sValuePtr = chunkPtr->stylePtr->sValuePtr;
	if (rightX <= rightX2) {
	    /*
	     * The chunk in our line is about to end. If its style changes
	     * then draw the bevel for the current style.
	     */

	    if ((chunkPtr->nextPtr == NULL)
		    || !SAME_BACKGROUND(chunkPtr->stylePtr,
		    chunkPtr->nextPtr->stylePtr)) {
		if (!matchLeft && (sValuePtr->relief != TK_RELIEF_FLAT)) {
		    Tk_3DHorizontalBevel(textPtr->tkwin, pixmap,
			    sValuePtr->border, leftX + xOffset, y,
			    rightX - leftX, sValuePtr->borderWidth, leftXIn,
			    1, 1, sValuePtr->relief);
		}
		leftX = rightX;
		leftXIn = 1;

		/*
		 * If the chunk in the line above is also ending at the same
		 * point then advance to the next chunk in that line.
		 */

		if ((rightX == rightX2) && (chunkPtr2 != NULL)) {
		    goto nextChunk2;
		}
	    }
	    chunkPtr = chunkPtr->nextPtr;
	    if (chunkPtr == NULL) {
		break;
	    }
	    rightX = chunkPtr->x + chunkPtr->width;
	    if ((chunkPtr->nextPtr == NULL) && (rightX < maxX)) {
		rightX = maxX;
	    }
	    continue;
	}

	/*
	 * The chunk in the line above is ending at an x-position where there
	 * is no change in the style of the current line. If the style above
	 * matches the current line on one side of the change but not on the
	 * other, we have to draw an L-shaped piece of bevel.
	 */

	matchRight = (nextPtr2 != NULL)
		&& SAME_BACKGROUND(nextPtr2->stylePtr, chunkPtr->stylePtr);
	if (matchLeft && !matchRight) {
	    bw = sValuePtr->borderWidth;
	    if (rightX2 - sValuePtr->borderWidth < leftX) {
		bw = rightX2 - leftX;
	    }
	    if (sValuePtr->relief != TK_RELIEF_FLAT) {
		Tk_3DVerticalBevel(textPtr->tkwin, pixmap, sValuePtr->border,
			rightX2 - bw + xOffset, y, bw,
			sValuePtr->borderWidth, 0, sValuePtr->relief);
	    }
	    leftX = rightX2 - bw;
	    leftXIn = 0;
	} else if (!matchLeft && matchRight
		&& (sValuePtr->relief != TK_RELIEF_FLAT)) {
	    bw = sValuePtr->borderWidth;
	    if (rightX2 + sValuePtr->borderWidth > rightX) {
		bw = rightX - rightX2;
	    }
	    Tk_3DVerticalBevel(textPtr->tkwin, pixmap, sValuePtr->border,
		    rightX2 + xOffset, y, bw, sValuePtr->borderWidth,
		    1, sValuePtr->relief);
	    Tk_3DHorizontalBevel(textPtr->tkwin, pixmap, sValuePtr->border,
		    leftX + xOffset, y, rightX2 + bw - leftX,
		    sValuePtr->borderWidth, leftXIn, 0, 1,
		    sValuePtr->relief);
	}

    nextChunk2:
	chunkPtr2 = nextPtr2;
	if (chunkPtr2 == NULL) {
	    rightX2 = INT_MAX;
	} else {
	    nextPtr2 = chunkPtr2->nextPtr;
	    rightX2 = chunkPtr2->x + chunkPtr2->width;
	    if (nextPtr2 == NULL) {
		rightX2 = INT_MAX;
	    }
	}
    }

    /*
     * Pass 3: draw the horizontal bevels along the bottom of the line. This
     * uses the same approach as pass 2.
     */

    chunkPtr = dlPtr->chunkPtr;
    leftX = 0;				/* See Note A above. */
    leftXIn = 0;
    rightX = chunkPtr->x + chunkPtr->width;
    if ((chunkPtr->nextPtr == NULL) && (rightX < maxX)) {
	rightX = maxX;
    }
    chunkPtr2 = NULL;
    if (dlPtr->nextPtr != NULL && dlPtr->nextPtr->chunkPtr != NULL) {
	/*
	 * Find the chunk in the next line that covers leftX.
	 */

	nextPtr2 = dlPtr->nextPtr->chunkPtr;
	rightX2 = 0;			/* See Note A above. */
	while (rightX2 <= leftX) {
	    chunkPtr2 = nextPtr2;
	    if (chunkPtr2 == NULL) {
		break;
	    }
	    nextPtr2 = chunkPtr2->nextPtr;
	    rightX2 = chunkPtr2->x + chunkPtr2->width;
	    if (nextPtr2 == NULL) {
		rightX2 = INT_MAX;
	    }
	}
    } else {
	nextPtr2 = NULL;
	rightX2 = INT_MAX;
    }

    while (leftX < maxX) {
	matchLeft = (chunkPtr2 != NULL)
		&& SAME_BACKGROUND(chunkPtr2->stylePtr, chunkPtr->stylePtr);
	sValuePtr = chunkPtr->stylePtr->sValuePtr;
	if (rightX <= rightX2) {
	    if ((chunkPtr->nextPtr == NULL)
		    || !SAME_BACKGROUND(chunkPtr->stylePtr,
		    chunkPtr->nextPtr->stylePtr)) {
		if (!matchLeft && (sValuePtr->relief != TK_RELIEF_FLAT)) {
		    Tk_3DHorizontalBevel(textPtr->tkwin, pixmap,
			    sValuePtr->border, leftX + xOffset,
			    y + dlPtr->height - sValuePtr->borderWidth,
			    rightX - leftX, sValuePtr->borderWidth, leftXIn,
			    0, 0, sValuePtr->relief);
		}
		leftX = rightX;
		leftXIn = 0;
		if ((rightX == rightX2) && (chunkPtr2 != NULL)) {
		    goto nextChunk2b;
		}
	    }
	    chunkPtr = chunkPtr->nextPtr;
	    if (chunkPtr == NULL) {
		break;
	    }
	    rightX = chunkPtr->x + chunkPtr->width;
	    if ((chunkPtr->nextPtr == NULL) && (rightX < maxX)) {
		rightX = maxX;
	    }
	    continue;
	}

	matchRight = (nextPtr2 != NULL)
		&& SAME_BACKGROUND(nextPtr2->stylePtr, chunkPtr->stylePtr);
	if (matchLeft && !matchRight) {
	    bw = sValuePtr->borderWidth;
	    if (rightX2 - sValuePtr->borderWidth < leftX) {
		bw = rightX2 - leftX;
	    }
	    if (sValuePtr->relief != TK_RELIEF_FLAT) {
		Tk_3DVerticalBevel(textPtr->tkwin, pixmap, sValuePtr->border,
			rightX2 - bw + xOffset,
			y + dlPtr->height - sValuePtr->borderWidth,
			bw, sValuePtr->borderWidth, 0, sValuePtr->relief);
	    }
	    leftX = rightX2 - bw;
	    leftXIn = 1;
	} else if (!matchLeft && matchRight
		&& (sValuePtr->relief != TK_RELIEF_FLAT)) {
	    bw = sValuePtr->borderWidth;
	    if (rightX2 + sValuePtr->borderWidth > rightX) {
		bw = rightX - rightX2;
	    }
	    Tk_3DVerticalBevel(textPtr->tkwin, pixmap, sValuePtr->border,
		    rightX2 + xOffset,
		    y + dlPtr->height - sValuePtr->borderWidth, bw,
		    sValuePtr->borderWidth, 1, sValuePtr->relief);
	    Tk_3DHorizontalBevel(textPtr->tkwin, pixmap, sValuePtr->border,
		    leftX + xOffset,
		    y + dlPtr->height - sValuePtr->borderWidth,
		    rightX2 + bw - leftX, sValuePtr->borderWidth, leftXIn,
		    1, 0, sValuePtr->relief);
	}

    nextChunk2b:
	chunkPtr2 = nextPtr2;
	if (chunkPtr2 == NULL) {
	    rightX2 = INT_MAX;
	} else {
	    nextPtr2 = chunkPtr2->nextPtr;
	    rightX2 = chunkPtr2->x + chunkPtr2->width;
	    if (nextPtr2 == NULL) {
		rightX2 = INT_MAX;
	    }
	}
    }
}


/*
 *--------------------------------------------------------------
 *
 * VisualChunkOrder, DisplayLineBackground --
 *
 *	DisplayLineBackgroundInner scans the chunks of a line "from left to
 *	right" by following the chunk list.  The chunks of RTL text lie in
 *	visual order while the list is in logical order, so, for the duration
 *	of the call, the lists of the lines involved are relinked in order of
 *	increasing x (stable, so zero-width chunks keep their logical order),
 *	and restored afterwards.  Without this the background of a tag that
 *	splits RTL text (the selection!) is painted at the wrong place or with
 *	a negative width, which looks like the highlight dancing.
 *
 *--------------------------------------------------------------
 */

typedef struct {
    DLine *dlPtr;
    TkTextDispChunk **chunks;	/* Logical order, or NULL if untouched. */
    int count;
} ChunkRelink;

static void
RelinkVisual(
    ChunkRelink *rl,
    DLine *dlPtr)
{
    TkTextDispChunk *chunkPtr, **sorted;
    int n = 0, i, j;
    bool ordered = true;

    rl->dlPtr = dlPtr;
    rl->chunks = NULL;
    rl->count = 0;
    if (dlPtr == NULL || dlPtr->chunkPtr == NULL) {
	return;
    }
    for (chunkPtr = dlPtr->chunkPtr; chunkPtr != NULL;
	    chunkPtr = chunkPtr->nextPtr) {
	if (chunkPtr->nextPtr != NULL && chunkPtr->nextPtr->x < chunkPtr->x) {
	    ordered = false;
	}
	n++;
    }
    if (ordered) {
	return;
    }
    rl->chunks = (TkTextDispChunk **)Tcl_Alloc(n * sizeof(*rl->chunks));
    sorted = (TkTextDispChunk **)Tcl_Alloc(n * sizeof(*sorted));
    rl->count = n;
    for (i = 0, chunkPtr = dlPtr->chunkPtr; chunkPtr != NULL;
	    chunkPtr = chunkPtr->nextPtr, i++) {
	rl->chunks[i] = chunkPtr;
    }
    for (i = 0; i < n; i++) {		/* Stable insertion sort by x. */
	TkTextDispChunk *c = rl->chunks[i];

	for (j = i; j > 0 && sorted[j-1]->x > c->x; j--) {
	    sorted[j] = sorted[j-1];
	}
	sorted[j] = c;
    }
    for (i = 0; i < n; i++) {
	sorted[i]->nextPtr = (i + 1 < n) ? sorted[i+1] : NULL;
    }
    dlPtr->chunkPtr = sorted[0];
    Tcl_Free(sorted);
}

static void
RestoreLogical(
    ChunkRelink *rl)
{
    int i;

    if (rl->chunks == NULL) {
	return;
    }
    for (i = 0; i < rl->count; i++) {
	rl->chunks[i]->nextPtr = (i + 1 < rl->count) ? rl->chunks[i+1] : NULL;
    }
    rl->dlPtr->chunkPtr = rl->chunks[0];
    Tcl_Free(rl->chunks);
    rl->chunks = NULL;
}

static void
DisplayLineBackground(
    TkText *textPtr,
    DLine *dlPtr,
    DLine *prevPtr,
    Pixmap pixmap)
{
    ChunkRelink cur, prev, next;

    RelinkVisual(&cur, dlPtr);
    RelinkVisual(&prev, prevPtr);
    RelinkVisual(&next, dlPtr->nextPtr);
    DisplayLineBackgroundInner(textPtr, dlPtr, prevPtr, pixmap);
    RestoreLogical(&next);
    RestoreLogical(&prev);
    RestoreLogical(&cur);
}

/*
 *----------------------------------------------------------------------
 *
 * AsyncUpdateLineMetrics --
 *
 *	This function is invoked as a background handler to update the pixel-
 *	height calculations of individual lines in an asychronous manner.
 *
 *	Currently a timer-handler is used for this purpose, which continuously
 *	reschedules itself. It may well be better to use some other approach
 *	(e.g., a background thread). We can't use an idle-callback because of
 *	a known bug in Tcl/Tk in which idle callbacks are not allowed to
 *	re-schedule themselves. This just causes an effective infinite loop.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Line heights may be recalculated.
 *
 *----------------------------------------------------------------------
 */

static void
AsyncUpdateLineMetrics(
    void *clientData)	/* Information about widget. */
{
    TkText *textPtr = (TkText *)clientData;
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    Tcl_Size lineNum;

    dInfoPtr->lineUpdateTimer = NULL;

    if ((textPtr->tkwin == NULL) || (textPtr->flags & DESTROYED)
	    || !Tk_IsMapped(textPtr->tkwin)) {
	/*
	 * The widget has been deleted, or is not mapped. Don't do anything.
	 */

	if (textPtr->refCount-- <= 1) {
	    Tcl_Free(textPtr);
	}
	return;
    }

    if (dInfoPtr->flags & REDRAW_PENDING) {
	/*
	 * Wait for the pending redisplay, which restarts the update when it
	 * is done. Polling for it with a short timer would starve the idle
	 * handlers (including the redisplay itself) when many text widgets do
	 * this at once. Polling with a when-idle handler would make a nested
	 * [update] during the redisplay (e.g. in the -create script of an
	 * embedded window) loop forever. [Bug 1348333]
	 */

	dInfoPtr->flags |= LINE_UPDATE_AFTER_REDRAW;
	return;
    }

    /*
     * Reify where we end or all hell breaks loose with the calculations when
     * we try to update. [Bug 2677890]
     */

    lineNum = dInfoPtr->currentMetricUpdateLine;
    if (dInfoPtr->lastMetricUpdateLine == -1) {
	dInfoPtr->lastMetricUpdateLine =
		TkBTreeNumLines(textPtr->sharedTextPtr->tree, textPtr);
    }

    /*
     * Update the lines in blocks of about 24 recalculations, or 250+ lines
     * examined, so we pass in 256 for 'doThisMuch'.
     */

    lineNum = TkTextUpdateLineMetrics(textPtr, lineNum,
	    dInfoPtr->lastMetricUpdateLine, 256);

    dInfoPtr->currentMetricUpdateLine = lineNum;

    if (tkTextDebug) {
	char buffer[2 * TCL_INTEGER_SPACE + 1];

	snprintf(buffer, sizeof(buffer), "%" TCL_Z_MODIFIER "d %" TCL_Z_MODIFIER "d", lineNum, dInfoPtr->lastMetricUpdateLine);
	LOG("tk_textInvalidateLine", buffer);
    }

    /*
     * If we're not in the middle of a long-line calculation (metricEpoch==-1)
     * and we've reached the last line, then we're done.
     */

    if (dInfoPtr->metricEpoch == -1
	    && lineNum == dInfoPtr->lastMetricUpdateLine) {
	/*
	 * We have looped over all lines, so we're done. We must release our
	 * refCount on the widget (the timer token was already set to NULL
	 * above). If there is a registered aftersync command, run that first.
	 * Cancel any pending idle task which would try to run the command
	 * after the afterSyncCmd pointer had been set to NULL.
	 */

	if (textPtr->afterSyncCmd) {
	    int code;
	    Tcl_CancelIdleCall(TkTextRunAfterSyncCmd, textPtr);
	    Tcl_Preserve(textPtr->interp);
	    code = Tcl_EvalObjEx(textPtr->interp, textPtr->afterSyncCmd,
		    TCL_EVAL_GLOBAL);
	    if (code == TCL_ERROR) {
		Tcl_AddErrorInfo(textPtr->interp, "\n    (text sync)");
		Tcl_BackgroundException(textPtr->interp, TCL_ERROR);
	    }
	    Tcl_Release(textPtr->interp);
	    Tcl_DecrRefCount(textPtr->afterSyncCmd);
	    textPtr->afterSyncCmd = NULL;
	}

	/*
	 * Fire the <<WidgetViewSync>> event since the widget view is in sync
	 * with its internal data (actually it will be after the next trip
	 * through the event loop, because the widget redraws at idle-time).
	 */
	GenerateWidgetViewSyncEvent(textPtr, 1);

	if (textPtr->refCount-- <= 1) {
	    Tcl_Free(textPtr);
	}
	return;
    }

    /*
     * Re-arm the timer. We already have a refCount on the text widget so no
     * need to adjust that.
     */

    dInfoPtr->lineUpdateTimer = Tcl_CreateTimerHandler(1,
	    AsyncUpdateLineMetrics, textPtr);
}

/*
 *----------------------------------------------------------------------
 *
 * RestartLineMetricsUpdate --
 *
 *	Called by DisplayText when the redisplay is no longer pending, to
 *	restart the asynchronous line metrics update if it was waiting for
 *	the redisplay.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	A timer handler may be scheduled.
 *
 *----------------------------------------------------------------------
 */

static void
RestartLineMetricsUpdate(
    TkText *textPtr)		/* Information about widget. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;

    if (dInfoPtr->flags & LINE_UPDATE_AFTER_REDRAW) {
	/*
	 * The reference count held for the waiting update passes to the
	 * timer.
	 */

	dInfoPtr->flags &= ~LINE_UPDATE_AFTER_REDRAW;
	dInfoPtr->lineUpdateTimer = Tcl_CreateTimerHandler(0,
		AsyncUpdateLineMetrics, textPtr);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * GenerateWidgetViewSyncEvent --
 *
 *      Send the <<WidgetViewSync>> event related to the text widget
 *      line metrics asynchronous update.  These events should only
 *      be sent when the sync status has changed.  So this function
 *      compares the requested state with the state saved in the
 *      TkText structure, and only generates the event if they are
 *      different.  This means that it is safe to call this function
 *      at any time when the state is known.
 *
 *      If an event is sent, the effect is equivalent to:
 *	   event generate $textWidget <<WidgetViewSync>> -data $s
 *      where $s is the sync status: true (when the widget view is in
 *      sync with its internal data) or false (when it is not).
 *
 * Results:
 *      None
 *
 * Side effects:
 *      If corresponding bindings are present, they will trigger.
 *
 *----------------------------------------------------------------------
 */

static void
GenerateWidgetViewSyncEvent(
    TkText *textPtr,	/* Information about text widget. */
    Bool InSync)	/* true if becoming in sync, false otherwise */
{
    Bool NewSyncState = (InSync != 0); /* ensure 0 or 1 value */
    Bool OldSyncState = !(textPtr->dInfoPtr->flags & OUT_OF_SYNC);

    if (NewSyncState != OldSyncState) {
	if (NewSyncState) {
	    textPtr->dInfoPtr->flags &= ~OUT_OF_SYNC;
	} else {
	    textPtr->dInfoPtr->flags |= OUT_OF_SYNC;
	}
	Tk_SendVirtualEvent(textPtr->tkwin, "WidgetViewSync",
		Tcl_NewBooleanObj(NewSyncState));
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextUpdateLineMetrics --
 *
 *	This function updates the pixel height calculations of a range of
 *	lines in the widget. The range is from lineNum to endLine, but, if
 *	doThisMuch is positive, then the function may return earlier, once a
 *	certain number of lines has been examined. The line counts are from 0.
 *
 *	If doThisMuch is -1, then all lines in the range will be updated. This
 *	will potentially take quite some time for a large text widget.
 *
 *	Note: with bad input for lineNum and endLine, this function can loop
 *	indefinitely.
 *
 * Results:
 *	The index of the last line examined (or -1 if we are about to wrap
 *	around from end to beginning of the widget, and the next line will be
 *	the first line).
 *
 * Side effects:
 *	Line heights may be recalculated.
 *
 *----------------------------------------------------------------------
 */

Tcl_Size
TkTextUpdateLineMetrics(
    TkText *textPtr,		/* Information about widget. */
    Tcl_Size lineNum,		/* Start at this line. */
    Tcl_Size endLine,		/* Go no further than this line. */
    int doThisMuch)		/* How many lines to check, or how many 10s of
				 * lines to recalculate. If '-1' then do
				 * everything in the range (which may take a
				 * while). */
{
    TkTextLine *linePtr = NULL;
    Tcl_Size count = 0;
    Tcl_Size totalLines = TkBTreeNumLines(textPtr->sharedTextPtr->tree, textPtr);
    bool fullUpdateRequested = (lineNum == 0 &&
			       endLine == totalLines &&
			       doThisMuch == -1);

    if (totalLines == 0) {
	/*
	 * Empty peer widget.
	 */

	return endLine;
    }

    while (true) {

	/*
	 * Get a suitable line.
	 */

	if (lineNum == -1 && linePtr == NULL) {
	    lineNum = 0;
	    linePtr = TkBTreeFindLine(textPtr->sharedTextPtr->tree, textPtr,
		    lineNum);
	} else {
	    if (lineNum == -1 || linePtr == NULL) {
		if (lineNum == -1) {
		    lineNum = 0;
		}
		linePtr = TkBTreeFindLine(textPtr->sharedTextPtr->tree,
			textPtr, lineNum);
	    } else {
		lineNum++;
		linePtr = TkBTreeNextLine(textPtr, linePtr);
	    }

	    /*
	     * If we're in the middle of a partial-line height calculation,
	     * then we can't be done.
	     */

	    if (textPtr->dInfoPtr->metricEpoch == -1 && lineNum == endLine) {


		/*
		 * We have looped over all lines, so we're done.
		 */

		break;
	    }
	}

	if (lineNum < totalLines) {
	    if (tkTextDebug) {
		char buffer[4 * TCL_INTEGER_SPACE + 3];

		snprintf(buffer, sizeof(buffer), "%" TCL_Z_MODIFIER "d %" TCL_Z_MODIFIER "d %" TCL_Z_MODIFIER "d %" TCL_Z_MODIFIER "d",
			lineNum, endLine, totalLines, count);
		LOG("tk_textInvalidateLine", buffer);
	    }

	    /*
	     * Now update the line's metrics if necessary.
	     */

	    if (TkBTreeLinePixelEpoch(textPtr, linePtr)
		    == textPtr->dInfoPtr->lineMetricUpdateEpoch) {

		/*
		 * This line is already up to date. That means there's nothing
		 * to do here.
		 */

	    } else if (doThisMuch == -1) {
		count += 8 * TkTextUpdateOneLine(textPtr, linePtr, 0,NULL,0);
	    } else {
		TkTextIndex index;
		TkTextIndex *indexPtr;
		int pixelHeight;

		/*
		 * If the metric epoch is the same as the widget's epoch, then
		 * we know that indexPtrs are still valid, and if the cached
		 * metricIndex (if any) is for the same line as we wish to
		 * examine, then we are looking at a long line wrapped many
		 * times, which we will examine in pieces.
		 */

		if (textPtr->dInfoPtr->metricEpoch ==
			textPtr->sharedTextPtr->stateEpoch &&
			textPtr->dInfoPtr->metricIndex.linePtr==linePtr) {
		    indexPtr = &textPtr->dInfoPtr->metricIndex;
		    pixelHeight = textPtr->dInfoPtr->metricPixelHeight;
		} else {

		    /*
		     * We must reset the partial line height calculation data
		     * here, so we don't use it when it is out of date.
		     */

		    textPtr->dInfoPtr->metricEpoch = -1;
		    index.tree = textPtr->sharedTextPtr->tree;
		    index.linePtr = linePtr;
		    index.byteIndex = 0;
		    index.textPtr = NULL;
		    indexPtr = &index;
		    pixelHeight = 0;
		}

		/*
		 * Update the line and update the counter, counting 8 for each
		 * display line we actually re-layout.
		 */

		count += 8 * TkTextUpdateOneLine(textPtr, linePtr,
			pixelHeight, indexPtr, 1);

		if (indexPtr->linePtr == linePtr) {

		    /*
		     * We didn't complete the logical line, because it
		     * produced very many display lines, which must be because
		     * it must be a long line wrapped many times. So we must
		     * cache as far as we got for next time around.
		     */

		    if (pixelHeight == 0) {

			/*
			 * These have already been stored, unless we just
			 * started the new line.
			 */

			textPtr->dInfoPtr->metricIndex = index;
			textPtr->dInfoPtr->metricEpoch =
				textPtr->sharedTextPtr->stateEpoch;
		    }
		    textPtr->dInfoPtr->metricPixelHeight =
			    TkBTreeLinePixelCount(textPtr, linePtr);
		    break;
		}

		/*
		 * We're done with this long line.
		 */

		textPtr->dInfoPtr->metricEpoch = -1;
	    }
	} else {

	    /*
	     * We must never recalculate the height of the last artificial
	     * line. It must stay at zero, and if we recalculate it, it will
	     * change.
	     */

	    if (endLine >= totalLines) {
		lineNum = endLine;
		break;
	    }

	    /*
	     * Set things up for the next loop through.
	     */

	    lineNum = -1;
	}
	count++;

	if (doThisMuch != -1 && count >= doThisMuch) {
	    break;
	}
    }
    if (doThisMuch == -1) {

	/*
	 * If we were requested to update the entire range, then also update
	 * the scrollbar.
	 */

	GetYView(textPtr->interp, textPtr, 1);
    }
    if (fullUpdateRequested) {
	GenerateWidgetViewSyncEvent(textPtr, 1);
    }
    return lineNum;
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextInvalidateLineMetrics, TextInvalidateLineMetrics --
 *
 *	Mark a number of text lines as having invalid line metric
 *	calculations. Never call this with linePtr as the last (artificial)
 *	line in the text. Depending on 'action' which indicates whether the
 *	given lines are simply invalid or have been inserted or deleted, the
 *	pre-existing asynchronous line update range may need to be adjusted.
 *
 *	If linePtr is NULL then 'lineCount' and 'action' are ignored and all
 *	lines are invalidated.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	May schedule an asychronous callback.
 *
 *----------------------------------------------------------------------
 */

void
TkTextInvalidateLineMetrics(
    TkSharedText *sharedTextPtr,    /* Shared widget section for all peers, or
				     * NULL. */
    TkText *textPtr,		    /* Widget record for text widget. */
    TkTextLine *linePtr,	    /* Invalidation starts from this line. */
    Tcl_Size lineCount,		    /* And includes this many following lines. */
    TkTextInvalidateAction action)  /* Indicates what type of invalidation
				     * occurred, TK_TEXT_INVALIDATE_(ONLY|INSERT|DELETE). */
{
    if (sharedTextPtr == NULL) {
	TextInvalidateLineMetrics(textPtr, linePtr, lineCount, action);
    } else {
	textPtr = sharedTextPtr->peers;
	while (textPtr != NULL) {
	    TextInvalidateLineMetrics(textPtr, linePtr, lineCount, action);
	    textPtr = textPtr->next;
	}
    }
}

static void
TextInvalidateLineMetrics(
    TkText *textPtr,		    /* Widget record for text widget. */
    TkTextLine *linePtr,	    /* Invalidation starts from this line. */
    Tcl_Size lineCount,		    /* And includes this many following lines. */
    TkTextInvalidateAction action)  /* Indicates what type of invalidation
				     * occurred, TK_TEXT_INVALIDATE_(ONLY|INSERT|DELETE). */
{
    Tcl_Size fromLine;
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;

    if (linePtr != NULL) {
	Tcl_Size counter = lineCount;

	fromLine = TkBTreeLinesTo(textPtr, linePtr);

	/*
	 * Invalidate the height calculations of each line in the given range.
	 */

	TkBTreeLinePixelEpoch(textPtr, linePtr) = 0;
	while (counter > 0 && linePtr != NULL) {
	    linePtr = TkBTreeNextLine(textPtr, linePtr);
	    if (linePtr != NULL) {
		TkBTreeLinePixelEpoch(textPtr, linePtr) = 0;
	    }
	    counter--;
	}

	/*
	 * Now schedule an examination of each line in the union of the old
	 * and new update ranges, including the (possibly empty) range in
	 * between. If that between range is not-empty, then we are examining
	 * more lines than is strictly necessary (but the examination of the
	 * extra lines should be quick, since their pixelCalculationEpoch will
	 * be up to date). However, to keep track of that would require more
	 * complex record-keeping than what we have.
	 */

	if (!LineUpdatePending(dInfoPtr)) {
	    dInfoPtr->currentMetricUpdateLine = fromLine;
	    if (action == TK_TEXT_INVALIDATE_DELETE) {
		lineCount = 0;
	    }
	    dInfoPtr->lastMetricUpdateLine = fromLine + lineCount + 1;
	} else {
	    Tcl_Size toLine = fromLine + lineCount + 1;

	    if (action == TK_TEXT_INVALIDATE_DELETE) {
		if (toLine <= dInfoPtr->currentMetricUpdateLine) {
		    dInfoPtr->currentMetricUpdateLine = fromLine;
		    if (dInfoPtr->lastMetricUpdateLine != -1) {
			dInfoPtr->lastMetricUpdateLine -= lineCount;
		    }
		} else if (fromLine <= dInfoPtr->currentMetricUpdateLine) {
		    dInfoPtr->currentMetricUpdateLine = fromLine;
		    if (toLine <= dInfoPtr->lastMetricUpdateLine) {
			dInfoPtr->lastMetricUpdateLine -= lineCount;
		    }
		} else {
		    if (dInfoPtr->lastMetricUpdateLine != -1) {
			dInfoPtr->lastMetricUpdateLine = toLine;
		    }
		}
	    } else if (action == TK_TEXT_INVALIDATE_INSERT) {
		if (toLine <= dInfoPtr->currentMetricUpdateLine) {
		    dInfoPtr->currentMetricUpdateLine = fromLine;
		    if (dInfoPtr->lastMetricUpdateLine != -1) {
			dInfoPtr->lastMetricUpdateLine += lineCount;
		    }
		} else if (fromLine <= dInfoPtr->currentMetricUpdateLine) {
		    dInfoPtr->currentMetricUpdateLine = fromLine;
		    if (toLine <= dInfoPtr->lastMetricUpdateLine) {
			dInfoPtr->lastMetricUpdateLine += lineCount;
		    }
		    if (toLine > dInfoPtr->lastMetricUpdateLine) {
			dInfoPtr->lastMetricUpdateLine = toLine;
		    }
		} else {
		    if (dInfoPtr->lastMetricUpdateLine != -1) {
			dInfoPtr->lastMetricUpdateLine = toLine;
		    }
		}
	    } else {
		if (fromLine < dInfoPtr->currentMetricUpdateLine) {
		    dInfoPtr->currentMetricUpdateLine = fromLine;
		}
		if (dInfoPtr->lastMetricUpdateLine != -1
			&& toLine > dInfoPtr->lastMetricUpdateLine) {
		    dInfoPtr->lastMetricUpdateLine = toLine;
		}
	    }
	}
    } else {
	/*
	 * This invalidates the height of all lines in the widget.
	 */

	if ((++dInfoPtr->lineMetricUpdateEpoch) == 0) {
	    dInfoPtr->lineMetricUpdateEpoch++;
	}

	/*
	 * This has the effect of forcing an entire new loop of update checks
	 * on all lines in the widget.
	 */

	if (!LineUpdatePending(dInfoPtr)) {
	    dInfoPtr->currentMetricUpdateLine = -1;
	}
	dInfoPtr->lastMetricUpdateLine = dInfoPtr->currentMetricUpdateLine;
    }

    /*
     * Now re-set the current update calculations.
     */

    if (!LineUpdatePending(dInfoPtr)) {
	textPtr->refCount++;
	dInfoPtr->lineUpdateTimer = Tcl_CreateTimerHandler(1,
		AsyncUpdateLineMetrics, textPtr);
    }

    /*
     * The widget is out of sync: send a <<WidgetViewSync>> event.
     */
    GenerateWidgetViewSyncEvent(textPtr, 0);
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextFindDisplayLineEnd --
 *
 *	This function is invoked to find the index of the beginning or end of
 *	the particular display line on which the given index sits, whether
 *	that line is displayed or not.
 *
 *	If 'end' is zero, we look for the start, and if 'end' is one we look
 *	for the end.
 *
 *	If the beginning of the current display line is elided, and we are
 *	looking for the start of the line, then the returned index will be the
 *	first elided index on the display line.
 *
 *	Similarly if the end of the current display line is elided and we are
 *	looking for the end, then the returned index will be the last elided
 *	index on the display line.
 *
 * Results:
 *	Modifies indexPtr to point to the given end.
 *
 *	If xOffset is non-NULL, it is set to the x-pixel offset of the given
 *	original index within the given display line.
 *
 * Side effects:
 *	The combination of 'LayoutDLine' and 'FreeDLines' seems like a rather
 *	time-consuming way of gathering the information we need, so this would
 *	be a good place to look to speed up the calculations. In particular
 *	these calls will map and unmap embedded windows respectively, which I
 *	would hope isn't exactly necessary!
 *
 *	mojibake audit note: this function walks display-line and byte
 *	boundaries only (TkTextIndexBackBytes/TkTextIndexForwBytes and the
 *	dlPtr->byteCount produced by LayoutDLine) -- it contains no
 *	codepoint- or cluster-level iteration of its own, so there is
 *	nothing here for mojibake to replace. Display-line boundaries are
 *	themselves always chunk boundaries, and chunk boundaries are now
 *	guaranteed cluster-safe by the mojibake_grapheme_prev() clamp in
 *	TkTextCharLayoutProc, so this function inherits that guarantee for
 *	free rather than needing its own mojibake call.
 *
 *----------------------------------------------------------------------
 */

void
TkTextFindDisplayLineEnd(
    TkText *textPtr,		/* Widget record for text widget. */
    TkTextIndex *indexPtr,	/* Index we will adjust to the display line
				 * start or end. */
    int end,			/* 0 = start, 1 = end. */
    int *xOffset)		/* NULL, or used to store the x-pixel offset
				 * of the original index within its display
				 * line. */
{
    TkTextIndex index;

    if (!end && IsStartOfNotMergedLine(textPtr, indexPtr)) {
	/*
	 * Nothing to do.
	 */

	if (xOffset != NULL) {
	    *xOffset = 0;
	}
	return;
    }

    index = *indexPtr;
    index.byteIndex = 0;
    index.textPtr = NULL;

    while (true) {
	TkTextIndex endOfLastLine;

	if (TkTextIndexBackBytes(textPtr, &index, 1, &endOfLastLine)) {
	    /*
	     * Reached beginning of text.
	     */

	    break;
	}

	if (!TkTextIsElided(textPtr, &endOfLastLine, NULL)) {
	    /*
	     * The eol is not elided, so 'index' points to the start of a
	     * display line (as well as logical line).
	     */

	    break;
	}

	/*
	 * indexPtr's logical line is actually merged with the previous
	 * logical line whose eol is elided. Continue searching back to get a
	 * real line start.
	 */

	index = endOfLastLine;
	index.byteIndex = 0;
    }

    while (true) {
	DLine *dlPtr;
	Tcl_Size byteCount;
	TkTextIndex nextLineStart;

	dlPtr = LayoutDLine(textPtr, &index);
	byteCount = dlPtr->byteCount;

	TkTextIndexForwBytes(textPtr, &index, byteCount, &nextLineStart);

	/*
	 * 'byteCount' goes up to the beginning of the next display line, so
	 * equality here says we need one more line. We try to perform a quick
	 * comparison which is valid for the case where the logical line is
	 * the same, but otherwise fall back on a full TkTextIndexCmp.
	 */

	if (((index.linePtr == indexPtr->linePtr)
		&& (index.byteIndex + byteCount > indexPtr->byteIndex))
		|| (dlPtr->logicalLinesMerged > 0
		&& TkTextIndexCmp(&nextLineStart, indexPtr) > 0)) {
	    /*
	     * It's on this display line.
	     */

	    if (xOffset != NULL) {
		/*
		 * This call takes a byte index relative to the start of the
		 * current _display_ line, not logical line. We are about to
		 * overwrite indexPtr->byteIndex, so we must do this now.
		 */

		*xOffset = DlineXOfIndex(textPtr, dlPtr,
			TkTextIndexCountBytes(textPtr, &dlPtr->index,
			indexPtr));
	    }
	    if (end) {
		/*
		 * The index we want is the last character of the display
		 * line, which can take more than one byte. [Bug 18f35ed566]
		 */

		TkTextIndexBackChars(textPtr, &nextLineStart, 1, indexPtr,
			COUNT_INDICES);
	    } else {
		*indexPtr = index;
	    }
	    FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE_TEMP);
	    return;
	}

	FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE_TEMP);
	index = nextLineStart;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * CalculateDisplayLineHeight --
 *
 *	This function is invoked to recalculate the height of the particular
 *	display line which starts with the given index, whether that line is
 *	displayed or not.
 *
 *	This function does not, in itself, update any cached information about
 *	line heights. That should be done, where necessary, by its callers.
 *
 *	The behavior of this function is _undefined_ if indexPtr is not
 *	currently at the beginning of a display line or of an entirely elided
 *	logical line.
 *
 * Results:
 *	The number of vertical pixels used by the display line.
 *
 *	If 'byteCountPtr' is non-NULL, then returns in that pointer the number
 *	of byte indices on the given display line (which can be used to update
 *	indexPtr in a loop).
 *
 *	If 'mergedLinePtr' is non-NULL, then returns in that pointer the
 *	number of extra logical lines merged into the given display line.
 *
 * Side effects:
 *	The combination of 'LayoutDLine' and 'FreeDLines' seems like a rather
 *	time-consuming way of gathering the information we need, so this would
 *	be a good place to look to speed up the calculations. In particular
 *	these calls will map and unmap embedded windows respectively, which I
 *	would hope isn't exactly necessary!
 *
 *----------------------------------------------------------------------
 */

static int
CalculateDisplayLineHeight(
    TkText *textPtr,		/* Widget record for text widget. */
    const TkTextIndex *indexPtr,/* The index at the beginning of the display
				 * line of interest, or of an entirely elided
				 * logical line. */
    int *byteCountPtr,		/* NULL or used to return the number of byte
				 * indices on the given display line. */
    int *mergedLinePtr)		/* NULL or used to return if the given display
				 * line merges with a following logical line
				 * (because the eol is elided). */
{
    DLine *dlPtr;
    int pixelHeight;
    Tcl_Size maxBytes;

    if (tkTextDebug && !IsEntirelyElidedLine(textPtr, indexPtr, &maxBytes)) {
	bool oldtkTextDebug = tkTextDebug;
	/*
	 * Check that the indexPtr we are given really is at the start of a
	 * display line or of an entirely elided line. [Bug 80213d1b1c]
	 * The gymnastics with tkTextDebug is to prevent
	 * failure of a test suite test, that checks that lines are rendered
	 * exactly once. TkTextFindDisplayLineEnd is used here for checking
	 * indexPtr but it calls LayoutDLine/FreeDLine which makes the
	 * counting wrong. The debug mode shall therefore be switched off
	 * when calling TkTextFindDisplayLineEnd.
	 */

	TkTextIndex indexPtr2 = *indexPtr;
	tkTextDebug = false;
	TkTextFindDisplayLineEnd(textPtr, &indexPtr2, 0, NULL);
	tkTextDebug = oldtkTextDebug;
	if (TkTextIndexCmp(&indexPtr2,indexPtr) != 0) {
	    Tcl_Panic("CalculateDisplayLineHeight called with bad indexPtr");
	}
    }

    /*
     * Special case for artificial last line. May be better to move this
     * inside LayoutDLine.
     */

    if (indexPtr->byteIndex == 0
	    && TkBTreeNextLine(textPtr, indexPtr->linePtr) == NULL) {
	if (byteCountPtr != NULL) {
	    *byteCountPtr = 0;
	}
	if (mergedLinePtr != NULL) {
	    *mergedLinePtr = 0;
	}
	return 0;
    }

    /*
     * Layout, find the information we need and then free the display-line we
     * laid-out. We must use 'FreeDLines' because it will actually call the
     * relevant code to unmap any embedded windows which were mapped in the
     * LayoutDLine call!
     */

    dlPtr = LayoutDLine(textPtr, indexPtr);
    pixelHeight = dlPtr->height;
    if (byteCountPtr != NULL) {
	*byteCountPtr = dlPtr->byteCount;
    }
    if (mergedLinePtr != NULL) {
	*mergedLinePtr = dlPtr->logicalLinesMerged;
    }
    FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE_TEMP);

    return pixelHeight;
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextIndexYPixels --
 *
 *	This function is invoked to calculate the number of vertical pixels
 *	between the first index of the text widget and the given index. The
 *	range from first logical line to given logical line is determined
 *	using the cached values, and the range inside the given logical line
 *	is calculated on the fly.
 *
 * Results:
 *	The pixel distance between first pixel in the widget and the
 *	top of the index's current display line (could be zero).
 *
 * Side effects:
 *	Just those of 'CalculateDisplayLineHeight'.
 *
 *----------------------------------------------------------------------
 */

int
TkTextIndexYPixels(
    TkText *textPtr,		/* Widget record for text widget. */
    const TkTextIndex *indexPtr)/* The index of which we want the pixel
				 * distance from top of logical line to top of
				 * index. */
{
    int pixelHeight;
    TkTextIndex index;
    int alreadyStartOfLine = 1;

    /*
     * Find the index denoting the closest position being at the same time
     * the start of a logical line above indexPtr and the start of a display
     * line.
     */

    index = *indexPtr;
    while (true) {
	TkTextFindDisplayLineEnd(textPtr, &index, 0, NULL);
	if (index.byteIndex == 0) {
	    break;
	}
	TkTextIndexBackBytes(textPtr, &index, 1, &index);
	alreadyStartOfLine = 0;
    }

    pixelHeight = TkBTreePixelsTo(textPtr, index.linePtr);

    /*
     * Shortcut to avoid layout of a superfluous display line. We know there
     * is nothing more to add up to the height if the index we were given was
     * already on the first display line of a logical line.
     */

    if (alreadyStartOfLine) {
	return pixelHeight;
    }

    /*
     * Iterate through display lines, starting at the logical line belonging
     * to index, adding up the pixel height of each such display line as we
     * go along, until we go past 'indexPtr'.
     */

    while (true) {
	int bytes, height, compare;

	/*
	 * Currently this call doesn't have many side-effects. However, if in
	 * the future we change the code so there are side-effects (such as
	 * adjusting linePtr->pixelHeight), then the code might not quite work
	 * as intended, specifically the 'linePtr->pixelHeight == pixelHeight'
	 * test below this while loop.
	 */

	height = CalculateDisplayLineHeight(textPtr, &index, &bytes, NULL);

	TkTextIndexForwBytes(textPtr, &index, bytes, &index);

	compare = TkTextIndexCmp(&index,indexPtr);
	if (compare > 0) {
	    return pixelHeight;
	}

	if (height > 0) {
	    pixelHeight += height;
	}

	if (compare == 0) {
	    return pixelHeight;
	}
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextUpdateOneLine --
 *
 *	This function is invoked to recalculate the height of a particular
 *	logical line, whether that line is displayed or not.
 *
 *	It must NEVER be called for the artificial last TkTextLine which is
 *	used internally for administrative purposes only. That line must
 *	retain its initial height of 0 otherwise the pixel height calculation
 *	maintained by the B-tree will be wrong.
 *
 * Results:
 *	The number of display lines in the logical line. This could be zero if
 *	the line is totally elided.
 *
 * Side effects:
 *	Line heights may be recalculated, and a timer to update the scrollbar
 *	may be installed. Also see the called function
 *	CalculateDisplayLineHeight for its side effects.
 *
 *----------------------------------------------------------------------
 */

int
TkTextUpdateOneLine(
    TkText *textPtr,		/* Widget record for text widget. */
    TkTextLine *linePtr,	/* The line of which to calculate the
				 * height. */
    int pixelHeight,		/* If indexPtr is non-NULL, then this is the
				 * number of pixels in the logical line
				 * linePtr, up to the index which has been
				 * given. */
    TkTextIndex *indexPtr,	/* Either NULL or an index at the start of a
				 * display line belonging to linePtr, at which
				 * we wish to start (e.g. up to which we have
				 * already calculated). On return this will be
				 * set to the first index on the next line. */
    int partialCalc)		/* Set to 1 if we are allowed to do partial
				 * height calculations of long-lines. In this
				 * case we'll only return what we know so
				 * far. */
{
    TkTextIndex index;
    int displayLines;
    int mergedLines;
    Tcl_Size maxBytes;

    if (indexPtr == NULL) {
	index.tree = textPtr->sharedTextPtr->tree;
	index.linePtr = linePtr;
	index.byteIndex = 0;
	index.textPtr = NULL;
	indexPtr = &index;
	pixelHeight = 0;
    }

    /*
     * CalculateDisplayLineHeight _must_ be called (below) with an index at
     * the beginning of a display line. Force this to happen. This is needed
     * when TkTextUpdateOneLine is called with a line that is merged with its
     * previous line: the number of merged logical lines in a display line is
     * calculated correctly only when CalculateDisplayLineHeight receives
     * an index at the beginning of a display line. In turn this causes the
     * merged lines to receive their correct zero pixel height in
     * TkBTreeAdjustPixelHeight.
     *
     * An entirely elided line is an exception: it is laid out as its own
     * zero-height display line even if it is merged with the previous line,
     * and finding the display line start would be very expensive if there
     * are many of them in a row. [Bug 4c595d4d78]
     */

    if (!IsEntirelyElidedLine(textPtr, indexPtr, &maxBytes)) {
	TkTextFindDisplayLineEnd(textPtr, indexPtr, 0, NULL);
	linePtr = indexPtr->linePtr;
    }

    /*
     * Iterate through all display-lines corresponding to the single logical
     * line 'linePtr' (and lines merged into this line due to eol elision),
     * adding up the pixel height of each such display line as we go along.
     * The final total is, therefore, the total height of all display lines
     * made up by the logical line 'linePtr' and subsequent logical lines
     * merged into this line.
     */

    displayLines = 0;
    mergedLines = 0;

    while (true) {
	int bytes, height, logicalLines;

	/*
	 * Currently this call doesn't have many side-effects. However, if in
	 * the future we change the code so there are side-effects (such as
	 * adjusting linePtr->pixelHeight), then the code might not quite work
	 * as intended, specifically the 'linePtr->pixelHeight == pixelHeight'
	 * test below this while loop.
	 */

	height = CalculateDisplayLineHeight(textPtr, indexPtr, &bytes,
		&logicalLines);

	if (height > 0) {
	    pixelHeight += height;
	    displayLines++;
	}

	mergedLines += logicalLines;

	if (TkTextIndexForwBytes(textPtr, indexPtr, bytes, indexPtr)) {
	    break;
	}

	if (mergedLines == 0) {
	    if (indexPtr->linePtr != linePtr) {
		/*
		 * If we reached the end of the logical line, then either way
		 * we don't have a partial calculation.
		 */

		partialCalc = 0;
		break;
	    }
	} else {
	    if (IsStartOfNotMergedLine(textPtr, indexPtr)) {
		/*
		 * We've ended a logical line.
		 */

		partialCalc = 0;
		break;
	    }

	    /*
	     * We must still be on the same wrapped line, on a new logical
	     * line merged with the logical line 'linePtr'.
	     */
	}
	if (partialCalc && displayLines > 50 && mergedLines == 0) {
	    /*
	     * Only calculate 50 display lines at a time, to avoid huge
	     * delays. In any case it is very rare that a single line wraps 50
	     * times!
	     *
	     * If we have any merged lines, we must complete the full logical
	     * line layout here and now, because the partial-calculation code
	     * isn't designed to handle merged logical lines. Hence the
	     * 'mergedLines == 0' check.
	     */

	    break;
	}
    }

    if (!partialCalc) {
	bool changed = false;

	/*
	 * Cancel any partial line height calculation state.
	 */

	textPtr->dInfoPtr->metricEpoch = -1;

	/*
	 * Mark the logical line as being up to date (caution: it isn't yet up
	 * to date, that will happen in TkBTreeAdjustPixelHeight just below).
	 */

	TkBTreeLinePixelEpoch(textPtr, linePtr)
		= textPtr->dInfoPtr->lineMetricUpdateEpoch;
	if (TkBTreeLinePixelCount(textPtr, linePtr) != pixelHeight) {
	    changed = true;
	}

	if (mergedLines > 0) {
	    int i = mergedLines;
	    TkTextLine *mergedLinePtr;

	    /*
	     * Loop over all merged logical lines, marking them up to date
	     * (again, the pixel count setting will actually happen in
	     * TkBTreeAdjustPixelHeight).
	     */

	    mergedLinePtr = linePtr;
	    while (i-- > 0) {
		mergedLinePtr = TkBTreeNextLine(textPtr, mergedLinePtr);
		TkBTreeLinePixelEpoch(textPtr, mergedLinePtr)
			= textPtr->dInfoPtr->lineMetricUpdateEpoch;
		if (TkBTreeLinePixelCount(textPtr, mergedLinePtr) != 0) {
		    changed = true;
		}
	    }
	}

	if (!changed) {
	    /*
	     * If there's nothing to change, then we can already return.
	     */

	    return displayLines;
	}
    }

    /*
     * We set the line's height, but the return value is now the height of the
     * entire widget, which may be used just below for reporting/debugging
     * purposes.
     */

    pixelHeight = TkBTreeAdjustPixelHeight(textPtr, linePtr, pixelHeight,
	    mergedLines);

    if (tkTextDebug) {
	char buffer[2 * TCL_INTEGER_SPACE + 1];

	if (TkBTreeNextLine(textPtr, linePtr) == NULL) {
	    Tcl_Panic("Mustn't ever update line height of last artificial line");
	}

	snprintf(buffer, sizeof(buffer), "%" TCL_Z_MODIFIER "d %d", TkBTreeLinesTo(textPtr,linePtr), pixelHeight);
	LOG("tk_textNumPixels", buffer);
    }
    if (textPtr->dInfoPtr->scrollbarTimer == NULL) {
	textPtr->refCount++;
	textPtr->dInfoPtr->scrollbarTimer = Tcl_CreateTimerHandler(200,
		AsyncUpdateYScrollbar, textPtr);
    }
    return displayLines;
}

/*
 *----------------------------------------------------------------------
 *
 * DisplayText --
 *
 *	This function is invoked as a when-idle handler to update the display.
 *	It only redisplays the parts of the text widget that are out of date.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Information is redrawn on the screen.
 *
 *----------------------------------------------------------------------
 */

static void
DisplayText(
    void *clientData)	/* Information about widget. */
{
    TkText *textPtr = (TkText *)clientData;
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *dlPtr;
    DLine *prevPtr;
    Pixmap pixmap;
    int maxHeight, borders;
    int bottomY = 0;		/* Initialization needed only to stop compiler
				 * warnings. */
    Tcl_Interp *interp;
    int padX, padY;
    int borderWidth, highlightWidth;


    if ((textPtr->tkwin == NULL) || (textPtr->flags & DESTROYED)) {
	/*
	 * The widget has been deleted.	 Don't do anything.
	 */

	return;
    }

    interp = textPtr->interp;
    Tcl_Preserve(interp);

    if (tkTextDebug) {
	CLEAR("tk_textRelayout");
    }

    if (!Tk_IsMapped(textPtr->tkwin) || (dInfoPtr->maxX <= dInfoPtr->x)
	    || (dInfoPtr->maxY <= dInfoPtr->y)) {
	UpdateDisplayInfo(textPtr);
	dInfoPtr->flags &= ~REDRAW_PENDING;
	RestartLineMetricsUpdate(textPtr);
	goto doScrollbars;
    }
#if 0
    numRedisplays++;
#endif
    if (tkTextDebug) {
	CLEAR("tk_textRedraw");
    }

    /*
     * Choose a new current item if that is needed (this could cause event
     * handlers to be invoked, hence the refcount management and the loop,
     * since the handlers could conceivably necessitate yet another current
     * item calculation). The tkwin check is because the whole window could go
     * away in the Tcl_Release call.
     */

    while (dInfoPtr->flags & REPICK_NEEDED) {
	textPtr->refCount++;
	dInfoPtr->flags &= ~REPICK_NEEDED;
	TkTextPickCurrent(textPtr, &textPtr->pickEvent);
	if (textPtr->refCount-- <= 1) {
	    Tcl_Free(textPtr);
	    goto end;
	}
	if ((textPtr->tkwin == NULL) || (textPtr->flags & DESTROYED)) {
	    goto end;
	}
    }

    /*
     * First recompute what's supposed to be displayed.
     */

    UpdateDisplayInfo(textPtr);
    dInfoPtr->dLinesInvalidated = 0;

    /*
     * See if it's possible to bring some parts of the screen up-to-date by
     * scrolling (copying from other parts of the screen). We have to be
     * particularly careful with the top and bottom lines of the display,
     * since these may only be partially visible and therefore not helpful for
     * some scrolling purposes.
     */

    for (dlPtr = dInfoPtr->dLinePtr; dlPtr != NULL; dlPtr = dlPtr->nextPtr) {
	DLine *dlPtr2;
	int offset, height, y, oldY;
	Region damageRgn;

	/*
	 * These tests are, in order:
	 *
	 * 1. If the line is already marked as invalid
	 * 2. If the line hasn't moved
	 * 3. If the line overlaps the bottom of the window and we are
	 *    scrolling up.
	 * 4. If the line overlaps the top of the window and we are scrolling
	 *    down.
	 *
	 * If any of these tests are true, then we can't scroll this line's
	 * part of the display.
	 *
	 * Note that even if tests 3 or 4 aren't true, we may be able to
	 * scroll the line, but we still need to be sure to call embedded
	 * window display procs on top and bottom lines if they have any
	 * portion non-visible (see below).
	 */

	if ((dlPtr->flags & OLD_Y_INVALID)
		|| (dlPtr->y == dlPtr->oldY)
		|| (((dlPtr->oldY + dlPtr->height) > dInfoPtr->maxY)
		    && (dlPtr->y < dlPtr->oldY))
		|| ((dlPtr->oldY < dInfoPtr->y) && (dlPtr->y > dlPtr->oldY))) {
	    continue;
	}

	/*
	 * This line is already drawn somewhere in the window so it only needs
	 * to be copied to its new location. See if there's a group of lines
	 * that can all be copied together.
	 */

	offset = dlPtr->y - dlPtr->oldY;
	height = dlPtr->height;
	y = dlPtr->y;
	for (dlPtr2 = dlPtr->nextPtr; dlPtr2 != NULL;
		dlPtr2 = dlPtr2->nextPtr) {
	    if ((dlPtr2->flags & OLD_Y_INVALID)
		    || ((dlPtr2->oldY + offset) != dlPtr2->y)
		    || ((dlPtr2->oldY + dlPtr2->height) > dInfoPtr->maxY)) {
		break;
	    }
	    height += dlPtr2->height;
	}

	/*
	 * Reduce the height of the area being copied if necessary to avoid
	 * overwriting the border area.
	 */

	if ((y + height) > dInfoPtr->maxY) {
	    height = dInfoPtr->maxY - y;
	}
	oldY = dlPtr->oldY;
	if (y < dInfoPtr->y) {
	    /*
	     * Adjust if the area being copied is going to overwrite the top
	     * border of the window (so the top line is only half onscreen).
	     */

	    int y_off = dInfoPtr->y - dlPtr->y;
	    height -= y_off;
	    oldY += y_off;
	    y = dInfoPtr->y;
	}

	/*
	 * Update the lines we are going to scroll to show that they have been
	 * copied.
	 */

	while (true) {
	    /*
	     * The DLine already has OLD_Y_INVALID cleared.
	     */

	    dlPtr->oldY = dlPtr->y;
	    if (dlPtr->nextPtr == dlPtr2) {
		break;
	    }
	    dlPtr = dlPtr->nextPtr;
	}
	/*
	 * Scan through the lines following the copied ones to see if we are
	 * going to overwrite them with the copy operation. If so, mark them
	 * for redisplay.
	 */

	for ( ; dlPtr2 != NULL; dlPtr2 = dlPtr2->nextPtr) {
	    if ((!(dlPtr2->flags & OLD_Y_INVALID))
		    && ((dlPtr2->oldY + dlPtr2->height) > y)
		    && (dlPtr2->oldY < (y + height))) {
		dlPtr2->flags |= OLD_Y_INVALID;
	    }
	}

	/*
	 * Now scroll the lines. This may generate damage which we handle by
	 * calling TextInvalidateRegion to mark the display blocks as stale.
	 */

	damageRgn = XCreateRegion();
	if (TkScrollWindow(textPtr->tkwin, dInfoPtr->scrollGC, dInfoPtr->x,
		oldY, dInfoPtr->maxX-dInfoPtr->x, height, 0, y-oldY,
		damageRgn)) {
#if !defined(MAC_OSX_TK) && !defined(TK_USE_WAYLAND)
	    /* No point in doing this on macOS or Wayland.
	     * The DLines get redrawn anyway. */
	    TextInvalidateRegion(textPtr, damageRgn);
#endif
	}
#if 0
	numCopies++;
#endif
	XDestroyRegion(damageRgn);
    }

    /*
     * Clear the REDRAW_PENDING flag here. This is actually pretty tricky. We
     * want to wait until *after* doing the scrolling, since that could
     * generate more areas to redraw and don't want to reschedule a redisplay
     * for them. On the other hand, we can't wait until after all the
     * redisplaying, because the act of redisplaying could actually generate
     * more redisplays (e.g. in the case of a nested window with event
     * bindings triggered by redisplay).
     */

    dInfoPtr->flags &= ~REDRAW_PENDING;
    RestartLineMetricsUpdate(textPtr);

    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->padXObj, &padX);
    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->padYObj, &padY);

    /*
     * Redraw the borders if that's needed.
     */

    if (dInfoPtr->flags & REDRAW_BORDERS) {
	if (tkTextDebug) {
	    LOG("tk_textRedraw", "borders");
	}

	if (textPtr->tkwin == NULL) {
	    /*
	     * The widget has been deleted. Don't do anything.
	     */

	    goto end;
	}

	Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->borderWidthObj, &borderWidth);
	Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->highlightWidthObj, &highlightWidth);
	Tk_Draw3DRectangle(textPtr->tkwin, Tk_WindowId(textPtr->tkwin),
		textPtr->border, highlightWidth,
		highlightWidth,
		Tk_Width(textPtr->tkwin) - 2 * highlightWidth,
		Tk_Height(textPtr->tkwin) - 2 * highlightWidth,
		borderWidth, textPtr->relief);
	if (highlightWidth > 0) {
	    GC fgGC, bgGC;

	    bgGC = Tk_GCForColor(textPtr->highlightBgColorPtr,
		    Tk_WindowId(textPtr->tkwin));
	    if (textPtr->flags & GOT_FOCUS) {
		fgGC = Tk_GCForColor(textPtr->highlightColorPtr,
			Tk_WindowId(textPtr->tkwin));
		Tk_DrawHighlightBorder(textPtr->tkwin, fgGC, bgGC,
			highlightWidth, Tk_WindowId(textPtr->tkwin));
	    } else {
		Tk_DrawHighlightBorder(textPtr->tkwin, bgGC, bgGC,
			highlightWidth, Tk_WindowId(textPtr->tkwin));
	    }
	}
	borders = borderWidth + highlightWidth;
	if (padY > 0) {
	    Tk_Fill3DRectangle(textPtr->tkwin, Tk_WindowId(textPtr->tkwin),
		    textPtr->border, borders, borders,
		    Tk_Width(textPtr->tkwin) - 2 * borders, padY,
		    0, TK_RELIEF_FLAT);
	    Tk_Fill3DRectangle(textPtr->tkwin, Tk_WindowId(textPtr->tkwin),
		    textPtr->border, borders,
		    Tk_Height(textPtr->tkwin) - borders - padY,
		    Tk_Width(textPtr->tkwin) - 2 * borders,
		    padY, 0, TK_RELIEF_FLAT);
	}
	if (padX > 0) {
	    Tk_Fill3DRectangle(textPtr->tkwin, Tk_WindowId(textPtr->tkwin),
		    textPtr->border, borders, borders + padY,
		    padX,
		    Tk_Height(textPtr->tkwin) - 2 * borders -2 * padY,
		    0, TK_RELIEF_FLAT);
	    Tk_Fill3DRectangle(textPtr->tkwin, Tk_WindowId(textPtr->tkwin),
		    textPtr->border,
		    Tk_Width(textPtr->tkwin) - borders - padX,
		    borders + padY, padX,
		    Tk_Height(textPtr->tkwin) - 2 * borders -2 * padY,
		    0, TK_RELIEF_FLAT);
	}
	dInfoPtr->flags &= ~REDRAW_BORDERS;
    }

    /*
     * Now we have to redraw the lines that couldn't be updated by scrolling.
     * First, compute the height of the largest line and allocate an off-
     * screen pixmap to use for double-buffered displays.
     */

    maxHeight = -1;
    for (dlPtr = dInfoPtr->dLinePtr; dlPtr != NULL;
	    dlPtr = dlPtr->nextPtr) {
	if ((dlPtr->height > maxHeight) &&
		((dlPtr->flags&OLD_Y_INVALID) || (dlPtr->oldY != dlPtr->y))) {
	    maxHeight = dlPtr->height;
	}
	bottomY = dlPtr->y + dlPtr->height;
    }

    /*
     * There used to be a line here which restricted 'maxHeight' to be no
     * larger than 'dInfoPtr->maxY', but this is incorrect for the case where
     * individual lines may be taller than the widget _and_ we have smooth
     * scrolling. What we can do is restrict maxHeight to be no larger than
     * 'dInfoPtr->maxY + dInfoPtr->topPixelOffset'.
     */

    if (maxHeight > (dInfoPtr->maxY + dInfoPtr->topPixelOffset)) {
	maxHeight = (dInfoPtr->maxY + dInfoPtr->topPixelOffset);
    }

    if (maxHeight > 0) {
#ifndef TK_NO_DOUBLE_BUFFERING
	pixmap = Tk_GetPixmap(Tk_Display(textPtr->tkwin),
		Tk_WindowId(textPtr->tkwin), Tk_Width(textPtr->tkwin),
		maxHeight, Tk_Depth(textPtr->tkwin));
#else
	pixmap = Tk_WindowId(textPtr->tkwin);
#endif /* TK_NO_DOUBLE_BUFFERING */
	for (prevPtr = NULL, dlPtr = textPtr->dInfoPtr->dLinePtr;
		(dlPtr != NULL) && (dlPtr->y < dInfoPtr->maxY);
		prevPtr = dlPtr, dlPtr = dlPtr->nextPtr) {
	    if (dlPtr->chunkPtr == NULL) {
		continue;
	    }
	    if ((dlPtr->flags & OLD_Y_INVALID) || dlPtr->oldY != dlPtr->y) {
		if (tkTextDebug) {
		    char string[TK_POS_CHARS];

		    TkTextPrintIndex(textPtr, &dlPtr->index, string);
		    LOG("tk_textRedraw", string);
		}
		DisplayDLine(textPtr, dlPtr, prevPtr, pixmap);
		if ((textPtr->tkwin == NULL) || (textPtr->flags & DESTROYED)) {
		    /*
		     * DisplayDLine called a displayProc which invoked a binding
		     * that caused the widget to be deleted. Don't do anything.
		     */
		    goto end;
		}
		if (dInfoPtr->dLinesInvalidated) {
#ifndef TK_NO_DOUBLE_BUFFERING
		    Tk_FreePixmap(Tk_Display(textPtr->tkwin), pixmap);
#endif /* TK_NO_DOUBLE_BUFFERING */
		    goto end;
		}
		dlPtr->oldY = dlPtr->y;
		dlPtr->flags &= ~(NEW_LAYOUT | OLD_Y_INVALID);
#ifdef MAC_OSX_TK
	    } else if (dlPtr->chunkPtr != NULL) {
		/*
		 * On macOS we need to redisplay all embedded windows which
		 * were moved by the call to TkScrollWindow above.  This is
		 * not necessary on Unix or Windows because XScrollWindow will
		 * have included the bounding rectangles of all of these
		 * windows in the damage region.  The macosx implementation of
		 * TkScrollWindow is not able to do this because no
		 * information about embedded windows is avaliable to it. So
		 * it simply generates a damage region which is the scroll
		 * source rectangle minus the scroll destination rectangle.
		 * (On Unix this is handled by GraphicsExpose events generated
		 * by XCopyArea and on Windows by ScrollWindowEx.  On macOS
		 * the embedded windows are not managed by the window manager,
		 * so there is no analogous technique available.)
		 *
		 * On the other hand, this loop is already iterating through
		 * all embedded windows which could possibly have been moved
		 * by the scrolling.  So it is as efficient to redisplay them
		 * here as it would have been if they had been redisplayed by
		 * the call to TextInvalidateRegion above.
		 */
#elif defined(TK_USE_WAYLAND)
	    } else if (dlPtr->chunkPtr != NULL) {
		/*
		 * Wayland also needs to redisplay all embedded windows that
		 * were moved by TkScrollWindow.  The Wayland backend only
		 * reports src−dst damage and has no knowledge about embedded
		 * windows, so we must force a full redraw of the DLines that
		 * contain them.
		 */
#else
	    } else if (dlPtr->chunkPtr != NULL && ((dlPtr->y < 0)
		    || (dlPtr->y + dlPtr->height > dInfoPtr->maxY))) {
		/*
		 * On platforms other than macOS and Wayland ...
		 *
		 * It's the first or last DLine which are also overlapping the
		 * top or bottom of the window, but we decided above it wasn't
		 * necessary to display them (we were able to update them by
		 * scrolling). This is fine, except that if the lines contain
		 * any embedded windows, we must still call the display proc
		 * on them because they might need to be unmapped or they
		 * might need to be moved to reflect their new position.
		 * Otherwise, everything else moves, but the embedded window
		 * doesn't!
		 *
		 * So, we loop through all the chunks, calling the display
		 * proc of embedded windows only.
		 */
#endif
		TkTextDispChunk *chunkPtr;

		for (chunkPtr = dlPtr->chunkPtr; (chunkPtr != NULL);
			chunkPtr = chunkPtr->nextPtr) {
		    int x;
		    if (chunkPtr->displayProc != TkTextEmbWinDisplayProc) {
			continue;
		    }
		    x = chunkPtr->x + dInfoPtr->x - dInfoPtr->curXPixelOffset;
		    if ((x + chunkPtr->width <= 0) || (x >= dInfoPtr->maxX)) {
			/*
			 * Note: we have to call the displayProc even for
			 * chunks that are off-screen. This is needed, for
			 * example, so that embedded windows can be unmapped
			 * in this case. Display the chunk at a coordinate
			 * that can be clearly identified by the displayProc
			 * as being off-screen to the left (the displayProc
			 * may not be able to tell if something is off to the
			 * right).
			 */

			x = -chunkPtr->width;
		    }
		    if (tkTextDebug) {
			char string[TK_POS_CHARS];

			TkTextPrintIndex(textPtr, &dlPtr->index, string);
			LOG("tk_textEmbWinDisplay", string);
		    }
#if defined(MAC_OSX_TK) || defined(TK_USE_WAYLAND)
		    /*
		     * Redisplay the entire DLine so that the background is
		     * clean and the embedded window is properly repositioned.
		     */
		    DisplayDLine(textPtr, dlPtr, NULL, pixmap);
		    break;	/* one call enough for the whole line */
#else
		    TkTextEmbWinDisplayProc(textPtr, chunkPtr, x,
			    0,
			    dlPtr->height-dlPtr->spaceAbove-dlPtr->spaceBelow,
			    dlPtr->baseline - dlPtr->spaceAbove,
			    NULL,
			    None,
			    dlPtr->y + dlPtr->spaceAbove);
#endif
		}
	    }
	}
#ifndef TK_NO_DOUBLE_BUFFERING
	Tk_FreePixmap(Tk_Display(textPtr->tkwin), pixmap);
#endif /* TK_NO_DOUBLE_BUFFERING */
    }

    /*
     * See if we need to refresh the part of the window below the last line of
     * text (if there is any such area). Refresh the padding area on the left
     * too, since the insertion cursor might have been displayed there
     * previously).
     */

    if (dInfoPtr->topOfEof > dInfoPtr->maxY) {
	dInfoPtr->topOfEof = dInfoPtr->maxY;
    }
    if (bottomY < dInfoPtr->topOfEof) {
	if (tkTextDebug) {
	    LOG("tk_textRedraw", "eof");
	}

	if ((textPtr->tkwin == NULL) || (textPtr->flags & DESTROYED)) {
	    /*
	     * The widget has been deleted. Don't do anything.
	     */

	    goto end;
	}

	Tk_Fill3DRectangle(textPtr->tkwin, Tk_WindowId(textPtr->tkwin),
		textPtr->border, dInfoPtr->x - padX, bottomY,
		dInfoPtr->maxX - (dInfoPtr->x - padX),
		dInfoPtr->topOfEof-bottomY, 0, TK_RELIEF_FLAT);
    }
    dInfoPtr->topOfEof = bottomY;

    /*
     * Update the vertical scrollbar, if there is one. Note: it's important to
     * clear REDRAW_PENDING here, just in case the scroll function does
     * something that requires redisplay.
     */

  doScrollbars:
    if ((textPtr->flags & UPDATE_SCROLLBARS)
	    && Tk_IsMapped(textPtr->tkwin)) {
	textPtr->flags &= ~UPDATE_SCROLLBARS;
	if (textPtr->yScrollCmdObj != NULL) {
	    GetYView(textPtr->interp, textPtr, 1);
	}

	if ((textPtr->tkwin == NULL) || (textPtr->flags & DESTROYED)) {
	    /*
	     * The widget has been deleted. Don't do anything.
	     */

	    goto end;
	}

	/*
	 * Update the horizontal scrollbar, if any.
	 */

	if (textPtr->xScrollCmdObj != NULL) {
	    GetXView(textPtr->interp, textPtr, 1);
	}
    }

  end:
    Tcl_Release(interp);
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextEventuallyRepick --
 *
 *	This function is invoked whenever something happens that could change
 *	the current character or the tags associated with it.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	A repick is scheduled as an idle handler.
 *
 *----------------------------------------------------------------------
 */

void
TkTextEventuallyRepick(
    TkText *textPtr)		/* Widget record for text widget. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;

    dInfoPtr->flags |= REPICK_NEEDED;
    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	dInfoPtr->flags |= REDRAW_PENDING;
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextRedrawRegion --
 *
 *	This function is invoked to schedule a redisplay for a given region of
 *	a text widget. The redisplay itself may not occur immediately: it's
 *	scheduled as a when-idle handler.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Information will eventually be redrawn on the screen.
 *
 *----------------------------------------------------------------------
 */

void
TkTextRedrawRegion(
    TkText *textPtr,		/* Widget record for text widget. */
    int x, int y,		/* Coordinates of upper-left corner of area to
				 * be redrawn, in pixels relative to textPtr's
				 * window. */
    int width, int height)	/* Width and height of area to be redrawn. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    Region damageRgn = XCreateRegion();
    XRectangle rect;

    rect.x = (short)x;
    rect.y = (short)y;
    rect.width = (unsigned short)width;
    rect.height = (unsigned short)height;
    XUnionRectWithRegion(&rect, damageRgn, damageRgn);

    TextInvalidateRegion(textPtr, damageRgn);

    XDestroyRegion(damageRgn);

    /*
     * Schedule the redisplay operation if there isn't one already scheduled.
     */

    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	dInfoPtr->flags |= REDRAW_PENDING;
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TextInvalidateRegion --
 *
 *	Mark a region of text as invalid.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Updates the display information for the text widget.
 *
 *----------------------------------------------------------------------
 */

static void
TextInvalidateRegion(
    TkText *textPtr,		/* Widget record for text widget. */
    Region region)		/* Region of area to redraw. */
{
    DLine *dlPtr;
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    int maxY, inset;
    XRectangle rect;
    int padX, padY;
    int borderWidth, highlightWidth;

    /*
     * Find all lines that overlap the given region and mark them for
     * redisplay.
     */

    XClipBox(region, &rect);
    maxY = rect.y + rect.height;
    for (dlPtr = dInfoPtr->dLinePtr; dlPtr != NULL;
	    dlPtr = dlPtr->nextPtr) {
	if ((!(dlPtr->flags & OLD_Y_INVALID))
		&& (XRectInRegion(region, rect.x, dlPtr->y,
		rect.width, (unsigned int) dlPtr->height) != RectangleOut)) {
	    dlPtr->flags |= OLD_Y_INVALID;
	}
    }
    if (dInfoPtr->topOfEof < maxY) {
	dInfoPtr->topOfEof = maxY;
    }

    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->padXObj, &padX);
    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->padYObj, &padY);
    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->borderWidthObj, &borderWidth);
    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->highlightWidthObj, &highlightWidth);
    inset = borderWidth + highlightWidth;
    if ((rect.x < (inset + padX))
	    || (rect.y < (inset + padY))
	    || ((int) (rect.x + rect.width) > (Tk_Width(textPtr->tkwin)
		    - inset - padX))
	    || (maxY > (Tk_Height(textPtr->tkwin) - inset - padY))) {
	dInfoPtr->flags |= REDRAW_BORDERS;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextChanged, TextChanged --
 *
 *	This function is invoked when info in a text widget is about to be
 *	modified in a way that changes how it is displayed (e.g. characters
 *	were inserted or deleted, or tag information was changed). This
 *	function must be called *before* a change is made, so that indexes in
 *	the display information are still valid.
 *
 *	Note: if the range of indices may change geometry as well as simply
 *	requiring redisplay, then the caller should also call
 *	TkTextInvalidateLineMetrics.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The range of character between index1Ptr (inclusive) and index2Ptr
 *	(exclusive) will be redisplayed at some point in the future (the
 *	actual redisplay is scheduled as a when-idle handler).
 *
 *----------------------------------------------------------------------
 */

void
TkTextChanged(
    TkSharedText *sharedTextPtr,/* Shared widget section, or NULL. */
    TkText *textPtr,		/* Widget record for text widget, or NULL. */
    const TkTextIndex*index1Ptr,/* Index of first character to redisplay. */
    const TkTextIndex*index2Ptr)/* Index of character just after last one to
				 * redisplay. */
{
    if (sharedTextPtr == NULL) {
	TextChanged(textPtr, index1Ptr, index2Ptr);
    } else {
	textPtr = sharedTextPtr->peers;
	while (textPtr != NULL) {
	    TextChanged(textPtr, index1Ptr, index2Ptr);
	    textPtr = textPtr->next;
	}
    }
}

static void
TextChanged(
    TkText *textPtr,		/* Widget record for text widget, or NULL. */
    const TkTextIndex*index1Ptr,/* Index of first character to redisplay. */
    const TkTextIndex*index2Ptr)/* Index of character just after last one to
				 * redisplay. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *firstPtr, *lastPtr;
    TkTextIndex rounded;
    TkTextLine *linePtr;
    int notBegin;

    /*
     * Schedule both a redisplay and a recomputation of display information.
     * It's done here rather than the end of the function for two reasons:
     *
     * 1. If there are no display lines to update we'll want to return
     *	  immediately, well before the end of the function.
     * 2. It's important to arrange for the redisplay BEFORE calling
     *	  FreeDLines. The reason for this is subtle and has to do with
     *	  embedded windows. The chunk delete function for an embedded window
     *	  will schedule an idle handler to unmap the window. However, we want
     *	  the idle handler for redisplay to be called first, so that it can
     *	  put the embedded window back on the screen again (if appropriate).
     *	  This will prevent the window from ever being unmapped, and thereby
     *	  avoid flashing.
     */

    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
    dInfoPtr->flags |= REDRAW_PENDING|DINFO_OUT_OF_DATE|REPICK_NEEDED;

    /*
     * Find the DLines corresponding to index1Ptr and index2Ptr. There is one
     * tricky thing here, which is that we have to relayout in units of whole
     * text lines: This is necessary because the indices stored in the display
     * lines will no longer be valid. It's also needed because any edit could
     * change the way lines wrap.
     * To relayout in units of whole text (logical) lines, round index1Ptr
     * back to the beginning of its text line (or, if this line start is
     * elided, to the beginning of the text line that starts the display line
     * it is included in), and include all the display lines after index2Ptr,
     * up to the end of its text line (or, if this line end is elided, up to
     * the end of the first non elided text line after this line end).
     */

    rounded = *index1Ptr;
    rounded.byteIndex = 0;
    notBegin = 0;
    while (!IsStartOfNotMergedLine(textPtr, &rounded) && notBegin) {
	notBegin = !TkTextIndexBackBytes(textPtr, &rounded, 1, &rounded);
	rounded.byteIndex = 0;
    }

    /*
     * 'rounded' now points to the start of a display line as well as the
     * real (non elided) start of a logical line, and this index is the
     * closest before index1Ptr.
     */

    firstPtr = FindDLine(textPtr, dInfoPtr->dLinePtr, &rounded);

    if (firstPtr == NULL) {
	/*
	 * index1Ptr pertains to no display line, i.e this index is after
	 * the last display line. Since index2Ptr is after index1Ptr, there
	 * is no display line to free/redisplay and we can return early.
	 */

	return;
    }

    rounded = *index2Ptr;
    linePtr = index2Ptr->linePtr;
    do {
	linePtr = TkBTreeNextLine(textPtr, linePtr);
	if (linePtr == NULL) {
	    break;
	}
	rounded.linePtr = linePtr;
	rounded.byteIndex = 0;
    } while (!IsStartOfNotMergedLine(textPtr, &rounded));

    if (linePtr == NULL) {
	lastPtr = NULL;
    } else {
	/*
	 * 'rounded' now points to the start of a display line as well as the
	 * start of a logical line not merged with its previous line, and
	 * this index is the closest after index2Ptr.
	 */

	lastPtr = FindDLine(textPtr, dInfoPtr->dLinePtr, &rounded);

	/*
	 * At least one display line is supposed to change. This makes the
	 * redisplay OK in case the display line we expect to get here was
	 * unlinked by a previous call to TkTextChanged and the text widget
	 * did not update before reaching this point. This happens for
	 * instance when moving the cursor up one line.
	 * Note that lastPtr != NULL here, otherwise we would have returned
	 * earlier when we tested for firstPtr being NULL.
	 */

	if (lastPtr == firstPtr) {
	    lastPtr = lastPtr->nextPtr;
	}
    }

    /*
     * Delete all the DLines from firstPtr up to but not including lastPtr.
     */

    FreeDLines(textPtr, firstPtr, lastPtr, DLINE_UNLINK);
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextRedrawTag, TextRedrawTag --
 *
 *	This function is invoked to request a redraw of all characters in a
 *	given range that have a particular tag on or off. It's called, for
 *	example, when tag options change.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Information on the screen may be redrawn, and the layout of the screen
 *	may change.
 *
 *----------------------------------------------------------------------
 */

void
TkTextRedrawTag(
    TkSharedText *sharedTextPtr,/* Shared widget section, or NULL. */
    TkText *textPtr,		/* Widget record for text widget. */
    TkTextIndex *index1Ptr,	/* First character in range to consider for
				 * redisplay. NULL means start at beginning of
				 * text. */
    TkTextIndex *index2Ptr,	/* Character just after last one to consider
				 * for redisplay. NULL means process all the
				 * characters in the text. */
    TkTextTag *tagPtr,		/* Information about tag. */
    bool withTag)		/* true means redraw characters that have the
				 * tag, false means redraw those without. */
{
    if (sharedTextPtr == NULL) {
	TextRedrawTag(textPtr, index1Ptr, index2Ptr, tagPtr, withTag);
    } else {
	textPtr = sharedTextPtr->peers;
	while (textPtr != NULL) {
	    TextRedrawTag(textPtr, index1Ptr, index2Ptr, tagPtr, withTag);
	    textPtr = textPtr->next;
	}
    }
}

static void
TextRedrawTag(
    TkText *textPtr,		/* Widget record for text widget. */
    TkTextIndex *index1Ptr,	/* First character in range to consider for
				 * redisplay. NULL means start at beginning of
				 * text. */
    TkTextIndex *index2Ptr,	/* Character just after last one to consider
				 * for redisplay. NULL means process all the
				 * characters in the text. */
    TkTextTag *tagPtr,		/* Information about tag. */
    bool withTag)		/* true means redraw characters that have the
				 * tag, false means redraw those without. */
{
    DLine *dlPtr;
    DLine *endPtr;
    bool tagOn;
    TkTextSearch search;
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    TkTextIndex *curIndexPtr;
    TkTextIndex endOfText, *endIndexPtr;

    /*
     * Invalidate the pixel calculation of all lines in the given range. This
     * may be a bit over-aggressive, so we could consider more subtle
     * techniques here in the future. In particular, when we create a tag for
     * the first time with '.t tag configure foo -font "Arial 20"', say, even
     * though that obviously can't apply to anything at all (the tag didn't
     * exist a moment ago), we invalidate every single line in the widget.
     */

    if (tagPtr->affectsDisplayGeometry) {
	TkTextLine *startLine, *endLine;
	Tcl_Size lineCount;

	if (index2Ptr == NULL) {
	    endLine = NULL;
	    lineCount = TkBTreeNumLines(textPtr->sharedTextPtr->tree, textPtr);
	} else {
	    endLine = index2Ptr->linePtr;
	    lineCount = TkBTreeLinesTo(textPtr, endLine);
	}
	if (index1Ptr == NULL) {
	    startLine = NULL;
	} else {
	    startLine = index1Ptr->linePtr;
	    lineCount -= TkBTreeLinesTo(textPtr, startLine);
	}
	TkTextInvalidateLineMetrics(NULL, textPtr, startLine, lineCount,
		TK_TEXT_INVALIDATE_ONLY);
    }

    /*
     * Round up the starting position if it's before the first line visible on
     * the screen (we only care about what's on the screen).
     */

    dlPtr = dInfoPtr->dLinePtr;
    if (dlPtr == NULL) {
	return;
    }
    if ((index1Ptr == NULL) || (TkTextIndexCmp(&dlPtr->index, index1Ptr)>0)) {
	index1Ptr = &dlPtr->index;
    }

    /*
     * Set the stopping position if it wasn't specified.
     */

    if (index2Ptr == NULL) {
	Tcl_Size lastLine = TkBTreeNumLines(textPtr->sharedTextPtr->tree, textPtr);

	index2Ptr = TkTextMakeByteIndex(textPtr->sharedTextPtr->tree, textPtr,
		lastLine, 0, &endOfText);
    }

    /*
     * Initialize a search through all transitions on the tag, starting with
     * the first transition where the tag's current state is different from
     * what it will eventually be.
     */

    TkBTreeStartSearch(index1Ptr, index2Ptr, tagPtr, &search);

    /*
     * Make our own curIndex because at this point search.curIndex may not
     * equal index1Ptr->curIndex in the case the first tag toggle comes after
     * index1Ptr (See the use of FindTagStart in TkBTreeStartSearch).
     */

    curIndexPtr = index1Ptr;
    tagOn = TkBTreeCharTagged(index1Ptr, tagPtr);
    if (tagOn != withTag) {
	if (!TkBTreeNextTag(&search)) {
	    return;
	}
	curIndexPtr = &search.curIndex;
    }

    /*
     * Schedule a redisplay and layout recalculation if they aren't already
     * pending. This has to be done before calling FreeDLines, for the reason
     * given in TkTextChanged.
     */

    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
    dInfoPtr->flags |= REDRAW_PENDING|DINFO_OUT_OF_DATE|REPICK_NEEDED;

    /*
     * Each loop through the loop below is for one range of characters where
     * the tag's current state is different than its eventual state. At the
     * top of the loop, search contains information about the first character
     * in the range.
     */

    while (true) {
	/*
	 * Find the first DLine structure in the range. Note: if the desired
	 * character isn't the first in its text line, then look for the
	 * character just before it instead. This is needed to handle the case
	 * where the first character of a wrapped display line just got
	 * smaller, so that it now fits on the line before: need to relayout
	 * the line containing the previous character.
	 */

	if (IsStartOfNotMergedLine(textPtr, curIndexPtr)) {
	    dlPtr = FindDLine(textPtr, dlPtr, curIndexPtr);
	} else {
	    TkTextIndex tmp = *curIndexPtr;

	    TkTextIndexBackBytes(textPtr, &tmp, 1, &tmp);
	    dlPtr = FindDLine(textPtr, dlPtr, &tmp);
	}
	if (dlPtr == NULL) {
	    break;
	}

	/*
	 * Find the first DLine structure that's past the end of the range.
	 */

	if (!TkBTreeNextTag(&search)) {
	    endIndexPtr = index2Ptr;
	} else {
	    curIndexPtr = &search.curIndex;
	    endIndexPtr = curIndexPtr;
	}
	endPtr = FindDLine(textPtr, dlPtr, endIndexPtr);
	if ((endPtr != NULL)
		&& (TkTextIndexCmp(&endPtr->index,endIndexPtr) < 0)) {
	    endPtr = endPtr->nextPtr;
	}

	/*
	 * Delete all of the display lines in the range, so that they'll be
	 * re-layed out and redrawn.
	 */

	FreeDLines(textPtr, dlPtr, endPtr, DLINE_UNLINK);
	dlPtr = endPtr;

	/*
	 * Find the first text line in the next range.
	 */

	if (!TkBTreeNextTag(&search)) {
	    break;
	}
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextRelayoutWindow --
 *
 *	This function is called when something has happened that invalidates
 *	the whole layout of characters on the screen, such as a change in a
 *	configuration option for the overall text widget or a change in the
 *	window size. It causes all display information to be recomputed and
 *	the window to be redrawn.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	All the display information will be recomputed for the window and the
 *	window will be redrawn.
 *
 *----------------------------------------------------------------------
 */

void
TkTextRelayoutWindow(
    TkText *textPtr,		/* Widget record for text widget. */
    int mask)			/* OR'd collection of bits showing what has
				 * changed. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    GC newGC;
    XGCValues gcValues;
    Bool inSync = 1;
    int padX, padY;
    int borderWidth, highlightWidth;
    int width, height;

    /*
     * Schedule the window redisplay. See TkTextChanged for the reason why
     * this has to be done before any calls to FreeDLines.
     */

    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	Tcl_DoWhenIdle(DisplayText, textPtr);
	inSync = 0;
    }
    dInfoPtr->flags |= REDRAW_PENDING|REDRAW_BORDERS|DINFO_OUT_OF_DATE
	    |REPICK_NEEDED;

    /*
     * (Re-)create the graphics context for drawing the traversal highlight.
     */

    gcValues.graphics_exposures = False;
    newGC = Tk_GetGC(textPtr->tkwin, GCGraphicsExposures, &gcValues);
    if (dInfoPtr->copyGC != NULL) {
	Tk_FreeGC(textPtr->display, dInfoPtr->copyGC);
    }
    dInfoPtr->copyGC = newGC;

    /*
     * Throw away all the current layout information.
     */

    FreeDLines(textPtr, dInfoPtr->dLinePtr, NULL, DLINE_UNLINK);
    dInfoPtr->dLinePtr = NULL;

    /*
     * Recompute some overall things for the layout. Even if the window gets
     * very small, pretend that there's at least one pixel of drawing space in
     * it.
     */

    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->padXObj, &padX);
    Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->padYObj, &padY);
	Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->borderWidthObj, &borderWidth);
	Tk_GetPixelsFromObj(NULL, textPtr->tkwin, textPtr->highlightWidthObj, &highlightWidth);
    dInfoPtr->x = highlightWidth + borderWidth + padX;
    dInfoPtr->y = highlightWidth + borderWidth + padY;

    /*
     * A window which has not been mapped yet has size 1x1. Laying out the
     * text in such a small area is very expensive (a display line per
     * character), and the result is useless. Use the requested size instead.
     * [Bug 7d8d10e4a9]
     */

    width = Tk_Width(textPtr->tkwin);
    height = Tk_Height(textPtr->tkwin);
    if (width <= 1 && height <= 1) {
	width = Tk_ReqWidth(textPtr->tkwin);
	height = Tk_ReqHeight(textPtr->tkwin);
    }
    dInfoPtr->maxX = width - highlightWidth - borderWidth - padX;
    if (dInfoPtr->maxX <= dInfoPtr->x) {
	dInfoPtr->maxX = dInfoPtr->x + 1;
    }

    /*
     * This is the only place where dInfoPtr->maxY is set.
     */

    dInfoPtr->maxY = height - highlightWidth - borderWidth - padY;
    if (dInfoPtr->maxY <= dInfoPtr->y) {
	dInfoPtr->maxY = dInfoPtr->y + 1;
    }
    dInfoPtr->topOfEof = dInfoPtr->maxY;

    /*
     * If the upper-left character isn't the first in a line, recompute it.
     * This is necessary because a change in the window's size or options
     * could change the way lines wrap.
     */

    if (!IsStartOfNotMergedLine(textPtr, &textPtr->topIndex)) {
	TkTextFindDisplayLineEnd(textPtr, &textPtr->topIndex, 0, NULL);
    }

    /*
     * Invalidate cached scrollbar positions, so that scrollbars sliders will
     * be updated.
     */

    dInfoPtr->xScrollFirst = dInfoPtr->xScrollLast = -1;
    dInfoPtr->yScrollFirst = dInfoPtr->yScrollLast = -1;

    if (mask & TK_TEXT_LINE_GEOMETRY) {

	/*
	 * Set up line metric recalculation.
	 *
	 * Avoid the special zero value, since that is used to mark individual
	 * lines as being out of date.
	 */

	if ((++dInfoPtr->lineMetricUpdateEpoch) == 0) {
	    dInfoPtr->lineMetricUpdateEpoch++;
	}

	dInfoPtr->currentMetricUpdateLine = -1;

	/*
	 * Also cancel any partial line-height calculations (for long-wrapped
	 * lines) in progress.
	 */

	dInfoPtr->metricEpoch = -1;

	if (!LineUpdatePending(dInfoPtr)) {
	    textPtr->refCount++;
	    dInfoPtr->lineUpdateTimer = Tcl_CreateTimerHandler(1,
		    AsyncUpdateLineMetrics, textPtr);
	    inSync = 0;
	}

	GenerateWidgetViewSyncEvent(textPtr, inSync);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextSetYView --
 *
 *	This function is called to specify what lines are to be displayed in a
 *	text widget.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The display will (eventually) be updated so that the position given by
 *	"indexPtr" is visible on the screen at the position determined by
 *	"pickPlace".
 *
 *----------------------------------------------------------------------
 */

void
TkTextSetYView(
    TkText *textPtr,		/* Widget record for text widget. */
    TkTextIndex *indexPtr,	/* Position that is to appear somewhere in the
				 * view. */
    int pickPlace)		/* 0 means the given index must appear exactly
				 * at the top of the screen. TK_TEXT_PICKPLACE
				 * (-1) means we get to pick where it appears:
				 * minimize screen motion or else display line
				 * at center of screen. TK_TEXT_NOPIXELADJUST
				 * (-2) indicates to make the given index the
				 * top line, but if it is already the top
				 * line, don't nudge it up or down by a few
				 * pixels just to make sure it is entirely
				 * displayed. Positive numbers indicate the
				 * number of pixels of the index's line which
				 * are to be off the top of the screen. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *dlPtr;
    int bottomY, close;
    Tcl_Size lineIndex;
    TkTextIndex tmpIndex, rounded;
    int lineHeight;

    /*
     * If the specified position is the extra line at the end of the text,
     * round it back to the last real line.
     */

    lineIndex = TkBTreeLinesTo(textPtr, indexPtr->linePtr);
    if (lineIndex == TkBTreeNumLines(indexPtr->tree, textPtr)) {
	TkTextIndexBackChars(textPtr, indexPtr, 1, &rounded, COUNT_INDICES);
	indexPtr = &rounded;
    }

    if (pickPlace == TK_TEXT_NOPIXELADJUST) {
	if (textPtr->topIndex.linePtr == indexPtr->linePtr
		&& textPtr->topIndex.byteIndex == indexPtr->byteIndex) {
	    pickPlace = dInfoPtr->topPixelOffset;
	} else {
	    pickPlace = 0;
	}
    }

    if (pickPlace != TK_TEXT_PICKPLACE) {
	/*
	 * The specified position must go at the top of the screen. Just leave
	 * all the DLine's alone: we may be able to reuse some of the
	 * information that's currently on the screen without redisplaying it
	 * all.
	 */

	textPtr->topIndex = *indexPtr;
	if (!IsStartOfNotMergedLine(textPtr, indexPtr)) {
	    TkTextFindDisplayLineEnd(textPtr, &textPtr->topIndex, 0, NULL);
	}
	dInfoPtr->newTopPixelOffset = pickPlace;
	goto scheduleUpdate;
    }

    /*
     * We have to pick where to display the index. First, bring the display
     * information up to date and see if the index will be completely visible
     * in the current screen configuration. If so then there's nothing to do.
     */

    if (dInfoPtr->flags & DINFO_OUT_OF_DATE) {
	UpdateDisplayInfo(textPtr);
    }
    dlPtr = FindDLine(textPtr, dInfoPtr->dLinePtr, indexPtr);
    if (dlPtr != NULL) {
	if ((dlPtr->y + dlPtr->height) > dInfoPtr->maxY) {
	    /*
	     * Part of the line hangs off the bottom of the screen; pretend
	     * the whole line is off-screen.
	     */

	    dlPtr = NULL;
	} else {
	    if (TkTextIndexCmp(&dlPtr->index, indexPtr) <= 0) {
		if (dInfoPtr->dLinePtr == dlPtr && dInfoPtr->topPixelOffset != 0) {
		    /*
		     * It is on the top line, but that line is hanging off the top
		     * of the screen. Change the top overlap to zero and update.
		     */

		    dInfoPtr->newTopPixelOffset = 0;
		    goto scheduleUpdate;
		}
		/*
		 * The line is already on screen, with no need to scroll.
		 */
		return;
	    }
	}
    }

    /*
     * The desired line isn't already on-screen. Figure out what it means to
     * be "close" to the top or bottom of the screen. Close means within 1/3
     * of the screen height or within three lines, whichever is greater.
     *
     * If the line is not close, place it in the center of the window.
     */

    tmpIndex = *indexPtr;
    TkTextFindDisplayLineEnd(textPtr, &tmpIndex, 0, NULL);
    lineHeight = CalculateDisplayLineHeight(textPtr, &tmpIndex, NULL, NULL);

    /*
     * It would be better if 'bottomY' were calculated using the actual height
     * of the given line, not 'textPtr->charHeight'.
     */

    bottomY = (dInfoPtr->y + dInfoPtr->maxY + lineHeight)/2;
    close = (dInfoPtr->maxY - dInfoPtr->y)/3;
    if (close < 3*textPtr->charHeight) {
	close = 3*textPtr->charHeight;
    }
    if (dlPtr != NULL) {
	int overlap;

	/*
	 * The desired line is above the top of screen. If it is "close" to
	 * the top of the window then make it the top line on the screen.
	 * MeasureUp counts from the bottom of the given index upwards, so we
	 * add an extra half line to be sure we count far enough.
	 */

	MeasureUp(textPtr, &textPtr->topIndex, close + textPtr->charHeight/2,
		&tmpIndex, &overlap);
	if (TkTextIndexCmp(&tmpIndex, indexPtr) <= 0) {
	    textPtr->topIndex = *indexPtr;
	    TkTextFindDisplayLineEnd(textPtr, &textPtr->topIndex, 0, NULL);
	    dInfoPtr->newTopPixelOffset = 0;
	    goto scheduleUpdate;
	}
    } else {
	int overlap;

	/*
	 * The desired line is below the bottom of the screen. If it is
	 * "close" to the bottom of the screen then position it at the bottom
	 * of the screen.
	 */

	MeasureUp(textPtr, indexPtr, close + lineHeight
		- textPtr->charHeight/2, &tmpIndex, &overlap);
	if (FindDLine(textPtr, dInfoPtr->dLinePtr, &tmpIndex) != NULL) {
	    bottomY = dInfoPtr->maxY - dInfoPtr->y;
	}
    }

    /*
     * If the window height is smaller than the line height, prefer to make
     * the top of the line visible.
     */

    if (dInfoPtr->maxY - dInfoPtr->y < lineHeight) {
	bottomY = lineHeight;
    }

    /*
     * Our job now is to arrange the display so that indexPtr appears as low
     * on the screen as possible but with its bottom no lower than bottomY.
     * BottomY is the bottom of the window if the desired line is just below
     * the current screen, otherwise it is a half-line lower than the center
     * of the window.
     */

    MeasureUp(textPtr, indexPtr, bottomY, &textPtr->topIndex,
	    &dInfoPtr->newTopPixelOffset);

  scheduleUpdate:
    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
    dInfoPtr->flags |= REDRAW_PENDING|DINFO_OUT_OF_DATE|REPICK_NEEDED;
}

/*
 *--------------------------------------------------------------
 *
 * TkTextMeasureDown --
 *
 *	Given one index, find the index of the first character on the highest
 *	display line that would be displayed no more than "distance" pixels
 *	below the top of the given index.
 *
 * Results:
 *	The srcPtr is manipulated in place to reflect the new position. We
 *	return the number of pixels by which 'distance' overlaps the srcPtr.
 *
 * Side effects:
 *	None.
 *
 *--------------------------------------------------------------
 */

int
TkTextMeasureDown(
    TkText *textPtr,		/* Text widget in which to measure. */
    TkTextIndex *srcPtr,	/* Index of character from which to start
				 * measuring. */
    int distance)		/* Vertical distance in pixels measured from
				 * the top pixel in srcPtr's logical line. */
{
    TkTextLine *lastLinePtr;
    DLine *dlPtr;
    TkTextIndex loop;

    lastLinePtr = TkBTreeFindLine(textPtr->sharedTextPtr->tree, textPtr,
	    TkBTreeNumLines(textPtr->sharedTextPtr->tree, textPtr));

    do {
	dlPtr = LayoutDLine(textPtr, srcPtr);
	dlPtr->nextPtr = NULL;

	if (distance < dlPtr->height) {
	    FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE_TEMP);
	    break;
	}
	distance -= dlPtr->height;
	TkTextIndexForwBytes(textPtr, srcPtr, dlPtr->byteCount, &loop);
	FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE_TEMP);
	if (loop.linePtr == lastLinePtr) {
	    break;
	}
	*srcPtr = loop;
    } while (distance > 0);

    return distance;
}

/*
 *--------------------------------------------------------------
 *
 * MeasureUp --
 *
 *	Given one index, find the index of the first character on the highest
 *	display line that would be displayed no more than "distance" pixels
 *	above the given index.
 *
 *	If this function is called with distance=0, it simply finds the first
 *	index on the same display line as srcPtr. However, there is a another
 *	function TkTextFindDisplayLineEnd designed just for that task which is
 *	probably better to use.
 *
 * Results:
 *	*dstPtr is filled in with the index of the first character on a
 *	display line. The display line is found by measuring up "distance"
 *	pixels above the pixel just below an imaginary display line that
 *	contains srcPtr. If the display line that covers this coordinate
 *	actually extends above the coordinate, then return any excess pixels
 *	in *overlap, if that is non-NULL.
 *
 * Side effects:
 *	None.
 *
 *--------------------------------------------------------------
 */

static void
MeasureUp(
    TkText *textPtr,		/* Text widget in which to measure. */
    const TkTextIndex *srcPtr,	/* Index of character from which to start
				 * measuring. */
    int distance,		/* Vertical distance in pixels measured from
				 * the pixel just below the lowest one in
				 * srcPtr's line. */
    TkTextIndex *dstPtr,	/* Index to fill in with result. */
    int *overlap)		/* Used to store how much of the final index
				 * returned was not covered by 'distance'. */
{
    Tcl_Size lineNum;		/* Number of current line. */
    Tcl_Size bytesToCount;		/* Maximum number of bytes to measure in
				 * current line. */
    Tcl_Size bytes;
    TkTextIndex index;
    DLine *dlPtr, *lowestPtr;

    bytesToCount = srcPtr->byteIndex + 1;
    index.tree = srcPtr->tree;
    for (lineNum = TkBTreeLinesTo(textPtr, srcPtr->linePtr); lineNum >= 0;
	    lineNum--) {
	/*
	 * Layout an entire text line (potentially > 1 display line).
	 *
	 * For the first line, which contains srcPtr, only layout the part up
	 * through srcPtr (bytesToCount is non-infinite to accomplish this).
	 * Make a list of all the display lines in backwards order (the lowest
	 * DLine on the screen is first in the list).
	 */

	index.linePtr = TkBTreeFindLine(srcPtr->tree, textPtr, lineNum);
	index.byteIndex = 0;

	/*
	 * An entirely elided line has zero height, and finding its display
	 * line start would be very expensive if there are many of them in a
	 * row. [Bug 80213d1b1c]
	 */

	if (IsEntirelyElidedLine(textPtr, &index, &bytes)) {
	    bytesToCount = INT_MAX;
	    continue;
	}
	TkTextFindDisplayLineEnd(textPtr, &index, 0, NULL);
	lineNum = TkBTreeLinesTo(textPtr, index.linePtr);
	lowestPtr = NULL;
	do {
	    dlPtr = LayoutDLine(textPtr, &index);
	    dlPtr->nextPtr = lowestPtr;
	    lowestPtr = dlPtr;
	    TkTextIndexForwBytes(textPtr, &index, dlPtr->byteCount, &index);
	    bytesToCount -= dlPtr->byteCount;
	} while (bytesToCount>0 && index.linePtr==dlPtr->index.linePtr);

	/*
	 * Scan through the display lines to see if we've covered enough
	 * vertical distance. If so, save the starting index for the line at
	 * the desired location. If distance was zero to start with then we
	 * simply get the first index on the same display line as the original
	 * index.
	 */

	for (dlPtr = lowestPtr; dlPtr != NULL; dlPtr = dlPtr->nextPtr) {
	    distance -= dlPtr->height;
	    if (distance <= 0) {
		*dstPtr = dlPtr->index;

		/*
		 * dstPtr is the start of a display line that is or is not
		 * the start of a logical line. If it is the start of a
		 * logical line, we must check whether this line is merged
		 * with the previous logical line, and if so we must adjust
		 * dstPtr to the start of the display line since a display
		 * line start needs to be returned.
		 */
		if (!IsStartOfNotMergedLine(textPtr, dstPtr)) {
		    TkTextFindDisplayLineEnd(textPtr, dstPtr, 0, NULL);
		}

		if (overlap != NULL) {
		    *overlap = -distance;
		}
		break;
	    }
	}

	/*
	 * Discard the display lines, then either return or prepare for the
	 * next display line to lay out.
	 */

	FreeDLines(textPtr, lowestPtr, NULL, DLINE_FREE);
	if (distance <= 0) {
	    return;
	}
	bytesToCount = INT_MAX;		/* Consider all chars. in next line. */
    }

    /*
     * Ran off the beginning of the text. Return the first character in the
     * text.
     */

    TkTextMakeByteIndex(textPtr->sharedTextPtr->tree, textPtr, 0, 0, dstPtr);
    if (overlap != NULL) {
	*overlap = 0;
    }
}

/*
 *--------------------------------------------------------------
 *
 * TkTextSeeCmd --
 *
 *	This function is invoked to process the "see" option for the widget
 *	command for text widgets. See the user documentation for details on
 *	what it does.
 *
 * Results:
 *	A standard Tcl result.
 *
 * Side effects:
 *	See the user documentation.
 *
 *--------------------------------------------------------------
 */

int
TkTextSeeCmd(
    TkText *textPtr,		/* Information about text widget. */
    Tcl_Interp *interp,		/* Current interpreter. */
    Tcl_Size objc,			/* Number of arguments. */
    Tcl_Obj *const objv[])	/* Argument objects. Someone else has already
				 * parsed this command enough to know that
				 * objv[1] is "see". */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    TkTextIndex index;
	Tcl_Size byteCount;
    int x, y, width, height, lineWidth, oneThird, delta;
    DLine *dlPtr;
    TkTextDispChunk *chunkPtr;

    if (objc != 3) {
	Tcl_WrongNumArgs(interp, 2, objv, "index");
	return TCL_ERROR;
    }
    if (TkTextGetObjIndex(interp, textPtr, objv[2], &index) != TCL_OK) {
	return TCL_ERROR;
    }

    /*
     * If the specified position is the extra line at the end of the text,
     * round it back to the last real line.
     */

    if (TkBTreeLinesTo(textPtr, index.linePtr)
	    == TkBTreeNumLines(index.tree, textPtr)) {
	TkTextIndexBackChars(textPtr, &index, 1, &index, COUNT_INDICES);
    }

    /*
     * First get the desired position into the vertical range of the window.
     */

    TkTextSetYView(textPtr, &index, TK_TEXT_PICKPLACE);

    /*
     * Now make sure that the character is in view horizontally.
     */

    if (dInfoPtr->flags & DINFO_OUT_OF_DATE) {
	UpdateDisplayInfo(textPtr);
    }
    lineWidth = dInfoPtr->maxX - dInfoPtr->x;
    if (dInfoPtr->maxLength < lineWidth) {
	return TCL_OK;
    }

    /*
     * Find the display line containing the desired index. dlPtr may be NULL
     * if the widget is not mapped. [Bug #641778]
     */

    dlPtr = FindDLine(textPtr, dInfoPtr->dLinePtr, &index);
    if (dlPtr == NULL) {
	return TCL_OK;
    }

    /*
     * Find the chunk within the display line that contains the desired
     * index. The chunks making the display line are skipped up to but not
     * including the one crossing index. Skipping is done based on a
     * byteCount offset possibly spanning several logical lines in case
     * they are elided.
     */

    byteCount = TkTextIndexCountBytes(textPtr, &dlPtr->index, &index);
    for (chunkPtr = dlPtr->chunkPtr; chunkPtr != NULL ;
	    chunkPtr = chunkPtr->nextPtr) {
	if (byteCount < chunkPtr->numBytes) {
	    break;
	}
	byteCount -= chunkPtr->numBytes;
    }

    /*
     * Call a chunk-specific function to find the horizontal range of the
     * character within the chunk. chunkPtr is NULL if trying to see in elided
     * region.
     */

    if (chunkPtr != NULL) {
	chunkPtr->bboxProc(textPtr, chunkPtr, byteCount,
		dlPtr->y + dlPtr->spaceAbove,
		dlPtr->height - dlPtr->spaceAbove - dlPtr->spaceBelow,
		dlPtr->baseline - dlPtr->spaceAbove, &x, &y, &width,
		&height);
	delta = x - dInfoPtr->curXPixelOffset;
	oneThird = lineWidth/3;
	if (delta < 0) {
	    if (delta < -oneThird) {
		dInfoPtr->newXPixelOffset = x - lineWidth/2;
	    } else {
		dInfoPtr->newXPixelOffset += delta;
	    }
	} else {
	    delta -= lineWidth - width;
	    if (delta <= 0) {
		return TCL_OK;
	    }
	    if (delta > oneThird) {
		dInfoPtr->newXPixelOffset = x - lineWidth/2;
	    } else {
		dInfoPtr->newXPixelOffset += delta;
	    }
	}
    }
    dInfoPtr->flags |= DINFO_OUT_OF_DATE;
    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	dInfoPtr->flags |= REDRAW_PENDING;
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
    return TCL_OK;
}

/*
 *--------------------------------------------------------------
 *
 * TkTextXviewCmd --
 *
 *	This function is invoked to process the "xview" option for the widget
 *	command for text widgets. See the user documentation for details on
 *	what it does.
 *
 * Results:
 *	A standard Tcl result.
 *
 * Side effects:
 *	See the user documentation.
 *
 *--------------------------------------------------------------
 */

int
TkTextXviewCmd(
    TkText *textPtr,		/* Information about text widget. */
    Tcl_Interp *interp,		/* Current interpreter. */
    Tcl_Size objc,			/* Number of arguments. */
    Tcl_Obj *const objv[])	/* Argument objects. Someone else has already
				 * parsed this command enough to know that
				 * objv[1] is "xview". */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    int type, count;
    double fraction;

    if (dInfoPtr->flags & DINFO_OUT_OF_DATE) {
	UpdateDisplayInfo(textPtr);
    }

    if (objc == 2) {
	GetXView(interp, textPtr, 0);
	return TCL_OK;
    }

    type = TextGetScrollInfoObj(interp, textPtr, objc, objv,
	    &fraction, &count);
    switch (type) {
    case TKTEXT_SCROLL_ERROR:
	return TCL_ERROR;
    case TKTEXT_SCROLL_MOVETO:
	if (fraction > 1.0) {
	    fraction = 1.0;
	}
	if (fraction < 0) {
	    fraction = 0;
	}
	dInfoPtr->newXPixelOffset = (int)
		(fraction * dInfoPtr->maxLength + 0.5);
	break;
    case TKTEXT_SCROLL_PAGES: {
	int pixelsPerPage;

	pixelsPerPage = (dInfoPtr->maxX-dInfoPtr->x) - 2*textPtr->charWidth;
	if (pixelsPerPage < 1) {
	    pixelsPerPage = 1;
	}
	dInfoPtr->newXPixelOffset += pixelsPerPage * count;
	break;
    }
    case TKTEXT_SCROLL_UNITS:
	dInfoPtr->newXPixelOffset += count * textPtr->charWidth;
	break;
    case TKTEXT_SCROLL_PIXELS:
	dInfoPtr->newXPixelOffset += count;
	break;
    }

    dInfoPtr->flags |= DINFO_OUT_OF_DATE;
    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	dInfoPtr->flags |= REDRAW_PENDING;
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
    return TCL_OK;
}

/*
 *----------------------------------------------------------------------
 *
 * YScrollByPixels --
 *
 *	This function is called to scroll a text widget up or down by a given
 *	number of pixels.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The view in textPtr's window changes to reflect the value of "offset".
 *
 *----------------------------------------------------------------------
 */

static void
YScrollByPixels(
    TkText *textPtr,		/* Widget to scroll. */
    int offset)			/* Amount by which to scroll, in pixels.
				 * Positive means that information later in
				 * text becomes visible, negative means that
				 * information earlier in the text becomes
				 * visible. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;

    if (offset < 0) {
	/*
	 * Now we want to measure up this number of pixels from the top of the
	 * screen. But the top line may not be totally visible. Note that
	 * 'count' is negative here.
	 */

	offset -= CalculateDisplayLineHeight(textPtr,
		&textPtr->topIndex, NULL, NULL) - dInfoPtr->topPixelOffset;
	MeasureUp(textPtr, &textPtr->topIndex, -offset,
		&textPtr->topIndex, &dInfoPtr->newTopPixelOffset);
    } else if (offset > 0) {
	DLine *dlPtr;
	TkTextLine *lastLinePtr;
	TkTextIndex newIdx;

	/*
	 * Scrolling down by pixels. Layout lines starting at the top index
	 * and count through the desired vertical distance.
	 */

	lastLinePtr = TkBTreeFindLine(textPtr->sharedTextPtr->tree, textPtr,
		TkBTreeNumLines(textPtr->sharedTextPtr->tree, textPtr));
	offset += dInfoPtr->topPixelOffset;
	dInfoPtr->newTopPixelOffset = 0;
	while (offset > 0) {
	    dlPtr = LayoutDLine(textPtr, &textPtr->topIndex);
	    dlPtr->nextPtr = NULL;
	    TkTextIndexForwBytes(textPtr, &textPtr->topIndex,
		    dlPtr->byteCount, &newIdx);
	    if (offset <= dlPtr->height) {
		/*
		 * Adjust the top overlap accordingly.
		 */

		dInfoPtr->newTopPixelOffset = offset;
	    }
	    offset -= dlPtr->height;
	    FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE_TEMP);
	    if (newIdx.linePtr == lastLinePtr || offset <= 0) {
		break;
	    }
	    textPtr->topIndex = newIdx;
	}
    } else {
	/*
	 * offset = 0, so no scrolling required.
	 */

	return;
    }
    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
    dInfoPtr->flags |= REDRAW_PENDING|DINFO_OUT_OF_DATE|REPICK_NEEDED;
}

/*
 *----------------------------------------------------------------------
 *
 * YScrollByLines --
 *
 *	This function is called to scroll a text widget up or down by a given
 *	number of lines.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The view in textPtr's window changes to reflect the value of "offset".
 *
 *----------------------------------------------------------------------
 */

static void
YScrollByLines(
    TkText *textPtr,		/* Widget to scroll. */
    int offset)			/* Amount by which to scroll, in display
				 * lines. Positive means that information
				 * later in text becomes visible, negative
				 * means that information earlier in the text
				 * becomes visible. */
{
    Tcl_Size i, bytesToCount, lineNum;
    TkTextIndex newIdx, index;
    TkTextLine *lastLinePtr;
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *dlPtr, *lowestPtr;

    if (offset < 0) {
	/*
	 * Must scroll up (to show earlier information in the text). The code
	 * below is similar to that in MeasureUp, except that it counts lines
	 * instead of pixels.
	 */

	bytesToCount = textPtr->topIndex.byteIndex + 1;
	index.tree = textPtr->sharedTextPtr->tree;
	offset--;		/* Skip line containing topIndex. */
	for (lineNum = TkBTreeLinesTo(textPtr, textPtr->topIndex.linePtr);
		lineNum >= 0; lineNum--) {
	    index.linePtr = TkBTreeFindLine(textPtr->sharedTextPtr->tree,
		    textPtr, lineNum);
	    index.byteIndex = 0;
	    lowestPtr = NULL;
	    do {
		dlPtr = LayoutDLine(textPtr, &index);
		dlPtr->nextPtr = lowestPtr;
		lowestPtr = dlPtr;
		TkTextIndexForwBytes(textPtr, &index, dlPtr->byteCount,&index);
		bytesToCount -= dlPtr->byteCount;
	    } while ((bytesToCount > 0)
		    && (index.linePtr == dlPtr->index.linePtr));

	    for (dlPtr = lowestPtr; dlPtr != NULL; dlPtr = dlPtr->nextPtr) {
		offset++;
		if (offset == 0) {
		    textPtr->topIndex = dlPtr->index;

		    /*
		     * topIndex is the start of a logical line. However, if
		     * the eol of the previous logical line is elided, then
		     * topIndex may be elsewhere than the first character of
		     * a display line, which is unwanted. Adjust to the start
		     * of the display line, if needed.
		     * topIndex is the start of a display line that is or is
		     * not the start of a logical line. If it is the start of
		     * a logical line, we must check whether this line is
		     * merged with the previous logical line, and if so we
		     * must adjust topIndex to the start of the display line.
		     */
		    if (!IsStartOfNotMergedLine(textPtr, &textPtr->topIndex)) {
			TkTextFindDisplayLineEnd(textPtr, &textPtr->topIndex,
				0, NULL);
		    }

		    break;
		}
	    }

	    /*
	     * Discard the display lines, then either return or prepare for
	     * the next display line to lay out.
	     */

	    FreeDLines(textPtr, lowestPtr, NULL, DLINE_FREE);
	    if (offset >= 0) {
		goto scheduleUpdate;
	    }
	    bytesToCount = INT_MAX;
	}

	/*
	 * Ran off the beginning of the text. Return the first character in
	 * the text, and make sure we haven't left anything overlapping the
	 * top window border.
	 */

	TkTextMakeByteIndex(textPtr->sharedTextPtr->tree, textPtr, 0, 0,
		&textPtr->topIndex);
	dInfoPtr->newTopPixelOffset = 0;
    } else {
	/*
	 * Scrolling down, to show later information in the text. Just count
	 * lines from the current top of the window.
	 */

	lastLinePtr = TkBTreeFindLine(textPtr->sharedTextPtr->tree, textPtr,
		TkBTreeNumLines(textPtr->sharedTextPtr->tree, textPtr));
	for (i = 0; i < offset; i++) {
	    dlPtr = LayoutDLine(textPtr, &textPtr->topIndex);
	    if (dlPtr->length == 0 && dlPtr->height == 0) {
		offset++;
	    }
	    dlPtr->nextPtr = NULL;
	    TkTextIndexForwBytes(textPtr, &textPtr->topIndex,
		    dlPtr->byteCount, &newIdx);
	    FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE);
	    if (newIdx.linePtr == lastLinePtr) {
		break;
	    }
	    textPtr->topIndex = newIdx;
	}
    }

  scheduleUpdate:
    if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	Tcl_DoWhenIdle(DisplayText, textPtr);
    }
    dInfoPtr->flags |= REDRAW_PENDING|DINFO_OUT_OF_DATE|REPICK_NEEDED;
}

/*
 *--------------------------------------------------------------
 *
 * TkTextYviewCmd --
 *
 *	This function is invoked to process the "yview" option for the widget
 *	command for text widgets. See the user documentation for details on
 *	what it does.
 *
 * Results:
 *	A standard Tcl result.
 *
 * Side effects:
 *	See the user documentation.
 *
 *--------------------------------------------------------------
 */

int
TkTextYviewCmd(
    TkText *textPtr,		/* Information about text widget. */
    Tcl_Interp *interp,		/* Current interpreter. */
    Tcl_Size objc,			/* Number of arguments. */
    Tcl_Obj *const objv[])	/* Argument objects. Someone else has already
				 * parsed this command enough to know that
				 * objv[1] is "yview". */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    int pickPlace, type;
    int pixels, count;
    Tcl_Size switchLength;
    double fraction;
    TkTextIndex index;

    if (dInfoPtr->flags & DINFO_OUT_OF_DATE) {
	UpdateDisplayInfo(textPtr);
    }

    if (objc == 2) {
	GetYView(interp, textPtr, 0);
	return TCL_OK;
    }

    /*
     * Next, handle the old syntax: "pathName yview ?-pickplace? where"
     */

    pickPlace = 0;
    if (Tcl_GetString(objv[2])[0] == '-') {
	const char *switchStr =
		Tcl_GetStringFromObj(objv[2], &switchLength);

	if ((switchLength >= 2) && (strncmp(switchStr, "-pickplace",
		(unsigned) switchLength) == 0)) {
	    pickPlace = 1;
	    if (objc != 4) {
		Tcl_WrongNumArgs(interp, 3, objv, "lineNum|index");
		return TCL_ERROR;
	    }
	}
    }
    if ((objc == 3) || pickPlace) {
	int lineNum;

	if (Tcl_GetIntFromObj(interp, objv[2+pickPlace], &lineNum) == TCL_OK) {
	    TkTextMakeByteIndex(textPtr->sharedTextPtr->tree, textPtr,
		    lineNum, 0, &index);
	    TkTextSetYView(textPtr, &index, 0);
	    return TCL_OK;
	}

	/*
	 * The argument must be a regular text index.
	 */

	Tcl_ResetResult(interp);
	if (TkTextGetObjIndex(interp, textPtr, objv[2+pickPlace],
		&index) != TCL_OK) {
	    return TCL_ERROR;
	}
	TkTextSetYView(textPtr, &index, (pickPlace ? TK_TEXT_PICKPLACE : 0));
	return TCL_OK;
    }

    /*
     * New syntax: dispatch based on objv[2].
     */

    type = TextGetScrollInfoObj(interp, textPtr, objc,objv, &fraction, &count);
    switch (type) {
    case TKTEXT_SCROLL_ERROR:
	return TCL_ERROR;
    case TKTEXT_SCROLL_MOVETO: {
	int numPixels = TkBTreeNumPixels(textPtr->sharedTextPtr->tree,
		textPtr);
	int topMostPixel;

	if (numPixels == 0) {
	    /*
	     * If the window is totally empty no scrolling is needed, and the
	     * TkTextMakePixelIndex call below will fail.
	     */

	    break;
	}
	if (fraction > 1.0) {
	    fraction = 1.0;
	}
	if (fraction < 0) {
	    fraction = 0;
	}

	/*
	 * Calculate the pixel count for the new topmost pixel in the topmost
	 * line of the window. Note that the interpretation of 'fraction' is
	 * that it counts from 0 (top pixel in buffer) to 1.0 (one pixel past
	 * the last pixel in buffer).
	 */

	topMostPixel = (int) (0.5 + fraction * numPixels);
	if (topMostPixel >= numPixels) {
	    topMostPixel = numPixels -1;
	}

	/*
	 * This function returns the number of pixels by which the given line
	 * should overlap the top of the visible screen.
	 *
	 * This is then used to provide smooth scrolling.
	 */

	pixels = TkTextMakePixelIndex(textPtr, topMostPixel, &index);
	TkTextSetYView(textPtr, &index, pixels);
	break;
    }
    case TKTEXT_SCROLL_PAGES: {
	/*
	 * Scroll up or down by screenfuls. Actually, use the window height
	 * minus two lines, so that there's some overlap between adjacent
	 * pages.
	 */

	int height = dInfoPtr->maxY - dInfoPtr->y;

	if (textPtr->charHeight * 4 >= height) {
	    /*
	     * A single line is more than a quarter of the display. We choose
	     * to scroll by 3/4 of the height instead.
	     */

	    pixels = 3*height/4;
	    if (pixels < textPtr->charHeight) {
		/*
		 * But, if 3/4 of the height is actually less than a single
		 * typical character height, then scroll by the minimum of the
		 * linespace or the total height.
		 */

		if (textPtr->charHeight < height) {
		    pixels = textPtr->charHeight;
		} else {
		    pixels = height;
		}
	    }
	    pixels *= count;
	} else {
	    pixels = (height - 2*textPtr->charHeight)*count;
	}
	YScrollByPixels(textPtr, pixels);
	break;
    }
    case TKTEXT_SCROLL_PIXELS:
	YScrollByPixels(textPtr, count);
	break;
    case TKTEXT_SCROLL_UNITS:
	YScrollByLines(textPtr, count);
	break;
    }
    return TCL_OK;
}

/*
 *--------------------------------------------------------------
 *
 * TkTextPendingsync --
 *
 *	This function checks if any line heights are not up-to-date.
 *
 * Results:
 *	Returns a boolean true if it is the case, or false if all line
 *      heights are up-to-date.
 *
 * Side effects:
 *	None.
 *
 *--------------------------------------------------------------
 */

Bool
TkTextPendingsync(
    TkText *textPtr)		/* Information about text widget. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;

    return ((dInfoPtr->flags & OUT_OF_SYNC) != 0);
}

/*
 *--------------------------------------------------------------
 *
 * TkTextScanCmd --
 *
 *	This function is invoked to process the "scan" option for the widget
 *	command for text widgets. See the user documentation for details on
 *	what it does.
 *
 * Results:
 *	A standard Tcl result.
 *
 * Side effects:
 *	See the user documentation.
 *
 *--------------------------------------------------------------
 */

int
TkTextScanCmd(
    TkText *textPtr,	/* Information about text widget. */
    Tcl_Interp *interp,		/* Current interpreter. */
    Tcl_Size objc,			/* Number of arguments. */
    Tcl_Obj *const objv[])	/* Argument objects. Someone else has already
				 * parsed this command enough to know that
				 * objv[1] is "scan". */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    TkTextIndex index;
    int c, x, y, totalScroll, gain=10;
    Tcl_Size length;

    if ((objc != 5) && (objc != 6)) {
	Tcl_WrongNumArgs(interp, 2, objv, "mark x y");
	Tcl_AppendResult(interp, " or \"", Tcl_GetString(objv[0]),
		" scan dragto x y ?gain?\"", (char *)NULL);
	/*
	 * Ought to be:
	 * Tcl_WrongNumArgs(interp, 2, objc, "dragto x y ?gain?");
	 */
	return TCL_ERROR;
    }
    if (Tcl_GetIntFromObj(interp, objv[3], &x) != TCL_OK) {
	return TCL_ERROR;
    }
    if (Tcl_GetIntFromObj(interp, objv[4], &y) != TCL_OK) {
	return TCL_ERROR;
    }
    if ((objc == 6) && (Tcl_GetIntFromObj(interp, objv[5], &gain) != TCL_OK)) {
	return TCL_ERROR;
    }
    c = Tcl_GetStringFromObj(objv[2], &length)[0];
    if (c=='d' && strncmp(Tcl_GetString(objv[2]), "dragto", length)==0) {
	int newX, maxX;

	/*
	 * Amplify the difference between the current position and the mark
	 * position to compute how much the view should shift, then update the
	 * mark position to correspond to the new view. If we run off the edge
	 * of the text, reset the mark point so that the current position
	 * continues to correspond to the edge of the window. This means that
	 * the picture will start dragging as soon as the mouse reverses
	 * direction (without this reset, might have to slide mouse a long
	 * ways back before the picture starts moving again).
	 */

	newX = dInfoPtr->scanMarkXPixel + gain*(dInfoPtr->scanMarkX - x);
	maxX = 1 + dInfoPtr->maxLength - (dInfoPtr->maxX - dInfoPtr->x);
	if (newX < 0) {
	    newX = 0;
	    dInfoPtr->scanMarkXPixel = 0;
	    dInfoPtr->scanMarkX = x;
	} else if (newX > maxX) {
	    newX = maxX;
	    dInfoPtr->scanMarkXPixel = maxX;
	    dInfoPtr->scanMarkX = x;
	}
	dInfoPtr->newXPixelOffset = newX;

	totalScroll = gain*(dInfoPtr->scanMarkY - y);
	if (totalScroll != dInfoPtr->scanTotalYScroll) {
	    index = textPtr->topIndex;
	    YScrollByPixels(textPtr, totalScroll-dInfoPtr->scanTotalYScroll);
	    dInfoPtr->scanTotalYScroll = totalScroll;
	    if ((index.linePtr == textPtr->topIndex.linePtr) &&
		    (index.byteIndex == textPtr->topIndex.byteIndex)) {
		dInfoPtr->scanTotalYScroll = 0;
		dInfoPtr->scanMarkY = y;
	    }
	}
	dInfoPtr->flags |= DINFO_OUT_OF_DATE;
	if (!(dInfoPtr->flags & REDRAW_PENDING)) {
	    dInfoPtr->flags |= REDRAW_PENDING;
	    Tcl_DoWhenIdle(DisplayText, textPtr);
	}
    } else if (c=='m' && strncmp(Tcl_GetString(objv[2]), "mark", length)==0) {
	dInfoPtr->scanMarkXPixel = dInfoPtr->newXPixelOffset;
	dInfoPtr->scanMarkX = x;
	dInfoPtr->scanTotalYScroll = 0;
	dInfoPtr->scanMarkY = y;
    } else {
	Tcl_SetObjResult(interp, Tcl_ObjPrintf(
		"bad scan option \"%s\": must be dragto or mark",
		Tcl_GetString(objv[2])));
	Tcl_SetErrorCode(interp, "TCL", "LOOKUP", "INDEX", "scan option",
		Tcl_GetString(objv[2]), (char *)NULL);
	return TCL_ERROR;
    }
    return TCL_OK;
}

/*
 *----------------------------------------------------------------------
 *
 * GetXView --
 *
 *	This function computes the fractions that indicate what's visible in a
 *	text window and, optionally, evaluates a Tcl script to report them to
 *	the text's associated scrollbar.
 *
 * Results:
 *	If report is zero, then the interp's result is filled in with two real
 *	numbers separated by a space, giving the position of the left and
 *	right edges of the window as fractions from 0 to 1, where 0 means the
 *	left edge of the text and 1 means the right edge. If report is
 *	non-zero, then the interp's result isn't modified directly, but
 *	instead a script is evaluated in interp to report the new horizontal
 *	scroll position to the scrollbar (if the scroll position hasn't
 *	changed then no script is invoked).
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static void
GetXView(
    Tcl_Interp *interp,		/* If "report" is FALSE, string describing
				 * visible range gets stored in the interp's
				 * result. */
    const TkText *textPtr,		/* Information about text widget. */
    int report)			/* Non-zero means report info to scrollbar if
				 * it has changed. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    double first, last;
    int code;
    Tcl_Obj *listObj;

    if (dInfoPtr->maxLength > 0) {
	first = ((double) dInfoPtr->curXPixelOffset)
		/ dInfoPtr->maxLength;
	last = ((double) (dInfoPtr->curXPixelOffset + dInfoPtr->maxX
		- dInfoPtr->x))/dInfoPtr->maxLength;
	if (last > 1.0) {
	    last = 1.0;
	}
    } else {
	first = 0;
	last = 1.0;
    }
    if (!report) {
	listObj = Tcl_NewListObj(0, NULL);
	Tcl_ListObjAppendElement(interp, listObj, Tcl_NewDoubleObj(first));
	Tcl_ListObjAppendElement(interp, listObj, Tcl_NewDoubleObj(last));
	Tcl_SetObjResult(interp, listObj);
	return;
    }
    if (FP_EQUAL_SCALE(first, dInfoPtr->xScrollFirst, dInfoPtr->maxLength) &&
	    FP_EQUAL_SCALE(last, dInfoPtr->xScrollLast, dInfoPtr->maxLength)) {
	return;
    }
    dInfoPtr->xScrollFirst = first;
    dInfoPtr->xScrollLast = last;
    if (textPtr->xScrollCmdObj != NULL) {
	char buf1[TCL_DOUBLE_SPACE+1];
	char buf2[TCL_DOUBLE_SPACE+1];
	Tcl_DString buf;

	buf1[0] = ' ';
	buf2[0] = ' ';
	Tcl_PrintDouble(NULL, first, buf1+1);
	Tcl_PrintDouble(NULL, last, buf2+1);
	Tcl_DStringInit(&buf);
	Tcl_DStringAppend(&buf, Tcl_GetString(textPtr->xScrollCmdObj), TCL_INDEX_NONE);
	Tcl_DStringAppend(&buf, buf1, TCL_INDEX_NONE);
	Tcl_DStringAppend(&buf, buf2, TCL_INDEX_NONE);
	code = Tcl_EvalEx(interp, Tcl_DStringValue(&buf), TCL_INDEX_NONE, TCL_EVAL_GLOBAL);
	Tcl_DStringFree(&buf);
	if (code != TCL_OK) {
	    Tcl_AddErrorInfo(interp,
		    "\n    (horizontal scrolling command executed by text)");
	    Tcl_BackgroundException(interp, code);
	}
    }
}

/*
 *----------------------------------------------------------------------
 *
 * GetYPixelCount --
 *
 *	How many pixels are there between the absolute top of the widget and
 *	the top of the given DLine.
 *
 *	While this function will work for any valid DLine, it is only ever
 *	called when dlPtr is the first display line in the widget (by
 *	'GetYView'). This means that usually this function is a very quick
 *	calculation, since it can use the pre-calculated linked-list of DLines
 *	for height information.
 *
 *	The only situation where this breaks down is if dlPtr's logical line
 *	wraps enough times to fill the text widget's current view - in this
 *	case we won't have enough dlPtrs in the linked list to be able to
 *	subtract off what we want.
 *
 * Results:
 *	The number of pixels.
 *
 *	This value has a valid range between '0' (the very top of the widget)
 *	and the number of pixels in the total widget minus the pixel-height of
 *	the last line.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
GetYPixelCount(
    TkText *textPtr,		/* Information about text widget. */
    DLine *dlPtr)		/* Information about the layout of a given
				 * index. */
{
    TkTextLine *linePtr = dlPtr->index.linePtr;
    int count;

    /*
     * Get the pixel count to the top of dlPtr's logical line. The rest of the
     * function is then concerned with updating 'count' for any difference
     * between the top of the logical line and the display line.
     */

    count = TkBTreePixelsTo(textPtr, linePtr);

    /*
     * For the common case where this dlPtr is also the start of the logical
     * line, we can return right away.
     */

    if (IsStartOfNotMergedLine(textPtr, &dlPtr->index)) {
	return count;
    }

    /*
     * Add on the logical line's height to reach one pixel beyond the bottom
     * of the logical line. And then subtract off the heights of all the
     * display lines from dlPtr to the end of its logical line.
     *
     * A different approach would be to lay things out from the start of the
     * logical line until we reach dlPtr, but since none of those are
     * pre-calculated, it'll usually take a lot longer. (But there are cases
     * where it would be more efficient: say if we're on the second of 1000
     * wrapped lines all from a single logical line - but that sort of
     * optimization is left for the future).
     */

    count += TkBTreeLinePixelCount(textPtr, linePtr);

    do {
	count -= dlPtr->height;
	if (dlPtr->nextPtr == NULL) {
	    /*
	     * We've run out of pre-calculated display lines, so we have to
	     * lay them out ourselves until the end of the logical line. Here
	     * is where we could be clever and ask: what's faster, to layout
	     * all lines from here to line-end, or all lines from the original
	     * dlPtr to the line-start? We just assume the former.
	     */

	    TkTextIndex index;
	    int notFirst = 0;

	    while (true) {
		TkTextIndexForwBytes(textPtr, &dlPtr->index,
			dlPtr->byteCount, &index);
		if (notFirst) {
		    FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE_TEMP);
		}
		if (index.linePtr != linePtr) {
		    break;
		}
		dlPtr = LayoutDLine(textPtr, &index);

		if (tkTextDebug) {
		    char string[TK_POS_CHARS];

		    /*
		     * Debugging is enabled, so keep a log of all the lines
		     * whose height was recalculated. The test suite uses this
		     * information.
		     */

		    TkTextPrintIndex(textPtr, &index, string);
		    LOG("tk_textHeightCalc", string);
		}
		count -= dlPtr->height;
		notFirst = 1;
	    }
	    break;
	}
	dlPtr = dlPtr->nextPtr;
    } while (dlPtr->index.linePtr == linePtr);

    return count;
}

/*
 *----------------------------------------------------------------------
 *
 * GetYView --
 *
 *	This function computes the fractions that indicate what's visible in a
 *	text window and, optionally, evaluates a Tcl script to report them to
 *	the text's associated scrollbar.
 *
 * Results:
 *	If report is zero, then the interp's result is filled in with two real
 *	numbers separated by a space, giving the position of the top and
 *	bottom of the window as fractions from 0 to 1, where 0 means the
 *	beginning of the text and 1 means the end. If report is non-zero, then
 *	the interp's result isn't modified directly, but a script is evaluated
 *	in interp to report the new scroll position to the scrollbar (if the
 *	scroll position hasn't changed then no script is invoked).
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static void
GetYView(
    Tcl_Interp *interp,		/* If "report" is FALSE, string describing
				 * visible range gets stored in the interp's
				 * result. */
    TkText *textPtr,		/* Information about text widget. */
    int report)			/* Non-zero means report info to scrollbar if
				 * it has changed. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    double first, last;
    DLine *dlPtr;
    int totalPixels, code, count;
    Tcl_Obj *listObj;

    dlPtr = dInfoPtr->dLinePtr;

    if (dlPtr == NULL) {
	return;
    }

    totalPixels = TkBTreeNumPixels(textPtr->sharedTextPtr->tree, textPtr);

    if (totalPixels == 0) {
	first = 0.0;
	last = 1.0;
    } else {
	/*
	 * Get the pixel count for the first visible pixel of the first
	 * visible line. If the first visible line is only partially visible,
	 * then we use 'topPixelOffset' to get the difference.
	 */

	count = GetYPixelCount(textPtr, dlPtr);
	first = (count + dInfoPtr->topPixelOffset) / (double) totalPixels;

	/*
	 * Add on the total number of visible pixels to get the count to one
	 * pixel _past_ the last visible pixel. This is how the 'yview'
	 * command is documented, and also explains why we are dividing by
	 * 'totalPixels' and not 'totalPixels-1'.
	 */

	while (true) {
	    int extra;

	    count += dlPtr->height;
	    extra = dlPtr->y + dlPtr->height - dInfoPtr->maxY;
	    if (extra > 0) {
		/*
		 * This much of the last line is not visible, so don't count
		 * these pixels. Since we've reached the bottom of the window,
		 * we break out of the loop.
		 */

		count -= extra;
		break;
	    }
	    if (dlPtr->nextPtr == NULL) {
		break;
	    }
	    dlPtr = dlPtr->nextPtr;
	}

	if (count > totalPixels) {
	    /*
	     * It can be possible, if we do not update each line's pixelHeight
	     * cache when we lay out individual DLines that the count
	     * generated here is more up-to-date than that maintained by the
	     * BTree. In such a case, the best we can do here is to fix up
	     * 'count' and continue, which might result in small, temporary
	     * perturbations to the size of the scrollbar. This is basically
	     * harmless, but in a perfect world we would not have this
	     * problem.
	     *
	     * For debugging purposes, if anyone wishes to improve the text
	     * widget further, the following 'panic' can be activated. In
	     * principle it should be possible to ensure the BTree is always
	     * at least as up to date as the display, so in the future we
	     * might be able to leave the 'panic' in permanently when we
	     * believe we have resolved the cache synchronisation issue.
	     *
	     * However, to achieve that goal would, I think, require a fairly
	     * substantial refactorisation of the code in this file so that
	     * there is much more obvious and explicit coordination between
	     * calls to LayoutDLine and updating of each TkTextLine's
	     * pixelHeight. The complicated bit is that LayoutDLine deals with
	     * individual display lines, but pixelHeight is for a logical
	     * line.
	     */

#if 0
	    Tcl_Panic("Counted more pixels (%d) than expected (%d) total "
		    "pixels in text widget scroll bar calculation.", count,
		    totalPixels);
#endif
	    count = totalPixels;
	}

	last = ((double) count)/((double)totalPixels);
    }

    if (!report) {
	listObj = Tcl_NewListObj(0,NULL);
	Tcl_ListObjAppendElement(interp, listObj, Tcl_NewDoubleObj(first));
	Tcl_ListObjAppendElement(interp, listObj, Tcl_NewDoubleObj(last));
	Tcl_SetObjResult(interp, listObj);
	return;
    }

    /*
     * Postpone the scrollbar update until the window is mapped: the size of
     * an unmapped window is not final. [Bug 991849]
     */

    if (!Tk_IsMapped(textPtr->tkwin)) {
	textPtr->flags |= UPDATE_SCROLLBARS;
	return;
    }

    if (FP_EQUAL_SCALE(first, dInfoPtr->yScrollFirst, totalPixels) &&
	    FP_EQUAL_SCALE(last, dInfoPtr->yScrollLast, totalPixels)) {
	return;
    }

    dInfoPtr->yScrollFirst = first;
    dInfoPtr->yScrollLast = last;
    if (textPtr->yScrollCmdObj != NULL) {
	char buf1[TCL_DOUBLE_SPACE+1];
	char buf2[TCL_DOUBLE_SPACE+1];
	Tcl_DString buf;

	buf1[0] = ' ';
	buf2[0] = ' ';
	Tcl_PrintDouble(NULL, first, buf1+1);
	Tcl_PrintDouble(NULL, last, buf2+1);
	Tcl_DStringInit(&buf);
	Tcl_DStringAppend(&buf, Tcl_GetString(textPtr->yScrollCmdObj), TCL_INDEX_NONE);
	Tcl_DStringAppend(&buf, buf1, TCL_INDEX_NONE);
	Tcl_DStringAppend(&buf, buf2, TCL_INDEX_NONE);
	code = Tcl_EvalEx(interp, Tcl_DStringValue(&buf), TCL_INDEX_NONE, TCL_EVAL_GLOBAL);
	Tcl_DStringFree(&buf);
	if (code != TCL_OK) {
	    Tcl_AddErrorInfo(interp,
		    "\n    (vertical scrolling command executed by text)");
	    Tcl_BackgroundException(interp, code);
	}
    }
}

/*
 *----------------------------------------------------------------------
 *
 * AsyncUpdateYScrollbar --
 *
 *	This function is called to update the vertical scrollbar asychronously
 *	as the pixel height calculations progress for lines in the widget.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	See 'GetYView'. In particular the scrollbar position and size may be
 *	changed.
 *
 *----------------------------------------------------------------------
 */

static void
AsyncUpdateYScrollbar(
    void *clientData)	/* Information about widget. */
{
    TkText *textPtr = (TkText *)clientData;

    textPtr->dInfoPtr->scrollbarTimer = NULL;

    if (!(textPtr->flags & DESTROYED)) {
	GetYView(textPtr->interp, textPtr, 1);
    }

    if (textPtr->refCount-- <= 1) {
	Tcl_Free(textPtr);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * FindDLine --
 *
 *	This function is called to find the DLine corresponding to a given
 *	text index.
 *
 * Results:
 *	The return value is a pointer to the first DLine found in the list
 *	headed by dlPtr that displays information at or after the specified
 *	position. If there is no such line in the list then NULL is returned.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static DLine *
FindDLine(
    TkText *textPtr,		/* Widget record for text widget. */
    DLine *dlPtr,	/* Pointer to first in list of DLines to
				 * search. */
    const TkTextIndex *indexPtr)/* Index of desired character. */
{
    DLine *dlPtrPrev;
    TkTextIndex indexPtr2;

    if (dlPtr == NULL) {
	return NULL;
    }
    if (TkBTreeLinesTo(NULL, indexPtr->linePtr)
	    < TkBTreeLinesTo(NULL, dlPtr->index.linePtr)) {
	/*
	 * The first display line is already past the desired line.
	 */

	return dlPtr;
    }

    /*
     * The display line containing the desired index is such that the index
     * of the first character of this display line is at or before the
     * desired index, and the index of the first character of the next
     * display line is after the desired index.
     */

    while (TkTextIndexCmp(&dlPtr->index,indexPtr) < 0) {
	dlPtrPrev = dlPtr;
	dlPtr = dlPtr->nextPtr;
	if (dlPtr == NULL) {
	    /*
	     * We're past the last display line, either because the desired
	     * index lies past the visible text, or because the desired index
	     * is on the last display line.
	     */
	    indexPtr2 = dlPtrPrev->index;
	    TkTextIndexForwBytes(textPtr, &indexPtr2, dlPtrPrev->byteCount,
		    &indexPtr2);
	    if (TkTextIndexCmp(&indexPtr2,indexPtr) > 0) {
		/*
		 * The desired index is on the last display line.
		 * --> return this display line.
		 */
		dlPtr = dlPtrPrev;
	    } else {
		/*
		 * The desired index is past the visible text. There is no
		 * display line displaying something at the desired index.
		 * --> return NULL.
		 */
	    }
	    break;
	}
	if (TkTextIndexCmp(&dlPtr->index,indexPtr) > 0) {
	    /*
	     * If we're here then we would normally expect that:
	     *   dlPtrPrev->index  <=  indexPtr  <  dlPtr->index
	     * i.e. we have found the searched display line being dlPtr.
	     * However it is possible that some DLines were unlinked
	     * previously, leading to a situation where going through
	     * the list of display lines skips display lines that did
	     * exist just a moment ago.
	     */
	    indexPtr2 = dlPtrPrev->index;
	    TkTextIndexForwBytes(textPtr, &indexPtr2, dlPtrPrev->byteCount,
		    &indexPtr2);
	    if (TkTextIndexCmp(&indexPtr2,indexPtr) > 0) {
		/*
		 * Confirmed:
		 *   dlPtrPrev->index  <=  indexPtr  <  dlPtr->index
		 * --> return dlPtrPrev.
		 */
		dlPtr = dlPtrPrev;
	    } else {
		/*
		 * The last (rightmost) index shown by dlPtrPrev is still
		 * before the desired index. This may be because there was
		 * previously a display line between dlPtrPrev and dlPtr
		 * and this display line has been unlinked.
		 * --> return dlPtr.
		 */
	    }
	    break;
	}
    }

    return dlPtr;
}

/*
 *----------------------------------------------------------------------
 *
 * IsStartOfNotMergedLine --
 *
 *	This function checks whether the given index is the start of a
 *      logical line that is not merged with the previous logical line
 *      (due to elision of the eol of the previous line).
 *
 * Results:
 *	Returns whether the given index denotes the first index of a
*       logical line not merged with its previous line.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static bool
IsStartOfNotMergedLine(
      const TkText *textPtr,		/* Widget record for text widget. */
      const TkTextIndex *indexPtr)	/* Index to check. */
{
    TkTextIndex indexPtr2;

    if (indexPtr->byteIndex != 0) {
	/*
	 * Not the start of a logical line.
	 */
	return false;
    }

    if (TkTextIndexBackBytes(textPtr, indexPtr, 1, &indexPtr2)) {
	/*
	 * indexPtr is the first index of the text widget.
	 */
	return true;
    }

    if (!TkTextIsElided(textPtr, &indexPtr2, NULL)) {
	/*
	 * The eol of the line just before indexPtr is elided.
	 */
	return true;
    }

    return false;
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextPixelIndex --
 *
 *	Given an (x,y) coordinate on the screen, find the location of the
 *	character closest to that location.
 *
 * Results:
 *	The index at *indexPtr is modified to refer to the character on the
 *	display that is closest to (x,y).
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

void
TkTextPixelIndex(
    TkText *textPtr,		/* Widget record for text widget. */
    int x, int y,		/* Pixel coordinates of point in widget's
				 * window. */
    TkTextIndex *indexPtr,	/* This index gets filled in with the index of
				 * the character nearest to (x,y). */
    bool *nearest)		/* If non-NULL then gets set to 0 if (x,y) is
				 * actually over the returned index, and 1 if
				 * it is just nearby (e.g. if x,y is on the
				 * border of the widget). */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *dlPtr, *validDlPtr;
    bool nearby = false;

    /*
     * Make sure that all of the layout information about what's displayed
     * where on the screen is up-to-date.
     */

    if (dInfoPtr->flags & DINFO_OUT_OF_DATE) {
	UpdateDisplayInfo(textPtr);
    }

    /*
     * If the coordinates are above the top of the window, then adjust them to
     * refer to the upper-right corner of the window. If they're off to one
     * side or the other, then adjust to the closest side.
     */

    if (y < dInfoPtr->y) {
	y = dInfoPtr->y;
	x = dInfoPtr->x;
	nearby = true;
    }
    if (x >= dInfoPtr->maxX) {
	x = dInfoPtr->maxX - 1;
	nearby = true;
    }
    if (x < dInfoPtr->x) {
	x = dInfoPtr->x;
	nearby = true;
    }

    /*
     * Find the display line containing the desired y-coordinate.
     */

    if (dInfoPtr->dLinePtr == NULL) {
	if (nearest != NULL) {
	    *nearest = true;
	}
	*indexPtr = textPtr->topIndex;
	return;
    }
    for (dlPtr = validDlPtr = dInfoPtr->dLinePtr;
	    y >= (dlPtr->y + dlPtr->height);
	    dlPtr = dlPtr->nextPtr) {
	if (dlPtr->chunkPtr != NULL) {
	    validDlPtr = dlPtr;
	}
	if (dlPtr->nextPtr == NULL) {
	    /*
	     * Y-coordinate is off the bottom of the displayed text. Use the
	     * last character on the last line.
	     */

	    x = dInfoPtr->maxX - 1;
	    nearby = true;
	    break;
	}
    }
    if (dlPtr->chunkPtr == NULL) {
	dlPtr = validDlPtr;
    }

    if (nearest != NULL) {
	*nearest = nearby;
    }

    DlineIndexOfX(textPtr, dlPtr, x, indexPtr);
}

/*
 *----------------------------------------------------------------------
 *
 * DlineIndexOfX --
 *
 *	Given an x coordinate in a display line, find the index of the
 *	character closest to that location.
 *
 *	This is effectively the opposite of DlineXOfIndex.
 *
 * Results:
 *	The index at *indexPtr is modified to refer to the character on the
 *	display line that is closest to x.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

/*
 * LineHasRtlChunk --
 *
 *	True if some char chunk of the display line belongs to an RTL string,
 *	in which case the x positions of the chunks need not grow along the
 *	chunk list.
 */

static bool
LineHasRtlChunk(
    const DLine *dlPtr)
{
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    const TkTextDispChunk *chunkPtr;

    for (chunkPtr = dlPtr->chunkPtr; chunkPtr != NULL;
	    chunkPtr = chunkPtr->nextPtr) {
	if (chunkPtr->displayProc == CharDisplayProc
		&& chunkPtr->clientData != NULL
		&& ((const CharInfo *)chunkPtr->clientData)->isRtl) {
	    return true;
	}
    }
#else
    (void)dlPtr;
#endif
    return false;
}

static void
DlineIndexOfX(
    TkText *textPtr,		/* Widget record for text widget. */
    DLine *dlPtr,		/* Display information for this display
				 * line. */
    int x,			/* Pixel x coordinate of point in widget's
				 * window. */
    TkTextIndex *indexPtr)	/* This index gets filled in with the index of
				 * the character nearest to x. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    TkTextDispChunk *chunkPtr;

    /*
     * Scan through the line's chunks to find the one that contains the
     * desired x-coordinate. Before doing this, translate the x-coordinate
     * from the coordinate system of the window to the coordinate system of
     * the line (to take account of x-scrolling).
     */

    *indexPtr = dlPtr->index;
    x = x - dInfoPtr->x + dInfoPtr->curXPixelOffset;
    chunkPtr = dlPtr->chunkPtr;

    if (chunkPtr != NULL && LineHasRtlChunk(dlPtr)) {
	/*
	 * The chunk list is in logical order but the chunks of RTL text lie in
	 * visual order, so x does not grow along the list and the scan below
	 * does not work.  Look for the chunk that covers x anywhere in the
	 * line; off to the left or right of all of them use the chunk at that
	 * edge, with x clamped to it.  For RTL text the left edge is the
	 * logically last character and the right edge the logically first one,
	 * which is what a drag out of the window needs in order to extend the
	 * selection steadily instead of jumping to the other end of the line.
	 */

	TkTextDispChunk *foundPtr = NULL, *leftPtr = NULL, *rightPtr = NULL;
	Tcl_Size offset = 0, foundOffset = 0, leftOffset = 0, rightOffset = 0;

	for (; chunkPtr != NULL; chunkPtr = chunkPtr->nextPtr) {
	    if (chunkPtr->width > 0) {
		if (x >= chunkPtr->x && x < chunkPtr->x + chunkPtr->width) {
		    foundPtr = chunkPtr;
		    foundOffset = offset;
		    break;
		}
		if (leftPtr == NULL || chunkPtr->x < leftPtr->x) {
		    leftPtr = chunkPtr;
		    leftOffset = offset;
		}
		if (rightPtr == NULL || chunkPtr->x + chunkPtr->width
			> rightPtr->x + rightPtr->width) {
		    rightPtr = chunkPtr;
		    rightOffset = offset;
		}
	    }
	    offset += chunkPtr->numBytes;
	}
	if (foundPtr == NULL) {
	    if (leftPtr == NULL) {
		return;
	    }
	    if (x < leftPtr->x) {
		foundPtr = leftPtr;
		foundOffset = leftOffset;
		x = leftPtr->x;
	    } else {
		foundPtr = rightPtr;
		foundOffset = rightOffset;
		x = rightPtr->x + rightPtr->width - 1;
	    }
	}
	if (foundOffset > 0 && TkTextIndexForwBytes(NULL, indexPtr,
		foundOffset, indexPtr)) {
	    TkTextIndexBackChars(NULL, indexPtr, 1, indexPtr, COUNT_INDICES);
	    return;
	}
	if (foundPtr->numBytes > 1) {
	    Tcl_Size m = foundPtr->measureProc(foundPtr, x);

	    indexPtr->byteIndex += m;
	}
	return;
    }

    if (chunkPtr == NULL || x == 0) {
	/*
	 * This may occur if everything is elided, or if we're simply already
	 * at the beginning of the line.
	 */

	return;
    }

    while (x >= (chunkPtr->x + chunkPtr->width)) {
	/*
	 * Note that this forward then backward movement of the index can be
	 * problematic at the end of the buffer (we can't move forward, and
	 * then when we move backward, we do, leading to the wrong position).
	 * Hence when x == 0 we take special action above.
	 */

	if (TkTextIndexForwBytes(NULL,indexPtr,chunkPtr->numBytes,indexPtr)) {
	    /*
	     * We've reached the end of the text.
	     */

	    TkTextIndexBackChars(NULL, indexPtr, 1, indexPtr, COUNT_INDICES);
	    return;
	}
	if (chunkPtr->nextPtr == NULL) {
	    /*
	     * We've reached the end of the display line.
	     */

	    TkTextIndexBackChars(NULL, indexPtr, 1, indexPtr, COUNT_INDICES);
	    return;
	}
	chunkPtr = chunkPtr->nextPtr;
    }

    /*
     * If the chunk has more than one byte in it, ask it which character is at
     * the desired location. In this case we can manipulate
     * 'indexPtr->byteIndex' directly, because we know we're staying inside a
     * single logical line.
     */

    if (chunkPtr->numBytes > 1) {
	Tcl_Size m = chunkPtr->measureProc(chunkPtr, x);

	indexPtr->byteIndex += m;
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextIndexOfX --
 *
 *	Given a logical x coordinate (i.e. distance in pixels from the
 *	beginning of the display line, not taking into account any information
 *	about the window, scrolling etc.) on the display line starting with
 *	the given index, adjust that index to refer to the object under the x
 *	coordinate.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

void
TkTextIndexOfX(
    TkText *textPtr,		/* Widget record for text widget. */
    int x,			/* The x coordinate for which we want the
				 * index. */
    TkTextIndex *indexPtr)	/* Index of display line start, which will be
				 * adjusted to the index under the given x
				 * coordinate. */
{
    DLine *dlPtr = LayoutDLine(textPtr, indexPtr);
    DlineIndexOfX(textPtr, dlPtr, x + textPtr->dInfoPtr->x
		- textPtr->dInfoPtr->curXPixelOffset, indexPtr);
    FreeDLines(textPtr, dlPtr, NULL, DLINE_FREE_TEMP);
}

/*
 *----------------------------------------------------------------------
 *
 * DlineXOfIndex --
 *
 *	Given a relative byte index on a given display line (i.e. the number
 *	of byte indices from the beginning of the given display line), find
 *	the x coordinate of that index within the abstract display line,
 *	without adjusting for the x-scroll state of the line.
 *
 *	This is effectively the opposite of DlineIndexOfX.
 *
 *	NB. The 'byteIndex' is relative to the display line, NOT the logical
 *	line.
 *
 * Results:
 *	The x coordinate.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
DlineXOfIndex(
    TkText *textPtr,		/* Widget record for text widget. */
    DLine *dlPtr,		/* Display information for this display
			 * line. */
    Tcl_Size byteIndex)		/* The byte index for which we want the
			 * coordinate. */
{
    TkTextDispChunk *chunkPtr = dlPtr->chunkPtr;
    int x = 0;

    if (chunkPtr == NULL) {
	return x;
    }
    if (byteIndex == 0) {
	/*
	 * Pure RTL: logical 0 is visually at right edge of the whole RTL run.
	 * The bbox of char 0 is its left edge (one glyph inset), so we must
	 * return origin+unitWidth, not bbox x.
	 */
	if (LineHasRtlChunk(dlPtr) && chunkPtr->bboxProc == CharBboxProc) {
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;
	    if (ciPtr != NULL && ciPtr->baseChunkPtr != NULL
		    && ciPtr->baseChunkPtr->clientData != NULL) {
		BaseCharInfo *bciPtr = (BaseCharInfo *)ciPtr->baseChunkPtr->clientData;
		if (bciPtr->placed) {
		    return bciPtr->originX + bciPtr->unitWidth;
		}
	    }
#endif
	    {
		int y, width, height;
		chunkPtr->bboxProc(textPtr, chunkPtr, 0,
		    dlPtr->y + dlPtr->spaceAbove,
		    dlPtr->height - dlPtr->spaceAbove - dlPtr->spaceBelow,
		    dlPtr->baseline - dlPtr->spaceAbove, &x, &y, &width, &height);
		/* right edge, not left */
		return x + width;
	    }
	}
	return x;
    }

    chunkPtr = dlPtr->chunkPtr;
    while (byteIndex > 0) {
	if (byteIndex < chunkPtr->numBytes) {
	    int y, width, height;
	    int isRtl = 0;
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    if (chunkPtr->displayProc == CharDisplayProc
		    && chunkPtr->clientData != NULL) {
		isRtl = ((CharInfo *)chunkPtr->clientData)->isRtl;
	    }
#endif
	    chunkPtr->bboxProc(textPtr, chunkPtr, byteIndex,
		    dlPtr->y + dlPtr->spaceAbove,
		    dlPtr->height - dlPtr->spaceAbove - dlPtr->spaceBelow,
		    dlPtr->baseline - dlPtr->spaceAbove, &x, &y, &width, &height);
	    if (isRtl) {
		/* insertion point is at right edge of this RTL char */
		x += width;
	    }
	    break;
	}
	byteIndex -= chunkPtr->numBytes;
	if (chunkPtr->nextPtr == NULL || byteIndex == 0) {
	    if (byteIndex == 0 && LineHasRtlChunk(dlPtr)) {
		/* boundary inside RTL run - use visual left edge */
		TkTextDispChunk *next = chunkPtr->nextPtr;
		if (next != NULL) {
		    /* if next chunk is same RTL string, its x is the boundary */
		    x = next->x;
		} else {
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
		    /*
		     * For pure RTL end, we want left edge of whole run.  The
		     * chunk may be an embedded image or window.
		     */

		    CharInfo *ciPtr = (chunkPtr->displayProc == CharDisplayProc)
			    ? (CharInfo *)chunkPtr->clientData : NULL;
		    if (ciPtr && ciPtr->baseChunkPtr && ciPtr->baseChunkPtr->clientData) {
			BaseCharInfo *bciPtr = (BaseCharInfo *)ciPtr->baseChunkPtr->clientData;
			if (bciPtr->placed) {
			    return bciPtr->originX;
			}
		    }
#endif
		    x = chunkPtr->x;
		}
	    } else {
		x = chunkPtr->x + chunkPtr->width;
	    }
	    break;
	}
	chunkPtr = chunkPtr->nextPtr;
    }
    return x;
}


/*
 *----------------------------------------------------------------------
 *
 * TkTextIndexBbox --
 *
 *	Given an index, find the bounding box of the screen area occupied by
 *	the entity (character, window, image) at that index.
 *
 * Results:
 *	Zero is returned if the index is on the screen. -1 means the index is
 *	not on the screen. If the return value is 0, then the bounding box of
 *	the part of the index that's visible on the screen is returned to
 *	*xPtr, *yPtr, *widthPtr, and *heightPtr.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

int
TkTextIndexBbox(
    TkText *textPtr,		/* Widget record for text widget. */
    const TkTextIndex *indexPtr,/* Index whose bounding box is desired. */
    int *xPtr, int *yPtr,	/* Filled with index's upper-left
				 * coordinate. */
    int *widthPtr, int *heightPtr,
				/* Filled in with index's dimensions. */
    int *charWidthPtr,		/* If the 'index' is at the end of a display
				 * line and therefore takes up a very large
				 * width, this is used to return the smaller
				 * width actually desired by the index. */
    int *cursorWidthPtr)	/* Receives the same value as 'charWidthPtr'
				 * except when indexPtr points to a Tab. Then
				 * 'cursorWidthPtr' gets reduced to the width
				 * of a single space. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *dlPtr;
    TkTextDispChunk *chunkPtr;
    Tcl_Size byteCount;
    int dummy;

    if (charWidthPtr == NULL) {
	charWidthPtr = &dummy;
    }

    /*
     * Make sure that all of the screen layout information is up to date.
     */

    if (dInfoPtr->flags & DINFO_OUT_OF_DATE) {
	UpdateDisplayInfo(textPtr);
    }

    /*
     * Find the display line containing the desired index.
     */

    dlPtr = FindDLine(textPtr, dInfoPtr->dLinePtr, indexPtr);

    /*
     * Two cases shall be trapped here because the logic later really
     * needs dlPtr to be the display line containing indexPtr:
     *   1. if no display line contains the desired index (NULL dlPtr)
     *   2. if indexPtr is before the first display line, in which case
     *      dlPtr currently points to the first display line
     */

    if ((dlPtr == NULL) || (TkTextIndexCmp(&dlPtr->index, indexPtr) > 0)) {
	return -1;
    }

    /*
     * Find the chunk within the display line that contains the desired
     * index. The chunks making the display line are skipped up to but not
     * including the one crossing indexPtr. Skipping is done based on
     * a byteCount offset possibly spanning several logical lines in case
     * they are elided.
     */

    byteCount = TkTextIndexCountBytes(textPtr, &dlPtr->index, indexPtr);
    for (chunkPtr = dlPtr->chunkPtr; ; chunkPtr = chunkPtr->nextPtr) {
	if (chunkPtr == NULL) {
	    return -1;
	}
	if (byteCount < chunkPtr->numBytes) {
	    break;
	}
	byteCount -= chunkPtr->numBytes;
    }

    /*
     * Call a chunk-specific function to find the horizontal range of the
     * character within the chunk, then fill in the vertical range. The
     * x-coordinate returned by bboxProc is a coordinate within a line, not a
     * coordinate on the screen. Translate it to reflect horizontal scrolling.
     */

    chunkPtr->bboxProc(textPtr, chunkPtr, byteCount,
	    dlPtr->y + dlPtr->spaceAbove,
	    dlPtr->height - dlPtr->spaceAbove - dlPtr->spaceBelow,
	    dlPtr->baseline - dlPtr->spaceAbove, xPtr, yPtr, widthPtr,
	    heightPtr);
    *xPtr = *xPtr + dInfoPtr->x - dInfoPtr->curXPixelOffset;
    if ((byteCount == chunkPtr->numBytes-1) && (chunkPtr->nextPtr == NULL)) {
	/*
	 * Last character in display line. Give it all the space up to the
	 * line.
	 */

	*charWidthPtr = dInfoPtr->maxX - *xPtr;
	if (*charWidthPtr > textPtr->charWidth) {
	    *charWidthPtr = textPtr->charWidth;
	}
	if (*xPtr > dInfoPtr->maxX) {
	    *xPtr = dInfoPtr->maxX;
	}
	*widthPtr = dInfoPtr->maxX - *xPtr;
    } else {
	*charWidthPtr = *widthPtr;
    }
    if (*widthPtr == 0) {
	/*
	 * With zero width (e.g. elided text) we just need to make sure it is
	 * onscreen, where the '=' case here is ok.
	 */

	if (*xPtr < dInfoPtr->x) {
	    return -1;
	}
    } else {
	if ((*xPtr + *widthPtr) <= dInfoPtr->x) {
	    return -1;
	}
    }
    if ((*xPtr + *widthPtr) > dInfoPtr->maxX) {
	*widthPtr = dInfoPtr->maxX - *xPtr;
	if (*widthPtr <= 0) {
	    return -1;
	}
    }
    if ((*yPtr + *heightPtr) > dInfoPtr->maxY) {
	*heightPtr = dInfoPtr->maxY - *yPtr;
	if (*heightPtr <= 0) {
	    return -1;
	}
    }

    /*
     * For a block cursor on a tab, cursorWidthPtr is the whitespace width.
     */

    if (cursorWidthPtr != NULL) {
	*cursorWidthPtr = *charWidthPtr;
	if (chunkPtr->bboxProc == CharBboxProc) {
	    CharInfo *ciPtr = (CharInfo*)chunkPtr->clientData;
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    BaseCharInfo *bciPtr =
		    (BaseCharInfo*)ciPtr->baseChunkPtr->clientData;
	    char *chars = Tcl_DStringValue(&bciPtr->baseChars);

	    if (chars[ciPtr->baseOffset + byteCount] == '\t')
#else
	    if (ciPtr->chars[byteCount] == '\t')
#endif
	    {
		CharChunkMeasureChars(chunkPtr, " ", 1, 0, 1,
		    0, -1, 0, cursorWidthPtr);
	    }
	}
    }
    return 0;
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextIndexLocale --
 *
 *	Given an index, find the locale of the screen area occupied by
 *	the entity (character, window, image) at that index.
 *
 * Results:
 *	*locale will be filled with the locale.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static const char localeScript[][4] = {
    {'A', 'r', 'a', 'b'},
    {'C', 'a', 'k', 'm'},
    {'C', 'a', 'n', 's'},
    {'C', 'h', 'e', 'r'},
    {'C', 'y', 'r', 'l'},
    {'D', 'e', 'v', 'a'},
    {'E', 'u', 'r', 'o'},
    {'H', 'a', 'n', 's'},
    {'H', 'a', 'n', 't'},
    {'L', 'a', 't', 'n'},
    {'M', 'o', 'n', 'g'},
    {'P', 'l', 'o', 'c'},
    {'T', 'a', 'l', 'e'},
    {'T', 'a', 'l', 'u'},
    {'F', 'f', 'n', 'g'},
    {'T', 'r', 'a', 'd'}
};
static const char localeVariant[][10] = {
    "",
    "adlam",
    "cjknarrow",
    "cyrillic",
    "devangari",
    "euro",
    "iqtelif",
    "latin",
    "modern",
    "tradnl",
    "ploc",
    "ploca",
    "plocm",
    "posix",
    "preeuro",
    "valencia"
};

#define TOUPPER(ch) ((char)((ch) & ~('a' - 'A'))) // Cheap toupper(), knowing isalpha() is true
#define TOLOWER(ch) ((char)((ch) | ('a' - 'A')))  // Cheap tolower(), knowing isalpha() is true
#define ISALPHA(ch) (UCHAR(TOLOWER(ch) - 'a') <= UCHAR('z' - 'a')) // Cheap isalpha()
#define ISDIGIT(ch) (UCHAR((ch) - '0') <= UCHAR('9' - '0')) // Cheap isdigit()

static Tcl_Obj *
GetLocale(
    TCL_UNUSED(void *),
    TCL_UNUSED(Tk_Window),
    char *recordPtr,		/* Pointer to widget record. */
    Tcl_Size internalOffset)		/* Offset within *recordPtr containing the
				 * line value. */
{
    char *locale = recordPtr + internalOffset;
    char buffer[24]; // Max size is 3 + '_' + 3 + '@' + 9 + '\0'= 18 characters;

    strncpy(buffer, locale, 5);
    buffer[5] = 0;
    if ((UCHAR(buffer[2]-'a') <= UCHAR('z' - 'a')) && buffer[4]) {
	/* If locale[2] is a lowercase, insert an underscore '_' */
	buffer[6] = 0;
	buffer[5] = buffer[4];
	buffer[4] = buffer[3];
	buffer[3] = '_';
    }
    char *p = buffer + strlen(buffer);
    if ((signed char)locale[5] < 0) {
	if (locale[3]) {
	    memcpy(p+2, p-3, 3);
	    memcpy(p-2, localeScript[UCHAR(-1-locale[5])], 4);
	} else {
	    *p = '_';
	    memcpy(p+1, localeScript[UCHAR(-1-locale[5])], 4);
	}
	p += 5;
    }
    if ((p > buffer + 4) && ISDIGIT(p[-2])) {
	p[-1] = ('0' - 1) + locale[4]/10; // numeric locale, then locale[4] is a number between 00 and 99.
	*p++ = '0' + locale[4]%10;
    }
    if ((signed char)(locale[5]) > 0) {
	*p++ = '@';
	strcpy(p, localeVariant[UCHAR(locale[5])]);
	p += strlen(p);
    }
    return Tcl_NewStringObj(buffer, p - buffer);
}

static int
SetLocale(
    TCL_UNUSED(void *),
    Tcl_Interp *interp,		/* Current interp; may be used for errors. */
    TCL_UNUSED(Tk_Window),	/* Window for which option is being set. */
    Tcl_Obj **value,		/* Pointer to the pointer to the value object.
				 * We use a pointer to the pointer because we
				 * may need to return a value (NULL). */
    char *recordPtr,		/* Pointer to storage for the widget record. */
    Tcl_Size internalOffset,		/* Offset within *recordPtr at which the
				 * internal value is to be stored. */
    char *oldInternalPtr,	/* Pointer to storage for the old value. */
    int flags)			/* Flags for the option, set Tk_SetOptions. */
{
    char locale[8] = {0, 0, 0, 0, 0, 0, 0, 0};

    if ((flags & TK_OPTION_NULL_OK) && TkObjIsEmpty(*value)) {
	*value = NULL;
    } else {
	const char *str = Tcl_GetString(*value);
	if (ISALPHA(str[0]) && ISALPHA(str[1])) {
	    locale[0] = TOLOWER(str[0]);
	    locale[1] = TOLOWER(str[1]);
	    if (strchr(".@-_", str[2])) {
		locale[2] = 0;
		str += 2;
	    } else if (ISALPHA(str[2]) && strchr(".@-_", str[3])) {
		locale[2] = TOLOWER(str[2]);
		str += 3;
	    } else if (!strncasecmp(str, "POSIX", 6)) {
		locale[1] = 0;
		goto localeC; // 'POSIX' is an alias for 'C'
	    } else if (!strncasecmp(str, "TCL8", 5)) {
		locale[2] = 'l';
		locale[3] = '8';
		goto localeComplete;
	    } else {
		goto wrongLocale;
	    }
	    // Parse second part, after the first '_';
	    if (((str[0] == '_') || (str[0] == '-')) && ISALPHA(str[1]) && ISALPHA(str[2])
		    && ISALPHA(str[3]) && ISALPHA(str[4]) && strchr(".@-_", str[5])) {
		str++;
		while (strncasecmp(str, localeScript[UCHAR(-1-(--locale[5]))], 4)) {
			if (UCHAR(-(locale[5])) >= sizeof(localeScript)/sizeof(localeScript[0])) {
				goto wrongLocale;
			}
		}
		str += 4;
	    }
	    if (((str[0] == '_') || (str[0] == '-')) && ISALPHA(str[1]) && ISALPHA(str[2]) && !ISALPHA(str[3])) {
		if (!locale[2]) {
		    locale[2] = '_';
		}
		str++;
		locale[3] = TOUPPER(*str++);
		locale[4] = TOUPPER(*str++);
	    } else if (((str[0] == '_') || (str[0] == '-')) && ISDIGIT(str[1]) && ISDIGIT(str[2]) && ISDIGIT(str[3])) {
		if (!locale[2]) {
		    locale[2] = '_';
		}
		str++;
		locale[3] = *str++;
		locale[4] = (*str++ - ('0' - 1)) * 10;
		locale[4] += (*str++ - '0');
	    }
	    if (*str == '.') {
		while (!strchr("@", *str)) {
		    str++; // Skip everything, until next '@' or NULL or -/_ followed by non-digit
		    if (((*str == '-') || (*str == '_')) && !ISDIGIT(str[1])) {
			break; /* Handle both "utf-8" and "utf8-posix" as expected */
		    }
		}
	    }
	    if (!locale[5] && ((*str == '@') || (*str == '_') || (*str == '-'))) {
		locale[5] = sizeof(localeVariant)/sizeof(localeVariant[0]) - 1;
		do {
		    if (!strcasecmp(&str[1], localeVariant[UCHAR(locale[5])])) {
			break;
		    }
		} while (--locale[5] != 0);
		if (!locale[5]) {
		    goto wrongLocale;
		}
	    } else if (*str) {
		goto wrongLocale;
	    }
	} else if ((TOUPPER(str[0]) == 'C') && !str[1]) {
	localeC:
	    locale[0] = 'C';
	} else {
	wrongLocale:
	    if (interp) {
		Tcl_AppendResult(interp, "Invalid locale", (char *)NULL);
	    }
	    return TCL_ERROR;
	}
	if (!locale[3]) {
	    /* If there is no region, we cannot distingish between a script and a
	     * 4-character variation. Assume the latter. Only for Euro and Ploc */
	    if (locale[5] == (char)-7) {
		locale[5] = 5; /* Euro */
	    } else if (locale[5] == (char)-12) {
		locale[5] = 10; /* Ploc */
	    }
	}
    localeComplete:
	*value = GetLocale(NULL, NULL, locale, 0);
    }

    if (internalOffset != TCL_INDEX_NONE) {
	char *internalPtr = recordPtr + internalOffset;
	memcpy(oldInternalPtr, internalPtr, sizeof(locale));
	memcpy(internalPtr, locale, sizeof(locale));
    }
    return TCL_OK;
}

static void
RestoreLocale(
    TCL_UNUSED(void *),
    TCL_UNUSED(Tk_Window),
    char *internalPtr,		/* Pointer to storage for value. */
    char *oldInternalPtr)	/* Pointer to old value. */
{
    memcpy(internalPtr, oldInternalPtr, sizeof(char[8]));
}

const Tk_ObjCustomOption TkLocaleOption = {
    "locale",		/* name */
    SetLocale,		/* setProc */
    GetLocale,		/* getProc */
    RestoreLocale,	/* restoreProc */
    NULL,			/* freeProc */
    0
};

Tcl_Obj *
TkTextIndexLocale(
    TkText *textPtr,		/* Widget record for text widget. */
    const TkTextIndex *indexPtr)/* Index whose locale is desired. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *dlPtr;
    TkTextDispChunk *chunkPtr;
    int byteCount;

    /*
     * Make sure that all of the screen layout information is up to date.
     */

    if (dInfoPtr->flags & DINFO_OUT_OF_DATE) {
	UpdateDisplayInfo(textPtr);
    }

    /*
     * Find the display line containing the desired index.
     */

    dlPtr = FindDLine(textPtr, dInfoPtr->dLinePtr, indexPtr);

    /*
     * Two cases shall be trapped here because the logic later really
     * needs dlPtr to be the display line containing indexPtr:
     *   1. if no display line contains the desired index (NULL dlPtr)
     *   2. if indexPtr is before the first display line, in which case
     *      dlPtr currently points to the first display line
     */

    if ((dlPtr == NULL) || (TkTextIndexCmp(&dlPtr->index, indexPtr) > 0)) {
	if (textPtr->locale[0]) {
	    return NULL;
	}
	return GetLocale(NULL, NULL, textPtr->locale, 0);
    }

    /*
     * Find the chunk within the display line that contains the desired
     * index. The chunks making the display line are skipped up to but not
     * including the one crossing indexPtr. Skipping is done based on
     * a byteCount offset possibly spanning several logical lines in case
     * they are elided.
     */

    byteCount = TkTextIndexCountBytes(textPtr, &dlPtr->index, indexPtr);
    for (chunkPtr = dlPtr->chunkPtr; ; chunkPtr = chunkPtr->nextPtr) {
	if (chunkPtr == NULL) {
	    if (textPtr->locale[0]) {
		return NULL;
	    }
	    return GetLocale(NULL, NULL, textPtr->locale, 0);;
	}
	if (byteCount < chunkPtr->numBytes) {
	    break;
	}
	byteCount -= chunkPtr->numBytes;
    }

    if (!chunkPtr->stylePtr->sValuePtr->locale[0]) {
	return NULL;
    }
    return GetLocale(NULL, NULL, chunkPtr->stylePtr->sValuePtr->locale, 0);
}

/*
 *----------------------------------------------------------------------
 *
 * TkTextDLineInfo --
 *
 *	Given an index, return information about the display line containing
 *	that character.
 *
 * Results:
 *	true is returned if the character is on the screen. false means the
 *	character isn't on the screen. If the return value is true, then
 *	information is returned in the variables pointed to by xPtr, yPtr,
 *	widthPtr, heightPtr, and basePtr.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

bool
TkTextDLineInfo(
    TkText *textPtr,		/* Widget record for text widget. */
    const TkTextIndex *indexPtr,/* Index of character whose bounding box is
				 * desired. */
    int *xPtr, int *yPtr,	/* Filled with line's upper-left
				 * coordinate. */
    int *widthPtr, int *heightPtr,
				/* Filled in with line's dimensions. */
    int *basePtr)		/* Filled in with the baseline position,
				 * measured as an offset down from *yPtr. */
{
    TextDInfo *dInfoPtr = textPtr->dInfoPtr;
    DLine *dlPtr;
    int dlx;

    /*
     * Make sure that all of the screen layout information is up to date.
     */

    if (dInfoPtr->flags & DINFO_OUT_OF_DATE) {
	UpdateDisplayInfo(textPtr);
    }

    /*
     * Find the display line containing the desired index.
     */

    dlPtr = FindDLine(textPtr, dInfoPtr->dLinePtr, indexPtr);

    /*
     * Two cases shall be trapped here because the logic later really
     * needs dlPtr to be the display line containing indexPtr:
     *   1. if no display line contains the desired index (NULL dlPtr)
     *   2. if indexPtr is before the first display line, in which case
     *      dlPtr currently points to the first display line
     */

    if ((dlPtr == NULL) || (TkTextIndexCmp(&dlPtr->index, indexPtr) > 0)) {
	return false;
    }

    /*
     * The left edge of the line is the leftmost chunk: BidiReorderChunks
     * may have put the first chunk of the list on the right side of an
     * RTL line, so scanning the chunks for the minimum x is required.
     */

    dlx = 0;
    if (dlPtr->chunkPtr != NULL) {
	TkTextDispChunk *chunkPtr;

	dlx = dlPtr->chunkPtr->x;
	for (chunkPtr = dlPtr->chunkPtr->nextPtr; chunkPtr != NULL;
		chunkPtr = chunkPtr->nextPtr) {
	    if (chunkPtr->x < dlx) {
		dlx = chunkPtr->x;
	    }
	}
    }
    *xPtr = dInfoPtr->x - dInfoPtr->curXPixelOffset + dlx;
    *widthPtr = dlPtr->length - dlx;
    *yPtr = dlPtr->y;
    if ((dlPtr->y + dlPtr->height) > dInfoPtr->maxY) {
	*heightPtr = dInfoPtr->maxY - dlPtr->y;
    } else {
	*heightPtr = dlPtr->height;
    }
    *basePtr = dlPtr->baseline;
    return true;
}

/*
 * Get bounding-box information about an elided chunk.
 */

static void
ElideBboxProc(
    TCL_UNUSED(TkText *),
    TkTextDispChunk *chunkPtr,	/* Chunk containing desired char. */
    TCL_UNUSED(Tcl_Size),		/* Index of desired character within the
				 * chunk. */
    int y,			/* Topmost pixel in area allocated for this
				 * line. */
    TCL_UNUSED(int),	/* Height of line, in pixels. */
    TCL_UNUSED(int),	/* Location of line's baseline, in pixels
				 * measured down from y. */
    int *xPtr, int *yPtr,	/* Gets filled in with coords of character's
				 * upper-left pixel. X-coord is in same
				 * coordinate system as chunkPtr->x. */
    int *widthPtr,		/* Gets filled in with width of character, in
				 * pixels. */
    int *heightPtr)		/* Gets filled in with height of character, in
				 * pixels. */
{

    *xPtr = chunkPtr->x;
    *yPtr = y;
    *widthPtr = *heightPtr = 0;
}

/*
 * Measure an elided chunk.
 */

static Tcl_Size
ElideMeasureProc(
    TCL_UNUSED(TkTextDispChunk *),	/* Chunk containing desired coord. */
    TCL_UNUSED(int))		/* X-coordinate, in same coordinate system as
				 * chunkPtr->x. */
{
    return 0 /*chunkPtr->numBytes - 1*/;
}

/*
 *--------------------------------------------------------------
 *
 * WordBreakIndex --
 *
 *	Find the last word wrap opportunity in the first bytesThatFit bytes of
 *	a chunk: after an ASCII white space character (as before UAX #14,
 *	which has no break before a tab, for instance), or at a UAX #14 line
 *	break which is also a word boundary (with the dictionaries for Thai,
 *	Lao, Khmer and Myanmar).
 *
 *	The breaks are computed by running the dictionary forward-maximum
 *	matching over the whole character stretch that contains the chunk,
 *	starting at the stretch start (the segment after the last non-text
 *	segment, or the start of the line) -- NOT at the start of the chunk's
 *	own segment. The chunk text follows in the same buffer, plus
 *	WORD_BREAK_CONTEXT bytes of following text, since the end of a
 *	segment (a tag boundary, for instance) is no break by itself.
 *	WORD_BREAK_CONTEXT is longer than the longest dictionary word.
 *
 *	This matters because the insertion cursor splits one segment into
 *	two: the chunk after the cursor is then a fragment that starts in
 *	the middle of a word. Running the segmenter from the fragment start
 *	re-segments the rest of the word, so the breaks it reports depend
 *	on where the cursor is -- the text re-wraps as the cursor moves,
 *	on every backend. Starting every call at the same stretch start
 *	gives the same segmentation, and therefore the same breaks, for
 *	every cursor position in the stretch.
 *
 * Results:
 *	The byte offset of the break in the chunk, or -1 if there is none.
 *
 * Side effects:
 *	None.
 *
 *--------------------------------------------------------------
 */

#define WORD_BREAK_CONTEXT 128
#if 0
/*
 * WordBreakNeedsDictionary --
 *
 *	True if s[0..n) contains a character of a script whose word
 *	boundaries need the dictionary segmenter: Thai (0x0E00-0x0E7F),
 *	Lao (0x0E80-0x0EFF), Khmer (0x1780-0x17FF), Myanmar
 *	(0x1000-0x109F).  These scripts have no spaces between words,
 *	and their default UAX #14 class is "complex context", breakable
 *	pretty much anywhere absent dictionary input -- so without
 *	the dictionary, word wrap would break them mid-word.
 *
 *	Every other script gets its word breaks from UAX #14 alone:
 *	ASCII / Latin / quoted English text breaks at spaces, CJK
 *	breaks at (almost) any grapheme boundary, and neither needs
 *	a dictionary lookup.  Calling the dictionary segmenter for
 *	them is pure cost -- and on quote text (curly quotes,
 *	apostrophes, contractions) it is where the hang lives: the
 *	forward-maximum matcher is being run on text it was never
 *	designed for, once per chunk, rescanning from the stretch
 *	start each time, so 8000 chars of quote text turns
 *	superlinear into a hang.
 *
 * Results:
 *	True if the dictionary segmenter is needed for this text.
 *
 * Side effects:
 *	None.
 *
 */

static bool
WordBreakNeedsDictionary(
    const char *s,
    Tcl_Size n)
{
    Tcl_Size pos = 0;

    while (pos < n) {
	unsigned char b = (unsigned char) s[pos];
	int ch;
	Tcl_Size len;

	if (b < 0x80) {
	    pos++;
	    continue;
	}
	len = Tcl_UtfToUniChar(s + pos, &ch);
	if (len <= 0) {
	    pos++;
	    continue;
	}
	if ((ch >= 0x0E00 && ch <= 0x0EFF)
		|| (ch >= 0x1000 && ch <= 0x109F)
		|| (ch >= 0x1780 && ch <= 0x17FF)) {
	    return true;
	}
	pos += len;
    }
    return false;
}

/*
 * WordBreakIndexNoDict --
 *
 *	Word-wrap break for text that needs no dictionary (see
 *	WordBreakNeedsDictionary): the last space / tab / newline at
 *	or before bytesThatFit in this chunk, or -1 if there is none.
 *	No prefix buffer is built and TkGraphemeLastWordWrap is not
 *	called, so this is O(chunk), not O(stretch).  A break is only
 *	reported inside this chunk -- a space in an earlier chunk is
 *	that chunk's break, and a chunk split mid-word by a tag or
 *	the cursor correctly reports -1, exactly as the dictionary
 *	path does for a fragment with no break in it.
 *
 * Results:
 *	Byte offset of the break in the chunk, or -1.
 *
 * Side effects:
 *	None.
 */

static Tcl_Size
WordBreakIndexNoDict(
    TkTextSegment *segPtr,
    Tcl_Size byteOffset,
    Tcl_Size bytesThatFit)
{
    Tcl_Size i, best = -1;
    const char *p = segPtr->body.chars + byteOffset;
    Tcl_Size len = segPtr->size - byteOffset;

    /*
     * End-of-stretch: if this chunk consumes the rest of its segment
     * and nothing text follows -- the next non-empty segment is a
     * mark, image, or window, or there is no next segment at all --
     * then the end of this chunk IS a break, exactly as the
     * dictionary path reports it (its n == cut case).  Without
     * this, the last space inside the chunk wins: e.g. in
     * textDisp-24.22 the chunk "Sample text xxxxxxx yyyyyyy"
     * ends at an embedded window, but NoDict returned the space
     * after "xxxxxxx", so LayoutDLine broke there and "yyyyyyy"
     * spilled onto the window's line (bbox 1.28 at x=82 instead
     * of x=33).  When text does follow, the word continues and
     * the last space below is the right answer, as before.
     */
    if (byteOffset + bytesThatFit >= segPtr->size) {
	TkTextSegment *nextPtr;
	bool nextIsText = false;

	for (nextPtr = segPtr->nextPtr; nextPtr != NULL;
		nextPtr = nextPtr->nextPtr) {
	    if (nextPtr->size != 0) {
		nextIsText = (nextPtr->typePtr == &tkTextCharType);
		break;
	    }
	}
	if (!nextIsText) {
	    return bytesThatFit;
	}
    }

    if (bytesThatFit < len) {
	len = bytesThatFit;
    }

    for (i = 0; i < len; i++) {
	unsigned char c = (unsigned char) p[i];
	if (c == '-' || c == ' ' || (c >= '\t' && c <= '\r')) {
	    best = i + 1;
	}
    }
    return best;
}

#define WORD_BREAK_CONTEXT 128

static Tcl_Size
WordBreakIndex(
    TkTextLine *linePtr,	/* Line containing the chunk, or NULL. */
    TkTextSegment *segPtr,	/* Segment of the chunk. */
    Tcl_Size byteOffset,	/* Offset of the chunk in the segment. */
    Tcl_Size bytesThatFit)	/* Number of bytes of the chunk which fit. */
{
    Tcl_Size want = bytesThatFit + WORD_BREAK_CONTEXT;
    Tcl_Size prefixLen = 0, added = 0, n, cut;
    Tcl_DString text;
    const char *chars;
    Tcl_Size best;

    /*
     * Fast path: only Thai / Lao / Khmer / Myanmar need the
     * dictionary segmenter.  Everything else -- plain ASCII,
     * quoted English, CJK -- gets its breaks from UAX #14 alone
     * (WordBreakIndexNoDict), without building the prefix
     * buffer and without ever calling TkGraphemeLastWordWrap.
     * This is what restores main-like times for plain / quote,
     * and what removes the quote hang: quote text never reaches
     * the dictionary matcher at all.
     *
     * The check scans this chunk only, not the whole stretch:
     * a chunk that itself contains no dictionary-script text
     * cannot gain a dictionary break from the prefix -- the
     * prefix only supplies segmentation context for a break
     * inside this chunk, and a break inside this chunk that
     * depended on dictionary text would have to be at a
     * dictionary-script boundary inside this chunk.  If the
     * chunk is pure ASCII, its only breaks are spaces, which
     * WordBreakIndexNoDict finds.  The one case this does not
     * cover is a dictionary-script word that starts in the
     * prefix and ends in this chunk with no dictionary-script
     * char in this chunk at all -- impossible, since the word
     * itself is dictionary-script text.
     *
     * Mixed text (e.g. Thai + ASCII in one chunk) still takes
     * the dictionary path below, unchanged.  Note the scope is
     * bytesThatFit, not the rest of the segment: scanning the
     * remainder here would reintroduce the same O(remainder)
     * per display line cost in the gate itself (wrap_time.tcl:
     * 81000 chars, no newline).
     */
    if (!WordBreakNeedsDictionary(segPtr->body.chars + byteOffset,
	    bytesThatFit)) {
	return WordBreakIndexNoDict(segPtr, byteOffset, bytesThatFit);
    }

    Tcl_DStringInit(&text);

    if (linePtr != NULL) {
	/*
	 * Find the start of the character stretch containing segPtr: the
	 * segment after the last non-text segment (mark, image, window)
	 * before it, or the first segment of the line. Then copy the
	 * stretch text before the chunk into the buffer as prefix. The
	 * prefix is shaping/segmentation context only; it is subtracted
	 * back out of the result below.
	 */
	TkTextSegment *s, *stretchStart = linePtr->segPtr;
	bool found = false;

	for (s = linePtr->segPtr; s != NULL; s = s->nextPtr) {
	    if (s == segPtr) {
		found = true;
		break;
	    }
	    if (s->size > 0 && s->typePtr != &tkTextCharType) {
		stretchStart = s->nextPtr;
	    }
	}
	if (found) {
	    for (s = stretchStart; s != NULL && s != segPtr; s = s->nextPtr) {
		if (s->size == 0 || s->typePtr != &tkTextCharType) {
		    continue;
		}
		Tcl_DStringAppend(&text, s->body.chars, s->size);
	    }
	    prefixLen = Tcl_DStringLength(&text);
	}
    }

    /*
     * Chunk remainder, then following character segments, up to
     * bytesThatFit + WORD_BREAK_CONTEXT bytes from the chunk start.
     */
    {
	Tcl_Size len = segPtr->size - byteOffset;
	Tcl_Size take = len < want ? len : want;

	Tcl_DStringAppend(&text, segPtr->body.chars + byteOffset, take);
	added = take;
    }
    if (added < want) {
	TkTextSegment *nextPtr;

	for (nextPtr = segPtr->nextPtr;
		nextPtr && added < want; nextPtr = nextPtr->nextPtr) {
	    Tcl_Size size = want - added;

	    if (nextPtr->size == 0) {
		continue;
	    }
	    if (nextPtr->typePtr != &tkTextCharType) {
		break;
	    }
	    Tcl_DStringAppend(&text, nextPtr->body.chars,
		    nextPtr->size < size ? nextPtr->size : size);
	    added += nextPtr->size < size ? nextPtr->size : size;
	}
    }
    n = Tcl_DStringLength(&text);
    cut = prefixLen + bytesThatFit;

    if (n == cut) {
	/*
	 * The chunk ends its stretch, and no text follows (end of line,
	 * image, window...): its end is a break.
	 */
	Tcl_DStringFree(&text);
	return bytesThatFit;
    }

    chars = Tcl_DStringValue(&text);
    best = TkGraphemeLastWordWrap(chars, (size_t)n, (size_t)cut);
    Tcl_DStringFree(&text);
    if (best < 0 || best <= prefixLen) {
	/* The last break is at or before the chunk: none inside it. */
	return -1;
    }
    return best - prefixLen;
}
#endif

static Tcl_Size
WordBreakIndex(
    TkTextLine *linePtr,	/* Line containing the chunk, or NULL. */
    TkTextSegment *segPtr,	/* Segment of the chunk. */
    Tcl_Size byteOffset,	/* Offset of the chunk in the segment. */
    Tcl_Size bytesThatFit)	/* Number of bytes of the chunk which fit. */
{
    Tcl_Size want = bytesThatFit + WORD_BREAK_CONTEXT;
    Tcl_Size prefixLen = 0, added = 0, n, cut;
    Tcl_DString text;
    const char *chars;
    Tcl_Size best;

    Tcl_DStringInit(&text);

    if (linePtr != NULL) {
	/*
	 * Copy up to WORD_BREAK_CONTEXT bytes of preceding character segments
	 * (plus any bytes of segPtr before byteOffset) as segmentation context.
	 */
	TkTextSegment *s, *stretchStart = linePtr->segPtr;
	Tcl_Size totalBefore = byteOffset;
	bool found = false;

	for (s = linePtr->segPtr; s != NULL; s = s->nextPtr) {
	    if (s == segPtr) {
		found = true;
		break;
	    }
	    if (s->size > 0 && s->typePtr != &tkTextCharType) {
		stretchStart = s->nextPtr;
		totalBefore = byteOffset;
	    } else {
		totalBefore += s->size;
	    }
	}
	if (found && totalBefore > 0) {
	    Tcl_Size skip = (totalBefore > WORD_BREAK_CONTEXT)
		    ? (totalBefore - WORD_BREAK_CONTEXT) : 0;

	    for (s = stretchStart; s != NULL && s != segPtr; s = s->nextPtr) {
		if (s->size == 0 || s->typePtr != &tkTextCharType) {
		    continue;
		}
		if (skip >= s->size) {
		    skip -= s->size;
		    continue;
		}
		Tcl_DStringAppend(&text, s->body.chars + skip, s->size - skip);
		skip = 0;
	    }
	    if (byteOffset > skip) {
		Tcl_DStringAppend(&text, segPtr->body.chars + skip,
			byteOffset - skip);
	    }

	    /* Advance past any leading UTF-8 continuation bytes */
	    const unsigned char *p =
		    (const unsigned char *)Tcl_DStringValue(&text);
	    Tcl_Size len = Tcl_DStringLength(&text);
	    Tcl_Size trim = 0;
	    while (trim < len && trim < 3 && (p[trim] & 0xC0) == 0x80) {
		trim++;
	    }
	    if (trim > 0) {
		memmove(Tcl_DStringValue(&text), p + trim, len - trim + 1);
		Tcl_DStringSetLength(&text, len - trim);
	    }
	    prefixLen = Tcl_DStringLength(&text);
	}
    }

    /*
     * Chunk remainder, then following character segments, up to
     * bytesThatFit + WORD_BREAK_CONTEXT bytes from the chunk start.
     */
    {
	Tcl_Size len = segPtr->size - byteOffset;
	Tcl_Size take = len < want ? len : want;

	Tcl_DStringAppend(&text, segPtr->body.chars + byteOffset, take);
	added = take;
    }
    if (added < want) {
	TkTextSegment *nextPtr;

	for (nextPtr = segPtr->nextPtr;
		nextPtr && added < want; nextPtr = nextPtr->nextPtr) {
	    Tcl_Size size = want - added;

	    if (nextPtr->size == 0) {
		continue;
	    }
	    if (nextPtr->typePtr != &tkTextCharType) {
		break;
	    }
	    Tcl_DStringAppend(&text, nextPtr->body.chars,
		    nextPtr->size < size ? nextPtr->size : size);
	    added += nextPtr->size < size ? nextPtr->size : size;
	}
    }
    n = Tcl_DStringLength(&text);
    cut = prefixLen + bytesThatFit;

    if (n == cut) {
	Tcl_DStringFree(&text);
	return bytesThatFit;
    }

    chars = Tcl_DStringValue(&text);
    best = TkGraphemeLastWordWrap(chars, (size_t)n, (size_t)cut);
    Tcl_DStringFree(&text);
    if (best < 0 || best <= prefixLen) {
	return -1;
    }
    return best - prefixLen;
}

/*
 *--------------------------------------------------------------
 *
 * TkTextCharLayoutProc --
 *
 *	This function is the "layoutProc" for character segments.
 *
 * Results:
 *	If there is something to display for the chunk then a non-zero value
 *	is returned and the fields of chunkPtr will be filled in (see the
 *	declaration of TkTextDispChunk in tkText.h for details). If zero is
 *	returned it means that no characters from this chunk fit in the
 *	window. If -1 is returned it means that this segment just doesn't need
 *	to be displayed (never happens for text).
 *
 * Side effects:
 *	Memory is allocated to hold additional information about the chunk.
 *
 *--------------------------------------------------------------
 */

int
TkTextCharLayoutProc(
    TCL_UNUSED(TkText *),	/* Text widget being layed out. */
    TkTextIndex *indexPtr,	/* Index of first character to lay out
				 * (corresponds to segPtr and offset). */
    TkTextSegment *segPtr,	/* Segment being layed out. */
    Tcl_Size byteOffset,	/* Byte offset within segment of first
				 * character to consider. */
    int maxX,			/* Chunk must not occupy pixels at this
				 * position or higher. */
    Tcl_Size maxBytes,		/* Chunk must not include more than this many
				 * characters. */
    int noCharsYet,		/* Non-zero means no characters have been
				 * assigned to this display line yet. */
    TkWrapMode wrapMode,	/* How to handle line wrapping:
				 * TEXT_WRAPMODE_CHAR, TEXT_WRAPMODE_NONE, or
				 * TEXT_WRAPMODE_WORD. */
    TkTextDispChunk *chunkPtr)
				/* Structure to fill in with information about
				 * this chunk. The x field has already been
				 * set by the caller. */
{
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    ThreadSpecificData *tsdPtr = (ThreadSpecificData *)
	    Tcl_GetThreadData(&dataKey, sizeof(ThreadSpecificData));
#endif
    Tk_Font tkfont;
    int nextX;
    Tcl_Size bytesThatFit;
    CharInfo *ciPtr;
    char *p;
    TkTextSegment *nextPtr;
    Tk_FontMetrics fm;
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    Tcl_DString measureString;
    const char *measureLine;
    int lineOffset;
    BaseCharInfo *bciPtr;
    Tcl_DString *baseString;
#endif

    /*
     * Figure out how many characters will fit in the space we've got. Include
     * the next character, even though it won't fit completely, if any of the
     * following is true:
     *	 (a) the chunk contains no characters and the display line contains no
     *	     characters yet (i.e. the line isn't wide enough to hold even a
     *	     single character).
     *	 (b) at least one pixel of the character is visible, we have not
     *	     already exceeded the character limit, and the next character is a
     *	     white space character.
     * In the specific case of 'word' wrapping mode however, include all space
     * characters following the characters that fit in the space we've got,
     * even if no pixel of them is visible.
     */

    p = segPtr->body.chars + byteOffset;
    tkfont = chunkPtr->stylePtr->sValuePtr->tkfont;

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    if (tsdPtr->baseCharChunkPtr == NULL) {
	tsdPtr->baseCharChunkPtr = chunkPtr;
	bciPtr = (BaseCharInfo *)Tcl_Alloc(sizeof(BaseCharInfo));
	baseString = &bciPtr->baseChars;
	Tcl_DStringInit(baseString);
	bciPtr->width = 0;
	bciPtr->placed = false;
	bciPtr->originX = 0;
	bciPtr->unitWidth = 0;

	ciPtr = &bciPtr->ci;
    } else {
	bciPtr = (BaseCharInfo *)tsdPtr->baseCharChunkPtr->clientData;
	ciPtr = (CharInfo *)Tcl_Alloc(sizeof(CharInfo));
	baseString = &bciPtr->baseChars;
    }

    lineOffset = Tcl_DStringLength(baseString);
    (void) Tcl_DStringAppend(baseString,p,maxBytes);

    /*
     * Shaping context for measurement. The font layer shapes the whole
     * buffer it is handed, but only measures the [lineOffset,
     * lineOffset+maxBytes) range of it (the explicit end argument in
     * the CharChunkMeasureChars calls below). baseString at this point
     * holds only the chunks laid out so far on this display line, so
     * measuring against it alone shapes the pre-cursor chunk from a
     * string truncated at the cursor: a Thai syllable cut by the cursor
     * shapes differently truncated than whole, its advances change, and
     * bytesThatFit -- hence the wrap -- moves with the cursor. Appending
     * the rest of the logical line as context (it is context only; the
     * explicit end keeps it out of the measured range) makes the shaping
     * of every chunk independent of where the cursor split the segment.
     * The context is capped: only the rest of the current syllable/word
     * can affect this chunk's advances. It stops at a newline or at a
     * non-text segment, which both break shaping runs anyway. Drawing
     * still uses baseString, which is untouched by this.
     */
    /*
     * Measure in a window, expanding it only if the whole window
     * fits.  Handing the shaper the whole remainder of the segment
     * (maxBytes, up to the rest of an 81000-char segment in
     * wrap_time.tcl) makes it shape the whole remainder to find
     * out that ~71 chars fit, once per display line -- O(N^2)
     * overall, since the font layer shapes the whole buffer it
     * is handed.  The window starts at 1024 chars, far more than
     * fits on any display line at any sane font size, and doubles
     * only while the whole window fits, so the common case shapes
     * ~1024 chars per display line and the pathological case
     * (thousands of zero-width chars that all fit) still gets
     * the exact answer by expanding to maxBytes.
     *
     * The 512-byte shaping context after the window is kept:
     * it is context only, out of the measured range, and it
     * follows the window end (p + measBytes), not the segment
     * end.
     */
    bytesThatFit = 0;
    {
	Tcl_Size measBytes = maxBytes < 1024 ? maxBytes : 1024;

	for (;;) {
	    Tcl_DStringInit(&measureString);
	    Tcl_DStringAppend(&measureString,
			    Tcl_DStringValue(baseString), lineOffset);
	    Tcl_DStringAppend(&measureString, p, measBytes);
	    {
		Tcl_Size contextLeft = 512;
		Tcl_Size rest = segPtr->size - byteOffset - measBytes;

		if (rest > 0) {
		    Tcl_Size take = rest < contextLeft ? rest : contextLeft;
		    const char *nl = memchr(p + measBytes, '\n', (size_t) take);

		    if (nl != NULL) {
			take = (Tcl_Size) (nl - (p + measBytes)) + 1;
		    }
		    Tcl_DStringAppend(&measureString, p + measBytes, take);
		    contextLeft -= take;
		    if (nl != NULL) {
			contextLeft = 0;
		    }
		}
		for (nextPtr = segPtr->nextPtr; nextPtr != NULL && contextLeft > 0;
			nextPtr = nextPtr->nextPtr) {
		    Tcl_Size take;
		    const char *nl;

		    if (nextPtr->size == 0) {
			continue;
		    }
		    if (nextPtr->typePtr != &tkTextCharType) {
			break;
		    }
		    take = nextPtr->size < contextLeft ? nextPtr->size : contextLeft;
		    nl = memchr(nextPtr->body.chars, '\n', (size_t) take);
		    if (nl != NULL) {
			take = (Tcl_Size) (nl - nextPtr->body.chars) + 1;
		    }
		    Tcl_DStringAppend(&measureString, nextPtr->body.chars, take);
		    contextLeft -= take;
		    if (nl != NULL) {
			break;
		    }
		}
	    }
	    measureLine = Tcl_DStringValue(&measureString);

	    chunkPtr->clientData = ciPtr;
	    ciPtr->baseChunkPtr = tsdPtr->baseCharChunkPtr;
	    ciPtr->baseOffset = lineOffset;
	    ciPtr->chars = NULL;
	    ciPtr->numBytes = 0;
	    ciPtr->isRtl = 0;

	    bytesThatFit = CharChunkMeasureChars(chunkPtr, measureLine,
			Tcl_DStringLength(&measureString), lineOffset,
			lineOffset + measBytes, chunkPtr->x, maxX,
			TK_ISOLATE_END, &nextX);
	    if (bytesThatFit < measBytes || measBytes >= maxBytes) {
		break;
		/*
		 * Do NOT free measureString here: the grapheme snap and
		 * the nothing-fits path below still use measureLine and
		 * Tcl_DStringLength(&measureString).  Freeing it first
		 * made those paths measure a freed string (length 0),
		 * so a cluster that fit nothing -- e.g. a ZWJ emoji at
		 * width 2 -- measured 0 bytes, the layout proc returned
		 * 0, the display line advanced 0 bytes, and the caller
		 * looped on the same line forever.  The free at the end
		 * of this function is the one that frees it.
		 */
	    }
	    Tcl_DStringFree(&measureString);
	    measBytes = measBytes * 2 > maxBytes ? maxBytes : measBytes * 2;
	}
    }
#else /* !TK_LAYOUT_WITH_BASE_CHUNKS */
    bytesThatFit = CharChunkMeasureChars(chunkPtr, p, maxBytes, 0, -1,
	    chunkPtr->x, maxX, TK_ISOLATE_END, &nextX);
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */

    /*
     * A font engine may round the measured range up to the end of a shaping
     * cluster which the insertion cursor or a tag boundary splits. Without
     * this limit the chunk is taken for a partial one and the line ends.
     */

    if (bytesThatFit > maxBytes) {
	bytesThatFit = maxBytes;
    }

    /*
     * mojibake integration: CharChunkMeasureChars() and the shaping
     * backend it drives (HarfBuzz/SheenBidi/CoreText/Uniscribe) measure
     * and break in codepoint / shaping-run units, which are not
     * guaranteed to land on Unicode extended grapheme cluster (UAX #29)
     * boundaries -- e.g. a Thai tone mark, a Devanagari/Bengali virama
     * holding two consonants together, a Khmer subscript stack, or an
     * emoji ZWJ sequence can all be split mid-cluster by a purely
     * pixel-driven cutoff. Snap bytesThatFit back to the nearest cluster
     * boundary at or before the measured cutoff so a cluster is never
     * divided between this chunk and the next; mojibake is the only
     * authority consulted for where that boundary is.
     */
    if (bytesThatFit > 0 && bytesThatFit < maxBytes) {
	size_t clusterStart;

	if (mojibake_grapheme_prev(p, (size_t) maxBytes,
		(size_t) bytesThatFit + 1, &clusterStart)
		&& clusterStart < (size_t) bytesThatFit) {
	    bytesThatFit = (Tcl_Size) clusterStart;
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    bytesThatFit = CharChunkMeasureChars(chunkPtr, measureLine,
		    Tcl_DStringLength(&measureString), lineOffset,
		    lineOffset + bytesThatFit, chunkPtr->x,
		    -1, 0, &nextX);
#else /* !TK_LAYOUT_WITH_BASE_CHUNKS */
	    bytesThatFit = CharChunkMeasureChars(chunkPtr, p, bytesThatFit,
		    0, -1, chunkPtr->x, -1, 0, &nextX);
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
	}
    }

    /*
     * Forward-snap the fitted cut past a character that may not
     * start a line. The snap above only moves the cut backward
     * to a cluster boundary; it can still leave the cut exactly
     * before Lao U+0EC6 or Khmer U+17D4. When no allowed break
     * is found later, LayoutDLine falls back to cutting at this
     * chunk's full fitted length, and the next line would start
     * with the repetition sign. Pull the whole cluster onto this line instead:
     * a repetition sign belongs to the preceding word, so it
     * stays with it even if that overflows the width by one
     * cluster. This only changes the fallback cut -- when a
     * real break is found below, breakIndex trims the chunk
     * back to that break anyway.
     */
    if (bytesThatFit > 0 &&
	bytesThatFit < maxBytes &&
	TkGraphemeCannotStartLine(p, (size_t) maxBytes, (size_t) bytesThatFit)) {
	size_t clusterEnd;

	if (mojibake_grapheme_next(p, (size_t) maxBytes,
		(size_t) bytesThatFit, &clusterEnd)
		&& clusterEnd > (size_t) bytesThatFit) {
	    bytesThatFit = (Tcl_Size) clusterEnd;
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    bytesThatFit = CharChunkMeasureChars(chunkPtr, measureLine,
		    Tcl_DStringLength(&measureString), lineOffset,
		    lineOffset + bytesThatFit, chunkPtr->x,
		    -1, 0, &nextX);
#else /* !TK_LAYOUT_WITH_BASE_CHUNKS */
	    bytesThatFit = CharChunkMeasureChars(chunkPtr, p, bytesThatFit,
		    0, -1, chunkPtr->x, -1, 0, &nextX);
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
	}
    }

    if (bytesThatFit + 1 <= maxBytes) {
	if ((bytesThatFit == 0) && (noCharsYet & 1)) {
	    /*
	     * Nothing fits, but this display line has no characters on it
	     * yet, so we must place at least one atomic unit or the line
	     * would never advance. That unit is a full grapheme cluster --
	     * e.g. a base consonant plus its dependent vowel/tone mark, or
	     * a multi-codepoint emoji ZWJ sequence -- not a single
	     * codepoint, so we ask mojibake for the cluster length rather
	     * than calling Tcl_UtfToUniChar() for one codepoint.
	     */
	    Tcl_Size chLen;
	    size_t clusterEnd;

	    if (mojibake_grapheme_next(p, (size_t) maxBytes, 0, &clusterEnd)) {
		chLen = (Tcl_Size) clusterEnd;
	    } else {
		int ch;
		chLen = Tcl_UtfToUniChar(p, &ch);
	    }

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    bytesThatFit = CharChunkMeasureChars(chunkPtr, measureLine,
		    Tcl_DStringLength(&measureString), lineOffset,
		    lineOffset+chLen, chunkPtr->x, -1, 0,
		    &nextX);
#else /* !TK_LAYOUT_WITH_BASE_CHUNKS */
	    bytesThatFit = CharChunkMeasureChars(chunkPtr, p, chLen, 0, -1,
		    chunkPtr->x, -1, 0, &nextX);
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
	}
	if ((nextX < maxX) && ((p[bytesThatFit] == ' ')
		|| (p[bytesThatFit] == '\t'))) {
	    /*
	     * Space characters are funny, in that they are considered to fit
	     * if there is at least one pixel of space left on the line. Just
	     * give the space character whatever space is left.
	     */

	    nextX = maxX;
	    bytesThatFit++;
	}
	if (wrapMode == TEXT_WRAPMODE_WORD) {
	    while (bytesThatFit < maxBytes && p[bytesThatFit] == ' ') {
		/*
		 * Space characters that would go at the beginning of the
		 * next line are allocated to the current line. This gives
		 * the effect of trimming white spaces that would otherwise
		 * be seen at the beginning of wrapped lines.
		 * Note that testing for '\t' is useless here because the
		 * chunk always includes at most one trailing \t, see
		 * LayoutDLine.
		 *
		 * For RTL text the logical layout is reversed: the spaces
		 * that visually trail the run are at the *start* of the
		 * buffer (low byte offsets).  Those are handled in the
		 * break-index scan below, not here.
		 */

		bytesThatFit++;
	    }
	}
	if (p[bytesThatFit] == '\n') {
	    /*
	     * A newline character takes up no space, so if the previous
	     * character fits then so does the newline.
	     */

	    bytesThatFit++;
	}
	if (bytesThatFit == 0) {
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    chunkPtr->clientData = NULL;
	    if (chunkPtr == tsdPtr->baseCharChunkPtr) {
		tsdPtr->baseCharChunkPtr = NULL;
		Tcl_DStringFree(baseString);
	    } else {
		Tcl_DStringSetLength(baseString,lineOffset);
	    }
	    Tcl_Free(ciPtr);
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	    Tcl_DStringFree(&measureString);
#endif
	    return 0;
	}
    }

    Tk_GetFontMetrics(tkfont, &fm);

    /*
     * Fill in the chunk structure and allocate and initialize a CharInfo
     * structure. If the last character is a newline then don't bother to
     * display it.
     */

    chunkPtr->displayProc = CharDisplayProc;
    chunkPtr->undisplayProc = CharUndisplayProc;
    chunkPtr->measureProc = CharMeasureProc;
    chunkPtr->bboxProc = CharBboxProc;
    chunkPtr->numBytes = bytesThatFit;
    chunkPtr->minAscent = fm.ascent + chunkPtr->stylePtr->sValuePtr->offset;
    chunkPtr->minDescent = fm.descent - chunkPtr->stylePtr->sValuePtr->offset;
    chunkPtr->minHeight = 0;
    chunkPtr->width = nextX - chunkPtr->x;
    chunkPtr->breakIndex = -1;

#ifndef TK_LAYOUT_WITH_BASE_CHUNKS
    ciPtr = (CharInfo *)Tcl_Alloc((offsetof(CharInfo, chars) + 1) + bytesThatFit);
    chunkPtr->clientData = ciPtr;
    memcpy(ciPtr->chars, p, bytesThatFit);
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */

    ciPtr->numBytes = bytesThatFit;
    if (p[bytesThatFit - 1] == '\n') {
	ciPtr->numBytes--;
    }

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    /*
     * Detect the bidi direction of this chunk.  We scan the raw storage
     * bytes (p still points to the start of the segment slice) rather than
     * the finalized baseChars string so that the flag is available before
     * FinalizeBaseChunk() is called.
     */
    ciPtr->isRtl = ChunkIsRtl(
	    segPtr->body.chars + byteOffset, ciPtr->numBytes);

    /*
     * Final update for the current base chunk data.
     */

    Tcl_DStringSetLength(baseString,lineOffset+ciPtr->numBytes);
    bciPtr->width = nextX - tsdPtr->baseCharChunkPtr->x;

    /*
     * Finalize the base chunk if this chunk ends in a tab, which definitly
     * breaks the context and needs to be handled on a higher level.
     */

    if (ciPtr->numBytes > 0 && p[ciPtr->numBytes - 1] == '\t') {
	FinalizeBaseChunk(chunkPtr);
    }
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */

    /*
     * Compute a break location. If we're in word wrap mode, a break can occur
     * at UAX #14 line break opportunities (including CJK) plus dictionary
     * word boundaries for Thai/Lao/Khmer/Myanmar.  Finds all line_breaks in
     * the entire remainder (up to maxBytes), and then picks the last
     * opportunity that fits within bytesThatFit.  When using a dictionary the
     * forward max match algorithm may need to look past bytesThatFit to find
     * the line breaks.
     */

    if (wrapMode != TEXT_WRAPMODE_WORD) {
	chunkPtr->breakIndex = chunkPtr->numBytes;
    } else {
	const char *chunkStart = p;
	size_t bFit = (size_t)bytesThatFit;

	{
	    /*
	     * A candidate must be BOTH a raw UAX#14 line-break-class
	     * opportunity AND a genuine word boundary per the dictionary
	     * segmenter (see WordBreakIndex): the default line-break class of
	     * Thai/Lao/Khmer/Myanmar is "complex context", which is breakable
	     * pretty much anywhere absent dictionary input.
	     */
	    Tcl_Size best = WordBreakIndex(indexPtr ? indexPtr->linePtr : NULL,
		    segPtr, byteOffset, bytesThatFit);

	    /* Also handle ASCII space / tab via UAX#14 already includes them,
	     * but keep RTL forward scan for visual trailing separator */
	    if (best == -1) {
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
		if (ciPtr->isRtl) {
		    const char *fwdPtr = chunkStart;
		    const char *chunkEnd = chunkStart + bFit;
		    while (fwdPtr < chunkEnd) {
			int ch4;
			Tcl_Size chLen4 = Tcl_UtfToUniChar(fwdPtr, &ch4);
			if (chLen4 <= 0) break;
			if (ch4 == ' ' || ch4 == '\t') {
			    size_t pos = (size_t)(fwdPtr - chunkStart);
			    size_t cand = pos + (size_t)chLen4;
			    size_t cEnd;
			    if (mojibake_grapheme_next(chunkStart, (size_t)maxBytes, pos, &cEnd) && cEnd == cand) {
				best = (Tcl_Size)cand;
				break;
			    }
			}
			fwdPtr += chLen4;
		    }
		}
#endif
		/*
		 * No genuine UAX#14/dict break opportunity inside the fitting
		 * range. Do NOT invent one here. This chunk may be just one
		 * fragment of a single unbroken word that got split into
		 * several TkTextDispChunks purely because of tag boundaries
		 * (e.g. a single-character tag applied in the middle of a
		 * long word) -- such a fragment must not be reported to
		 * LayoutDLine as a valid word-wrap point, or the line will
		 * wrap in the middle of the word at whatever tag/segment
		 * boundary happens to fall there instead of at the real word
		 * boundary. Leaving best == -1 (and therefore breakIndex ==
		 * -1 below) is correct: LayoutDLine already falls back to
		 * cutting at the last fitted character chunk (breakChunkPtr
		 * == NULL case) when no chunk anywhere on the line ever
		 * records a real break, and that fallback point is already
		 * grapheme-safe thanks to the bytesThatFit snapping above.
		 */
	    }

	    if (best > 0) {
		size_t b = (size_t)best;
		while (b < bFit && chunkStart[b] == ' ') {
		    b++;
		}
		chunkPtr->breakIndex = (Tcl_Size)b;
	    } else {
		/*
		 * No acceptable UAX14+grapheme+dictionary break inside the fit.
		 * Mark this chunk as having no internal break. LayoutDLine will
		 * fall back to the last fitted grapheme boundary.
		 */
		chunkPtr->breakIndex = -1;
	    }
	}

	if (chunkPtr->breakIndex == -1) {
	    if ((bytesThatFit + byteOffset) == segPtr->size) {
		/*
		 * We've exhausted this chunk's own segment with no internal
		 * break opportunity found. Look at what (if anything) comes
		 * next: if it's another char segment, the "word" continues
		 * there and this chunk correctly stays a non-break (-1). But
		 * if the next non-empty segment is a non-text one (mark,
		 * image, window, ...) OR there is no next segment at all --
		 * i.e. this is the tail of the entire line/buffer -- then
		 * nothing can extend this run any further, so the end of
		 * this chunk IS a legitimate break point. Failing to treat
		 * "no next segment" as such caused the final chunk of a line
		 * to be silently discarded by LayoutDLine's "throw away
		 * everything after the last break" trim, corrupting line
		 * heights/counts for the whole buffer.
		 */
		bool nextIsText = false;

		for (nextPtr = segPtr->nextPtr; nextPtr != NULL; nextPtr = nextPtr->nextPtr) {
		    if (nextPtr->size != 0) {
			nextIsText = (nextPtr->typePtr == &tkTextCharType);
			break;
		    }
		}
		if (!nextIsText) {
		    chunkPtr->breakIndex = chunkPtr->numBytes;
		}
	    }
	}
    }
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    Tcl_DStringFree(&measureString);
#endif
    return 1;
}

/*
 *---------------------------------------------------------------------------
 *
 * CharChunkMeasureChars --
 *
 *	Determine the number of characters from a char chunk that will fit in
 *	the given horizontal span.
 *
 *	This is the same as MeasureChars (which see), but in the context of a
 *	char chunk, i.e. on a higher level of abstraction. Use this function
 *	whereever possible instead of plain MeasureChars, so that the right
 *	context is used automatically.
 *
 * Results:
 *	The return value is the number of bytes from the range of start to end
 *	in source that fit in the span given by startX and maxX. *nextXPtr is
 *	filled in with the x-coordinate at which the first character that
 *	didn't fit would be drawn, if it were to be drawn.
 *
 * Side effects:
 *	None.
 *--------------------------------------------------------------
 */

static Tcl_Size
CharChunkMeasureChars(
    TkTextDispChunk *chunkPtr,	/* Chunk from which to measure. */
    const char *chars,		/* Chars to use, instead of the chunk's own.
				 * Used by the layoutproc during chunk setup.
				 * All other callers use NULL. Not
				 * NUL-terminated. */
    Tcl_Size charsLen,		/* Length of the "chars" parameter. */
    Tcl_Size start, Tcl_Size end,		/* The range of chars to measure inside the
				 * chunk (or inside the additional chars). */
    int startX,			/* Starting x coordinate where the measured
				 * span will begin. */
    int maxX,			/* Maximum pixel width of the span. May be -1
				 * for unlimited. */
    int flags,			/* Flags to pass to MeasureChars. */
    int *nextXPtr)		/* The function puts the newly calculated
				 * right border x-position of the span
				 * here. */
{

#ifdef _WIN32	/* MSVC prefers this block - the next block causes hangs. */
    Tk_Font tkfont = chunkPtr->stylePtr->sValuePtr->tkfont;
    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;
    if (ciPtr == NULL) {
	*nextXPtr = startX;
	return 0;
    }

#ifndef TK_LAYOUT_WITH_BASE_CHUNKS
    if (chars == NULL) {
	chars = ciPtr->chars;
	charsLen = ciPtr->numBytes;
    }
    if (end == -1) {
	end = charsLen;
    }

    return MeasureChars(tkfont, chars, charsLen, start, end-start,
			startX, maxX, flags, nextXPtr);
#else /* TK_LAYOUT_WITH_BASE_CHUNKS */
    {
	int xDisplacement;
	int fit, bstart = start, bend = end;

	if (chars == NULL) {
	    if (ciPtr->baseChunkPtr == NULL || ciPtr->baseChunkPtr->clientData == NULL) {
		if (ciPtr->chars == NULL || ciPtr->numBytes == 0) {
		    *nextXPtr = startX;
		    return 0;
		}
		chars = ciPtr->chars;
		charsLen = ciPtr->numBytes;
		if (bend == -1) {
		    bend = charsLen;
		}
		return MeasureChars(tkfont, chars, charsLen, start, bend - start,
				    startX, maxX, flags, nextXPtr);
	    }
	    Tcl_DString *baseChars = &((BaseCharInfo *)
				       ciPtr->baseChunkPtr->clientData)->baseChars;

	    chars = Tcl_DStringValue(baseChars);
	    charsLen = Tcl_DStringLength(baseChars);
	    bstart += ciPtr->baseOffset;
	    if (bend == -1) {
		bend = ciPtr->baseOffset + ciPtr->numBytes;
	    } else {
		bend += ciPtr->baseOffset;
	    }
	} else if (bend == -1) {
	    bend = charsLen;
	}

	if (bstart == ciPtr->baseOffset) {
	    xDisplacement = startX - chunkPtr->x;
	} else {
	    int widthUntilStart = 0;

	    MeasureChars(tkfont, chars, charsLen, 0, bstart,
			 0, -1, 0, &widthUntilStart);
	    xDisplacement = startX - widthUntilStart - BaseOriginX(ciPtr);
	}

	fit = MeasureChars(tkfont, chars, charsLen, 0, bend,
			   BaseOriginX(ciPtr) + xDisplacement, maxX, flags, nextXPtr);

	/*
	 * The Windows backend (Uniscribe) can return a non-monotonic
	 * position when the measured range ends with a control character
	 * such as '\n': the returned right edge may be to the left of the
	 * span start, producing chunks with negative width (e.g. the
	 * newline chunk), which corrupts DLine length and justification.
	 * Clamp to the span start so such characters get zero width.
	 */

	/*
	 * Not for the chunks of an RTL string once they are placed: their x
	 * is a mirrored visual position while nextX is measured from the
	 * left edge of the whole string, so the two are not comparable.
	 */

	if (*nextXPtr < startX && !(ciPtr->isRtl
		&& ((BaseCharInfo *)ciPtr->baseChunkPtr->clientData)->placed)) {
	    *nextXPtr = (ciPtr->numBytes > 0) ? startX + 1 : startX;
	}

	if (fit < bstart) {
	    return 0;
	} else {
	    return fit - bstart;
	}
    }
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
#else /* X11 and macOS. */
    Tk_Font tkfont = chunkPtr->stylePtr->sValuePtr->tkfont;
    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;

#ifndef TK_LAYOUT_WITH_BASE_CHUNKS
    if (chars == NULL) {
	/*
	 * Defensive check: without ciPtr there is nothing to measure.  The
	 * layout proc measures before setting ciPtr, but passes the chars.
	 */

	if (ciPtr == NULL) {
	    *nextXPtr = startX;
	    return 0;
	}
	chars = ciPtr->chars;
	charsLen = ciPtr->numBytes;
    }
    if (end == -1) {
	end = charsLen;
    }

    return MeasureChars(tkfont, chars, charsLen, start, end-start,
			startX, maxX, flags, nextXPtr);
#else /* TK_LAYOUT_WITH_BASE_CHUNKS */
    /*
     * Defensive check: if ciPtr is NULL, we can't measure anything.
     */
    if (ciPtr == NULL) {
	*nextXPtr = startX;
	return 0;
    }

    {
	int xDisplacement;
	int fit, bstart = start, bend = end;

	if (chars == NULL) {
	    /*
	     * Guard against a stale baseChunkPtr (e.g. the base chunk was
	     * freed by CharUndisplayProc but a dependent chunk's ciPtr was
	     * not yet updated).  Fall back to the chunk's own chars.
	     */
	    if (ciPtr->baseChunkPtr == NULL ||
		ciPtr->baseChunkPtr->clientData == NULL) {
		if (ciPtr->chars == NULL || ciPtr->numBytes == 0) {
		    *nextXPtr = startX;
		    return 0;
		}
		chars = ciPtr->chars;
		charsLen = ciPtr->numBytes;
		if (bend == -1) {
		    bend = charsLen;
		}
		return MeasureChars(tkfont, chars, charsLen, start, bend - start,
				    startX, maxX, flags, nextXPtr);
	    }

	    Tcl_DString *baseChars = &((BaseCharInfo *)
				       ciPtr->baseChunkPtr->clientData)->baseChars;

	    chars = Tcl_DStringValue(baseChars);
	    charsLen = Tcl_DStringLength(baseChars);
	    bstart += ciPtr->baseOffset;
	    if (bend == -1) {
		bend = ciPtr->baseOffset + ciPtr->numBytes;
	    } else {
		bend += ciPtr->baseOffset;
	    }
	} else if (bend == -1) {
	    bend = charsLen;
	}

	if (bstart == ciPtr->baseOffset) {
	    xDisplacement = startX - chunkPtr->x;
	} else {
	    int widthUntilStart = 0;

	    MeasureChars(tkfont, chars, charsLen, 0, bstart,
			 0, -1, 0, &widthUntilStart);
	    xDisplacement = startX - widthUntilStart - BaseOriginX(ciPtr);
	}

	fit = MeasureChars(tkfont, chars, charsLen, 0, bend,
			   BaseOriginX(ciPtr) + xDisplacement, maxX, flags, nextXPtr);

	/*
	 * Not for the chunks of an RTL string once they are placed: their x
	 * is a mirrored visual position while nextX is measured from the
	 * left edge of the whole string, so the two are not comparable.
	 */

	if (*nextXPtr < startX && !(ciPtr->isRtl
		&& ((BaseCharInfo *)ciPtr->baseChunkPtr->clientData)->placed)) {
	    *nextXPtr = (ciPtr->numBytes > 0) ? startX + 1 : startX;
	}

	if (fit < bstart) {
	    return 0;
	} else {
	    return fit - bstart;
	}
    }
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
#endif
}

/*
 *--------------------------------------------------------------
 *
 * CharDisplayProc --
 *
 *	This function is called to display a character chunk on the screen or
 *	in an off-screen pixmap.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Graphics are drawn.
 *
 *--------------------------------------------------------------
 */

static void
CharDisplayProc(
    TCL_UNUSED(TkText *),
    TkTextDispChunk *chunkPtr,	/* Chunk that is to be drawn. */
    int x,			/* X-position in dst at which to draw this
				 * chunk (may differ from the x-position in
				 * the chunk because of scrolling). */
    int y,			/* Y-position at which to draw this chunk in
				 * dst. */
    TCL_UNUSED(int),		/* Total height of line. */
    int baseline,		/* Offset of baseline from y. */
    Display *display,		/* Display to use for drawing. */
    Drawable dst,		/* Pixmap or window in which to draw chunk. */
    TCL_UNUSED(int))	/* Y-coordinate in text window that
				 * corresponds to y. */
{
    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;
    const char *string;
    TextStyle *stylePtr;
    StyleValues *sValuePtr;
    Tcl_Size numBytes, offsetBytes;
    int offsetX;
#ifdef TK_DRAW_IN_CONTEXT
    BaseCharInfo *bciPtr;
#endif /* TK_DRAW_IN_CONTEXT */

    if ((x + chunkPtr->width) <= 0) {
	/*
	 * The chunk is off-screen.
	 */

	return;
    }

#ifdef TK_DRAW_IN_CONTEXT
    bciPtr = (BaseCharInfo *)ciPtr->baseChunkPtr->clientData;
    numBytes = Tcl_DStringLength(&bciPtr->baseChars);
    string = Tcl_DStringValue(&bciPtr->baseChars);

#elif defined(TK_LAYOUT_WITH_BASE_CHUNKS)
    if (ciPtr->baseChunkPtr != chunkPtr) {
	/*
	 * Without context drawing only base chunks display their foreground.
	 */

	return;
    }

    numBytes = Tcl_DStringLength(&((BaseCharInfo *) ciPtr)->baseChars);
    string = ciPtr->chars;

#else /* !TK_LAYOUT_WITH_BASE_CHUNKS */
    numBytes = ciPtr->numBytes;
    string = ciPtr->chars;
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */

    stylePtr = chunkPtr->stylePtr;
    sValuePtr = stylePtr->sValuePtr;

    /*
     * If the text sticks out way to the left of the window, skip over the
     * characters that aren't in the visible part of the window. This is
     * essential if x is very negative (such as less than 32K); otherwise
     * overflow problems will occur in servers that use 16-bit arithmetic,
     * like X.
     */

    offsetX = x;
    offsetBytes = 0;
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    /*
     * The leading bytes of an RTL string are at its right end, so they are
     * not the ones that may be off-screen to the left: draw it whole.
     */

    if (x < 0 && !ciPtr->isRtl) {
#else
    if (x < 0) {
#endif
	offsetBytes = CharChunkMeasureChars(chunkPtr, NULL, 0, 0, -1,
		x, 0, 0, &offsetX);
    }

    /*
     * Draw the text, underline, and overstrike for this chunk.
     */

    if (!sValuePtr->elide && (numBytes > offsetBytes)
	    && (stylePtr->fgGC != NULL)) {
#ifdef TK_DRAW_IN_CONTEXT
	int start = ciPtr->baseOffset + offsetBytes;
	int len = ciPtr->numBytes - offsetBytes;
	int xDisplacement = x - chunkPtr->x;

/*
     * No snapping here.  CharDisplayProc hands the backend the whole
     * base string plus this chunk's [start, start+len) range, and the
     * backend must shape the whole string once and draw only the
     * glyphs whose cluster falls in that range, at their shaped
     * offsets from BaseOriginX.  Snapping the range to cluster
     * boundaries in this function changes what the backend is asked
     * to draw every time the cursor moves a chunk boundary across a
     * cluster, and it cannot fix a backend that shapes only the
     * range it is given: that backend will still reshape the
     * straddling cluster on its own.  The double-draw / jumping for
     * a split cluster has to be fixed where the shaping happens,
     * in tkWaylandFont.c, not by rewriting the range here.
     */
	if ((len > 0) && (string[start + len - 1] == '\t')) {
	    len--;
	}
	if (len <= 0) {
	    return;
	}

	Tk_DrawCharsInContext(display, dst, stylePtr->fgGC, sValuePtr->tkfont,
		string, numBytes, start, len,
		BaseOriginX(ciPtr) + xDisplacement,
		y + baseline - sValuePtr->offset);

	if (sValuePtr->underline) {
	    Tk_UnderlineCharsInContext(display, dst, stylePtr->ulGC,
		    sValuePtr->tkfont, string, numBytes,
		    BaseOriginX(ciPtr) + xDisplacement,
		    y + baseline - sValuePtr->offset,
		    start, start+len);
	}
	if (sValuePtr->overstrike) {
	    Tk_FontMetrics fm;

	    Tk_GetFontMetrics(sValuePtr->tkfont, &fm);
	    Tk_UnderlineCharsInContext(display, dst, stylePtr->ovGC,
		    sValuePtr->tkfont, string, numBytes,
		    BaseOriginX(ciPtr) + xDisplacement,
		    y + baseline - sValuePtr->offset
			    - fm.descent - (fm.ascent * 3) / 10,
		    start, start+len);
	}
#else /* !TK_DRAW_IN_CONTEXT */
	string += offsetBytes;
	numBytes -= offsetBytes;

	if ((numBytes > 0) && (string[numBytes - 1] == '\t')) {
	    numBytes--;
	}
	Tk_DrawChars(display, dst, stylePtr->fgGC, sValuePtr->tkfont, string,
		numBytes, offsetX, y + baseline - sValuePtr->offset);
	if (sValuePtr->underline) {
	    Tk_UnderlineChars(display, dst, stylePtr->ulGC, sValuePtr->tkfont,
		    string, offsetX,
		    y + baseline - sValuePtr->offset,
		    0, numBytes);

	}
	if (sValuePtr->overstrike) {
	    Tk_FontMetrics fm;

	    Tk_GetFontMetrics(sValuePtr->tkfont, &fm);
	    Tk_UnderlineChars(display, dst, stylePtr->ovGC, sValuePtr->tkfont,
		    string, offsetX,
		    y + baseline - sValuePtr->offset
			    - fm.descent - (fm.ascent * 3) / 10,
		    0, numBytes);
	}
#endif /* TK_DRAW_IN_CONTEXT */
    }
}

/*
 *--------------------------------------------------------------
 *
 * CharUndisplayProc --
 *
 *	This function is called when a character chunk is no longer going to
 *	be displayed. It frees up resources that were allocated to display the
 *	chunk.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Memory and other resources get freed.
 *
 *--------------------------------------------------------------
 */

static void
CharUndisplayProc(
    TCL_UNUSED(TkText *),	/* Overall information about text widget. */
    TkTextDispChunk *chunkPtr)	/* Chunk that is about to be freed. */
{

#ifdef _WIN32	/* MSVC prefers this block - the next block causes hangs. */
    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;

    if (ciPtr) {
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	if (chunkPtr == ciPtr->baseChunkPtr) {
	    /*
	     * Basechunks are undisplayed first, when DLines are freed or
	     * partially freed, so this makes sure we don't access their data
	     * any more.
	     */

	    FreeBaseChunk(chunkPtr);
	} else if (ciPtr->baseChunkPtr != NULL) {
	    /*
	     * When other char chunks are undisplayed, drop their characters
	     * from the base chunk. This usually happens, when they are last
	     * in a line and need to be re-layed out.
	     */

	    RemoveFromBaseChunk(chunkPtr);
	}

	ciPtr->baseChunkPtr = NULL;
	ciPtr->chars = NULL;
	ciPtr->numBytes = 0;
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */

	Tcl_Free(ciPtr);
	chunkPtr->clientData = NULL;
    }
#else /* X11 and macOS. */
    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;

    if (ciPtr == NULL) {
	return;
    }

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    /*
     * Each chunk owns its CharInfo: that of a base chunk is the BaseCharInfo,
     * freed once the dependent chunks are detached from it.
     */
    if (chunkPtr == ciPtr->baseChunkPtr) {
	/*
	 * This is a base chunk being removed.
	 * First disconnect all dependent chunks from this base.
	 */
	FreeBaseChunk(chunkPtr);

	/*
	 * Now safe to clear and free the CharInfo since no other
	 * chunks reference it.
	 */
	ciPtr->baseChunkPtr = NULL;
	ciPtr->chars = NULL;
	ciPtr->numBytes = 0;

	Tcl_Free(ciPtr);
	chunkPtr->clientData = NULL;

    } else {
	/*
	 * A dependent chunk: drop its characters from the base chunk if it is
	 * still connected.
	 */
	if (ciPtr->baseChunkPtr != NULL) {
	    RemoveFromBaseChunk(chunkPtr);
	}
	Tcl_Free(ciPtr);
	chunkPtr->clientData = NULL;
    }
#else
    /*
     * Without TK_LAYOUT_WITH_BASE_CHUNKS, each chunk owns its own CharInfo.
     */
    Tcl_Free(ciPtr);
    chunkPtr->clientData = NULL;
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
#endif
}

/*
 *--------------------------------------------------------------
 *
 * CharMeasureProc --
 *
 *	This function is called to determine which character in a character
 *	chunk lies over a given x-coordinate.
 *
 * Results:
 *	The return value is the index *within the chunk* of the character that
 *	covers the position given by "x".
 *
 * Side effects:
 *	None.
 *
 *--------------------------------------------------------------
 */

static Tcl_Size
CharMeasureProc(
    TkTextDispChunk *chunkPtr,	/* Chunk containing desired coord. */
    int x)			/* X-coordinate, in same coordinate system as
				 * chunkPtr->x. */
{
    int endX;
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;

    if (ciPtr->isRtl) {
	/*
	 * The font draws an RTL string with its first logical byte at the
	 * right end and its last logical byte at the left end of the string's
	 * extent [originX, originX + unitWidth]; this extent is that of the
	 * whole string (all chunks of the base chunk), not of this chunk.
	 * CharChunkMeasureChars measures from the string start in logical
	 * order, in a frame whose origin is originX, so mirror x around the
	 * centre of the string's extent:
	 *
	 *   x' = originX + (originX + unitWidth - x)
	 */
	const BaseCharInfo *bciPtr = (const BaseCharInfo *)
		ciPtr->baseChunkPtr->clientData;
	int origin = BaseOriginX(ciPtr);
	int unitWidth = (bciPtr != NULL && bciPtr->placed) ?
		bciPtr->unitWidth : chunkPtr->width;
	int mirroredX = 2 * origin + unitWidth - x;
	Tcl_Size n = CharChunkMeasureChars(chunkPtr, NULL, 0, 0,
		chunkPtr->numBytes-1, chunkPtr->x, mirroredX, 0, &endX);

	if (n > 0 && bciPtr != NULL) {
	    /*
	     * The backends report at least one character/cluster even when
	     * it does not fit in the span.  If the span [originX, mirroredX)
	     * does not reach past the end of the first logical character of
	     * this chunk, no character of the chunk really fits in it: the
	     * click was inside the first (visually rightmost) glyph of the
	     * chunk, and the character covering the position is character 0,
	     * not character 1.  Without this the caret at the start of an RTL
	     * cluster could never be placed at the right margin by clicking,
	     * on any platform and for any right-to-left script.
	     *
	     * Both sides of the comparison must be absolute positions in the
	     * frame of the whole string (origin = left edge of the string):
	     * mirroredX is one, so the end of the first character must be
	     * measured as one too, over a whole character (cluster), not a
	     * single byte, and without subtracting the origin.  Measuring one
	     * byte of a multi-byte character yields no usable width, and
	     * treating the result as a width (instead of an absolute x) breaks
	     * for chunks that do not start at the left edge of the string,
	     * e.g. in a right-justified block.
	     */

	    const char *chars = Tcl_DStringValue(&bciPtr->baseChars)
		    + ciPtr->baseOffset;
	    Tcl_Size firstLen = Tcl_UtfNext(chars) - chars;
	    size_t clusterEnd;
	    int firstEndX = 0;

	    if (mojibake_grapheme_next(chars, (size_t) ciPtr->numBytes, 0,
		    &clusterEnd) && clusterEnd > 0) {
		firstLen = (Tcl_Size) clusterEnd;
	    }
	    if (firstLen >= ciPtr->numBytes) {
		/* The chunk holds a single character: only index 0 exists. */
		n = 0;
	    } else {
		CharChunkMeasureChars(chunkPtr, NULL, 0, 0, firstLen,
			chunkPtr->x, -1, 0, &firstEndX);
		if (mirroredX < firstEndX) {
		    n = 0;
		}
	    }
	}

	return n; /* CHAR OFFSET */
    }
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */

    {
	Tcl_Size n = CharChunkMeasureChars(chunkPtr, NULL, 0, 0,
		chunkPtr->numBytes-1, chunkPtr->x, x, 0, &endX);

	/*
	 * The last byte was left out, but a font engine may round the range
	 * up to a whole cluster. The answer must still be inside the chunk.
	 */

	if (n >= chunkPtr->numBytes) {
	    const char *chars =
		    ((CharInfo *) chunkPtr->clientData)->chars;

	    n = Tcl_UtfPrev(chars + chunkPtr->numBytes, chars) - chars;
	}
	return n; /* CHAR OFFSET */
    }
}

/*
 *--------------------------------------------------------------
 *
 * CharBboxProc --
 *
 *	This function is called to compute the bounding box of the area
 *	occupied by a single character.
 *
 * Results:
 *	There is no return value. *xPtr and *yPtr are filled in with the
 *	coordinates of the upper left corner of the character, and *widthPtr
 *	and *heightPtr are filled in with the dimensions of the character in
 *	pixels. Note: not all of the returned bbox is necessarily visible on
 *	the screen (the rightmost part might be off-screen to the right, and
 *	the bottommost part might be off-screen to the bottom).
 *
 * Side effects:
 *	None.
 *
 *--------------------------------------------------------------
 */

static void
CharBboxProc(
    TCL_UNUSED(TkText *),
    TkTextDispChunk *chunkPtr,	/* Chunk containing desired char. */
    Tcl_Size byteIndex,		/* Byte offset of desired character within the chunk. */
    int y,			/* Topmost pixel in area allocated for this line. */
    TCL_UNUSED(int),	/* Height of line, in pixels. */
    int baseline,		/* Location of line's baseline. */
    int *xPtr, int *yPtr,	/* Gets filled with coords of character's upper-left pixel. */
    int *widthPtr,		/* Gets filled with width of character. */
    int *heightPtr)		/* Gets filled with height of character. */
{
    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;
    int maxX = chunkPtr->x + chunkPtr->width;
    Tcl_Size nextIndex;

    if (ciPtr == NULL || byteIndex < 0) {
	byteIndex = 0;
    } else if (byteIndex > ciPtr->numBytes) {
	byteIndex = ciPtr->numBytes;
    }

    *yPtr = y + baseline - chunkPtr->minAscent;
    *heightPtr = chunkPtr->minAscent + chunkPtr->minDescent;

    /*
     * Byte offset of the next character: the character at byteIndex can
     * be longer than one byte.
     */

    nextIndex = byteIndex;
    if (ciPtr != NULL && byteIndex < ciPtr->numBytes) {
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	const char *chars = Tcl_DStringValue(&((BaseCharInfo *)
		ciPtr->baseChunkPtr->clientData)->baseChars) + ciPtr->baseOffset;
#else
	const char *chars = ciPtr->chars;
#endif

	nextIndex = Tcl_UtfNext(chars + byteIndex) - chars;
	if (nextIndex > ciPtr->numBytes) {
	    nextIndex = ciPtr->numBytes;
	}
    }

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
    if (ciPtr->isRtl) {
	/*
	 * RTL: with base chunks the measurement is anchored at the start of
	 * the whole string (see CharChunkMeasureChars), so xStart and xEnd
	 * are cumulative from originX.  The string occupies the extent
	 * [originX, originX + unitWidth] with its first logical byte at the
	 * right end, so a byte range [a, b) lies at
	 *
	 *   [originX + unitWidth - b, originX + unitWidth - a]
	 *
	 * (b and a being the measured advances).  This holds however the
	 * string is split into chunks by tags (the "sel" tag included), which
	 * is what keeps the highlight and the glyphs together.
	 */
	int xEnd, xStart;
	const BaseCharInfo *bciPtr = (const BaseCharInfo *)
		ciPtr->baseChunkPtr->clientData;
	int origin = BaseOriginX(ciPtr);
	int unitWidth = (bciPtr != NULL && bciPtr->placed) ?
		bciPtr->unitWidth : chunkPtr->width;

	CharChunkMeasureChars(chunkPtr, NULL, 0, 0, nextIndex,
		chunkPtr->x, -1, 0, &xEnd);
	CharChunkMeasureChars(chunkPtr, NULL, 0, 0, byteIndex,
		chunkPtr->x, -1, 0, &xStart);

	*xPtr = 2 * origin + unitWidth - xEnd;
	*widthPtr = xEnd - xStart;
	if (*widthPtr < 0) {
	    *widthPtr = 0;
	}
    } else
#endif /* TK_LAYOUT_WITH_BASE_CHUNKS */
    {
	/* LTR */
	CharChunkMeasureChars(chunkPtr, NULL, 0, 0, byteIndex,
		chunkPtr->x, -1, 0, xPtr);

	if (byteIndex >= ciPtr->numBytes) {
	    *widthPtr = maxX - *xPtr;
	} else {
	    int x2;
	    CharChunkMeasureChars(chunkPtr, NULL, 0, byteIndex, nextIndex,
		    *xPtr, -1, 0, &x2);
	    *widthPtr = (x2 > maxX) ? maxX - *xPtr : x2 - *xPtr;
	}
    }

    /* Zero-width fallback (common with elision / bidi). */
    if (*widthPtr == 0 && ciPtr->numBytes > 0) {
	*widthPtr = 1;  /* minimal visible width for cursor/selection */
    }
}

/*
 *----------------------------------------------------------------------
 *
 * AdjustForTab --
 *
 *	This function is called to move a series of chunks right in order to
 *	align them with a tab stop.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The width of chunkPtr gets adjusted so that it absorbs the extra space
 *	due to the tab. The x locations in all the chunks after chunkPtr are
 *	adjusted rightward to align with the tab stop given by tabArrayPtr and
 *	index.
 *
 *----------------------------------------------------------------------
 */

static void
AdjustForTab(
    TkText *textPtr,		/* Information about the text widget as a
				 * whole. */
    TkTextTabArray *tabArrayPtr,/* Information about the tab stops that apply
				 * to this line. May be NULL to indicate
				 * default tabbing (every 8 chars). */
    int index,			/* Index of current tab stop. */
    TkTextDispChunk *chunkPtr)	/* Chunk whose last character is the tab; the
				 * following chunks contain information to be
				 * shifted right. */
{
    int x, desired, delta, width;
    bool gotDigit;
    Tcl_Size i, decimal;
    TkTextDispChunk *chunkPtr2, *decimalChunkPtr;
    CharInfo *ciPtr;
    int tabX, spaceWidth;
    const char *p;
    TkTextTabAlign alignment;

    if (chunkPtr->nextPtr == NULL) {
	/*
	 * Nothing after the actual tab; just return.
	 */

	return;
    }

    x = chunkPtr->nextPtr->x;

    /*
     * If no tab information has been given, assuming tab stops are at 8
     * average-sized characters. Still ensure we respect the tabular versus
     * wordprocessor tab style.
     */

    if ((tabArrayPtr == NULL) || (tabArrayPtr->numTabs == 0)) {
	/*
	 * No tab information has been given, so use the default
	 * interpretation of tabs.
	 */

	if (textPtr->tabStyle == TK_TEXT_TABSTYLE_TABULAR) {
	    int tabWidth = Tk_TextWidth(textPtr->tkfont, "0", 1) * 8;
	    if (tabWidth == 0) {
		tabWidth = 1;
	    }

	    desired = tabWidth * (index + 1);
	} else {
	    desired = NextTabStop(textPtr->tkfont, x, 0);
	}

	goto update;
    }

    if (index < tabArrayPtr->numTabs) {
	alignment = tabArrayPtr->tabs[index].alignment;
	tabX = tabArrayPtr->tabs[index].location;
    } else {
	/*
	 * Ran out of tab stops; compute a tab position by extrapolating from
	 * the last two tab positions.
	 */

	tabX = (int) (tabArrayPtr->lastTab +
		(index + 1 - tabArrayPtr->numTabs)*tabArrayPtr->tabIncrement +
		0.5);
	alignment = tabArrayPtr->tabs[tabArrayPtr->numTabs-1].alignment;
    }

    if (alignment == LEFT) {
	desired = tabX;
	goto update;
    }

    if ((alignment == CENTER) || (alignment == RIGHT)) {
	/*
	 * Compute the width of all the information in the tab group, then use
	 * it to pick a desired location.
	 */

	width = 0;
	for (chunkPtr2 = chunkPtr->nextPtr; chunkPtr2 != NULL;
		chunkPtr2 = chunkPtr2->nextPtr) {
	    width += chunkPtr2->width;
	}
	if (alignment == CENTER) {
	    desired = tabX - width/2;
	} else {
	    desired = tabX - width;
	}
	goto update;
    }

    /*
     * Must be numeric alignment. Search through the text to be tabbed,
     * looking for the last , or . before the first character that isn't a
     * number, comma, period, or sign.
     */

    decimalChunkPtr = NULL;
    decimal = 0;
    gotDigit = false;
    for (chunkPtr2 = chunkPtr->nextPtr; chunkPtr2 != NULL;
	    chunkPtr2 = chunkPtr2->nextPtr) {
	if (chunkPtr2->displayProc != CharDisplayProc) {
	    continue;
	}
	ciPtr = (CharInfo *)chunkPtr2->clientData;
	if (ciPtr == NULL) {
	    continue;
	}
#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
	if (ciPtr->chars == NULL) {
	    if (ciPtr->baseChunkPtr && ciPtr->baseChunkPtr->clientData) {
		BaseCharInfo *bciTmp = (BaseCharInfo *)ciPtr->baseChunkPtr->clientData;
		const char *bv = Tcl_DStringValue(&bciTmp->baseChars);
		if (bv) {
		    ciPtr->chars = bv + ciPtr->baseOffset;
		} else {
		    continue;
		}
	    } else {
		continue;
	    }
	}
#endif
	for (p = ciPtr->chars, i = 0; i < ciPtr->numBytes; p++, i++) {
	    if (isdigit(UCHAR(*p))) {
		gotDigit = true;
	    } else if ((*p == '.') || (*p == ',')) {
		decimal = p-ciPtr->chars;
		decimalChunkPtr = chunkPtr2;
	    } else if (gotDigit) {
		if (decimalChunkPtr == NULL) {
		    decimal = p-ciPtr->chars;
		    decimalChunkPtr = chunkPtr2;
		}
		goto endOfNumber;
	    }
	}
    }

  endOfNumber:
    if (decimalChunkPtr != NULL) {
	int curX;

	ciPtr = (CharInfo *)decimalChunkPtr->clientData;
	CharChunkMeasureChars(decimalChunkPtr, NULL, 0, 0, decimal,
		decimalChunkPtr->x, -1, 0, &curX);
	desired = tabX - (curX - x);
	goto update;
    }

    /*
     * There wasn't a decimal point. Right justify the text.
     */

    width = 0;
    for (chunkPtr2 = chunkPtr->nextPtr; chunkPtr2 != NULL;
	    chunkPtr2 = chunkPtr2->nextPtr) {
	width += chunkPtr2->width;
    }
    desired = tabX - width;

    /*
     * Shift all of the chunks to the right so that the left edge is at the
     * desired location, then expand the chunk containing the tab. Be sure
     * that the tab occupies at least the width of a space character.
     */

  update:
    delta = desired - x;
    MeasureChars(textPtr->tkfont, " ", 1, 0, 1, 0, -1, 0, &spaceWidth);
    if (delta < spaceWidth) {
	delta = spaceWidth;
    }
    for (chunkPtr2 = chunkPtr->nextPtr; chunkPtr2 != NULL;
	    chunkPtr2 = chunkPtr2->nextPtr) {
	chunkPtr2->x += delta;
    }
    chunkPtr->width += delta;
}

/*
 *----------------------------------------------------------------------
 *
 * SizeOfTab --
 *
 *	This returns an estimate of the amount of white space that will be
 *	consumed by a tab.
 *
 * Results:
 *	The return value is the minimum number of pixels that will be occupied
 *	by the next tab of tabArrayPtr, assuming that the current position on
 *	the line is x and the end of the line is maxX. The 'next tab' is
 *	determined by a combination of the current position (x) which it must
 *	be equal to or beyond, and the tab count in indexPtr.
 *
 *	For numeric tabs, this is a conservative estimate. The return value is
 *	always >= 0.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
SizeOfTab(
    TkText *textPtr,		/* Information about the text widget as a
				 * whole. */
    TkTextTabStyle tabStyle,	/* One of TK_TEXT_TABSTYLE_TABULAR
				 * or TK_TEXT_TABSTYLE_WORDPROCESSOR. */
    TkTextTabArray *tabArrayPtr,/* Information about the tab stops that apply
				 * to this line. NULL means use default
				 * tabbing (every 8 chars.) */
    int *indexPtr,		/* Contains index of previous tab stop, will
				 * be updated to reflect the number of stops
				 * used. */
    int x,			/* Current x-location in line. */
    int maxX)			/* X-location of pixel just past the right
				 * edge of the line. */
{
    int tabX, result, index, spaceWidth, tabWidth;
    TkTextTabAlign alignment;

    index = *indexPtr;

    if ((tabArrayPtr == NULL) || (tabArrayPtr->numTabs == 0)) {
	/*
	 * We're using a default tab spacing of 8 characters.
	 */

	tabWidth = Tk_TextWidth(textPtr->tkfont, "0", 1) * 8;
	if (tabWidth == 0) {
	    tabWidth = 1;
	}
    } else {
	tabWidth = 0;		/* Avoid compiler error. */
    }

    do {
	/*
	 * We were given the count before this tab, so increment it first.
	 */

	index++;

	if ((tabArrayPtr == NULL) || (tabArrayPtr->numTabs == 0)) {
	    /*
	     * We're using a default tab spacing calculated above.
	     */

	    tabX = tabWidth * (index + 1);
	    alignment = LEFT;
	} else if (index < tabArrayPtr->numTabs) {
	    tabX = tabArrayPtr->tabs[index].location;
	    alignment = tabArrayPtr->tabs[index].alignment;
	} else {
	    /*
	     * Ran out of tab stops; compute a tab position by extrapolating.
	     */

	    tabX = (int) (tabArrayPtr->lastTab
		    + (index + 1 - tabArrayPtr->numTabs)
		    * tabArrayPtr->tabIncrement + 0.5);
	    alignment = tabArrayPtr->tabs[tabArrayPtr->numTabs-1].alignment;
	}

	/*
	 * If this tab stop is before the current x position, then we have two
	 * cases:
	 *
	 * With 'wordprocessor' style tabs, we must obviously continue until
	 * we reach the text tab stop.
	 *
	 * With 'tabular' style tabs, we always use the index'th tab stop.
	 */
    } while (tabX <= x && (tabStyle == TK_TEXT_TABSTYLE_WORDPROCESSOR));

    /*
     * Inform our caller of how many tab stops we've used up.
     */

    *indexPtr = index;

    if (alignment == CENTER) {
	/*
	 * Be very careful in the arithmetic below, because maxX may be the
	 * largest positive number: watch out for integer overflow.
	 */

	if ((maxX-tabX) < (tabX - x)) {
	    result = (maxX - x) - 2*(maxX - tabX);
	} else {
	    result = 0;
	}
	goto done;
    }
    if (alignment == RIGHT) {
	result = 0;
	goto done;
    }

    /*
     * Note: this treats NUMERIC alignment the same as LEFT alignment, which
     * is somewhat conservative. However, it's pretty tricky at this point to
     * figure out exactly where the damn decimal point will be.
     */

    if (tabX > x) {
	result = tabX - x;
    } else {
	result = 0;
    }

  done:
    MeasureChars(textPtr->tkfont, " ", 1, 0, 1, 0, -1, 0, &spaceWidth);
    if (result < spaceWidth) {
	result = spaceWidth;
    }
    return result;
}

/*
 *---------------------------------------------------------------------------
 *
 * NextTabStop --
 *
 *	Given the current position, determine where the next default tab stop
 *	would be located. This function is called when the current chunk in
 *	the text has no tabs defined and so the default tab spacing for the
 *	font should be used, provided we are using wordprocessor style tabs.
 *
 * Results:
 *	The location in pixels of the next tab stop.
 *
 * Side effects:
 *	None.
 *
 *---------------------------------------------------------------------------
 */

static int
NextTabStop(
    Tk_Font tkfont,		/* Font in which chunk that contains tab stop
				 * will be drawn. */
    int x,			/* X-position in pixels where last character
				 * was drawn. The next tab stop occurs
				 * somewhere after this location. */
    int tabOrigin)		/* The origin for tab stops. May be non-zero
				 * if text has been scrolled. */
{
    int tabWidth, rem;

    tabWidth = Tk_TextWidth(tkfont, "0", 1) * 8;
    if (tabWidth == 0) {
	tabWidth = 1;
    }

    x += tabWidth;
    rem = (x - tabOrigin) % tabWidth;
    if (rem < 0) {
	rem += tabWidth;
    }
    x -= rem;
    return x;
}

/*
 *---------------------------------------------------------------------------
 *
 * MeasureChars --
 *
 *	Determine the number of characters from the string that will fit in
 *	the given horizontal span. The measurement is done under the
 *	assumption that Tk_DrawChars will be used to actually display the
 *	characters.
 *
 *	If tabs are encountered in the string, they will be ignored (they
 *	should only occur as last character of the string anyway).
 *
 *	If a newline is encountered in the string, the line will be broken at
 *	that point.
 *
 * Results:
 *	The return value is the number of bytes from the range of start to end
 *	in source that fit in the span given by startX and maxX. *nextXPtr is
 *	filled in with the x-coordinate at which the first character that
 *	didn't fit would be drawn, if it were to be drawn.
 *
 * Side effects:
 *	None.
 *
 *--------------------------------------------------------------
 */

static Tcl_Size
MeasureChars(
    Tk_Font tkfont,		/* Font in which to draw characters. */
    const char *source,		/* Characters to be displayed. Need not be
				 * NULL-terminated. */
    Tcl_Size maxBytes,		/* Maximum # of bytes to consider from
				 * source. */
    Tcl_Size rangeStart, Tcl_Size rangeLength,
				/* Range of bytes to consider in source.*/
    int startX,			/* X-position at which first character will be
				 * drawn. */
    int maxX,			/* Don't consider any character that would
				 * cross this x-position. */
    int flags,			/* Flags to pass to Tk_MeasureChars. */
    int *nextXPtr)		/* Return x-position of terminating character
				 * here. */
{
    int curX, width, ch;
    const char *special, *end, *start;

    ch = 0;
    curX = startX;
    start = source + rangeStart;
    end = start + rangeLength;
    special = start;
    while (start < end) {
	if (start >= special) {
	    /*
	     * Find the next special character in the string.
	     */

	    for (special = start; special < end; special++) {
		ch = *special;
		if ((ch == '\t') || (ch == '\n')) {
		    break;
		}
	    }
	}

	/*
	 * Special points at the next special character (or the end of the
	 * string). Process characters between start and special.
	 */

	if ((maxX >= 0) && (curX >= maxX)) {
	    break;
	}
#ifdef TK_DRAW_IN_CONTEXT
	start += Tk_MeasureCharsInContext(tkfont, source, maxBytes,
		start - source, special - start,
		maxX >= 0 ? maxX - curX : -1, flags, &width);
#else
	(void) maxBytes;
	start += Tk_MeasureChars(tkfont, start, special - start,
		maxX >= 0 ? maxX - curX : -1, flags, &width);
#endif /* TK_DRAW_IN_CONTEXT */
	curX += width;
	if (start < special) {
	    /*
	     * No more chars fit in line.
	     */

	    break;
	}
	if (special < end) {
	    if (ch != '\t') {
		break;
	    }
	    start++;
	}
    }

    *nextXPtr = curX;
    return start - (source+rangeStart);
}

/*
 *----------------------------------------------------------------------
 *
 * TextGetScrollInfoObj --
 *
 *	This function is invoked to parse "xview" and "yview" scrolling
 *	commands for text widgets using the new scrolling command syntax
 *	("moveto" or "scroll" options). It extends the public
 *	Tk_GetScrollInfoObj function with the addition of "pixels" as a valid
 *	unit alongside "pages" and "units". It is a shame the core API isn't
 *	more flexible in this regard.
 *
 * Results:
 *	The return value is either TKTEXT_SCROLL_MOVETO, TKTEXT_SCROLL_PAGES,
 *	TKTEXT_SCROLL_UNITS, TKTEXT_SCROLL_PIXELS or TKTEXT_SCROLL_ERROR. This
 *	indicates whether the command was successfully parsed and what form
 *	the command took. If TKTEXT_SCROLL_MOVETO, *dblPtr is filled in with
 *	the desired position; if TKTEXT_SCROLL_PAGES, TKTEXT_SCROLL_PIXELS or
 *	TKTEXT_SCROLL_UNITS, *intPtr is filled in with the number of
 *	pages/pixels/lines to move (may be negative); if TKTEXT_SCROLL_ERROR,
 *	the interp's result contains an error message.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
TextGetScrollInfoObj(
    Tcl_Interp *interp,		/* Used for error reporting. */
    TkText *textPtr,		/* Information about the text widget. */
    Tcl_Size objc,			/* # arguments for command. */
    Tcl_Obj *const objv[],	/* Arguments for command. */
    double *dblPtr,		/* Filled in with argument "moveto" option, if
				 * any. */
    int *intPtr)		/* Filled in with number of pages or lines or
				 * pixels to scroll, if any. */
{
    static const char *const subcommands[] = {
	"moveto", "scroll", NULL
    };
    enum viewSubcmds {
	VIEW_MOVETO, VIEW_SCROLL
    };
    static const char *const units[] = {
	"pages", "pixels", "units", NULL
    };
    enum viewUnits {
	VIEW_SCROLL_PAGES, VIEW_SCROLL_PIXELS, VIEW_SCROLL_UNITS
    };
    int index;
    double d;

    if (Tcl_GetIndexFromObjStruct(interp, objv[2], subcommands,
	    sizeof(char *), "option", 0, &index) != TCL_OK) {
	return TKTEXT_SCROLL_ERROR;
    }

    switch ((enum viewSubcmds) index) {
    case VIEW_MOVETO:
	if (objc != 4) {
	    Tcl_WrongNumArgs(interp, 3, objv, "fraction");
	    return TKTEXT_SCROLL_ERROR;
	}
	if (Tcl_GetDoubleFromObj(interp, objv[3], dblPtr) != TCL_OK) {
	    return TKTEXT_SCROLL_ERROR;
	}
	return TKTEXT_SCROLL_MOVETO;
    case VIEW_SCROLL:
	if (objc != 5) {
	    Tcl_WrongNumArgs(interp, 3, objv, "number pages|pixels|units");
	    return TKTEXT_SCROLL_ERROR;
	}
	if (Tcl_GetIndexFromObjStruct(interp, objv[4], units,
		sizeof(char *), "argument", 0, &index) != TCL_OK) {
	    return TKTEXT_SCROLL_ERROR;
	}
	switch ((enum viewUnits) index) {
	case VIEW_SCROLL_PAGES:
	    if (Tcl_GetDoubleFromObj(interp, objv[3], &d) != TCL_OK) {
		return TKTEXT_SCROLL_ERROR;
	    }
	    *intPtr = (d > 0) ? ceil(d) : floor(d);
	    if (dblPtr) {
		*dblPtr = d;
	    }
	    return TKTEXT_SCROLL_PAGES;
	case VIEW_SCROLL_PIXELS:
	    if (Tk_GetPixelsFromObj(interp, textPtr->tkwin, objv[3],
		    intPtr) != TCL_OK) {
		return TKTEXT_SCROLL_ERROR;
	    }
	    if (dblPtr) {
		*dblPtr = (double)*intPtr;
	    }
	    return TKTEXT_SCROLL_PIXELS;
	case VIEW_SCROLL_UNITS:
	    if (Tcl_GetDoubleFromObj(interp, objv[3], &d) != TCL_OK) {
		return TKTEXT_SCROLL_ERROR;
	    }
	    *intPtr = (d > 0) ? ceil(d) : floor(d);
	    if (dblPtr) {
		*dblPtr = d;
	    }
	    return TKTEXT_SCROLL_UNITS;
	}
    }
    Tcl_Panic("unexpected switch fallthrough");
    return TKTEXT_SCROLL_ERROR;
}

#ifdef TK_LAYOUT_WITH_BASE_CHUNKS
/*
 *----------------------------------------------------------------------
 *
 * FinalizeBaseChunk --
 *
 *	This procedure makes sure that all the chunks of the stretch are
 *	up-to-date. It is invoked when the LayoutProc has been called for all
 *	chunks and the base chunk is stable.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The CharInfo.chars of all dependent chunks point into
 *	BaseCharInfo.baseChars for easy access (and compatibility).
 *
 *----------------------------------------------------------------------
 */

static void
FinalizeBaseChunk(
    TkTextDispChunk *addChunkPtr)
				/* An additional chunk to add to the stretch,
				 * even though it may not be in the linked
				 * list yet. Used by the LayoutProc, otherwise
				 * NULL. */
{
    ThreadSpecificData *tsdPtr = (ThreadSpecificData *)
	    Tcl_GetThreadData(&dataKey, sizeof(ThreadSpecificData));
    if (tsdPtr->baseCharChunkPtr == NULL) return;

    BaseCharInfo *bciPtr = (BaseCharInfo *)tsdPtr->baseCharChunkPtr->clientData;
    const char *baseChars = Tcl_DStringValue(&bciPtr->baseChars);

    for (TkTextDispChunk *chunkPtr = tsdPtr->baseCharChunkPtr;
	 chunkPtr != NULL;
	 chunkPtr = chunkPtr->nextPtr) {

	/* The insertion cursor or elided text: the stretch goes on after it. */
	if (chunkPtr->displayProc != CharDisplayProc) continue;

	CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;
	if (ciPtr == NULL || ciPtr->baseChunkPtr != tsdPtr->baseCharChunkPtr) break;

	ciPtr->chars = baseChars + ciPtr->baseOffset;
    }

    if (addChunkPtr) {
	CharInfo *ciPtr = (CharInfo *)addChunkPtr->clientData;
	if (ciPtr && ciPtr->baseChunkPtr) {
	    ciPtr->chars = baseChars + ciPtr->baseOffset;
	}
    }

    tsdPtr->baseCharChunkPtr = NULL;
}

/*
 *----------------------------------------------------------------------
 *
 * FreeBaseChunk --
 *
 *	This procedure makes sure that all the chunks of the stretch are
 *	disconnected from the base chunk and the base chunk specific data is
 *	freed. It is invoked from the UndisplayProc. The procedure doesn't
 *	Tcl_Free the base chunk clientData itself, that's up to the main
 *	UndisplayProc.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The CharInfo.chars of all dependent chunks are set to NULL. Memory
 *	that belongs specifically to the base chunk is freed.
 *
 *----------------------------------------------------------------------
 */

static void
FreeBaseChunk(
    TkTextDispChunk *baseChunkPtr)
				/* The base chunk of the stretch and head of
				 * the linked list. */
{
    ThreadSpecificData *tsdPtr = (ThreadSpecificData *)
	    Tcl_GetThreadData(&dataKey, sizeof(ThreadSpecificData));

#ifdef _WIN32	/* MSVC prefers this block - the next block causes hangs. */
	TkTextDispChunk *chunkPtr;
    CharInfo *ciPtr;

    if (tsdPtr->baseCharChunkPtr == baseChunkPtr) {
	tsdPtr->baseCharChunkPtr = NULL;
    }

    for (chunkPtr=baseChunkPtr; chunkPtr!=NULL; chunkPtr=chunkPtr->nextPtr) {
	if (chunkPtr->undisplayProc != CharUndisplayProc) {
	    continue;
	}
	ciPtr = (CharInfo *)chunkPtr->clientData;
	if (ciPtr->baseChunkPtr != baseChunkPtr) {
	    break;
	}

	ciPtr->baseChunkPtr = NULL;
	ciPtr->chars = NULL;
    }

    if (baseChunkPtr) {
	Tcl_DStringFree(&((BaseCharInfo *) baseChunkPtr->clientData)->baseChars);
    }
    # else /* X11 and macOS. */
    TkTextDispChunk *chunkPtr;
    CharInfo *ciPtr;

    if (tsdPtr->baseCharChunkPtr == baseChunkPtr) {
	tsdPtr->baseCharChunkPtr = NULL;
    }

    for (chunkPtr=baseChunkPtr; chunkPtr!=NULL; chunkPtr=chunkPtr->nextPtr) {
	if (chunkPtr->undisplayProc != CharUndisplayProc) {
	    continue;
	}
	ciPtr = (CharInfo *)chunkPtr->clientData;

	/*
	 * Defensive check: ciPtr may be NULL if chunk is being torn down
	 * or was never fully initialized.
	 */
	if (ciPtr == NULL) {
	    continue;
	}

	if (ciPtr->baseChunkPtr != baseChunkPtr) {
	    break;
	}

	ciPtr->baseChunkPtr = NULL;
	ciPtr->chars = NULL;
    }

    if (baseChunkPtr && baseChunkPtr->clientData != NULL) {
	Tcl_DStringFree(&((BaseCharInfo *) baseChunkPtr->clientData)->baseChars);
    }
#endif
}

/*
 *----------------------------------------------------------------------
 *
 * IsSameFGStyle --
 *
 *	Compare the foreground attributes of two styles. Specifically must
 *	consider: foreground color, font, font style and font decorations,
 *	elide, "offset" and foreground stipple. Do *not* consider: background
 *	color, border, relief or background stipple.
 *
 *	If we use Tk_DrawCharsInContext(), we also don't need to check
 *	foreground color, font decorations, elide, offset and foreground
 *	stipple, so all that is left is font (including font size and font
 *	style) and "offset".
 *
 * Results:
 *	1 if the two styles match, 0 otherwise.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static bool
IsSameFGStyle(
    TextStyle *style1,
    TextStyle *style2)
{
    StyleValues *sv1;
    StyleValues *sv2;

    if (style1 == style2) {
	return true;
    }

#ifndef TK_DRAW_IN_CONTEXT
    if (
#ifdef MAC_OSX_TK
	    !TkMacOSXCompareColors(style1->fgGC->foreground,
		    style2->fgGC->foreground)
#else
	    style1->fgGC->foreground != style2->fgGC->foreground
#endif
	    ) {
	return false;
    }
#endif /* !TK_DRAW_IN_CONTEXT */

    sv1 = style1->sValuePtr;
    sv2 = style2->sValuePtr;

#ifdef TK_DRAW_IN_CONTEXT
    return sv1->tkfont == sv2->tkfont && sv1->offset == sv2->offset;
#else
    return sv1->tkfont == sv2->tkfont
	    && sv1->underline == sv2->underline
	    && sv1->overstrike == sv2->overstrike
	    && sv1->elide == sv2->elide
	    && sv1->offset == sv2->offset
	    && sv1->fgStipple == sv2->fgStipple;
#endif /* TK_DRAW_IN_CONTEXT */
}

/*
 *----------------------------------------------------------------------
 *
 * RemoveFromBaseChunk --
 *
 *	This procedure removes a chunk from the stretch as a result of
 *	UndisplayProc, when the chunks after a line break are thrown away, first
 *	to last, or when the break chunk is laid out again.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	The characters that belong to this chunk are removed from the base
 *	chunk. It is assumed that FinalizeBaseChunk is called next, after the
 *	LayoutProc if the break chunk is laid out again, to repair any damage
 *	that this causes to the integrity of the stretch and the other chunks. For that reason the base chunk is also
 *	put into baseCharChunkPtr automatically, so that LayoutProc can resume
 *	correctly.
 *
 *----------------------------------------------------------------------
 */

static void
RemoveFromBaseChunk(
    TkTextDispChunk *chunkPtr)	/* The chunk to remove from the end of the
				 * stretch. */
{
    ThreadSpecificData *tsdPtr = (ThreadSpecificData *)
	    Tcl_GetThreadData(&dataKey, sizeof(ThreadSpecificData));
    CharInfo *ciPtr = (CharInfo *)chunkPtr->clientData;
    if (ciPtr == NULL || ciPtr->baseChunkPtr == NULL) {
	return;
    }

    BaseCharInfo *bciPtr = (BaseCharInfo *)ciPtr->baseChunkPtr->clientData;
    if (bciPtr == NULL) return;

    /*
     * Truncate the base string, never lengthen it: that would bring back the
     * null written by the previous truncation, and stale bytes after it.
     */

    if (ciPtr->baseOffset < Tcl_DStringLength(&bciPtr->baseChars)) {
	Tcl_DStringSetLength(&bciPtr->baseChars, ciPtr->baseOffset);
    }
    bciPtr->width = -1;

    /* Re-instate base chunk for next layout pass */
    tsdPtr->baseCharChunkPtr = ciPtr->baseChunkPtr;

    /* Detach this chunk */
    ciPtr->baseChunkPtr = NULL;
    ciPtr->chars = NULL;
}

#endif /*TK_LAYOUT_WITH_BASE_CHUNKS */

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * End:
 */
