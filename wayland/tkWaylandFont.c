/*
 * tkWaylandFont.c --
 *
 *   Wayland/GLFW/NanoVG platform font implementation with full HarfBuzz
 *   shaping, SheenBidi bidirectional analysis, and Fontconfig multi-face
 *   fallback.
 *
 *   Color emoji: fonts with PNG bitmap strikes (Noto Color Emoji CBDT,
 *   sbix) are shaped by HarfBuzz like any other face but drawn as
 *   NanoVG image-pattern quads (see "Color emoji support" below). Requires
 *   HarfBuzz with hb-ot-color (>= 2.1) and stb_image.h (included with NanoVG).
 *
 *
 * Copyright © 1996-1998 Sun Microsystems, Inc.
 * Copyright © 2026 Kevin Walzer
 * Copyright © 2026 Marc Culler
 *
 * See the file "license.terms" for information on usage and redistribution
 * of this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

/* Debugging
#define DEBUG_CHANNEL stdout
#define DEBUG_LABEL "font"
*/

#include "tkInt.h"
#include "tkWaylandInt.h"
#include <fontconfig/fontconfig.h>
#include <nanovg.h>
#include <hb.h>
#include <hb-ot.h>
#include <SheenBidi/SheenBidi.h>
#include "stb_truetype.h"
#include <mojibake.h>   /* UTS #51 emoji properties (mjb_*), also used by tkFont.c */

/*
 * The generic emoji helpers TkFontEmojiPresentation() and
 * TkFontEmojiContinuation() (generic/tkFont.c) are declared through
 * tkInt.h / tkIntDecls.h.
 */

/*
 * Color emoji (PNG bitmap strikes).  stb_image's implementation lives in
 * nanovg.c (STB_IMAGE_IMPLEMENTATION).
 */
#ifndef WL_COLOR_EMOJI
#define WL_COLOR_EMOJI 1
#endif
#if WL_COLOR_EMOJI
#include "stb_image.h"
#endif

/* Extra pen gap (in em) after a color emoji cluster; the mono path uses 0.5. */
#define COLOR_EMOJI_GAP 0.0
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The root GLFWwindow, defined in TkWaylandInit.c. */
extern GLFWwindow *mainGlfwWindow;

/*
 * Defines for tkTextDisp.c and tkFont.c
 */

#define TK_LAYOUT_WITH_BASE_CHUNKS	1
#define TK_DRAW_IN_CONTEXT		1

/* Module-level state. */
static int  fcInitialized = 0;

/*
 * Cache for TkpGetFontFamilies().
 *
 * FcFontList(NULL, pat, os) with a NULL config forces Fontconfig to load
 * its config and scan all font directories. Doing that on every call is
 * expensive (seconds on a cold or large font cache), and "font families"
 * is queried during widget/interp setup. Cache the resulting family list
 * and invalidate only if the process's current FcConfig changes (which
 * only happens if something calls FcConfigSetCurrent()).
 */
static Tcl_Obj  *cachedFamilies       = NULL;
static FcConfig *cachedFamiliesConfig = NULL;

/*
 * Clip state set by TkUnixSetXftClipRegion() and consumed by
 * TkpDrawAngledCharsInContext() via nvgScissor(). ttk's TextDraw()
 * (ttkLabel.c) only ever builds a single-rect region -- a bounding
 * box is sufficient here, no need for real multi-rect region support.
 */
static bool       wsClipActive = false;
static XRectangle wsClipBox = {0, 0, 0, 0};

/* Forward declarations of static helper functions. */
static int        GetBidiRuns(FcChar32 *ucs4, int charCount,
			      BidiRun *runs, int maxRuns);
static bool       IsSimpleOnly(const char *str, int len);
static bool       ContainsCombiningMark(const char *str, int len);
static bool       IsEmoji(FcChar32 uc);
static int        GetEmojiFaceIndex(WaylandFont *fontPtr);
static bool       IsColorFcPattern(FcPattern *pat);
static bool       IsColorBitmapFace(WaylandFont *fontPtr, int faceIndex);
static int        EmojiKindAt(const FcChar32 *ucs4, int idx, int count);
static int        PickEmojiFaceForRun(WaylandFont *fontPtr,
				      const FcChar32 *ucs4, int start, int end,
				      int count);
static void       ColorGlyphContextDestroyed(NVGcontext *vg);
static bool       DrawColorGlyph(NVGcontext *vg, WaylandFont *fontPtr,
				   int faceIndex, hb_codepoint_t gid,
				   float penX, float penY, float advancePx,
				   float alpha);
static void       EnsureColorEmojiFace(WaylandFont *fontPtr);
static int        GetRunFaceIndex(WaylandFont *fontPtr, FcChar32 *ucs4Chars,
				  int runStart, int runLen);
static int        FindFaceCoveringRange(WaylandFont *fontPtr, FcChar32 *ucs4,
					int start, int len);
static hb_font_t *GetHbFont(WaylandFont *fontPtr, int faceIndex);
static void       MakeNvgFaceName(WaylandFont *fontPtr, int faceIndex,
			    char *buf, size_t bufSize);
static int        EnsureNvgFaceFont(WaylandFont *fontPtr, int faceIndex,
				    NVGcontext *vg);
static void       InitFont(Tk_Window tkwin, const TkFontAttributes *faPtr,
			   WaylandFont *fontPtr);
static void       DeleteFont(WaylandFont *fontPtr);
static NVGcolor   ColorFromGC(GC gc);
static bool       IsSerifFace(FcPattern *pat);
static bool       IsSansSerifFace(FcPattern *pat);
static bool       IsMonospaceFace(FcPattern *pat);
static char      *ComposeUTF8String(const char *source, int len);
static inline bool IsCombiningMark(FcChar32 uc);
static void       ExpandRangeToClusterBoundaries(const ShapedGlyphBuffer *sbuf,
						 int *start, int *end,
						 int numBytes);
MODULE_SCOPE int  TkWaylandClusterBoundaryAtOrBefore(Tk_Font tkfont,
						 const char *source,
						 Tcl_Size numBytes,
						 int bytePos);
static bool ShapeStringImpl(WaylandShaper *shaper, WaylandFont *fontPtr,
			    const char *source, int numBytes,
			    ShapedGlyphBuffer *buffer, bool forceFullShape);
/*
 *----------------------------------------------------------------------
 * IsSerifFace --
 *
 *   Check to see if a font has serifs.
 *
 * Results:
 *   True if the font face has serifs, false otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsSerifFace(FcPattern *pat)
{
    if (!pat) return false;

    FcChar8 *family = NULL;
    if (FcPatternGetString(pat, FC_FAMILY, 0, &family) != FcResultMatch || !family) {
        return false;
    }

    const char *fam = (const char *)family;

    /* Check for explicit serif indicators. */
    if (strcasestr(fam, "serif") && !strcasestr(fam, "sans")) {
        return true;
    }

    /* Known serif font families. */
    const char *serifFamilies[] = {
        "times", "times new roman", "georgia", "garamond", "palatino",
        "bookman", "new century schoolbook", "utopia", "bitstream charter",
        "cambria", "didot", "bodoni", "caslon", "baskerville",
        "minion", "adobe caslon", "goudy", "hoefler text",
        NULL
    };

    for (int i = 0; serifFamilies[i]; i++) {
        if (strcasestr(fam, serifFamilies[i])) {
            return true;
        }
    }

    return false;
}

/*
 *----------------------------------------------------------------------
 * IsSansSerifFace --
 *
 *   Check to see if a font has no serifs.
 *
 * Results:
 *   True if the font face is sans serif, false otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsSansSerifFace(FcPattern *pat)
{
    if (!pat) return false;

    FcChar8 *family = NULL;
    if (FcPatternGetString(pat, FC_FAMILY, 0, &family) != FcResultMatch || !family) {
        return false;
    }

    const char *fam = (const char *)family;

    /* Check for explicit sans-serif indicators. */
    if (strcasestr(fam, "sans") || strcasestr(fam, "sans-serif") ||
        strcasestr(fam, "helvetica") || strcasestr(fam, "arial") ||
        strcasestr(fam, "verdana") || strcasestr(fam, "tahoma") ||
        strcasestr(fam, "franklin gothic") || strcasestr(fam, "futura") ||
        strcasestr(fam, "gill sans") || strcasestr(fam, "lucida sans") ||
        strcasestr(fam, "myriad") || strcasestr(fam, "proxima nova") ||
        strcasestr(fam, "open sans") || strcasestr(fam, "noto sans") ||
        strcasestr(fam, "dejavu sans") || strcasestr(fam, "liberation sans") ||
        strcasestr(fam, "roboto") || strcasestr(fam, "ubuntu")) {
        return true;
    }

    return false;
}

/*
 *----------------------------------------------------------------------
 * IsMonospaceFace --
 *
 *   Check to see if a font is monospaced.
 *
 * Results:
 *   True if the font face is monospaced, false otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsMonospaceFace(FcPattern *pat)
{
    if (!pat) return false;

    FcChar8 *family = NULL;
    if (FcPatternGetString(pat, FC_FAMILY, 0, &family) != FcResultMatch || !family) {
        return false;
    }

    const char *fam = (const char *)family;

    /* Check for monospace indicators. */
    if (strcasestr(fam, "mono") || strcasestr(fam, "courier") ||
        strcasestr(fam, "liberation mono") || strcasestr(fam, "dejavu mono") ||
        strcasestr(fam, "noto mono") || strcasestr(fam, "inconsolata") ||
        strcasestr(fam, "consolas") || strcasestr(fam, "andale mono") ||
        strcasestr(fam, "lucida console") || strcasestr(fam, "menlo") ||
        strcasestr(fam, "source code pro") || strcasestr(fam, "fira code")) {
        return true;
    }

    return false;
}

/*
 *----------------------------------------------------------------------
 * IsLoadableOutlineFace --
 *
 *   True if a Fontconfig pattern refers to a scalable outline font in a
 *   container that nvgCreateFont()/stb_truetype can load (.ttf, .otf, or
 *   face 0 of a .ttc).  Bitmap fonts such as the PCF "fixed" family are
 *   fixed-pitch but unusable here; if one ends up as faces[0] the load
 *   fails and the primary face silently degrades to DejaVu Sans.
 *
 * Results:
 *   True if the face can be rendered by this backend.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsLoadableOutlineFace(FcPattern *pat)
{
    FcBool scalable = FcTrue;
    FcChar8 *file = NULL;
    int idx = 0;

    if (!pat) return false;
    if (FcPatternGetBool(pat, FC_SCALABLE, 0, &scalable) == FcResultMatch
            && !scalable) {
        return false;
    }
    if (FcPatternGetString(pat, FC_FILE, 0, &file) != FcResultMatch || !file) {
        return false;
    }
    size_t n = strlen((const char *)file);
    const char *ext = (const char *)file + (n >= 4 ? n - 4 : 0);
    if (n >= 4 && (strcasecmp(ext, ".ttf") == 0 ||
                   strcasecmp(ext, ".otf") == 0)) {
        return true;
    }
    if (n >= 4 && strcasecmp(ext, ".ttc") == 0) {
        FcPatternGetInteger(pat, FC_INDEX, 0, &idx);
        return (idx & 0xFFFF) == 0;
    }
    return false;
}

/*
 *----------------------------------------------------------------------
 * IsCombiningMark --
 *
 *   Test whether a codepoint is in the Combining Diacritical Marks
 *   block (U+0300-U+036F). This is only a cheap trigger for deciding
 *   whether a string needs normalization at all; the actual composition
 *   (which bases accept which marks) is decided by utf8proc, not here.
 *
 * Results:
 *   True if the codepoint is a combining diacritical mark.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static inline bool
IsCombiningMark(FcChar32 uc)
{
    return uc >= 0x0300 && uc <= 0x036F;
}

/*
 *----------------------------------------------------------------------
 * ComposeUTF8String --
 *
 *   Precompose combining marks in a UTF-8 string by routing it through
 *   Tcl_UtfToNormalizedDString().
 *
 *   The result is what gets handed to NanoVG: NanoVG has no GPOS mark
 *   attachment, so base+mark sequences must be drawn and measured as
 *   precomposed glyphs. Marks with no precomposed form (e.g. q + acute)
 *   are left in place by NFC; callers detect that by rescanning the
 *   result and fall back to HarfBuzz.
 *
 * Results:
 *   Newly allocated, NUL-terminated UTF-8 string in NFC form (free with
 *   free()), or NULL on failure or if source is empty.
 *
 * Side effects:
 *   None. The input buffer is never modified.
 *----------------------------------------------------------------------
 */

static char *
ComposeUTF8String(const char *source, int len)
{
    if (!source || len <= 0) return NULL;

    /* Nothing to compose without marks: plain copy, skip the normalizer. */
    bool hasCombining = false;
    for (int i = 0; i < len; ) {
        if ((unsigned char)source[i] < 0x80) { i++; continue; }
        FcChar32 uc;
        int clen = FcUtf8ToUcs4((const FcChar8 *)(source + i), &uc, len - i);
        if (clen <= 0) { i++; continue; }
        if (IsCombiningMark(uc)) {
            hasCombining = true;
            break;
        }
        i += clen;
    }

    char *result;
    if (!hasCombining) {
        result = (char *)malloc((size_t)len + 1);
        if (result) {
            memcpy(result, source, (size_t)len);
            result[len] = '\0';
        }
        return result;
    }

    /*
     * REPLACE profile: malformed UTF-8 becomes U+FFFD instead of failing
     * the whole string, so one bad byte can't disable precomposition.
     */
    Tcl_DString ds;
    if (Tcl_UtfToNormalizedDString(NULL, source, (Tcl_Size)len, TCL_NFC,
                                   TCL_ENCODING_PROFILE_REPLACE, &ds)
            != TCL_OK) {
        return NULL;
    }
    Tcl_Size n = Tcl_DStringLength(&ds);
    result = (char *)malloc((size_t)n + 1);
    if (result) {
        memcpy(result, Tcl_DStringValue(&ds), (size_t)n);
        result[n] = '\0';
    }
    Tcl_DStringFree(&ds);
    return result;
}

/*
 *----------------------------------------------------------------------
 * ContainsCombiningMark --
 *
 *   Quick scan for any combining diacritical mark (U+0300-U+036F) in a
 *   UTF-8 string, independent of whether those marks could be composed
 *   onto a preceding base character.
 *
 * Results:
 *   True if at least one combining mark codepoint is present.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
ContainsCombiningMark(const char *str, int len)
{
    int i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)str[i];
        if (c < 0x80) { i++; continue; }
        FcChar32 uc;
        int clen = FcUtf8ToUcs4((const FcChar8 *)(str + i), &uc, len - i);
        if (clen <= 0) { i++; continue; }
        if (IsCombiningMark(uc)) return true;
        i += clen;
    }
    return false;
}

/*
 *----------------------------------------------------------------------
 * IsSimpleOnly --
 *
 *   Fast-path classifier for text that does NOT require HarfBuzz shaping
 *   or SheenBidi analysis. For canvas text, we keep the fast path for
 *   all Latin text to ensure proper rendering with pixel positioning.
 *
 * Results:
 *   true if the string is simple (eligible for the fast path),
 *   false if the string must be shaped by HarfBuzz.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsSimpleOnly(const char *str, int len)
{
    int i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)str[i];
        if (c < 0x80) {
            /* Handle newline and other control characters as simple. */
            if (c == '\n' || c == '\r' || c == '\t') {
                i++;
                continue;
            }
            i++;
            continue;
        }

        FcChar32 uc;
        int clen = FcUtf8ToUcs4((const FcChar8 *)(str + i), &uc, len - i);
        if (clen <= 0) return 0;

        /*
         * Combining diacritical marks MUST go through HarfBuzz shaping,
         * unless every mark in the string can be precomposed onto its
         * base character. Try precomposition to see whether
         * the fast path is viable.
         *
         * IMPORTANT: this is a read-only classifier. It must NOT write
         * back into the caller's buffer -- `str` is frequently the live
         * source text (widget content, display-line text, etc.) shared
         * with measurement, bidi analysis, and cursor/selection byte-
         * offset mapping, none of which expect it to change out from
         * under them. Actual precomposition for rendering happens later,
         * in a scratch buffer, at the point where glyphs are built.
         */
        if (IsCombiningMark(uc)) {  /* Combining diacritics */
            char *composed = ComposeUTF8String(str, len);
            if (composed) {
                int newLen = (int)strlen(composed);

                /* Re-scan the composed string. */
                int j = 0;
                bool simple = true;
                while (j < newLen) {
                    FcChar32 uc2;
                    int clen2 = FcUtf8ToUcs4((const FcChar8 *)(composed + j), &uc2, newLen - j);
                    if (clen2 <= 0) { j++; continue; }

                    /* If any combining marks remain, still complex. */
                    if (IsCombiningMark(uc2)) {  /* Combining diacritics */
                        simple = false;
                        break;
                    }

                    /* Preserve copyright/registered forcing HB. */
                    if (uc2 == 0x00A9 || uc2 == 0x00AE) {  /* Copyright sign, Registered sign */
                        simple = false;
                        break;
                    }

                    /* Preserve complex-script forcing HB. */
                    if (
                        /* Hebrew / Arabic / Arabic supplements / presentation forms. */
                        (uc2 >= 0x0590 && uc2 <= 0x05FF) ||  /* Hebrew */
                        (uc2 >= 0x0600 && uc2 <= 0x06FF) ||  /* Arabic */
                        (uc2 >= 0x0750 && uc2 <= 0x077F) ||  /* Arabic Supplement */
                        (uc2 >= 0xFB50 && uc2 <= 0xFDFF) ||  /* Arabic Presentation Forms-A */
                        (uc2 >= 0xFE70 && uc2 <= 0xFEFF) ||  /* Arabic Presentation Forms-B */
                        (uc2 >= 0x0870 && uc2 <= 0x08FF) ||  /* Arabic Extended-B/A */
                        /* Other RTL scripts. */
                        (uc2 >= 0x0700 && uc2 <= 0x074F) ||  /* Syriac */
                        (uc2 >= 0x0780 && uc2 <= 0x07BF) ||  /* Thaana */
                        (uc2 >= 0x07C0 && uc2 <= 0x07FF) ||  /* N'Ko */
                        (uc2 >= 0x0800 && uc2 <= 0x083F) ||  /* Samaritan */
                        (uc2 >= 0x0840 && uc2 <= 0x085F) ||  /* Mandaic */
                        /* CJK ideographs, Hangul, Jamo. */
                        (uc2 >= 0x4E00 && uc2 <= 0x9FFF) ||  /* CJK Unified Ideographs */
                        (uc2 >= 0xAC00 && uc2 <= 0xD7AF) ||  /* Hangul Syllables */
                        (uc2 >= 0x1100 && uc2 <= 0x11FF) ||  /* Hangul Jamo */
                        /* Indic / Thai / Lao. */
                        (uc2 >= 0x0900 && uc2 <= 0x0DFF) ||  /* Devanagari through Malayalam */
                        (uc2 >= 0x0E00 && uc2 <= 0x0E7F) ||  /* Thai */
                        (uc2 >= 0x0E80 && uc2 <= 0x0EFF) ||  /* Lao */
                        /* Emoji and supplementary plane. */
                        (uc2 >= 0x2600 && uc2 <= 0x27BF) ||  /* Miscellaneous Symbols */
                        (uc2 >= 0x1F000 && uc2 <= 0x1FAFF) ||  /* Mahjong Tiles through Chess Symbols */
                        (uc2 >= 0x1F300 && uc2 <= 0x1F9FF) ||  /* Miscellaneous Symbols and Pictographs */
                        uc2 > 0xFFFF
                    ) {
                        simple = false;
                        break;
                    }

                    j += clen2;
                }

                if (simple) {
                    /* Composable and simple after composition -- fast path
                     * is viable. Do not touch the caller's buffer; the
                     * actual glyphs used for rendering are composed
                     * separately, on the fly, from this same source. */
                    free(composed);
                    return true;
                }

                free(composed);
            }

            /* Composition failed or still complex → HarfBuzz. */
            return false;
        }

        /*
         * Copyright symbol (U+00A9) and registered sign (U+00AE)
         * need HarfBuzz for proper rendering in some fonts.
         * This ensures they render correctly as proper symbols.
         */
        if (uc == 0x00A9 || uc == 0x00AE) {  /* Copyright sign, Registered sign */
            return false;
        }

        /*
         * Force complex shaper for scripts that require it.
         * This includes RTL scripts, CJK, Indic, and emoji.
         */
        if (
            /* Hebrew / Arabic / Arabic supplements / presentation forms. */
            (uc >= 0x0590 && uc <= 0x05FF) ||  /* Hebrew */
            (uc >= 0x0600 && uc <= 0x06FF) ||  /* Arabic */
            (uc >= 0x0750 && uc <= 0x077F) ||  /* Arabic Supplement */
            (uc >= 0xFB50 && uc <= 0xFDFF) ||  /* Arabic Presentation Forms-A */
            (uc >= 0xFE70 && uc <= 0xFEFF) ||  /* Arabic Presentation Forms-B */
            (uc >= 0x0870 && uc <= 0x08FF) ||  /* Arabic Extended-B/A */
            /* Other RTL scripts. */
            (uc >= 0x0700 && uc <= 0x074F) ||  /* Syriac */
            (uc >= 0x0780 && uc <= 0x07BF) ||  /* Thaana */
            (uc >= 0x07C0 && uc <= 0x07FF) ||  /* N'Ko */
            (uc >= 0x0800 && uc <= 0x083F) ||  /* Samaritan */
            (uc >= 0x0840 && uc <= 0x085F) ||  /* Mandaic */
            /* CJK ideographs, Hangul, Jamo. */
            (uc >= 0x4E00 && uc <= 0x9FFF) ||  /* CJK Unified Ideographs */
            (uc >= 0xAC00 && uc <= 0xD7AF) ||  /* Hangul Syllables */
            (uc >= 0x1100 && uc <= 0x11FF) ||  /* Hangul Jamo */
            /* Indic / Thai / Lao. */
            (uc >= 0x0900 && uc <= 0x0DFF) ||  /* Devanagari through Malayalam */
            (uc >= 0x0E00 && uc <= 0x0E7F) ||  /* Thai */
            (uc >= 0x0E80 && uc <= 0x0EFF) ||  /* Lao */
            /* Emoji and supplementary plane. */
            (uc >= 0x2600 && uc <= 0x27BF) ||  /* Miscellaneous Symbols */
            (uc >= 0x1F000 && uc <= 0x1FAFF) ||  /* Mahjong Tiles through Chess Symbols */
            (uc >= 0x1F300 && uc <= 0x1F9FF) ||  /* Miscellaneous Symbols and Pictographs */
            uc > 0xFFFF
            ) {
            return false;
        }

        /*
         * All Latin characters (including extended Latin) can use the
         * fast path, EXCEPT for copyright and registered symbols which
         * are handled above.
         */
        if (uc <= 0x024F) {  /* Basic Latin through Latin Extended-B */
            i += clen;
            continue;
        }

        /*
         * Some symbols can use the fast path, but note that
         * copyright and registered are already excluded above.
         */
        if (uc == 0x2122 || uc == 0x00B0) {  /* Trade mark sign, Degree sign */
            i += clen;
            continue;
        }

        /* Everything else goes through HarfBuzz. */
        return false;
    }
    return true;
}

/*
 *----------------------------------------------------------------------
 * IsKeycapBase --
 *
 *   True for '#', '*' and ASCII digits: the bases of keycap sequences
 *   (base + U+FE0F + U+20E3).  They have Emoji=Yes in UTS #51 but must
 *   only be treated as emoji in sequence context (see EmojiKindAt()).
 *
 * Results:
 *   True if the codepoint is a keycap base.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsKeycapBase(FcChar32 uc)
{
    return uc == '#' || uc == '*' || (uc >= '0' && uc <= '9');
}

/*
 *----------------------------------------------------------------------
 * IsEmoji --
 *
 *   Determine whether a Unicode codepoint is an emoji character.
 *   This covers the full emoji ranges including ZWJ, flags, and skin
 *   tone modifiers.
 *
 * Results:
 *   true if the codepoint is an emoji, false otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsEmoji(FcChar32 uc)
{
    /* Generic emoji classification via mojibake (UTS #51), shared with
     * generic/tkFont.c: TkFontEmojiPresentation / Continuation.
     * This replaces the hard-coded range table so every platform
     * picks the same characters for color-emoji handling (font-48.1..48.5).
     *
     * ASCII is never classified per character: 0-9, '#' and '*' have
     * Emoji=Yes only as keycap bases, which EmojiKindAt() recognizes in
     * sequence context.  Classifying them here sent every digit to the
     * emoji face and made hasEmoji true for simple strings, which then
     * collapsed the layout (see ContainsEmoji()).
     */
    if (uc < 0x80) {
        return false;
    }
    if (uc == 0x200D || uc == 0xFE0E || uc == 0xFE0F || uc == 0x20E3
            || (uc >= 0xE0020 && uc <= 0xE007F)
            || (uc >= 0x1F3FB && uc <= 0x1F3FF)) {
        return true;
    }
    return mjb_codepoint_is_emoji((mjb_codepoint) uc)
        || mjb_codepoint_is_emoji_presentation((mjb_codepoint) uc)
        || mjb_codepoint_is_emoji_modifier((mjb_codepoint) uc);
}

/*
 *----------------------------------------------------------------------
 * ContainsEmoji --
 *
 *   True if any character of the UTF-8 string is classified by IsEmoji().
 *   Keeps the zero-advance fast path in WaylandShaper_ShapeString()
 *   consistent with the callers' hasEmoji tests: whenever a caller takes
 *   the cluster path because of emoji, the shaper must supply real
 *   advances.
 *
 * Results:
 *   True if at least one emoji codepoint is present.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
ContainsEmoji(const char *s, int n)
{
    for (int i = 0; i < n; ) {
        FcChar32 uc;
        int clen = FcUtf8ToUcs4((const FcChar8 *)(s + i), &uc, n - i);
        if (clen <= 0) { i++; continue; }
        if (IsEmoji(uc)) return true;
        i += clen;
    }
    return false;
}

/*
 *----------------------------------------------------------------------
 * IsColorFcPattern --
 *
 *   Determine whether a Fontconfig pattern refers to a color-glyph
 *   font (CBDT/CBLC, COLR/CPAL, sbix, etc.), which stb_truetype/NanoVG
 *   cannot rasterize.
 *
 *   Uses the authoritative FC_COLOR boolean property rather than
 *   guessing from the family or file name. Name-substring checks like
 *   "does the family contain 'color'" miss plenty of real color emoji
 *   fonts that don't spell it that way - Twemoji (Mozilla), Segoe UI
 *   Emoji, JoyPixels, OpenMoji, etc. - which is what let an unusable
 *   color font slip through the family-name check further down and
 *   get selected, producing tofu boxes for every emoji.
 *
 *   Falls back to conservative name-substring matching only if this
 *   Fontconfig build predates FC_COLOR (pre-2.13).
 *
 * Results:
 *   true if the pattern is (or looks like) a color font.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsColorFcPattern(FcPattern *pat)
{
    if (!pat) return false;

#ifdef FC_COLOR
    FcBool isColor = FcFalse;
    if (FcPatternGetBool(pat, FC_COLOR, 0, &isColor) == FcResultMatch) {
        return isColor == FcTrue;
    }
#endif

    /* Fallback for Fontconfig builds without FC_COLOR support. */
    FcChar8 *family = NULL;
    if (FcPatternGetString(pat, FC_FAMILY, 0, &family) == FcResultMatch &&
        family && strcasestr((const char *)family, "color")) {
        return true;
    }
    FcChar8 *file = NULL;
    if (FcPatternGetString(pat, FC_FILE, 0, &file) == FcResultMatch &&
        file &&
        (strcasestr((const char *)file, "ColorEmoji") ||
         strcasestr((const char *)file, "color-emoji") ||
         strcasestr((const char *)file, "NotoColor"))) {
        return true;
    }
    return false;
}

