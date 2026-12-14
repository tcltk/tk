/*
 * tkWinInit.c --
 *
 *	This file contains Windows-specific interpreter initialization
 *	functions.
 *
 * Copyright © 1995-1997 Sun Microsystems, Inc.
 *
 * See the file "license.terms" for information on usage and redistribution
 * of this file, and for a DISCLAIMER OF ALL WARRANTIES.
 */

#include "tkWinInt.h"
extern int TkWinAccessiblity_Init(Tcl_Interp *interp);

static int TkWinSystemInfoInit(Tcl_Interp *interp);
static Tcl_ObjCmdProc2 TkGetAppearance;


/*
 *------------------------------------------------------------------------
 *
 * TkRegGetDWORD --
 *
 *	Returns a DWORD value from the registry.
 *
 * Results:
 *	ERROR_SUCCESS on success, or a Windows error code on failure.
 *
 * Side effects:
 *	Stores the value in *dwPtr on success.
 *
 *------------------------------------------------------------------------
 */
LSTATUS
TkWinRegGetDWORD(
    HKEY hKey,			/* Registry handle */
    LPWSTR subKeyPtr,		/* Subkey name */
    LPWSTR valueNamePtr,	/* Value name */
    DWORD *dwPtr)		/* Output */
{
    DWORD dwSize;
    dwSize = sizeof(*dwPtr);
    return RegGetValueW(HKEY_CURRENT_USER, subKeyPtr, valueNamePtr,
	RRF_RT_REG_DWORD, NULL, dwPtr, &dwSize);
}

/*
 *------------------------------------------------------------------------
 *
 * TkWinUseLightTheme --
 *
 *	Checks use of light vs dark theme.
 *
 * Results:
 *	Returns true if user registry indicates light theme to be used, false otherwise.
 *
 *------------------------------------------------------------------------
 */
bool TkWinUseLightTheme()
{
    DWORD dw;
    if (TkWinRegGetDWORD(HKEY_CURRENT_USER,
	    "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
	    "AppsUseLightTheme", &dw) == ERROR_SUCCESS) {
	return dw != 0;
    }
    return true;	/* Default is light */
}

/*
 *------------------------------------------------------------------------
 *
 * TkWinXdgAppearanceSettings --
 *
 *	Implements the tk::WinXdgAppearanceSettings command which emulates the
 *	tk::portal::Appearance implementation used on X11. Returns as interp
 *	result a dictionary with keys colorScheme, accentColor, contrast
 *	and reducedMotion as per that command.
 *
 * Results:
 *	A standard Tcl return code.
 *
 * Side effects:
 *	Interpreter result holds the result dictionary.
 *
 *------------------------------------------------------------------------
 */
static int
TkWinXdgAppearanceSettings (
    void *clientData,		/* Main window associated with interpreter. */
    Tcl_Interp *interp,		/* Current interpreter. */
    Tcl_Size objc,		/* Number of arguments. */
    Tcl_Obj *const objv[])	/* Argument objects. */
{
    if (objc != 1) {
	Tcl_WrongNumArgs(interp, 1, objv, "");
	return TCL_ERROR;
    }

    /*
     * Returning a dictionary but simpler and faster to build as a list and
     * shimmer on access.
     */
    Tcl_Obj *objPtrs[8];
    DWORD dw;
    objPtrs[0] = Tcl_NewStringObj("colorScheme", 11);
    if (TkWinUseLightTheme()) {
	objPtrs[1] = Tcl_NewStringObj("light", 5);
    } else {
	objPtrs[1] = Tcl_NewStringObj("dark", 4);
    }

    /*
     * What does XDG accent-color really correspond to in Win32?
     * Not documented, courtesy Internet. Alternative would be to use
     * GetSysColor(COLOR_HIGHLIGHT). Not sure which is more appropriate.
     */
    objPtrs[2] = Tcl_NewStringObj("accentColor", 11);
    if (TkWinRegGetDWORD(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\DWM",
	    "AccentColor", &dw) == ERROR_SUCCESS) {
	objPtrs[3] = Tcl_ObjPrintf("#%02x%02x%02x", GetRValue(dw),
	    GetGValue(dw), GetBValue(dw));
    } else {
	objPtrs[3] = Tcl_NewObj();
    }

    HIGHCONTRASTW hcw;
    bool highContrast = 0;
    objPtrs[4] = Tcl_NewStringObj("contrast", 8);
    memset(&hcw, 0, sizeof(hcw));
    hcw.cbSize = sizeof(hcw);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hcw), &hcw, 0)) {
	/*
	 * NOTE: Despite what MSDN says, do NOT call LocalFree on
	 * hcw.lpszDefaultScheme. It is not dynamically allocated on modern
	 * Windows
	 */
	highContrast = (hcw.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    objPtrs[5] = Tcl_NewStringObj(highContrast ? "high" : "normal", -1);

    BOOL reducedMotion;
    objPtrs[6] = Tcl_NewStringObj("reducedMotion", 13);
    if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &reducedMotion, 0)) {
	reducedMotion = TRUE;
    }
    objPtrs[7] = Tcl_NewBooleanObj(reducedMotion == TRUE);

    Tcl_SetObjResult(interp, Tcl_NewListObj(8, objPtrs));
    return TCL_OK;
}

