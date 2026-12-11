/*
 * tkTextGrapheme.c --
 *
 *      Implements line breaks (UAX #14) and word/sentence breaks (UAX #29) for
 *      Unicode extended grapheme clusters utilizing the mojibake Unicode
 *      library (version 0.8.0). Break boundaries come from the iterator's
 *      state.position field, which mojibake sets to the byte offset of the
 *      boundary the last returned break type refers to; no boundary is
 *      reconstructed from the current codepoint here.  Also, for scripts
 *      without spaces (Thai, Lao, Khmer), implements a forward
 *      maximum-matching word segmenter using ICU-derived dictionaries.
 *
 * Copyright (c) 2026 Kevin Walzer.
 * Copyright (c) 2026 Marc Culler.
 *
 * See the file "license.terms" for information on usage and redistribution.
 */

#include "tkInt.h"
#include "tkText.h"
#include <mojibake.h>
#include <string.h>
#include <stdlib.h>

#define TK_BREAK_GRAPHEME 1
#define TK_BREAK_WORD     2
#define TK_BREAK_LINE     4
#define TK_BREAK_SENTENCE 8

/*
 * These static functions are used in tkTextGrapheme.inc to back up to the
 * start of a codepoint from which it is safe to iterate forward, starting with
 * a mojibake state in which all fields except the index are zero.  This
 * requires that the codepoint be the base character of a grapheme cluster,
 * that it not be preceded by any combining marks, and that it is not joined to
 * any preceding codepoing.  Any safe character will be classified as
 * MJB_GC_OTHER, but some characters classified as MJB_GC_OTHER are not safe.
 */

static int
isSafeGraphemeBase(
    mjb_codepoint cp)
{
    int32_t bt = 0;
    int sc;

    /* Printable ascii chars are always safe. */
    if (cp >= 0x20 && cp <= 0x7E) {
	return 1;
    }
    /* Anything which is not classified as MJB_GC_OTHER is considered
       unsafe. */
    sc = mjb_codepoint_property_int(cp, MJB_PR_GRAPHEME_CLUSTER_BREAK, &bt);
    if (sc != MJB_STATUS_OK || bt != MJB_GC_OTHER) {
	return 0;
    }
    /*
     * Pictograph codepoints in an emoji might be joined to an earlier
     * codepoint, even though they are classified as MJB_GC_OTHER.
     */
    if (mjb_codepoint_is_extended_pictographic(cp)) {
	return 0;
    }
    /*
     * Some Indic conjuncts are classified as MJB_GC_OTHER, but are not safe
     * because they occur in the middle of a combining character sequence.
     */
    sc = mjb_codepoint_property_int(cp, MJB_PR_INDIC_CONJUNCT_BREAK, &bt);
    if (sc != MJB_STATUS_OK || bt != MJB_INCB_NONE) {
	return 0;
    }
    return 1;
}

static size_t
safeStartOffset(
    const mjb_text *text,
    size_t byteOffset,
    int tkBreakType)
{
    const unsigned char *u = (const unsigned char *)text->buffer;
    if (byteOffset <= 1) {
	return 0;
    }
    size_t pos = byteOffset;
    /* Move back until pos is the offset of a UTF-8 leading byte. */
    if (pos < text->byte_length) {
	while (pos > 0 && (u[pos] & 0xC0) == 0x80) {
	    pos--;
	}
    }
    /* For grapheme breaks, look for a safe codepoint followed by another safe
     * codepoint. This ensures that the second codepoint is not joined to or
     * combined with any preceding codepoint.
     */
    if (tkBreakType == TK_BREAK_GRAPHEME) {
	int secondIsSafe = 0;
	while (pos > 0) {
	    size_t second = pos;
	    mjb_codepoint cp;
	    int sc = mjb_decode_previous(text, MJB_MALFORMED_REPLACE,
					 &pos, &cp, NULL);
	    if (sc != MJB_STATUS_OK) {
		/* Oh no! We should try scanning from the beginning. */
		return 0;
	    }
	    if (isSafeGraphemeBase(cp)) {
		if (secondIsSafe) {
		    return second;
		} else {
		    secondIsSafe = 1;
		}
	    } else {
		secondIsSafe = 0;
	    }
	}
	return 0;
    }
    /* For other break types start after a newline, if possible. */
    while (pos > 0) {
	pos--;
	if (u[pos] == '\n') {
	    return (pos + 1 < byteOffset) ? (pos + 1) : pos;
	}
    }
    return 0;
}