/*
 *----------------------------------------------------------------------
 * GetEmojiFaceIndex --
 *
 *   Find the best face for rendering emoji characters by scanning
 *   the font's face list for a face that contains typical emoji
 *   codepoints, with a preference for actual emoji fonts.
 *
 *   This function tries multiple strategies to find an emoji font:
 *   1. Check font family names for emoji indicators
 *   2. Check for high coverage of emoji codepoints
 *   3. Check for specific emoji fonts by name
 *
 *   Only monochrome (outline) faces are considered here.  Color bitmap
 *   faces are chosen by GetColorEmojiFaceIndex() for color-presentation
 *   runs (see PickEmojiFaceForRun()); this function is the fallback for
 *   text-presentation symbols and for systems with no color emoji font.
 *
 * Results:
 *   Face index (0..nfaces-1) that supports emoji, or 0 as fallback.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static int
GetEmojiFaceIndex(WaylandFont *fontPtr)
{
    if (!fontPtr || fontPtr->nfaces <= 0) return 0;

    /* Common emoji test codepoints - more extensive set. */
    FcChar32 emojiTestPoints[] = {
        0x1F600, /* Grinning face */
        0x1F602, /* Face with tears of joy */
        0x1F60D, /* Smiling face with heart-eyes */
        0x1F44D, /* Thumbs up */
        0x1F64F, /* Folded hands */
        0x1F680, /* Rocket */
        0x2600,  /* Sun */
        0x260E,  /* Telephone */
        0x261D,  /* Pointing hand */
        0x270A,  /* Raised fist */
        0x2728,  /* Sparkles */
        0x2B50,  /* Star */
        0x1F3A8, /* Artist palette */
        0x1F4A9, /* Pile of poo */
        0x1F525, /* Fire */
        0x1F4B0, /* Money bag */
        0x1F3C6, /* Trophy */
        0x1F3C8, /* Football */
        0x1F3E0, /* House */
        0x1F4BB  /* Laptop */
    };
    int numTestPoints = sizeof(emojiTestPoints) / sizeof(emojiTestPoints[0]);

    /*
     * First pass: look for a monochrome emoji font by family name.
     * NanoVG rasterizes via stb_truetype, which only reads classic
     * 'glyf' outlines - it cannot draw color bitmap (CBDT/CBLC) or
     * COLR/CPAL glyphs at all, so color emoji fonts are never usable
     * here and are explicitly skipped even if one happens to be
     * installed on the system.
     */
    for (int fi = 0; fi < fontPtr->nfaces; fi++) {
        FcPattern *pat = fontPtr->faces[fi].source;
        if (!pat) continue;

        FcChar8 *family = NULL;
        if (FcPatternGetString(pat, FC_FAMILY, 0, &family) != FcResultMatch ||
            !family) {
            continue;
        }
        const char *fam = (const char *)family;
        bool looksLikeEmoji =
            strcasestr(fam, "emoji") ||
            strcasestr(fam, "twemoji") ||
            strcasestr(fam, "emojione") ||
            strcasestr(fam, "symbola");
        if (!looksLikeEmoji) continue;
        if (IsColorFcPattern(pat)) continue;

        /* Verify it actually has emoji coverage. */
        FcCharSet *cs = fontPtr->faces[fi].charset;
        if (cs) {
            int score = 0;
            for (int i = 0; i < numTestPoints && i < 8; i++) {
                if (FcCharSetHasChar(cs, emojiTestPoints[i])) {
                    score++;
                }
            }
            if (score >= 2) {
                return fi;
            }
        }
    }

    /*
     * Second pass: try to find any face that covers many emoji codepoints,
     * but still require the family name to look emoji/symbol-related so
     * an ordinary sans/serif font that merely happens to carry a couple of
     * dingbat glyphs can't be mistaken for a dedicated emoji font (that
     * produces the wrong, non-color, badly-metriced glyphs).
     */
    int bestFace = -1;
    int bestScore = 0;

    for (int fi = 0; fi < fontPtr->nfaces; fi++) {
        FcCharSet *cs = fontPtr->faces[fi].charset;
        if (!cs) continue;

        FcPattern *pat = fontPtr->faces[fi].source;
        FcChar8 *family = NULL;
        if (pat) FcPatternGetString(pat, FC_FAMILY, 0, &family);
        bool nameHint = family &&
            (strcasestr((const char *)family, "emoji") ||
             strcasestr((const char *)family, "symbol") ||
             strcasestr((const char *)family, "dingbat"));
        if (!nameHint) continue;
        if (IsColorFcPattern(pat)) continue;

        int score = 0;
        for (int i = 0; i < numTestPoints; i++) {
            if (FcCharSetHasChar(cs, emojiTestPoints[i])) {
                score++;
            }
        }

        if (score > bestScore) {
            bestScore = score;
            bestFace = fi;
        }
    }

    /* Require a majority of the test codepoints, not just a handful. */
    if (bestFace >= 0 && bestScore >= (numTestPoints / 2)) {
        return bestFace;
    }

    /*
     * Third pass: try specific monochrome emoji font paths as a last
     * resort. Color emoji files (NotoColorEmoji.ttf etc.) are deliberately
     * not listed here - stb_truetype can't rasterize their glyph tables,
     * so matching one would just produce blank glyphs again.
     */
    static const char *emojiFontPaths[] = {
        "/usr/share/fonts/truetype/noto/NotoEmoji-Regular.ttf",
        "/usr/share/fonts/noto/NotoEmoji-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoEmoji-Regular.ttf",
        "/usr/share/fonts/truetype/ancient-scripts/Symbola.ttf",
        "/usr/share/fonts/truetype/symbola/Symbola.ttf",
        NULL
    };

    /* Check if any of the faces already loaded match these paths. */
    for (int fi = 0; fi < fontPtr->nfaces; fi++) {
        if (fontPtr->faces[fi].filePath) {
            for (int p = 0; emojiFontPaths[p]; p++) {
                if (strstr(fontPtr->faces[fi].filePath, emojiFontPaths[p]) ||
                    strstr(emojiFontPaths[p], fontPtr->faces[fi].filePath)) {
                    return fi;
                }
            }
        }
    }

    /* Fallback: primary face. */
    return 0;
}

/*
 *----------------------------------------------------------------------
 * GetBidiRuns --
 *
 *   Analyse a UCS-4 array with SheenBidi and return level runs in visual
 *   order.  Mirrors the identical function in tkUnixBidiFont.c.
 *
 * Results:
 *   Number of runs written into 'runs' array (at most maxRuns).
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static int
GetBidiRuns(
	    FcChar32 *ucs4,
	    int charCount,
	    BidiRun *runs,
	    int maxRuns)
{
    if (charCount <= 0) {
        runs[0].offset = 0;
        runs[0].len    = 0;
        runs[0].isRTL  = 0;
        return 1;
    }

    /* Fast path: no strong RTL characters. */
    int needsBidi = 0;
    for (int i = 0; i < charCount; i++) {
        if (ucs4[i] >= 0x0590) { needsBidi = 1; break; }
    }
    if (!needsBidi) {
        runs[0].offset = 0;
        runs[0].len    = charCount;
        runs[0].isRTL  = 0;
        return 1;
    }

    SBCodepointSequence seq = {
        SBStringEncodingUTF32, ucs4, (SBUInteger)charCount
    };
    SBAlgorithmRef algo = SBAlgorithmCreate(&seq);
    SBParagraphRef para = SBAlgorithmCreateParagraph(algo, 0,
						     (SBUInteger)charCount, SBLevelDefaultLTR);
    SBLineRef      line = SBParagraphCreateLine(para, 0, (SBUInteger)charCount);

    SBUInteger       runCount = SBLineGetRunCount(line);
    const SBRun     *bidiRuns = SBLineGetRunsPtr(line);

    int outRuns = 0;
    for (int i = 0; i < (int)runCount && outRuns < maxRuns; i++) {
        runs[outRuns].offset = (int)bidiRuns[i].offset;
        runs[outRuns].len    = (int)bidiRuns[i].length;
        runs[outRuns].isRTL  = (bidiRuns[i].level & 1);
        outRuns++;
    }

    SBLineRelease(line);
    SBParagraphRelease(para);
    SBAlgorithmRelease(algo);

    return outRuns > 0 ? outRuns : 1;
}

/*
 *----------------------------------------------------------------------
 * GetRunFaceIndex --
 *
 *   Choose the best WaylandFtFace for the first character of a run.
 *   Uses the direct-mapped 64-slot cache from WaylandShaper.
 *
 *   Emoji characters are always routed to the emoji face to ensure
 *   proper rendering of emoji sequences and to prevent partial
 *   coverage from non-emoji fonts.
 *
 *   This function preserves the logical font's primary face (whether
 *   serif, sans-serif, or monospace) and only falls back to a
 *   different face if the primary cannot cover the character.
 *
 * Results:
 *   Index of the face (0..nfaces-1) that supports the character.
 *
 * Side effects:
 *   Updates the character-to-face cache.
 *----------------------------------------------------------------------
 */

 static int
GetRunFaceIndex(
		WaylandFont *fontPtr,
		FcChar32 *ucs4Chars,
                int runStart,
		int runLen)
{
    if (runLen <= 0 || runStart < 0) return 0;

    FcChar32      uc       = ucs4Chars[runStart];

    /* Emoji always uses the emoji face. */
    if (IsEmoji(uc)) {
        int emojiFace = GetEmojiFaceIndex(fontPtr);
        if (emojiFace > 0) {
            return emojiFace;
        }
        return 0;
    }

    WaylandShaper *shaper  = &fontPtr->shaper;
    int            cacheIdx = uc & 63;

    if (shaper->charCache[cacheIdx].uc == uc) {
        return shaper->charCache[cacheIdx].faceIdx;
    }

    /* First check if the primary face covers this character. */
    if (fontPtr->nfaces > 0 && fontPtr->faces[0].charset &&
        FcCharSetHasChar(fontPtr->faces[0].charset, uc)) {
        shaper->charCache[cacheIdx].uc = uc;
        shaper->charCache[cacheIdx].faceIdx = 0;
        return 0;
    }

    /* Primary doesn't cover it - find the first face that does. */
    for (int fi = 1; fi < fontPtr->nfaces; fi++) {
        if (fontPtr->faces[fi].charset &&
            FcCharSetHasChar(fontPtr->faces[fi].charset, uc)) {
            shaper->charCache[cacheIdx].uc = uc;
            shaper->charCache[cacheIdx].faceIdx = fi;
            return fi;
        }
    }

    shaper->charCache[cacheIdx].uc      = uc;
    shaper->charCache[cacheIdx].faceIdx = 0;
    return 0;
}


/*
 *----------------------------------------------------------------------
 * FaceCoversRange --
 *
 *   Check whether a face of the font has all the characters ucs4[start]
 *   ... ucs4[end - 1].
 *
 * Results:
 *   true if it has them, false otherwise (also for an invalid index).
 *----------------------------------------------------------------------
 */

static bool
FaceCoversRange(
    WaylandFont *fontPtr,
    int faceIndex,
    const FcChar32 *ucs4,
    int start,
    int end)
{
    FcCharSet *cs;

    if (faceIndex < 0 || faceIndex >= fontPtr->nfaces) {
        return false;
    }
    cs = fontPtr->faces[faceIndex].charset;
    if (cs == NULL) {
        return false;
    }
    for (int i = start; i < end; i++) {
        if (!FcCharSetHasChar(cs, ucs4[i])) {
            return false;
        }
    }
    return true;
}

/*
 *----------------------------------------------------------------------
 * FindFaceCoveringRange --
 *
 *   Find a face index that covers all characters in the given UCS-4 range.
 *   This is used to select a single font for an entire sub-run, avoiding
 *   face changes that would break combining marks (which have INHERITED script).
 *
 *   If any character in the range is an emoji, the emoji face is used
 *   for the entire range to ensure that emoji sequences (ZWJ, skin tones,
 *   flags) remain in a single font and shape correctly.
 *
 *   This function preserves the logical font's primary face and only
 *   falls back to other faces when the primary lacks coverage.
 *
 * Results:
 *   Face index (0..nfaces-1) that covers all characters, or 0 as fallback.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static int
FindFaceCoveringRange(
    WaylandFont *fontPtr,
    FcChar32 *ucs4,
    int start,
    int len)
{
    if (len <= 0) return 0;

    /* First, check if this is a combining character sequence that should be kept together. */
    bool hasEmoji = false;
    bool hasNonEmoji = false;
    for (int i = start; i < start + len; i++) {
        if (IsEmoji(ucs4[i])) {
            hasEmoji = true;
        } else {
            hasNonEmoji = true;
        }
    }

    /* If the range has both emoji and non-emoji, try primary first. */
    if (hasEmoji && hasNonEmoji) {
        /*
         * Check primary face first. Coverage must be verified for
         * EVERY character in the range, emoji included.
         */
        if (fontPtr->nfaces > 0 && fontPtr->faces[0].charset) {
            int ok = 1;
            FcCharSet *cs = fontPtr->faces[0].charset;
            for (int i = start; i < start + len; i++) {
                if (!FcCharSetHasChar(cs, ucs4[i])) {
                    ok = 0;
                    break;
                }
            }
            if (ok) return 0;
        }

        /* Then try other faces -- same full-coverage requirement. */
        for (int fi = 1; fi < fontPtr->nfaces; fi++) {
            FcCharSet *cs = fontPtr->faces[fi].charset;
            if (!cs) continue;

            int ok = 1;
            for (int i = start; i < start + len; i++) {
                if (!FcCharSetHasChar(cs, ucs4[i])) {
                    ok = 0;
                    break;
                }
            }
            if (ok) return fi;
        }
        /*
         * No single face covers both the plain text and the emoji in this
         * range (the overwhelmingly common case) -- fall through to
         * emoji-only handling below so at least glyphs and metrics come
         * from one consistent, actually-emoji-capable face rather than
         * silently defaulting to a face with no emoji coverage.
         */
    }

    /*
     * If any character in the range is an emoji, use the emoji face for
     * emoji-only runs -- if it has them.  Symbols such as U+2603 count as
     * emoji, but the emoji face may be missing or may not cover them; then
     * look for a face which does, as for other characters.
     */
    if (hasEmoji && !hasNonEmoji) {
        int emojiFace = GetEmojiFaceIndex(fontPtr);
        if (FaceCoversRange(fontPtr, emojiFace, ucs4, start, start + len)) {
            return emojiFace;
        }
    }

    /* First check if primary face covers all characters. */
    if (fontPtr->nfaces > 0 && fontPtr->faces[0].charset) {
        int ok = 1;
        FcCharSet *cs = fontPtr->faces[0].charset;
        for (int i = start; i < start + len; i++) {
            if (!FcCharSetHasChar(cs, ucs4[i])) {
                ok = 0;
                break;
            }
        }
        if (ok) return 0;
    }

    /* Second pass: any other face that covers all characters. */
    for (int fi = 1; fi < fontPtr->nfaces; fi++) {
        FcCharSet *cs = fontPtr->faces[fi].charset;
        if (!cs) continue;
        int ok = 1;
        for (int i = start; i < start + len; i++) {
            if (!FcCharSetHasChar(cs, ucs4[i])) {
                ok = 0;
                break;
            }
        }
        if (ok) return fi;
    }

    return 0; /* Fallback to primary face. */
}

/*
 *----------------------------------------------------------------------
 * GetHbFont --
 *
 *   Lazily create a HarfBuzz font for face faceIndex.
 *   The result is cached in WaylandFtFace.hbFont.
 *
 * Results:
 *   Pointer to hb_font_t, or NULL on failure.
 *
 * Side effects:
 *   Loads font face and creates HarfBuzz font if not already done.
 *----------------------------------------------------------------------
 */

static hb_font_t *
GetHbFont(
	  WaylandFont *fontPtr,
	  int faceIndex) {
    if (faceIndex < 0 || faceIndex >= fontPtr->nfaces) return NULL;
    WaylandFtFace *face = &fontPtr->faces[faceIndex];

    if (face->isLoaded) return face->hbFont;

    if (!face->filePath) {
        face->isLoaded = 1;
        return NULL;
    }

    face->hbBlob = hb_blob_create_from_file(face->filePath);
    if (!face->hbBlob || hb_blob_get_length(face->hbBlob) == 0) {
        if (face->hbBlob) { hb_blob_destroy(face->hbBlob); face->hbBlob = NULL; }
        face->isLoaded = 1;
        return NULL;
    }

    face->hbFace = hb_face_create(face->hbBlob, (unsigned)face->faceIndex);
    if (!face->hbFace) {
        hb_blob_destroy(face->hbBlob);
        face->hbBlob   = NULL;
        face->isLoaded = 1;
        return NULL;
    }

    face->hbFont = hb_font_create(face->hbFace);
    if (!face->hbFont) {
        hb_face_destroy(face->hbFace);
        hb_blob_destroy(face->hbBlob);
        face->hbFace   = NULL;
        face->hbBlob   = NULL;
        face->isLoaded = 1;
        return NULL;
    }

    hb_ot_font_set_funcs(face->hbFont);   /* use OpenType hmtx / glyf metrics */

    /*
     * Scale is in HarfBuzz 26.6 fixed-point units (1/64 px).
     * This tells HarfBuzz what pixel size to use when computing
     * advances and offsets from the font's OpenType tables.
     */
    int scale = (int)(fontPtr->pixelSize * 64 + 0.5);
    hb_font_set_scale(face->hbFont, scale, scale);

    face->isLoaded = 1;
    return face->hbFont;
}

/*
 * Color emoji support (bitmap strikes: CBDT/CBLC and sbix)
 *
 * stb_truetype/NanoVG can only rasterize 'glyf'/CFF outlines, so color
 * emoji fonts take a separate path:
 *
 *   1. HarfBuzz shapes the emoji run exactly as before (ZWJ sequences,
 *      flags, skin tones and tag sequences collapse to one glyph ID via
 *      the font's GSUB).
 *   2. For each shaped glyph, hb_ot_color_glyph_reference_png() returns
 *      the PNG strike, stb_image decodes it, and the pixels are
 *      premultiplied once and cached on the CPU.
 *   3. The bitmap is uploaded to the current NVGcontext on demand
 *      (nvgCreateImageRGBA) and drawn as an image-pattern quad.  It is
 *      therefore affected by the same nvgScissor / nvgTranslate /
 *      nvgRotate state as ordinary text, and is not tinted by the GC
 *      foreground color.
 *
 * Image handles belong to one NVGcontext.  Popups destroy and recreate
 * their context, so every cached handle is purged from
 * TkWaylandFontContextDestroyed() (via ColorGlyphContextDestroyed()).
 *
 */


/*
 *----------------------------------------------------------------------
 * IsEmojiPresentation --
 *
 *   True if the codepoint has the Unicode Emoji_Presentation property,
 *   i.e. it is drawn as a color emoji by default without U+FE0F.
 *   Now implemented via mojibake, shared with generic/tkFont.c.
 *
 * Results:
 *   True if the codepoint has Emoji_Presentation=Yes.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsEmojiPresentation(FcChar32 uc)
{
    return mjb_codepoint_is_emoji_presentation((mjb_codepoint) uc);
}

/*
 *----------------------------------------------------------------------
 * EmojiKindAt --
 *
 *   Classify ucs4[idx] for face selection and subrun splitting.
 *
 * Results:
 *   EMOJI_KIND_NONE  - not an emoji codepoint.
 *   EMOJI_KIND_TEXT  - emoji-range codepoint with text presentation
 *                      (e.g. (c), (R), U+25A0, U+2600 without FE0F).
 *                      Drawn with the monochrome emoji face as before.
 *   EMOJI_KIND_COLOR - color presentation: Emoji_Presentation=Yes, or
 *                      followed by U+FE0F or a skin tone modifier, or a
 *                      ZWJ/tag/variation selector continuing such a
 *                      sequence.
 *
 *   ZWJ and tag characters inherit the kind of the character before
 *   them so a ZWJ sequence is never split across faces.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

enum { EMOJI_KIND_NONE = 0, EMOJI_KIND_TEXT = 1, EMOJI_KIND_COLOR = 2 };

static int
EmojiKindAt(const FcChar32 *ucs4, int idx, int count)
{
    if (idx < 0 || idx >= count) {
        return EMOJI_KIND_NONE;
    }
    if (!IsEmoji(ucs4[idx])) {
        /* Keycap sequence: ASCII base followed by VS16 or U+20E3. */
        if (IsKeycapBase(ucs4[idx]) && idx + 1 < count
                && (ucs4[idx + 1] == 0xFE0F || ucs4[idx + 1] == 0x20E3)) {
            return EMOJI_KIND_COLOR;
        }
        return EMOJI_KIND_NONE;
    }

    /*
     * The character after a ZWJ inside a color cluster belongs to the
     * cluster, whatever its own presentation (e.g. U+2642 or U+2695
     * without VS16 in a profession sequence); TkFontEmojiContinuation()
     * does not cover it, so this rule lives here.
     */
    if (idx > 0 && ucs4[idx - 1] == 0x200D
            && EmojiKindAt(ucs4, idx - 1, count) == EMOJI_KIND_COLOR) {
        return EMOJI_KIND_COLOR;
    }

    /*
     * Walk back over generic continuation characters (ZWJ, VS16/VS15,
     * keycap, tags, skin-tone modifiers inside a cluster) to the
     * owning base character.  Uses TkFontEmojiContinuation() from
     * generic/tkFont.c, shared with the Windows engine and the
     * Unix Bidi engine (font-48.1 to 48.5).
     */
    int j = idx;
    for (;;) {
        FcChar32 cur = ucs4[j];
        if (j > 0 && TkFontEmojiContinuation((int)cur, 1)) {
            if (IsEmoji(ucs4[j - 1])
                    || (IsKeycapBase(ucs4[j - 1])
                        && (cur == 0xFE0F || cur == 0x20E3))) {
                j--;
                continue;
            }
            /* Lone continuation (e.g. stray ZWJ/VS) - treat as TEXT
             * so it does not force color face. */
            if (cur == 0xFE0E || cur == 0x200D || cur == 0x20E3
                    || (cur >= 0xE0020 && cur <= 0xE007F)) {
                return EMOJI_KIND_TEXT;
            }
            break;
        }
        break;
    }

    FcChar32 uc = ucs4[j];
    if (uc == 0xFE0F) return EMOJI_KIND_COLOR;
    if (uc == 0xFE0E) return EMOJI_KIND_TEXT;

    int next = -1;
    if (j + 1 < count) {
        next = (int) ucs4[j + 1];
    }

    /*
     * Generic UTS #51 presentation via mojibake, same as
     * TkFontEmojiPresentation() in tkFont.c:
     *   0 = text presentation (VS15 forces text)
     *   1 = emoji presentation by default (color preferred)
     *   2 = VS16 after emoji (heart + VS16, keycap) - color over text
     * This is what Tk test suite expects on
     * every platform, handled via HarfBuzz on Wayland.
     */
    int pres = TkFontEmojiPresentation((int) uc, next);
    if (pres == 2) return EMOJI_KIND_COLOR;
    if (pres == 0) return EMOJI_KIND_TEXT;
    /* pres == 1 => emoji presentation by default, but still check
     * if next is skin-tone modifier - that also forces color. */
    if (next >= 0x1F3FB && next <= 0x1F3FF) return EMOJI_KIND_COLOR;
    return EMOJI_KIND_COLOR; /* pres == 1 */

    /* Fallback for non-presentation emoji that are still emoji range
     * but default to text (e.g. U+00A9 without VS16) */
}

/*
 *----------------------------------------------------------------------
 * IsColorBitmapFace --
 *
 *   True if face faceIndex is a color font whose glyphs are PNG strikes
 *   HarfBuzz can hand back (CBDT/CBLC format 17/18/19, or sbix/png).
 *   COLR/CPAL-only fonts are NOT reported: they still go through
 *   stb_truetype and render as their monochrome base outlines.
 *
 * Results:
 *   True if the face is a color bitmap face.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsColorBitmapFace(
    WaylandFont *fontPtr,
    int faceIndex)
{
#if WL_COLOR_EMOJI
    if (!fontPtr || faceIndex < 0 || faceIndex >= fontPtr->nfaces) {
        return false;
    }
    hb_font_t *hf = GetHbFont(fontPtr, faceIndex);
    return hf && hb_ot_color_has_png(hb_font_get_face(hf));
#else
    (void)fontPtr; (void)faceIndex;
    return false;
#endif
}

/*
 *----------------------------------------------------------------------
 * GetColorEmojiFaceIndex --
 *
 *   Find a color bitmap face that covers every base codepoint in
 *   ucs4[start..end).  ZWJ, variation selectors and tag characters are
 *   ignored for the coverage test (they are consumed by GSUB).
 *
 * Results:
 *   Face index, or -1 if there is no such face.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static int
GetColorEmojiFaceIndex(
    WaylandFont *fontPtr,
    const FcChar32 *ucs4,
    int start,
    int end)
{
#if WL_COLOR_EMOJI
    for (int fi = 0; fi < fontPtr->nfaces; fi++) {
        WaylandFtFace *face = &fontPtr->faces[fi];
        if (!face->source || !IsColorFcPattern(face->source)) continue;
        if (!IsColorBitmapFace(fontPtr, fi)) continue;

        /* Unknown coverage: do not guess, the glyphs could be .notdef. */
        if (!face->charset) continue;

        bool ok = true;
        for (int i = start; i < end && ok; i++) {
            FcChar32 uc = ucs4[i];
            /* Use generic continuation - VS, ZWJ, keycap, tags are
             * consumed by HarfBuzz GSUB, not needing charset coverage. */
            if (TkFontEmojiContinuation((int)uc, 1)) {
                continue;
            }
            if (!FcCharSetHasChar(face->charset, uc)) ok = false;
        }
        if (ok) return fi;
    }
#else
    (void)fontPtr; (void)ucs4; (void)start; (void)end;
#endif
    return -1;
}

/*
 *----------------------------------------------------------------------
 * PickEmojiFaceForRun --
 *
 *   Face selection for a subrun made only of emoji-range codepoints.
 *   Color-presentation runs use a color bitmap face when one covers the
 *   whole run; everything else (text-presentation symbols, or no color
 *   face installed) uses the monochrome emoji face as before.
 *
 * Results:
 *   Face index to use for the run.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static int
PickEmojiFaceForRun(
    WaylandFont *fontPtr,
    const FcChar32 *ucs4,
    int start,
    int end,
    int count)
{
    if (start < end && EmojiKindAt(ucs4, start, count) == EMOJI_KIND_COLOR) {
        int ci = GetColorEmojiFaceIndex(fontPtr, ucs4, start, end);
        if (ci >= 0) return ci;
    }

    /*
     * Text-presentation symbols (such as U+2603) are drawn with the emoji
     * face only if it has them, otherwise with a face which has them.
     */
    int fi = GetEmojiFaceIndex(fontPtr);
    if (!FaceCoversRange(fontPtr, fi, ucs4, start, end)) {
        return FindFaceCoveringRange(fontPtr, (FcChar32 *)ucs4, start,
                end - start);
    }
    return fi;
}

/*
 *----------------------------------------------------------------------
 * Color glyph cache
 *
 *   CPU side: decoded, premultiplied RGBA keyed by (file, ttc index,
 *   glyph id).  A strike is size independent, so one entry serves every
 *   font size.  Fixed number of slots, least recently used replaced.
 *
 *   GPU side: each slot remembers one NanoVG image handle per
 *   NVGcontext.  Handles of an evicted slot are not deleted at once: a
 *   frame may still have queued draw calls that reference them, so
 *   deletion is deferred by COLOR_DELETE_DELAY draw calls and performed
 *   from DrawColorGlyph() while that context is current.
 *----------------------------------------------------------------------
 */

#if WL_COLOR_EMOJI

#define COLOR_CACHE_SLOTS    384
#define COLOR_TEX_PER_SLOT   4
#define COLOR_DELETE_DELAY   4096
#define COLOR_MAX_DIM        1024

typedef struct ColorGlyphSlot {
    char          *path;        /* strdup'd font file; NULL => slot free. */
    int            ttcIndex;
    unsigned       gid;
    int            w, h;        /* 0 x 0 with px == NULL: no bitmap.      */
    unsigned char *px;          /* premultiplied RGBA.                    */
    unsigned long  stamp;       /* LRU clock.                             */
    int            nextTex;
    struct {
        NVGcontext *vg;
        int         id;
    } tex[COLOR_TEX_PER_SLOT];
} ColorGlyphSlot;

typedef struct ColorPendingDelete {
    NVGcontext *vg;
    int         id;
    unsigned long due;
    struct ColorPendingDelete *next;
} ColorPendingDelete;

static ColorGlyphSlot      gColorSlots[COLOR_CACHE_SLOTS];
static ColorPendingDelete *gColorPending = NULL;
static unsigned long       gColorClock = 0;

/*
 *----------------------------------------------------------------------
 * ColorQueueDelete --
 *
 *   Schedule a NanoVG image handle for deferred deletion.  Handles are
 *   not deleted immediately because the current frame may still have
 *   queued draw calls that reference them; deletion happens from
 *   ColorFlushPending() once the LRU clock has advanced by
 *   COLOR_DELETE_DELAY.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Allocates a ColorPendingDelete node (leaked if malloc fails).
 *----------------------------------------------------------------------
 */
static void
ColorQueueDelete(NVGcontext *vg, int id)
{
    ColorPendingDelete *p;

    if (!vg || id <= 0) return;
    p = (ColorPendingDelete *)malloc(sizeof(*p));
    if (!p) return;
    p->vg   = vg;
    p->id   = id;
    p->due  = gColorClock + COLOR_DELETE_DELAY;
    p->next = gColorPending;
    gColorPending = p;
}

/*
 *----------------------------------------------------------------------
 * ColorFlushPending --
 *
 *   Delete any pending color-glyph image handles belonging to vg whose
 *   deferral delay has elapsed.  Called at the start of
 *   DrawColorGlyph() while vg is current.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Calls nvgDeleteImage() and frees list nodes.
 *----------------------------------------------------------------------
 */

static void
ColorFlushPending(NVGcontext *vg)
{
    ColorPendingDelete **pp = &gColorPending;

    while (*pp) {
        ColorPendingDelete *p = *pp;
        if (p->vg == vg && gColorClock >= p->due) {
            nvgDeleteImage(vg, p->id);
            *pp = p->next;
            free(p);
            continue;
        }
        pp = &p->next;
    }
}

/*
 *----------------------------------------------------------------------
 * ColorFreeSlot --
 *
 *   Release all resources owned by a color-glyph cache slot: queue each
 *   per-context NanoVG image handle for deferred deletion, free the
 *   strdup'd font path, release the decoded RGBA pixels, and zero the
 *   slot.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Frees memory and queues image handles for deletion.
 *----------------------------------------------------------------------
 */

static void
ColorFreeSlot(ColorGlyphSlot *s)
{
    for (int i = 0; i < COLOR_TEX_PER_SLOT; i++) {
        if (s->tex[i].vg) ColorQueueDelete(s->tex[i].vg, s->tex[i].id);
    }
    free(s->path);
    if (s->px) stbi_image_free(s->px);
    memset(s, 0, sizeof(*s));
}

/*
 *----------------------------------------------------------------------
 * ColorGlyphContextDestroyed --
 *
 *   Forget every image handle that belongs to vg.  Must be called
 *   before the context is destroyed (the renderer frees the textures
 *   itself); otherwise a recycled NVGcontext address would resolve to
 *   a handle that was never created in the new context.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Clears per-context image handles and pending-delete entries.
 *----------------------------------------------------------------------
 */