/*
 *------------------------------------------------------------------------
 *
 * TkWinSystemInfoInit --
 *
 *    Initializes commands that retrieve various pieces of system information.
 *
 * Results:
 *    A standard Tcl return code.
 *
 * Side effects:
 *    New commands are created.
 *
 *------------------------------------------------------------------------
 */
static int
TkWinSystemInfoInit(
    Tcl_Interp *interp)
{
    if (Tcl_CreateObjCommand2(interp, "::tk::WinXdgAppearanceSettings",
	    TkWinXdgAppearanceSettings, NULL, NULL) == NULL) {
	return TCL_ERROR;
    }
    return TCL_OK;
}

/*
 *----------------------------------------------------------------------
 *
 * TkpInit --
 *
 *	Performs Windows-specific interpreter initialization related to the
 *      tk_library variable.
 *
 * Results:
 *	A standard Tcl completion code (TCL_OK or TCL_ERROR). Also leaves
 *	information in the interp's result.
 *
 * Side effects:
 *	Sets "tk_library" Tcl variable, runs "tk.tcl" script.
 *
 *----------------------------------------------------------------------
 */

int
TkpInit(
    Tcl_Interp *interp)
{
    /*
     * This is necessary for static initialization, and is ok otherwise
     * because TkWinXInit flips a static bit to do its work just once. Also,
     * initialize accessibility, printing and systray API's here.
     */

    TkWinSystemInfoInit(interp);
    WinIcoInit(interp);
    Winprint_Init(interp);
    TkWinXInit(Tk_GetHINSTANCE());
    Icu_Init(interp);
    TkWinAccessiblity_Init(interp);
    return TCL_OK;
}

/*
 *----------------------------------------------------------------------
 *
 * TkpGetAppName --
 *
 *	Retrieves the name of the current application from a platform specific
 *	location. For Windows, the application name is the root of the tail of
 *	the path contained in the tcl variable argv0.
 *
 * Results:
 *	Returns the application name in the given Tcl_DString.
 *
 * Side effects:
 *	None.
 *
 *----------------------------------------------------------------------
 */

void
TkpGetAppName(
    Tcl_Interp *interp,
    Tcl_DString *namePtr)	/* A previously initialized Tcl_DString. */
{
    Tcl_Size argc, namelength;
    const char **argv = NULL, *name, *p;

    name = Tcl_GetVar2(interp, "argv0", NULL, TCL_GLOBAL_ONLY);
    namelength = -1;
    if (name != NULL) {
	Tcl_SplitPath(name, &argc, &argv);
	if (argc > 0) {
	    name = argv[argc-1];
	    p = strrchr(name, '.');
	    if (p != NULL) {
		namelength = p - name;
	    }
	} else {
	    name = NULL;
	}
    }
    if ((name == NULL) || (*name == 0)) {
	name = "tk";
	namelength = -1;
    }
    Tcl_DStringAppend(namePtr, name, namelength);
    if (argv != NULL) {
	Tcl_Free(argv);
    }
}

