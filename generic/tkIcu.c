/*
 * tkIcu.c --
 *
 *	tkIcu.c implements various Tk commands which can find
 *	grapheme cluster and workchar bounderies in Unicode strings.
 *
 * Copyright © 2021 Jan Nijtmans
 * Copyright © 2026 Kevin Walzer
 *
 * See the file "license.terms" for information on usage and redistribution of
 * this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

#include "tkInt.h"

/* Wrappers and functions from tkTextGrapheme.c. */
extern int mojibake_grapheme_prev(const char *buf, size_t byteLen,
			      size_t byteOffset, size_t *prevOffset);
extern int mojibake_grapheme_next(const char *buf, size_t byteLen,
			      size_t byteOffset, size_t *nextOffset);
extern size_t TkGraphemeNextWordBreak(const char *buf, size_t byteLen,
			      size_t byteOffset, TextBreak *breaks);
extern size_t TkGraphemePrevWordBreak(const char *buf, size_t byteLen,
			      size_t byteOffset, TextBreak *breaks);
extern size_t TkGraphemeWordEnd(const char *buf, size_t byteLen,
				size_t byteOffset);
extern size_t TkGraphemeNextUAXWordBreak(const char *buf, size_t byteLen,
	size_t byteOffset, TextBreak *breaks);
extern size_t TkGraphemePrevUAXWordBreak(const char *buf, size_t byteLen,
	size_t byteOffset, TextBreak *breaks);
/*
 * Index translation: the public commands take and return Tcl CHAR
 * indices (exactly as the original TkGetIntForIndex-based code did).
 * The mojibake wrappers return Tcl BYTE offsets. These two helpers
 * are the only place that translation happens in this file.
 */

/*
 *----------------------------------------------------------------------
 *
 * ByteOffsetForCharIndex --
 *
 *	Translate a Tcl CHAR index into a Tcl BYTE offset within the
 *	same string.
 *
 * Results:
 *	Returns the byte offset of the character at charIndex in
 *	tclBytes, as computed by Tcl_UtfAtIndex. For charIndex equal
 *	to the string's character length, returns the byte length
 *	(one past the last byte). For charIndex <= 0, returns 0.
 *
 * Side effects:
 *	None. This is a pure translation helper and is one of only
 *	two places in this file where CHAR <-> BYTE translation is
 *	performed.
 *
 *----------------------------------------------------------------------
 */

inline static Tcl_Size
ByteOffsetForCharIndex(
    const char *tclBytes,	/* Tcl string bytes, NUL-terminated. */
    Tcl_Size charIndex)		/* Index in Tcl CHAR coordinates. */
{
    return (Tcl_Size)(Tcl_UtfAtIndex(tclBytes, charIndex) - tclBytes);
}

/*
 *----------------------------------------------------------------------
 *
 * CharIndexForByteOffset --
 *
 *	Translate a Tcl BYTE offset into a Tcl CHAR index within the
 *	same string.
 *
 * Results:
 *	Returns the number of UTF characters in the first byteOffset
 *	bytes of tclBytes, as computed by Tcl_NumUtfChars. For
 *	byteOffset <= 0, returns 0. For byteOffset at or past the
 *	byte length, returns the full character length.
 *
 * Side effects:
 *	None. Pure translation helper; the counterpart to
 *	ByteOffsetForCharIndex and the second of the only two places
 *	in this file where CHAR <-> BYTE translation happens.
 *
 *----------------------------------------------------------------------
 */

inline static Tcl_Size
CharIndexForByteOffset(
    const char *tclBytes,	/* Tcl string bytes, NUL-terminated. */
    Tcl_Size byteOffset)	/* Offset in Tcl BYTE coordinates. */
{
    return Tcl_NumUtfChars(tclBytes, byteOffset);
}