static void
ColorGlyphContextDestroyed(NVGcontext *vg)
{
    ColorPendingDelete **pp = &gColorPending;

    for (int i = 0; i < COLOR_CACHE_SLOTS; i++) {
        for (int t = 0; t < COLOR_TEX_PER_SLOT; t++) {
            if (gColorSlots[i].tex[t].vg == vg) {
                gColorSlots[i].tex[t].vg = NULL;
                gColorSlots[i].tex[t].id = 0;
            }
        }
    }
    while (*pp) {
        ColorPendingDelete *p = *pp;
        if (p->vg == vg) {
            *pp = p->next;
            free(p);
            continue;
        }
        pp = &p->next;
    }
}

/*
 *----------------------------------------------------------------------
 * DecodeColorGlyph --
 *
 *   Fetch the PNG strike for gid from HarfBuzz and decode it into a
 *   premultiplied RGBA buffer owned by the slot.
 *
 * Results:
 *   None.  On success, s->px/s->w/s->h are populated; on failure
 *   they are left untouched.
 *
 * Side effects:
 *   Allocates and stores a decoded bitmap in the slot.
 *----------------------------------------------------------------------
 */

static void
DecodeColorGlyph(
    WaylandFont *fontPtr,
    int faceIndex,
    hb_codepoint_t gid,
    ColorGlyphSlot *s)
{
    hb_font_t *hf = GetHbFont(fontPtr, faceIndex);
    if (!hf || gid == 0) return;

    hb_blob_t *png = hb_ot_color_glyph_reference_png(hf, gid);
    unsigned int len = 0;
    const char *data = png ? hb_blob_get_data(png, &len) : NULL;
    if (!data || len == 0) {
        if (png) hb_blob_destroy(png);
        return;
    }

    int w = 0, h = 0, n = 0;
    unsigned char *px = stbi_load_from_memory((const unsigned char *)data,
                                              (int)len, &w, &h, &n, 4);
    hb_blob_destroy(png);
    if (!px) return;
    if (w <= 0 || h <= 0 || w > COLOR_MAX_DIM || h > COLOR_MAX_DIM) {
        stbi_image_free(px);
        return;
    }

    /* NanoVG is told the image is premultiplied (see ColorSlotImage). */
    for (size_t i = 0, cnt = (size_t)w * (size_t)h; i < cnt; i++) {
        unsigned char *p = px + 4 * i;
        unsigned a = p[3];
        if (a != 255) {
            p[0] = (unsigned char)((p[0] * a + 127) / 255);
            p[1] = (unsigned char)((p[1] * a + 127) / 255);
            p[2] = (unsigned char)((p[2] * a + 127) / 255);
        }
    }
    s->px = px;
    s->w  = w;
    s->h  = h;
}

/*
 *----------------------------------------------------------------------
 * GetColorGlyphSlot --
 *
 *   Look up (or create) the CPU-side color-glyph cache entry for
 *   (file, TTC index, glyph ID).  A strike is size-independent, so a
 *   single entry serves every font size.  Uses a fixed number of slots
 *   with least-recently-used replacement; eviction goes through
 *   ColorFreeSlot().
 *
 * Results:
 *   Pointer to the cache slot, or NULL if the face has no file path
 *   or the slot's font path could not be duplicated.
 *
 * Side effects:
 *   May evict an LRU slot, freeing its resources.
 *----------------------------------------------------------------------
 */

static ColorGlyphSlot *
GetColorGlyphSlot(
    WaylandFont *fontPtr,
    int faceIndex,
    hb_codepoint_t gid)
{
    WaylandFtFace  *face = &fontPtr->faces[faceIndex];
    ColorGlyphSlot *freeSlot = NULL, *lru = NULL;

    if (!face->filePath) return NULL;
    gColorClock++;

    for (int i = 0; i < COLOR_CACHE_SLOTS; i++) {
        ColorGlyphSlot *s = &gColorSlots[i];
        if (!s->path) {
            if (!freeSlot) freeSlot = s;
            continue;
        }
        if (s->gid == gid && s->ttcIndex == face->faceIndex &&
                strcmp(s->path, face->filePath) == 0) {
            s->stamp = gColorClock;
            return s;
        }
        if (!lru || s->stamp < lru->stamp) lru = s;
    }

    ColorGlyphSlot *s = freeSlot;
    if (!s) {
        s = lru;
        ColorFreeSlot(s);
    }
    s->path = strdup(face->filePath);
    if (!s->path) return NULL;
    s->ttcIndex = face->faceIndex;
    s->gid      = gid;
    s->stamp    = gColorClock;
    DecodeColorGlyph(fontPtr, faceIndex, gid, s);   /* may leave px NULL */
    return s;
}

/*
 *----------------------------------------------------------------------
 * ColorSlotImage --
 *
 *   Return the NanoVG image handle for the slot in the given context,
 *   uploading the decoded RGBA pixels via nvgCreateImageRGBA() on
 *   first use.  Each slot caches up to COLOR_TEX_PER_SLOT per-context
 *   handles; when that many distinct contexts have been seen, the
 *   oldest handle is queued for deletion and reused.
 *
 * Results:
 *   NanoVG image handle, or -1 on failure.
 *
 * Side effects:
 *   May upload a texture to the GPU and queue an old handle for
 *   deletion.
 *----------------------------------------------------------------------
 */

static int
ColorSlotImage(
    NVGcontext *vg,
    ColorGlyphSlot *s)
{
    int empty = -1;

    for (int i = 0; i < COLOR_TEX_PER_SLOT; i++) {
        if (s->tex[i].vg == vg) return s->tex[i].id;
        if (!s->tex[i].vg && empty < 0) empty = i;
    }
    int id = nvgCreateImageRGBA(vg, s->w, s->h,
                                NVG_IMAGE_PREMULTIPLIED |
                                NVG_IMAGE_GENERATE_MIPMAPS, s->px);
    if (id <= 0) return -1;
    if (empty < 0) {
        empty = s->nextTex++ % COLOR_TEX_PER_SLOT;
        ColorQueueDelete(s->tex[empty].vg, s->tex[empty].id);
    }
    s->tex[empty].vg = vg;
    s->tex[empty].id = id;
    return id;
}

#else

/*
 *----------------------------------------------------------------------
 * ColorGlyphContextDestroyed --
 *
 *   Stub for builds with WL_COLOR_EMOJI disabled.  Does nothing; the
 *   color-glyph cache does not exist in that configuration.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static void
ColorGlyphContextDestroyed(NVGcontext *vg)
{
    (void)vg;
}

#endif /* WL_COLOR_EMOJI */

/*
 *----------------------------------------------------------------------
 * DrawColorGlyph --
 *
 *   Draw one shaped glyph of a color bitmap face with its pen origin at
 *   (penX, penY) in the current NanoVG transform (y down, baseline).
 *   advancePx is HarfBuzz's advance for the glyph and is only used if
 *   HarfBuzz reports no usable extents.
 *
 *   The glyph is scaled so the strike matches HarfBuzz's metrics for
 *   the font's pixel size (HarfBuzz scales CBDT/sbix extents from the
 *   strike's ppem to the font scale).
 *
 * Results:
 *   True if something was drawn.
 *
 * Side effects:
 *   Replaces the NanoVG fill paint; the caller must restore its fill
 *   color afterwards.
 *----------------------------------------------------------------------
 */

static bool
DrawColorGlyph(
    NVGcontext *vg,
    WaylandFont *fontPtr,
    int faceIndex,
    hb_codepoint_t gid,
    float penX,
    float penY,
    float advancePx,
    float alpha)
{
#if WL_COLOR_EMOJI
    if (!vg || faceIndex < 0 || faceIndex >= fontPtr->nfaces) return false;

    ColorFlushPending(vg);

    ColorGlyphSlot *s = GetColorGlyphSlot(fontPtr, faceIndex, gid);
    if (!s || !s->px) return false;

    int img = ColorSlotImage(vg, s);
    if (img <= 0) return false;

    float em = (float)fontPtr->pixelSize;
    float dx, dy, dw, dh;
    bool haveExt = false;

    hb_font_t *hf = GetHbFont(fontPtr, faceIndex);
    hb_glyph_extents_t ext;
    if (hf && hb_font_get_glyph_extents(hf, gid, &ext) &&
            ext.width > 0 && ext.height != 0) {
        dw = ext.width / 64.0f;
        dh = -ext.height / 64.0f;            /* HarfBuzz height is negative. */
        dx = penX + ext.x_bearing / 64.0f;
        dy = penY - ext.y_bearing / 64.0f;   /* HarfBuzz y is up.            */
        haveExt = (dw >= 0.25f * em && dw <= 4.0f * em &&
                   dh >= 0.25f * em && dh <= 4.0f * em);
    }
    if (!haveExt) {
        /* Fit the bitmap to the advance; sit it slightly below baseline. */
        dw = advancePx > 0.0f ? advancePx : em;
        dh = dw * (float)s->h / (float)s->w;
        dx = penX;
        dy = penY - 0.79f * dh;
    }

    /*
     * Keep the bitmap inside the line box.  Color emoji strikes are taller
     * than the metrics of most text fonts (Thai, CJK, ...), and Tk's text
     * widget (and ttk) clip each line to ascent + descent of the font in
     * use, so an unconstrained quad is cut off at the top and/or bottom.
     * Bounds are relative to penY, the glyph baseline.
     */
    {
        float asc  = (float)fontPtr->font.fm.ascent;
        float desc = (float)fontPtr->font.fm.descent;
        float room = asc + desc;

        if (room > 0.0f && dh > 0.0f
                && (dy < penY - asc || dy + dh > penY + desc)) {
            if (dh > room) {
                float sc = room / dh;
                float ndw = dw * sc;
                dx += (dw - ndw) / 2.0f;      /* shrink about the center. */
                dw  = ndw;
                dh  = room;
            }
            if (dy < penY - asc)       dy = penY - asc;
            if (dy + dh > penY + desc) dy = penY + desc - dh;
        }
    }

    NVGpaint paint = nvgImagePattern(vg, dx, dy, dw, dh, 0.0f, img, alpha);
    nvgBeginPath(vg);
    nvgRect(vg, dx, dy, dw, dh);
    nvgFillPaint(vg, paint);
    nvgFill(vg);
    return true;
#else
    (void)vg; (void)fontPtr; (void)faceIndex; (void)gid;
    (void)penX; (void)penY; (void)advancePx; (void)alpha;
    return false;
#endif
}

/*
 *----------------------------------------------------------------------
 * AppendFontsetFace --
 *
 *   Add a Fontconfig match to fontPtr->fontset and to fontPtr->faces,
 *   filling the WaylandFtFace the same way InitFont() does.  On success
 *   the fontset owns `match`; on failure the caller still owns it.
 *
 * Results:
 *   True on success, false on failure.
 *
 * Side effects:
 *   Grows fontPtr->faces by one entry and increments fontPtr->nfaces.
 *----------------------------------------------------------------------
 */

static bool
AppendFontsetFace(
    WaylandFont *fontPtr,
    FcPattern *match)
{
    if (!fontPtr->fontset || !match) return false;
    if (!FcFontSetAdd(fontPtr->fontset, match)) return false;

    WaylandFtFace *grown = (WaylandFtFace *)Tcl_Realloc(fontPtr->faces,
            (fontPtr->nfaces + 1) * sizeof(WaylandFtFace));
    WaylandFtFace *nf = &grown[fontPtr->nfaces];
    memset(nf, 0, sizeof(*nf));

    nf->source    = match;
    nf->nvgFontId = -1;

    FcCharSet *cs = NULL;
    if (FcPatternGetCharSet(match, FC_CHARSET, 0, &cs) == FcResultMatch) {
        nf->charset = FcCharSetCopy(cs);
    }
    FcChar8 *fcPath = NULL;
    if (FcPatternGetString(match, FC_FILE, 0, &fcPath) == FcResultMatch &&
            fcPath) {
        nf->filePath = strdup((char *)fcPath);
    }
    int fcIdx = 0;
    FcPatternGetInteger(match, FC_INDEX, 0, &fcIdx);
    nf->faceIndex = fcIdx;

    fontPtr->faces = grown;
    fontPtr->nfaces++;
    return true;
}

#if WL_COLOR_EMOJI

/*
 *----------------------------------------------------------------------
 * FontFileHasColorPng --
 *
 *   True if the font file behind pat has CBDT/sbix PNG strikes
 *   according to HarfBuzz.  Opens the file via hb_blob and checks
 *   hb_ot_color_has_png() on the face.
 *
 * Results:
 *   True if the file has PNG color strikes, false otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
FontFileHasColorPng(FcPattern *pat)
{
    FcChar8 *file = NULL;
    int idx = 0;
    bool has = false;

    if (FcPatternGetString(pat, FC_FILE, 0, &file) != FcResultMatch || !file) {
        return false;
    }
    FcPatternGetInteger(pat, FC_INDEX, 0, &idx);

    hb_blob_t *blob = hb_blob_create_from_file((const char *)file);
    if (blob && hb_blob_get_length(blob) > 0) {
        hb_face_t *face = hb_face_create(blob, (unsigned)(idx & 0xFFFF));
        if (face) {
            has = hb_ot_color_has_png(face);
            hb_face_destroy(face);
        }
    }
    if (blob) hb_blob_destroy(blob);
    return has;
}

#endif /* WL_COLOR_EMOJI */

/*
 *----------------------------------------------------------------------
 * EnsureColorEmojiFace --
 *
 *   FcFontSort ranks color fonts last (InitFont asks for FC_COLOR=false
 *   so faces[0] is never a color font) and MAX_FACES can truncate them
 *   away entirely.  Like the CJK probe in InitFont, make sure a color
 *   bitmap emoji face is present if the system has one.  The Fontconfig
 *   lookup is done once per process; each font gets its own duplicate
 *   of the pattern because the fontset destroys its patterns.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   May append a face to fontPtr->faces and to fontPtr->fontset.
 *----------------------------------------------------------------------
 */

static void
EnsureColorEmojiFace(WaylandFont *fontPtr)
{
#if WL_COLOR_EMOJI
    static const FcChar32 probe = 0x1F600;       /* GRINNING FACE */
    static bool       probed = false;
    static FcPattern *cached = NULL;

    for (int fi = 0; fi < fontPtr->nfaces; fi++) {
        WaylandFtFace *f = &fontPtr->faces[fi];
        if (f->source && f->charset && IsColorFcPattern(f->source) &&
                FcCharSetHasChar(f->charset, probe) &&
                FontFileHasColorPng(f->source)) {
            return;
        }
    }

    if (!probed) {
        probed = true;
        FcPattern *want = FcPatternCreate();
        if (want) {
            FcCharSet *cs = FcCharSetCreate();
            if (cs) {
                FcCharSetAddChar(cs, probe);
                FcPatternAddCharSet(want, FC_CHARSET, cs);
                FcCharSetDestroy(cs);
            }
#ifdef FC_COLOR
            FcPatternAddBool(want, FC_COLOR, FcTrue);
#endif
            FcPatternAddString(want, FC_FAMILY, (FcChar8 *)"Noto Color Emoji");
            FcConfigSubstitute(NULL, want, FcMatchPattern);
            FcDefaultSubstitute(want);

            FcResult res;
            FcPattern *match = FcFontMatch(NULL, want, &res);
            FcPatternDestroy(want);

            if (match) {
                FcCharSet *mcs = NULL;
                if (IsColorFcPattern(match) &&
                        FcPatternGetCharSet(match, FC_CHARSET, 0, &mcs)
                            == FcResultMatch && mcs &&
                        FcCharSetHasChar(mcs, probe) &&
                        FontFileHasColorPng(match)) {
                    cached = match;
                } else {
                    FcPatternDestroy(match);
                }
            }
        }
    }

    if (cached) {
        FcPattern *dup = FcPatternDuplicate(cached);
        if (dup && !AppendFontsetFace(fontPtr, dup)) {
            FcPatternDestroy(dup);
        }
    }
#else
    (void)fontPtr;
#endif
}

/*
 *----------------------------------------------------------------------
 * WaylandShaper_Init --
 *
 *   Initializes a WaylandShaper structure.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Allocates HarfBuzz buffer and clears caches.
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
WaylandShaper_Init(WaylandShaper *s)
{
    memset(s, 0, sizeof(*s));
    s->buffer = hb_buffer_create();
    for (int i = 0; i < CACHE_SLOTS; i++) s->cache[i].valid = 0;
    for (int i = 0; i < 64; i++) {
        s->charCache[i].uc      = 0;
        s->charCache[i].faceIdx = 0;
    }
}

/*
 *----------------------------------------------------------------------
 * WaylandShaper_Destroy --
 *
 *   Frees resources held by a WaylandShaper.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Destroys HarfBuzz buffer.
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
WaylandShaper_Destroy(WaylandShaper *s)
{
    if (s->buffer) {
        hb_buffer_destroy(s->buffer);
        s->buffer = NULL;
    }
}

/*
 *----------------------------------------------------------------------
 * WaylandShaper_ShapeString --
 *
 * Compatibility stub for ShapeStringImplementation.
 *
 * Results:
 *  Returns shaped string.
 *
 * Side effects:
 *  None.
 *
 *----------------------------------------------------------------------
 */

MODULE_SCOPE bool
WaylandShaper_ShapeString(
			  WaylandShaper     *shaper,
			  WaylandFont       *fontPtr,
			  const char        *source,
			  int                numBytes,
			  ShapedGlyphBuffer *buffer)
{
    return ShapeStringImpl(shaper, fontPtr, source, numBytes, buffer, false);
}

/*
 *----------------------------------------------------------------------
 * ShapeStringImpl --
 *
 *   Shape a UTF-8 string using HarfBuzz (with SheenBidi bidi analysis) and
 *   fill a ShapedGlyphBuffer.  For each glyph the cluster's UTF-8 bytes are
 *   stored so that NanoVG can render them cluster-by-cluster at the correct
 *   HarfBuzz-derived positions.
 *
 *   Fast path (IsSimpleOnly): skips SheenBidi and HarfBuzz; builds the
 *   glyph buffer by walking UTF-8 codepoints and recording cluster metadata.
 *   Advances are left at 0 and filled in by NanoVG during measurement/draw.
 *   ShapeStringImpl's forceFullShape skips that fast path: stippled
 *   text is drawn from glyph outlines and needs real glyph IDs and
 *   pen positions even for simple LTR text.
 *
 * Results:
 *   True on success, false on failure.
 *
 * Side effects:
 *   Updates the shaper's string cache.
 *----------------------------------------------------------------------
 */