/*
 * Define standard utility functions which use mojibake to iterate through
 * breaks of the various break types in either directtion.  The definitions use
 * macro-based templates in tkTextGrapheme.inc.  See the comments in that file
 * for information about the functions.  One suite of functions is defined each
 * time the file is included with different macro definitions.
 */

#define TK_BREAK_TYPE TK_BREAK_GRAPHEME
#define BREAK_FUNCTION mojibake_grapheme_breaks
#define BREAK_NEXT_FUNCTION mojibake_grapheme_next
#define BREAK_PREV_FUNCTION mojibake_grapheme_prev
#include "tkTextGrapheme.inc"
#define TK_BREAK_TYPE TK_BREAK_WORD
#define BREAK_FUNCTION mojibake_word_breaks_base
#define BREAK_NEXT_FUNCTION mojibake_word_next
#define BREAK_PREV_FUNCTION mojibake_word_prev
#include "tkTextGrapheme.inc"
#define TK_BREAK_TYPE TK_BREAK_LINE
#define BREAK_FUNCTION mojibake_line_breaks_base
#define BREAK_NEXT_FUNCTION mojibake_line_next
#define BREAK_PREV_FUNCTION mojibake_line_prev
#include "tkTextGrapheme.inc"
#define TK_BREAK_TYPE TK_BREAK_SENTENCE
#define BREAK_FUNCTION mojibake_sentence_breaks
#define BREAK_NEXT_FUNCTION mojibake_sentence_next
#define BREAK_PREV_FUNCTION mojibake_sentence_prev
#include "tkTextGrapheme.inc"

/*
 * ---------------------------------------------------------------
 * decodeTUTF8At --
 *
 *   Decodes the codepoint starting at byte offset pos in a TUTF8 encoded char
 *   buffer and optionally records the byte length of the encoding.
 *   ----------------------------------------------------------------
 */

static inline mjb_codepoint
decodeTUTF8At(
    const char *buf,
    size_t byteLen,
    size_t pos,
    int *clen)  /* If non-null *clen is set to the length of the encoding. */ 
{
    if (pos >= byteLen) {
	return 0;
    }
    const unsigned char *u = (unsigned char*) buf;
    const unsigned char b = u[pos];
    if (b < 0x80) {
	if (clen) {
	    *clen = 1;
	}
	return b;
    }
    if (b == 0xC0 && pos + 1 < byteLen && u[pos + 1] == 0x80) {
	if (clen) {
	    *clen = 2;
	}
	return 0;
    }
    if ((b >> 5) == 0x6 && pos + 1 < byteLen) {
	if (clen) {
	    *clen = 3;
	}
	return ((b & 0x1F) << 6) | (u[pos + 1] & 0x3F);
    }
    if ((b >> 4) == 0xE && pos + 2 < byteLen) {
	if (clen) {
	    *clen = 4;
	}
	return ((b & 0x0F) << 12) | ((u[pos + 1] & 0x3F) << 6)
	    | (u[pos + 2] & 0x3F);
    }
    if ((b >> 3) == 0x1E && pos + 3 < byteLen) {
	if (clen) {
	    *clen = 4;
	}
	return ((b & 0x07) << 18) | ((u[pos + 1] & 0x3F) << 12)
	    | ((u[pos + 2] & 0x3F) << 6) | (u[pos + 3] & 0x3F);
    }
    if (clen) {
	*clen = 1;
    }
    return b;
}

/*
 * ---------------------------------------------------------------
 * cannotStartLine --
 *
 *   Decode the codepoint starting at byteOffset in a TUTF-8 encoded char
 *   buffer, and test whether a line may start with it. Repetition signs (Thai
 *   U+0E46, Lao U+0EC6, Khmer U+17D4, Thai U+0E2F) repeat the preceding word
 *   and can never start a line; neither can a ZWJ or a combining / spacing
 *   mark that belongs to the previous cluster. These are their own grapheme
 *   clusters, so the grapheme-subset filter does NOT clear a break before them
 *   -- this check is what stops WordBreakIndex from choosing a break there
 *   (textGrapheme-5.2, 5.3).
 * ---------------------------------------------------------------
 */