/*
 *----------------------------------------------------------------------
 *
 * TkIcuStartEndOfClusterCmd --
 *
 *	Implementation of the ::tk::startOfCluster and ::tk::endOfCluster
 *	commands. Finds one of the boundaries of the grapheme cluster
 *	containing a given character index in a Unicode string.  Accepts
 *	special indexes such as -1, {}, and end.
 *
 *	Set clientData to 0 for startOfCluster and 1 for endOfCluster.
 *	The command syntax is:
 *
 *	    ::tk::startOfCluster str index ?locale?
 *	    ::tk::endOfCluster   str index ?locale?
 *
 *	The optional locale argument is accepted for symmetry with the word
 *	commands but is currently ignored.
 *
 * Results:
 *
 *	Returns TCL_OK on success. On success the interpreter result is either
 *	set to the index of the requested cluster boundary, or is left unset
 *	when no result exists (see below).
 *
 *      Returns TCL_ERROR, with the interpreter result set to a diagnostic
 *	message, if the argument count is wrong, if the index cannot be parsed
 *	by TkGetIntForIndex, or if grapheme segmentation fails.
 *
 *	The function returns TCL_OK without setting an interpreter result in
 *	several special cases.  This matches the original TkGetIntForIndex-based
 *	semantics:
 *	  - startOfCluster with index < 0 (including the value "", which
 *	    TkGetIntForIndex reports as TCL_INDEX_NONE) returns TCL_OK but
 *	    does not set an interpreter result.
 *	  - startOfCluster with index > length: returns TCL_OK and sets the
 *          interpreter result to the last break in the Unicode string, namely
 *          the length of the string.
 *	  - endOfCluster with index < 0 returns TCL_OK and sets the result
 *          to the first grapheme break index in the Unicode string, namely 0.
 *        - endOfCluster with index >= length (including "end") returns TCL_OK
 *          but does not set an interpreter result.
 *
 *      This function uses mojibake to find the boundaries in the internal
 *      TUTF-8 encoded byte sequence, but must scan that byte sequence twice
 *      to convert unicode character indices to byte indices and back.
 *      conver
 *
 * Side effects:
 *      None.
 *
 *----------------------------------------------------------------------
 */

static int
TkIcuStartEndOfClusterCmd(
    void *clientData,		/* 0 = startOfCluster, 1 = endOfCluster. */
    Tcl_Interp *interp,		/* Interpreter for error reporting. */
    Tcl_Size objc,		/* Number of arguments. */
    Tcl_Obj *const objv[])	/* Argument objects. */
{
    int isEnd = PTR2INT(clientData);
    Tcl_Size tclLen, index, utf8Result, byteIndex;
    const char *tclBytes;

    if (objc < 3 || objc > 4) {
	Tcl_WrongNumArgs(interp, 1, objv, "str start ?locale?");
	return TCL_ERROR;
    }
    /*
     * Work with the internal TUTF-8 representation until it is time to
     * generate the interpreter result.
     */
    tclBytes = Tcl_GetStringFromObj(objv[1], &tclLen);
    /* The unicode character length will have been cached. */
    Tcl_Size uniLen = Tcl_GetCharLength(objv[1]);
    if (TkGetIntForIndex(objv[2], uniLen - 1, 0, &index) != TCL_OK) {
	Tcl_SetObjResult(interp, Tcl_ObjPrintf(
		"bad index \"%s\": must be integer?[+-]integer?, "
		"end?[+-]integer?, or \"\"",
		Tcl_GetString(objv[2])));
	Tcl_SetErrorCode(interp, "TK", "ICU", "INDEX", (char *)NULL);
	return TCL_ERROR;
    }
    if (index > uniLen) {
	index = uniLen;
    }
    if (!isEnd) { /* startOfCluster */
	if (index < 0) {
	    return TCL_OK;  /* No result for negative indices. */
	} else {
	    /* first scan */
	    byteIndex = ByteOffsetForCharIndex(tclBytes, index);
	    mojibake_grapheme_prev(tclBytes, tclLen, byteIndex + 1,
				   (size_t*) &utf8Result);
	}
    } else {      /* endOfCluster */
	if (index >= uniLen) {
	    return TCL_OK;  /* No result for indices past the end. */
	}
	if (index < 0) {    /* The result is the first break. */
	    utf8Result = 0;
	} else {
	    /* first scan */
	    byteIndex = ByteOffsetForCharIndex(tclBytes, index);
	    mojibake_grapheme_next(tclBytes, tclLen, byteIndex,
				   (size_t*) &utf8Result);
	}
    }
    /* Convert the TUTF-8 byte index to a Unicode character index for the
     * interpreter result. This requires a second scan.
     */
    Tcl_SetObjResult(interp,
	Tcl_NewLongObj(CharIndexForByteOffset(tclBytes, utf8Result)));
    return TCL_OK;
}

#define ICU_WORD_FOLLOWING	0x1
#define ICU_WORD_SPACE		0x2