static bool
ShapeStringImpl(
			  WaylandShaper     *shaper,
			  WaylandFont       *fontPtr,
			  const char        *source,
			  int                numBytes,
			  ShapedGlyphBuffer *buffer,
			  bool               forceFullShape)
{
    if (!shaper->buffer || !source || numBytes <= 0 || !buffer) return 0;

    buffer->glyphCount        = 0;
    buffer->indexCount        = 0;
    buffer->totalAdvance      = 0;
    buffer->clusterBreakCount = 0;

    /*
     * Fast path: simple LTR text (Latin, Kana, basic punctuation) with NO
     * combining marks. This path assigns x/y/advanceX = 0 for every glyph
     * -- real positions are computed by the caller via NanoVG (e.g. a
     * single nvgText()/nvgTextGlyphPositions() call over the whole run).
     * That means it must never be used for text containing combining
     * marks, composable or not: this function has no NVGcontext of its
     * own, so it cannot compute the real per-glyph pen positions that a
     * multi-cluster draw (base + attached mark) needs. Combining-mark
     * text always goes through genuine HarfBuzz shaping below, which
     * supplies correct positions regardless of whether the caller then
     * chooses to draw the marks composed or decomposed.
     */
    if (!forceFullShape
            && IsSimpleOnly(source, numBytes)
            && !ContainsCombiningMark(source, numBytes)
            && !ContainsEmoji(source, numBytes)) {
        int i = 0;
        while (i < numBytes && buffer->glyphCount < MAX_GLYPHS) {
            FcChar32 uc;
            int clen = FcUtf8ToUcs4((const FcChar8 *)(source + i), &uc,
                                    numBytes - i);
            if (clen <= 0) { i++; continue; }

            int cacheIdx = uc & 63;
            int fi = 0;
            if (shaper->charCache[cacheIdx].uc == uc) {
                fi = shaper->charCache[cacheIdx].faceIdx;
            } else {
                /* Check primary face first. */
                if (fontPtr->nfaces > 0 && fontPtr->faces[0].charset &&
                    FcCharSetHasChar(fontPtr->faces[0].charset, uc)) {
                    fi = 0;
                } else {
                    /* Find first face that covers this character. */
                    for (fi = 1; fi < fontPtr->nfaces; fi++) {
                        if (fontPtr->faces[fi].charset &&
                            FcCharSetHasChar(fontPtr->faces[fi].charset, uc)) {
                            break;
                        }
                    }
                    if (fi >= fontPtr->nfaces) fi = 0;
                }
                shaper->charCache[cacheIdx].uc      = uc;
                shaper->charCache[cacheIdx].faceIdx = fi;
            }

            int g = buffer->glyphCount++;
            buffer->glyphs[g].faceIndex  = fi;
            buffer->glyphs[g].glyphId    = uc;
            buffer->glyphs[g].x          = 0;   /* NVG computes position. */
            buffer->glyphs[g].y          = 0;
            buffer->glyphs[g].advanceX   = 0;
            buffer->glyphs[g].byteOffset = i;
            buffer->glyphs[g].clusterLen = clen;
            buffer->glyphs[g].isRTL      = 0;

            int cpLen = clen < 15 ? clen : 15;
            memcpy(buffer->glyphs[g].clusterUtf8, source + i, cpLen);
            buffer->glyphs[g].clusterUtf8[cpLen] = '\0';
            buffer->glyphs[g].clusterUtf8Len      = cpLen;

            i += clen;
        }

        /* Trivial visualIndex. */
        for (int j = 0; j < buffer->glyphCount; j++) {
            int v = buffer->indexCount++;
            buffer->visualIndex[v].x         = 0;
            buffer->visualIndex[v].advanceX  = 0;
            buffer->visualIndex[v].byteStart = buffer->glyphs[j].byteOffset;
            buffer->visualIndex[v].byteEnd   =
                buffer->glyphs[j].byteOffset + buffer->glyphs[j].clusterLen;
            buffer->visualIndex[v].isRTL     = 0;
        }

        /* Cluster break list. */
        buffer->clusterBreaks[0]  = 0;
        buffer->clusterBreakCount = 1;
        for (int j = 0; j < buffer->glyphCount &&
		 buffer->clusterBreakCount < MAX_CLUSTER_BREAKS; j++) {
            buffer->clusterBreaks[buffer->clusterBreakCount++] =
                buffer->glyphs[j].byteOffset + buffer->glyphs[j].clusterLen;
        }
        return true;
    }

    /* Cache lookup for complex/RTL text. */
    for (int slot = 0; slot < CACHE_SLOTS; slot++) {
        if (shaper->cache[slot].valid &&
	    shaper->cache[slot].len == numBytes &&
	    numBytes <= MAX_STRING_CACHE &&
	    memcmp(source, shaper->cache[slot].text, numBytes) == 0) {
            *buffer = shaper->cache[slot].buffer;
            return true;
        }
    }

    /* Decode UTF-8 → UCS-4. */
    int       stackCharBounds[256];
    FcChar32  stackUcs4[256];
    int      *charBounds = stackCharBounds;
    FcChar32 *ucs4Chars  = stackUcs4;
    bool       needFree   = false;

    if (numBytes >= 256) {
        charBounds = (int *)    malloc((numBytes + 1) * sizeof(int));
        ucs4Chars  = (FcChar32*)malloc( numBytes       * sizeof(FcChar32));
        if (!charBounds || !ucs4Chars) {
            free(charBounds); free(ucs4Chars);
            return false;
        }
        needFree = true;
    }

    charBounds[0] = 0;
    int bytePos   = 0;
    int charCount = 0;
    while (bytePos < numBytes && charCount < MAX_GLYPHS) {
        FcChar32 uc;
        int clen = FcUtf8ToUcs4((const FcChar8 *)(source + bytePos), &uc,
				numBytes - bytePos);
        if (clen <= 0) { bytePos++; continue; }

        /*
         * Skip C0/C1 control characters except whitespace.  (U+FFFD, the
         * replacement character, is a visible character.)
         */
        if ((uc < 0x0020 && uc != 0x0009 && uc != 0x000A && uc != 0x000D) ||
	    (uc >= 0x0080 && uc <= 0x009F)) {
            bytePos += clen;
            continue;
        }

        ucs4Chars[charCount]  = uc;
        charCount++;
        bytePos += clen;
        charBounds[charCount] = bytePos;
    }

    if (charCount == 0) {
        if (needFree) { free(charBounds); free(ucs4Chars); }
        buffer->clusterBreaks[0]  = 0;
        buffer->clusterBreakCount = 1;
        return true;
    }

    /* BiDi analysis. */
    BidiRun bidiRuns[MAX_BIDI_RUNS];
    int     numRuns = GetBidiRuns(ucs4Chars, charCount, bidiRuns, MAX_BIDI_RUNS);

    int globalPenX = 0;

    /* Shape each bidi run, further subdivided by script and face. */
    for (int r = 0; r < numRuns; r++) {
        int runStart = bidiRuns[r].offset;
        int runLen   = bidiRuns[r].len;
        int runIsRTL = bidiRuns[r].isRTL;

        if (runLen <= 0) continue;

        int runByteStart = charBounds[runStart];
        int runByteEnd   = charBounds[runStart + runLen];
        if (runByteEnd <= runByteStart) continue;

        /* Skip invisible-only runs. */
        int hasVisible = 0;
        for (int ci = runStart; ci < runStart + runLen; ci++) {
            if (ucs4Chars[ci] >= 0x0020 ||
		ucs4Chars[ci] == 0x0009 ||
		ucs4Chars[ci] == 0x000A ||
		ucs4Chars[ci] == 0x000D) {
                hasVisible = 1; break;
            }
        }
        if (!hasVisible) continue;

        /*
         * Pass 1: determine subrun boundaries (script/face groups).
         *
         * This is always a forward walk in LOGICAL character order,
         * since deciding where one subrun ends and the next begins
         * depends on what follows each character logically (script
         * changes, face/fallback-font changes, etc). Shaping and
         * placement are deferred to pass 2 below.
         *
         * For characters with HB_SCRIPT_INHERITED or HB_SCRIPT_COMMON
         * we do NOT break on face mismatch; they are kept with the base
         * character to ensure combining marks are shaped together.
         */
        typedef struct {
            int         start;   /* Logical char offset of subrun. */
            int         len;     /* Length in chars. */
            hb_script_t script;
            int         faceIndex;
        } SubRunInfo;

        SubRunInfo subrunList[MAX_GLYPHS];
        int        subrunCount = 0;

        {
            int subrunStart = runStart;

            while (subrunStart < runStart + runLen &&
		   subrunCount < MAX_GLYPHS) {

                /* Find first real (non-INHERITED/COMMON) script. */
                hb_script_t subrunScript = HB_SCRIPT_INVALID;
                for (int ci = subrunStart; ci < runStart + runLen; ci++) {
                    hb_script_t s = hb_unicode_script(
						      hb_unicode_funcs_get_default(), ucs4Chars[ci]);
                    if (s != HB_SCRIPT_INHERITED && s != HB_SCRIPT_COMMON) {
                        subrunScript = s; break;
                    }
                }

                int anchorChar = subrunStart;
                if (subrunScript != HB_SCRIPT_INVALID) {
                    for (int ci = subrunStart; ci < runStart + runLen; ci++) {
                        hb_script_t s = hb_unicode_script(
							  hb_unicode_funcs_get_default(), ucs4Chars[ci]);
                        if (s != HB_SCRIPT_INHERITED && s != HB_SCRIPT_COMMON) {
                            anchorChar = ci; break;
                        }
                    }
                } else {
                    subrunScript = HB_SCRIPT_COMMON;
                }

                /* Extend subrun while script is consistent.
                 * For INHERITED/COMMON, do NOT break on face mismatch.
                 * Only break when we encounter a different script.
                 */
                int subrunEnd = subrunStart + 1;
                int subrunKind = EmojiKindAt(ucs4Chars, subrunStart, charCount);
                while (subrunEnd < runStart + runLen) {
                    hb_script_t s = hb_unicode_script(
						      hb_unicode_funcs_get_default(), ucs4Chars[subrunEnd]);

                    /*
                     * Never let a subrun mix emoji and non-emoji codepoints,
                     * even though emoji are HB_SCRIPT_COMMON (the same
                     * script as plain punctuation/spaces) and would
                     * otherwise be allowed to extend below. Mixing them
                     * forces FindFaceCoveringRange() into its "mixed"
                     * branch, which -- because it only validates coverage
                     * of the *non*-emoji characters in the range -- ends up
                     * silently choosing the plain-text face for the whole
                     * subrun even when that face has zero emoji glyphs.
                     * Every emoji then falls back to .notdef, and since
                     * text-widget cursor placement (CharBboxProc /
                     * CharMeasureProc) derives its geometry from these same
                     * shaped advances, the caret stops tracking forward as
                     * soon as it reaches a run of collapsed/zero-advance
                     * substitute glyphs.
                     */
                    /*
                     * Split on emoji *kind* (none / text / color), not
                     * just IsEmoji(): text-presentation symbols such as
                     * (c) or U+25A0 must stay on the monochrome face
                     * while color-presentation emoji go to the color face.
                     * ZWJ, variation selectors, skin tones and tag
                     * characters inherit the kind of the sequence they
                     * belong to, so sequences are never split.
                     */
                    if (EmojiKindAt(ucs4Chars, subrunEnd, charCount) != subrunKind) break;

                    {
                        unsigned int combClass = hb_unicode_combining_class(
                            hb_unicode_funcs_get_default(), ucs4Chars[subrunEnd]);
                        if (combClass != 0) {
                            subrunEnd++;
                            continue;
                        }
                        FcChar32 c = ucs4Chars[subrunEnd];
                        if ((c >= 0x064B && c <= 0x065F) || c == 0x0670 ||
                            (c >= 0x06D6 && c <= 0x06ED) ||
                            (c >= 0x0900 && c <= 0x0903) || (c >= 0x093A && c <= 0x094F) ||
                            (c >= 0x05B0 && c <= 0x05C7)) {
                            subrunEnd++;
                            continue;
                        }
                    }

                    if (s == HB_SCRIPT_INHERITED || s == HB_SCRIPT_COMMON) {
                        /* Keep extending; do not break on face mismatch. */
                        subrunEnd++;
                        continue;
                    }
                    if (s != subrunScript) break;
                    /* If it's a real script, ensure face covers it? We'll handle face selection later. */
                    subrunEnd++;
                }

                int runFaceIndex = FindFaceCoveringRange(fontPtr, ucs4Chars, subrunStart, subrunEnd - subrunStart);
                if (runFaceIndex == 0 && subrunEnd - subrunStart > 1) {
                    int firstIdx = GetRunFaceIndex(fontPtr, ucs4Chars, anchorChar, 1);
                    if (firstIdx != 0) runFaceIndex = firstIdx;
                }

                subrunList[subrunCount].start     = subrunStart;
                subrunList[subrunCount].len       = subrunEnd - subrunStart;
                subrunList[subrunCount].script    = subrunScript;
                subrunList[subrunCount].faceIndex = runFaceIndex;
                subrunCount++;

                subrunStart = subrunEnd;
            }
        }

        /*
         * Pass 2: shape and place each subrun.
         *
         * For an LTR bidi run, subruns are placed left-to-right in the
         * same order they occur logically (index 0 .. subrunCount-1).
         *
         * For an RTL bidi run, the logically *first* subrun is read
         * LAST and therefore must end up visually rightmost; the
         * logically *last* subrun is read FIRST and must end up
         * visually leftmost. Since placement below always advances
         * the pen left to right, an RTL run's subruns must be visited
         * in REVERSE logical order so the pen reaches the logically
         * earlier (visually rightmost) subrun last.
         *
         * Processing subruns in logical order regardless of run
         * direction silently scrambles any RTL run that needs more
         * than one subrun (e.g. Arabic text combined with a name or
         * digits that require a different face) - this was the
         * source of the Arabic/Hebrew reordering bug.
         */
        for (int si = 0; si < subrunCount; si++) {
            int listIdx = runIsRTL ? (subrunCount - 1 - si) : si;

            int         subrunStart = subrunList[listIdx].start;
            int         subrunEnd   = subrunStart + subrunList[listIdx].len;
            hb_script_t subrunScript = subrunList[listIdx].script;
            int         runFaceIndex;

            bool subrunHasEmoji =
                EmojiKindAt(ucs4Chars, subrunStart, charCount)
                    != EMOJI_KIND_NONE;
            if (subrunHasEmoji) {
                runFaceIndex = PickEmojiFaceForRun(fontPtr, ucs4Chars,
                                                   subrunStart, subrunEnd,
                                                   charCount);
            } else {
                runFaceIndex = subrunList[listIdx].faceIndex;
            }

            int shapeByteStart = charBounds[subrunStart];
            int shapeByteEnd   = charBounds[
		subrunEnd < runStart + runLen ? subrunEnd : runStart + runLen];
            int shapeByteLen   = shapeByteEnd - shapeByteStart;

            if (shapeByteLen <= 0) { continue; }

            hb_font_t *runHbFont = GetHbFont(fontPtr, runFaceIndex);
            if (!runHbFont) { continue; }
            bool runIsColorFace = IsColorBitmapFace(fontPtr, runFaceIndex);

            /* Shape. */
            hb_buffer_clear_contents(shaper->buffer);
            hb_buffer_add_utf8(shaper->buffer, source, numBytes,
                               shapeByteStart, shapeByteLen);
            hb_buffer_set_direction(shaper->buffer,
                                    runIsRTL ? HB_DIRECTION_RTL
				    : HB_DIRECTION_LTR);
            hb_buffer_set_script(shaper->buffer, subrunScript);
            const char *langTag = "";
            if (subrunScript == HB_SCRIPT_ARABIC) langTag = "ar";
            else if (subrunScript == HB_SCRIPT_HEBREW) langTag = "he";
            else if (subrunScript == HB_SCRIPT_THAI) langTag = "th";
            else if (subrunScript == HB_SCRIPT_LAO) langTag = "lo";
            else if (subrunScript == HB_SCRIPT_KHMER) langTag = "km";
            else if (subrunScript == HB_SCRIPT_DEVANAGARI) langTag = "hi";
            hb_buffer_set_language(shaper->buffer,
                                   hb_language_from_string(langTag, -1));
            hb_buffer_set_cluster_level(shaper->buffer,
					HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);

            hb_shape(runHbFont, shaper->buffer, NULL, 0);

            unsigned int         glyphCount = hb_buffer_get_length(shaper->buffer);
            hb_glyph_info_t     *glyphInfo  =
                hb_buffer_get_glyph_infos(shaper->buffer, NULL);
            hb_glyph_position_t *glyphPos   =
                hb_buffer_get_glyph_positions(shaper->buffer, NULL);

            if (!glyphInfo || !glyphPos) { continue; }

            int runPenX = 0;
            int lastClusterByteOff  = -1;
            bool lastClusterWasEmoji = false;
            for (unsigned int gi = 0;
                 gi < glyphCount && buffer->glyphCount < MAX_GLYPHS;
                 gi++) {

                int byteOff = (int)glyphInfo[gi].cluster;

                /*
                 * Emoji glyphs are tightly advanced by the fallback face's
                 * own metrics and read as cramped when placed next to
                 * Latin text or other emoji. Add a proportional gap once
                 * per finished emoji grapheme cluster, applied here at the
                 * start of the *next* cluster so it always lands strictly
                 * between clusters and never inside one - multi-codepoint
                 * sequences (flags, ZWJ combos, skin-tone modifiers) share
                 * a single byteOff/cluster and must not be pulled apart.
                 */

                if (byteOff != lastClusterByteOff) {
                    if (lastClusterWasEmoji) {
			runPenX += (int)(fontPtr->pixelSize *
					 (runIsColorFace ? COLOR_EMOJI_GAP : 0.5) + 0.5);
                    }
                    FcChar32 startUc;
                    lastClusterWasEmoji =
                        (FcUtf8ToUcs4((const FcChar8 *)(source + byteOff),
                                     &startUc, numBytes - byteOff) > 0) &&
                        IsEmoji(startUc);
                    lastClusterByteOff = byteOff;
                }

                int advX    = (int)(glyphPos[gi].x_advance / 64.0 + 0.5);

                /* Cluster length - unified logical byte order.
                 * Find next distinct cluster offset > current, regardless of visual order. */
                int clusterLen;
                {
                    int nextDistinct = -1;
                    for (unsigned int gj = 0; gj < glyphCount; gj++) {
                        int bo = (int)glyphInfo[gj].cluster;
                        if (bo != byteOff && bo > byteOff) {
                            if (nextDistinct == -1 || bo < nextDistinct) nextDistinct = bo;
                        }
                    }
                    int end = (nextDistinct != -1) ? nextDistinct : shapeByteEnd;
                    clusterLen = end - byteOff;
                }
                if (clusterLen <= 0) clusterLen = 1;
                if (byteOff + clusterLen > shapeByteEnd) clusterLen = shapeByteEnd - byteOff;
                if (clusterLen <= 0) clusterLen = 1;

                int cpLen = clusterLen < 15 ? clusterLen : 15;

                int g = buffer->glyphCount++;
                buffer->glyphs[g].faceIndex  = runFaceIndex;
                buffer->glyphs[g].glyphId    = glyphInfo[gi].codepoint;
                buffer->glyphs[g].x          = globalPenX + runPenX +
                    (int)(glyphPos[gi].x_offset / 64.0 + 0.5);
                buffer->glyphs[g].y          =
                    -(int)(glyphPos[gi].y_offset / 64.0 + 0.5);
                buffer->glyphs[g].advanceX   = advX;
                buffer->glyphs[g].byteOffset = byteOff;
                buffer->glyphs[g].clusterLen = clusterLen;
                buffer->glyphs[g].isRTL      = runIsRTL;

                memcpy(buffer->glyphs[g].clusterUtf8, source + byteOff, cpLen);
                buffer->glyphs[g].clusterUtf8[cpLen] = '\0';
                buffer->glyphs[g].clusterUtf8Len      = cpLen;

                runPenX += advX;
            }

            globalPenX  += runPenX;
        }
    }

    buffer->totalAdvance = globalPenX;

    /* Build visualIndex - logical order, sorted by x. */
    buffer->indexCount = 0;
    for (int i = 0; i < buffer->glyphCount; i++) {
        int byteStart = buffer->glyphs[i].byteOffset;
        int byteEnd   = byteStart + buffer->glyphs[i].clusterLen;
        if (buffer->indexCount > 0 &&
            buffer->visualIndex[buffer->indexCount - 1].byteStart == byteStart)
            continue;
        int v = buffer->indexCount++;
        buffer->visualIndex[v].x         = buffer->glyphs[i].x;
        buffer->visualIndex[v].advanceX  = buffer->glyphs[i].advanceX;
        buffer->visualIndex[v].isRTL     = buffer->glyphs[i].isRTL;
        buffer->visualIndex[v].byteStart = byteStart;
        buffer->visualIndex[v].byteEnd   = byteEnd;
    }
    /* Sort by x for visual order, keeping logical byteStart/end intact */
    for (int i = 1; i < buffer->indexCount; i++) {
        int j = i - 1;
        /* Use a temporary copy of the struct - don't use named VisualCluster type */
        __typeof__(buffer->visualIndex[0]) key = buffer->visualIndex[i];
        while (j >= 0 && buffer->visualIndex[j].x > key.x) {
            buffer->visualIndex[j+1] = buffer->visualIndex[j];
            j--;
        }
        buffer->visualIndex[j+1] = key;
    }

    /* Build sorted cluster break table. */
    {
        char seen[1024] = {0};
        buffer->clusterBreaks[0]  = 0;
        buffer->clusterBreakCount = 1;
        seen[0] = 1;

        for (int i = 0;
             i < buffer->glyphCount &&
		 buffer->clusterBreakCount < MAX_CLUSTER_BREAKS - 1;
             i++) {
            int pos = buffer->glyphs[i].byteOffset;
            int end = pos + buffer->glyphs[i].clusterLen;
            if (pos > 0 && pos < numBytes && !seen[pos]) {
                buffer->clusterBreaks[buffer->clusterBreakCount++] = pos;
                seen[pos] = 1;
            }
            if (end > 0 && end <= numBytes && !seen[end]) {
                buffer->clusterBreaks[buffer->clusterBreakCount++] = end;
                seen[end] = 1;
            }
        }

        if (buffer->clusterBreaks[buffer->clusterBreakCount - 1] != numBytes &&
	    buffer->clusterBreakCount < MAX_CLUSTER_BREAKS) {
            buffer->clusterBreaks[buffer->clusterBreakCount++] = numBytes;
        }

        /* Insertion sort. */
        int n = buffer->clusterBreakCount;
        for (int i = 1; i < n; i++) {
            int key = buffer->clusterBreaks[i], j = i - 1;
            while (j >= 0 && buffer->clusterBreaks[j] > key) {
                buffer->clusterBreaks[j + 1] = buffer->clusterBreaks[j]; j--;
            }
            buffer->clusterBreaks[j + 1] = key;
        }
        /* Deduplicate. */
        int w = 1;
        for (int i = 1; i < n; i++) {
            if (buffer->clusterBreaks[i] != buffer->clusterBreaks[w - 1])
                buffer->clusterBreaks[w++] = buffer->clusterBreaks[i];
        }
        buffer->clusterBreakCount = w;
    }

    /* Cache result. */
    if (numBytes <= MAX_STRING_CACHE) {
        int slot = shaper->cacheNext;
        memcpy(shaper->cache[slot].text, source, numBytes);
        shaper->cache[slot].len    = numBytes;
        shaper->cache[slot].buffer = *buffer;
        shaper->cache[slot].valid  = 1;
        shaper->cacheNext = (slot + 1) % CACHE_SLOTS;
    }

    if (needFree) { free(charBounds); free(ucs4Chars); }
    return true;
}

/*
 *----------------------------------------------------------------------
 * ExpandRangeToClusterBoundaries --
 *
 *   Expand a byte range to the nearest grapheme cluster boundaries
 *   based on the ShapedGlyphBuffer's cluster break table.  Ensures that
 *   rendering and measurement ranges never split a
 *   grapheme cluster (e.g., a base character and its combining mark),
 *   which would cause the combining mark to be rendered separately.
 *
 * Results:
 *   Updates start and end to cluster-aligned positions.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static void
ExpandRangeToClusterBoundaries(
    const ShapedGlyphBuffer *sbuf,
    int *start,
    int *end,
    int numBytes)
{
    if (!sbuf || sbuf->clusterBreakCount <= 0) return;

    /* Find the cluster boundary at or before 'start'. */
    int newStart = 0;
    for (int i = 0; i < sbuf->clusterBreakCount; i++) {
        int pos = sbuf->clusterBreaks[i];
        if (pos <= *start) {
            newStart = pos;
        } else {
            break;
        }
    }

    /* Find the cluster boundary at or after 'end'. */
    int newEnd = numBytes;
    for (int i = 0; i < sbuf->clusterBreakCount; i++) {
        int pos = sbuf->clusterBreaks[i];
        if (pos >= *end) {
            newEnd = pos;
            break;
        }
    }

    *start = newStart;
    *end = newEnd;
}

/*
 *----------------------------------------------------------------------
 * TkWaylandClusterBoundaryAtOrBefore --
 *
 *   Return the grapheme-cluster boundary at or before an arbitrary byte
 *   offset into `source`.
 *
 *   This is the canonical "safe split point" that callers outside this
 *   file MUST use whenever a single logical string has to be divided
 *   into two adjacent sub-ranges that will each be handed to a
 *   separate Tk_DrawCharsInContext() / Tk_MeasureCharsInContext() call
 *   -- most notably the text display code splitting a line's rendering
 *   at the insertion cursor into a "before caret" and "after caret"
 *   piece.
 *
 *
 * Results:
 *   A byte offset in [0, numBytes] that is guaranteed to fall on a
 *   cluster boundary. Returns bytePos unchanged (clamped to
 *   [0, numBytes]) if shaping fails or the string has no cluster
 *   structure to worry about.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int
TkWaylandClusterBoundaryAtOrBefore(
    Tk_Font     tkfont,
    const char *source,
    Tcl_Size    numBytes,
    int         bytePos)
{
    if (!tkfont || !source || numBytes <= 0) {
        return bytePos;
    }
    if (bytePos <= 0) {
        return 0;
    }
    if (bytePos >= (int)numBytes) {
        return (int)numBytes;
    }

    WaylandFont *fontPtr = (WaylandFont *)tkfont;
    ShapedGlyphBuffer sbuf;

    if (!WaylandShaper_ShapeString(&fontPtr->shaper, fontPtr, source,
                                   (int)numBytes, &sbuf)
        || sbuf.clusterBreakCount <= 0) {
        /* No shaping/cluster info available -- nothing to snap to. */
        return bytePos;
    }

    int best = 0;
    for (int i = 0; i < sbuf.clusterBreakCount; i++) {
        int pos = sbuf.clusterBreaks[i];
        if (pos <= bytePos) {
            best = pos;
        } else {
            break;
        }
    }
    return best;
}

/*
 *----------------------------------------------------------------------
 * GetFontFileData --
 *
 *   Return the contents of a font file, read once per process and kept
 *   for its lifetime.  Every WaylandFont and every NanoVG context (one
 *   per toplevel) loads each face of its fallback stack into NanoVG, which
 *   never frees fonts; with a copy of the file each, every new font size
 *   or toplevel cost tens of megabytes.  The NanoVG fonts share this data
 *   instead (freeData == 0).
 *
 * Results:
 *   The data (and its size in *sizePtr), or NULL if the file cannot be
 *   read.
 *
 * Side effects:
 *   Reads the file and keeps it in memory.
 *----------------------------------------------------------------------
 */

typedef struct FontFileData {
    char *path;
    unsigned char *data;
    int size;
    struct FontFileData *nextPtr;
} FontFileData;

static FontFileData *fontFileList = NULL;
TCL_DECLARE_MUTEX(fontFileMutex)

static unsigned char *
GetFontFileData(
    const char *path,
    int *sizePtr)
{
    FontFileData *filePtr;
    unsigned char *data = NULL;
    FILE *f;
    long size;

    Tcl_MutexLock(&fontFileMutex);
    for (filePtr = fontFileList; filePtr != NULL; filePtr = filePtr->nextPtr) {
	if (strcmp(filePtr->path, path) == 0) {
	    *sizePtr = filePtr->size;
	    Tcl_MutexUnlock(&fontFileMutex);
	    return filePtr->data;
	}
    }
    f = fopen(path, "rb");
    if (f != NULL) {
	if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) > 0
		&& size <= INT_MAX && fseek(f, 0, SEEK_SET) == 0) {
	    data = (unsigned char *)Tcl_Alloc(size);
	    if (fread(data, 1, size, f) != (size_t)size) {
		Tcl_Free(data);
		data = NULL;
	    }
	}
	fclose(f);
    }
    if (data != NULL) {
	filePtr = (FontFileData *)Tcl_Alloc(sizeof(FontFileData));
	filePtr->path = (char *)Tcl_Alloc(strlen(path) + 1);
	strcpy(filePtr->path, path);
	filePtr->data = data;
	filePtr->size = (int)size;
	filePtr->nextPtr = fontFileList;
	fontFileList = filePtr;
	*sizePtr = (int)size;
    }
    Tcl_MutexUnlock(&fontFileMutex);
    return data;
}

/*
 *----------------------------------------------------------------------
 * Outline drawing for joining scripts (Arabic, Syriac, N'Ko)
 *
 *   NanoVG/fontstash cannot draw a glyph by glyph ID, and nvgText() on a
 *   cluster's text does a plain cmap lookup, so every Arabic letter comes
 *   out in its isolated form and the GSUB joining/ligature work done by
 *   HarfBuzz is thrown away.  For clusters of these scripts we therefore
 *   take the glyph IDs HarfBuzz chose, ask the same hb_font_t for each
 *   glyph's outline (hb_font_draw_glyph, HarfBuzz >= 7.0) and fill it
 *   with NanoVG's public path API.  No second font parser is involved,
 *   so glyph IDs are guaranteed to match.
 *
 *   With an older HarfBuzz, OutlineFaceUsable() is always false and
 *   every cluster takes the existing nvgText path.  Everything that is
 *   not a joining script never reaches this code: IsArabicJoiningCluster()
 *   is the only gate.
 *----------------------------------------------------------------------
 */

#if defined(HB_VERSION_ATLEAST) && HB_VERSION_ATLEAST(7, 0, 0)
#define WL_HB_OUTLINES 1
#else
#define WL_HB_OUTLINES 0
#endif

/*
 *----------------------------------------------------------------------
 * IsJoiningScriptCodepoint --
 *
 *   True for the codepoints of joining scripts whose shaping NanoVG
 *   cannot reproduce.  Deliberately narrow; extend here (and only here).
 *
 * Results:
 *   True if the codepoint belongs to a joining script, false otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsJoiningScriptCodepoint(
    FcChar32 uc)
{
    return (uc >= 0x0600 && uc <= 0x06FF)	/* Arabic */
	|| (uc >= 0x0700 && uc <= 0x074F)	/* Syriac */
	|| (uc >= 0x0750 && uc <= 0x077F)	/* Arabic Supplement */
	|| (uc >= 0x07C0 && uc <= 0x07FF)	/* N'Ko */
	|| (uc >= 0x0870 && uc <= 0x08FF)	/* Arabic Ext-B, Ext-A */
	|| (uc >= 0xFB50 && uc <= 0xFDFF)	/* Arabic Presentation Forms-A */
	|| (uc >= 0xFE70 && uc <= 0xFEFF);	/* Arabic Presentation Forms-B */
}

/*
 *----------------------------------------------------------------------
 * IsArabicJoiningCluster --
 *
 *   True if any codepoint of the cluster text belongs to a joining
 *   script.  Decided per cluster, not per codepoint: HarfBuzz output is
 *   in visual order, so glyph k of an RTL cluster is not codepoint k.
 *
 * Results:
 *   True if the cluster contains a joining-script codepoint, false
 *   otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
IsArabicJoiningCluster(
    const char *s,
    int len)
{
    int i = 0;

    while (i < len) {
	FcChar32 uc;
	int cl = FcUtf8ToUcs4((const FcChar8 *)(s + i), &uc, len - i);

	if (cl <= 0) {
	    break;
	}
	if (IsJoiningScriptCodepoint(uc)) {
	    return true;
	}
	i += cl;
    }
    return false;
}

#if WL_HB_OUTLINES

/*
 * One recorded drawing command.  The outline is recorded first so that
 * the orientation of each contour is known before any of it is handed to
 * NanoVG (see DrawOutlineGlyph).
 */
enum { OL_MOVE, OL_LINE, OL_QUAD, OL_CUBIC, OL_CLOSE };

typedef struct OutlineOp {
    int type;
    float v[6];			/* Point(s) in 1/64 px, y up. */
} OutlineOp;

typedef struct OutlineRec {
    OutlineOp *ops;
    int count, cap;
    int failed;
} OutlineRec;

/*
 *----------------------------------------------------------------------
 * OutlineAdd --
 *
 *   Append a new drawing command of the given type to an outline
 *   recording buffer, growing the buffer if necessary.
 *
 * Results:
 *   Pointer to the new OutlineOp, or NULL if reallocation failed (in
 *   which case rec->failed is set).
 *
 * Side effects:
 *   May reallocate rec->ops and increments rec->count.
 *----------------------------------------------------------------------
 */

static OutlineOp *
OutlineAdd(
    OutlineRec *r,
    int type)
{
    if (r->count == r->cap) {
	int ncap = r->cap ? r->cap * 2 : 64;
	OutlineOp *n = (OutlineOp *)Tcl_Realloc((char *)r->ops,
		ncap * sizeof(OutlineOp));

	if (!n) {
	    r->failed = 1;
	    return NULL;
	}
	r->ops = n;
	r->cap = ncap;
    }
    r->ops[r->count].type = type;
    return &r->ops[r->count++];
}

/*
 *----------------------------------------------------------------------
 * OutlineMoveTo --
 *
 *   HarfBuzz draw callback: record a move-to command.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Appends to the OutlineRec passed as the draw data.
 *----------------------------------------------------------------------
 */

static void
OutlineMoveTo(hb_draw_funcs_t *f, void *dd, hb_draw_state_t *st,
	float x, float y, void *ud)
{
    OutlineOp *o = OutlineAdd((OutlineRec *)dd, OL_MOVE);
    (void)f; (void)st; (void)ud;
    if (o) { o->v[0] = x; o->v[1] = y; }
}

/*
 *----------------------------------------------------------------------
 * OutlineLineTo --
 *
 *   HarfBuzz draw callback: record a line-to command.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Appends to the OutlineRec passed as the draw data.
 *----------------------------------------------------------------------
 */

static void
OutlineLineTo(hb_draw_funcs_t *f, void *dd, hb_draw_state_t *st,
	float x, float y, void *ud)
{
    OutlineOp *o = OutlineAdd((OutlineRec *)dd, OL_LINE);
    (void)f; (void)st; (void)ud;
    if (o) { o->v[0] = x; o->v[1] = y; }
}

/*
 *----------------------------------------------------------------------
 * OutlineQuadTo --
 *
 *   HarfBuzz draw callback: record a quadratic curve command.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Appends to the OutlineRec passed as the draw data.
 *----------------------------------------------------------------------
 */

static void
OutlineQuadTo(hb_draw_funcs_t *f, void *dd, hb_draw_state_t *st,
	float cx, float cy, float x, float y, void *ud)
{
    OutlineOp *o = OutlineAdd((OutlineRec *)dd, OL_QUAD);
    (void)f; (void)st; (void)ud;
    if (o) { o->v[0] = cx; o->v[1] = cy; o->v[2] = x; o->v[3] = y; }
}

/*
 *----------------------------------------------------------------------
 * OutlineCubicTo --
 *
 *   HarfBuzz draw callback: record a cubic curve command.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Appends to the OutlineRec passed as the draw data.
 *----------------------------------------------------------------------
 */

static void
OutlineCubicTo(hb_draw_funcs_t *f, void *dd, hb_draw_state_t *st,
	float c1x, float c1y, float c2x, float c2y, float x, float y, void *ud)
{
    OutlineOp *o = OutlineAdd((OutlineRec *)dd, OL_CUBIC);
    (void)f; (void)st; (void)ud;
    if (o) {
	o->v[0] = c1x; o->v[1] = c1y; o->v[2] = c2x; o->v[3] = c2y;
	o->v[4] = x;   o->v[5] = y;
    }
}

/*
 *----------------------------------------------------------------------
 * OutlineClose --
 *
 *   HarfBuzz draw callback: record a close-path command.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Appends to the OutlineRec passed as the draw data.
 *----------------------------------------------------------------------
 */

static void
OutlineClose(hb_draw_funcs_t *f, void *dd, hb_draw_state_t *st, void *ud)
{
    (void)f; (void)st; (void)ud;
    OutlineAdd((OutlineRec *)dd, OL_CLOSE);
}

/*
 *----------------------------------------------------------------------
 * GetOutlineDrawFuncs --
 *
 *   Return the shared HarfBuzz draw-funcs object used by
 *   DrawOutlineGlyph() to record glyph outlines.
 *
 * Results:
 *   Pointer to the (lazily created, immutable) hb_draw_funcs_t.
 *
 * Side effects:
 *   Creates the draw-funcs object on first call.
 *----------------------------------------------------------------------
 */

static hb_draw_funcs_t *
GetOutlineDrawFuncs(void)
{
    static hb_draw_funcs_t *funcs = NULL;

    if (!funcs) {
	funcs = hb_draw_funcs_create();
	hb_draw_funcs_set_move_to_func(funcs, OutlineMoveTo, NULL, NULL);
	hb_draw_funcs_set_line_to_func(funcs, OutlineLineTo, NULL, NULL);
	hb_draw_funcs_set_quadratic_to_func(funcs, OutlineQuadTo, NULL, NULL);
	hb_draw_funcs_set_cubic_to_func(funcs, OutlineCubicTo, NULL, NULL);
	hb_draw_funcs_set_close_path_func(funcs, OutlineClose, NULL, NULL);
	hb_draw_funcs_make_immutable(funcs);
    }
    return funcs;
}

/*
 *----------------------------------------------------------------------
 * OutlineOpCoords --
 *
 *   Number of coordinates (x,y pairs * 2) carried by an op.
 *
 * Results:
 *   The count of coordinates (2, 4, or 6) for the given op type, or 0
 *   for close-path and unknown op types.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static int
OutlineOpCoords(int type)
{
    switch (type) {
    case OL_MOVE: case OL_LINE: return 2;
    case OL_QUAD:  return 4;
    case OL_CUBIC: return 6;
    }
    return 0;
}

#endif /* WL_HB_OUTLINES */

/*
 *----------------------------------------------------------------------
 * OutlineFaceUsable --
 *
 *   True if glyphs of this face can be drawn by DrawOutlineGlyph().
 *   Color bitmap faces never can; they have their own path.  Always
 *   false when HarfBuzz is too old, which sends all text down the
 *   nvgText path.
 *
 * Results:
 *   True if the face can be rendered by drawing its HarfBuzz outline,
 *   false otherwise.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static bool
OutlineFaceUsable(
    WaylandFont *fontPtr,
    int faceIndex)
{
#if WL_HB_OUTLINES
    if (faceIndex < 0 || faceIndex >= fontPtr->nfaces) {
	return false;
    }
    if (IsColorBitmapFace(fontPtr, faceIndex)) {
	return false;
    }
    return GetHbFont(fontPtr, faceIndex) != NULL;
#else
    (void)fontPtr; (void)faceIndex;
    return false;
#endif
}

/*
 *----------------------------------------------------------------------
 * DrawOutlineGlyph --
 *
 *   Fill the outline of glyph `gid` of the given face with the current
 *   NanoVG fill paint.  (penX, penY) is the glyph origin on the baseline
 *   in the current transform.  The glyph is drawn by the hb_font_t that
 *   shaped it, whose scale is pixelSize * 64 (see GetHbFont).
 *
 * Results:
 *   True if the glyph was drawn or has no outline (space, ZWNJ).  False
 *   if nothing was drawn.
 *----------------------------------------------------------------------
 */

