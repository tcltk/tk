/*
 * tkWaylandKey.c –
 *
 * This file contains functions for keyboard input handling on Wayland/GLFW,
 * including comprehensive IME (Input Method Editor) support for complex text
 * input (Chinese, Japanese, Korean, etc.).
 *
 * Copyright © 2026 Kevin Walzer
 * Copyright © 2026 Marc Culler
 *
 * See the file "license.terms" for information on usage and redistribution
 * of this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

#include "tkInt.h"
#include "tkUnixInt.h"
#include "tkWaylandInt.h"
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <string.h>
#include <ctype.h>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <systemd/sd-bus.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <X11/keysymdef.h>

/* Debugging.
#define DEBUG_CHANNEL stdout
#define DEBUG_LABEL "key"
*/

int TkWaylandIbus_Init(Tcl_Interp *interp);
void RemoveIbusContext(Tk_Window tkwin);

/*
 * Keyboard implementation.
 *
 * These functions implement XKB keyboard support for key translation for Tk on
 * Wayland.
 */

/*
 * Synthetic keycode range for IME‑generated Unicode characters.
 * The high bit (0x80000000) is not used by real X11 keycodes, so we
 * can safely encode any Unicode scalar value in the low 21 bits.
 */
#define SYNTHETIC_KEYCODE_BASE 0xFF000000
#define SYNTHETIC_KEYCODE(ch)  (SYNTHETIC_KEYCODE_BASE | (ch))

TkXKBState xkbState = {NULL, NULL, NULL, NULL, NULL, 0, 0, 0, 0};

/*
 * ----------------------------------------------------------------------------
 * TkpGetString --
 *
 *         Called in tkBind.c to generate a value for the %A field in a Tk
 *         <Key> event.  The stored text is consumed once: a second call for
 *         the same event returns an empty string.  This is intentional and
 *         matches the X11 pattern where XLookupString is called at most once
 *         per event.
 *
 * Results:
 *         Returns a string.
 *
 * Side effects:
 *         Clears the stored text after reading it.
 * ----------------------------------------------------------------------------
 */

const char*
TkpGetString(
    TkWindow *winPtr,
    XEvent *eventPtr,
    Tcl_DString *dsPtr)
{
    const char* storedText;
    TkWindow *toplevel = winPtr;
    while (!Tk_IsTopLevel(toplevel)) {
        toplevel = (TkWindow *) Tk_Parent(toplevel);
    }
    Tcl_DStringInit(dsPtr);

    /* Never produce %A when Control is held (except AltGr) */
    if (eventPtr->type == KeyPress) {
        unsigned int st = eventPtr->xkey.state;
        int isAltGr = (st & Mod5Mask) || ((st & ControlMask) && (st & Mod1Mask));
        if ((st & ControlMask) && !isAltGr) {
            TkWaylandClearStoredText(toplevel);
            return Tcl_DStringValue(dsPtr);
        }
    }

    storedText = TkWaylandGetStoredText(toplevel);

    if (storedText != NULL && *storedText != '\0') {
        /* Extra defense: storedText is single control char -> drop. */
        if (storedText[0] && !storedText[1] && (unsigned char)storedText[0] < 32) {
            unsigned char c = (unsigned char)storedText[0];
            if (c != '\r' && c != '\t' && c != '\n') {
                TkWaylandClearStoredText(toplevel);
                return Tcl_DStringValue(dsPtr);
            }
        }
        Tcl_DStringAppend(dsPtr, storedText, TCL_INDEX_NONE);
        TkWaylandClearStoredText(toplevel);
        return Tcl_DStringValue(dsPtr);
    }

    if (eventPtr->type == KeyPress) {
        unsigned int kc = eventPtr->xkey.keycode;
        /* Synthetic from [event generate] or IME. */
        if (kc >= SYNTHETIC_KEYCODE_BASE) {
            KeySym ks = (KeySym)(kc - SYNTHETIC_KEYCODE_BASE);
            if (ks == XK_Return || ks == XK_KP_Enter) {
                Tcl_DStringAppend(dsPtr, "\r", 1);
            } else if (ks == XK_Tab || ks == XK_KP_Tab) {
                Tcl_DStringAppend(dsPtr, "\t", 1);
            } else if (ks == XK_BackSpace || ks == XK_Delete || ks == XK_Escape) {
                /* %A empty. */
            } else {
                char buf[64];
                int n = xkb_keysym_to_utf8(ks, buf, sizeof(buf));
                if (n > 0) {
                    if (buf[n-1] == '\0') n--;
                    if (n > 0) Tcl_DStringAppend(dsPtr, buf, n);
                }
            }
            TkWaylandClearStoredText(toplevel);
            return Tcl_DStringValue(dsPtr);
        }
        /* Also handle synthetic where keycode is small keysym (legacy). */
        if (eventPtr->xkey.send_event) {
            KeySym ks = TkpGetKeySym(NULL, eventPtr);
            if (ks == XK_Return || ks == XK_KP_Enter) {
                Tcl_DStringAppend(dsPtr, "\r", 1);
            } else if (ks == XK_Tab || ks == XK_KP_Tab) {
                Tcl_DStringAppend(dsPtr, "\t", 1);
            } else if (ks == XK_BackSpace || ks == XK_Delete || ks == XK_Escape) {
            } else {
                char buf[64];
                int n = xkb_keysym_to_utf8(ks, buf, sizeof(buf));
                if (n > 0) {
                    if (buf[n-1] == '\0') n--;
                    if (n > 0) Tcl_DStringAppend(dsPtr, buf, n);
                } else if (ks >= 32 && ks < 127) {
                    char c = (char)ks;
                    Tcl_DStringAppend(dsPtr, &c, 1);
                }
            }
            TkWaylandClearStoredText(toplevel);
            return Tcl_DStringValue(dsPtr);
        }
        if (xkbState.state) {
            char buf[64];
            int n = xkb_state_key_get_utf8(xkbState.state,
                        (xkb_keycode_t)(eventPtr->xkey.keycode + 8), buf, sizeof(buf));
            if (n > 0) {
                if (!(n == 1 && (unsigned char)buf[0] < 32 && buf[0] != '\r' && buf[0] != '\t' && buf[0] != '\n')) {
                    Tcl_DStringAppend(dsPtr, buf, n);
                }
            }
        }
    }
    TkWaylandClearStoredText(toplevel);
    return Tcl_DStringValue(dsPtr);
}

/*
 * ----------------------------------------------------------------------------
 * TkpGetKeySym --
 *
 *         Called in tkBind.c to generate a value for the %K field in a Tk
 *         <Key> event.
 *
 * Results:
 *         Returns a keysym.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

KeySym
TkpGetKeySym(
    TkDisplay *dispPtr,
    XEvent *eventPtr)
{
    unsigned int sc = eventPtr->xkey.keycode;

    /*
     * As on X11, (re)compute the keymap information used by the bindings,
     * such as the keycodes of the modifier keys.
     */
    if (dispPtr != NULL && dispPtr->bindInfoStale) {
	TkpInitKeymapInfo(dispPtr);
    }
    if (sc >= SYNTHETIC_KEYCODE_BASE) {
        return (KeySym)(sc - SYNTHETIC_KEYCODE_BASE);
    }
    /* Synthetic stored as small keysym with send_event. */
    if (eventPtr->xkey.send_event) {
        if (sc >= 32 && sc < 0x1000000) {
            return (KeySym)sc;
        }
        /* For truncated Return etc, low byte 13 is CR, map to Return. */
        if (sc == 13) return XK_Return;
        if (sc == 9) return XK_Tab;
        if (sc == 8) return XK_BackSpace;
        if (sc == 127) return XK_Delete;
    }
    return TkWaylandGetKeysymFromScancode(sc);
}

/*
 * Upper bound on the number of entries kept in dispPtr->modKeyCodes.
 */
#define MAX_MOD_KEYCODES 64

/*
 * ----------------------------------------------------------------------------
 * IsModifierKeysym --
 *
 *         Report whether a keysym belongs to a modifier key (Shift, Control,
 *         Alt, Meta, Super, Hyper, the lock keys, Mode_switch and
 *         ISO_Level3_Shift).
 *
 * Results:
 *         1 if the keysym is a modifier keysym, 0 otherwise.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

static int
IsModifierKeysym(
    KeySym ks)
{
    return (ks >= XK_Shift_L && ks <= XK_Hyper_R)	/* 0xFFE1 - 0xFFEE */
	    || ks == XK_Mode_switch
	    || ks == XK_Num_Lock
	    || ks == 0xFE03;				/* ISO_Level3_Shift */
}

/*
 * ----------------------------------------------------------------------------
 * AddModKeyCode --
 *
 *         Append a keycode to dispPtr->modKeyCodes unless it is already
 *         present or the array is full.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         May modify dispPtr->modKeyCodes and dispPtr->numModKeyCodes.
 * ----------------------------------------------------------------------------
 */

static void
AddModKeyCode(
    TkDisplay *dispPtr,
    KeyCode kc)
{
    Tcl_Size i;

    for (i = 0; i < dispPtr->numModKeyCodes; i++) {
	if (dispPtr->modKeyCodes[i] == kc) {
	    return;
	}
    }
    if (dispPtr->numModKeyCodes < MAX_MOD_KEYCODES) {
	dispPtr->modKeyCodes[dispPtr->numModKeyCodes++] = kc;
    }
}

/*
 * Standard evdev scancodes of the modifier keys, used when no XKB keymap is
 * loaded.
 */

static const struct {
    KeySym keysym;
    unsigned char scancode;
} evdevModifiers[] = {
    {XK_Control_L, 29}, {XK_Control_R, 97},
    {XK_Shift_L, 42}, {XK_Shift_R, 54},
    {XK_Alt_L, 56}, {XK_Alt_R, 100}, {0xFE03, 100},	/* ISO_Level3_Shift */
    {XK_Super_L, 125}, {XK_Super_R, 126},
    {XK_Caps_Lock, 58}, {XK_Num_Lock, 69}
};