/*
 *----------------------------------------------------------------------
 *
 * IsSpaceAtByte --
 *
 *	Test whether the Unicode character starting at a given byte
 *	offset is a space character, mirroring the original
 *	"(idx >= len) || Tcl_UniCharIsSpace(ustr[idx])" test used
 *	by the previous implementation.
 *
 * Results:
 *	1 if byteOffset is at or past byteLen, or if the character
 *	starting there satisfies Tcl_UniCharIsSpace; 0 otherwise.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
IsSpaceAtByte(
    const char *tclBytes,	/* Tcl string bytes, NUL-terminated. */
    Tcl_Size byteOffset,	/* BYTE offset of the character to test. */
    Tcl_Size byteLen)		/* BYTE length of the string. */
{
    Tcl_UniChar ch;
    if (byteOffset >= byteLen) {
	return 1;
    }
    Tcl_UtfToUniChar(tclBytes + byteOffset, &ch);
    return Tcl_UniCharIsSpace(ch);
}

/*
 *----------------------------------------------------------------------
 *
 * TkIcuWordCmd --
 *
 *	Implementation of the ::tk::startOfNextWord,
 *	::tk::startOfPreviousWord, and ::tk::endOfWord commands.
 *	These find word boundaries in a Unicode string using the
 *	mojibake word-break segmenter, replaying the semantics of
 *	the original ICU ubrk_* iterator walk.
 *
 *	clientData is a bitwise OR of ICU_WORD_FOLLOWING and
 *	ICU_WORD_SPACE selecting which of the three commands this
 *	invocation implements:
 *
 *	  ICU_WORD_FOLLOWING                 -> startOfNextWord
 *	  ICU_WORD_FOLLOWING | ICU_WORD_SPACE -> endOfWord
 *	  0                                  -> startOfPreviousWord
 *
 *	The command syntax is:
 *
 *	    ::tk::startOfNextWord     str index ?locale?
 *	    ::tk::startOfPreviousWord str index ?locale?
 *	    ::tk::endOfWord           str index ?locale?
 *
 *	If locale is the literal string "TCL8", the command is
 *	delegated to the corresponding Tcl 8 core command
 *	(tcl_startOfNextWord, tcl_startOfPreviousWord, or
 *	tcl_endOfWord) to preserve legacy behavior.
 *
 * Results:
 *	TCL_OK on success. On success the interpreter result is set
 *	to the CHAR index of the found word boundary, or is left
 *	unset if no boundary exists (TCL_INDEX_NONE). TCL_ERROR is
 *	returned, with the interpreter result set to a diagnostic
 *	message, if the argument count is wrong, if the index cannot
 *	be parsed by TkGetIntForIndex, or if word segmentation fails.
 *
 * Side effects:
  *	May evaluate a Tcl command via Tcl_EvalObjv when locale is "TCL8".
 *
 *----------------------------------------------------------------------
 */