static int
cannotStartLine(
    const char *buf,
    size_t byteLen,
    size_t byteOffset)
{
    mjb_codepoint cp = decodeTUTF8At(buf, byteLen, byteOffset, NULL);
    if (cp == 0x200D) return 1; /* ZWJ */
    if (cp == 0x0E46) return 1; /* THAI MAIYAMOK (repetition) */
    if (cp == 0x0E2F) return 1; /* THAI PAIYANNOI */
    if (cp == 0x0EC6) return 1; /* LAO KO LA (repetition) */
    if (cp == 0x17D4) return 1; /* KHMER SIGN KHAN (repetition) */
    if (cp == 0x17D5) return 1; /* KHMER SIGN BARI */
    /* Combining / spacing marks of Thai, Lao, Khmer, Myanmar. */
    if (cp >= 0x0E31 && cp <= 0x0E3A) return 1;
    if (cp >= 0x0E47 && cp <= 0x0E4E) return 1;
    if (cp >= 0x0EB1 && cp <= 0x0EB9) return 1;
    if (cp >= 0x0EBB && cp <= 0x0EBC) return 1;
    if (cp >= 0x0EC8 && cp <= 0x0ECD) return 1;
    if (cp >= 0x17C6 && cp <= 0x17D3) return 1;
    if (cp == 0x17DD) return 1;
    if (cp >= 0x102D && cp <= 0x1030) return 1;
    if (cp >= 0x1032 && cp <= 0x1037) return 1;
    if (cp >= 0x1039 && cp <= 0x103A) return 1;
    if (cp >= 0x103D && cp <= 0x103E) return 1;
    return 0;
}

/*
 * ---------------------------------------------------------------
 * mojibake_cannot_start_line_at --
 *
 *   Test whether the character starting at byte offset pos in buf may start a
 *   line. Used by tkTextDisp.c's WordBreakIndex, which has a
 *   break-after-whitespace path that bypasses the break arrays: a break after
 *   a space is only a valid wrap point if the next character may start a
 *   line. Without this check a space before Lao U+0EC6 or Khmer U+17D4 is
 *   taken as a wrap point and the next line starts with the repetition sign.
 *
 * Results:
 *   Returns 1 if the character at pos may not start a line, 0 otherwise
 *   (including the case pos >= byteLen, where there is no next character to
 *   orphan).
 *
 * Side effects:
 *   None.
 * ---------------------------------------------------------------
 */

int
mojibake_cannot_start_line_at(
    const char *buf,
    size_t byteLen,
    size_t pos)
{
    if (buf == NULL || pos >= byteLen) {
	return 0;
    }
    return cannotStartLine(buf, byteLen, pos);
}

/*
 * ---------------------------------------------------------------
 * mojibake_snap_wrap_break --
 *
 *   Snap a proposed hard (character-wrap) break so the next line
 *   never starts inside a grapheme cluster or with a character
 *   that may not start a line. The break arrays already clear
 *   those positions, but the text widget's wrap code has a
 *   second path: when no allowed break fits inside the line
 *   width, it hard-breaks at the width boundary without
 *   consulting the array. Call this from that path: pass the
 *   proposed byte offset and use *adjusted instead. The break
 *   moves forward to the next grapheme boundary whose first
 *   codepoint may start a line, pulling the whole cluster onto
 *   the current line instead of orphaning it. It never moves
 *   backward, so it never re-opens a line that is already laid
 *   out.
 *
 * Results:
 *   Returns 1 on success, with *adjusted set to the snapped
 *   byte offset (byteLen if no such boundary exists).
 *
 * Side effects:
 *   None.
 * ---------------------------------------------------------------
 */

int
mojibake_snap_wrap_break(
    const char *buf,
    size_t byteLen,
    size_t proposed,
    size_t *adjusted)
{
    TextBreak *breaks;
    size_t pos;

    if (!adjusted) return 0;
    if (!buf || proposed >= byteLen) {
	*adjusted = byteLen;
	return 1;
    }
    if (proposed == 0) {
	*adjusted = 0;
	return 1;
    }

    breaks = Tcl_Alloc(byteLen + 1);
    memset(breaks, 0, byteLen + 1);
    mojibake_grapheme_breaks(buf, byteLen, breaks);

    pos = proposed;
    while (pos < byteLen
	   && (!breaks[pos].grapheme || cannotStartLine(buf, byteLen, pos))) {
	pos++;
    }
    *adjusted = pos;
    Tcl_Free(breaks);
    return 1;
}

/* Returns the next word break byte offset > offset for a dictionary script,
 * using a precomputed grapheme break array of size text->byte_length + 1. */