static bool
DrawOutlineGlyph(
    NVGcontext *vg,
    WaylandFont *fontPtr,
    int faceIndex,
    hb_codepoint_t gid,
    float penX,
    float penY,
    float pixelSize)
{
#if WL_HB_OUTLINES
    hb_font_t *hf;
    OutlineRec rec = { NULL, 0, 0, 0 };
    float areaBuf[64], *area = areaBuf, ref = 0.0f, k;
    int xs = 0, ys = 0, nc = 0, c, i, j;
    float sx = 0, sy = 0, px = 0, py = 0;
    bool ok = true;

    if (!vg || pixelSize <= 0.0f || !OutlineFaceUsable(fontPtr, faceIndex)) {
	return false;
    }
    hf = GetHbFont(fontPtr, faceIndex);
    hb_font_get_scale(hf, &xs, &ys);
    if (xs <= 0) {
	return false;
    }
    k = pixelSize / (float)xs;		/* HarfBuzz units -> pixels. */

    hb_font_draw_glyph(hf, gid, GetOutlineDrawFuncs(), &rec);
    if (rec.failed) {
	ok = false;
	goto done;
    }
    if (rec.count == 0) {
	goto done;			/* Empty glyph: nothing to draw. */
    }

    /*
     * NanoVG normalizes the orientation of every subpath to its winding
     * (default solid) before filling, so counters (the loops of ه و ف ق ص
     * ع ...) would be filled in unless they are marked NVG_HOLE.  TrueType
     * and CFF use opposite orientations, so rather than assuming one,
     * take the largest contour as solid and treat opposite-signed
     * contours as holes.  Pass 1: signed area of each contour.
     */
    for (i = 0; i < rec.count; i++) {
	if (rec.ops[i].type == OL_MOVE) {
	    nc++;
	}
    }
    if (nc > 64) {
	area = (float *)Tcl_Alloc(nc * sizeof(float));
    }
    c = -1;
    for (i = 0; i < rec.count; i++) {
	OutlineOp *o = &rec.ops[i];

	if (o->type == OL_MOVE) {
	    if (c >= 0) {
		area[c] += px * sy - sx * py;	/* close previous */
	    }
	    c++;
	    area[c] = 0.0f;
	    sx = px = o->v[0];
	    sy = py = o->v[1];
	    continue;
	}
	if (c < 0) {
	    continue;
	}
	for (j = 0; j < OutlineOpCoords(o->type); j += 2) {
	    area[c] += px * o->v[j + 1] - o->v[j] * py;
	    px = o->v[j];
	    py = o->v[j + 1];
	}
    }
    if (c >= 0) {
	area[c] += px * sy - sx * py;
    }
    for (i = 0; i <= c; i++) {
	if (fabsf(area[i]) > fabsf(ref)) {
	    ref = area[i];
	}
    }

    /* Pass 2: emit.  HarfBuzz output is y-up, NanoVG is y-down. */
#define OLX(v) (penX + (v) * k)
#define OLY(v) (penY - (v) * k)
    nvgBeginPath(vg);
    c = -1;
    for (i = 0; i < rec.count; i++) {
	OutlineOp *o = &rec.ops[i];

	switch (o->type) {
	case OL_MOVE:
	    c++;
	    nvgMoveTo(vg, OLX(o->v[0]), OLY(o->v[1]));
	    nvgPathWinding(vg, (area[c] * ref >= 0.0f) ? NVG_SOLID : NVG_HOLE);
	    break;
	case OL_LINE:
	    nvgLineTo(vg, OLX(o->v[0]), OLY(o->v[1]));
	    break;
	case OL_QUAD:
	    nvgQuadTo(vg, OLX(o->v[0]), OLY(o->v[1]),
		    OLX(o->v[2]), OLY(o->v[3]));
	    break;
	case OL_CUBIC:
	    nvgBezierTo(vg, OLX(o->v[0]), OLY(o->v[1]),
		    OLX(o->v[2]), OLY(o->v[3]), OLX(o->v[4]), OLY(o->v[5]));
	    break;
	case OL_CLOSE:
	    nvgClosePath(vg);
	    break;
	}
    }
#undef OLX
#undef OLY
    nvgFill(vg);
    nvgBeginPath(vg);   /* do not leave glyph outlines as current path */

  done:
    if (area != areaBuf) {
	Tcl_Free((char *)area);
    }
    if (rec.ops) {
	Tcl_Free((char *)rec.ops);
    }
    return ok;
#else
    (void)vg; (void)fontPtr; (void)faceIndex; (void)gid;
    (void)penX; (void)penY; (void)pixelSize;
    return false;
#endif
}

/*
 *----------------------------------------------------------------------
 * DrawStippledOutlineGlyph --
 *
 *   Fill the outline of glyph `gid` with a stipple pattern paint, as
 *   X11 does: only pixels whose stipple bit is 1 are painted, in the
 *   GC foreground (the paint is already tinted).  With an opaque
 *   stipple the outline is first filled in the GC background, so the
 *   0 bits show the background instead of whatever is underneath.
 *
 * Results:
 *   True if the glyph was drawn or has no outline.  False if the
 *   face has no usable outline; the caller then falls back to the
 *   density-scaled atlas draw.
 *
 * Side effects:
 *   Renders into vg; changes the current fill paint/color.
 *----------------------------------------------------------------------
 */

static bool
DrawStippledOutlineGlyph(
    NVGcontext *vg,
    WaylandFont *fontPtr,
    int faceIndex,
    hb_codepoint_t gid,
    float penX,
    float penY,
    float pixelSize,
    const NVGpaint *paintPtr,
    NVGcolor bg,
    int opaque)
{
    if (!OutlineFaceUsable(fontPtr, faceIndex)) {
	return false;
    }
    if (opaque) {
	nvgFillColor(vg, bg);
	if (!DrawOutlineGlyph(vg, fontPtr, faceIndex, gid, penX, penY,
		pixelSize)) {
	    return false;
	}
    }
    nvgFillPaint(vg, *paintPtr);
    return DrawOutlineGlyph(vg, fontPtr, faceIndex, gid, penX, penY,
	    pixelSize);
}

/*
 *----------------------------------------------------------------------
 * MakeNvgFaceName --
 *
 *   Make the NanoVG font name of a face: a hash of its file and index in
 *   the file.  NanoVG falls back from the primary face (face 0) to the
 *   other faces of the WaylandFont (see EnsureNvgFont), so its name also
 *   depends on all the faces.  Fonts which differ only in size (and a
 *   "font configure" which keeps the faces) share the NanoVG fonts.
 *
 * Results:
 *   None.  The name is written to buf.
 *----------------------------------------------------------------------
 */

static void
MakeNvgFaceName(
    WaylandFont *fontPtr,
    int faceIndex,
    char *buf,
    size_t bufSize)
{
    uint64_t hash = 14695981039346656037ULL;	/* FNV-1a */
    int first = faceIndex, last = faceIndex;

    if (faceIndex == 0) {
	last = fontPtr->nfaces - 1;
    }
    for (int i = first; i <= last; i++) {
	const char *p = fontPtr->faces[i].filePath;
	for (; p && *p; p++) {
	    hash = (hash ^ (unsigned char)*p) * 1099511628211ULL;
	}
	hash = (hash ^ (unsigned)fontPtr->faces[i].faceIndex)
		* 1099511628211ULL;
	hash = (hash ^ 0xff) * 1099511628211ULL;
    }
    snprintf(buf, bufSize, "__wlface_%d_%016llx", faceIndex == 0,
	    (unsigned long long)hash);
}

/*
 *----------------------------------------------------------------------
 * EnsureNvgFaceFont --
 *
 *   Load a single WaylandFtFace into the NanoVG context on demand.
 *   Each face gets a unique name (e.g. "__wlfont_0", "__wlfont_1") so
 *   that NanoVG can look them up independently.
 *
 * Results:
 *   NanoVG font ID, or -1 on failure.
 *
 * Side effects:
 *   Registers the font with the NanoVG context.
 *----------------------------------------------------------------------
 */

static int
EnsureNvgFaceFont(
    WaylandFont *fontPtr,
    int faceIndex,
    NVGcontext *vg)
{
    if (faceIndex < 0 || faceIndex >= fontPtr->nfaces || !vg) return -1;
    WaylandFtFace *face = &fontPtr->faces[faceIndex];

    if (fontPtr->faceIdsVg != vg) {
	fontPtr->faceIdsVg = NULL;
    }
    int *ctxIds = NULL;
    for (NvgFontContext *ctx = fontPtr->nvgContexts; ctx; ctx = ctx->next) {
	if (ctx->vg == vg) {
	    ctxIds = &ctx->faceIds[faceIndex];
	    break;
	}
    }

    /*
     * Color bitmap faces (CBDT/sbix) are never handed to NanoVG: they
     * are drawn from their PNG strikes by DrawColorGlyph(), and loading
     * a ~10 MB emoji font into fontstash would be wasted work.
     */
    if (face->source && IsColorFcPattern(face->source) &&
            IsColorBitmapFace(fontPtr, faceIndex)) {
        face->nvgFontId = -1;
        if (ctxIds) *ctxIds = -1;
        return -1;
    }

    /*
     * The name identifies the font data (see MakeNvgFaceName), so the
     * NanoVG font is shared by all WaylandFonts using the same face.
     * NanoVG/fontstash has no API to remove a font, so a name per
     * WaylandFont made the fonts accumulate.  Regenerating unconditionally
     * also means we don't depend on a freshly (re)allocated WaylandFtFace
     * having a zeroed nvgName.
     */
    MakeNvgFaceName(fontPtr, faceIndex, face->nvgName,
	    sizeof(face->nvgName));

    int id = nvgFindFont(vg, face->nvgName);
    if (id >= 0) {
        face->nvgFontId = id;
        if (ctxIds) *ctxIds = id;
        return id;
    }

    if (face->filePath) {
        int size;
        unsigned char *data = GetFontFileData(face->filePath, &size);

        id = data ? nvgCreateFontMemAtIndex(vg, face->nvgName, data, size,
                0, face->faceIndex) : -1;
	GL_DEBUG_LOG("nvgCreatFont %s\n", face->filePath);
    }

    face->nvgFontId = id;
    if (ctxIds) *ctxIds = id;
    return id;
}

/*
 *----------------------------------------------------------------------
 * gNvgFontRegistry --
 *
 *   Cross-font side table recording, for every (WaylandFont, NVGcontext)
 *   pair cached in a WaylandFont's own nvgContexts list, which WaylandFont
 *   owns that cache entry. This lets TkWaylandFontContextDestroyed() purge
 *   every stale cache entry for a given NVGcontext* across ALL fonts right
 *   before that context's address can be recycled by a later
 *   nvgCreateGLES3() call (see comment there for why this matters).
 *
 *   This does not require any changes to the WaylandFont/NvgFontContext
 *   struct layout in tkWaylandInt.h - it is a purely additive, self
 *   contained registry local to this file.
 */
typedef struct NvgFontRegEntry {
    NVGcontext *vg;
    WaylandFont *owner;
    struct NvgFontRegEntry *next;
} NvgFontRegEntry;

static NvgFontRegEntry *gNvgFontRegistry = NULL;

/*
 *----------------------------------------------------------------------
 * TkWaylandFontContextDestroyed --
 *
 *   Must be called BEFORE an NVGcontext created via nvgCreateGLES3() is
 *   handed to nvgDeleteGLES3()/freed. Purges every cached NvgFontContext
 *   entry (across every WaylandFont) that refers to this context pointer.
 *
 *   Why this is necessary: EnsureNvgFont() caches loaded font IDs keyed
 *   by raw NVGcontext* pointer identity. Popup menus destroy and
 *   recreate their NVGcontext on essentially every open/close/resize
 *   (TkWaylandPopupCreateRenderer/DestroyRenderer). Because these
 *   allocations are all the same size and happen in a tight churn, a
 *   freed context's heap address is frequently reused by the very next
 *   nvgCreateGLES3() call. Without this purge, EnsureNvgFont() sees a
 *   pointer match against the stale cache entry and returns a fontId
 *   that was never loaded into the NEW (visually unrelated) context's
 *   font atlas. nvgFontFaceId() then silently selects nothing, so text
 *   stops rendering - reproducing exactly as "works the first time,
 *   blank on every subsequent open."
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Frees the matching NvgFontContext node(s) and registry entries.
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandFontContextDestroyed(
    NVGcontext *vg)
{
    if (!vg) return;

    /* Color emoji image handles are per-context as well. */
    ColorGlyphContextDestroyed(vg);

    NvgFontRegEntry **pp = &gNvgFontRegistry;
    while (*pp) {
        NvgFontRegEntry *entry = *pp;
        if (entry->vg == vg) {
            WaylandFont *fontPtr = entry->owner;
            NvgFontContext **fpp = &fontPtr->nvgContexts;
            if (fontPtr->faceIdsVg == vg) {
                fontPtr->faceIdsVg = NULL;
            }
            while (*fpp) {
                if ((*fpp)->vg == vg) {
                    NvgFontContext *dead = *fpp;
                    *fpp = dead->next;
                    free(dead->faceIds);
                    free(dead);
                    if (fontPtr->nvgContextCount > 0) {
                        fontPtr->nvgContextCount--;
                    }
                    break;
                }
                fpp = &(*fpp)->next;
            }
            *pp = entry->next;
            free(entry);
            continue;
        }
        pp = &entry->next;
    }
}

/*
 *----------------------------------------------------------------------
 * EnsureNvgFont --
 *
 *   Ensure all faces are loaded into the NanoVG context and wire up the
 *   fallback chain: face[0] → face[1] → … → face[n] (Fontconfig-discovered,
 *   including emoji coverage if a system emoji font is available).
 *
 *   Font IDs are per-NVG-context. We must track which
 *   fonts have been loaded for each context separately.
 *
 * Results:
 *   NanoVG ID of the primary (face[0]) font, or -1 on failure.
 *
 * Side effects:
 *   Loads fonts into NanoVG and sets up fallback relationships.
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int
EnsureNvgFont(
    WaylandFont *fontPtr,
    NVGcontext *vg)
{
    if (!vg || !fontPtr) return -1;

    /* Check if already loaded for this specific NVG context. */
    NvgFontContext *ctx = fontPtr->nvgContexts;
    while (ctx) {
        if (ctx->vg == vg) {
            /*
             * The ids of the faces are those of the context which loaded
             * them last: make them this context's.
             */
            if (fontPtr->faceIdsVg != vg) {
                for (int i = 0; i < fontPtr->nfaces; i++) {
                    fontPtr->faces[i].nvgFontId = ctx->faceIds[i];
                }
                fontPtr->faceIdsVg = vg;
            }
            fontPtr->nvgFontId = ctx->fontId;
            return ctx->fontId;
        }
        ctx = ctx->next;
    }

    /*
     * The primary NanoVG font is shared (see MakeNvgFaceName); if it
     * exists, its fallbacks were already added.
     */
    int primaryExisted = 0;
    if (fontPtr->nfaces > 0) {
	char name[64];
	MakeNvgFaceName(fontPtr, 0, name, sizeof(name));
	primaryExisted = (nvgFindFont(vg, name) >= 0);
    }

    /* Load each face into this context. */
    int primaryId = -1;
    int primaryFace = -1;
    for (int i = 0; i < fontPtr->nfaces; i++) {
        int id = EnsureNvgFaceFont(fontPtr, i, vg);
        /*
         * Use the first face that actually loads as primary, so an
         * unloadable faces[0] (bitmap/CFF/missing file) falls through to
         * the next Fontconfig match (e.g. DejaVu Sans Mono) instead of
         * straight to the hard-coded DejaVu Sans fallback below.
         */
        if (primaryId < 0 && id >= 0) {
            primaryId = id;
            primaryFace = i;
        }
    }

    /* If primary failed, try system fallbacks. */
    if (primaryId < 0) {
        const char *fallback_paths[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/TTF/DejaVuSans.ttf",
            "/usr/share/fonts/dejavu/DejaVuSans.ttf"
        };
        for (int i = 0; i < (int)(sizeof(fallback_paths)/sizeof(fallback_paths[0])); i++) {
            if (fallback_paths[i] && access(fallback_paths[i], R_OK) == 0) {
                char name[64];
                snprintf(name, sizeof(name), "__fallback_%p", (void*)vg);
                primaryId = nvgCreateFont(vg, name, fallback_paths[i]);
		GL_DEBUG_LOG("nvgCreatFont %s\n", fallback_paths[i]);
                if (primaryId >= 0) {
                    break;
                }
            }
        }
        if (primaryId < 0) {
            primaryId = nvgFindFont(vg, "sans");
            if (primaryId < 0) {
                primaryId = nvgCreateFont(vg, "sans",
                    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
		GL_DEBUG_LOG("nvgCreatFont DejaVuSans\n");
            }
        }
    }

    /*
     * Wire fallback chain on the primary face.
     *
     * Emoji coverage is intentionally NOT special-cased here. Emoji
     * codepoints are always forced through the HarfBuzz shaping path
     * (see IsSimpleOnly), where each glyph's font comes from
     * GetRunFaceIndex() walking fontPtr->faces[] - a chain built purely
     * from Fontconfig (see InitFont/FcFontSort). A NanoVG-level fallback
     * font registered here would only ever be reachable by NanoVG's own
     * internal nvgText() fallback, which the shaped path never calls, so
     * it would sit dead.
     */
    if (primaryId >= 0 && !(primaryExisted && primaryFace == 0)) {
        for (int i = 0; i < fontPtr->nfaces; i++) {
            int fb = fontPtr->faces[i].nvgFontId;
            if (i != primaryFace && fb >= 0) {
                nvgAddFallbackFontId(vg, primaryId, fb);
            }
        }
    }

    /* Store the loaded font ID for this context. */
    if (primaryId >= 0) {
        NvgFontContext *newCtx = (NvgFontContext*)calloc(1, sizeof(NvgFontContext));
        if (newCtx) {
            newCtx->faceIds = (int *)malloc(
                    (fontPtr->nfaces + 1) * sizeof(int));
            if (!newCtx->faceIds) {
                free(newCtx);
                fontPtr->nvgFontId = primaryId;
                fontPtr->faceIdsVg = vg;
                return primaryId;
            }
            for (int i = 0; i < fontPtr->nfaces; i++) {
                newCtx->faceIds[i] = fontPtr->faces[i].nvgFontId;
            }
            newCtx->vg = vg;
            newCtx->fontId = primaryId;
            newCtx->next = fontPtr->nvgContexts;
            fontPtr->nvgContexts = newCtx;
            fontPtr->nvgContextCount++;

            /*
             * Register in the cross-font registry so a future
             * TkWaylandFontContextDestroyed(vg) call can find and
             * purge this entry before its address gets recycled.
             */
            NvgFontRegEntry *reg = (NvgFontRegEntry*)malloc(sizeof(NvgFontRegEntry));
            if (reg) {
                reg->vg = vg;
                reg->owner = fontPtr;
                reg->next = gNvgFontRegistry;
                gNvgFontRegistry = reg;
            }
        }
        fontPtr->nvgFontId = primaryId;
    }
    fontPtr->faceIdsVg = vg;

    return primaryId;
}

/*
 *----------------------------------------------------------------------
 * InitFont --
 *
 *   Initialize a WaylandFont from the requested Tk font attributes:
 *   resolve the family through Fontconfig (building an appropriate
 *   serif/sans/mono/emoji fallback stack), populate fontPtr->faces
 *   with the resulting matches, compute pixel metrics from the primary
 *   face via stb_truetype, and initialize the HarfBuzz shaper.
 *
 *   Also bumps fontPtr->generation so that NanoVG font names derived
 *   from fontPtr address + face index (see EnsureNvgFaceFont) are
 *   unique across "font configure" reconfigure cycles.
 *
 * Results:
 *   None.  fontPtr is fully populated.
 *
 * Side effects:
 *   Allocates Fontconfig patterns, fontsets, and per-face metadata;
 *   queries Fontconfig and reads the primary font file.
 *----------------------------------------------------------------------
 */

/*
 *----------------------------------------------------------------------
 *
 * ActualPointSize --
 *
 *	Converts the pixel size of a font to points, for its actual
 *	attributes, as the other platforms report them ("font actual").
 *
 * Results:
 *	The size in points.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static double
ActualPointSize(
    Tk_Window tkwin,		/* For the pixel->point conversion, or NULL. */
    double pixels,		/* Pixel size of the font. */
    double dpi)			/* Resolution to use if tkwin is NULL. */
{
    if (tkwin) {
	return TkFontGetPoints(tkwin, -pixels);
    }
    return pixels * 72.0 / dpi;
}

/* The last generation given to a WaylandFont, see InitFont(). */
static unsigned int fontGenerationCounter = 0;

