/*
 * This file contains macro-based templates for functions that use mojibake to
 * manage grapheme, word, line and sentence breaks.  To use the file,
 * define the following macros and then include the file.  The macros are
 * undefined at the end of this file.
 *
 *  TK_BREAK_TYPE
 *  BREAK_FUNCTION
 *  BREAK_NEXT_FUNCTION
 *  BREAK_PREV_FUNCTION
 *
 * The purpose of the templates is to improve readability and maintainability
 * of these utility functions which are almost identical for each break type,
 * differing primarily in the break type.
 */

#if TK_BREAK_TYPE == TK_BREAK_GRAPHEME
#  define MJB_BREAK_TYPE mjb_grapheme_break
#  define MJB_STATE mjb_grapheme_break_state
#  define MJB_NEXT  mjb_grapheme_break_next
#  define BIT grapheme
#  define IS_LINE 0 
#elif TK_BREAK_TYPE == TK_BREAK_WORD
#  define MJB_BREAK_TYPE mjb_word_break
#  define MJB_STATE mjb_word_break_state
#  define MJB_NEXT  mjb_word_break_next
#  define BIT word
#  define IS_LINE 0 
#elif TK_BREAK_TYPE == TK_BREAK_SENTENCE
#  define MJB_BREAK_TYPE mjb_line_break
#  define MJB_STATE mjb_sentence_break_state
#  define MJB_NEXT  mjb_sentence_break_next
#  define BIT sentence
#  define IS_LINE 0 
#elif TK_BREAK_TYPE == TK_BREAK_LINE
#  define MJB_BREAK_TYPE mjb_sentence_break
#  define MJB_STATE mjb_line_break_state
#  define MJB_NEXT  mjb_line_break_next
#  define BIT line
#  define IS_LINE 1
#else
#  error "Unknown TK_BREAK_TYPE"
#endif

/*
 * ---------------------------------------------------------------
 * BREAK_FUNCTION
 *
 *   Computes all TK_BREAK_TYPE break boundaries in a TUTF-8 buffer.
 *   Implements Unicode UAX #29 extended boundaries.
 *
 *   Uses mojibake to iterate through the buffer, recording each break by
 *   setting a byte of the breaks buffer to 1 unless the break corresponds to
 *   the \x80 byte of an encoded null byte, in which case it is ignored.
 *
 * Results:
 *   Returns 0 on failure.  On success the non-zero result has flag bits set.
 *   Currently the two available flag bits are TK_BREAKS_SUCCESS and
 *   TK_BREAKS_NO_DICT.  The latter means that all characters in the TUTF-8
 *   buffer have encodings with 1 or 2 bytes and, in particular, are not in
 *   scripts which require a dictionary to find word breaks.
 *
 * Side effects:
 *   The breaks array is filled with 1 at each break boundary byte offset
 *   for the TK_BREAK_TYPE (including 0 and byteLen).
 * ---------------------------------------------------------------
 */

int
BREAK_FUNCTION(
    const char *buf,
    size_t byteLen,
    TextBreak *breaks)
{
    int result = (TK_BREAKS_SUCCESS | TK_BREAKS_NO_DICT);
    const unsigned char *u = (const unsigned char*) buf;
    MJB_STATE state = {0};
    mjb_break_type bt;
    if (buf == NULL || breaks == NULL) {
	 return 0;
    }
    breaks[0].BIT = 1;
    if (byteLen == 0) {
	return 1;
    }
    mjb_text text = mjb_text_utf8(buf, byteLen);
    while ((bt = MJB_NEXT(&text, &state)) != MJB_BT_NOT_SET) {
	if (bt == MJB_BT_NO_BREAK) {
	    continue;
	}
	size_t pos = state.position;
	/* Make a quick check for whether we are at an encoded codepoint
	 * which is at least as large as the first Thai codepoint.  If
	 * so, then we may need to use a dictionary.
	 */
	if (u[pos] > 0xE0 || (u[pos] == 0xE0 && u[pos + 1] >= 0xB8)) {
	    result &= ~TK_BREAKS_NO_DICT;
	} else {
	    breaks[pos].noDict = 1;
	}
	/* Ignore encoded null codepoints. */
#if IS_LINE
    /* Don't put a line break before, inside, or after \xC0\x80 */
    if ((pos + 1 < byteLen && u[pos] == 0xC0 && u[pos + 1] == 0x80) ||
        (pos > 0 && pos < byteLen && u[pos - 1] == 0xC0 && u[pos] == 0x80) ||
        (pos >= 2 && u[pos - 2] == 0xC0 && u[pos - 1] == 0x80)) {
        continue;
	}
#else
	if (pos > 0 && pos < byteLen && u[pos - 1] == 0xC0 && u[pos] == 0x80) {
	    continue;
	}
#endif	
        if (bt == MJB_BT_ALLOWED || bt == MJB_BT_MANDATORY) {
	    if (pos <= byteLen) {
		breaks[pos].BIT = 1;
	    }
	}
    }
    breaks[byteLen].BIT = 1;
    return result;
}