static size_t
next_dict_word_break(
    const mjb_text *text,
    size_t offset,
    mjb_script target_script,
    size_t max_word_bytes,
    TextBreak *breaks)
{
    if (!text || offset >= text->byte_length) {
        return text ? text->byte_length : 0;
    }

    /*
     * Back up to the start of the grapheme cluster containing the offset.
     */
    size_t cur_cluster = offset;
    while (cur_cluster > 0 && !breaks[cur_cluster].grapheme) {
        cur_cluster--;
    }

    /*
     * Back up by grapheme clusters, up to the maximum word length, but
     * stopping if the script changes.
     */
    size_t limit = (offset > max_word_bytes) ? (offset - max_word_bytes) : 0;
    size_t fmm_start = cur_cluster;
    size_t pos = cur_cluster;
    int status;

    while (pos > limit) {
        --pos;
        while (pos > 0 && !breaks[pos].grapheme) {
            pos--;
        }
        if (pos < limit) {
            break;
        }

        size_t probe = pos;
        mjb_codepoint cp = 0;
	status = mjb_decode_next(text, MJB_MALFORMED_REPLACE, &probe, &cp, NULL);
        if (status != MJB_STATUS_OK ||
            mjb_codepoint_script(cp) != target_script) {
            break;
        }
        fmm_start = pos;
    }

    /*
     * Advance by grapheme clusters, recording all grapheme boundaries.
     */
    size_t boundaries[256];
    size_t boundary_count = 0;
    boundaries[boundary_count++] = fmm_start;

    pos = fmm_start + 1;
    while (pos <= text->byte_length &&
	boundary_count < sizeof(boundaries) / sizeof(boundaries[0])) {
        if (!breaks[pos].grapheme) {
            pos++;
            continue;
        }
        if (pos == text->byte_length) {
            boundaries[boundary_count++] = pos;
            break;
        }
        size_t cursor = pos;
        mjb_codepoint cp = 0;
        mjb_script sc = MJB_SC_ZYYY;
	status = mjb_decode_next(text, MJB_MALFORMED_REPLACE, &cursor, &cp, NULL); 
        if (status == MJB_STATUS_OK) {
            sc = mjb_codepoint_script(cp);
        }
        if (sc != target_script) {
            /* Set the final target_script cluster to pos */
            boundaries[boundary_count++] = pos;
            if (pos <= offset) {
                /* The offset was on a non-target cluster; break at its boundary. */
                return pos;
            }
            break;
        }
        boundaries[boundary_count++] = pos;
        if (pos > offset && (pos - offset) >= max_word_bytes) {
            break;
        }
        ++pos;
    }

    /* Advance with Forward Maximum Matching until we pass the offset */
    size_t i = 0;
    while (i + 1 < boundary_count && boundaries[i] <= offset) {
        size_t start = boundaries[i];
        size_t max_end = start + max_word_bytes;

        size_t j = i + 1;
        while (j + 1 < boundary_count && boundaries[j + 1] <= max_end) {
            ++j;
        }

        bool matched = false;
        while (j > i) {
            if (TkWordDictContains((int)target_script, text->buffer + start,
		    boundaries[j] - start)) {
                i = j;
                matched = true;
                break;
            }
            --j;
        }
        if (!matched) {
            ++i;
        }
    }
    return boundaries[i];
}