static void
InitFont(
    Tk_Window tkwin,
    const TkFontAttributes *faPtr,
    WaylandFont *fontPtr)
{
    TkFontAttributes *fa = &fontPtr->font.fa;
    TkFontMetrics *fm = &fontPtr->font.fm;
    *fa = *faPtr;
    /* Pixel size calculation with proper DPI handling. */
    double ptSize = faPtr->size;
    double basePixels;

    /*
     * A named font's WaylandFont* is reused in place across "font
     * configure" (see TkpGetFontFromAttributes), and DeleteFont() frees
     * and reallocates fontPtr->faces on every reconfigure -- but
     * EnsureNvgFaceFont() names each face "__wlfont_%p_%d" from fontPtr's
     * (unchanging) address and the face index alone. Without this,
     * reconfiguring a font to a new family regenerates the identical
     * name, nvgFindFont() finds the OLD glyph data still registered
     * under it in this vg's fontstash table, and the new file is never
     * loaded -- the font never visibly updates. Bumping the generation
     * here and folding it into the name guarantees each reconfigure gets
     * a name NanoVG has never seen.
     *
     * The generation comes from a global counter, not from fontPtr: a new
     * WaylandFont can be allocated at the address of a freed one, and
     * starting from the same generation would give it the name of the
     * freed font, with the glyph data of a different typeface.
     */
    fontPtr->generation = ++fontGenerationCounter;

    if (!tkwin) {
	tkwin = (Tk_Window) TkWaylandGetTkWindow(mainGlfwWindow);
    }

    /* Default dpi in case the screen info does not exist or tkwin is NULL
     * (early startup: bootstrap window exists but winPtr not yet wired). */
    double dpi = 96.0;
    if (!tkwin) {
        DEBUG_LOG("InitFont: font %s with no tkwin yet (family=%s size=%lf) - using %.0f dpi fallback",
                  faPtr->family ? faPtr->family : "(null)", faPtr->family ? faPtr->family : "(null)", fa->size, dpi);
    } else {
        DEBUG_LOG("InitFont: font %s for window %s at size %lf",
                  faPtr->family, Tk_PathName(tkwin), fa->size);
        DEBUG_LOG("InitFont: computing dpi for %s", Tk_PathName(tkwin));
        Screen *screen = Tk_Screen(tkwin);
        if (screen && WidthMMOfScreen(screen) > 0) {

	double screenDpi = (double)WidthOfScreen(screen) * 25.4
	    / (double)WidthMMOfScreen(screen);
	/* Use actual screen DPI for all fonts. */
	if (screenDpi >= 72.0 && screenDpi <= 480.0) {
	    dpi = screenDpi;
	}
    }
    }
    DEBUG_LOG("InitFont: Using dpi = %f", dpi);
    if (ptSize < 0.0) {
        /* Negative size means pixels already. */
        basePixels = -ptSize;
	DEBUG_LOG("InitFont: specified %f pixels -> %g pixels",
	    -ptSize, basePixels);
    } else if (ptSize > 0.0) {
        /*
         * Positive size means points - convert to pixels as the other
         * platforms do, so that "tk scaling" applies, and so that
         * TkFontGetPoints() converts the pixels back to the same points.
         */
        if (tkwin) {
            basePixels = TkFontGetPixels(tkwin, ptSize);
        } else {
            basePixels = ptSize * dpi / 72.0;
        }
        if (basePixels < 1) {
            basePixels = 1;
        }
	DEBUG_LOG("InitFont: specified %f points -> %g pixels",
	    ptSize, basePixels);
    } else {
        /* Default size: 10 points at screen DPI. */
        basePixels = dpi * 10.0 / 72.0;
        if (basePixels < 1) {
            basePixels = 1;
        }
	DEBUG_LOG("InitFont: using default size of %g pixels", basePixels);
    }
    if (basePixels < 1) {
        basePixels = 1;
    }
    fontPtr->pixelSize = basePixels;
    int bold   = (faPtr->weight == TK_FW_BOLD);
    int italic = (faPtr->slant  == TK_FS_ITALIC);
    const char *family = faPtr->family;

    /*
     * Determine font category for fallback stack selection.
     */
    bool isGenericSans = false;
    bool isGenericSerif = false;
    bool isGenericMono = false;

    if (!family || family[0] == '\0' ||
        strcasecmp(family, "sans") == 0 ||
        strcasecmp(family, "sans-serif") == 0 ||
        strcasecmp(family, "helvetica") == 0 ||
        strcasecmp(family, "arial") == 0 ||
        strcasecmp(family, "verdana") == 0 ||
        strcasecmp(family, "tahoma") == 0 ||
        strcasecmp(family, "TkDefaultFont") == 0 ||
        strcasecmp(family, "TkTextFont") == 0 ||
        strcasecmp(family, "TkMenuFont") == 0 ||
        strcasecmp(family, "TkHeadingFont") == 0 ||
        strcasecmp(family, "TkCaptionFont") == 0 ||
        strcasecmp(family, "TkSmallCaptionFont") == 0 ||
        strcasecmp(family, "TkIconFont") == 0 ||
        strcasecmp(family, "TkTooltipFont") == 0) {
        isGenericSans = true;
    } else if (family && (strcasestr(family, "serif") ||
               strcasestr(family, "times") ||
               strcasestr(family, "georgia") ||
               strcasestr(family, "garamond") ||
               strcasestr(family, "palatino"))) {
        isGenericSerif = true;
    } else if (family && (strcasestr(family, "mono") ||
               strcasestr(family, "courier") ||
               strcasecmp(family, "TkFixedFont") == 0 ||
               strcasestr(family, "fixed"))) {
        isGenericMono = true;
    }

    FcPattern *pat = FcPatternCreate();
    if (!pat) {
        if (!fa->family || fa->family[0] == '\0') {
            fa->family = Tk_GetUid("sans-serif");
        }
        return;
    }

    /* Pattern construction - preserve requested family. */
    if (family && family[0] != '\0') {
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)family);
    }

    /*
     * Build appropriate fallback stack based on font category.
     * This preserves serif/mono when requested.
     */
    if (isGenericSerif || (family && IsSerifFace(pat))) {
        /* Serif fallback stack. */
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"serif");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Times New Roman");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Times");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Liberation Serif");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"DejaVu Serif");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"FreeSerif");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Noto Serif");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Georgia");
    } else if (isGenericMono || (family && strcasestr(family, "courier"))) {
        /* Monospace fallback stack. */
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"monospace");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Courier New");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Courier");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Liberation Mono");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"DejaVu Sans Mono");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"FreeMono");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Noto Mono");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Inconsolata");
    } else {
        /* Sans-serif fallback stack (default). */
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"sans-serif");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Noto Sans");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"DejaVu Sans");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Liberation Sans");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"FreeSans");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Arial");
        FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Helvetica");
    }

    /*
     * Monochrome emoji fallbacks for text-presentation symbols.  Color
     * emoji fonts are not requested here (FC_COLOR=false below keeps
     * them out of faces[0]); a color bitmap face is appended later by
     * EnsureColorEmojiFace() and drawn via DrawColorGlyph().
     */
    FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Noto Emoji");
    FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"Symbola");
    FcPatternAddString(pat, FC_FAMILY, (FcChar8 *)"emoji");

    FcPatternAddInteger(pat, FC_WEIGHT,
                        bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pat, FC_SLANT,
                        italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcPatternAddDouble(pat, FC_PIXEL_SIZE, (double)fontPtr->pixelSize);
    FcPatternAddBool(pat, FC_HINTING,   FcTrue);
    FcPatternAddBool(pat, FC_AUTOHINT,  FcTrue);
    FcPatternAddBool(pat, FC_ANTIALIAS, FcTrue);
    FcPatternAddBool(pat, FC_COLOR,     FcFalse);   /* Keep color fonts out of faces[0]. */
    FcPatternAddBool(pat, FC_SCALABLE,  FcTrue);    /* No bitmap fonts. */
    if (isGenericMono) {
        /* Prefer fixed-pitch faces over merely mono-sounding names. */
        FcPatternAddInteger(pat, FC_SPACING, FC_MONO);
    }

    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);

    FcResult result;
    FcFontSet *set = FcFontSort(NULL, pat, FcTrue, NULL, &result);

    /*
     * Move any remaining color-emoji faces to the very end
     * so they can never become faces[0].
     */
    if (set && set->nfont > 1) {
        int n = set->nfont;
        for (int i = 0; i < n; ) {
            if (IsColorFcPattern(set->fonts[i])) {
                FcPattern *bad = set->fonts[i];
                memmove(&set->fonts[i], &set->fonts[i + 1],
                        (n - i - 1) * sizeof(FcPattern *));
                set->fonts[n - 1] = bad;
                n--;
                /* Do not advance i – examine the face that just slid in. */
            } else {
                i++;
            }
        }
        set->nfont = n;
    }

    /*
     * If we asked for a sans-like family and the primary face
     * looks like a serif, swap the first real sans face
     * to the front.
     */
    if (isGenericSans && set && set->nfont > 1) {
        FcChar8 *primFam = NULL;
        FcPatternGetString(set->fonts[0], FC_FAMILY, 0, &primFam);
        bool primIsSerif = false;
        if (primFam) {
            const char *f = (const char *)primFam;
            if ((strcasestr(f, "serif") && !strcasestr(f, "sans")) ||
                strcasestr(f, "times") || strcasestr(f, "georgia") ||
                strcasestr(f, "garamond") || strcasestr(f, "palatino") ||
                strcasestr(f, "nimbus roman") ||
                strcasestr(f, "liberation serif") ||
                strcasestr(f, "free serif") ||
                strcasestr(f, "dejavu serif")) {
                primIsSerif = true;
            }
        }
        if (primIsSerif) {
            for (int i = 1; i < set->nfont; i++) {
                FcChar8 *fam = NULL;
                FcPatternGetString(set->fonts[i], FC_FAMILY, 0, &fam);
                if (fam) {
                    const char *f = (const char *)fam;
                    if (strcasestr(f, "sans") ||
                        strcasestr(f, "helvetica") ||
                        strcasestr(f, "arial") ||
                        strcasestr(f, "dejavu") ||
                        strcasestr(f, "liberation sans") ||
                        strcasestr(f, "noto sans") ||
                        strcasestr(f, "free sans")) {
                        FcPattern *tmp = set->fonts[0];
                        set->fonts[0] = set->fonts[i];
                        set->fonts[i] = tmp;
                        break;
                    }
                }
            }
        }
    }

    /*
     * When a concrete non-generic family was requested,
     * pull the best name match to the front (if any).
     */
    if (!isGenericSans && family && family[0] && set && set->nfont > 0) {
        int best = -1;
        for (int i = 0; i < set->nfont; i++) {
            FcChar8 *fam = NULL;
            if (FcPatternGetString(set->fonts[i], FC_FAMILY, 0, &fam)
                    == FcResultMatch && fam) {
                if (strcasestr((const char *)fam, family) ||
                    strcasestr(family, (const char *)fam)) {
                    best = i;
                    break;
                }
            }
        }
        if (best > 0) {
            FcPattern *tmp = set->fonts[0];
            set->fonts[0] = set->fonts[best];
            set->fonts[best] = tmp;
        }
    }

    /*
     * When a monospace font was requested, make sure faces[0] really is
     * fixed-pitch.  Mirrors the sans-serif correction above: FcFontSort
     * can rank a proportional face first when the requested family is
     * unknown or a generic alias.  Runs after the name-match step so it
     * has the final say.
     */
    if (isGenericMono && set && set->nfont > 1) {
        int monoIdx = -1;
        for (int i = 0; i < set->nfont && monoIdx < 0; i++) {
            int spacing = FC_PROPORTIONAL;
            bool isMono = false;
            if (FcPatternGetInteger(set->fonts[i], FC_SPACING, 0, &spacing)
                    == FcResultMatch && spacing >= FC_DUAL) {
                isMono = true;
            } else if (IsMonospaceFace(set->fonts[i])) {
                isMono = true;
            }
            if (isMono && !IsColorFcPattern(set->fonts[i]) &&
                    IsLoadableOutlineFace(set->fonts[i])) {
                monoIdx = i;
            }
        }
        if (monoIdx > 0) {
            FcPattern *tmp = set->fonts[0];
            set->fonts[0] = set->fonts[monoIdx];
            set->fonts[monoIdx] = tmp;
        }
    }

    /* Last-resort hard-coded paths if Fontconfig returned nothing. */
    if (!set || set->nfont == 0) {
        FcPatternDestroy(pat);
        pat = FcPatternCreate();
        if (!pat) {
            fa->family = Tk_GetUid("sans-serif");
            return;
        }
        const char *fallback[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/TTF/DejaVuSans.ttf",
            "/usr/share/fonts/dejavu/DejaVuSans.ttf",
            NULL
        };
        for (int i = 0; fallback[i]; i++) {
            if (access(fallback[i], R_OK) == 0) {
                FcPatternAddString(pat, FC_FILE, (FcChar8 *)fallback[i]);
                FcPatternAddDouble(pat, FC_PIXEL_SIZE,
                                   (double)fontPtr->pixelSize);
                break;
            }
        }
        FcConfigSubstitute(NULL, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        set = FcFontSort(NULL, pat, FcTrue, NULL, &result);
    }

    fontPtr->pattern = pat;
    fontPtr->fontset = set;

    int nfaces = (set && set->nfont > 0) ? set->nfont : 0;
    if (nfaces > MAX_FACES) {
        nfaces = MAX_FACES;
    }

    fontPtr->faces = (WaylandFtFace *)Tcl_Alloc(
        (nfaces > 0 ? nfaces : 1) * sizeof(WaylandFtFace));
    fontPtr->nfaces = nfaces;
    memset(fontPtr->faces, 0,
           (nfaces > 0 ? nfaces : 1) * sizeof(WaylandFtFace));

    for (int i = 0; i < nfaces; i++) {
        WaylandFtFace *face = &fontPtr->faces[i];
        face->source    = set->fonts[i];
        face->nvgFontId = -1;
        face->isLoaded  = 0;
        face->nvgName[0] = '\0';

        FcCharSet *cs = NULL;
        if (FcPatternGetCharSet(set->fonts[i], FC_CHARSET, 0, &cs)
                == FcResultMatch) {
            face->charset = FcCharSetCopy(cs);
        }

        FcChar8 *fcPath = NULL;
        if (FcPatternGetString(set->fonts[i], FC_FILE, 0, &fcPath)
                == FcResultMatch && fcPath) {
            face->filePath = strdup((char *)fcPath);
        }

        int fcIdx = 0;
        FcPatternGetInteger(set->fonts[i], FC_INDEX, 0, &fcIdx);
        face->faceIndex = fcIdx;
    }

    /*
     * Guarantee complex-script coverage the same way GetEmojiFaceIndex()
     * guarantees emoji coverage: FcFontSort ranks candidates by closeness
     * to a Latin pattern, not by script coverage, so a face for Thai,
     * Lao, Khmer, CJK, Arabic or Hebrew can easily sort past MAX_FACES
     * and be silently dropped even though Fontconfig has one installed.
     * Tk's X11/Xft backend has no equivalent truncation, which is why the
     * same system fonts are found there but not here.
     *
     * Fixed for Thai/Lao tofu bug - probe each script.
     */
    {
        static const FcChar32 probes[] = {
            0x0E01, /* Thai */
            0x0E81, /* Lao */
            0x1780, /* Khmer */
            0x0EBC, /* Lao vowel */
            0x0EC0, /* Lao */
            0x4E2D  /* CJK */
        };
        for (size_t pi = 0; pi < sizeof(probes)/sizeof(probes[0]); pi++) {
            FcChar32 probe = probes[pi];
            bool have = false;
            for (int fi = 0; fi < nfaces && !have; fi++) {
                if (fontPtr->faces[fi].charset &&
                    FcCharSetHasChar(fontPtr->faces[fi].charset, probe)) {
                    have = true;
                }
            }
            if (have) continue;
            FcPattern *probePat = FcPatternCreate();
            if (!probePat) continue;
            FcCharSet *want = FcCharSetCreate();
            if (!want) { FcPatternDestroy(probePat); continue; }
            FcCharSetAddChar(want, probe);
            FcPatternAddCharSet(probePat, FC_CHARSET, want);
            FcPatternAddDouble(probePat, FC_PIXEL_SIZE, (double)fontPtr->pixelSize);
            FcConfigSubstitute(NULL, probePat, FcMatchPattern);
            FcDefaultSubstitute(probePat);
            FcResult res;
            FcPattern *match = FcFontMatch(NULL, probePat, &res);
            if (match && FcFontSetAdd(fontPtr->fontset, match)) {
                WaylandFtFace *grown = (WaylandFtFace *)Tcl_Realloc(
                    fontPtr->faces, (nfaces + 1) * sizeof(WaylandFtFace));
                if (grown) {
                    fontPtr->faces = grown;
                    memset(&fontPtr->faces[nfaces], 0, sizeof(WaylandFtFace));
                    fontPtr->faces[nfaces].source    = match;
                    fontPtr->faces[nfaces].nvgFontId = -1;
                    FcCharSet *cs = NULL;
                    if (FcPatternGetCharSet(match, FC_CHARSET, 0, &cs) == FcResultMatch) {
                        fontPtr->faces[nfaces].charset = FcCharSetCopy(cs);
                    }
                    FcChar8 *fcPath = NULL;
                    if (FcPatternGetString(match, FC_FILE, 0, &fcPath) == FcResultMatch && fcPath) {
                        fontPtr->faces[nfaces].filePath = strdup((char *)fcPath);
                    }
                    int fcIdx = 0;
                    FcPatternGetInteger(match, FC_INDEX, 0, &fcIdx);
                    fontPtr->faces[nfaces].faceIndex = fcIdx;
                    nfaces++;
                    fontPtr->nfaces = nfaces;
                }
            } else if (match) {
                FcPatternDestroy(match);
            }
            FcCharSetDestroy(want);
            FcPatternDestroy(probePat);
        }
    }

    /*
     * Guarantee a color bitmap emoji face (if the system has one) even
     * when FcFontSort ranked it past MAX_FACES.
     */
    EnsureColorEmojiFace(fontPtr);
    nfaces = fontPtr->nfaces;

    /* Record the actual family that ended up as primary. */
    if (nfaces > 0 && fontPtr->faces[0].source) {
        FcChar8 *resolvedFamily = NULL;
        if (FcPatternGetString(fontPtr->faces[0].source, FC_FAMILY, 0,
                               &resolvedFamily) == FcResultMatch
            && resolvedFamily) {
            fa->family = Tk_GetUid((char *)resolvedFamily);
        }
    }
    /* Safety net – never leave fa.family NULL/empty. */
    if (!fa->family || fa->family[0] == '\0') {
        if (!isGenericSans && family && family[0] != '\0') {
            fa->family = Tk_GetUid(family);
        } else {
            fa->family = Tk_GetUid("sans-serif");
        }
    }

     /* Metrics from the primary face using proper scaling. */
    if (nfaces > 0 && fontPtr->faces[0].filePath) {
        FILE *fd = fopen(fontPtr->faces[0].filePath, "rb");
        if (fd) {
            fseek(fd, 0, SEEK_END);
            long sz = ftell(fd);
            fseek(fd, 0, SEEK_SET);

            /* Use stack allocation for font buffer when possible. */
            unsigned char *buf = NULL;
            bool heapAllocated = false;

            /* Only stack allocate if size is reasonable (<= 1MB). */
            if (sz <= 1024 * 1024 && sz > 0) {
                unsigned char stackBuf[sz];
                buf = stackBuf;

                if (buf && (long)fread(buf, 1, sz, fd) == sz) {
                    stbtt_fontinfo info;
		    int offset = stbtt_GetFontOffsetForIndex(
			buf, fontPtr->faces[0].faceIndex);
		    if (offset < 0) {
			DEBUG_LOG("Failed to get offset for face %d in %s",
			    fontPtr->faces[0].faceIndex,
			    fontPtr->faces[0].filePath);
			/* Fall back to offset 0 to avoid crashing. */
			offset = 0;
		    }
                    if (stbtt_InitFont(&info, buf, offset)) {
                        /*
                         * The pixel size is the em size, as in fontstash
                         * (which draws the text) and on other platforms,
                         * not the height from descender to ascender.
                         */
                        float scale = stbtt_ScaleForMappingEmToPixels(
                            &info, (float)fontPtr->pixelSize);
                        int asc, desc, linegap;
                        stbtt_GetFontVMetrics(&info, &asc, &desc, &linegap);
                        /* Round up, as Xft does. */
                        fm->ascent  = (int)ceilf(asc * scale);
                        fm->descent = (int)ceilf(-desc * scale);
                        /* Get proper character widths. */
                        int adv_W, adv_space, lsb;
                        stbtt_GetCodepointHMetrics(&info, 'W', &adv_W, &lsb);
                        stbtt_GetCodepointHMetrics(&info, ' ', &adv_space, &lsb);
                        /* Use the widest character for maxWidth. */
                        int adv_M;
                        stbtt_GetCodepointHMetrics(&info, 'M', &adv_M, &lsb);
                        fm->maxWidth = (int)(
			    (adv_W > adv_M ? adv_W : adv_M) * scale + 0.5f);
                        /* Check if truly monospaced. */
                        int adv_dot, adv_x;
                        stbtt_GetCodepointHMetrics(&info, '.', &adv_dot, &lsb);
                        stbtt_GetCodepointHMetrics(&info, 'x', &adv_x, &lsb);
                        fm->fixed = (adv_W == adv_space &&
                                    adv_W == adv_dot &&
                                    adv_W == adv_x);

                        fa->size = ActualPointSize(tkwin, fontPtr->pixelSize, dpi);
                    }
                }
                /* StackBuf automatically freed when scope ends. */
            } else {
                /* Heap allocation for large files. */
                buf = (unsigned char *)Tcl_Alloc((int)sz);
                heapAllocated = true;
                if (buf && (long)fread(buf, 1, sz, fd) == sz) {
                    stbtt_fontinfo info;
                    if (stbtt_InitFont(&info, buf,
                                       stbtt_GetFontOffsetForIndex(
                                           buf, fontPtr->faces[0].faceIndex))) {
                        /*
                         * The pixel size is the em size, as in fontstash
                         * (which draws the text) and on other platforms,
                         * not the height from descender to ascender.
                         */
                        float scale = stbtt_ScaleForMappingEmToPixels(
                            &info, (float)fontPtr->pixelSize);
                        int asc, desc, linegap;
                        stbtt_GetFontVMetrics(&info, &asc, &desc, &linegap);
                        /* Round up, as Xft does. */
                        fm->ascent  = (int)ceilf(asc * scale);
                        fm->descent = (int)ceilf(-desc * scale);
                        /* Get proper character widths. */
                        int adv_W, adv_space, lsb;
                        stbtt_GetCodepointHMetrics(&info, 'W', &adv_W, &lsb);
                        stbtt_GetCodepointHMetrics(&info, ' ', &adv_space, &lsb);

                        /* Use the widest character for maxWidth. */
                        int adv_M;
                        stbtt_GetCodepointHMetrics(&info, 'M', &adv_M, &lsb);
                        fm->maxWidth = (int)((adv_W > adv_M ? adv_W : adv_M) * scale + 0.5f);

                        /* Check if truly monospaced. */
                        int adv_dot, adv_x;
                        stbtt_GetCodepointHMetrics(&info, '.', &adv_dot, &lsb);
                        stbtt_GetCodepointHMetrics(&info, 'x', &adv_x, &lsb);
                        fm->fixed = (adv_W == adv_space &&
                                    adv_W == adv_dot &&
                                    adv_W == adv_x);

                        fa->size = ActualPointSize(tkwin, fontPtr->pixelSize, dpi);
                    }
                }
                if (heapAllocated && buf) {
                    Tcl_Free(buf);  /* Free heap-allocated buffer. */
                }
            }
            fclose(fd);
        }
    }

    /* Reasonable fallback metrics. */
    if (fm->ascent == 0 && fm->descent == 0) {
        fm->ascent   = (int)(fontPtr->pixelSize * 0.8 + 0.5);
        fm->descent  = (int)(fontPtr->pixelSize * 0.2 + 0.5);
        fm->maxWidth = (int)(fontPtr->pixelSize * 0.6 + 0.5);
        fm->fixed    = 0;
    }

    fontPtr->underlinePos = fm->descent / 2;
    if (fontPtr->underlinePos < 1) {
        fontPtr->underlinePos = 1;
    }
    fontPtr->barHeight = (int)(fontPtr->pixelSize * 0.07 + 0.5);
    if (fontPtr->barHeight < 1) {
        fontPtr->barHeight = 1;
    }

    fontPtr->nvgFontId = -1;
    fontPtr->font.fid  = (Font)(uintptr_t)fontPtr;

    WaylandShaper_Init(&fontPtr->shaper);
}

/*
 *----------------------------------------------------------------------
 * DeleteFont --
 *
 *   Frees all resources associated with a WaylandFont.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Releases Fontconfig, HarfBuzz, FreeType, and Tcl-allocated memory.
 *----------------------------------------------------------------------
 */

static void
DeleteFont(WaylandFont *fontPtr)
{
    WaylandShaper_Destroy(&fontPtr->shaper);

    /* Remove registry entries for this font. */
    NvgFontRegEntry **pp = &gNvgFontRegistry;
    while (*pp) {
        if ((*pp)->owner == fontPtr) {
            NvgFontRegEntry *dead = *pp;
            *pp = dead->next;
            free(dead);
            continue;
        }
        pp = &(*pp)->next;
    }

    /* Free per-context font IDs. */
    NvgFontContext *ctx = fontPtr->nvgContexts;
    while (ctx) {
        NvgFontContext *dead = ctx;
        ctx = ctx->next;
        free(dead->faceIds);
        free(dead);
    }
    fontPtr->nvgContexts = NULL;
    fontPtr->nvgContextCount = 0;
    fontPtr->faceIdsVg = NULL;

    for (int i = 0; i < fontPtr->nfaces; i++) {
        WaylandFtFace *face = &fontPtr->faces[i];
        if (face->hbFont) { hb_font_destroy(face->hbFont); face->hbFont = NULL; }
        if (face->hbFace) { hb_face_destroy(face->hbFace); face->hbFace = NULL; }
        if (face->hbBlob) { hb_blob_destroy(face->hbBlob); face->hbBlob = NULL; }
        if (face->charset)  { FcCharSetDestroy(face->charset); face->charset = NULL; }
        if (face->filePath) { free(face->filePath);            face->filePath = NULL; }
    }
    if (fontPtr->faces) {
        Tcl_Free(fontPtr->faces);
        fontPtr->faces  = NULL;
        fontPtr->nfaces = 0;
    }
    if (fontPtr->fontset) { FcFontSetDestroy(fontPtr->fontset); fontPtr->fontset = NULL; }
    if (fontPtr->pattern) { FcPatternDestroy(fontPtr->pattern); fontPtr->pattern = NULL; }
}

/*
 *----------------------------------------------------------------------
 * ColorFromGC --
 *
 *   Convert an X GC foreground color to an NVGcolor.
 *
 * Results:
 *   NVGcolor value.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

static NVGcolor
ColorFromGC(GC gc)
{
    if (gc) {
        XGCValues vals;
        NVGcolor c;

        TkWaylandGetGCValues(gc, GCForeground, &vals);
        c = TkWaylandPixelToNVG(vals.foreground);
        /*
         * Stippled GCs (canvas text -stipple, ...) are normally drawn
         * exactly, as pattern-filled glyph outlines (see
         * DrawStippledOutlineGlyph).  This density-scaled color is
         * only the fallback for glyphs with no usable outline
         * (color emoji, old HarfBuzz): the glyph atlas cannot take
         * an image-pattern paint, so approximate the stipple by the
         * fraction of its bits that are set.  1.0 for unstippled GCs.
         */
        c.a *= TkWaylandStippleDensity(gc);
        return c;
    }
    return nvgRGBA(0, 0, 0, 255);
}

/*
 * Standard Tk named fonts to register at startup. Table is at file scope
 * so both TkpFontPkgInit() and the deferred idle callback below can use it.
 */
static const struct {
    const char *tkName;
    const char *family;
    int         points;
    int         bold;
    int         italic;
} wlNamedFonts[] = {
    { "TkDefaultFont",      "sans-serif", 10, 0, 0 },
    { "TkTextFont",         "sans-serif", 10, 0, 0 },
    { "TkFixedFont",        "monospace",  10, 0, 0 },
    { "TkHeadingFont",      "sans-serif", 10, 1, 0 },
    { "TkCaptionFont",      "sans-serif", 12, 1, 0 },
    { "TkSmallCaptionFont", "sans-serif",  8, 0, 0 },
    { "TkIconFont",         "sans-serif", 10, 0, 0 },
    { "TkMenuFont",         "sans-serif", 10, 0, 0 },
    { "TkTooltipFont",      "sans-serif",  8, 0, 0 },
    { NULL, NULL, 0, 0, 0 }
};

/*
 *----------------------------------------------------------------------
 * CreateStandardNamedFonts --
 *
 *   Tcl_IdleProc that actually registers wlNamedFonts[] via
 *   TkCreateNamedFont(). Scheduled from TkpFontPkgInit() via
 *   Tcl_DoWhenIdle() instead of running inline - see the comment in
 *   TkpFontPkgInit() for why running this immediately at font-package-init
 *   time is unsafe.
 *
 *   By the time the event loop goes idle and this runs, Tk_Init() has
 *   finished: the main window is fully linked back to its TkMainInfo (so
 *   TkCreateNamedFont()'s tkwin->mainPtr->fontInfoPtr lookup is safe), and
 *   the "font" Tcl command is registered (not that this needs it, since it
 *   calls TkCreateNamedFont directly rather than eval'ing "font create").
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Creates the standard named fonts, or reports a diagnostic for any
 *   that fail for a reason other than already existing.
 *----------------------------------------------------------------------
 */

static void
CreateStandardNamedFonts(void *clientData)
{
    TkMainInfo *mainPtr = (TkMainInfo *) clientData;
    if (mainPtr == NULL || mainPtr->winPtr == NULL) {
        return;
    }

    TkWindow *winPtr = (TkWindow *) mainPtr->winPtr;
    if (winPtr->flags & TK_ALREADY_DEAD) {
        return;
    }
    Tcl_Interp *interp = mainPtr->interp;
    Tk_Window tkwin = (Tk_Window) mainPtr->winPtr;

    for (int i = 0; wlNamedFonts[i].tkName != NULL; i++) {
        TkFontAttributes fa;
        TkInitFontAttributes(&fa);
        fa.family = Tk_GetUid(wlNamedFonts[i].family);
        fa.size   = (double)wlNamedFonts[i].points;
        fa.weight = wlNamedFonts[i].bold   ? TK_FW_BOLD   : TK_FW_NORMAL;
        fa.slant  = wlNamedFonts[i].italic ? TK_FS_ITALIC : TK_FS_ROMAN;

        if (TkCreateNamedFont(interp, tkwin, wlNamedFonts[i].tkName, &fa)
                != TCL_OK) {
            const char *msg = Tcl_GetStringResult(interp);
            if (msg && strstr(msg, "already exists")) {
                /*
                 * Something (a script, another init path) defined this
                 * name before us.  If it was created with no attributes
                 * (empty family, size 0) it is useless and resolves to
                 * the default sans face, so fill it in.  A font that
                 * already has a family is left alone so applications
                 * can still customise the standard fonts.
                 */
                Tcl_ResetResult(interp);
                Tcl_Obj *cmd = Tcl_ObjPrintf(
                    "if {[font configure {%s} -family] eq {}} {"
                    "font configure {%s} -family {%s} -size %d "
                    "-weight %s -slant %s}",
                    wlNamedFonts[i].tkName, wlNamedFonts[i].tkName,
                    wlNamedFonts[i].family, wlNamedFonts[i].points,
                    wlNamedFonts[i].bold   ? "bold"   : "normal",
                    wlNamedFonts[i].italic ? "italic" : "roman");
                Tcl_IncrRefCount(cmd);
                Tcl_EvalObjEx(interp, cmd, TCL_EVAL_GLOBAL);
                Tcl_DecrRefCount(cmd);
            } else {
                DEBUG_LOG("tkWaylandFont: failed to create named font "
                        "\"%s\": %s",
                        wlNamedFonts[i].tkName,
                        (msg && *msg) ? msg : "(unknown error)");
            }
            Tcl_ResetResult(interp);
        }
    }
}

/*
 *----------------------------------------------------------------------
 * MainWindowDestroyed --
 *
 *   Event handler for the main window: cancels a pending
 *   CreateStandardNamedFonts idle when the main window is destroyed.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Cancels font idle task.
 *----------------------------------------------------------------------
 */

static void
MainWindowDestroyed(
    void *clientData,
    XEvent *eventPtr)
{
    if (eventPtr->type == DestroyNotify) {
	Tcl_CancelIdleCall(CreateStandardNamedFonts, clientData);
    }
}

/*
 *----------------------------------------------------------------------
 * TkpFontPkgInit --
 *
 *   Initialize the font subsystem and schedule creation of standard Tk
 *   named fonts.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Initializes Fontconfig; schedules an idle callback that defines the
 *   global Tk named fonts.
 *----------------------------------------------------------------------
 */

void
TkpFontPkgInit(TkMainInfo *mainPtr)
{
    if (!fcInitialized) {
        FcInit();
        fcInitialized = 1;
    }

    Tcl_DoWhenIdle(CreateStandardNamedFonts, mainPtr);

    /*
     * The application can be deleted before the idle callback runs (e.g.
     * a child interpreter which loads Tk and is deleted at once).  Cancel
     * the callback when the main window is destroyed, before mainPtr is
     * freed.
     */
    Tk_CreateEventHandler((Tk_Window) mainPtr->winPtr, StructureNotifyMask,
	    MainWindowDestroyed, mainPtr);
}


/*
 *----------------------------------------------------------------------
 * TkpGetNativeFont --
 *
 *   Create a TkFont from a native font name (not used extensively on Wayland).
 *
 * Results:
 *   Pointer to a TkFont structure.
 *
 * Side effects:
 *   Allocates and initializes a new font.
 *----------------------------------------------------------------------
 */

TkFont *
TkpGetNativeFont(Tk_Window tkwin, const char *name)
{
    /*
     * The standard named fonts (TkFixedFont, ...) are only registered from
     * an idle callback, so widgets created before the event loop first goes
     * idle would otherwise see them as unknown family names.  Resolve them
     * here with their real family/size/weight.
     */
    if (name != NULL) {
        for (int i = 0; wlNamedFonts[i].tkName != NULL; i++) {
            if (strcmp(name, wlNamedFonts[i].tkName) == 0) {
                TkFontAttributes fa;
                TkInitFontAttributes(&fa);
                fa.family = Tk_GetUid(wlNamedFonts[i].family);
                fa.size   = (double) wlNamedFonts[i].points;
                fa.weight = wlNamedFonts[i].bold ? TK_FW_BOLD : TK_FW_NORMAL;
                fa.slant  = wlNamedFonts[i].italic ? TK_FS_ITALIC : TK_FS_ROMAN;
                return TkpGetFontFromAttributes(NULL, tkwin, &fa);
            }
        }
    }

    /* Otherwise no native syntax (no XLFD, no HFONT, …): return NULL so the
     * generic parser handles {Helvetica 72} and {Times 16 bold}. */
    return NULL;
}

/*
 *----------------------------------------------------------------------
 * TkpGetFontFromAttributes --
 *
 *   Create or reuse a TkFont from the given attributes.
 *
 * Results:
 *   Pointer to a TkFont structure.
 *
 * Side effects:
 *   Allocates new font or reinitializes an existing one.
 *----------------------------------------------------------------------
 */

TkFont *
TkpGetFontFromAttributes(
    TkFont *tkFontPtr,
    Tk_Window tkwin,
    const TkFontAttributes *faPtr)
{
    WaylandFont *fontPtr;

    if (tkFontPtr == NULL) {
        fontPtr = (WaylandFont *)Tcl_Alloc(sizeof(WaylandFont));
        memset(fontPtr, 0, sizeof(WaylandFont));
    } else {
        fontPtr = (WaylandFont *)tkFontPtr;
        DeleteFont(fontPtr);
    }


    InitFont(tkwin, faPtr, fontPtr);

    /* Guarantee the public attribute is never null after construction. */
    if (!fontPtr->font.fa.family || fontPtr->font.fa.family[0] == '\0')
        fontPtr->font.fa.family = Tk_GetUid("sans-serif");

    return (TkFont *)fontPtr;
}

/*
 *----------------------------------------------------------------------
 * TkpDeleteFont --
 *
 *   Delete a TkFont and free all associated resources.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Frees memory and releases system font resources.
 *----------------------------------------------------------------------
 */

void
TkpDeleteFont(TkFont *tkFontPtr)
{
    WaylandFont *fontPtr = (WaylandFont *)tkFontPtr;
    DeleteFont(fontPtr);
}

/*
 *----------------------------------------------------------------------
 * TkpGetFontFamilies --
 *
 *   Return a list of available font family names.
 *
 *   The family list is built with FcFontList() against the process's
 *   current FcConfig. With a NULL config argument Fontconfig is forced
 *   to load its config and scan every font directory, which is
 *   expensive (seconds on a cold or large cache) and happens on every
 *   call - "font families" is queried during widget/interp setup, so
 *   that cost lands directly in interp bootstrap. Cache the resulting
 *   Tcl list and invalidate it only if the process's current FcConfig
 *   pointer changes (i.e. something called FcConfigSetCurrent()), so
 *   repeated calls in the same process are O(1).
 *
 * Results:
 *   None (sets interpreter result).
 *
 * Side effects:
 *   Queries Fontconfig on cache miss; otherwise returns the cached list.
 *----------------------------------------------------------------------
 */

void
TkpGetFontFamilies(
		   Tcl_Interp *interp,
		   TCL_UNUSED(Tk_Window))
{
    FcConfig *cfg = FcConfigGetCurrent();

    if (cachedFamilies && cfg == cachedFamiliesConfig) {
	Tcl_SetObjResult(interp, Tcl_DuplicateObj(cachedFamilies));
	return;
    }

    Tcl_Obj    *resultPtr = Tcl_NewListObj(0, NULL);
    FcPattern  *pat       = FcPatternCreate();
    FcObjectSet*os        = FcObjectSetBuild(FC_FAMILY, NULL);
    FcFontSet  *fs        = FcFontList(cfg, pat, os);

    if (fs) {
        Tcl_Obj *seen = Tcl_NewDictObj();
        for (int i = 0; i < fs->nfont; i++) {
            FcChar8 *family = NULL;
            if (FcPatternGetString(fs->fonts[i], FC_FAMILY, 0, &family)
		== FcResultMatch) {
                Tcl_Obj *key = Tcl_NewStringObj((char *)family, -1);
                Tcl_Obj *val;
                if (Tcl_DictObjGet(NULL, seen, key, &val) == TCL_OK
		    && val == NULL) {
                    Tcl_DictObjPut(NULL, seen, key, Tcl_NewIntObj(1));
                    Tcl_ListObjAppendElement(NULL, resultPtr, key);
                } else {
                    Tcl_DecrRefCount(key);
                }
            }
        }
        Tcl_DecrRefCount(seen);
        FcFontSetDestroy(fs);
    }

    FcObjectSetDestroy(os);
    FcPatternDestroy(pat);

    /* Refresh the cache. */
    if (cachedFamilies) {
	Tcl_DecrRefCount(cachedFamilies);
    }
    cachedFamilies       = Tcl_DuplicateObj(resultPtr);
    Tcl_IncrRefCount(cachedFamilies);
    cachedFamiliesConfig = cfg;

    Tcl_SetObjResult(interp, resultPtr);
}