static int
TkIcuWordCmd(
    void *clientData,		/* ICU_WORD_* flags selecting the command. */
    Tcl_Interp *interp,		/* Interpreter for error reporting. */
    Tcl_Size objc,		/* Number of arguments. */
    Tcl_Obj *const objv[])	/* Argument objects. */
{
    int flags = PTR2INT(clientData);
    int following = (flags & ICU_WORD_FOLLOWING) != 0;
    int wantSpace = (flags & ICU_WORD_SPACE) != 0;
    Tcl_Size tclLen, index, idx;
    const char *tclBytes;
    const char *locale = NULL;
    if (objc < 3 || objc > 4) {
	Tcl_WrongNumArgs(interp, 1, objv, "str start ?locale?");
	return TCL_ERROR;
    }
    tclBytes = Tcl_GetStringFromObj(objv[1], &tclLen);
    if (objc == 4) {
	locale = Tcl_GetString(objv[3]);
    }
    if (locale != NULL && strcasecmp(locale, "TCL8") == 0) {
	Tcl_Obj *cmdObjv[3];
	const char *cmdName;
	if (wantSpace) {
	    cmdName = "tcl_endOfWord";
	} else if (following) {
	    cmdName = "tcl_startOfNextWord";
	} else {
	    cmdName = "tcl_startOfPreviousWord";
	}
	cmdObjv[0] = Tcl_NewStringObj(cmdName, -1);
	cmdObjv[1] = objv[1];
	cmdObjv[2] = objv[2];
	return Tcl_EvalObjv(interp, 3, cmdObjv, 0);
    }
    Tcl_Size ulen = Tcl_GetCharLength(objv[1]);
    if (TkGetIntForIndex(objv[2], ulen - 1, 0, &index) != TCL_OK) {
	Tcl_SetObjResult(interp, Tcl_ObjPrintf(
	    "bad index \"%s\": must be integer?[+-]integer?, "
	    "end?[+-]integer?, or \"\"",
	    Tcl_GetString(objv[2])));
	Tcl_SetErrorCode(interp, "TK", "ICU", "INDEX", (char *)NULL);
	return TCL_ERROR;
    }
    if (index < 0) {
	index = 0;
    } else if (index > ulen) {
	index = ulen;
    }
    /*
     * Work in byte offsets internally; convert to codepoint offsets on
     * return.
     */
    index = ByteOffsetForCharIndex(tclBytes, index);
    if (following && wantSpace) { /* ::tk::endOfWord */
        if (index < 0) {
            index = 0;
        }
        if (index < tclLen) {
            index = TkGraphemeWordEnd(tclBytes, tclLen, index);
        }
        if (index >= tclLen -1) {
            index = TCL_INDEX_NONE;
        }
    } else if (following) { /*::tk::startOfNextWord */
        if (index < 0) {
            index = 0;
        }
        index = TkGraphemeNextWordBreak(tclBytes, tclLen, index, NULL);
        while (index < tclLen && IsSpaceAtByte(tclBytes, index, tclLen)) {
            mojibake_grapheme_next(tclBytes, tclLen, index, (size_t*)&index);
        }
        if (index >= tclLen - 1) {
            index = TCL_INDEX_NONE;
        }
    } else if (index > 0) {/* ::tk::startOfPreviousWord */
	while (index > 0) {
            size_t prev = index;
            mojibake_grapheme_prev(tclBytes, tclLen, index, (size_t*)&prev);
            if (!IsSpaceAtByte(tclBytes, prev, tclLen)) {
                break;
            }
            index = prev;
        }
	if (index == 0) {
            index = TCL_INDEX_NONE; /* Only spaces before start: no word */
        } else {
            index = TkGraphemePrevWordBreak(tclBytes, tclLen, index, NULL);
        }
    } else {
	index = TCL_INDEX_NONE;
    }
    if (index != TCL_INDEX_NONE) {
	Tcl_SetObjResult(interp, Tcl_NewLongObj(
	    CharIndexForByteOffset(tclBytes, index)));
    }
    return TCL_OK;
}