size_t
next_word_break(
    const char *buf,
    size_t byteLen,
    size_t byteOffset,
    TextBreak *breaks)
{
    if (!buf || byteOffset >= byteLen) {
        return buf ? byteLen : 0;
    }
    const unsigned char *u = (const unsigned char *) buf;
    mjb_codepoint cp = 0;
    mjb_script script = MJB_SC_ZYYY;
    int status;
    /*
     * Make sure we are at the start of a codepoint.
     */
    for (size_t bytes = 0;
	 (byteOffset > 0 && (u[byteOffset] & 0xC0) == 0x80 && bytes < 3);
	 ++bytes) {
	byteOffset--;
    }
    size_t cp_start = byteOffset;
    mjb_text text = mjb_text_utf8(buf, byteLen);
    size_t cursor = byteOffset;
    /*
     * Get the script at the cursor and advance the cursor one codepoint.
     */
    status = mjb_decode_next(&text, MJB_MALFORMED_REPLACE, &cursor, &cp, NULL);
    if (status == MJB_STATUS_OK) {
        script = mjb_codepoint_script(cp);
    }
    /*
     * If the codepoint at the cursor is an inherited mark, we have to
     * back up to the base codepoint of the cluster to find the script.
     */
    if (script == MJB_SC_ZINH && byteOffset > 0) {
	while (cursor > 0) {
	    status = mjb_decode_next(&text, MJB_MALFORMED_REPLACE, &cursor,
		&cp, NULL);
	    if (status == MJB_STATUS_OK) {
		script = mjb_codepoint_script(cp);
		if (script != MJB_SC_ZINH) {
		    break;
		}
	    }
	}
    }
    if (TkWordDictExists(script)) {
	size_t max_bytes = TkWordDictMaxBytes(script);
	if (breaks != NULL) {
	    return next_dict_word_break(&text, byteOffset, script, max_bytes,
		breaks);
	}
	size_t limit = (cp_start > max_bytes) ? (cp_start - max_bytes) : 0;
	size_t raw_start = cp_start;
	while (raw_start > limit) {
	    size_t prev = raw_start;
	    status = mjb_decode_previous(&text, MJB_MALFORMED_REPLACE, &prev,
		&cp, NULL);
	    if (status != MJB_STATUS_OK || prev < limit) {
		break;
	    }
	    mjb_script sc = mjb_codepoint_script(cp);
	    if (sc != script && sc != MJB_SC_ZINH) {
		break;
	    }
	    raw_start = prev;
	}
	size_t window_end = byteOffset + max_bytes * 2;
	if (window_end > byteLen) {
	    window_end = byteLen;
	}
	size_t window_len = window_end - raw_start;	
	TextBreak *local_breaks;
	TextBreak stack_breaks[512];
	if (window_len < 512) {
	    local_breaks = stack_breaks;
	} else {
	    local_breaks = Tcl_Alloc(window_len + 1);
	}
	memset(local_breaks, 0, window_len + 1);
	mojibake_grapheme_breaks(buf + raw_start, window_len, local_breaks);

	mjb_text sub = mjb_text_utf8(buf + raw_start, window_len);
	size_t result = raw_start + next_dict_word_break(
	    &sub, byteOffset - raw_start, script, max_bytes, local_breaks);
	if (local_breaks != stack_breaks) {
	    Tcl_Free(local_breaks);
	}
	if (result == byteOffset) {
	    fprintf(stderr, "Did not advance from %ld in %s\n", byteOffset, buf);
	}
	return result;
    }
    size_t result;
    mojibake_word_next(text.buffer, text.byte_length, byteOffset, &result);
    return result;
}

/* Returns the largest word break byte offset < offset for a dictionary script,
 * using a precomputed grapheme break array of size text->byte_length + 1. */
static size_t
prev_dict_word_break(
    const mjb_text *text,
    size_t offset,
    mjb_script target_script,
    size_t max_word_bytes,
    TextBreak *breaks)
{
    if (!text || offset == 0) {
        return 0;
    }
    if (offset > text->byte_length) {
        offset = text->byte_length;
    }

    /*
     * Back up to the start of the grapheme cluster immediately preceding offset.
     */
    size_t cur_cluster = offset - 1;
    while (cur_cluster > 0 && !breaks[cur_cluster].grapheme) {
        cur_cluster--;
    }

    /*
     * Back up by grapheme clusters, up to the maximum word length, but
     * stopping if the script changes.
     */
    size_t limit = (cur_cluster > max_word_bytes) ? (cur_cluster - max_word_bytes) : 0;
    size_t fmm_start = cur_cluster;
    size_t pos = cur_cluster;
    int status;

    while (pos > limit) {
        --pos;
        while (pos > 0 && !breaks[pos].grapheme) {
            pos--;
        }
        if (pos < limit) {
            break;
        }

        size_t probe = pos;
        mjb_codepoint cp = 0;
        status = mjb_decode_next(text, MJB_MALFORMED_REPLACE, &probe, &cp, NULL);
        if (status != MJB_STATUS_OK ||
            mjb_codepoint_script(cp) != target_script) {
            break;
        }
        fmm_start = pos;
    }

    /*
     * Advance by grapheme clusters (past offset up to offset + max_word_bytes),
     * recording all grapheme boundaries so words spanning offset are complete.
     */
    size_t boundaries[256];
    size_t boundary_count = 0;
    boundaries[boundary_count++] = fmm_start;

    pos = fmm_start + 1;
    while (pos <= text->byte_length &&
        boundary_count < sizeof(boundaries) / sizeof(boundaries[0])) {
        if (!breaks[pos].grapheme) {
            pos++;
            continue;
        }
        if (pos == text->byte_length) {
            boundaries[boundary_count++] = pos;
            break;
        }
        size_t cursor = pos;
        mjb_codepoint cp = 0;
        mjb_script sc = MJB_SC_ZYYY;
        status = mjb_decode_next(text, MJB_MALFORMED_REPLACE, &cursor, &cp, NULL);
        if (status == MJB_STATUS_OK) {
            sc = mjb_codepoint_script(cp);
        }
        if (sc != target_script) {
            /* Set the final target_script cluster to pos */
            boundaries[boundary_count++] = pos;
            break;
        }
        boundaries[boundary_count++] = pos;
        if (pos >= offset && (pos - offset) >= max_word_bytes) {
            break;
        }
        ++pos;
    }

    /*
     * Advance with Forward Maximum Matching, keeping the last word boundary
     * strictly less than offset.
     */
    size_t last_break = fmm_start;
    size_t i = 0;
    while (i + 1 < boundary_count && boundaries[i] < offset) {
        last_break = boundaries[i];

        size_t start = boundaries[i];
        size_t max_end = start + max_word_bytes;

        size_t j = i + 1;
        while (j + 1 < boundary_count && boundaries[j + 1] <= max_end) {
            ++j;
        }

        bool matched = false;
        while (j > i) {
            if (TkWordDictContains((int)target_script, text->buffer + start,
                    boundaries[j] - start)) {
                i = j;
                matched = true;
                break;
            }
            --j;
        }
        if (!matched) {
            ++i;
        }
    }
    return last_break;
}