/*
 *----------------------------------------------------------------------
 *
 * TkpDisplayWarning --
 *
 *	This routines is called from Tk_Main to display warning messages that
 *	occur during startup.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Displays a message box.
 *
 *----------------------------------------------------------------------
 */

void
TkpDisplayWarning(
    const char *msg,		/* Message to be displayed. */
    const char *title)		/* Title of warning. */
{
#define TK_MAX_WARN_LEN 1024
    WCHAR titleString[TK_MAX_WARN_LEN];
    WCHAR *msgString; /* points to titleString, just after title, leaving space for ": " */
    int len; /* size of title, including terminating NULL */

    /* If running on Cygwin and we have a stderr channel, use it. */
#if !defined(STATIC_BUILD)
	if (tclStubsPtr->tcl_CreateFileHandler) {
	Tcl_Channel errChannel = Tcl_GetStdChannel(TCL_STDERR);
	if (errChannel) {
	    Tcl_WriteChars(errChannel, title, TCL_INDEX_NONE);
	    Tcl_WriteChars(errChannel, ": ", 2);
	    Tcl_WriteChars(errChannel, msg, TCL_INDEX_NONE);
	    Tcl_WriteChars(errChannel, "\n", 1);
	    return;
	}
    }
#endif /* !STATIC_BUILD */

    len = MultiByteToWideChar(CP_UTF8, 0, title, -1, titleString, TK_MAX_WARN_LEN);
    msgString = &titleString[len + 1];
    titleString[TK_MAX_WARN_LEN - 1] = '\0';
    MultiByteToWideChar(CP_UTF8, 0, msg, -1, msgString, (TK_MAX_WARN_LEN - 1) - len);
    /*
     * Truncate MessageBox string if it is too long to not overflow the screen
     * and cause possible oversized window error.
     */
    if (titleString[TK_MAX_WARN_LEN - 1] != '\0') {
	memcpy(titleString + (TK_MAX_WARN_LEN - 5), L" ...", 5 * sizeof(WCHAR));
    }
    if (IsDebuggerPresent()) {
	titleString[len - 1] = ':';
	titleString[len] = ' ';
	OutputDebugStringW(titleString);
    } else {
	titleString[len - 1] = '\0';
	MessageBoxW(NULL, msgString, titleString,
		MB_OK | MB_ICONEXCLAMATION | MB_SYSTEMMODAL
		| MB_SETFOREGROUND | MB_TOPMOST);
    }
}

/*
 * ----------------------------------------------------------------------
 *
 * Win32ErrorObj --
 *
 *	Returns a string object containing text from a COM or Win32 error code
 *
 * Results:
 *	A Tcl_Obj containing the Win32 error message.
 *
 * Side effects:
 *	Removed the error message from the COM threads error object.
 *
 * ----------------------------------------------------------------------
 */

Tcl_Obj*
TkWin32ErrorObj(
    HRESULT hrError)
{
    LPWSTR lpBuffer = NULL, p = NULL;
    WCHAR  sBuffer[30];
    Tcl_Obj* errPtr = NULL;
    Tcl_DString ds;

    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
	    | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)hrError,
	    LANG_NEUTRAL, (LPWSTR)&lpBuffer, 0, NULL);

    if (lpBuffer == NULL) {
	lpBuffer = sBuffer;
	wsprintfW(sBuffer, L"Error Code: %08lX", hrError);
    }

    if ((p = wcsrchr(lpBuffer, '\r')) != NULL) {
	*p = '\0';
    }

    Tcl_DStringInit(&ds);
    Tcl_WCharToUtfDString(lpBuffer, wcslen(lpBuffer), &ds);
    errPtr = Tcl_NewStringObj(Tcl_DStringValue(&ds), Tcl_DStringLength(&ds));
    Tcl_DStringFree(&ds);

    if (lpBuffer != sBuffer) {
	LocalFree((HLOCAL)lpBuffer);
    }

    return errPtr;
}

/*
 * Local Variables:
 * mode: c
 * c-basic-offset: 4
 * fill-column: 78
 * End:
 */