/*
 *----------------------------------------------------------------------
 *
 * TkIcuWordBreakCmd --
 *
 *	Implementation of the ::tk::wordBreakBefore and
 *	::tk::wordBreakAfter commands, which tk::TextSelectTo (double-click
 *	word selection) reaches through tk::TextPrevPos and
 *	tk::TextNextPos. Without these commands, tk.tcl falls back to
 *	tcl_wordBreakBefore/After, which only classify characters as word
 *	or non-word and so split grapheme clusters and Thai words.
 *
 *	clientData is 0 for wordBreakBefore and 1 for wordBreakAfter. The
 *	command syntax is:
 *
 *	    ::tk::wordBreakBefore str index ?locale?
 *	    ::tk::wordBreakAfter  str index ?locale?
 *
 *	If locale is the literal string "TCL8", the command is delegated
 *	to tcl_wordBreakBefore or tcl_wordBreakAfter.
 *
 * Results:
 *	TCL_OK on success. wordBreakAfter sets the result to the CHAR index of
 *	the first word break strictly after index; wordBreakBefore sets it to
 *	the CHAR index of the last word break at or before index, ignoring a
 *	break at the end of the string. The result is left unset when there is
 *	no such break (for wordBreakAfter, a break at the end of the string
 *	does not count; for wordBreakBefore, a break at 0 does not count), so
 *	the caller goes on to the adjacent line. TCL_ERROR if the arguments
 *	are bad or word segmentation fails.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

static int
TkIcuWordBreakCmd(
    void *clientData,		/* 0 = wordBreakBefore, 1 = wordBreakAfter. */
    Tcl_Interp *interp,		/* Interpreter for error reporting. */
    Tcl_Size objc,		/* Number of arguments. */
    Tcl_Obj *const objv[])	/* Argument objects. */
{
    int after = PTR2INT(clientData);
    Tcl_Size tclLen, ulen, index, idx;
    const char *tclBytes;

    if (objc < 3 || objc > 4) {
	Tcl_WrongNumArgs(interp, 1, objv, "str start ?locale?");
	return TCL_ERROR;
    }
    if (objc == 4 && strcasecmp(Tcl_GetString(objv[3]), "TCL8") == 0) {
	Tcl_Obj *cmdObjv[3];
	int code;

	cmdObjv[0] = Tcl_NewStringObj(
		after ? "tcl_wordBreakAfter" : "tcl_wordBreakBefore", -1);
	cmdObjv[1] = objv[1];
	cmdObjv[2] = objv[2];
	Tcl_IncrRefCount(cmdObjv[0]);
	code = Tcl_EvalObjv(interp, 3, cmdObjv, 0);
	Tcl_DecrRefCount(cmdObjv[0]);
	return code;
    }
    tclBytes = Tcl_GetStringFromObj(objv[1], &tclLen);
    ulen = Tcl_GetCharLength(objv[1]);
    if (ulen == 0) {
	return TCL_OK;
    }
    if (TkGetIntForIndex(objv[2], ulen - 1, 0, &index) != TCL_OK) {
	Tcl_SetObjResult(interp, Tcl_ObjPrintf(
		"bad index \"%s\": must be integer?[+-]integer?, "
		"end?[+-]integer?, or \"\"", Tcl_GetString(objv[2])));
	Tcl_SetErrorCode(interp, "TK", "ICU", "INDEX", (char *)NULL);
	return TCL_ERROR;
    }
    if (index < 0) {
	index = 0;
    } else if (index > ulen) {
	index = ulen;
    }
    idx = ByteOffsetForCharIndex(tclBytes, index);
    if (after) {
	idx = TkGraphemeNextUAXWordBreak(tclBytes, strlen(tclBytes),
					 idx, NULL);
	if (idx >= tclLen - 1) {
	    idx = TCL_INDEX_NONE;
	}
    } else {
	/* A break at the very end of the string does not count. */
	if (idx >= tclLen - 1) {
	    idx = tclLen - 1;
	}
	idx = TkGraphemePrevUAXWordBreak(tclBytes, strlen(tclBytes),
					 idx + 1, NULL);
	if (idx <= 0) {
	    idx = TCL_INDEX_NONE;
	}
    }
    if (idx != TCL_INDEX_NONE) {
	Tcl_SetObjResult(interp, Tcl_NewWideIntObj(
		CharIndexForByteOffset(tclBytes, idx)));
    }
    return TCL_OK;
}

/*
 *----------------------------------------------------------------------
 *
 * Icu_Init --
 *
 *	Register the ICU-backed Tk commands in the given interpreter.
 *	Called once per interpreter during Tk initialization.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Creates seven interpreter commands: ::tk::startOfCluster,
 *	::tk::endOfCluster, ::tk::startOfNextWord,
 *	::tk::startOfPreviousWord, ::tk::endOfWord, ::tk::wordBreakBefore,
 *	and ::tk::wordBreakAfter. Each is
 *	associated with the appropriate TkIcu*Cmd implementation and
 *	void * flags.
 *
 *----------------------------------------------------------------------
 */

void
Icu_Init(
    Tcl_Interp *interp)		/* Interpreter in which to create commands. */
{
    Tcl_CreateObjCommand2(interp, "::tk::startOfCluster",
	    TkIcuStartEndOfClusterCmd, NULL, NULL);
    Tcl_CreateObjCommand2(interp, "::tk::endOfCluster",
	    TkIcuStartEndOfClusterCmd, INT2PTR(1), NULL);
    Tcl_CreateObjCommand2(interp, "::tk::startOfNextWord",
	    TkIcuWordCmd, INT2PTR(ICU_WORD_FOLLOWING), NULL);
    Tcl_CreateObjCommand2(interp, "::tk::startOfPreviousWord",
	    TkIcuWordCmd, INT2PTR(0), NULL);
    Tcl_CreateObjCommand2(interp, "::tk::endOfWord",
	    TkIcuWordCmd,
	    INT2PTR(ICU_WORD_FOLLOWING | ICU_WORD_SPACE),
	    NULL);
    Tcl_CreateObjCommand2(interp, "::tk::wordBreakBefore",
	    TkIcuWordBreakCmd, NULL, NULL);
    Tcl_CreateObjCommand2(interp, "::tk::wordBreakAfter",
	    TkIcuWordBreakCmd, INT2PTR(1), NULL);
}


/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * End:
 */