size_t
prev_word_break(
    const char *buf,
    size_t byteLen,
    size_t byteOffset,
    TextBreak *breaks)
{
    if (!buf || byteOffset == 0) {
        return 0;
    }
    if (byteOffset > byteLen) {
        byteOffset = byteLen;
    }

    mjb_text text = mjb_text_utf8(buf, byteLen);
    size_t back = byteOffset;
    mjb_codepoint cp = 0;
    mjb_script script = MJB_SC_ZYYY;
    int status;

    /*
     * Step back to the base codepoint immediately preceding byteOffset.
     */
    while (back > 0) {
        status = mjb_decode_previous(&text, MJB_MALFORMED_REPLACE, &back,
            &cp, NULL);
        if (status != MJB_STATUS_OK) {
            break;
        }
        script = mjb_codepoint_script(cp);
        if (script != MJB_SC_ZINH) {
            break;
        }
    }

    if (TkWordDictExists(script)) {
        size_t max_bytes = TkWordDictMaxBytes(script);
        if (breaks != NULL) {
            return prev_dict_word_break(&text, byteOffset, script, max_bytes,
                breaks);
        }
        size_t limit = (back > max_bytes) ? (back - max_bytes) : 0;
        size_t raw_start = back;
        while (raw_start > limit) {
            size_t prev = raw_start;
            status = mjb_decode_previous(&text, MJB_MALFORMED_REPLACE, &prev,
                &cp, NULL);
            if (status != MJB_STATUS_OK || prev < limit) {
                break;
            }
            mjb_script sc = mjb_codepoint_script(cp);
            if (sc != script && sc != MJB_SC_ZINH) {
                break;
            }
            raw_start = prev;
        }
        size_t window_end = byteOffset + max_bytes;
        if (window_end > byteLen) {
            window_end = byteLen;
        }
        size_t window_len = window_end - raw_start;
	TextBreak *local_breaks;
	TextBreak stack_breaks[512];
	if (window_len < 512) {
	    local_breaks = stack_breaks;
	} else {
	    local_breaks = Tcl_Alloc(window_len + 1);
	}
	memset(local_breaks, 0, window_len + 1);
        mojibake_grapheme_breaks(buf + raw_start, window_len, local_breaks);

        mjb_text sub = mjb_text_utf8(buf + raw_start, window_len);
        size_t result = raw_start + prev_dict_word_break(
            &sub, byteOffset - raw_start, script, max_bytes, local_breaks);
        if (local_breaks != stack_breaks) {
            Tcl_Free(local_breaks);
        }
        return result;
    }

    size_t result;
    mojibake_word_prev(text.buffer, text.byte_length, byteOffset, &result);
    return result;
}


/*
 * ---------------------------------------------------------------
 * wordBreaksWithDictInternal --
 *
 * This function is called by mojibake_word_breaks_with_dict and 
 * mojibake_line_breaks_with_dict.  It accepts a TUTF-8 buffer with
 * size byteLen and a separate TextBreak buffer of size byteLen + 1.
 * It first calls mojibake_grapheme_breaks and mojibake_line_breaks to
 * set the grapheme and line break bits in the breaks buffer according
 * to UAX #29 and UAX #14.  It then uses next_word_break to iterate
 * through the TUTF-8 buffer and set word breaks.  Due to the quirks
 * of the forward max matching algorithm, this break data must then
 * be corrected to ensure that no word or line breaks occur at
 * grapheme clusters representing modifiers that cannot be separated
 * from the preceding word.
 * ---------------------------------------------------------------
 */