/*
 *----------------------------------------------------------------------
 * TkpGetSubFonts --
 *
 *   Return a list of fallback font families used by this logical font.
 *
 * Results:
 *   None (sets interpreter result).
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

void
TkpGetSubFonts(
	       Tcl_Interp *interp,
	       Tk_Font tkfont)
{
    WaylandFont *fontPtr   = (WaylandFont *)tkfont;
    Tcl_Obj     *resultPtr = Tcl_NewListObj(0, NULL);

    for (int i = 0; i < fontPtr->nfaces; i++) {
        FcChar8 *family = NULL;
        if (fontPtr->faces[i].source &&
	    FcPatternGetString(fontPtr->faces[i].source,
			       FC_FAMILY, 0, &family) == FcResultMatch
	    && family) {
            Tcl_ListObjAppendElement(NULL, resultPtr,
				     Tcl_NewStringObj((char *)family, -1));
        }
    }
    Tcl_SetObjResult(interp, resultPtr);
}

/*
 *----------------------------------------------------------------------
 * TkpGetFontAttrsForChar --
 *
 *   Return the font attributes (family, weight, slant) that would be used
 *   to render the given character.
 *
 * Results:
 *   None (faPtr is filled).
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

void
TkpGetFontAttrsForChar(
		       TCL_UNUSED(Tk_Window),
		       Tk_Font tkfont,
		       int c,
		       TkFontAttributes *faPtr)
{
    WaylandFont *fontPtr = (WaylandFont *)tkfont;
    *faPtr = fontPtr->font.fa;

    FcChar32 uc = (FcChar32)c;
    for (int i = 0; i < fontPtr->nfaces; i++) {
        if (fontPtr->faces[i].charset &&
	    FcCharSetHasChar(fontPtr->faces[i].charset, uc)) {
            FcChar8 *family = NULL;
            if (fontPtr->faces[i].source &&
		FcPatternGetString(fontPtr->faces[i].source,
				   FC_FAMILY, 0, &family) == FcResultMatch
		&& family) {
                faPtr->family = Tk_GetUid((char *)family);
            }
            return;
        }
    }
}

/*
 *----------------------------------------------------------------------
 * Tk_MeasureChars --
 *
 *   Measure the width of a substring, with optional line‑breaking.
 *
 * Results:
 *   Number of bytes consumed, and *lengthPtr = pixel width.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

int
Tk_MeasureChars(
		Tk_Font tkfont,
		const char *source,
		Tcl_Size numBytes,
                int maxLength,
		int flags,
		int *lengthPtr)
{
    return Tk_MeasureCharsInContext(tkfont, source, numBytes,
				    0, numBytes, maxLength, flags, lengthPtr);
}

/*
 *----------------------------------------------------------------------
 * Tk_MeasureCharsInContext --
 *
 *   Measure a substring preserving full shaping context.
 *
 *   Simple LTR text: delegates to nvgTextGlyphPositions (cheap, exact).
 *   Complex/RTL text: uses ShapedGlyphBuffer cluster table from
 *   WaylandShaper_ShapeString with HarfBuzz advances for accurate layout.
 *
 * Results:
 *   Number of bytes consumed, and *lengthPtr = pixel width.
 *
 * Side effects:
 *   May shape the string and update internal caches.
 *----------------------------------------------------------------------
 */

int
Tk_MeasureCharsInContext(
			 Tk_Font     tkfont,
			 const char *source,
			 Tcl_Size    numBytes,
			 Tcl_Size    rangeStart,
			 Tcl_Size    rangeLength,
			 int         maxLength,
			 int         flags,
			 int        *lengthPtr)
{
    WaylandFont *fontPtr = (WaylandFont *)tkfont;

    if (rangeStart < 0 || rangeLength <= 0 ||
	rangeStart + rangeLength > numBytes ||
	(maxLength == 0 && !(flags & TK_AT_LEAST_ONE))) {
        *lengthPtr = 0;
        return 0;
    }
    if (maxLength > 32767) maxLength = 32767;

    int start = (int)rangeStart;
    int end   = (int)(rangeStart + rangeLength);

    /* Check if the range contains combining characters. */
    bool hasCombining = false;
    bool hasEmoji = false;
    for (int i = start; i < end; ) {
        FcChar32 uc;
        int clen = FcUtf8ToUcs4((const FcChar8 *)(source + i), &uc, end - i);
        if (clen <= 0) { i++; continue; }
        if (IsCombiningMark(uc)) {
            hasCombining = true;
            break;
        }
        if (IsEmoji(uc)) {
            hasEmoji = true;
        }
        i += clen;
    }

    /* Do NOT expand the range to cluster boundaries here.  Expanding
     * makes a range that ends (or starts) inside a cluster count the
     * whole cluster, and the neighbouring range -- the chunk on the
     * other side of the insertion cursor, whose boundary is what split
     * the cluster -- counts it again, because its range overlaps the
     * same cluster.  The sum of the two chunks' widths then exceeds
     * the width of the whole string by one cluster, and everything
     * after the cursor shifts right by that cluster as the cursor
     * moves across it: the jumping.  Instead the complex path below
     * assigns each glyph to exactly one range, the one its cluster
     * *starts* in, so a split cluster is counted once, by the chunk
     * containing its start, and the chunk after the cursor excludes it.
     */

    /* Simple LTR path: for strings WITHOUT combining characters or emoji. */
    if (IsSimpleOnly(source + start, end - start) && !hasCombining && !hasEmoji) {
        NVGcontext *vg = TkWaylandGetNVGContextForMeasure();
        if (!vg || EnsureNvgFont(fontPtr, vg) < 0) {
            /* No NVG context: rough per-character estimate. */
            int         width          = 0;
            const char *p              = source + start;
            const char *endPtr         = source + end;
            const char *lastBreak      = p;
            int         lastBreakWidth = 0;
            while (p < endPtr) {
                int ch;
                const char *next = p + Tcl_UtfToUniChar(p, &ch);
                int adv = (int)(fontPtr->pixelSize / 2);
                if (maxLength >= 0 && width + adv > maxLength) {
                    if ((flags & TK_WHOLE_WORDS) && lastBreak > p) {
                        *lengthPtr = lastBreakWidth;
                        return (int)(lastBreak - source - start);
                    }
                    if (!(flags & TK_PARTIAL_OK)) break;
                }
                if (ch == ' ' || ch == '\t') {
                    lastBreak      = next;
                    lastBreakWidth = width + adv;
                }
                width += adv;
                p = next;
            }
            if ((flags & TK_AT_LEAST_ONE) && p == source + start) {
                int ch; p += Tcl_UtfToUniChar(p, &ch);
                width += (int)(fontPtr->pixelSize / 2);
            }
            *lengthPtr = width;
            return (int)(p - source - start);
        }

        nvgSave(vg);
        nvgFontFaceId(vg, fontPtr->nvgFontId);
        nvgFontSize(vg, (float)fontPtr->pixelSize);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);

        const char *rangePtr = source + start;
        const char *rangeEnd = source + end;

        int nchars = 0;
        for (const char *p = rangePtr; p < rangeEnd; ) {
            int ch; p += Tcl_UtfToUniChar(p, &ch); nchars++;
        }
        if (nchars == 0) {
            *lengthPtr = 0;
            nvgRestore(vg);
            return 0;
        }

        NVGglyphPosition  stackPos[256];
        NVGglyphPosition *positions = stackPos;
        if (nchars > 256)
            positions = (NVGglyphPosition *)
		Tcl_Alloc(nchars * sizeof(NVGglyphPosition));

        /*
         * With a limit, lay out only a prefix of the range: 64 characters,
         * then 4 times more while all of them fit.  The text widget measures
         * a display line with the rest of the logical line as the range, and
         * laying out all of it each time made a long wrapped line quadratic
         * in its length.  Each prefix is laid out from the start of the
         * range, so the kerning is the same as for the whole range.
         */
        const char *layoutEnd = rangeEnd;
        int         npos;
        int         limit = (maxLength >= 0) ? 64 : nchars;

        for (;;) {
            int n = (limit < nchars) ? limit : nchars;

            layoutEnd = rangePtr;
            for (int i = 0; i < n && layoutEnd < rangeEnd; i++) {
                int ch;
                layoutEnd += Tcl_UtfToUniChar(layoutEnd, &ch);
            }
            npos = nvgTextGlyphPositions(vg, 0, 0, rangePtr, layoutEnd,
                                         positions, n);
            if (n >= nchars || npos <= 0
                    || positions[npos - 1].x > maxLength) {
                break;
            }
            limit *= 4;
        }

        int         pixelWidth     = 0;
        const char *term           = rangePtr;
        int         termWidth      = 0;
        int         sawNonSpace    = 0;
        const char *p              = rangePtr;
        int         pos            = 0;

        while (p < layoutEnd && pos < npos) {
            int ch;
            const char *next = p + Tcl_UtfToUniChar(p, &ch);

            /*
             * As on X11, a word ends before the first white space after a
             * non-space, so the white space at the end of a line does not
             * count.
             */
            if (ch < 256 && isspace(ch)) {
                if (sawNonSpace) {
                    term = p;
                    termWidth = pixelWidth;
                    sawNonSpace = 0;
                }
            } else {
                sawNonSpace = 1;
            }

            /*
             * The width up to the end of this character is where the next
             * one starts (its advance), not the right edge of its ink
             * (maxx), which can be wider and is not what Tk measures.
             */
            float glyphRight = (pos + 1 < npos) ? positions[pos + 1].x :
                    nvgTextBounds(vg, 0, 0, rangePtr, next, NULL);
            int newWidth = (int)ceil(glyphRight);
            if (maxLength >= 0 && newWidth > maxLength) {
                if ((flags & TK_PARTIAL_OK)
                        || ((flags & TK_AT_LEAST_ONE) && p == rangePtr)) {
                    pixelWidth = newWidth;
                    p = next;
                } else if ((flags & TK_WHOLE_WORDS)
                        && !((flags & TK_AT_LEAST_ONE) && termWidth == 0)) {
                    p = term;
                    pixelWidth = termWidth;
                }
                break;
            }
            pixelWidth = newWidth;
            p = next; pos++;
        }

        if ((flags & TK_AT_LEAST_ONE) && p == rangePtr && rangePtr < rangeEnd) {
            int ch;
            const char *next = rangePtr + Tcl_UtfToUniChar(rangePtr, &ch);
            float glyphRight = (npos > 1) ? positions[1].x :
                    nvgTextBounds(vg, 0, 0, rangePtr, next, NULL);
            pixelWidth = (int)ceil(glyphRight);
            p = next;
        }

        if (positions != stackPos) Tcl_Free(positions);
        nvgRestore(vg);
        *lengthPtr = pixelWidth;
        return (int)(p - rangePtr);
    }

    /* Complex / RTL / Combining path. */
    ShapedGlyphBuffer sbuf;
    if (!WaylandShaper_ShapeString(&fontPtr->shaper, fontPtr, source,
                                   (int)numBytes, &sbuf)
	|| sbuf.glyphCount <= 0) {
        *lengthPtr = 0;
        return 0;
    }

    if (maxLength < 0) {
        int minX = INT_MAX, maxX = INT_MIN;
        for (int i = 0; i < sbuf.glyphCount; i++) {
            int bo  = sbuf.glyphs[i].byteOffset;
            int boe = bo + sbuf.glyphs[i].clusterLen;
            /* Cluster-start assignment: a glyph belongs to the range
             * its cluster starts in, not to every range it overlaps. */
            if (bo >= start && bo < end) {
                int gx0 = sbuf.glyphs[i].x;
                int gx1 = gx0 + sbuf.glyphs[i].advanceX;
                if (gx0 < minX) minX = gx0;
                if (gx1 > maxX) maxX = gx1;
            }
        }
        *lengthPtr = (minX <= maxX) ? (maxX - minX) : 0;
        return (int)(end - start);
    }

    typedef struct { int start; int end; int advance; } ClusterInfo;
    ClusterInfo clusters[MAX_GLYPHS];
    int clusterCount = 0;

    for (int i = 0; i < sbuf.glyphCount; i++) {
        int bo  = sbuf.glyphs[i].byteOffset;
        int len = sbuf.glyphs[i].clusterLen;
        if (len <= 0) continue;
        int boe = bo + len;
        if (bo < start || bo >= end) continue;

        int found = -1;
        for (int j = 0; j < clusterCount; j++) {
            if (clusters[j].start == bo && clusters[j].end == boe)
                { found = j; break; }
        }
        if (found < 0) {
            if (clusterCount >= MAX_GLYPHS) break;
            found = clusterCount++;
            clusters[found].start   = bo;
            clusters[found].end     = boe;
            clusters[found].advance = 0;
        }
        clusters[found].advance += sbuf.glyphs[i].advanceX;
    }

    /* Sort by logical byte offset. */
    for (int i = 0; i < clusterCount - 1; i++) {
        for (int j = i + 1; j < clusterCount; j++) {
            if (clusters[j].start < clusters[i].start) {
                ClusterInfo tmp = clusters[i];
                clusters[i] = clusters[j];
                clusters[j] = tmp;
            }
        }
    }

    int width     = 0;
    int bestBytes = 0;
    for (int i = 0; i < clusterCount; i++) {
        int nw = width + clusters[i].advance;
        if (nw > maxLength) break;
        width     = nw;
        bestBytes = clusters[i].end - start;
    }

    if ((flags & TK_WHOLE_WORDS) && bestBytes > 0
	&& bestBytes < (int)(end - start)) {
        int rollback = -1;
        for (int i = bestBytes - 1; i >= 0; i--) {
            unsigned char c = (unsigned char)source[start + i];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
                { rollback = i + 1; break; }
        }
        if (rollback > 0 && rollback < bestBytes) {
            width = 0;
            int target = start + rollback;
            for (int i = 0; i < clusterCount; i++)
                if (clusters[i].end <= target) width += clusters[i].advance;
            bestBytes = rollback;
        }
    }

    if ((flags & TK_AT_LEAST_ONE) && bestBytes == 0 && clusterCount > 0) {
        bestBytes = clusters[0].end - start;
        width     = clusters[0].advance;
    }

    *lengthPtr = width;
    return bestBytes;
}

/*
 *----------------------------------------------------------------------
 * Tk_DrawChars --
 *
 *   Draw a string at the given coordinates (no rotation).
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Renders text.
 *----------------------------------------------------------------------
 */

void
Tk_DrawChars(
	     TCL_UNUSED(Display *),
	     Drawable drawable,
	     GC gc,
             Tk_Font tkfont,
	     const char *source,
	     Tcl_Size numBytes,
             int x,
	     int y)
{
    TkpDrawAngledCharsInContext(NULL, drawable, gc, tkfont,
                                source, numBytes, 0, numBytes,
                                (double)x, (double)y, 0.0);
}

/*
 *----------------------------------------------------------------------
 * TkDrawAngledChars --
 *
 *   Draw a string with an arbitrary rotation angle.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Renders rotated text.
 *----------------------------------------------------------------------
 */

void
TkDrawAngledChars(
		  TCL_UNUSED(Display *),
		  Drawable drawable,
		  GC gc,
                  Tk_Font tkfont,
		  const char *source,
		  Tcl_Size numBytes,
                  double x,
		  double y,
		  double angle)
{
    TkpDrawAngledCharsInContext(NULL, drawable, gc, tkfont,
                                source, numBytes, 0, numBytes,
                                x, y, angle);
}

/*
 *----------------------------------------------------------------------
 * Tk_DrawCharsInContext --
 *
 *   Draw a substring of a string at integer coordinates (no rotation).
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Renders text.
 *----------------------------------------------------------------------
 */

void
Tk_DrawCharsInContext(
		      TCL_UNUSED(Display *),
		      Drawable drawable,
		      GC gc,
                      Tk_Font tkfont,
		      const char *source,
		      Tcl_Size numBytes,
                      Tcl_Size rangeStart,
		      Tcl_Size rangeLength,
		      int x,
		      int y)
{
    TkpDrawAngledCharsInContext(NULL, drawable, gc, tkfont,
                                source, numBytes,
                                rangeStart, rangeLength,
                                (double)x, (double)y, 0.0);
}

/*
 *----------------------------------------------------------------------
 * DrawSimpleTextAsMeasured --
 *
 *   Draws simple text at the origin, each character at the position where
 *   Tk_MeasureChars() puts it.  Text is measured in the measuring context
 *   at the logical size, but nvgText() lays the glyphs out at the size in
 *   device pixels, rounding the advance of every glyph to whole device
 *   pixels.  On a scaled output this makes a long run of text wider or
 *   narrower than measured, so that the text which follows it (for
 *   example in another font in a text widget) overlaps it or leaves a gap.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Renders text.
 *----------------------------------------------------------------------
 */