/*
 * ----------------------------------------------------------------------------
 * ModifierScancode --
 *
 *         Find the scancode of the physical key of a modifier keysym.
 *
 *         Tk recognizes modifier-key events by their keycode, and
 *         dispPtr->modKeyCodes is an array of KeyCode, which is only 8 bits
 *         wide in the X11 headers used by this port.  The synthetic keycodes
 *         do not fit in it, so [event generate] of a modifier key uses the
 *         keycode of the physical key instead, as on X11.
 *
 * Results:
 *         The scancode, or 0 if there is no such key.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

static unsigned int
ModifierScancode(
    KeySym keysym)
{
    size_t i;

    if (xkbState.keymap) {
	xkb_keycode_t lo = xkb_keymap_min_keycode(xkbState.keymap);
	xkb_keycode_t hi = xkb_keymap_max_keycode(xkbState.keymap);

	for (xkb_keycode_t kc = lo; kc <= hi && kc < 256 + 8; kc++) {
	    const xkb_keysym_t *syms;

	    if (kc >= 8
		    && xkb_keymap_num_layouts_for_key(xkbState.keymap, kc) > 0
		    && xkb_keymap_key_get_syms_by_level(xkbState.keymap, kc,
			    0, 0, &syms) > 0
		    && syms[0] == (xkb_keysym_t) keysym) {
		return kc - 8;
	    }
	}
	return 0;
    }
    for (i = 0; i < sizeof(evdevModifiers) / sizeof(evdevModifiers[0]); i++) {
	if (evdevModifiers[i].keysym == keysym) {
	    return evdevModifiers[i].scancode;
	}
    }
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * TkpSetKeycodeAndState --
 *
 *         Given a keysym and an XEvent, set the keycode and modifier state
 *         fields of the event.  This is used by the [event generate] command.
 *
 *         The keycode is a synthetic one that encodes the keysym directly, so
 *         it round-trips exactly through TkpGetKeySym.  The modifier state
 *         already parsed from the pattern (<Control-c>, <Alt-z>, ...) is
 *         preserved.  When an XKB keymap is loaded, the keymap is scanned to
 *         add ShiftMask or Mod5Mask for keysyms that live on a higher level:
 *
 *           level 0  -> no modifier
 *           level 1  -> ShiftMask
 *           level >= 2 -> Mod5Mask (AltGr)
 *
 *         Modifier keysyms themselves (Control_L, Shift_L, ...) do NOT alter
 *         any global modifier state.  As on X11, [event generate] only injects
 *         an event into Tk; it never changes the state of the input device.
 *         Tk's binding code recognizes such events as modifier-key events
 *         through dispPtr->modKeyCodes (see TkpInitKeymapInfo), which contains
 *         the synthetic keycodes used here.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Modifies eventPtr->xkey.keycode and eventPtr->xkey.state.
 * ----------------------------------------------------------------------------
 */

void
TkpSetKeycodeAndState(
    TCL_UNUSED(Tk_Window),
    KeySym keysym,
    XEvent *eventPtr)
{
    /* Preserve state from pattern like <Alt-z> / <Control-c>.
     * The caller (tkEvent.c) has already parsed the modifier from the
     * pattern string into eventPtr->state.  Don't clear it. */
    unsigned int existingState = eventPtr->xkey.state;

    /* For synthetic [event generate], store keysym using SYNTHETIC base
     * so it roundtrips exactly, preserving case and large keysyms like Return.
     * This is what the IME path already does. */
    eventPtr->xkey.keycode = SYNTHETIC_KEYCODE(keysym);
    eventPtr->xkey.state = existingState;

    /* A modifier key event carries just the state parsed from the pattern. */
    if (IsModifierKeysym(keysym)) {
	unsigned int scancode = ModifierScancode(keysym);

	if (scancode != 0) {
	    eventPtr->xkey.keycode = scancode;
	}
	return;
    }

    /* Try to also set Shift/Mod5 for completeness when an XKB map exists,
     * so bindings that check state still work, but keep the synthetic base
     * and preserve any Control/Alt state already parsed from <Control-c> etc. */
    if (xkbState.keymap) {
        xkb_keycode_t min_kc = xkb_keymap_min_keycode(xkbState.keymap);
        xkb_keycode_t max_kc = xkb_keymap_max_keycode(xkbState.keymap);
        for (xkb_keycode_t kc = min_kc; kc <= max_kc; kc++) {
            xkb_layout_index_t num_layouts = xkb_keymap_num_layouts_for_key(xkbState.keymap, kc);
            for (xkb_layout_index_t layout = 0; layout < num_layouts; layout++) {
                xkb_level_index_t num_levels = xkb_keymap_num_levels_for_key(xkbState.keymap, kc, layout);
                for (xkb_level_index_t level = 0; level < num_levels; level++) {
                    const xkb_keysym_t *syms;
                    int n = xkb_keymap_key_get_syms_by_level(xkbState.keymap, kc, layout, level, &syms);
                    for (int i=0;i<n;i++) {
                        if (syms[i] == (xkb_keysym_t)keysym) {
                            if (level == 1) eventPtr->xkey.state |= ShiftMask;
                            else if (level >= 2) eventPtr->xkey.state |= Mod5Mask;
                            /* Preserve Control/Alt/etc that were parsed. */
                            eventPtr->xkey.state |= (existingState & (ControlMask|Mod1Mask|Mod4Mask));
                            return;
                        }
                    }
                }
            }
        }
    }
    /* If not found in the keymap, keep existingState (important for <Control-c>). */
    eventPtr->xkey.state = existingState;
}

/*
 * ----------------------------------------------------------------------------
 * TkpInitKeymapInfo --
 *
 *         This procedure is invoked to scan keymap information to recompute
 *         values that are important for binding, such as determining which
 *         modifier is associated with "mode switch".
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Keymap-related information in dispPtr is updated.
 * ----------------------------------------------------------------------------
 */

void
TkpInitKeymapInfo(TkDisplay *dispPtr)
{
    dispPtr->bindInfoStale = 0;

    /*
     * Set up default modifier masks for Wayland/GLFW.  These correspond to the
     * standard X11 modifier assignments.
     */
    dispPtr->modeModMask = Mod5Mask;   /* AltGr / Mode_switch. */
    dispPtr->altModMask  = Mod1Mask;   /* Alt. */
    dispPtr->metaModMask = Mod4Mask;   /* Super/Windows key. */

    /*
     * Lock modifiers are platform-independent.
     */
    dispPtr->lockUsage = LU_CAPS;

    /*
     * Build the array of keycodes of all modifier keys.  tkBind.c uses it to
     * ignore modifier-key events that are interlaced between the parts of a
     * pattern sequence (bug [16ef161925]) and to avoid resetting the
     * button repeat counters when a modifier key is pressed between clicks.
     */
    if (dispPtr->modKeyCodes != NULL) {
	Tcl_Free(dispPtr->modKeyCodes);
    }
    dispPtr->modKeyCodes = (KeyCode *)
	    Tcl_Alloc(MAX_MOD_KEYCODES * sizeof(KeyCode));
    dispPtr->numModKeyCodes = 0;

    /*
     * [event generate] of a modifier key uses the keycode of its physical
     * key (see ModifierScancode), since the synthetic keycodes do not fit
     * in KeyCode.
     */

    /*
     * Physical keys.  Real key events carry the evdev scancode as keycode
     * (see TkWaylandGetKeysymFromScancode, which adds 8 for xkbcommon).
     */
    if (xkbState.keymap) {
	xkb_keycode_t lo = xkb_keymap_min_keycode(xkbState.keymap);
	xkb_keycode_t hi = xkb_keymap_max_keycode(xkbState.keymap);

	for (xkb_keycode_t kc = lo; kc <= hi; kc++) {
	    const xkb_keysym_t *syms;

	    if (xkb_keymap_num_layouts_for_key(xkbState.keymap, kc) > 0
		    && xkb_keymap_key_get_syms_by_level(xkbState.keymap, kc,
			    0, 0, &syms) > 0
		    && IsModifierKeysym(syms[0])) {
		AddModKeyCode(dispPtr, (KeyCode)(kc - 8));
	    }
	}
    } else {
	/* Keymap not loaded yet: standard evdev modifier scancodes. */
	for (size_t i = 0;
		i < sizeof(evdevModifiers) / sizeof(evdevModifiers[0]); i++) {
	    AddModKeyCode(dispPtr, evdevModifiers[i].scancode);
	}
    }
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandGetKeysymFromScancode --
 *
 *         Convert a keyboard scancode (evdev code) into an X11 keysym using
 *         the current XKB state.  If the scancode is a synthetic IME keycode,
 *         the Unicode keysym is extracted directly.
 *
 * Results:
 *         Returns the keysym, or NoSymbol if no XKB state is available.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

KeySym
TkWaylandGetKeysymFromScancode(
    int scancode)
{

    /* Synthetic keycode generated by IME commit/preedit. */
    if ((unsigned int) scancode >= SYNTHETIC_KEYCODE_BASE) {
        return (KeySym)(scancode - SYNTHETIC_KEYCODE_BASE);
    }

    if (xkbState.state) {
        /*
         * The scancode is a kernel ev_code, but xkbcommon expects an X11
         * keycode, which is the scancode offset by 8.
         */
        return (KeySym) xkb_state_key_get_one_sym(xkbState.state,
                                                  scancode + 8);
    } else {
	/* No keymap: the modifier keys used by [event generate]. */
	for (size_t i = 0;
		i < sizeof(evdevModifiers) / sizeof(evdevModifiers[0]); i++) {
	    if (evdevModifiers[i].scancode == scancode) {
		return evdevModifiers[i].keysym;
	    }
	}
        return NoSymbol;
    }
}

/*
 * ----------------------------------------------------------------------------
 * XStringToKeysym --
 *
 *	Converts a human-readable keysym string name (e.g., "Right", "Return")
 *	into its corresponding X11/XKB KeySym numeric identifier.
 *
 * Results:
 *	The resolved KeySym value, or NoSymbol (0) if the string name is
 *	unrecognized or cannot be matched.
 *
 * Side effects:
 *	None.
 * ----------------------------------------------------------------------------
 */

KeySym
XStringToKeysym(_Xconst char *string)
{
    if (string == NULL || *string == '\0') {
        return NoSymbol;
    }

    /*
     * Use xkbcommon's native utility to look up the keysym from its name string.
     * XKB_KEYSYM_NO_FLAGS ensures a strict, standard lookup matching standard names.
     */
    xkb_keysym_t sym = xkb_keysym_from_name(string, XKB_KEYSYM_NO_FLAGS);

    if (sym == XKB_KEYCODE_INVALID) {
        /*
         * Fallback check: If the case-sensitive exact lookup fails, some legacy
         * Tk scripts capitalize keysyms loosely.  We can explicitly catch "Right"
         * if needed, but xkb_keysym_from_name is generally fully compliant with
         * standard X11 keysym string specifications.
         */
        return NoSymbol;
    }

    return (KeySym) sym;
}

/*
 * ----------------------------------------------------------------------------
 * XKeysymToString --
 *
 *         Convert a KeySym value to its string name.
 *
 *         NOTE: This stub is only correct when REDO_KEYSYM_LOOKUP is defined
 *         in the build.  See comment in XStringToKeysym above.
 *
 * Results:
 *         Always returns NULL.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

char *
XKeysymToString(KeySym keysym)
{
    return NULL;
}

/*
 * ----------------------------------------------------------------------------
 * InitializeXKB --
 *
 *         Initialize the XKB context, keymap, compose table, and state.
 *
 * Results:
 *         Returns 1 on success, 0 on failure.
 *
 * Side effects:
 *         Allocates global XKB resources.
 * ----------------------------------------------------------------------------
 */

static bool
InitializeXKB(void)
{
    const char *locale;

    /* Create an XKB context. */
    xkbState.context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!xkbState.context) {
        return false;
    }

    /* Obtain the locale for compose sequences. */
    locale = getenv("LC_ALL");
    if (!locale) locale = getenv("LC_CTYPE");
    if (!locale) locale = getenv("LANG");
    if (!locale) locale = "C";

    /* Create a compose table. */
    xkbState.compose_table = xkb_compose_table_new_from_locale(
            xkbState.context, locale, XKB_COMPOSE_COMPILE_NO_FLAGS);

    if (xkbState.compose_table) {
        xkbState.compose_state = xkb_compose_state_new(
                xkbState.compose_table, XKB_COMPOSE_STATE_NO_FLAGS);
    }

    /* Compile a keymap. */
	struct xkb_rule_names names = {
	    .rules = "evdev",
	    .model = "pc105",
	    .layout = NULL,     /* use compositor layout */
	    .variant = NULL,
	    .options = NULL
	};


    xkbState.keymap = xkb_keymap_new_from_names(xkbState.context,
                          &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!xkbState.keymap) {
        return false;
    }

    /* Create the XKB state object. */
    xkbState.state = xkb_state_new(xkbState.keymap);
    if (!xkbState.state) {
        return false;
    }

    return true;
}