static int
wordBreaksWithDictInternal(
    const char *buf,
    size_t byteLen,
    TextBreak *breaks)
{
    if (!buf || !breaks) {
	return 0;
    }
    mojibake_grapheme_breaks(buf, byteLen, breaks);
    mojibake_line_breaks_base(buf, byteLen, breaks);
    size_t i = 0;
    while (i < byteLen) {
	size_t next = next_word_break(buf, byteLen, i, breaks);
	if (next <= i || next > byteLen) {
	    break;
	}
	breaks[next].word = 1;
	if (next < byteLen && !breaks[next].line) {
	    int clen = 0;
	    mjb_codepoint cp = decodeTUTF8At(buf, byteLen, next, &clen);
	    if (TkWordDictExists(mjb_codepoint_script(cp))) {
		breaks[next].line = 1;
	    }
	}
	i = next;
    }
    /*
     * Line-start / Word-start filter:
     *
     * Word wrapping should never place a character which modifies the
     * preceding word at the start of a line, leaving the word it modifies at
     * the end of the previous line.  The Lao U+0EC6 (KO LA, repetition), Khmer
     * U+17D4 (SIGN KHAN, repetition) and the other marks identified by
     * cannotStartLine are examples of such modifiers.  Each of these marks
     * forms a complete grapheme cluster, and no dictionary word starts with
     * one of them.  The forward max matching algorithm has a fallback which
     * applies when no dictionary word is found, and this fallback will
     * identify each of these modifier clusters as a word.  Since the wrapping
     * algroithm used by the Text widget treats each word break as a place
     * where a line break can be added, we must remove all word breaks for
     * these modifiers.  Clearing the word break effectively merges the
     * repetition mark into the preceding word, to which it belongs: it
     * repeats or modifies that word, it does not start a new one.  Line breaks
     * at repetition marks must also be cleared.  However, breaks at 0 and
     * byteLen are preserved.
     */
    for (i = 1; i < byteLen; i++) {
	if (breaks[i].word && cannotStartLine(buf, byteLen, i)) {
	    breaks[i].word = 0;
	}
	if (breaks[i].line&& cannotStartLine(buf, byteLen, i)) {
	    breaks[i].line = 0;
	}
    }
    return 1;
}

/*
 * ---------------------------------------------------------------
 * mojibake_word_breaks_with_dict --
 *
 *   Compute word breaks with dictionary enhancement for complex scripts (Thai,
 *   Lao, Khmer, Myanmar). Uses forward maximum matching to insert word
 *   boundaries where UAX #29 would not.  This is the public wrapper for
 *   wordBreaksWithDictInternal with lBreaks NULL, i.e. word breaks only with
 *   line-break fallback. See the internal function for the full contract.
 *
 * Results:
 
 *   Returns 1 on success. The wBreaks array is filled with break boundaries
 *   including dictionary-derived word boundaries.
 *
 * Side effects:
 *   May allocate temporary grapheme break array if gBreaks_tmp is NULL.
 * ---------------------------------------------------------------
 */

int
mojibake_word_breaks_with_dict(
    const char *buf,
    size_t byteLen,
    TextBreak *breaks)
{
    return wordBreaksWithDictInternal(buf, byteLen, breaks);
}

/*
 * ---------------------------------------------------------------
 * mojibake_line_breaks_with_dict --
 *
 *   Compute line breaks with dictionary enhancement. UAX #14 line breaks are
 *   computed first, then dictionary word boundaries from complex scripts are
 *   promoted to line break opportunities.  This is the public wrapper for
 *   wordBreaksWithDictInternal with lBreaks non-NULL. See the internal
 *   function for the full contract.
 *
 * Results:
 *   Returns 1 on success. lBreaks is filled with break boundaries
 *   including dictionary-derived line break opportunities.
 *
 * Side effects:
 *   May allocate temporary grapheme and word break arrays if
 *   gBreaks_tmp or wBreaks_tmp is NULL.
 * ---------------------------------------------------------------
 */