static void
DrawSimpleTextAsMeasured(
    NVGcontext *vg,		/* The drawing context. */
    GLFWwindow *glfwWindow,	/* The window drawn to, or NULL. */
    WaylandFont *fontPtr,
    const char *start,
    const char *end)
{
    NVGcontext *mvg = NULL;
    float scale = 0.0f;

    if (glfwWindow) {
	glfwGetWindowContentScale(glfwWindow, &scale, NULL);
    }
    if (scale != 1.0f) {
	mvg = TkWaylandGetNVGContextForMeasure();
    }
    if (!mvg || mvg == vg || EnsureNvgFont(fontPtr, mvg) < 0) {
	nvgText(vg, 0.0f, 0.0f, start, end);
	return;
    }
    nvgSave(mvg);
    nvgFontFaceId(mvg, fontPtr->nvgFontId);
    nvgFontSize(mvg, (float)fontPtr->pixelSize);
    nvgTextAlign(mvg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
    float measured = nvgTextBounds(mvg, 0, 0, start, end, NULL);

    /*
     * EnsureNvgFont() for the measuring context switched the face ids of
     * the font to that context: switch them back.
     */
    EnsureNvgFont(fontPtr, vg);
    nvgFontFaceId(vg, fontPtr->nvgFontId);

    /* Draw it in one call if it has the measured width anyway. */
    if (fabsf(nvgTextBounds(vg, 0, 0, start, end, NULL) - measured) < 0.01f) {
	nvgRestore(mvg);
	nvgText(vg, 0.0f, 0.0f, start, end);
	return;
    }

    int nchars = 0;
    for (const char *p = start; p < end; nchars++) {
	int ch;
	p += Tcl_UtfToUniChar(p, &ch);
    }
    NVGglyphPosition stackPos[256];
    NVGglyphPosition *positions = stackPos;
    if (nchars > 256) {
	positions = (NVGglyphPosition *)
		Tcl_Alloc(nchars * sizeof(NVGglyphPosition));
    }
    int npos = nvgTextGlyphPositions(mvg, 0, 0, start, end, positions,
	    nchars);
    nvgRestore(mvg);

    if (npos <= 0) {
	nvgText(vg, 0.0f, 0.0f, start, end);
    } else {
	for (int i = 0; i < npos; i++) {
	    const char *next = (i + 1 < npos) ? positions[i + 1].str : end;

	    if (*positions[i].str != ' ') {
		nvgText(vg, positions[i].x, 0.0f, positions[i].str, next);
	    }
	}
    }
    if (positions != stackPos) {
	Tcl_Free(positions);
    }
}

/*
 *----------------------------------------------------------------------
 * TkpDrawAngledCharsInContext --
 *
 *   Canonical rendering entry point.
 *
 *   Simple LTR: single nvgText call per visible range (unchanged speed).
 *   Complex/RTL: cluster-by-cluster nvgText calls driven by the
 *   ShapedGlyphBuffer so that HarfBuzz advances and RTL reordering are
 *   reflected in the final pixel positions.
 *
 *   Before rendering, expand the range to grapheme cluster
 *   boundaries so that we never render a partial grapheme. This fixes
 *   the cursor/selection issue where a range that ends between a base
 *   character and its combining mark would render the combining mark
 *   separately.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Renders text, may load fonts into NanoVG.
 *----------------------------------------------------------------------
 */

void
TkpDrawAngledCharsInContext(
    TCL_UNUSED(Display *),
    Drawable   drawable,
    GC         gc,
    Tk_Font    tkfont,
    const char *source,
    Tcl_Size   numBytes,
    Tcl_Size   rangeStart,
    Tcl_Size   rangeLength,
    double     x,
    double     y,
    double     angle)
{
    TkWaylandDrawingContext dc;
    int rc = TkWaylandBeginDraw(drawable, gc, &dc);
    if (rc != TCL_OK) {
        DEBUG_LOG("Bad Drawable %lx in TkpDrawAngledCharsInContext",
	       drawable);
        return;
    }

    WaylandFont *fontPtr = (WaylandFont *)tkfont;

    /* Verify the requested substring range is within the source string bounds. */
    if (rangeStart < 0 || rangeLength <= 0 ||
        rangeStart + rangeLength > numBytes) {
	goto done;
    }

    NVGcontext *vg = dc.vg;

    /*
     * Stippled GC: glyphs are drawn as pattern-filled outlines (the
     * X11 result) instead of from the glyph atlas.  That needs real
     * glyph IDs and pen positions, so stippled text always takes the
     * shaped path below, even when it is simple LTR.  stippleAlpha
     * (the stipple density) is only for glyphs with no usable
     * outline, e.g. color emoji.
     */
    bool stippled = TkWaylandGCStippleOrigin(gc, NULL, NULL) != 0;
    float stippleAlpha = TkWaylandStippleDensity(gc);
    NVGpaint stipplePaint;
    NVGcolor stippleBg;
    int stippleOpaque = 0;
    bool haveStipplePaint = false;

    /* Ensure the primary font face is loaded in NanoVG and get its ID. */
    int primaryId = EnsureNvgFont(fontPtr, vg);
    if (primaryId < 0) {
	goto done;
    }

    nvgFontSize(vg, (float)fontPtr->pixelSize);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
    nvgFillColor(vg, ColorFromGC(gc));

    /* Pointers to the start and end of the substring we're rendering. */
    const char *rangePtr = source + rangeStart;
    const char *rangeEnd = rangePtr + rangeLength;

    /*
     * Check if the substring contains newline characters.
     * If it does, we need to split the rendering at each newline.
     */
    bool hasNewline = false;
    for (const char *p = rangePtr; p < rangeEnd; p++) {
        if (*p == '\n' || *p == '\r') {
            hasNewline = true;
            break;
        }
    }

    /* If there are newlines, render each line separately. */
    if (hasNewline) {

        const char *lineStart = rangePtr;
        const char *p = rangePtr;
        double lineY = y;
        double lineX = x;

        while (p < rangeEnd) {
            if (*p == '\n' || *p == '\r') {
                /* Render the line up to the newline. */
                if (p > lineStart) {
                    TkpDrawAngledCharsInContext(NULL, drawable, gc, tkfont,
                                               source, numBytes,
                                               lineStart - source,
                                               p - lineStart,
                                               lineX, lineY, angle);
                }
                /*
                 * Move to next line: perpendicular to the (possibly
                 * angled) baseline, in the text-down direction
                 * (sin(angle), cos(angle)), not straight down.
                 */
                {
                    double a = angle * NVG_PI / 180.0;
                    double lh = fontPtr->pixelSize * 1.2;
                    lineX += sin(a) * lh;
                    lineY += cos(a) * lh;
                }
                /* Skip the newline character(s). */
                p++;
                if (p < rangeEnd && *p == '\n' && *(p-1) == '\r') {
                    p++;
                }
                lineStart = p;
            } else {
                p++;
            }
        }
        /* Render the last line if it has content. */
        if (p > lineStart) {
            TkpDrawAngledCharsInContext(NULL, drawable, gc, tkfont,
                                       source, numBytes,
                                       lineStart - source,
                                       p - lineStart,
                                       lineX, lineY, angle);
        }
        goto done;
    }

    bool fullIsSimple = IsSimpleOnly(source, (int)numBytes);

    /* Scan the substring for combining diacritical marks (U+0300-U+036F). */
    bool hasCombining = false;
    for (int i = (int)rangeStart; i < (int)(rangeStart + rangeLength); ) {
        FcChar32 uc;
        int clen = FcUtf8ToUcs4((const FcChar8 *)(source + i), &uc,
                                (int)(rangeStart + rangeLength) - i);
        if (clen <= 0) { i++; continue; }
        if (IsCombiningMark(uc)) {
            hasCombining = true;
            break;
        }
        i += clen;
    }

    /* Scan the substring for emoji characters. */
    bool hasEmoji = false;
    for (int i = (int)rangeStart; i < (int)(rangeStart + rangeLength); ) {
        FcChar32 uc;
        int clen = FcUtf8ToUcs4((const FcChar8 *)(source + i), &uc,
                                (int)(rangeStart + rangeLength) - i);
        if (clen <= 0) { i++; continue; }
        if (IsEmoji(uc)) {
            hasEmoji = true;
            break;
        }
        i += clen;
    }

    /* Do NOT expand the range to cluster boundaries.  The complex path
     * below draws glyphs at their absolute shaped positions, so a
     * cluster split by the cursor is drawn correctly by drawing the
     * glyphs of each chunk exactly once: a glyph belongs to the chunk
     * its cluster *starts* in (see the filter below).  Expanding both
     * neighbouring chunks to the cluster boundaries makes both of
     * them draw the whole cluster, at two different x offsets, which
     * is the double-drawn / jumping cluster.  A split cluster is
     * drawn once, by the chunk containing its start, at its shaped
     * position; the chunk after the cursor draws none of it.
     */
    int drawStart = (int)rangeStart;
    int drawEnd = (int)(rangeStart + rangeLength);

    if (!fullIsSimple || hasCombining || hasEmoji || stippled) {
        ShapedGlyphBuffer sbuf;
        if (ShapeStringImpl(&fontPtr->shaper, fontPtr,
                            source, (int)numBytes, &sbuf, stippled)
            && sbuf.glyphCount > 0) {
            /* Expand range to cluster boundaries. */
            ExpandRangeToClusterBoundaries(&sbuf, &drawStart, &drawEnd, (int)numBytes);
        }
    }

    /* If the range was expanded, update the pointers. */
    if (drawStart != (int)rangeStart || drawEnd != (int)(rangeStart + rangeLength)) {
        rangePtr = source + drawStart;
        rangeEnd = source + drawEnd;
    }

    /*
     * Determine whether we need to add the width of preceding text to the
     * X coordinate (x is the origin of the whole source string).
     *
     * Only the fast path below needs this: it hands the range to nvgText(),
     * which starts at pen position 0.  The shaped path draws each glyph at
     * its position within the whole string, so adding the prefix width
     * there counts the prefix twice.  That holds for text with combining
     * marks too: after the insert cursor splits a line, the chunk after it
     * would be shifted right, leaving a gap or overprinting other text.
     *
     * useFastPath must be the only test for both decisions.
     */
    bool useFastPath = !stippled && fullIsSimple && !hasEmoji &&
	IsSimpleOnly(rangePtr, (int)(rangeEnd - rangePtr));
    double drawX = x;
    if (drawStart > 0 && useFastPath) {
        /* Simple path: directly measure the width of the prefix text. */
        float scale = 1.0f;
        if (dc.glfwWindow) {
            glfwGetWindowContentScale(dc.glfwWindow, &scale, NULL);
        }
        if (IsSimpleOnly(source, drawStart) && scale != 1.0f) {
            /*
             * Measure the prefix as Tk_MeasureChars() does, not in the
             * drawing context, where the glyphs are laid out at the size
             * in device pixels (see DrawSimpleTextAsMeasured).
             */
            int advance;

            Tk_MeasureChars(tkfont, source, drawStart, -1, 0, &advance);
            drawX += (double)advance;
            EnsureNvgFont(fontPtr, vg);
        } else if (IsSimpleOnly(source, drawStart)) {
            nvgFontFaceId(vg, primaryId);
            /* Measure a precomposed copy: NanoVG has no mark-attachment
             * support, so measuring raw base+mark sequences directly
             * would overcount the width by the marks' own advances. This
             * is purely a local scratch buffer for pixel measurement --
             * it never replaces `source`, so byte-offset-based indexing
             * elsewhere is unaffected. */
            char *composedPrefix = ComposeUTF8String(source, drawStart);
            if (composedPrefix) {
                float advance = nvgTextBounds(vg, 0, 0, composedPrefix,
                          composedPrefix + strlen(composedPrefix), NULL);
                drawX += (double)advance;
                free(composedPrefix);
            } else {
                float advance = nvgTextBounds(vg, 0, 0, source,
					      source + drawStart, NULL);
                drawX += (double)advance;
            }
        } else {
            /* Complex path: use HarfBuzz shaping to find the exact bounding
	       box of prefix. */
            ShapedGlyphBuffer psbuf;
            if (WaylandShaper_ShapeString(&fontPtr->shaper, fontPtr, source,
                                          (int)numBytes, &psbuf)
                && psbuf.glyphCount > 0) {
                /* Find the horizontal extent of all glyphs before
		 * drawStart. */
                int minX = INT_MAX, maxX = INT_MIN;
                for (int i = 0; i < psbuf.glyphCount; i++) {
                    int bo = psbuf.glyphs[i].byteOffset;
                    if (bo < drawStart) {
                        int gx0 = psbuf.glyphs[i].x;
                        int gx1 = gx0 + psbuf.glyphs[i].advanceX;
                        if (gx0 < minX) minX = gx0;
                        if (gx1 > maxX) maxX = gx1;
                    }
                }
                if (minX <= maxX) drawX += (double)(maxX - minX);
            }
        }
    }

    /* Save the current transformation state and apply rotation/clipping. */
    nvgSave(vg);
    if (wsClipActive) {
        nvgScissor(vg, (float)wsClipBox.x, (float)wsClipBox.y,
                (float)wsClipBox.width, (float)wsClipBox.height);
    }
    nvgTranslate(vg, (float)drawX, (float)y);
    if (angle != 0.0) {
        /* NanoVG uses radians, so convert from degrees (clockwise). */
        nvgRotate(vg, (float)(-angle * NVG_PI / 180.0));
    }

    if (stippled) {
        /*
         * The stipple is anchored at (ts_x_origin, ts_y_origin) in
         * drawable coordinates and does not rotate with the text.
         * Express that point in text space (undo the translate and
         * rotation just applied) and build the pattern there.
         */
        float tsX, tsY;
        TkWaylandGCStippleOrigin(gc, &tsX, &tsY);
        double a = angle * NVG_PI / 180.0;
        double dx = (double)tsX - drawX;
        double dy = (double)tsY - y;
        float originX = (float)(cos(a) * dx - sin(a) * dy);
        float originY = (float)(sin(a) * dx + cos(a) * dy);
        haveStipplePaint = TkWaylandStipplePaintAt(vg, gc,
                originX, originY, &stipplePaint, &stippleBg,
                &stippleOpaque) != 0;
    }

    /*
     * Fast path: simple text, optionally containing combining marks that
     * are ALL composable onto their base character, rendered directly by
     * NanoVG in a single call. NanoVG has no GPOS mark-attachment support
     * of its own, so decomposed base+mark sequences drawn glyph-by-glyph
     * don't overlay correctly -- if this range has combining marks we
     * draw a precomposed copy instead of the raw decomposed bytes.
     * IsSimpleOnly() only returns true here when every mark in the range
     * composes cleanly, so this never silently drops an uncomposable
     * mark; text with an uncomposable mark falls through to the HarfBuzz
     * path below. The precomposed copy is a local scratch buffer used
     * only for this single nvgText() call -- `source`/rangePtr and every
     * byte-offset-based cursor/selection/bidi computation elsewhere in
     * this function still operate on the untouched original text, and a
     * single nvgText() call advances its own pen internally, so no
     * manual per-glyph position bookkeeping is needed.
     */
    if (useFastPath) {
        nvgFontFaceId(vg, primaryId);
        if (hasCombining) {
            char *composedRange = ComposeUTF8String(rangePtr,
				      (int)(rangeEnd - rangePtr));
            if (composedRange) {
                nvgText(vg, 0.0f, 0.0f, composedRange,
                        composedRange + strlen(composedRange));
                free(composedRange);
            } else {
                nvgText(vg, 0.0f, 0.0f, rangePtr, rangeEnd);
            }
        } else {
            DrawSimpleTextAsMeasured(vg, dc.glfwWindow, fontPtr,
				     rangePtr, rangeEnd);
        }
        nvgRestore(vg);
        goto decorations;
    }
    /* Complex path: draw HarfBuzz-shaped glyphs safely.  Previous version did
     * fopen per glyph -> core dump.  Now keep every glyph, group by byte
     * range.  Ligature (1 glyph, N cps): draw whole cluster.  Base+mark (N
     * glyphs, N cps): draw each cp at its pen_x/pen_y (GPOS).
     */
    {
        ShapedGlyphBuffer sbuf;

        if (!ShapeStringImpl(&fontPtr->shaper, fontPtr, source,
                             (int)numBytes, &sbuf, stippled)) {
            if (stippled && fullIsSimple && !hasEmoji) {
                /* Shaping failed: density-scaled atlas text beats none. */
                nvgFontFaceId(vg, primaryId);
                nvgFillColor(vg, ColorFromGC(gc));
                nvgText(vg, 0.0f, 0.0f, rangePtr, rangeEnd);
                nvgRestore(vg);
                goto decorations;
            }
            nvgRestore(vg);
            goto done;
        }

        typedef struct {
	    int start_byte;
	    int end_byte;
	    int face_idx;
	    int pen_x;
	    int pen_y;
	    int advance_x;
	    int glyph_id;
	    char text[32]; } ClusterRenderInfo;

        ClusterRenderInfo clusters[MAX_GLYPHS];
        int cluster_count = 0;
        for (int i = 0;
	     i < sbuf.glyphCount && cluster_count < MAX_GLYPHS;
	     i++) {
            int bo = sbuf.glyphs[i].byteOffset;
            int boe = bo + sbuf.glyphs[i].clusterLen;
            /* Cluster-start assignment: draw a glyph once, in the chunk its
             * cluster starts in.  The overlap test (boe > drawStart) drew a
             * split cluster in both chunks. */
            if (bo < drawStart || bo >= drawEnd) continue;
            if (bo < 0 || boe <= 0) continue;
            int idx = cluster_count++;
            clusters[idx].start_byte = bo;
            clusters[idx].end_byte = boe;
            clusters[idx].face_idx = sbuf.glyphs[i].faceIndex;
            clusters[idx].pen_x = sbuf.glyphs[i].x;
            clusters[idx].pen_y = sbuf.glyphs[i].y;
            clusters[idx].advance_x = sbuf.glyphs[i].advanceX;
            clusters[idx].glyph_id = sbuf.glyphs[i].glyphId;
            int len = boe - bo; if (len > 31) len = 31;
            if (len > 0) memcpy(clusters[idx].text, source + bo, len);
            clusters[idx].text[len] = '\0';
        }

        bool rendered[MAX_GLYPHS] = {0};
        NVGcolor fillCol = ColorFromGC(gc);
        for (int i = 0; i < cluster_count; i++) {
            if (rendered[i]){
		continue;
	    }
            int groupIdx[64]; int groupN = 0;
            for (int k = i; k < cluster_count; k++) {
                if (clusters[k].start_byte == clusters[i].start_byte &&
		    clusters[k].end_byte == clusters[i].end_byte) {
                    groupIdx[groupN++] = k;
                }
            }
            /*
             * Stippled GC: draw every glyph of the cluster from its
             * HarfBuzz glyph ID as a pattern-filled outline.  Color
             * bitmap faces have no outline and fall through to the
             * density-alpha color draw below.
             */
            if (haveStipplePaint) {
                bool usable = true;
                for (int gg = 0; gg < groupN; gg++) {
                    int fi = clusters[groupIdx[gg]].face_idx;
                    if (fi < 0 || fi >= fontPtr->nfaces) fi = 0;
                    if (IsColorBitmapFace(fontPtr, fi)
                            || !OutlineFaceUsable(fontPtr, fi)) {
                        usable = false; break;
                    }
                }
                if (usable) {
                    for (int gg = 0; gg < groupN; gg++) {
                        int gi = groupIdx[gg];
                        int fi = clusters[gi].face_idx;
                        if (fi < 0 || fi >= fontPtr->nfaces) fi = 0;
                        DrawStippledOutlineGlyph(vg, fontPtr, fi,
                                (hb_codepoint_t)clusters[gi].glyph_id,
                                (float)clusters[gi].pen_x,
                                (float)clusters[gi].pen_y,
                                (float)fontPtr->pixelSize,
                                &stipplePaint, stippleBg, stippleOpaque);
                        rendered[gi] = true;
                    }
                    nvgFillColor(vg, fillCol);
                    continue;
                }
            }

            /*
             * Joining scripts (Arabic, Syriac, N'Ko): draw every glyph of the
             * cluster from its HarfBuzz glyph ID as an outline, so joining
             * forms, ligatures and mark positions survive.  Only clusters
             * containing such a codepoint get here; all other text takes
             * the unchanged paths below.
             */
            if (IsArabicJoiningCluster(clusters[i].text,
				       (int)strlen(clusters[i].text))) {
                bool usable = true;
                for (int gg = 0; gg < groupN; gg++) {
                    if (!OutlineFaceUsable(fontPtr,
			 clusters[groupIdx[gg]].face_idx)) {
			usable = false;
			break;
		    }
                }
                if (usable) {
                    nvgFillColor(vg, fillCol);
                    for (int gg = 0; gg < groupN; gg++) {
                        int gi = groupIdx[gg];
                        DrawOutlineGlyph(vg, fontPtr, clusters[gi].face_idx,
                            (hb_codepoint_t)clusters[gi].glyph_id,
                            (float)clusters[gi].pen_x,
			    (float)clusters[gi].pen_y,
                            (float)fontPtr->pixelSize);
                        rendered[gi] = true;
                    }
                    continue;
                }
            }
            int cpCount = 0;
	    const char *p = clusters[i].text;
	    const char *e = p + strlen(p);
            while (p < e) {
		FcChar32 uc;
		int cl = FcUtf8ToUcs4((const FcChar8*)p, &uc, e - p);
		if (cl <= 0) {
		    break;
		}
		cpCount++;
		p += cl;
	    }
            const char *cpStarts[32];
	    int cpLens[32];
	    int cpn = 0;
            p = clusters[i].text; e = p + strlen(p);
            while (p < e && cpn < 32) {
		FcChar32 uc;
		int cl = FcUtf8ToUcs4((const FcChar8*)p, &uc, e - p);
		if (cl <= 0) {
		    break;
		}
		cpStarts[cpn]=p;
		cpLens[cpn]=cl;
		cpn++;
		p+=cl;
	    }
            if (groupN < cpCount) {
                int g = groupIdx[0];
		int faceIdx = clusters[g].face_idx;
		if (faceIdx < 0 || faceIdx >= fontPtr->nfaces) {
		    faceIdx = 0;
		}
                if (IsColorBitmapFace(fontPtr, faceIdx)) {
                    bool drew=false;
                    for (int gg = 0; gg < groupN; gg++) {
			int gi=groupIdx[gg];
			if (DrawColorGlyph(vg, fontPtr, faceIdx,
			    (hb_codepoint_t)clusters[gi].glyph_id,
			    (float)clusters[gi].pen_x,
			    (float)clusters[gi].pen_y,
			    (float)clusters[gi].advance_x,
					   stippleAlpha)) {
			    drew=true;
			}
		    }

                    nvgFillColor(vg, fillCol);
		    if (drew) {
			for (int k = 0;  k<groupN ; k++) {
			    rendered[groupIdx[k]]=true;
			    continue;
			}
		    }
                }
                int faceId = fontPtr->faces[faceIdx].nvgFontId;
		if (faceId < 0) {
		    faceId = primaryId;
		}
		nvgFontFaceId(vg, faceId);
		nvgFontSize(vg, (float)fontPtr->pixelSize);
                nvgText(vg, (float)clusters[g].pen_x,
			(float)clusters[g].pen_y,
			clusters[g].text,
			clusters[g].text + strlen(clusters[g].text));
                for (int k=0;k<groupN;k++) {
		    rendered[groupIdx[k]]=true;
		}
            } else {
                /* Base+mark case: Thai/Lao/Khmer marks must stay attached.
                 * The old per-codepoint nvgText() split the cluster into
                 * spacing glyphs (e.g. Thai ิ + ่ rendered to the side).  Draw
                 * the whole cluster as one unit at the base pen position so
                 * HarfBuzz y_offset and zero-advance marks overlay correctly.
                 * For other scripts keep per-glyph for GPOS.
                 */
                bool isComplexCluster = false;
                bool isShapedCluster = false;
                for (int k=0;k<cpn;k++) {
                    FcChar32 uc;
		    FcUtf8ToUcs4((const FcChar8*)cpStarts[k], &uc, cpLens[k]);
                    if ((uc>=0x0E00 && uc<=0x0EFF) ||
			(uc>=0x1780 && uc<=0x17FF) ||
			(uc>=0x0900 && uc<=0x0DFF)) {
                        isComplexCluster = true;
                    }
                    /* LTR scripts not covered above (e.g. Myanmar):
                     * HarfBuzz may reorder glyphs relative to
                     * codepoints (pre-base vowels, medials), so glyph
                     * k is not codepoint k and the per-codepoint path
                     * below draws the wrong characters at the shaped
                     * pen positions.  Such clusters must be drawn by
                     * glyph ID.  RTL scripts are excluded: Arabic
                     * joining clusters already take the outline path
                     * above, and Hebrew etc. were correct on the
                     * per-codepoint path.  This cannot be restricted
                     * to multi-glyph clusters: HarfBuzz gives Myanmar
                     * medials and pre-base vowels their own cluster
                     * values, so they arrive as single-glyph clusters
                     * whose codepoint still does not match the glyph
                     * at that pen position. */
                    hb_script_t sc = hb_unicode_script(
                        hb_unicode_funcs_get_default(), uc);
                    if (sc != HB_SCRIPT_LATIN && sc != HB_SCRIPT_COMMON
                            && sc != HB_SCRIPT_INHERITED
                            && hb_script_get_horizontal_direction(sc)
                                == HB_DIRECTION_LTR) {
                        isShapedCluster = true;
                    }
                }
                if (isShapedCluster && !isComplexCluster) {
                    bool usable = true;
                    for (int gg = 0; gg < groupN; gg++) {
                        if (!OutlineFaceUsable(fontPtr,
                                clusters[groupIdx[gg]].face_idx)) {
                            usable = false;
                            break;
                        }
                    }
                    if (usable) {
                        nvgFillColor(vg, fillCol);
                        for (int gg = 0; gg < groupN; gg++) {
                            int gi = groupIdx[gg];
                            DrawOutlineGlyph(vg, fontPtr,
                                clusters[gi].face_idx,
                                (hb_codepoint_t)clusters[gi].glyph_id,
                                (float)clusters[gi].pen_x,
                                (float)clusters[gi].pen_y,
                                (float)fontPtr->pixelSize);
                            rendered[gi] = true;
                        }
                        continue;
                    }
                    /* No outline path: whole-cluster text at least keeps
                     * the marks attached, unlike per-codepoint drawing. */
                    isComplexCluster = true;
                }
                if (isComplexCluster) {
                    int g0 = groupIdx[0];
                    int faceIdx = clusters[g0].face_idx;
		    if (faceIdx < 0 ||
			faceIdx >= fontPtr->nfaces) {
			faceIdx = 0;
		    }
                    if (!IsColorBitmapFace(fontPtr, faceIdx)) {
                        int faceId = fontPtr->faces[faceIdx].nvgFontId;
			if (faceId < 0) {
			    faceId = primaryId;
			}
                        nvgFontFaceId(vg, faceId);
			nvgFontSize(vg, (float)fontPtr->pixelSize);
                        /* Draw whole cluster text once at base pen */
                        const char *cstart = source + clusters[i].start_byte;
                        const char *cend = source + clusters[i].end_byte;
                        nvgText(vg, (float)clusters[g0].pen_x,
				(float)clusters[g0].pen_y, cstart, cend);
                    } else {
                        for (int kk=0; kk<groupN; kk++) {
                            int gi=groupIdx[kk];
                            DrawColorGlyph(vg, fontPtr, clusters[gi].face_idx,
				(hb_codepoint_t)clusters[gi].glyph_id,
                                (float)clusters[gi].pen_x,
				(float)clusters[gi].pen_y,
				(float)clusters[gi].advance_x,
				stippleAlpha);
                        }
                        nvgFillColor(vg, fillCol);
                    }
                    for (int kk=0;kk<groupN;kk++) {
			rendered[groupIdx[kk]]=true;
		    }
                } else {
                    for (int k=0; k<groupN && k<cpn; k++) {
                        int gi=groupIdx[k];
			int faceIdx=clusters[gi].face_idx;
			if (faceIdx < 0 ||
			    faceIdx >= fontPtr->nfaces) {
			    faceIdx=0;
			}
                        if (IsColorBitmapFace(fontPtr, faceIdx)) {
			    if (DrawColorGlyph(vg,
				    fontPtr,
				    faceIdx,
				    (hb_codepoint_t)clusters[gi].glyph_id,
				    (float)clusters[gi].pen_x,
				    (float)clusters[gi].pen_y,
				    (float)clusters[gi].advance_x,
				    stippleAlpha)) {
				nvgFillColor(vg, fillCol);
				rendered[gi]=true; continue;
			    }
			}
			int faceId = fontPtr->faces[faceIdx].nvgFontId;
			if (faceId < 0) {
			    faceId = primaryId;
			}
			nvgFontFaceId(vg, faceId);
			nvgFontSize(vg, (float)fontPtr->pixelSize);
			int sl = cpLens[k];
			nvgText(vg,
				(float)clusters[gi].pen_x,
				(float)clusters[gi].pen_y,
				cpStarts[k],
				cpStarts[k] + sl);
			rendered[gi] = true;
		    }
		}
	    }
	}
    }
    /* Restore the transformation state. */
    nvgRestore(vg);

decorations:
    /* Render underline and overstrike decorations if requested by the font. */
    if (fontPtr->font.fa.underline || fontPtr->font.fa.overstrike) {
        float runWidth;

        nvgSave(vg);
        if (wsClipActive) {
            nvgScissor(vg, (float)wsClipBox.x, (float)wsClipBox.y,
                    (float)wsClipBox.width, (float)wsClipBox.height);
        }

        nvgFontFaceId(vg, primaryId);
        nvgFontSize(vg, (float)fontPtr->pixelSize);

        /* Skip newlines when measuring for decorations. */
        const char *decoStart = rangePtr;
        const char *decoEnd = rangeEnd;
        /* Skip any leading/trailing newlines for decoration measurement. */
        while (decoStart < decoEnd &&
	       (*decoStart == '\n' || *decoStart == '\r')) {
	    decoStart++;
	}
        while (decoEnd > decoStart &&
	       (*(decoEnd-1) == '\n' || *(decoEnd-1) == '\r')) {
	    decoEnd--;
	}
        runWidth = nvgTextBounds(vg, 0, 0, decoStart, decoEnd, NULL);
        /*
         * Decorations are stroked paths, and a path does not take
         * the glyph rotation the way nvgText() does, so no nvgRotate()
         * is applied in this frame; the endpoints are computed
         * explicitly instead.  The frame is plain drawable space
         * (Y down, no flip), the same one the glyphs were rotated in
         * with nvgRotate(-angle).  Tk angles are counterclockwise
         * degrees, so on screen the baseline direction is
         * (cos a, -sin a) and text-down is (sin a, cos a), with a in
         * radians.  This matches the line-advance used for multi-line
         * text above.  At a == 0 this reduces to horizontal strokes.
         * The run starts at (drawX, y), the same origin the glyphs
         * were drawn from, so the decoration stays registered with
         * them even for a partial range.
         */
        double a = angle * NVG_PI / 180.0;
        double dirX = cos(a),  dirY = -sin(a);
        double nrmX = sin(a),  nrmY = cos(a);
        double baseX = drawX;
        double baseY = y;

        /*
         * Stippled decorations take the pattern directly.  This
         * frame is unrotated drawable space, so the pattern origin
         * is the GC's ts origin as-is.
         */
        NVGpaint decoPaint;
        NVGcolor decoBg;
        int decoOpaque = 0;
        bool haveDecoPaint = false;
        if (stippled) {
            float tsX, tsY;
            TkWaylandGCStippleOrigin(gc, &tsX, &tsY);
            haveDecoPaint = TkWaylandStipplePaintAt(vg, gc, tsX, tsY,
                    &decoPaint, &decoBg, &decoOpaque) != 0;
        }
        nvgStrokeColor(vg, ColorFromGC(gc));
        nvgStrokeWidth(vg, (float)fontPtr->barHeight);

        if (fontPtr->font.fa.underline) {
            double uy = (double)fontPtr->underlinePos;
            nvgBeginPath(vg);
            nvgMoveTo(vg, (float)(baseX + nrmX * uy),
                    (float)(baseY + nrmY * uy));
            nvgLineTo(vg, (float)(baseX + nrmX * uy + dirX * runWidth),
                    (float)(baseY + nrmY * uy + dirY * runWidth));
            if (haveDecoPaint) {
                if (decoOpaque) {
                    nvgStrokeColor(vg, decoBg);
                    nvgStroke(vg);
                }
                nvgStrokePaint(vg, decoPaint);
            }
            nvgStroke(vg);
        }

        if (fontPtr->font.fa.overstrike) {
            double oy = -(double)fontPtr->font.fm.ascent / 2;
            nvgBeginPath(vg);
            nvgMoveTo(vg, (float)(baseX + nrmX * oy),
                    (float)(baseY + nrmY * oy));
            nvgLineTo(vg, (float)(baseX + nrmX * oy + dirX * runWidth),
                    (float)(baseY + nrmY * oy + dirY * runWidth));
            if (haveDecoPaint) {
                if (decoOpaque) {
                    nvgStrokeColor(vg, decoBg);
                    nvgStroke(vg);
                }
                nvgStrokePaint(vg, decoPaint);
            }
            nvgStroke(vg);
        }
        nvgRestore(vg);
    }
done:
    /* Release the Wayland drawing context. */
    TkWaylandEndDraw(&dc);
}   

/*
 *----------------------------------------------------------------------
 * TkPostscriptFontName --
 *
 *   Return a PostScript‑compatible font name for this logical font.
 *
 * Results:
 *   0 (success), and appends the name to dsPtr.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

int
TkPostscriptFontName(
		     Tk_Font tkfont,
		     Tcl_DString *dsPtr)
{
    WaylandFont *fontPtr = (WaylandFont *)tkfont;
    const char  *family  = fontPtr->font.fa.family
	? fontPtr->font.fa.family : "Helvetica";
    Tcl_DStringAppend(dsPtr, family, -1);
    if (fontPtr->font.fa.weight == TK_FW_BOLD)
        Tcl_DStringAppend(dsPtr, "-Bold", -1);
    if (fontPtr->font.fa.slant == TK_FS_ITALIC)
        Tcl_DStringAppend(dsPtr, "-Italic", -1);
    return 0;
}


/*
 *----------------------------------------------------------------------
 * TkpDrawCharsInContext --
 *
 *   Delegating wrapper for Tk_DrawCharsInContext.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Renders text.
 *----------------------------------------------------------------------
 */

void
TkpDrawCharsInContext(
		      Display *display,
		      Drawable drawable,
		      GC gc,
                      Tk_Font tkfont,
		      const char *source,
		      Tcl_Size numBytes,
                      int rangeStart,
		      Tcl_Size rangeLength,
		      int x,
		      int y)
{
    Tk_DrawCharsInContext(display, drawable, gc, tkfont, source, numBytes,
                          rangeStart, rangeLength, x, y);
}

/*
 *----------------------------------------------------------------------
 * TkpMeasureCharsInContext --
 *
 *   Delegating wrapper for Tk_MeasureCharsInContext.
 *
 * Results:
 *   Number of bytes consumed.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

int
TkpMeasureCharsInContext(
			 Tk_Font tkfont,
			 const char *source,
			 Tcl_Size numBytes,
			 int rangeStart,
			 Tcl_Size rangeLength,
			 int maxLength,
			 int flags,
			 int *lengthPtr)
{
    if (rangeStart < 0) rangeStart = 0;
    if (rangeStart + rangeLength > numBytes)
        rangeLength = numBytes - rangeStart;
    return Tk_MeasureCharsInContext(tkfont, source, numBytes,
				    rangeStart, rangeLength,
				    maxLength, flags, lengthPtr);
}

/*
 *----------------------------------------------------------------------
 * TkUnixSetXftClipRegion --
 *
 *   Called by ttk's TextDraw() (ttkLabel.c) and other Xft-path callers
 *   to constrain subsequent text drawing to a clip region. On X11 this
 *   feeds Xft directly; here it captures the region's bounding box so
 *   TkpDrawAngledCharsInContext() can apply it as an nvgScissor() around
 *   the NanoVG glyph and decoration draws. ttk only ever unions a single
 *   rectangle into the region it passes in, so a bounding box loses
 *   nothing versus true multi-rect clipping.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Sets or clears the module-level wsClipActive/wsClipBox state.
 *----------------------------------------------------------------------
 */

void
TkUnixSetXftClipRegion(
    Region clipRegion)
{
    if (clipRegion == NULL) {
        wsClipActive = false;
        return;
    }
    XClipBox(clipRegion, &wsClipBox);
    wsClipActive = true;
}

/*
 *----------------------------------------------------------------------
 * TkWaylandLoadNamedFontIntoContext --
 *
 *   Loads a Tk named font (or creates one on demand) into a specific
 *   NVG context. This is the unified entry point for all drawing code.
 *
 * Results:
 *   NanoVG font ID (>=0) on success.
 *
 * Side effects:
 *   None.
 *----------------------------------------------------------------------
 */

MODULE_SCOPE int
TkWaylandLoadNamedFontIntoContext(
    NVGcontext *vg,
    const char *tkFontName)   /* e.g. "TkMenuFont", "TkDefaultFont", "sans" */
{
    if (!vg || !tkFontName) return -1;

    TkFontAttributes fa;
    TkInitFontAttributes(&fa);
    fa.family = Tk_GetUid(tkFontName);
    fa.size   = -12.0;   /* reasonable default */

    TkFont *tkfont = TkpGetFontFromAttributes(NULL, NULL, &fa);
    if (!tkfont) return -1;

    WaylandFont *fontPtr = (WaylandFont *)tkfont;
    int id = EnsureNvgFont(fontPtr, vg);

    /* Don't delete the font — it's cached by Tk. */
    return id;
}


/*
 *----------------------------------------------------------------------
 * TkWaylandDrawMenuText --
 *
 *   Draw a menu label string with full color-emoji support via
 *   HarfBuzz shaping.  Used by tkWaylandMenu.c: the default nvgText()
 *   path bypassed the color-emoji pipeline (DrawColorGlyph) and fell
 *   back to the monochrome emoji face, so labels like "📋 Copy"
 *   appeared monochrome.  This wrapper reuses the same shaping +
 *   color-glyph cache as TkpDrawCharsInContext(), but draws at an
 *   explicit NVG position with an explicit NVGcolor.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Renders text into the given NVGcontext; may populate the color
 *   glyph cache and upload textures.
 *----------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandDrawMenuText(
    NVGcontext *vg,
    Tk_Font tkfont,
    float x,
    float y,
    const char *text,
    int len,
    NVGcolor color)
{
    if (!vg || !tkfont || !text || len <= 0) return;
    WaylandFont *fontPtr = (WaylandFont *)tkfont;

    if (EnsureNvgFont(fontPtr, vg) < 0) return;

    bool hasEmoji = ContainsEmoji(text, len);
    bool plain = !hasEmoji && IsSimpleOnly(text, len);

    nvgSave(vg);
    nvgFillColor(vg, color);

    ShapedGlyphBuffer sbuf;

    /*
     * Plain text goes straight to NanoVG.  So does anything the shaper
     * cannot place: the shaper's simple-text fast path leaves every x and
     * advanceX at 0 (and totalAdvance 0), which would stack all glyphs at
     * the same pen position.  Real HarfBuzz output always has a positive
     * totalAdvance.
     */
    if (plain
            || !WaylandShaper_ShapeString(&fontPtr->shaper, fontPtr, text, len,
                                          &sbuf)
            || sbuf.glyphCount <= 0 || sbuf.totalAdvance <= 0) {
        int fid = fontPtr->nvgFontId >= 0 ? fontPtr->nvgFontId
                : EnsureNvgFont(fontPtr, vg);
        if (fid >= 0) nvgFontFaceId(vg, fid);
        nvgFontSize(vg, (float)fontPtr->pixelSize);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
        nvgText(vg, x, y, text, text + len);
        nvgRestore(vg);
        return;
    }
    for (int i = 0; i < sbuf.glyphCount; i++) {
        int faceIdx = sbuf.glyphs[i].faceIndex;
        if (faceIdx < 0 || faceIdx >= fontPtr->nfaces) faceIdx = 0;
        float gx = x + (float)sbuf.glyphs[i].x;
        float gy = y + (float)sbuf.glyphs[i].y;

        if (IsColorBitmapFace(fontPtr, faceIdx)) {
            DrawColorGlyph(vg, fontPtr, faceIdx,
                           sbuf.glyphs[i].glyphId,
                           gx, gy,
                           (float)sbuf.glyphs[i].advanceX, 1.0f);
            nvgFillColor(vg, color);
        } else {
            WaylandFtFace *face = &fontPtr->faces[faceIdx];
            int nvgId = face->nvgFontId;
            if (nvgId < 0) {
                nvgId = EnsureNvgFaceFont(fontPtr, faceIdx, vg);
            }
            if (nvgId < 0) continue;
            nvgFontFaceId(vg, nvgId);
            nvgFontSize(vg, (float)fontPtr->pixelSize);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
            int bo = sbuf.glyphs[i].byteOffset;
            int clen = sbuf.glyphs[i].clusterLen;
            if (bo < 0 || bo + clen > len) continue;
            /*
             * Joining scripts: every glyph of the cluster (base and marks)
             * is drawn from its glyph ID as an outline, one per loop turn.
             */
            if (IsArabicJoiningCluster(text + bo, clen)
                    && OutlineFaceUsable(fontPtr, faceIdx)) {
                DrawOutlineGlyph(vg, fontPtr, faceIdx,
                                 sbuf.glyphs[i].glyphId, gx, gy,
                                 (float)fontPtr->pixelSize);
                continue;
            }
            if (i > 0 && sbuf.glyphs[i].byteOffset == sbuf.glyphs[i-1].byteOffset) {
                continue;
            }
            nvgText(vg, gx, gy, text + bo, text + bo + clen);
        }
    }
    nvgRestore(vg);
}

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 79
 * coding: utf-8
 * End:
 */