/*
 * ----------------------------------------------------------------------------
 * CleanupXKB --
 *
 *         Free all XKB resources.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         The global XKB state is reset to NULL.
 * ----------------------------------------------------------------------------
 */

static void
CleanupXKB(void)
{
    if (xkbState.compose_state) {
        xkb_compose_state_unref(xkbState.compose_state);
        xkbState.compose_state = NULL;
    }
    if (xkbState.compose_table) {
        xkb_compose_table_unref(xkbState.compose_table);
        xkbState.compose_table = NULL;
    }
    if (xkbState.state) {
        xkb_state_unref(xkbState.state);
        xkbState.state = NULL;
    }
    if (xkbState.keymap) {
        xkb_keymap_unref(xkbState.keymap);
        xkbState.keymap = NULL;
    }
    if (xkbState.context) {
        xkb_context_unref(xkbState.context);
        xkbState.context = NULL;
    }
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandKeyInit --
 *
 *         Initialize the Wayland keyboard subsystem, including XKB and IME
 *         (IBus) integration.
 *
 *         IBus initialization is treated as optional: if the IBus daemon is
 *         not running (common for non-CJK users), the keyboard still functions
 *         correctly via XKB alone.
 *
 * Results:
 *         Returns true on success, false on failure (XKB failure only).
 *
 * Side effects:
 *         Creates the XKB context and attempts to start the IBus D-Bus
 *         connection.
 * ----------------------------------------------------------------------------
 */

bool
TkWaylandKeyInit(void)
{
    if (!InitializeXKB()) {
        DEBUG_LOG("TkWaylandKeyInit: failed to initialize xkb.");
        return false;
    }
    TkMainInfo *info = TkGetMainInfoList();
    /* IBus failure is non-fatal; keyboard works without it. */
    TkWaylandIbus_Init(info->interp);
    return true;
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandKeyCleanup --
 *
 *         Clean up all Wayland keyboard resources, including XKB.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Frees the XKB state, keymap, and context.
 * ----------------------------------------------------------------------------
 */

void
TkWaylandKeyCleanup() {
    CleanupXKB();
}

/*
 * Input Method Editor implementation.
 *
 * This implementation is necessary because GLFW does not provide any built-in
 * support for IME despite requests dating back many years.  We use sd-bus to
 * connect to the IBus IME daemon.  IBus was chosen because it is widely used,
 * and the other primary IME library, Fcitx, provides a compatibility interface
 * for IBus.  IBus provides the UI (candidate windows, preëdit) and creates a
 * context for each Tk toplevel, then forwards committed text to the focused
 * text widget via a Tcl command.
 *
 * We use the direct D-Bus connection rather than the Wayland text-input
 * protocols because those would require managing a separate Wayland surface
 * with GLFW, which is complex and fragile.
 *
 * IBus D-Bus signal signatures (real wire format):
 *
 *   CommitText        (v)   – IBus.Text variant containing the committed string
 *   UpdatePreeditText (vub) – IBus.Text variant, uint32 cursor, bool visible
 *   HidePreeditText   ()    – hide the preedit (no arguments)
 *   ShowPreeditText   ()    – show the preedit (no arguments)
 *
 * Note: the signal is named "UpdatePreeditText" (not "UpdatePreedit").
 * Older documentation and some examples use the shorter name but modern
 * IBus engines (including Mozc and iBus-libpinyin) emit the full name.
 *
 * IBus.Text is a D-Bus struct: (sa{sv}sv) — (name, attachments, text,
 * attributes).  We unpack only the plain text string for simplicity.
 */


 /* IBus D-Bus constants. */

#define IBUS_SERVICE          "org.freedesktop.IBus"
#define IBUS_PATH             "/org/freedesktop/IBus"
#define IBUS_INTERFACE        "org.freedesktop.IBus"
#define IBUS_IC_INTERFACE     "org.freedesktop.IBus.InputContext"

/* IBus signal names. */
#define IBUS_SIGNAL_COMMIT_TEXT      "CommitText"
#define IBUS_SIGNAL_UPDATE_PREEDIT   "UpdatePreeditText"
#define IBUS_SIGNAL_HIDE_PREEDIT     "HidePreeditText"
#define IBUS_SIGNAL_SHOW_PREEDIT     "ShowPreeditText"

/* Bitmask identifiers defined by the IBus wire specification. */
#define IBUS_CAP_PREEDIT_TEXT   (1u << 0)
#define IBUS_CAP_AUXILIARY_TEXT (1u << 1)
#define IBUS_CAP_LOOKUP_TABLE   (1u << 2)
#define IBUS_CAP_FOCUS          (1u << 3)


/* Per-window IBus context structure. */

typedef struct IbusContext {
    Tk_Window tkwin;            /* Tk toplevel this context belongs to. */
    Tk_Window focusedWidget;    /* Sub-widget currently holding keyboard focus.
                                 * Set by TkWaylandIbusFocusIn, cleared on
                                 * FocusOut.  Used by signal handlers instead
                                 * of dispPtr->focusPtr, which is unreliable on
                                 * Wayland. */
    char *obj_path;             /* D-Bus object path of the IBus input context. */
    sd_bus_slot *signal_slot;   /* Slot for CommitText signal subscription. */
    sd_bus_slot *preedit_slot;  /* Slot for UpdatePreeditText signal subscription. */
    sd_bus_slot *hide_slot;     /* Slot for HidePreeditText signal subscription. */
    sd_bus_slot *show_slot;     /* Slot for ShowPreeditText signal subscription. */
    Tcl_Interp *interp;         /* Tcl interpreter (for callbacks). */
    int enabled;                /* Whether IME is active for this window. */
    int composing;              /* Non-zero while IBus owns an active composition.
                                 * Set on UpdatePreeditText/ShowPreeditText,
                                 * cleared on CommitText/HidePreeditText.
                                 * Used by the GLFW char callback to suppress
                                 * raw latin input during IME composition. */
    int destroyed;              /* Set to 1 when the Tk window has been
                                 * destroyed; guards signal handlers against
                                 * using a stale tkwin pointer. */
    char *preeditText;          /* Current preedit/composing text (owned). */
    int caretSent;              /* Non-zero once a cursor rectangle has been
                                 * sent to IBus for this context. */
    int caretX, caretY;         /* Last surface-relative caret position sent. */
    int caretHeight;            /* Last caret height sent. */
    struct IbusContext *next;   /* Linked list pointer. */
} IbusContext;

/*
 * Last caret reported by Tk_SetCaretPos while no IBus context existed for
 * its toplevel (the widget typically reports the caret before the context is
 * created).  Replayed when the context is created or gains focus.  The
 * toplevel pointer is only compared, never dereferenced.
 */
static struct {
    Tk_Window top;
    int x, y, height;
    int valid;
} pendingCaret = {NULL, 0, 0, 0, 0};

/* Global IBus state. */
sd_bus *ibus_bus = NULL;

/*
 * IBus does not always answer promptly, and a synchronous call blocks the
 * event loop of Tk (under GNOME, for up to the default timeout of 25 s on
 * every focus change).  Calls whose reply is not needed are therefore sent
 * without waiting for it, and the calls whose reply is needed wait at most
 * IBUS_CALL_TIMEOUT microseconds.
 */
#define IBUS_CALL_TIMEOUT 500000
IbusContext *all_contexts = NULL;

/*
 * Re-entrancy guard for sd_bus_process.  Set to 1 while
 * IbusProcessKeyEvent is draining the bus synchronously so that
 * IbusBusHandler (the Tcl file handler) does not call sd_bus_process
 * concurrently on the same bus object.
 */
static int ibus_draining = 0;

/*
 * ----------------------------------------------------------------------------
 * FindContext --
 *
 *         Find the IBus context associated with a given Tk window.
 *
 * Results:
 *         Returns a pointer to the IbusContext structure, or NULL if no
 *         context exists for the window.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

static IbusContext *
FindContext(Tk_Window tkwin)
{
    IbusContext *ctx = all_contexts;
    while (ctx) {
        if (ctx->tkwin == tkwin)
            return ctx;
        ctx = ctx->next;
    }
    return NULL;
}

/*
 * ----------------------------------------------------------------------------
 * IbusWidgetEventProc --
 *
 *         StructureNotify event handler installed on every Tk window whose
 *         pointer is stored in an IbusContext.  On DestroyNotify (delivered
 *         while the TkWindow is still valid) it clears any focusedWidget
 *         reference to the dying window in every context, then removes the
 *         context of the toplevel if the window is one.  The clientData is
 *         the window itself, never a context, so the handler remains safe
 *         even if the context was freed earlier.  Tk_CreateEventHandler is a
 *         no-op when the same proc/clientData pair is already registered.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Clears dangling focusedWidget pointers and may destroy an
 *         IbusContext via RemoveIbusContext.
 * ----------------------------------------------------------------------------
 */
static void
IbusWidgetEventProc(
    void *clientData,
    XEvent *eventPtr)
{
    Tk_Window w = (Tk_Window) clientData;
    IbusContext *ctx;

    if (eventPtr->type != DestroyNotify) {
        return;
    }
    for (ctx = all_contexts; ctx != NULL; ctx = ctx->next) {
        if (ctx->focusedWidget == w) {
            ctx->focusedWidget = NULL;
        }
    }

    /* A no-op unless w is a toplevel that has a context. */
    RemoveIbusContext(w);
}

/*
 * ----------------------------------------------------------------------------
 * IbusWatchWindow --
 *
 *         Registers IbusWidgetEventProc as a StructureNotify handler on the
 *         given window so that stored pointers to it can be cleared when it
 *         is destroyed.  Windows that are NULL or already marked
 *         TK_ALREADY_DEAD are ignored.  Repeated calls for the same window
 *         are harmless because Tk_CreateEventHandler ignores a handler that
 *         is already registered with the same proc and clientData.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         May add an event handler to the window's handler list.
 * ----------------------------------------------------------------------------
 */

static void
IbusWatchWindow(
    Tk_Window w)
{
    if (w != NULL && !(((TkWindow *) w)->flags & TK_ALREADY_DEAD)) {
        Tk_CreateEventHandler(w, StructureNotifyMask, IbusWidgetEventProc,
                (void *) w);
    }
}

/*
 * ----------------------------------------------------------------------------
 * IbusSetFocusedWidget --
 *
 *         Records w as the focused widget of the given context and arranges
 *         for that reference to be cleared automatically if the window is
 *         destroyed.  A window that is NULL or already marked
 *         TK_ALREADY_DEAD is stored as NULL so that no dangling pointer is
 *         kept.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Updates ctx->focusedWidget and may register a StructureNotify
 *         handler on w via IbusWatchWindow.
 * ----------------------------------------------------------------------------
 */

static void
IbusSetFocusedWidget(
    IbusContext *ctx,
    Tk_Window w)
{
    if (w != NULL && (((TkWindow *) w)->flags & TK_ALREADY_DEAD)) {
        w = NULL;
    }
    ctx->focusedWidget = w;
    IbusWatchWindow(w);
}

/*
 * ----------------------------------------------------------------------------
 * IbusReadTextFromVariant --
 *
 *	Helper to safely unpack an IBusText object wrapped inside a
 *	D-Bus variant container.  Dynamically inspects the signature to
 *	handle protocol variations safely across different IBus versions.
 *
 * Results:
 *	0 on success, negative error code on failure.
 *
 * Side effects:
 *	Moves message container cursor; sets text_out to point inside
 *	the message buffer.
 * ----------------------------------------------------------------------------
 */

static int
IbusReadTextFromVariant(
    sd_bus_message *m,
    const char **text_out)
{
    int r;
    char type;
    const char *contents = NULL;
    const char *objtype = NULL;

    *text_out = NULL;

    /* Expect a variant. */
    r = sd_bus_message_peek_type(m, &type, &contents);
    DEBUG_LOG("IbusReadTextFromVariant(peek): r=%d type='%c' contents='%s'",
            r,
            type,
            contents ? contents : "(null)");

    if (r < 0) {
        return r;
    }

    if (type != SD_BUS_TYPE_VARIANT) {
        DEBUG_LOG("IbusReadTextFromVariant(peek): Expected VARIANT, got '%c'",
		  type);
        return -EINVAL;
    }

    /* Enter variant. */
    r = sd_bus_message_enter_container(
            m,
            SD_BUS_TYPE_VARIANT,
            contents);
    DEBUG_LOG("IbusReadTextFromVariant(enter variant): r=%d", r);

    if (r < 0) {
        return r;
    }

    /* See what's actually inside. */
    r = sd_bus_message_peek_type(m, &type, &contents);
    DEBUG_LOG("IbusReadTextFromVariant(inside variant): "
	      "r=%d type='%c' contents='%s'",
	      r,
	      type,
	      contents ? contents : "(null)");

    if (r < 0) {
        goto cleanup_variant;
    }

    if (type != SD_BUS_TYPE_STRUCT) {
        DEBUG_LOG("IbusReadTextFromVariant(inside variant): "
                "Expected STRUCT inside variant, got '%c'",
                type);
        r = -EINVAL;
        goto cleanup_variant;
    }

    /* Enter struct. */
    r = sd_bus_message_enter_container(
            m,
            SD_BUS_TYPE_STRUCT,
            NULL);
    DEBUG_LOG("IbusReadTextFromVariant(enter struct): r=%d",
            r);

    if (r < 0) {
        goto cleanup_variant;
    }

    /* First field should be "IBusText". */
    r = sd_bus_message_read(m, "s", &objtype);
    DEBUG_LOG("IbusReadTextFromVariant(read object type): "
	      "r=%d value='%s'",
	      r,
	      objtype ? objtype : "(null)");

    if (r < 0) {
        goto cleanup_struct;
    }

    /* What comes next? */
    r = sd_bus_message_peek_type(m, &type, &contents);
    DEBUG_LOG("IbusReadTextFromVariant(after object type): "
            "r=%d type='%c' contents='%s'",
            r,
            type,
            contents ? contents : "(null)");

    if (r < 0) {
        goto cleanup_struct;
    }

    /*
     * Old IBus encodings typically have an a{sv}
     * attributes dictionary here.
     */
    if (type == SD_BUS_TYPE_ARRAY) {
	DEBUG_LOG("IbusReadTextFromVariant: "
		  "skipping array '%s'",
		  contents ? contents : "(null)");

        r = sd_bus_message_skip(m, "a{sv}");
	DEBUG_LOG("IbusReadTextFromVariant(skip array): r=%d", r);

        if (r < 0) {
            goto cleanup_struct;
        }
    }

    /* See what field follows. */
    r = sd_bus_message_peek_type(m, &type, &contents);
    DEBUG_LOG("IbusReadTextFromVariant(before text read): "
            "r=%d type='%c' contents='%s'",
            r,
            type,
            contents ? contents : "(null)");

    if (r < 0) {
        goto cleanup_struct;
    }

    /* Try to read UTF-8 text. */
    r = sd_bus_message_read(m, "s", text_out);
    DEBUG_LOG("IbusReadTextFromVariant(read text): r=%d text='%s'",
	      r, (r >= 0 && *text_out) ? *text_out : "(null)");

    /*
     * IBusText is (s a{sv} s v): the trailing variant holds the attribute
     * list.  sd_bus_message_exit_container() fails with -EBUSY while items
     * remain unread, which would leave the message cursor inside the struct
     * and make any later read of the signal's remaining arguments (cursor
     * position, visible flag) fail.  Skip whatever is left in the struct.
     */
    if (r >= 0) {
        int r2 = sd_bus_message_skip(m, NULL);

        /* The text is already read; a failed skip must not lose it. */
        DEBUG_LOG("IbusReadTextFromVariant(skip attrs): r=%d", r2);
        (void)r2;
    }

cleanup_struct:
    sd_bus_message_exit_container(m);

cleanup_variant:
    sd_bus_message_exit_container(m);

    return r;
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandSendUnicodeString --
 *
 *         Generate synthetic KeyPress events for committed or preedit text.
 *         Builds a complete XEvent.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Queues KeyPress events to the correct widget.
 * ----------------------------------------------------------------------------
 */

static void
TkWaylandSendUnicodeString(
    Tk_Window tkwin,
    const char *utf8_str)
{
    if (!utf8_str || !*utf8_str || !tkwin) {
        return;
    }
    /* Never send control chars via synthetic KeyPress. */
    if (utf8_str[0] && !utf8_str[1] && (unsigned char)utf8_str[0] < 32) {
        unsigned char c = (unsigned char)utf8_str[0];
        if (c != '\r' && c != '\t' && c != '\n') {
            return;
        }
    }

    /*
     * Stored text lives on the toplevel's privatePtr->pendingText and is
     * read by TkpGetString to populate %A in tkBind.c.  Walk up to find
     * the toplevel so we can set it before queuing the synthetic KeyPress.
     */
    TkWindow *topPtr = (TkWindow *)tkwin;
    while (topPtr && !Tk_IsTopLevel(topPtr)) {
        topPtr = (TkWindow *)Tk_Parent(topPtr);
    }
    if (!topPtr) return;

    Display *display = Tk_Display(tkwin);
    Window window = Tk_WindowId(tkwin);

    Tcl_Time now;
    Tcl_GetTime(&now);
    Time time = (Time)(now.sec * 1000 + now.usec / 1000);

    XEvent xEvent;
    memset(&xEvent, 0, sizeof(XEvent));

    xEvent.xany.display = display;
    xEvent.xany.window  = window;
    xEvent.xany.type    = KeyPress;

    xEvent.xkey.root        = XRootWindow(display, 0);
    xEvent.xkey.time        = time;
    xEvent.xkey.same_screen = True;
    xEvent.xkey.state       = 0;

    /* Add current modifiers from XKB if available. */
    if (xkbState.state && xkbState.keymap) {
        xkb_mod_mask_t mods = xkb_state_serialize_mods(xkbState.state,
                                XKB_STATE_MODS_DEPRESSED | XKB_STATE_MODS_LATCHED);
        if (mods & (1 << xkb_keymap_mod_get_index(xkbState.keymap, "Shift")))
            xEvent.xkey.state |= ShiftMask;
        if (mods & (1 << xkb_keymap_mod_get_index(xkbState.keymap, "Control")))
            xEvent.xkey.state |= ControlMask;
        if (mods & (1 << xkb_keymap_mod_get_index(xkbState.keymap, "Alt")))
            xEvent.xkey.state |= Mod1Mask;
        if (mods & (1 << xkb_keymap_mod_get_index(xkbState.keymap, "Mod5")))
            xEvent.xkey.state |= Mod5Mask;
    }

    /*
     * Store the entire committed string once and send a single synthetic
     * KeyPress to deliver it.  TkpGetString reads and clears pendingText
     * on the first call, so per-character queuing loses all characters
     * after the first.  A single event carrying the full string avoids
     * that: the widget's <<Key>> binding calls TkpGetString once and gets
     * the complete UTF-8 string.
     *
     * Codepoint 0 is used as the routing token — it is in the synthetic
     * range and will never match a real key binding.
     */
    TkWaylandSetStoredText(topPtr, utf8_str);
    xEvent.xkey.keycode = SYNTHETIC_KEYCODE(0);
    Tk_QueueWindowEvent(&xEvent, TCL_QUEUE_TAIL);
}

/*
 * ----------------------------------------------------------------------------
 * IbusTarget --
 *
 *         Return the window that should receive IME virtual events.  Key
 *         events are redirected to the focus window by Tk, but virtual events
 *         are not, so if focusedWidget is a toplevel the Entry/Text class
 *         bindings for <<TkStartIMEMarkedText>> etc. would never fire.
 *         Resolve the real focus window at signal time.
 *
 * Results:
 *         A Tk_Window; never NULL when ctx->tkwin is valid.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

static Tk_Window
IbusTarget(
    IbusContext *ctx)
{
    TkWindow *candidate = NULL;

    if (ctx->focusedWidget) {
        candidate = (TkWindow *)ctx->focusedWidget;
    } else if (ctx->tkwin) {
        candidate = (TkWindow *)ctx->tkwin;
    }

    if (candidate) {
        /* Guard against half-destroyed windows where Tk has cleared mainPtr/dispPtr. */
        if ((candidate->flags & TK_ALREADY_DEAD)
                || candidate->mainPtr == NULL
                || candidate->dispPtr == NULL) {
            /* If the dead window was the focused subwidget, try to fall back to toplevel */
            if (candidate == (TkWindow *)ctx->focusedWidget && ctx->tkwin) {
                TkWindow *top = (TkWindow *)ctx->tkwin;
                if (!(top->flags & TK_ALREADY_DEAD) && top->mainPtr != NULL
                        && top->dispPtr != NULL) {
                    /* Try focus win from toplevel */
                    TkWindow *f2 = TkGetFocusWin(top);
                    if (f2 && !(f2->flags & TK_ALREADY_DEAD)
                            && f2->mainPtr != NULL) {
                        return (Tk_Window)f2;
                    }
                    return ctx->tkwin;
                }
            }
            return NULL;
        }

        TkWindow *f = TkGetFocusWin(candidate);
        if (f && !(f->flags & TK_ALREADY_DEAD) && f->mainPtr != NULL
                && f->dispPtr != NULL) {
            return (Tk_Window)f;
        }
        return (Tk_Window)candidate;
    }

    if (ctx->tkwin) {
        TkWindow *t = (TkWindow *)ctx->tkwin;
        if (!(t->flags & TK_ALREADY_DEAD) && t->mainPtr != NULL
                && t->dispPtr != NULL) {
            return ctx->tkwin;
        }
    }
    return NULL;
}

/*
 * ----------------------------------------------------------------------------
 * OnCommitText --
 *
 *	    D-Bus signal handler for the IBus "CommitText" signal.  Called when
 *	    the IME has finished composing a text string and it should be
 *	    inserted into the focused widget.
 *
 *	    Wire signature: CommitText(v) where v contains an IBus.Text struct.
 *
 * Results:
 *	    Returns 0 on success, or a negative error code on failure.
 *
 * Side effects:
 *	    Queues key events and virtual events for the target sub-widget.
 * ----------------------------------------------------------------------------
 */

static int
OnCommitText(
    sd_bus_message *m,
    void *userdata,
    sd_bus_error *ret_error)
{
    IbusContext *ctx = (IbusContext *)userdata;
    const char *text = NULL;
    int r;

    DEBUG_LOG("OnCommitText:");

    /*
     * Guard against signals that arrive after the Tk window has been
     * destroyed.  RemoveIbusContext sets this flag before freeing, but
     * in-flight D-Bus messages may still call back here.
     */
    if (!ctx || ctx->destroyed) {
        return 0;
    }

    r = IbusReadTextFromVariant(m, &text);
    if (r < 0 || !text) {
        return 0;
    }

    /*
     * Use the focused sub-widget recorded at FocusIn time.  Do NOT
     * dereference dispPtr->focusPtr here: on Wayland that pointer is not
     * reliably kept in sync and may be stale, causing "not found in
     * dictionary" errors and segfaults.
     */
    Tk_Window focusWin = IbusTarget(ctx);

    if (!focusWin) {
        /* Target window destroyed while D-Bus message was in flight. */
        if (ctx->preeditText) {
            free(ctx->preeditText);
            ctx->preeditText = NULL;
        }
        ctx->composing = 0;
        return 0;
    }

    /*
     * Clear the marked/preedit region before inserting committed text, but
     * only if a preedit is actually showing: the Tcl-side mark is stale
     * otherwise and Clear could delete previously committed text.
     */
    if (ctx->preeditText) {
        Tk_SendVirtualEvent(focusWin, "TkClearIMEMarkedText", NULL);
    }

    if (*text) {
        TkWaylandSendUnicodeString(focusWin, text);
    }

    /* Composition is complete — clear preedit state and composing flag. */
    if (ctx->preeditText) {
        free(ctx->preeditText);
        ctx->preeditText = NULL;
    }
    ctx->composing = 0;

    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * OnUpdatePreedit --
 *
 *         D-Bus signal handler for the IBus "UpdatePreeditText" signal.
 *         Called when the IME preëdit string (the ongoing composition) changes.
 *
 *         Wire signature: UpdatePreeditText(v, u, b)
 *           v – IBus.Text variant (the preëdit string)
 *           u – uint32 cursor position within the preëdit
 *           b – bool visible
 *
 *         The preëdit is displayed using the standard Tk virtual events:
 *           <<TkStartIMEMarkedText>>, <<TkEndIMEMarkedText>>, and
 *           <<TkClearIMEMarkedText>>.  The preëdit text itself is inserted
 *         as synthetic key events (just like committed text) but between the
 *         start and end markers, causing the Tk bindings to underline or
 *         select the marked region.
 *
 * Results:
 *         Returns 0 on success, or a negative error code on failure.
 *
 * Side effects:
 *         Sends virtual events and synthetic key events.
 *         Sets ctx->composing = 1 while composition is active.
 * ----------------------------------------------------------------------------
 */

static int
OnUpdatePreedit(
    sd_bus_message *m,
    void *userdata,
    sd_bus_error *ret_error)
{
    IbusContext *ctx = (IbusContext *)userdata;
    const char *text = NULL;
    uint32_t cursor_pos = 0;
    int32_t visible = 0;
    int r;

    DEBUG_LOG("OnUpdatePreedit:");

    /* Guard against post-destruction callbacks (see OnCommitText). */
    if (!ctx || ctx->destroyed) {
        return 0;
    }

    r = IbusReadTextFromVariant(m, &text);
    if (r < 0) {
        return 0;
    }

    r = sd_bus_message_read(m, "ub", &cursor_pos, &visible);
    if (r < 0) {
        return 0;
    }

    /*
     * Use the widget recorded at FocusIn time, not dispPtr->focusPtr.
     * See OnCommitText for rationale.
     */
    Tk_Window focusWin = IbusTarget(ctx);

    if (!focusWin) {
        if (ctx->preeditText) {
            free(ctx->preeditText);
            ctx->preeditText = NULL;
        }
        ctx->composing = 0;
        return 0;
    }

    DEBUG_LOG("OnUpdatePreedit: target=%s text='%s' cursor=%u visible=%d",
              Tk_PathName(focusWin), text ? text : "(null)",
              cursor_pos, visible);

    /* Clear the previous marked region, if there is one. */
    if (ctx->preeditText) {
        Tk_SendVirtualEvent(focusWin, "TkClearIMEMarkedText", NULL);
    }

    if (!visible || !text || !*text) {
        if (ctx->preeditText) {
            free(ctx->preeditText);
            ctx->preeditText = NULL;
        }
        ctx->composing = 0;
        return 0;
    }

    /* Update stored preedit text and mark composition as active. */
    if (ctx->preeditText) {
        free(ctx->preeditText);
    }
    ctx->preeditText = strdup(text);
    ctx->composing = 1;

    /* Show new preedit. */
    Tk_SendVirtualEvent(focusWin, "TkStartIMEMarkedText", NULL);
    TkWaylandSendUnicodeString(focusWin, text);
    Tk_SendVirtualEvent(focusWin, "TkEndIMEMarkedText", NULL);

    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * OnHidePreeditText --
 *
 *         D-Bus signal handler for the IBus "HidePreeditText" signal.
 *         Called when the IME wants the preëdit to be hidden (e.g., after
 *         committing or cancelling composition).
 *
 *         Wire signature: HidePreeditText()  — no arguments.
 *
 * Results:
 *         Returns 0.
 *
 * Side effects:
 *         Sends TkClearIMEMarkedText virtual event and clears composing state.
 * ----------------------------------------------------------------------------
 */

static int
OnHidePreeditText(
    sd_bus_message *m,
    void *userdata,
    sd_bus_error *ret_error)
{
    IbusContext *ctx = (IbusContext *)userdata;

    DEBUG_LOG("OnHidePreeditText:");

    if (!ctx || ctx->destroyed) {
        return 0;
    }

    if (ctx->preeditText) {
        Tk_Window focusWin = IbusTarget(ctx);
        if (focusWin) {
            Tk_SendVirtualEvent(focusWin, "TkClearIMEMarkedText", NULL);
        }
        free(ctx->preeditText);
        ctx->preeditText = NULL;
    }
    ctx->composing = 0;

    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * OnShowPreeditText --
 *
 *         D-Bus signal handler for the IBus "ShowPreeditText" signal.
 *         Called when the IME wants the preëdit to be shown.  The actual
 *         text arrives via a subsequent UpdatePreeditText signal; this
 *         signal is informational.  We only set the composing flag here so
 *         that the GLFW char callback suppresses raw input immediately.
 *
 *         Wire signature: ShowPreeditText()  — no arguments.
 *
 * Results:
 *         Returns 0.
 *
 * Side effects:
 *         Sets ctx->composing = 1.
 * ----------------------------------------------------------------------------
 */

static int
OnShowPreeditText(
    sd_bus_message *m,
    void *userdata,
    sd_bus_error *ret_error)
{
    IbusContext *ctx = (IbusContext *)userdata;

    DEBUG_LOG("OnShowPreeditText:");

    if (!ctx || ctx->destroyed) {
        return 0;
    }

    ctx->composing = 1;
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * FreeIbusContext --
 *
 *         Free all resources owned by an IbusContext.  Does not unlink it
 *         from the global list.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Unregisters signal slots and frees memory.
 * ----------------------------------------------------------------------------
 */

static void
FreeIbusContext(IbusContext *ctx)
{
    if (!ctx) return;

    if (ctx->preeditText) {
        free(ctx->preeditText);
        ctx->preeditText = NULL;
    }
    if (ctx->show_slot) {
        sd_bus_slot_unref(ctx->show_slot);
        ctx->show_slot = NULL;
    }
    if (ctx->hide_slot) {
        sd_bus_slot_unref(ctx->hide_slot);
        ctx->hide_slot = NULL;
    }
    if (ctx->preedit_slot) {
        sd_bus_slot_unref(ctx->preedit_slot);
        ctx->preedit_slot = NULL;
    }
    if (ctx->signal_slot) {
        sd_bus_slot_unref(ctx->signal_slot);
        ctx->signal_slot = NULL;
    }
    if (ctx->obj_path) {
        free(ctx->obj_path);
        ctx->obj_path = NULL;
    }
    Tcl_Free(ctx);
}

/*
 * ----------------------------------------------------------------------------
 * RemoveIbusContext --
 *
 *         Remove a context from the global list and free it.
 *         Called on window destruction.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

void
RemoveIbusContext(Tk_Window tkwin)
{
    IbusContext *ctx = all_contexts;
    IbusContext **prev = &all_contexts;

    while (ctx) {
        if (ctx->tkwin == tkwin) {
            *prev = ctx->next;

            /*
             * Mark the context destroyed before draining.  Any signals that
             * fire during the drain will see the flag and return immediately
             * without touching tkwin or focusedWidget.
             */
            ctx->destroyed = 1;
            ctx->focusedWidget = NULL;

            /*
             * Drain any signals already queued on the D-Bus file descriptor
             * so that their handlers run while ctx is still allocated.  This
             * prevents a use-after-free when a CommitText or UpdatePreedit
             * signal was buffered just before the window closed.
             */
            if (ibus_bus) {
                int n;
                do { n = sd_bus_process(ibus_bus, NULL); } while (n > 0);
            }

            FreeIbusContext(ctx);
            return;
        }
        prev = &ctx->next;
        ctx = ctx->next;
    }
}

/*
 * ----------------------------------------------------------------------------
 * IbusFocusIn --
 *
 *         Inform IBus that a toplevel window (or a widget inside it) has
 *         received keyboard focus.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Sends a FocusIn D-Bus call to the IBus input context.
 * ----------------------------------------------------------------------------
 */

static void IbusFocusIn(IbusContext *ctx)
{
    if (!ctx || !ibus_bus || !ctx->obj_path) return;
    sd_bus_call_method_async(ibus_bus, NULL,
                       IBUS_SERVICE,
                       ctx->obj_path,
                       IBUS_IC_INTERFACE,
                       "FocusIn",
                       NULL, NULL,
                       "");
}

/*
 * ----------------------------------------------------------------------------
 * IbusFocusOut --
 *
 *         Inform IBus that a toplevel window has lost keyboard focus.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Sends a FocusOut D-Bus call to the IBus input context.
 * ----------------------------------------------------------------------------
 */

static void IbusFocusOut(IbusContext *ctx)
{
    if (!ctx || !ibus_bus || !ctx->obj_path) return;
    sd_bus_call_method_async(ibus_bus, NULL,
                       IBUS_SERVICE,
                       ctx->obj_path,
                       IBUS_IC_INTERFACE,
                       "FocusOut",
                       NULL, NULL,
                       "");
}

/*
 * ----------------------------------------------------------------------------
 * IbusEnable --
 *
 *         Enable the IME for a given IBus context.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Sends an Enable D-Bus call and sets the context's enabled flag.
 * ----------------------------------------------------------------------------
 */

static void IbusEnable(IbusContext *ctx)
{
    if (!ctx || !ibus_bus || !ctx->obj_path) return;
    if (ctx->enabled) return;
    sd_bus_call_method_async(ibus_bus, NULL,
                       IBUS_SERVICE,
                       ctx->obj_path,
                       IBUS_IC_INTERFACE,
                       "Enable",
                       NULL, NULL,
                       "");
    ctx->enabled = 1;
}

/*
 * ----------------------------------------------------------------------------
 * IbusDisable --
 *
 *         Disable the IME for a given IBus context.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Sends a Disable D-Bus call and clears the context's enabled flag.
 * ----------------------------------------------------------------------------
 */

static void IbusDisable(IbusContext *ctx)
{
    if (!ctx || !ibus_bus || !ctx->obj_path) return;
    if (!ctx->enabled) return;
    sd_bus_call_method_async(ibus_bus, NULL,
                       IBUS_SERVICE,
                       ctx->obj_path,
                       IBUS_IC_INTERFACE,
                       "Disable",
                       NULL, NULL,
                       "");
    ctx->enabled = 0;
}

/*
 * ----------------------------------------------------------------------------
 * IbusProcessKeyEvent --
 *
 *         Send a key event to the IBus daemon for processing.  If the IME
 *         handles the event (e.g., starts composition), the application should
 *         not process the key further.
 *
 * Results:
 *         Returns 1 if IBus handled the key event, 0 otherwise.
 *
 * Side effects:
 *         May change the internal state of the IBus input context.
 * ----------------------------------------------------------------------------
 */

static int IbusProcessKeyEvent(
                   IbusContext *ctx,
                   uint32_t keyval,
                   uint32_t keycode,
                   uint32_t state)
{
    if (!ctx || !ibus_bus || !ctx->obj_path) return 0;

    DEBUG_LOG("IbusProcessKeyEvent (Async): sending keyval=0x%04x keycode=%u state=0x%x",
            keyval, keycode, state);

    int r;

    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int handled = 0;

    r = sd_bus_call_method(ibus_bus,
                           IBUS_SERVICE,
                           ctx->obj_path,
                           IBUS_IC_INTERFACE,
                           "ProcessKeyEvent",
                           &error,
                           &reply,
                           "uuu",
                           keyval, keycode, state);
    if (r < 0) {
        DEBUG_LOG("    ProcessKeyEvent failed: %s",
                error.message ? error.message : strerror(-r));
        sd_bus_error_free(&error);
        if (r == -ETIMEDOUT) {
            /*
             * Tk handles the key itself.  Discard what IBus may still
             * compose from it, so that the key is not committed twice.
             */
            sd_bus_call_method_async(ibus_bus, NULL, IBUS_SERVICE,
                    ctx->obj_path, IBUS_IC_INTERFACE, "Reset",
                    NULL, NULL, "");
        }
        return 0;
    }

    sd_bus_message_read(reply, "b", &handled);
    sd_bus_message_unref(reply);
    sd_bus_error_free(&error);

    DEBUG_LOG("    IBus returned handled = %d", handled);

    /*
     * Drain any CommitText/UpdatePreedit signals IBus queued in response.
     *
     * Re-entrancy guard: the Tcl file handler (IbusBusHandler) may be
     * scheduled concurrently.  If it fires while we are draining here it
     * would call sd_bus_process again on the same bus, which is not safe.
     * The file-scope ibus_draining flag prevents that: IbusBusHandler
     * checks it and returns immediately when set.
     */
    if (!ibus_draining) {
        ibus_draining = 1;
        int n;
        do { n = sd_bus_process(ibus_bus, NULL); } while (n > 0);
        ibus_draining = 0;
    }

    return handled;
}

/*
 * ----------------------------------------------------------------------------
 * IbusSendCaret --
 *
 *         Send a surface-relative caret rectangle to IBus and remember it on
 *         the context.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         SetCursorLocationRelative D-Bus call; updates ctx->caret*.
 * ----------------------------------------------------------------------------
 */

static void
IbusSendCaret(
    IbusContext *ctx,
    int relX,
    int relY,
    int height)
{
    if (!ctx || !ibus_bus || !ctx->obj_path) return;

    sd_bus_call_method_async(ibus_bus, NULL,
                       IBUS_SERVICE,
                       ctx->obj_path,
                       IBUS_IC_INTERFACE,
                       "SetCursorLocationRelative",
                       NULL, NULL,
                       "iiii",
                       (int32_t) relX,
                       (int32_t) relY,
                       (int32_t) 0,      /* width = 0 (caret). */
                       (int32_t) height);

    ctx->caretSent   = 1;
    ctx->caretX      = relX;
    ctx->caretY      = relY;
    ctx->caretHeight = height;
}

/*
 * ----------------------------------------------------------------------------
 * IbusReplayCaret --
 *
 *         Make sure IBus has a cursor rectangle for this context: resend the
 *         last one sent, or the one saved while no context existed.  Called
 *         after context creation and on focus-in, so the candidate window
 *         does not open at 0,0 before the caret first moves.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         May send SetCursorLocationRelative.
 * ----------------------------------------------------------------------------
 */

static void
IbusReplayCaret(
    IbusContext *ctx)
{
    if (!ctx) return;

    if (ctx->caretSent) {
        IbusSendCaret(ctx, ctx->caretX, ctx->caretY, ctx->caretHeight);
    } else if (pendingCaret.valid && pendingCaret.top == ctx->tkwin) {
        IbusSendCaret(ctx, pendingCaret.x, pendingCaret.y,
                      pendingCaret.height);
        pendingCaret.valid = 0;
    }
}

/*
 * ----------------------------------------------------------------------------
 * Tk_SetCaretPos --
 *
 *         Called by text widgets to report the screen position of the
 *         insertion cursor.  We store it in the standard TkCaret field on
 *         the display (so Tk internals stay consistent) and then forward
 *         the screen-absolute rectangle to IBus via SetCursorLocationRelative
 *         so the IME candidate window appears next to the caret.
 *
 *         On Wayland, glfwGetWindowPos is unsupported so the toplevel's true
 *         screen position is unknown.  SetCursorLocationRelative accepts
 *         coordinates relative to the window surface.
 *
 *         height is the line height at the caret; we pass zero width because
 *         the caret is a point, not a selection rectangle.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Updates dispPtr->caret.  Sends a SetCursorLocationRelative D-Bus
 *         call to the IBus input context for the enclosing toplevel, if one
 *         exists.
 * ----------------------------------------------------------------------------
 */

void
Tk_SetCaretPos(
    Tk_Window tkwin,
    int x,
    int y,
    int height)
{
    TkWindow *winPtr = (TkWindow *) tkwin;
    TkDisplay *dispPtr = winPtr->dispPtr;

    /* Mark widget as capable of text input. */
    winPtr->flags |= TK_CAN_INPUT_TEXT;

    dispPtr->caret.winPtr = winPtr;
    dispPtr->caret.x      = x;
    dispPtr->caret.y      = y;
    dispPtr->caret.height = height;

    if (!ibus_bus) return;

    /* Find toplevel context. */
    TkWindow *topPtr = winPtr;
    while (topPtr && !Tk_IsTopLevel(topPtr)) {
        topPtr = (TkWindow *) Tk_Parent(topPtr);
    }
    if (!topPtr) return;

    /*
     * Compute the caret position relative to the GLFW/Wayland surface.
     *
     * Tk_GetRootCoords is not used here because on this backend it returns
     * 0,0 for child windows: child widgets share the toplevel's Wayland
     * surface and have no independent compositor position.  Instead we
     * accumulate the widget's position relative to the toplevel by walking
     * the parent chain, then add the caller-supplied intra-widget offset.
     *
     * The result is surface-relative, which is exactly what
     * SetCursorLocationRelative expects.
     */
    int relX = x;
    int relY = y;
    {
        TkWindow *w = winPtr;
        while (w && !Tk_IsTopLevel(w)) {
            relX += w->changes.x;
            relY += w->changes.y;
            w = (TkWindow *) Tk_Parent(w);
        }
        /* The toplevel is below its menubar in the GLFW window. */
        relY += TkWaylandMenubarOffset(w);
    }

    IbusContext *ctx = FindContext((Tk_Window) topPtr);
    if (!ctx || !ctx->obj_path) {
        /* No context yet: remember the position for IbusSendCaret. */
        pendingCaret.top    = (Tk_Window) topPtr;
        pendingCaret.x      = relX;
        pendingCaret.y      = relY;
        pendingCaret.height = height;
        pendingCaret.valid  = 1;
        return;
    }

    /*
     * Skip only if this exact surface-relative rectangle was already sent.
     * Comparing surface-relative values (not the widget-local x/y) also
     * catches a widget that moved inside the toplevel.
     */
    if (ctx->caretSent && ctx->caretX == relX && ctx->caretY == relY
            && ctx->caretHeight == height) {
        return;
    }

    IbusSendCaret(ctx, relX, relY, height);
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandIbusCreateContext --
 *
 *          Called from GLFW callbacks when a new toplevel GLFWwindow is
 *          created (and on subsequent FocusIn if no context exists).
 *
 * Results:
 *         Returns TCL_OK on success, TCL_ERROR on failure.
 *
 * Side effects:
 *         Creates a new IBus input context, subscribes to signals,
 *         and adds it to the global linked list.
 * ----------------------------------------------------------------------------
 */

int
TkWaylandIbusCreateContext(
    Tcl_Interp *interp,
    Tk_Window   tkwin)
{
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int r;

    if (!ibus_bus) {
        return TCL_ERROR;
    }

    /* If context already exists, early exit. */
    if (FindContext(tkwin)) {
        DEBUG_LOG("CreateIbusContext: Context already exists for window %p", tkwin);
        return TCL_OK;
    }

    /* Request new input context from IBus daemon. */
    r = sd_bus_call_method(ibus_bus,
                           IBUS_SERVICE,
                           IBUS_PATH,
                           IBUS_INTERFACE,
                           "CreateInputContext",
                           &error,
                           &reply,
                           "s",
                           "TkWaylandApp");
    if (r < 0) {
        DEBUG_LOG("IBus: CreateInputContext failed: %s",
                error.message ? error.message : strerror(-r));
        sd_bus_error_free(&error);
        return TCL_ERROR;
    }

    const char *path_tmp = NULL;
    r = sd_bus_message_read(reply, "o", &path_tmp);
    if (r < 0 || !path_tmp) {
        DEBUG_LOG("IBus: Failed to read object path: %s", strerror(-r));
        sd_bus_message_unref(reply);
        sd_bus_error_free(&error);
        return TCL_ERROR;
    }

    DEBUG_LOG("IBus: Created remote input context -> %s", path_tmp);

    /* Allocate and initialize context. */
    IbusContext *ctx = (IbusContext *)Tcl_Alloc(sizeof(IbusContext));
    if (!ctx) {
        sd_bus_message_unref(reply);
        sd_bus_error_free(&error);
        return TCL_ERROR;
    }
    memset(ctx, 0, sizeof(IbusContext));

    ctx->tkwin = tkwin;
    ctx->focusedWidget = NULL;
    IbusWatchWindow(tkwin);
    {
        TkWindow *topPtr = (TkWindow *)tkwin;
        TkWindow *focusPtr = topPtr->dispPtr ? topPtr->dispPtr->focusPtr : NULL;
        if (focusPtr && !Tk_IsTopLevel(focusPtr)) {
            IbusSetFocusedWidget(ctx, (Tk_Window)focusPtr);
        } else {
            IbusSetFocusedWidget(ctx, tkwin);
        }
    }
    ctx->obj_path = strdup(path_tmp);
    ctx->interp = interp;
    ctx->enabled = 0;
    ctx->destroyed = 0;

    if (!ctx->obj_path) {
        Tcl_Free(ctx);
        sd_bus_message_unref(reply);
        sd_bus_error_free(&error);
        return TCL_ERROR;
    }

    sd_bus_message_unref(reply);
    sd_bus_error_free(&error);

    /* Subscribe to signals. */
    {
        char rule[512];

        snprintf(rule, sizeof(rule),
                 "type='signal',path='%s',interface='%s',member='CommitText'",
                 ctx->obj_path, IBUS_IC_INTERFACE);
        r = sd_bus_add_match(ibus_bus, &ctx->signal_slot, rule, OnCommitText, ctx);
        if (r < 0) {
            DEBUG_LOG("Warning: CommitText subscription failed: %s", strerror(-r));
        }

        snprintf(rule, sizeof(rule),
                 "type='signal',path='%s',interface='%s',member='UpdatePreeditText'",
                 ctx->obj_path, IBUS_IC_INTERFACE);
        r = sd_bus_add_match(ibus_bus, &ctx->preedit_slot, rule, OnUpdatePreedit, ctx);
        if (r < 0) {
            DEBUG_LOG("Warning: UpdatePreeditText subscription failed: %s", strerror(-r));
        }

        snprintf(rule, sizeof(rule),
                 "type='signal',path='%s',interface='%s',member='HidePreeditText'",
                 ctx->obj_path, IBUS_IC_INTERFACE);
        r = sd_bus_add_match(ibus_bus, &ctx->hide_slot, rule, OnHidePreeditText, ctx);
        if (r < 0) {
            DEBUG_LOG("Warning: HidePreeditText subscription failed: %s", strerror(-r));
        }

        snprintf(rule, sizeof(rule),
                 "type='signal',path='%s',interface='%s',member='ShowPreeditText'",
                 ctx->obj_path, IBUS_IC_INTERFACE);
        r = sd_bus_add_match(ibus_bus, &ctx->show_slot, rule, OnShowPreeditText, ctx);
        if (r < 0) {
            DEBUG_LOG("Warning: ShowPreeditText subscription failed: %s", strerror(-r));
        }
    }

    /* Set capabilities. */
    uint32_t caps = IBUS_CAP_PREEDIT_TEXT | IBUS_CAP_FOCUS;
    r = sd_bus_call_method_async(ibus_bus, NULL,
                           IBUS_SERVICE,
                           ctx->obj_path,
                           IBUS_IC_INTERFACE,
                           "SetCapabilities",
                           NULL, NULL, "u", caps);
    if (r < 0) {
        DEBUG_LOG("IBus: SetCapabilities failed (non-fatal): %s", strerror(-r));
    }

    /* Insert into global linked list.  */
    ctx->next = all_contexts;
    all_contexts = ctx;

    /*
     * Mozc and other engines require FocusIn followed by Enable immediately
     * after context creation; without it they remain in Direct Input mode
     * for the lifetime of the context.  IbusEnable sets ctx->enabled = 1.
     */
    IbusFocusIn(ctx);
    IbusEnable(ctx);
    sd_bus_call_method_async(ibus_bus, NULL, IBUS_SERVICE, ctx->obj_path,
                   IBUS_IC_INTERFACE, "Reset", NULL, NULL, "");
    IbusReplayCaret(ctx);

    DEBUG_LOG("CreateIbusContext: Successfully added context for window %p", tkwin);

    return TCL_OK;
}

/*
 * ----------------------------------------------------------------------------
 * CreateIbusContext --
 *
 *         Create an IBus input context for a given Tk toplevel window.
 *
 * Results:
 *         Returns TCL_OK on success, or TCL_ERROR on failure.  An error
 *         message is left in the interpreter.
 *
 * Side effects:
 *         Creates a new input context on the IBus daemon, subscribes to
 *         its signals, and adds the context to the global list.
 * ----------------------------------------------------------------------------
 */

static int CreateIbusContext(
			     Tcl_Interp *interp,
			     Tk_Window tkwin)
{
    return TkWaylandIbusCreateContext(interp, tkwin);
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandIbusFocusIn --
 *
 *         Public wrapper called from TkWaylandWindowFocusCallback when a window
 *         gains focus.  Looks up the IBus context for the toplevel and calls
 *         IbusFocusIn + IbusEnable so callers need not see IbusContext*.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Sends FocusIn and Enable D-Bus calls to the IBus input context.
 * ----------------------------------------------------------------------------
 */

void
TkWaylandIbusFocusIn(
    Tk_Window tkwin)
{
    IbusContext *ctx = FindContext(GetToplevelOfWidget(tkwin));
    if (!ctx) return;

    /*
     * Record which sub-widget currently has keyboard focus so that
     * OnCommitText and OnUpdatePreedit can route events to it directly,
     * without trusting dispPtr->focusPtr (unreliable on Wayland).
     */
    IbusSetFocusedWidget(ctx, tkwin);

    IbusFocusIn(ctx);
    IbusEnable(ctx);
    IbusReplayCaret(ctx);
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandIbusFocusOut --
 *
 *         Public wrapper called from TkWaylandWindowFocusCallback when a window
 *         loses focus.  Looks up the IBus context and calls IbusFocusOut +
 *         IbusDisable.
 *
 * Results:
 *         None.
 *
 * Side effects:
 *         Sends FocusOut and Disable D-Bus calls to the IBus input context.
 * ----------------------------------------------------------------------------
 */

void
TkWaylandIbusFocusOut(Tk_Window tkwin)
{
    IbusContext *ctx = FindContext(GetToplevelOfWidget(tkwin));
    if (!ctx) return;

    /*
     * Use the widget we recorded at FocusIn time for the preedit cancel.
     * Fall back to the toplevel if no sub-widget was recorded.
     */
    Tk_Window focusWin = IbusTarget(ctx);

    /* Cancel any ongoing composition. */
    if (ctx->preeditText) {
        Tk_SendVirtualEvent(focusWin, "TkClearIMEMarkedText", NULL);
        free(ctx->preeditText);
        ctx->preeditText = NULL;
    }

    /* Clear the recorded focus widget — no sub-widget has focus now. */
    ctx->focusedWidget = NULL;

    IbusFocusOut(ctx);
    IbusDisable(ctx);
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandIbusProcessKey --
 *
 *         Public wrapper called from TkWaylandKeyCallback.  Looks up the IBus
 *         context for the focused toplevel and forwards the key event to the
 *         IBus daemon.
 *
 * Results:
 *         Returns true if IBus consumed the key event (caller should suppress
 *         the normal Tk KeyPress event), false otherwise.
 *
 * Side effects:
 *         May start or advance IME composition.
 * ----------------------------------------------------------------------------
 */

bool
TkWaylandIbusProcessKey(
    Tk_Window tkwin,
    uint32_t  keyval,
    uint32_t  keycode,
    uint32_t  state)
{
    IbusContext *ctx = FindContext(GetToplevelOfWidget(tkwin));
    if (!ctx) return false;
    return IbusProcessKeyEvent(ctx, keyval, keycode, state) != 0;
}

/*
 * Tk-owned dup of the IBus D-Bus socket fd that the Tcl file handler is
 * registered on, plus the sd_bus fd it was duplicated from.  libsystemd
 * closes its own fd when the connection dies, so the handler must live on
 * an fd whose lifetime Tk controls.
 */
static int ibus_fd = -1;
static int ibus_src_fd = -1;

/*
 * ----------------------------------------------------------------------------
 * TkWaylandIbusFdClose --
 *
 *   Remove the Tcl file handler for the IBus D-Bus socket and close the
 *   Tk-owned dup it was registered on.  Safe to call whether or not a
 *   handler is currently registered.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Deletes the Tcl file handler and closes the dup'd fd.
 * ----------------------------------------------------------------------------
 */

MODULE_SCOPE void
TkWaylandIbusFdClose(void)
{
    if (ibus_fd >= 0) {
        Tcl_DeleteFileHandler(ibus_fd);
        close(ibus_fd);
        ibus_fd = -1;
    }
    ibus_src_fd = -1;
}

/*
 * ----------------------------------------------------------------------------
 * IbusBusHandler --
 *
 *   Tcl file handler callback for IBus D-Bus socket activity.  Processes
 *   pending D-Bus messages from the IBus daemon when the file descriptor
 *   becomes readable.  Includes re-entrancy protection to prevent concurrent
 *   processing when IBusProcessKeyEvent is already draining the bus.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   Processes incoming IBus messages (e.g., commit text, preedit updates,
 *   key event replies).  May call sd_bus_process which can invoke IBus
 *   callbacks.  Outputs debug messages to stderr when processing occurs.
 * ----------------------------------------------------------------------------
 */

static void
IbusBusHandler(
    void *clientData,  /* sd_bus * for the IBus connection. */
    int mask)               /* TCL_READABLE when fd has data. */
{
    sd_bus *bus = (sd_bus *)clientData;
    if (!(mask & TCL_READABLE)) return;

    /*
     * Re-entrancy guard: IbusProcessKeyEvent may already be draining this
     * bus synchronously from inside a GLFW key callback.  Calling
     * sd_bus_process concurrently on the same bus is not safe; skip here
     * and let the in-progress drain handle any pending messages.  The Tcl
     * file handler will fire again on the next event-loop iteration if
     * data remains on the fd.
     */
    if (ibus_draining) {
        return;
    }

    DEBUG_LOG("IbusBusHandler: processing IBus signals");

    int count = 0;
    int r;
    while ((r = sd_bus_process(bus, NULL)) > 0) {
        count++;
    }
    if (count > 0) {
        DEBUG_LOG("    Processed %d IBus message(s)", count);
    }
    /* Deliberately not "else if": an error can follow successfully
     * processed messages in the same drain loop, so this runs even
     * when count > 0. */
    if (r < 0) {
        DEBUG_LOG("    sd_bus_process error: %s", strerror(-r));

        /*
         * The connection is dead and libsystemd has already closed its
         * own fd.  Drop the handler and our dup now; if the bus is in
         * fact still usable, IbusEventSetup re-registers on the next
         * event-loop pass.
         */
        TkWaylandIbusFdClose();
    }
}

/*
 * ----------------------------------------------------------------------------
 * IbusEventSetup --
 *
 *   Called by Tk's event loop integration to register or update the
 *   Tcl file handler for the IBus D-Bus socket.  Ensures the file handler
 *   points to the current D-Bus connection file descriptor, cleaning up
 *   any previous handler if the fd has changed.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   May delete an existing Tcl file handler on the old IBus fd and
 *   create a new one on the current fd.  Outputs debug message to stderr
 *   when a handler is registered.
 * ----------------------------------------------------------------------------
 */

static void
IbusEventSetup(
    TCL_UNUSED(void *),
    int flags)              /* TCL_WINDOW_EVENTS when setting up window events. */
{
    if (!(flags & TCL_WINDOW_EVENTS) || !ibus_bus) return;

    int fd = sd_bus_get_fd(ibus_bus);
    if (fd < 0) return;

    if (fd != ibus_src_fd) {
        TkWaylandIbusFdClose();

        /*
         * Register on a dup so the handler's fd number stays valid even
         * after libsystemd closes its own fd on disconnect; the dup
         * shares the socket's open file description, so epoll readiness
         * is identical.
         */
        int dupfd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        if (dupfd < 0) {
            DEBUG_LOG("IbusEventSetup: dup of fd=%d failed: %s",
                    fd, strerror(errno));
            return;
        }
        Tcl_CreateFileHandler(dupfd, TCL_READABLE, IbusBusHandler, ibus_bus);
        ibus_fd = dupfd;
        ibus_src_fd = fd;
        DEBUG_LOG("IbusEventSetup: Registered handler for fd=%d (dup of %d)",
                dupfd, fd);
    }
}

/*
 * ----------------------------------------------------------------------------
 * IbusEventCheck --
 *
 *   Called by Tk's event loop integration to determine if the IBus
 *   D-Bus socket has pending events that require processing.  If events
 *   are available, sets the maximum block time to zero to ensure the
 *   event loop returns quickly and dispatches the file handler.
 *
 * Results:
 *   None.
 *
 * Side effects:
 *   May call Tcl_SetMaxBlockTime(&zero) when IBus events are pending,
 *   causing the Tcl event loop to avoid blocking and process the
 *   IBus file handler immediately.
 * ----------------------------------------------------------------------------
 */

static void
IbusEventCheck(
    TCL_UNUSED(void *),
    int flags)              /* TCL_WINDOW_EVENTS when checking window events. */
{
    if (!(flags & TCL_WINDOW_EVENTS) || !ibus_bus) return;

    if (sd_bus_get_events(ibus_bus) > 0) {
        Tcl_Time zero = {0, 0};
        Tcl_SetMaxBlockTime(&zero);
    }
}

/*
 * ----------------------------------------------------------------------------
 * GetIbusAddress --
 *
 *         Resolve the IBus daemon's private D-Bus socket address.
 *
 *         IBus runs its own private D-Bus daemon and does NOT register on the
 *         generic session bus (DBUS_SESSION_BUS_ADDRESS).  Its socket address
 *         is advertised in two places, checked in order:
 *
 *           1. $IBUS_ADDRESS environment variable (set by ibus-daemon itself
 *              when it starts, or exported by the user's session).
 *
 *           2. The address file at
 *                ~/.config/ibus/bus/<machine-id>-unix-<suffix>
 *              IBus uses two suffix conventions depending on version and session
 *              type:
 *                Wayland (modern):  <WAYLAND_DISPLAY>      e.g. "wayland-0"
 *                Wayland (older):   <WAYLAND_DISPLAY>-0    e.g. "wayland-0-0"
 *                X11:               <display_num>-0        e.g. "0-0"
 *                X11 (unusual):     <display_num>          e.g. "0"
 *              All four are tried in that order.
 *
 *         The returned pointer is into a static buffer; copy it before the
 *         next call.  Returns NULL if the address cannot be found.
 *
 * Results:
 *         Returns a pointer to the IBus socket address string, or NULL.
 *
 * Side effects:
 *         None.
 * ----------------------------------------------------------------------------
 */

static const char *
GetIbusAddress(void)
{
    /* Prefer the environment variable set by ibus-daemon itself. */
    const char *env = getenv("IBUS_ADDRESS");
    if (env && *env) return env;

    /*
     * Fall back to the address file.
     * Path: ~/.config/ibus/bus/<dbus-machine-id>-unix-<display>-0
     */
    static char path[PATH_MAX];
    static char addr[4096];

    /* Read the D-Bus machine ID. */
    char machine_id[64] = "";
    FILE *f = fopen("/var/lib/dbus/machine-id", "r");
    if (!f) f = fopen("/etc/machine-id", "r");
    if (f) {
        if (fgets(machine_id, sizeof(machine_id), f)) {
            machine_id[strcspn(machine_id, "\r\n")] = '\0';
        }
        fclose(f);
    }
    if (!machine_id[0]) return NULL;

    const char *config_home = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    const char *base = (config_home && *config_home) ? config_home : NULL;

    /*
     * IBus address file naming convention:
     *
     *   Wayland: <id>-unix-<WAYLAND_DISPLAY>          (no screen suffix)
     *            e.g. <id>-unix-wayland-0
     *   X11:     <id>-unix-<display_num>-<screen>
     *            e.g. <id>-unix-0-0  (from DISPLAY=:0.0 or :0)
     *
     * Older IBus versions append an extra "-0" to the Wayland name too, so
     * we try four candidates in order:
     *   1. <id>-unix-<WAYLAND_DISPLAY>        (modern Wayland, no screen)
     *   2. <id>-unix-<WAYLAND_DISPLAY>-0      (older Wayland, with screen)
     *   3. <id>-unix-<display_num>-0          (X11 with screen)
     *   4. <id>-unix-<display_num>            (X11 without screen, unusual)
     */
    const char *wayland_disp = getenv("WAYLAND_DISPLAY");
    if (!wayland_disp || !*wayland_disp) wayland_disp = "wayland-0";

    char x11_dnum[32] = "";
    const char *xdisp = getenv("DISPLAY");
    if (xdisp && *xdisp) {
        const char *p = xdisp + (xdisp[0] == ':' ? 1 : 0);
        const char *dot = strchr(p, '.');
        size_t len = dot ? (size_t)(dot - p) : strlen(p);
        if (len >= sizeof(x11_dnum)) len = sizeof(x11_dnum) - 1;
        strncpy(x11_dnum, p, len);
        x11_dnum[len] = '\0';
    }

    /* Build the four candidate suffixes. */
    char wayland_noscreen[64], wayland_screen[64];
    char x11_screen[64], x11_noscreen[64];
    snprintf(wayland_noscreen, sizeof(wayland_noscreen), "%s",    wayland_disp);
    snprintf(wayland_screen,   sizeof(wayland_screen),   "%s-0",  wayland_disp);
    snprintf(x11_screen,       sizeof(x11_screen),       "%s-0",  x11_dnum);
    snprintf(x11_noscreen,     sizeof(x11_noscreen),     "%s",    x11_dnum);

    const char *suffixes[4] = {
        wayland_noscreen,
        wayland_screen,
        x11_dnum[0] ? x11_screen    : NULL,
        x11_dnum[0] ? x11_noscreen  : NULL,
    };

    int i;
    for (i = 0; i < 4; i++) {
        if (!suffixes[i] || !suffixes[i][0]) continue;
        if (base) {
            snprintf(path, sizeof(path), "%s/ibus/bus/%s-unix-%s",
                     base, machine_id, suffixes[i]);
        } else {
            if (!home) continue;
            snprintf(path, sizeof(path), "%s/.config/ibus/bus/%s-unix-%s",
                     home, machine_id, suffixes[i]);
        }
        f = fopen(path, "r");
        if (!f) continue;

        char line[4096];
        addr[0] = '\0';
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "IBUS_ADDRESS=", 13) == 0) {
                strncpy(addr, line + 13, sizeof(addr) - 1);
                addr[sizeof(addr) - 1] = '\0';
                addr[strcspn(addr, "\r\n")] = '\0';
                break;
            }
        }
        fclose(f);
        if (addr[0]) {
            DEBUG_LOG("IBus: Found address file: %s", path);
            return addr;
        }
    }

    return NULL;
}

/*
 * ----------------------------------------------------------------------------
 * TkWaylandIbus_Init --
 *
 *         Initialize the IBus D-Bus connection, and
 *         integrate the D-Bus event source into the Tcl event loop.
 *
 *         IBus runs a private D-Bus daemon separate from the session bus.  We
 *         resolve its socket address via GetIbusAddress() (which checks
 *         $IBUS_ADDRESS first, then the address file in ~/.config/ibus/bus/)
 *         and connect directly to that socket with sd_bus_new /
 *         sd_bus_set_address / sd_bus_start.  Connecting to the generic
 *         session bus (sd_bus_default_user) does NOT work because IBus does
 *         not export its objects there.
 *
 *         If the IBus daemon is not running (common for non-CJK users) this
 *         function returns TCL_ERROR, which the caller treats as non-fatal.
 *
 * Results:
 *         Returns TCL_OK on success, TCL_ERROR if IBus is unavailable.
 *
 * Side effects:
 *         Connects to the IBus private bus, and sets up an event source.
 * ----------------------------------------------------------------------------
 */

int
TkWaylandIbus_Init(Tcl_Interp *interp)
{
    int r;

    const char *ibus_addr = GetIbusAddress();
    if (!ibus_addr) {
        DEBUG_LOG("IBus: Cannot find IBus daemon address\n"
                "    (IBUS_ADDRESS not set and address file not found).\n"
                "    IME will be unavailable. To enable it, run:\n"
                "    ibus-daemon --daemonize --replace");
        return TCL_ERROR;
    }

    DEBUG_LOG("IBus: Connecting to %s", ibus_addr);

    r = sd_bus_new(&ibus_bus);
    if (r < 0) {
        DEBUG_LOG("IBus: sd_bus_new failed: %s", strerror(-r));
        ibus_bus = NULL;
        return TCL_ERROR;
    }

    r = sd_bus_set_address(ibus_bus, ibus_addr);
    if (r < 0) {
        DEBUG_LOG("IBus: sd_bus_set_address failed: %s", strerror(-r));
        sd_bus_unref(ibus_bus);
        ibus_bus = NULL;
        return TCL_ERROR;
    }

    r = sd_bus_start(ibus_bus);
    if (r < 0) {
        DEBUG_LOG("IBus: sd_bus_start failed: %s", strerror(-r));
        sd_bus_unref(ibus_bus);
        ibus_bus = NULL;
        return TCL_ERROR;
    }
    sd_bus_set_method_call_timeout(ibus_bus, IBUS_CALL_TIMEOUT);

    /*
     * Sanity-check: call GetGlobalEngine to confirm the IBus object exists.
     * This may fail when no engine is active (e.g. right after daemon start),
     * which is harmless.  A hard "object not found" would indicate the address
     * was wrong, but CreateInputContext will be the definitive test.
     */
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    r = sd_bus_call_method(ibus_bus,
                           IBUS_SERVICE,
                           IBUS_PATH,
                           IBUS_INTERFACE,
                           "GetGlobalEngine",
                           &error, &reply, "");
    if (r < 0) {
        DEBUG_LOG("IBus: GetGlobalEngine: %s (continuing anyway)",
                error.message ? error.message : strerror(-r));
    } else {
        DEBUG_LOG("IBus: Connected and verified.");
    }
    if (reply) sd_bus_message_unref(reply);
    sd_bus_error_free(&error);

    /* Register event source for signals. */
    Tcl_CreateEventSource(IbusEventSetup, IbusEventCheck, NULL);

    /* Force initial setup. */
    IbusEventSetup(NULL, TCL_WINDOW_EVENTS);

    return TCL_OK;
}

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * End:
 */