int
mojibake_line_breaks_with_dict(
    const char *buf,
    size_t byteLen,
    TextBreak *breaks)
{
    if (!buf || !breaks) {
	return 0;
    }
    TextBreak *localBreaks = NULL;
    if (!breaks) {
	localBreaks = Tcl_Alloc(byteLen + 1);
	breaks = localBreaks;
	memset(breaks, 0, byteLen + 1); 
	mojibake_grapheme_breaks(buf, byteLen, breaks);
    }

    /* Base line breaks. */
    //mojibake_line_breaks_base(buf, byteLen, breaks);
    /* Enhanced word breaks. Pass lBreaks so the dictionary
     * fallback marks line breaks for unknown runs (it must NOT
     * mark word breaks there -- see forwardMaxMatchRun). */
    wordBreaksWithDictInternal(buf, byteLen, breaks);

    /* For complex scripts, every dictionary word boundary is an allowed line break. */
    for (size_t i=0;i<=byteLen;i++) {
	if (breaks[i].word) {
	    /*
	     * Only promote if inside complex script run - check surrounding cp.
	     *  Simple: if i>0, look at cp before i.
	     */
	    if (i>0 && i<byteLen) {
		/* Find start of cluster ending at i: previous grapheme start. */
		size_t prev = i-1;
		while (prev > 0 && !breaks[prev].grapheme) {
		    prev--;
		}
		/* Decode cp at prev. */
		mjb_codepoint cp = decodeTUTF8At(buf, byteLen, prev, NULL);
		if (TkWordDictExists(mjb_codepoint_script(cp))) {
		    breaks[i].line = 1;
		}
	    }
	}
    }
    /*
     * Grapheme-subset filter: a line break must never split a grapheme
     * cluster. The base UAX #14 pass does not know about grapheme clusters: it
     * allows a break before a Lao Lo vowel sign (U+0EC6, class SA, treated as
     * AL by the base rules) and can leave a break before a Khmer combining
     * mark (U+17D4). Those breaks put a vowel sign / mark at the start of a
     * wrapped line -- an orphan line start.  UAX #14 LB9 already forbids
     * breaking a combining sequence; clearing every line break that is not
     * also a grapheme break enforces it uniformly.  Dictionary boundaries are
     * snapped to grapheme boundaries, so they survive. Breaks at 0 and byteLen
     * are kept.
     */
    for (size_t i = 1; i < byteLen; i++) {
	if (breaks[i].line && !breaks[i].grapheme) {
	    breaks[i].line = 0;
	}
    }

    /*
     * No-line-start filter: a line break is not allowed before a
     * repetition sign, ZWJ, or combining mark, even though it is
     * a grapheme break. This clears both the base UAX #14 breaks
     * and the dictionary-fallback breaks (forwardMaxMatchRun
     * marks a line break at every grapheme of an unknown run)
     * at those positions, so the next line never starts with
     * e.g. Lao U+0EC6 or Khmer U+17D4.
     * The wrap search then falls through to the next allowed
     * break instead.
     */
    for (size_t i = 1; i < byteLen; i++) {
	if (breaks[i].line && cannotStartLine(buf, byteLen, i)) {
	    breaks[i].line = 0;
	}
    }
    if (localBreaks) {
	Tcl_Free(localBreaks);
    }
    return 1;
}

/*
 * ---------------------------------------------------------------
 * mojibake_word_breaks --
 *
 *   Plain entry point used by the text widget (double-click word
 *   selection). It MUST NOT be bare mojibake: bare UAX #29 marks
 *   a word break after every cluster in Thai/Lao/Khmer runs
 *   (double-click then selects one cluster, not a word --
 *   and it can return word breaks inside a grapheme cluster.
 *   Delegates to the _with_dict implementation, which applies
 *   the dictionary segmenter for complex scripts and the
 *   grapheme-subset filter (a word break is kept only if it is
 *   also a grapheme break) for everything else.
 *
 * Results:
 *   Returns 1 on success.
 *
 * Side effects:
 *   None.
 * ---------------------------------------------------------------
 */

int
mojibake_word_breaks(
    const char *buf,
    size_t byteLen,
    TextBreak *breaks)
{
    return wordBreaksWithDictInternal(buf, byteLen, breaks);
}

/*
 * ---------------------------------------------------------------
 * mojibake_line_breaks --
 *
 *   Entry point used by the text widget for word wrap. It MUST NOT be bare
 *   mojibake: bare UAX #14 can return line breaks inside a grapheme cluster
 *   (Lao/Khmer vowel signs / combining marks strand at a line start.
 *   Delegates to the _with_dict implementation, which applies the dictionary
 *   segmenter for complex scripts and the grapheme-subset filter (a line break
 *   is kept only if it is also a grapheme break) for everything else.
 *
 * Results:
 *   Returns 1 on success.
 *
 * Side effects:
 *   None.
 * ---------------------------------------------------------------
 */

int
mojibake_line_breaks(
    const char *buf,
    size_t byteLen,
    TextBreak *breaks)
{
    return mojibake_line_breaks_with_dict(buf, byteLen, breaks);
}

/*
 * Local Variables:
 * mode: objc
 * c-basic-offset: 4
 * eval: (c-set-offset 'arglist-intro '+)
 * eval: (c-set-offset 'arglist-cont-nonempty '+)
 * fill-column: 79
 * coding: utf-8
 * End:
 */