/*
 * ---------------------------------------------------------------
 * BREAK_NEXT_FUNCTION --
 *
 *   Find the first TK_BREAK_TYPE boundary in a TUTF-8 buffer which is larger
 *   than a given byte offset.
 *
 *   Searches backward from the offset to find an offset from which a mojibake
 *   iteration can be safely started with a zero state.  Then uses mojibake to
 *   iterate through the buffer, ignoring any break at the \x80 byte of an
 *   encoded nul codepoint.  Writes the offset of the first allowed break after
 *   the provided offset at the nextOffset address.
 *
 * Results:
 *   Returns 1 on success. nextOffset is set to the byte offset of
 *   the next BREAK_TYPE boundary, or byteLen if none exists.
 *
 * Side effects:
 *   None.
 * ---------------------------------------------------------------
 */

int
BREAK_NEXT_FUNCTION(
    const char *buf,
    size_t byteLen,
    size_t byteOffset,
    size_t *nextOffset)
{
    const unsigned char *u = (const unsigned char*) buf;
    MJB_STATE state = {0};
    mjb_break_type bt;
    if (nextOffset==NULL){
	return 0;
    }
    *nextOffset = byteLen;
    if (buf == NULL || byteOffset >= byteLen) {
	return (buf != NULL);
    }
    mjb_text text = mjb_text_utf8(buf, byteLen);
    size_t start = 0;
    if (byteOffset > 0) {
	start = safeStartOffset(&text, byteOffset, TK_BREAK_TYPE);
	byteLen -= start;
	byteOffset -= start;
	buf += start;
	u += start;
	text = mjb_text_utf8(buf, byteLen);
    }
    while ((bt = MJB_NEXT(&text, &state)) != MJB_BT_NOT_SET) {
	if (bt == MJB_BT_NO_BREAK) {
	    continue;
	}
	size_t pos = state.position;
	if (pos <= byteOffset) {
	    continue;
	}
	if (pos > 0 && pos < byteLen && u[pos - 1] == 0xC0 && u[pos] == 0x80) {
	    continue;
	}
	*nextOffset = (bt == MJB_BT_ALLOWED || bt == MJB_BT_MANDATORY) ?
	     pos : byteLen;
	*nextOffset += start;
	break;
    }
    return 1;
}

/*
 * ---------------------------------------------------------------
 *  BREAK_PREV_FUNCTION --
 *
 *   Find the offset of the last BREAK_TYPE boundary before a given byte offset
 *   in a TUTF-8 buffer.
 *
 *   Searches backward from the offset to find an offset from which a mojibake
 *   iteration can be safely started with a zero state.  Then uses mojibake to
 *   iterate through the buffer, ignoring any break at the \x80 byte of an
 *   encoded nul codepoint, and remembering the last break offset.  As soon as
 *   the position passes the byteOffset, return the last saved value.  However,
 *   we must completely ignore any break at the \x80 byte of an encoded nul
 *   codepoint.
 *
 * Results:
 *   Returns 1 on success. prevOffset is set to the byte offset of the previous
 *   grapheme boundary, or 0 if none exists.
 *
 * Side effects:
 *   None.
 * ---------------------------------------------------------------
 */

int
BREAK_PREV_FUNCTION(
    const char *buf,
    size_t byteLen,
    size_t byteOffset,
    size_t *prevOffset)
{
    const unsigned char *u = (unsigned char*) buf;
    MJB_STATE state = {0};
    mjb_break_type bt;
    size_t last = 0;
    if (prevOffset==NULL) {
	return 0;
    }
    if (buf==NULL || byteOffset==0) {
	*prevOffset=0;
	return buf!=NULL;
    }
    mjb_text text = mjb_text_utf8(buf, byteLen);
    size_t start = 0;
    if (byteOffset > 0) {
	/*
	 * Handle the case where the offset is preceded by \n or \r\n.
	 */
	if (buf[byteOffset - 1] == '\n') {
	    if (byteOffset >= 2 && buf[byteOffset - 2] == '\r') {
		*prevOffset = byteOffset - 2;
	    } else {
		*prevOffset = byteOffset - 1;
	    }
	    return 1;
	}
	start = safeStartOffset(&text, byteOffset, TK_BREAK_TYPE);
	byteLen -= start;
	byteOffset -= start;
	buf += start;
	u += start;
	text = mjb_text_utf8(buf, byteLen);
    }
    while ((bt = MJB_NEXT(&text, &state)) != MJB_BT_NOT_SET) {
	if (bt == MJB_BT_NO_BREAK) {
	    continue;
	}
	size_t pos = state.position;
	if (pos > 0 && pos < byteLen && u[pos - 1] == 0xC0 && u[pos] == 0x80) {
	    continue;
	}
	if (bt == MJB_BT_ALLOWED || bt == MJB_BT_MANDATORY) {
	    if (pos < byteOffset) {
		last = pos;
	    } else {
		break;
	    }
	}
    }
    *prevOffset = last + start;
    return 1;
}

#undef TK_BREAK_TYPE
#undef BREAK_FUNCTION
#undef BREAK_NEXT_FUNCTION
#undef BREAK_PREV_FUNCTION
#undef MJB_STATE
#undef MJB_NEXT
#undef MJB_BREAK_TYPE
#undef BIT
#undef IS_LINE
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
