#! /bin/bash -norc
dnl	This file is an input file used by the GNU "autoconf" program to
dnl	generate the file "configure", which is run during Tk installation
dnl	to configure the system for the local environment.

AC_INIT([tk],[9.2])
AC_PREREQ([2.73])

dnl This is only used when included from macosx/configure.ac
m4_ifdef([SC_USE_CONFIG_HEADERS], [
    AC_CONFIG_HEADERS([tkConfig.h:../unix/tkConfig.h.in])
    AC_CONFIG_COMMANDS_PRE([DEFS="-DHAVE_TK_CONFIG_H  -imacros tkConfig.h"])
    AH_TOP([
    #ifndef _TKCONFIG
    #define _TKCONFIG])
    AH_BOTTOM([
    /* Undef unused package specific autoheader defines so that we can
     * include both tclConfig.h and tkConfig.h at the same time: */
    /* override */ #undef PACKAGE_NAME
    /* override */ #undef PACKAGE_TARNAME
    /* override */ #undef PACKAGE_VERSION
    /* override */ #undef PACKAGE_STRING
    #endif /* _TKCONFIG */])
])

TK_VERSION=9.2
TK_MAJOR_VERSION=9
TK_MINOR_VERSION=2
TK_PATCH_LEVEL="a0"
VERSION=${TK_VERSION}
LOCALES="cs da de el en en_gb eo es fr hu it nl pl pt ru sv"

#--------------------------------------------------------------------
# Find and load the tclConfig.sh file
#--------------------------------------------------------------------

SC_PATH_TCLCONFIG
SC_LOAD_TCLCONFIG

AS_IF([test "${TCL_MAJOR_VERSION}" -lt 9 -o "${TCL_MINOR_VERSION}" -lt 1], [
    AC_MSG_ERROR([${PACKAGE_NAME} ${PACKAGE_VERSION} requires Tcl 9.1+
Found config for Tcl ${TCL_VERSION}])
])

#------------------------------------------------------------------------
# Compile against the Tcl source tree if it is accessible, otherwise use
# the installed Tcl headers.
#------------------------------------------------------------------------

AS_IF([test -r "${TCL_SRC_DIR}/generic/tcl.h"], [
    TCL_INCLUDES='-I${TCL_GENERIC_DIR} -I${TCL_PLATFORM_DIR}'
], [
    TCL_INCLUDES="${TCL_INCLUDE_SPEC}"
])
AC_SUBST(TCL_INCLUDES)

SC_PROG_TCLSH
SC_BUILD_TCLSH

#------------------------------------------------------------------------
# Handle the --prefix=... option
#------------------------------------------------------------------------

AS_IF([test "${prefix}" = "NONE"], [
    prefix="$TCL_PREFIX"
])
AS_IF([test "${exec_prefix}" = "NONE"], [
    exec_prefix=$prefix
])
# Make sure srcdir is fully qualified!
srcdir="`cd "$srcdir" ; pwd`"
TK_SRC_DIR="`cd "$srcdir"/..; pwd`"

#------------------------------------------------------------------------
# Compress and/or soft link the manpages?
#------------------------------------------------------------------------

SC_CONFIG_MANPAGES

#------------------------------------------------------------------------
# Standard compiler checks
#------------------------------------------------------------------------

# If the user did not set CFLAGS, set it now to keep
# the AC_PROG_CC macro from adding "-g -O2".
AS_IF([test "${CFLAGS+set}" != "set" ], [
    CFLAGS=""
])

AC_PROG_CC
AC_PROG_CPP
AC_C_INLINE

#------------------------------------------------------------------------
# pkg-config is used to find HarfBuzz, Xft, Xrender, ATK and libspeechd.
# When cross-compiling, PKG_PROG_PKG_CONFIG looks for the pkg-config of the
# host first (e.g. aarch64-linux-gnu-pkg-config). The macros come from
# pkg.m4, included by aclocal.m4.
#------------------------------------------------------------------------

PKG_PROG_PKG_CONFIG

#------------------------------------------------------------------------
# If we're using GCC, see if the compiler understands -pipe.  If so, use it.
# It makes compiling go faster.  (This is only a performance feature.)
#------------------------------------------------------------------------

AS_IF([test -z "$no_pipe" && test -n "$GCC"], [
    AC_CACHE_CHECK([if the compiler understands -pipe],
	tcl_cv_cc_pipe, [
	hold_cflags=$CFLAGS; CFLAGS="$CFLAGS -pipe"
	AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[]], [[]])],[tcl_cv_cc_pipe=yes],[tcl_cv_cc_pipe=no])
	CFLAGS=$hold_cflags])
    AS_IF([test $tcl_cv_cc_pipe = yes], [
	CFLAGS="$CFLAGS -pipe"
    ])
])

#------------------------------------------------------------------------
# Embedded configuration information, encoding to use for the values, TIP #59
#------------------------------------------------------------------------

SC_TCL_CFG_ENCODING

SC_ENABLE_SHARED

#--------------------------------------------------------------------
# The statements below define a collection of compile flags.  This
# macro depends on the value of SHARED_BUILD, and should be called
# after SC_ENABLE_SHARED checks the configure switches.
#--------------------------------------------------------------------

SC_CONFIG_CFLAGS

SC_ENABLE_SYMBOLS

#--------------------------------------------------------------------
#	Let the compiler generate the header dependencies of the object
#	files (gcc, clang), so that make rebuilds them after a header has
#	been changed.  This needs a make which supports "-include" (GNU
#	and BSD make, but not Solaris make).
#--------------------------------------------------------------------

AC_CACHE_CHECK([whether the compiler can generate dependencies],
    tcl_cv_cc_mmd, [
    hold_cflags=$CFLAGS; CFLAGS="$CFLAGS -MMD -MP"
    AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[]], [[]])],
	[tcl_cv_cc_mmd=yes], [tcl_cv_cc_mmd=no])
    CFLAGS=$hold_cflags
    rm -f conftest.d])
CC_DEPFLAGS=""
CC_DEPINCLUDE=""
if test "$tcl_cv_cc_mmd" = yes; then
    AC_CACHE_CHECK([whether ${MAKE-make} supports -include],
	tcl_cv_make_include, [
	printf '%s\nall:\n\t@:\n' '-include conftest.none' > conftest.mk
	if ${MAKE-make} -f conftest.mk >/dev/null 2>&1; then
	    tcl_cv_make_include=yes
	else
	    tcl_cv_make_include=no
	fi
	rm -f conftest.mk])
    if test "$tcl_cv_make_include" = yes; then
	CC_DEPFLAGS="-MMD -MP"
	CC_DEPINCLUDE='-include $(OBJS:.o=.d) $(WISH_OBJS:.o=.d) $(TKTEST_OBJS:.o=.d) $(STUB_LIB_OBJS:.o=.d)'
    fi
fi
AC_SUBST(CC_DEPFLAGS)
AC_SUBST(CC_DEPINCLUDE)

#--------------------------------------------------------------------
#	Detect what compiler flags to set for 64-bit support.
#--------------------------------------------------------------------

SC_TCL_EARLY_FLAGS

SC_TCL_64BIT_FLAGS

#--------------------------------------------------------------------
#	Check endianness because we can optimize some operations
#--------------------------------------------------------------------

AC_C_BIGENDIAN(,,,[#])

#------------------------------------------------------------------------
# If Tcl and Tk are installed in different places, adjust the library
# search path to reflect this.
#------------------------------------------------------------------------

LIB_RUNTIME_DIR='$(libdir)'

AS_IF([test "$TCL_EXEC_PREFIX" != "$exec_prefix"], [
    LIB_RUNTIME_DIR="${LIB_RUNTIME_DIR}:${TCL_EXEC_PREFIX}/lib"
])

AS_IF([test "$TCL_PREFIX" != "$prefix"], [
    AC_MSG_WARN([
	Different --prefix selected for Tk and Tcl!
	[[package require tk]] may not work correctly in tclsh.])
])

#--------------------------------------------------------------------
#	Include sys/select.h if it exists and if it supplies things
#	that appear to be useful and aren't already in sys/types.h.
#	This appears to be true only on the RS/6000 under AIX.  Some
#	systems like OSF/1 have a sys/select.h that's of no use, and
#	other systems like SCO UNIX have a sys/select.h that's
#	pernicious.  If "fd_set" isn't defined anywhere then set a
#	special flag.
#--------------------------------------------------------------------

AC_CACHE_CHECK([for fd_set in sys/types], tcl_cv_type_fd_set, [
    AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[#include <sys/types.h>]], [[fd_set readMask, writeMask;]])],[tcl_cv_type_fd_set=yes],[tcl_cv_type_fd_set=no])])
tk_ok=$tcl_cv_type_fd_set
AS_IF([test $tk_ok = no], [
    AC_CACHE_CHECK([for fd_mask in sys/select], tcl_cv_grep_fd_mask, [
	AC_EGREP_HEADER(fd_mask, sys/select.h,
	     tcl_cv_grep_fd_mask=present, tcl_cv_grep_fd_mask=missing)])
    AS_IF([test $tcl_cv_grep_fd_mask = present], [
	AC_DEFINE(HAVE_SYS_SELECT_H, 1, [Should we include <sys/select.h>?])
	tk_ok=yes
    ])
])
AS_IF([test $tk_ok = no], [
    AC_DEFINE(NO_FD_SET, 1, [Do we have fd_set?])
])

#------------------------------------------------------------------------------
#       Find out all about time handling differences.
#------------------------------------------------------------------------------

AC_CHECK_HEADERS_ONCE([sys/time.h])

#--------------------------------------------------------------------
#	Check for various typedefs and provide substitutes if
#	they don't exist.
#--------------------------------------------------------------------

AC_TYPE_MODE_T
AC_TYPE_PID_T

AC_CHECK_TYPES([intptr_t, uintptr_t],,,[[
#include <stdint.h>
]])

#-------------------------------------------
#     In OS/390 struct pwd has no pw_gecos field
#-------------------------------------------

AC_CACHE_CHECK([pw_gecos in struct pwd], tcl_cv_pwd_pw_gecos, [
    AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[#include <pwd.h>]], [[struct passwd pwd; (void)pwd.pw_gecos;]])],[tcl_cv_pwd_pw_gecos=yes],[tcl_cv_pwd_pw_gecos=no])])
AS_IF([test $tcl_cv_pwd_pw_gecos = yes], [
    AC_DEFINE(HAVE_PW_GECOS, 1, [Does struct password have a pw_gecos field?])
])

#--------------------------------------------------------------------
#	On Mac OS X, we can build either with X11 or with Aqua
#--------------------------------------------------------------------

AS_IF([test "`uname -s`" = "Darwin" ], [
    AC_MSG_CHECKING([whether to use Aqua])
    AC_ARG_ENABLE(aqua,
	AS_HELP_STRING([--enable-aqua=yes|no],
	    [use Aqua windowingsystem on Mac OS X (default: no)]),
	[tk_aqua=$enableval], [tk_aqua=no])
    AS_IF([test $tk_aqua = yes -o $tk_aqua = cocoa], [
	tk_aqua=yes
	AS_IF([test $tcl_corefoundation = no], [
	    AC_MSG_WARN([Aqua can only be used when CoreFoundation is available])
	    tk_aqua=no
	])
	AS_IF([test ! -d /System/Library/Frameworks/Cocoa.framework], [
	    AC_MSG_WARN([Aqua can only be used when Cocoa is available])
	    tk_aqua=no
	])
	AS_IF([test "`uname -r | awk -F. '{print [$]1}'`" -lt 9], [
	    AC_MSG_WARN([Aqua requires Mac OS X 10.5 or later])
	    tk_aqua=no
	])
    ])
    AC_MSG_RESULT([$tk_aqua])
    AS_IF([test $tk_aqua = no], [
	# check if weak linking whole libraries is possible.
	AC_CACHE_CHECK([if ld accepts -weak-l flag], tcl_cv_ld_weak_l, [
	    hold_ldflags=$LDFLAGS
	    LDFLAGS="$LDFLAGS -Wl,-weak-lm"
	    AC_LINK_IFELSE([AC_LANG_PROGRAM([[#include <math.h>]], [[double f = sin(1.0);]])],
	    [tcl_cv_ld_weak_l=yes],[tcl_cv_ld_weak_l=no])
	    LDFLAGS=$hold_ldflags])
    ])
    AC_CHECK_HEADERS(AvailabilityMacros.h)
], [
    tk_aqua=no
])

#--------------------------------------------------------------------
#       Parse --enable-accessibility early: the Wayland block below
#       runs before the main accessibility check, so it must already
#       know whether accessibility was disabled. Default: yes.
#       The main check later reuses this value and does not re-parse.
#       Do NOT pre-initialize enable_accessibility here: autoconf
#       treats a set (even empty) variable as user-supplied, so the
#       AC_ARG_ENABLE default ("yes") would never be applied and the
#       accessibility check would be skipped entirely on X11.
#--------------------------------------------------------------------
AC_ARG_ENABLE(accessibility,
    AS_HELP_STRING([--enable-accessibility],
        [enable accessibility support using ATK/Atk-bridge and libspeechd (default: yes)]),
    [enable_accessibility=$enableval], [enable_accessibility="yes"])

#--------------------------------------------------------------------
#       Check for Wayland support (non-X11 backend)
#--------------------------------------------------------------------

WAYLAND_CLIENT_CFLAGS=""
WAYLAND_CLIENT_LIBS=""
WAYLAND_EGL_CFLAGS=""
WAYLAND_EGL_LIBS=""
XKBCOMMON_CFLAGS=""
XKBCOMMON_LIBS=""
GLFW_CFLAGS=""
GLFW_LIBS=""
LIBDECOR_CFLAGS=""
LIBDECOR_LIBS=""
GLES_CFLAGS=""
GLES_LIBS=""
SDBUSD_CFLAGS=""
SDBUSD_LIBS=""
FONTCONFIG_CFLAGS=""
FONTCONFIG_LIBS=""
WAYLAND_CFLAGS=""
WAYLAND_LIBS=""
TK_USE_WAYLAND=""

if test $tk_aqua = no; then
    AC_MSG_CHECKING([whether to use Wayland])
    AC_ARG_ENABLE(wayland,
        AS_HELP_STRING([--enable-wayland],
            [use Wayland (with GLFW) instead of X11 (default: off)]),
        [enable_wayland=$enableval], [enable_wayland=no])
    AC_MSG_RESULT([$enable_wayland])

    WAYLAND_CFLAGS=""
    WAYLAND_LIBS=""
    TK_USE_WAYLAND=0

    if test "$enable_wayland" = "yes"; then
        # When Wayland is enabled -> disable Xft explicitly
        enable_xft=no
        UNIX_FONT_OBJS=tkUnixFont.o

        # Immediately clear X11-related variables to prevent leakage
        XLIBSW=""
        XINCLUDES=""

        #--------------------------------------------------------------------
        # Check for wayland-egl (HARD dependency)
        #--------------------------------------------------------------------
        AC_MSG_CHECKING([for wayland-egl >= 1.18])
        if pkg-config --exists "wayland-egl >= 1.18"; then
            AC_MSG_RESULT([yes])
            WAYLAND_EGL_CFLAGS="$(pkg-config --cflags wayland-egl)"
            WAYLAND_EGL_LIBS="$(pkg-config --libs wayland-egl)"
            found_wayland_egl=yes
            AC_DEFINE([HAVE_WAYLAND_EGL], [1], [Define if wayland-egl is available])
        else
            AC_MSG_RESULT([no])
            AC_MSG_ERROR([wayland-egl >= 1.18 is required when building the Wayland backend.
Please install libwayland development package:
  - Debian/Ubuntu:   sudo apt install libwayland-dev
  - Fedora/RHEL:     sudo dnf install wayland-devel
  - Arch:            sudo pacman -S wayland])
        fi

        #--------------------------------------------------------------------
        # Check for wayland-egl headers (must be present)
        #--------------------------------------------------------------------
        AC_MSG_CHECKING([for wayland-egl.h header])
        AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[
            #include <wayland-egl.h>
        ]], [[
            struct wl_egl_window *win = NULL;
            (void)win;
        ]])], [
            AC_MSG_RESULT([yes])
            AC_DEFINE([HAVE_WAYLAND_EGL_H], [1], [Define if <wayland-egl.h> is available])
        ], [
            AC_MSG_RESULT([no])
            AC_MSG_ERROR([<wayland-egl.h> header not found.
Please install libwayland-egl development package:
  - Debian/Ubuntu:   sudo apt install libwayland-egl1
  - Fedora/RHEL:     sudo dnf install wayland-devel
  - Arch:            sudo pacman -S wayland])
        ])

        # Wayland-related dependencies (client, cursor, protocols)
        AC_MSG_CHECKING([for wayland-client and wayland-cursor >= 1.18])
        if pkg-config --exists "wayland-client >= 1.18" \
           && pkg-config --exists "wayland-cursor >= 1.18"; then
            AC_MSG_RESULT([yes])
            WAYLAND_CLIENT_CFLAGS="$(pkg-config --cflags wayland-client wayland-cursor)"
            WAYLAND_CLIENT_LIBS="$(pkg-config --libs wayland-client wayland-cursor)"
            found_wayland=yes
            AC_DEFINE([TK_USE_WAYLAND], [1], [Define if wayland-client and wayland-cursor are available])
        else
            AC_MSG_RESULT([no])
            AC_MSG_ERROR([wayland-client >= 1.18 and wayland-cursor >= 1.18 are required when building the Wayland backend.
Please install libwayland development package:
  - Debian/Ubuntu:   sudo apt install libwayland-dev
  - Fedora/RHEL:     sudo dnf install wayland-devel
  - Arch:            sudo pacman -S wayland])
        fi

        AC_MSG_CHECKING([for xkbcommon >= 0.5.0])
        if pkg-config --exists "xkbcommon >= 0.5.0"; then
            AC_MSG_RESULT([yes])
            XKBCOMMON_CFLAGS="`pkg-config --cflags xkbcommon`"
            XKBCOMMON_LIBS="`pkg-config --libs xkbcommon`"
            found_xkbcommon=yes
            AC_DEFINE([HAVE_XKBCOMMON], [1], [Define if xkbcommon is available])
        else
            AC_MSG_RESULT([no])
            AC_MSG_ERROR([xkbcommon >= 0.5.0 is required when building the Wayland backend.
Please install libxkbcommon development package:
  - Debian/Ubuntu:   sudo apt install libxkbcommon-dev
  - Fedora/RHEL:     sudo dnf install libxkbcommon-devel
  - Arch:            sudo pacman -S libxkbcommon])
        fi

        AC_MSG_CHECKING([for glfw3 >= 3.4 with Wayland support])
        if pkg-config --exists "glfw3 >= 3.4"; then
            AC_MSG_RESULT([glfw3 found])
            GLFW_CFLAGS="$(pkg-config --cflags glfw3)"
            GLFW_LIBS="$(pkg-config --libs glfw3)"
            GLFW_LIBS="$GLFW_LIBS -lEGL"
            GLFW_CFLAGS="$GLFW_CFLAGS -DGLFW_EXPOSE_NATIVE_WAYLAND -DGLFW_EXPOSE_NATIVE_EGL"
            if pkg-config --exists wayland-client; then
                found_glfw=yes
                AC_DEFINE([HAVE_GLFW], [1], [Define if glfw3 with Wayland support is available])
            else
                found_glfw=no
                AC_MSG_ERROR([GLFW found but Wayland support not detected (missing wayland-client)
Please rebuild GLFW with Wayland support enabled.])
                GLFW_CFLAGS=""
                GLFW_LIBS=""
            fi
        else
            AC_MSG_RESULT([glfw3 not found])
            found_glfw=no
            AC_MSG_ERROR([glfw3 >= 3.4 with Wayland support is required when building the Wayland backend.
Please install GLFW development package with Wayland support:
  - Debian/Ubuntu:   sudo apt install libglfw3-dev
  - Fedora/RHEL:     sudo dnf install glfw-devel
  - Arch:            sudo pacman -S glfw-wayland])
        fi

        #--------------------------------------------------------------------
        # Check for libdecor (client-side decorations) – hard requirement
        #--------------------------------------------------------------------
        AC_MSG_CHECKING([for libdecor-0 >= 0.1.0])
        if pkg-config --exists "libdecor-0 >= 0.1.0"; then
            AC_MSG_RESULT([yes])
            LIBDECOR_CFLAGS="$(pkg-config --cflags libdecor-0)"
            LIBDECOR_LIBS="$(pkg-config --libs libdecor-0)"
            found_libdecor=yes
            AC_DEFINE([HAVE_LIBDECOR], [1], [Define if libdecor-0 is available for client-side decorations on Wayland])
        else
            AC_MSG_RESULT([no])
            AC_MSG_ERROR([libdecor-0 >= 0.1.0 is required when building the Wayland backend.
Please install the libdecor development package (usually libdecor-0-dev on Debian/Ubuntu or libdecor-devel on Fedora).
Without client-side decorations most Wayland compositors will show broken or missing window decorations.])
        fi

        # OpenGL ES support (required for NanoVG rendering)
        AC_MSG_CHECKING([for OpenGL ES 3.0 (glesv2)])
        if pkg-config --exists glesv2; then
            AC_MSG_RESULT([yes (via pkg-config)])
            GLES_CFLAGS="$(pkg-config --cflags glesv2)"
            GLES_LIBS="$(pkg-config --libs glesv2)"
            found_gles=yes
            AC_DEFINE([HAVE_GLES], [1], [Define if OpenGL ES is available])
        else
            AC_MSG_RESULT([pkg-config not found, checking for library directly])
            AC_CHECK_HEADER([GLES3/gl3.h], [have_gles_header=yes], [have_gles_header=no])
            AC_CHECK_LIB([GLESv2], [glGetString], [have_gles_lib=yes], [have_gles_lib=no])
            if test "$have_gles_header" = yes && test "$have_gles_lib" = yes; then
                AC_MSG_NOTICE([OpenGL ES library found])
                GLES_CFLAGS=""
                GLES_LIBS="-lGLESv2"
                found_gles=yes
                AC_DEFINE([HAVE_GLES], [1], [Define if OpenGL ES is available])
            else
                AC_MSG_RESULT([no])
                GLES_CFLAGS=""
                GLES_LIBS=""
                found_gles=no
                AC_MSG_ERROR([OpenGL ES (glesv2) is required when building the Wayland backend.
Please install OpenGL ES development package:
  - Debian/Ubuntu:   sudo apt install libgles2-mesa-dev
  - Fedora/RHEL:     sudo dnf install mesa-libGLES-devel
  - Arch:            sudo pacman -S mesa])
            fi
        fi

        # sd-bus (system tray)
        AC_MSG_CHECKING([for sd-bus (system tray/status notifier support)])
        SDBUSD_CFLAGS=""
        SDBUSD_LIBS=""
        found_sdbus=no
        if pkg-config --exists "libsystemd" 2>/dev/null; then
            AC_MSG_RESULT([yes])
            SDBUSD_CFLAGS="`pkg-config --cflags libsystemd`"
            SDBUSD_LIBS="`pkg-config --libs libsystemd`"
            found_sdbus=yes
            AC_DEFINE([HAVE_SD_BUS], 1,
                [Define to 1 if sd-bus (libsystemd) is available (D-Bus system tray support)])
        else
            AC_MSG_RESULT([no])
            AC_MSG_ERROR([sd-bus (libsystemd) is required when building the Wayland backend.
Please install libsystemd development package:
  - Debian/Ubuntu:   sudo apt install libsystemd-dev
  - Fedora/RHEL:     sudo dnf install systemd-devel
  - Arch:            sudo pacman -S systemd-libs])
        fi

        # fontconfig
        AC_MSG_CHECKING([for fontconfig >= 2.12 (Wayland font support)])
        if pkg-config --exists "fontconfig >= 2.12"; then
            AC_MSG_RESULT([yes])
            FONTCONFIG_CFLAGS="`pkg-config --cflags fontconfig`"
            FONTCONFIG_LIBS="`pkg-config --libs fontconfig`"
            found_fontconfig=yes
            AC_DEFINE([HAVE_FONTCONFIG], [1], [Define if fontconfig is available for Wayland])
        else
            AC_MSG_RESULT([no])
            AC_MSG_ERROR([fontconfig >= 2.12 is required when building the Wayland backend.
Please install fontconfig development package:
  - Debian/Ubuntu:   sudo apt install libfontconfig-dev
  - Fedora/RHEL:     sudo dnf install fontconfig-devel
  - Arch:            sudo pacman -S fontconfig])
        fi

        #--------------------------------------------------------------------
        # HarfBuzz — REQUIRED for Wayland (text shaping), minimum 2.8.2
        #--------------------------------------------------------------------
        AC_MSG_CHECKING([for HarfBuzz >= 2.8.2 (required for Wayland text shaping)])
        if pkg-config --exists "harfbuzz >= 2.8.2"; then
            HB_VERSION=`pkg-config --modversion harfbuzz 2>/dev/null || echo "0.0.0"`
            AC_MSG_RESULT([found version $HB_VERSION])
            HB_CFLAGS=`pkg-config --cflags harfbuzz`
            HB_LIBS=`pkg-config --libs harfbuzz`
            found_harfbuzz=yes
            AC_DEFINE([HAVE_HARFBUZZ], [1], [Define if HarfBuzz is available for text shaping])
        else
            AC_MSG_RESULT([no])
            AC_MSG_ERROR([HarfBuzz >= 2.8.2 is required when building the Wayland backend.
Please install the HarfBuzz development package:
  - Debian/Ubuntu:   sudo apt install libharfbuzz-dev
  - Fedora/RHEL:     sudo dnf install harfbuzz-devel
  - Arch:            sudo pacman -S harfbuzz])
        fi
        AC_SUBST([HB_CFLAGS])
        AC_SUBST([HB_LIBS])

        #--------------------------------------------------------------------
        # ATK / Atk-bridge — REQUIRED for Wayland accessibility, but
        # ONLY when accessibility is enabled. With
        # --disable-accessibility, skip this check entirely: do not
        # require ATK, do not define HAVE_ATK, and do not add ATK to
        # WAYLAND_CFLAGS/WAYLAND_LIBS below.
        # Pure GLib/GObject based; no X11 dependency.
        #--------------------------------------------------------------------
        AS_IF([test "$enable_accessibility" = "yes"], [
            AC_MSG_CHECKING([for ATK and Atk-bridge (Wayland accessibility)])
            if pkg-config --exists atk && pkg-config --exists atk-bridge-2.0; then
                AC_MSG_RESULT([yes])
                ATK_CFLAGS="`pkg-config --cflags atk atk-bridge-2.0`"
                ATK_LIBS="`pkg-config --libs atk atk-bridge-2.0`"
                found_atk=yes
                AC_DEFINE([HAVE_ATK], [1],
                    [Define if ATK and Atk-bridge are available])
            else
                AC_MSG_RESULT([no])
                found_atk=no
                AC_MSG_ERROR([ATK and Atk-bridge are required when building the Wayland backend with accessibility enabled.
Please install the ATK and at-spi2-atk development packages:
  - Debian/Ubuntu:   sudo apt install libatk1.0-dev libatk-bridge2.0-dev
  - Fedora/RHEL:     sudo dnf install atk-devel at-spi2-atk-devel
  - Arch:            sudo pacman -S atk at-spi2-atk])
            fi
        ], [
            AC_MSG_NOTICE([accessibility disabled (--disable-accessibility): skipping ATK/Atk-bridge check for Wayland])
            found_atk=no
            ATK_CFLAGS=""
            ATK_LIBS=""
        ])
        AC_SUBST([ATK_CFLAGS])
        AC_SUBST([ATK_LIBS])

        #--------------------------------------------------------------------
        # NanoVG is bundled in the wayland source tree, so no external check needed.
        #--------------------------------------------------------------------
        AC_MSG_NOTICE([NanoVG will be built from bundled sources in wayland/nanovg.c])

        # Final check — everything must be present. ATK counts only
        # when accessibility is enabled; with --disable-accessibility
        # found_atk=no must not fail the Wayland build.
        AS_IF([test "$enable_accessibility" != "yes" -o "$found_atk" = "yes"], [
            wayland_atk_ok=yes
        ], [
            wayland_atk_ok=no
        ])
        if test "$found_wayland" = yes \
           && test "$found_wayland_egl" = yes \
           && test "$found_xkbcommon" = yes \
           && test "$found_glfw" = yes \
           && test "$found_libdecor" = yes \
           && test "$found_gles" = yes \
           && test "$found_fontconfig" = yes \
           && test "$found_sdbus" = yes \
           && test "$found_harfbuzz" = yes \
           && test "$wayland_atk_ok" = yes; then

            TK_USE_WAYLAND=1

            WAYLAND_CFLAGS="$WAYLAND_CLIENT_CFLAGS $WAYLAND_EGL_CFLAGS $XKBCOMMON_CFLAGS $GLFW_CFLAGS $LIBDECOR_CFLAGS $GLES_CFLAGS $FONTCONFIG_CFLAGS $SDBUSD_CFLAGS $HB_CFLAGS $ATK_CFLAGS"
            WAYLAND_LIBS="$WAYLAND_CLIENT_LIBS $WAYLAND_EGL_LIBS $LIBDECOR_LIBS $HB_LIBS $ATK_LIBS"
            # NOTE: libspeechd is NOT added here.  It is added to LIBS
            # after the accessibility check below, only if enabled.
            AC_DEFINE([TK_USE_WAYLAND], [1], [Define if building with Wayland backend])
            TK_WINDOWINGSYSTEM=WAYLAND

            AS_IF([test "$enable_accessibility" = "yes"], [AC_MSG_NOTICE([Wayland backend enabled with GLFW + libdecor + OpenGL ES + fontconfig + sd-bus + wayland-egl + HarfBuzz + ATK + native clipboard])], [AC_MSG_NOTICE([Wayland backend enabled with GLFW + libdecor + OpenGL ES + fontconfig + sd-bus + wayland-egl + HarfBuzz + native clipboard (accessibility disabled)])])
        else
            AC_MSG_ERROR([Wayland backend requested but one or more required components missing.

Required (all mandatory when --enable-wayland is used):
  - wayland-client >= 1.18
  - wayland-cursor >= 1.18
  - wayland-egl >= 1.18
  - xkbcommon >= 0.5.0
  - glfw3 >= 3.4 with Wayland support
  - libdecor-0 >= 0.1.0
  - glesv2 (OpenGL ES 3.0)
  - fontconfig >= 2.12
  - libsystemd (sd-bus)
  - HarfBuzz >= 2.8.2
  - ATK + Atk-bridge (accessibility; only when --enable-accessibility)
  - wayland-protocols

On Debian/Ubuntu:
  sudo apt install wayland-protocols libwayland-dev \
    libxkbcommon-dev libglfw3-dev libgles2-mesa-dev \
    libdecor-0-dev libfontconfig-dev libsystemd-dev \
    libharfbuzz-dev libatk1.0-dev libatk-bridge2.0-dev \
    libwayland-egl1
])
        fi
    fi


    # Force-disable X11 linkage variables when Wayland is active
    if test "$enable_wayland" = "yes"; then
        AC_MSG_NOTICE([Wayland selected → clearing X11 linkage variables (XLIBSW, XINCLUDES)])
        XLIBSW=""
        XINCLUDES=""
        enable_xft=no
        enable_xss=no
        enable_xrandr=no
        enable_xrender=no
        AC_DEFINE([X11_BACKEND_DISABLED_FOR_WAYLAND], [1],
            [X11 support deliberately disabled because Wayland backend is active])
    fi
fi

# Wayland variables are referenced unconditionally in Makefile.in
# (CC_SWITCHES, DEPEND_SWITCHES, WAYLAND_INCLUDES, WAYLAND_CFLAGS/LIBS),
# so they must be substituted on EVERY build, including Aqua and plain X11.
# AC_SUBST inside 'if $tk_aqua = no' / 'if $enable_wayland = yes' never runs
# there, leaving literal @VAR@ in the generated Makefile which clang then
# tries to open as filenames. Initialised to "" above; filled in only when
# --enable-wayland actually runs.
AC_SUBST([WAYLAND_CLIENT_CFLAGS])
AC_SUBST([WAYLAND_CLIENT_LIBS])
AC_SUBST([WAYLAND_EGL_CFLAGS])
AC_SUBST([WAYLAND_EGL_LIBS])
AC_SUBST([XKBCOMMON_CFLAGS])
AC_SUBST([XKBCOMMON_LIBS])
AC_SUBST([GLFW_CFLAGS])
AC_SUBST([GLFW_LIBS])
AC_SUBST([LIBDECOR_CFLAGS])
AC_SUBST([LIBDECOR_LIBS])
AC_SUBST([GLES_CFLAGS])
AC_SUBST([GLES_LIBS])
AC_SUBST([SDBUSD_CFLAGS])
AC_SUBST([SDBUSD_LIBS])
AC_SUBST([FONTCONFIG_CFLAGS])
AC_SUBST([FONTCONFIG_LIBS])
AC_SUBST([WAYLAND_CFLAGS])
AC_SUBST([WAYLAND_LIBS])
AC_SUBST([TK_USE_WAYLAND])

AS_IF([test $tk_aqua = yes], [
    AC_DEFINE(MAC_OSX_TK, 1, [Are we building TkAqua?])
    LIBS="$LIBS -framework Cocoa -framework Carbon -framework IOKit -framework QuartzCore -framework Security -framework CoreGraphics"
    AS_IF([test -d "/System/Library/Frameworks/UniformTypeIdentifiers.framework"], [
	LIBS="$LIBS -weak_framework UniformTypeIdentifiers"
    ])
    EXTRA_CC_SWITCHES='-x objective-c'
    TK_WINDOWINGSYSTEM=AQUA
    AS_IF([test -n "${enable_symbols}" -a "${enable_symbols}" != no], [
	AC_DEFINE(TK_MAC_DEBUG, 1, [Are TkAqua debug messages enabled?])
    ])
], [
    # Final windowing system decision
    if test "$enable_wayland" = "yes"; then
        TK_WINDOWINGSYSTEM=WAYLAND
		WAYLAND_LDFLAGS="-Wl,-Bsymbolic-functions"
		AC_SUBST(WAYLAND_LDFLAGS)

    else
        TK_WINDOWINGSYSTEM=X11
        WAYLAND_LDFLAGS=""
		AC_SUBST(WAYLAND_LDFLAGS)
        SC_PATH_X
    fi
])

#--------------------------------------------------------------------
#	Freedesktop.org desktop entry (.desktop file) and icon.
#	This is only meaningful for the X11 and Wayland windowing
#	systems; on Aqua, application launching is instead handled
#	via the Info.plist/Wish.app bundle machinery above, so the
#	desktop entry is neither generated nor installed there.
#--------------------------------------------------------------------

if test $tk_aqua = no; then
    AC_CONFIG_FILES([tk.desktop:../unix/desktop.in])
    INSTALL_DESKTOP_ENTRY=install-desktop-entry
else
    INSTALL_DESKTOP_ENTRY=
fi
AC_SUBST(INSTALL_DESKTOP_ENTRY)

#--------------------------------------------------------------------
#	Various manipulations on the search path used at runtime to
#	find shared libraries:
#	1. If the X library binaries are in a non-standard directory,
#	   add the X library location into that search path.
#	2. On systems such as AIX and Ultrix that use "-L" as the
#	   search path option, colons cannot be used to separate
#	   directories from each other. Change colons to " -L".
#	3. Create two sets of search flags, one for use in cc lines
#	   and the other for when the linker is invoked directly.  In
#	   the second case, '-Wl,' must be stripped off and commas must
#	   be replaced by spaces.
#--------------------------------------------------------------------

AS_IF([test "$TK_WINDOWINGSYSTEM" = "X11"], [
    AS_IF([test "x${x_libraries}" != "x"], [
      AS_IF([test "x${x_libraries}" != "xNONE"], [
        LIB_RUNTIME_DIR="${LIB_RUNTIME_DIR}:${x_libraries}"
      ])
    ])
])
AS_IF([test "${TCL_LD_SEARCH_FLAGS}" = '-L${LIB_RUNTIME_DIR}'], [
    LIB_RUNTIME_DIR=`echo ${LIB_RUNTIME_DIR} |sed -e 's/:/ -L/g'`
])

#--------------------------------------------------------------------
#	Check for the existence of various libraries.  The order here
#	is important, so that then end up in the right order in the
#	command line generated by make.  The -lsocket and -lnsl libraries
#	require a couple of special tricks:
#	1. Use "connect" and "accept" to check for -lsocket, and
#	   "gethostbyname" to check for -lnsl.
#	2. Use each function name only once:  can't redo a check because
#	   autoconf caches the results of the last check and won't redo it.
#	3. Use -lnsl and -lsocket only if they supply procedures that
#	   aren't already present in the normal libraries.  This is because
#	   IRIX 5.2 has libraries, but they aren't needed and they're
#	   bogus:  they goof up name resolution if used.
#	4. On some SVR4 systems, can't use -lsocket without -lnsl too.
#	   To get around this problem, check for both libraries together
#	   if -lsocket doesn't work by itself.
#--------------------------------------------------------------------

AS_IF([test $tk_aqua = no -a "$TK_WINDOWINGSYSTEM" = "X11"], [
    AC_CHECK_LIB(Xbsd, main, [LIBS="$LIBS -lXbsd"])
])

#--------------------------------------------------------------------
# One more check related to the X libraries. The standard releases
# of Ultrix don't support the "xauth" mechanism, so send won't work
# unless TK_NO_SECURITY is defined.  However, there are usually copies
# of the MIT X server available as well, which do support xauth.
# Check for the MIT stuff and use it if it exists.
#
# Note: can't use ac_check_lib macro (at least, not in Autoconf 2.1)
# because it can't deal with the "-" in the library name.
#--------------------------------------------------------------------

AS_IF([test -d /usr/include/mit -a $tk_aqua = no], [
    AC_MSG_CHECKING([MIT X libraries])
    tk_oldCFlags=$CFLAGS
    CFLAGS="$CFLAGS -I/usr/include/mit"
    tk_oldLibs=$LIBS
    LIBS="$LIBS -lX11-mit"
    AC_LINK_IFELSE([AC_LANG_PROGRAM([[
	#include <X11/Xlib.h>
    ]], [[
	XOpenDisplay(0);
    ]])],[
	AC_MSG_RESULT([yes])
	XLIBSW="-lX11-mit"
	XINCLUDES="-I/usr/include/mit"
    ],[AC_MSG_RESULT(no)])
    CFLAGS=$tk_oldCFlags
    LIBS=$tk_oldLibs
])

#--------------------------------------------------------------------
#	Check for freetype / fontconfig / Xft support and Bidirectional text
#--------------------------------------------------------------------

AS_IF([test "$TK_WINDOWINGSYSTEM" = "WAYLAND"], [
    #--------------------------------------------------------------------
    # Wayland bidi path: Xft is irrelevant; SheenBidi + HarfBuzz only.
    # fontconfig and HarfBuzz are already checked as part of the Wayland
    # dependency block above.
    #--------------------------------------------------------------------
    # Xft is an X11 library; it has no role in a Wayland build.
    # Set both to empty and substitute so tkConfig.sh.in / tk.pc.in expand
    # to empty strings rather than the raw @XFT_CFLAGS@ token.
    XFT_CFLAGS=""
    XFT_LIBS=""
    AC_SUBST(XFT_CFLAGS)
    AC_SUBST(XFT_LIBS)

    # HarfBuzz is already required and checked above for Wayland,
    # but we need to ensure HB_CFLAGS/HB_LIBS are substituted.
    # They are already set from the earlier check.
    AC_SUBST(HB_CFLAGS)
    AC_SUBST(HB_LIBS)

    # ATK is already required and checked above for Wayland,
    # but we need to ensure ATK_CFLAGS/ATK_LIBS are substituted.
    # They are already set from the earlier check.
    AC_SUBST([ATK_CFLAGS])
    AC_SUBST([ATK_LIBS])

    AC_MSG_CHECKING([whether to enable bidirectional (Bidi) text support (Wayland)])
    AC_ARG_ENABLE(bidi,
	AS_HELP_STRING([--enable-bidi],
	    [enable bidirectional/RTL text support using SheenBidi (default: yes)]),
	[enable_bidi=$enableval], [enable_bidi="yes"])
    AC_MSG_RESULT([$enable_bidi])

    if test "$enable_bidi" = "yes"; then
	BIDI_CFLAGS="-I${TK_SRC_DIR}/unix/bidi/Headers \
		     -I${TK_SRC_DIR}/unix/bidi/Source \
		     -I${TK_SRC_DIR}/unix/bidi \
		     -DSB_CONFIG_UNITY -DSB_CONFIG_EXPERIMENTAL_TEXT_API -w"
	AC_DEFINE(HAVE_BIDI, 1, [Define to 1 if bidirectional text support is enabled])
	# Wayland font backend: tkWaylandFont.c handles all text; SheenBidi is
	# unity-included by it directly.  tkUnixBidiFont.c is X11/Xft-dependent
	# and must never appear in a Wayland build.
	UNIX_FONT_OBJS="tkWaylandFont.o SheenBidi.o"
    else
	BIDI_CFLAGS=""
	UNIX_FONT_OBJS="tkWaylandFont.o"
    fi

    AC_SUBST(BIDI_CFLAGS)
    AC_SUBST(UNIX_FONT_OBJS)
    FONTSYSTEM="wayland"
    AC_SUBST(FONTSYSTEM)

], [test "$TK_WINDOWINGSYSTEM" = "X11"], [
  AS_IF([test $tk_aqua = no],[

    #--------------------------------------------------------------------
    # --enable-xft (default: yes)
    #--------------------------------------------------------------------
    AC_MSG_CHECKING([whether to use xft])
    AC_ARG_ENABLE(xft,
	AS_HELP_STRING([--enable-xft],
	    [use freetype/fontconfig/xft for antialiased fonts (default: yes)]),
	[enable_xft=$enableval], [enable_xft="yes"])
    AC_MSG_RESULT([$enable_xft])

    XFT_CFLAGS=""
    XFT_LIBS=""
    XFT_DEPS=""

    #--------------------------------------------------------------------
    # --enable-bidi (default: yes on X11) — forces Xft when enabled
    #--------------------------------------------------------------------
    AC_MSG_CHECKING([whether to enable bidirectional (Bidi) text support])
    AC_ARG_ENABLE(bidi,
	AS_HELP_STRING([--enable-bidi],
	    [enable bidirectional/RTL text support using SheenBidi + HarfBuzz (default: yes)]),
	[enable_bidi=$enableval], [enable_bidi="yes"])
    AC_MSG_RESULT([$enable_bidi])

    AS_IF([test "$enable_bidi" = "yes"],[
	AC_MSG_NOTICE([Bidi enabled: forcing Xft on as well])
	AS_IF([test "$enable_xft" = "no"], [
	   enable_xft=yes
	])

	BIDI_CFLAGS="-I${TK_SRC_DIR}/unix/bidi/Headers \
		     -I${TK_SRC_DIR}/unix/bidi/Source \
		     -I${TK_SRC_DIR}/unix/bidi \
		     -DSB_CONFIG_UNITY -DSB_CONFIG_EXPERIMENTAL_TEXT_API -w"
	AC_DEFINE(HAVE_BIDI, 1, [Define to 1 if bidirectional text support is enabled])
	UNIX_FONT_OBJS="tkUnixBidiFont.o SheenBidi.o"

	#--------------------------------------------------------------------
	# HarfBuzz - version check (minimum 2.8.2)
	#--------------------------------------------------------------------
	PKG_CHECK_MODULES([HB],[harfbuzz >= 2.8.2],[
	    AS_IF([test "$enable_bidi" = "yes"], [
		tk_oldCFlags=$CFLAGS
		tk_oldLibs=$LIBS
		CFLAGS="$CFLAGS $XINCLUDES $XFT_CFLAGS $HB_CFLAGS"
		LIBS="$tk_oldLibs $XFT_LIBS $HB_LIBS $XLIBSW"

		AC_CHECK_HEADER(hb.h, [], [
		    AC_MSG_ERROR([HarfBuzz header <hb.h> not found with $HB_CFLAGS])
		], [#include <X11/Xlib.h>])

		AC_CHECK_LIB(harfbuzz, hb_buffer_create, [], [
		    AC_MSG_ERROR([HarfBuzz library (libharfbuzz) not found or unusable])
		])

		CFLAGS=$tk_oldCFlags
		LIBS=$tk_oldLibs

		BIDI_CFLAGS="$BIDI_CFLAGS $HB_CFLAGS"
		AC_SUBST(HB_CFLAGS)
		AC_SUBST(HB_LIBS)
	    ])
	],[
	    PKG_CHECK_EXISTS([harfbuzz], [
		HB_VERSION=`$PKG_CONFIG --modversion harfbuzz 2>/dev/null`
		AC_MSG_WARN([HarfBuzz version $HB_VERSION is too old (need >= 2.8.2).])
		AC_MSG_WARN([Disabling bidirectional text support (--disable-bidi).])
		enable_bidi=no
	    ], [
		AC_MSG_ERROR([--enable-bidi requires HarfBuzz development files.
Please install the HarfBuzz development package:
  - Debian/Ubuntu:   sudo apt install libharfbuzz-dev
  - Fedora/RHEL:     sudo dnf install harfbuzz-devel
  - Arch:            sudo pacman -S harfbuzz
  - macOS (Homebrew): brew install harfbuzz])
	    ])
	])
    ])

    AS_IF([test "$enable_bidi" = "no"], [
	# Bidi disabled
	BIDI_CFLAGS=""
	HB_CFLAGS=""
	HB_LIBS=""
	AS_IF([test "$enable_xft" = "yes" ], [
	    UNIX_FONT_OBJS="tkUnixRFont.o"
	    AC_DEFINE(HAVE_XFT, 1, [Have we turned on XFT (antialiased fonts)?])
	], [
	    UNIX_FONT_OBJS="tkUnixFont.o"
	])
    ])

    # Now actually enable Xft if requested (or forced by bidi)
    AS_IF([test "$enable_xft" = "yes"],[
	found_xft="yes"

	XFT_CFLAGS=`xft-config --cflags 2>/dev/null` || found_xft="no"
	XFT_LIBS=`xft-config --libs 2>/dev/null` || found_xft="no"
	AS_IF([test "$found_xft" = "no"],[
	    PKG_CHECK_MODULES([XFT],[xft fontconfig],[found_xft=yes],[found_xft=no])
	])

	AC_MSG_RESULT([$found_xft])

	AS_IF([test "$found_xft" = "yes" ], [
	    tk_oldCFlags=$CFLAGS
	    CFLAGS="$CFLAGS $XINCLUDES $XFT_CFLAGS"
	    tk_oldLibs=$LIBS
	    LIBS="$tk_oldLibs $XFT_LIBS $XLIBSW"

	    AC_CHECK_HEADER(X11/Xft/Xft.h, [], [found_xft=no], [#include <X11/Xlib.h>])

	    AS_IF([test "$found_xft" = "yes" ], [
		AC_CHECK_LIB(Xft, XftFontOpen, [], [found_xft=no])
	    ])

	    AS_IF([test "$found_xft" = "yes" ], [
		LIBS="$tk_oldLibs $XFT_LIBS $XLIBSW -lfontconfig"
		XFT_DEPS="xft"
		AC_CHECK_LIB(fontconfig, FcFontSort, [
		    XFT_LIBS="$XFT_LIBS -lfontconfig"
		    XFT_DEPS="$XFT_DEPS fontconfig"
		], [])
	    ])

	    CFLAGS=$tk_oldCFlags
	    LIBS=$tk_oldLibs
	])

	AS_IF([test "$found_xft" = "no" ], [
	    AS_IF([test "$enable_xft" = "yes" ], [
		AC_MSG_WARN([Can't find xft configuration or xft is unusable -- falling back to classic fonts])
	    ])
	    enable_xft=no
	    XFT_CFLAGS=""
	    XFT_LIBS=""
	    XFT_DEPS=""
	], [
	    enable_xft=yes
	])
    ])

    AC_SUBST(XFT_CFLAGS)
    AC_SUBST(XFT_LIBS)
    AC_SUBST(XFT_DEPS)

    #--------------------------------------------------------------------
    # HarfBuzz for X11 bidi text shaping
    #--------------------------------------------------------------------
    AC_MSG_CHECKING([whether to enable bidirectional (Bidi) text support])
    AC_ARG_ENABLE(bidi,
	AS_HELP_STRING([--enable-bidi],
	    [enable bidirectional/RTL text support using SheenBidi and HarfBuzz (default: yes)]),
	[enable_bidi=$enableval], [enable_bidi="yes"])
    AC_MSG_RESULT([$enable_bidi])

    BIDI_CFLAGS=""
    HB_CFLAGS=""
    HB_LIBS=""

    if test "$enable_bidi" = "yes"; then
	# Check for HarfBuzz (required for X11 bidi)
	AC_MSG_CHECKING([for HarfBuzz >= 2.8.2 (required for bidi text shaping)])
	if pkg-config --exists "harfbuzz >= 2.8.2"; then
	    HB_VERSION=`pkg-config --modversion harfbuzz 2>/dev/null || echo "0.0.0"`
	    AC_MSG_RESULT([found version $HB_VERSION])
	    HB_CFLAGS=`pkg-config --cflags harfbuzz`
	    HB_LIBS=`pkg-config --libs harfbuzz`
	    BIDI_CFLAGS="-I${TK_SRC_DIR}/unix/bidi/Headers \
			 -I${TK_SRC_DIR}/unix/bidi/Source \
			 -I${TK_SRC_DIR}/unix/bidi \
			 -DSB_CONFIG_UNITY -DSB_CONFIG_EXPERIMENTAL_TEXT_API -w"
	    AC_DEFINE(HAVE_BIDI, 1, [Define to 1 if bidirectional text support is enabled])
	    AC_DEFINE(HAVE_HARFBUZZ, 1, [Define if HarfBuzz is available for text shaping])
	    UNIX_FONT_OBJS="tkUnixBidiFont.o SheenBidi.o"
	else
	    AC_MSG_RESULT([no])
	    AC_MSG_ERROR([HarfBuzz >= 2.8.2 is required for bidi text support when building the X11 backend.
Please install the HarfBuzz development package:
  - Debian/Ubuntu:   sudo apt install libharfbuzz-dev
  - Fedora/RHEL:     sudo dnf install harfbuzz-devel
  - Arch:            sudo pacman -S harfbuzz
  - macOS (Homebrew): brew install harfbuzz])
	fi
    else
	AC_MSG_RESULT([no])
	BIDI_CFLAGS=""
	HB_CFLAGS=""
	HB_LIBS=""
	if test "$enable_xft" = "yes" ; then
	   UNIX_FONT_OBJS="tkUnixRFont.o"
	   AC_DEFINE(HAVE_XFT, 1, [Have we turned on XFT (antialiased fonts)?])
	else
	   UNIX_FONT_OBJS="tkUnixFont.o"
	fi
    fi

    AC_SUBST(BIDI_CFLAGS)
    AC_SUBST(UNIX_FONT_OBJS)
    AC_SUBST(HB_CFLAGS)
    AC_SUBST(HB_LIBS)

    # Set font system for pkgconfig
    AS_IF([test "$enable_bidi" = "yes"], [
	FONTSYSTEM="xft"
    ], [test "$enable_xft" = "yes" ], [
	FONTSYSTEM="xft"
    ], [
	FONTSYSTEM="core"
    ])
    AC_SUBST(FONTSYSTEM)
  ])
],[
    # Aqua (macOS) path
    enable_xft=no
    enable_bidi=no
    XFT_CFLAGS=""
    XFT_LIBS=""
    UNIX_FONT_OBJS="tkUnixFont.o"
    BIDI_CFLAGS=""
    HB_CFLAGS=""
    HB_LIBS=""
    FONTSYSTEM="core"
    AC_SUBST(XFT_CFLAGS)
    AC_SUBST(XFT_LIBS)
    AC_SUBST(BIDI_CFLAGS)
    AC_SUBST(UNIX_FONT_OBJS)
    AC_SUBST(HB_CFLAGS)
    AC_SUBST(HB_LIBS)
    AC_SUBST(FONTSYSTEM)
])

#--------------------------------------------------------------------
#	Check for the X RENDER extension client library (Xrender), used
#	to composite RGBA photo images server-side (TkpPutRGBAImage).
#	Xrender is X11-only; skip entirely for Wayland and Aqua.
#--------------------------------------------------------------------

XRENDER_CFLAGS=""
XRENDER_LIBS=""
AS_IF([test $tk_aqua = no -a "$TK_WINDOWINGSYSTEM" = "X11"],[
    AC_MSG_CHECKING([whether to use xrender])
    AC_ARG_ENABLE(xrender,
	AS_HELP_STRING([--enable-xrender],
	    [use Xrender to composite photo images with alpha (default: yes)]),
	[enable_xrender=$enableval], [enable_xrender="yes"])
    AC_MSG_RESULT([$enable_xrender])

    AS_IF([test "$enable_xrender" = "yes"],[
	PKG_CHECK_MODULES([XRENDER],[xrender],[found_xrender=yes],[found_xrender=no])
	AS_IF([test "$found_xrender" = "no" ], [
	    found_xrender="yes"
	    XRENDER_CFLAGS=""
	    XRENDER_LIBS="-lXrender"
	])

	tk_oldCFlags=$CFLAGS
	CFLAGS="$CFLAGS $XINCLUDES $XRENDER_CFLAGS"
	tk_oldLibs=$LIBS
	LIBS="$tk_oldLibs $XRENDER_LIBS $XLIBSW"

	AC_CHECK_HEADER(X11/extensions/Xrender.h, [], [found_xrender=no],
	    [#include <X11/Xlib.h>])
	AS_IF([test "$found_xrender" = "yes" ], [
	    AC_CHECK_LIB(Xrender, XRenderQueryExtension, [], [found_xrender=no])
	])

	CFLAGS=$tk_oldCFlags
	LIBS=$tk_oldLibs

	AS_IF([test "$found_xrender" = "yes" ], [
	    AC_DEFINE(HAVE_XRENDER, 1, [Have we turned on XRender (photo image compositing)?])
	], [
	    AC_MSG_WARN([Can't find xrender configuration -- photo images will composite in software])
	    enable_xrender=no
	    XRENDER_CFLAGS=""
	    XRENDER_LIBS=""
	])
    ])
], [
    # Wayland / Aqua: Xrender is irrelevant
    enable_xrender=no
])
AC_SUBST(XRENDER_CFLAGS)
AC_SUBST(XRENDER_LIBS)

#--------------------------------------------------------------------
#	Check for libcups support — allowed on both X11 and Wayland
#--------------------------------------------------------------------

AS_IF([test $tk_aqua = no], [
    AC_MSG_CHECKING([whether to use libcups])
    AC_ARG_ENABLE(libcups,
	AS_HELP_STRING([--enable-libcups],
	    [use libcups (default: on)]),
	[enable_libcups=$enableval], [enable_libcups="default"])
    CUPS_CFLAGS=""
    CUPS_LIBS=""
    AS_IF([test "$enable_libcups" = "no" ], [
	AC_MSG_RESULT([$enable_libcups])
    ], [
	found_cups=`cups-config 2>/dev/null`
	AS_IF([test "$found_cups" = ""], [
	    found_cups=no
	], [
	    found_cups=yes
	    CUPS_CFLAGS="-DHAVE_CUPS `cups-config --cflags`"
	    CUPS_LIBS="`cups-config --ldflags` `cups-config --libs`"
	])
	AC_MSG_RESULT([$found_cups])
	AS_IF([test "$found_cups" = "yes" ], [
	    tk_oldCFlags=$CFLAGS
	    CFLAGS="$CFLAGS $CUPS_CFLAGS"
	    tk_oldLibs=$LIBS
	    LIBS="$tk_oldLibs $CUPS_LIBS"
	    AC_CHECK_HEADER(cups/cups.h, [], [
		found_cups=no
		CUPS_CFLAGS=""
		CUPS_LIBS=""
	    ],[#include <cups/cups.h>])
	    AS_IF([test "$found_cups" = "yes" ], [
		AC_MSG_CHECKING([whether libcups can be linked])
		AC_LINK_IFELSE([AC_LANG_PROGRAM([[#include <cups/cups.h>]],
			[[cupsFreeDests(0, NULL);]])],
		    [AC_MSG_RESULT([yes])], [
		    AC_MSG_RESULT([no])
		    found_cups=no
		    CUPS_CFLAGS=""
		    CUPS_LIBS=""
		])
	    ])
	    CFLAGS=$tk_oldCFlags
	    LIBS=$tk_oldLibs
	])
    ])
    AC_SUBST(CUPS_CFLAGS)
    AC_SUBST(CUPS_LIBS)
])

#--------------------------------------------------------------------
#	Check for accessibility support (ATK + Atk-bridge AND libspeechd)
#
#	On X11, accessibility support is enabled by default.  When enabled,
#	BOTH ATK/Atk-bridge AND libspeechd are required.  If either of
#	them is missing, configure emits a warning, sets
#	enable_accessibility=no (equivalent to --disable-accessibility),
#	and the build continues without accessibility support.
#
#	Passing --disable-accessibility skips all checks entirely.
#--------------------------------------------------------------------

SPEECHD_CFLAGS=""
SPEECHD_LIBS=""

AS_IF([test "$tk_aqua" = no], [
  AC_MSG_CHECKING([whether to enable accessibility support])
  # Already parsed before the Wayland block (see above); do not re-parse
  # here, and do not blank ATK_CFLAGS/ATK_LIBS: on a Wayland build they
  # were already probed above and are already baked into
  # WAYLAND_CFLAGS/WAYLAND_LIBS. On X11 they are still empty here.
  AC_MSG_RESULT([$enable_accessibility])

  # On Wayland with accessibility enabled, ATK was already probed
  # above; skip the duplicate probe. On X11, probe it here.
  AS_IF([test "$enable_accessibility" = "yes" -a "$TK_WINDOWINGSYSTEM" != "WAYLAND"], [
    #------------------------------------------------------------------
    # ATK and Atk-bridge (required for accessibility)
    #------------------------------------------------------------------
    PKG_CHECK_MODULES([ATK], [atk atk-bridge-2.0], [], [
      AC_MSG_WARN([ATK and/or Atk-bridge were not found.])
      AC_MSG_WARN([Disabling accessibility support (--disable-accessibility).])
      AC_MSG_WARN([To enable accessibility, install the ATK development packages:])
      AC_MSG_WARN([  - Debian/Ubuntu:    sudo apt install libatk1.0-dev libatk-bridge2.0-dev])
      AC_MSG_WARN([  - Fedora/RHEL:      sudo dnf install atk-devel at-spi2-atk-devel])
      AC_MSG_WARN([  - Arch:             sudo pacman -S atk at-spi2-atk])
      AC_MSG_WARN([  - macOS (Homebrew): brew install atk at-spi2-atk])
      enable_accessibility=no
      ATK_CFLAGS=""
      ATK_LIBS=""
    ])
  ])

  #------------------------------------------------------------------
  # libspeechd (Speech Dispatcher) — required for accessibility
  #------------------------------------------------------------------
  AS_IF([test "$enable_accessibility" = "yes"], [
    PKG_CHECK_MODULES([SPEECHD], [speech-dispatcher], [], [
      AC_MSG_WARN([libspeechd (Speech Dispatcher) was not found.])
      AC_MSG_WARN([Disabling accessibility support (--disable-accessibility).])
      AC_MSG_WARN([To enable accessibility, install the Speech Dispatcher development package:])
      AC_MSG_WARN([  - Debian/Ubuntu:    sudo apt install libspeechd-dev])
      AC_MSG_WARN([  - Fedora/RHEL:      sudo dnf install speech-dispatcher-devel])
      AC_MSG_WARN([  - Arch:             sudo pacman -S speech-dispatcher])
      AC_MSG_WARN([  - macOS (Homebrew): brew install speech-dispatcher])
      enable_accessibility=no
      ATK_CFLAGS=""
      ATK_LIBS=""
      SPEECHD_CFLAGS=""
      SPEECHD_LIBS=""
    ])
  ])

  # Now that both checks have passed (or not), define the feature macros.
  AS_IF([test "$enable_accessibility" = "yes"], [
    AC_DEFINE([HAVE_ATK], [1], [Define if ATK and Atk-bridge are available])
    AC_DEFINE([HAVE_SPEECHD], [1], [Define if libspeechd is available])
  ])
], [
  enable_accessibility=no
])

AC_SUBST([enable_accessibility])
AC_SUBST([ATK_CFLAGS])
AC_SUBST([ATK_LIBS])
AC_SUBST([SPEECHD_CFLAGS])
AC_SUBST([SPEECHD_LIBS])

# Add libspeechd to the link line for X11 and Wayland builds, but only
# when accessibility is enabled (SPEECHD_LIBS is empty otherwise, and
# this block is skipped entirely for Aqua, where enable_accessibility=no).
# LIBS is used by both backends via @LIBS@ in Makefile.in, so a single
# append here covers X11 and Wayland with no hard-coded "-lspeechd".
AS_IF([test "$enable_accessibility" = "yes"], [
  AS_IF([test "$TK_WINDOWINGSYSTEM" = "X11" -o "$TK_WINDOWINGSYSTEM" = "WAYLAND"], [
    LIBS="$LIBS $SPEECHD_LIBS"
  ])
])

#--------------------------------------------------------------------
# XXX Do this last.
# It might modify XLIBSW which could affect other tests.
#
# Check whether the header and library for the XScreenSaver
# extension are available, and set HAVE_XSS if so.
# XScreenSaver is needed for Tk_GetUserInactiveTime().
#--------------------------------------------------------------------

AS_IF([test $tk_aqua = no -a "$TK_WINDOWINGSYSTEM" = "X11"], [
    tk_oldCFlags=$CFLAGS
    CFLAGS="$CFLAGS $XINCLUDES"
    tk_oldLibs=$LIBS
    LIBS="$tk_oldLibs $XLIBSW"
    xss_header_found=no
    xss_lib_found=no
    AC_MSG_CHECKING([whether to try to use XScreenSaver])
    AC_ARG_ENABLE(xss,
	AS_HELP_STRING([--enable-xss],
	    [use XScreenSaver for activity timer (default: on)]),
	[enable_xss=$enableval], [enable_xss=yes])
    AS_IF([test "$enable_xss" = "no" ], [
	AC_MSG_RESULT([$enable_xss])
    ], [
	AC_MSG_RESULT([$enable_xss])
	AC_CHECK_HEADER(X11/extensions/scrnsaver.h, [
	    xss_header_found=yes
	],,[#include <X11/Xlib.h>])
	AC_CHECK_FUNC(XScreenSaverQueryInfo,,[
	    AC_CHECK_LIB(Xext, XScreenSaverQueryInfo, [
		XLIBSW="$XLIBSW -lXext"
		xss_lib_found=yes
	    ], [
		AC_CHECK_LIB(Xss, XScreenSaverQueryInfo, [
		    AS_IF([test "$tcl_cv_ld_weak_l" = yes], [
			XLIBSW="$XLIBSW -Wl,-weak-lXss -lXext"
		    ], [
			XLIBSW="$XLIBSW -lXss -lXext"
		    ])
		    xss_lib_found=yes
		],, -lXext)
	    ])
	])
    ])
    AS_IF([test $enable_xss = yes -a $xss_lib_found = yes -a $xss_header_found = yes], [
	AC_DEFINE(HAVE_XSS, 1, [Is XScreenSaver available?])
    ])
    CFLAGS=$tk_oldCFlags
    LIBS=$tk_oldLibs
])

#--------------------------------------------------------------------
# Check whether the header and library for the XRandR extension are
# available, and set HAVE_XRANDR if so.  XRandR is used to track
# changes of the screen size.  XRandR is X11-only; skip entirely for
# Wayland and Aqua.
#--------------------------------------------------------------------

AS_IF([test $tk_aqua = no -a "$TK_WINDOWINGSYSTEM" = "X11"], [
    tk_oldCFlags=$CFLAGS
    CFLAGS="$CFLAGS $XINCLUDES"
    tk_oldLibs=$LIBS
    LIBS="$tk_oldLibs $XLIBSW"
    xrandr_header_found=no
    xrandr_lib_found=no
    AC_MSG_CHECKING([whether to try to use XRandR])
    AC_ARG_ENABLE(xrandr,
	AS_HELP_STRING([--enable-xrandr],
	    [use XRandR to track screen size changes (default: on)]),
	[enable_xrandr=$enableval], [enable_xrandr=yes])
    AS_IF([test "$enable_xrandr" = "no" ], [
	AC_MSG_RESULT([$enable_xrandr])
    ], [
	AC_MSG_RESULT([$enable_xrandr])
	AC_CHECK_HEADER(X11/extensions/Xrandr.h, [
	    xrandr_header_found=yes
	],,[#include <X11/Xlib.h>])
	AC_CHECK_LIB(Xrandr, XRRUpdateConfiguration, [
	    XLIBSW="$XLIBSW -lXrandr"
	    xrandr_lib_found=yes
	])
    ])
    AS_IF([test $enable_xrandr = yes -a $xrandr_lib_found = yes -a $xrandr_header_found = yes], [
	AC_DEFINE(HAVE_XRANDR, 1, [Is XRandR available?])
    ])
    CFLAGS=$tk_oldCFlags
    LIBS=$tk_oldLibs
])

#--------------------------------------------------------------------
#	The statements below define a collection of symbols related to
#	building libtk as a shared library instead of a static library.
#--------------------------------------------------------------------

eval eval "TK_UNSHARED_LIB_SUFFIX=${UNSHARED_LIB_SUFFIX}"
eval eval "TK_SHARED_LIB_SUFFIX=${SHARED_LIB_SUFFIX}"
AS_IF([test "$ac_cv_cygwin" = "yes" -a "$SHARED_BUILD" != "0"], [
eval "TK_LIB_FILE=cygtcl9tk${LIB_SUFFIX}"
EXTRA_INSTALL_BINARIES='$(INSTALL_LIBRARY) $(patsubst cyg%.dll,lib%.dll.a,${LIB_FILE}) "$(LIB_INSTALL_DIR)"'
], [
eval "TK_LIB_FILE=libtcl9tk${LIB_SUFFIX}"
])

eval "TK_LIB_FILE=${TK_LIB_FILE}"

# tkConfig.sh needs a version of the _LIB_SUFFIX that has been eval'ed
# since on some platforms TK_LIB_FILE contains shell escapes.

AS_IF([test "${SHARED_BUILD}" = "1" -a "${SHLIB_SUFFIX}" != ""], [
    SHLIB_LD_LIBS="\${TCL_STUB_LIB_SPEC} ${SHLIB_LD_LIBS}"
    TCL_STUB_FLAGS="-DUSE_TCL_STUBS"
])

# Note:  in the following variable, it's important to use the absolute
# path name of the Tcl directory rather than "..":  this is because
# AIX remembers this path and will attempt to use it at run-time to look
# up the Tcl library.

AS_IF([test -z "$TK_LIBRARY"], [TK_LIBRARY='$(prefix)/lib/tk$(VERSION)'])
PRIVATE_INCLUDE_DIR='$(includedir)'
HTML_DIR='$(DISTDIR)/html'
TK_PKG_DIR='tk$(VERSION)'
TK_RSRC_FILE='tk$(VERSION).rsrc'
WISH_RSRC_FILE='wish$(VERSION).rsrc'

AS_IF([test "`uname -s`" = "Darwin" ], [
    SC_ENABLE_FRAMEWORK
    TK_SHLIB_LD_EXTRAS="-compatibility_version ${TK_VERSION} -current_version ${TK_VERSION}`echo ${TK_PATCH_LEVEL} | awk ['{match($0, "\\\.[0-9]+"); print substr($0,RSTART,RLENGTH)}']`"
    TK_SHLIB_LD_EXTRAS="${TK_SHLIB_LD_EXTRAS}"' -install_name "${DYLIB_INSTALL_DIR}/${TK_LIB_FILE}" -unexported_symbols_list $$(f=$(TK_LIB_FILE).E && nm -gp tkMacOSX*.o 2>/dev/null | awk "/^[[0-9a-f]]+ . \.objc/ {print \$$3}" > $$f && nm -gjp "$(TCL_BIN_DIR)"/$(TCL_STUB_LIB_FILE) | grep ^_[[^_]] >> $$f && echo $$f)'
    echo "$LDFLAGS " | grep -q -- '-prebind ' && TK_SHLIB_LD_EXTRAS="${TK_SHLIB_LD_EXTRAS}"' -seg1addr 0xb000000'
    TK_SHLIB_LD_EXTRAS="${TK_SHLIB_LD_EXTRAS}"' -sectcreate __TEXT __info_plist Tk-Info.plist'
    EXTRA_WISH_LIBS='-sectcreate __TEXT __info_plist Wish-Info.plist'
    EXTRA_WISH_LIBS=${EXTRA_WISH_LIBS}' -sectcreate __TEXT __credits_html Credits.html'
    AS_IF([test "${SHARED_BUILD}" = "0"], [
	EXTRA_WISH_LIBS=${EXTRA_WISH_LIBS}' -ObjC'
    ])
    AC_CONFIG_FILES([Tk-Info.plist:../macosx/Tk-Info.plist.in Wish-Info.plist:../macosx/Wish-Info.plist.in Credits.html:../macosx/Credits.html.in])
    for l in ${LOCALES}; do CFBUNDLELOCALIZATIONS="${CFBUNDLELOCALIZATIONS}<string>$l</string>"; done
    TK_YEAR="`date +%Y`"
])

AS_IF([test "$FRAMEWORK_BUILD" = "1" ], [
    AC_DEFINE(TK_FRAMEWORK, 1, [Is Tk built as a framework?])
    AC_CONFIG_COMMANDS([Tk.framework], [n=Tk &&
	f=$n.framework && v=Versions/$VERSION &&
	rm -rf $f && mkdir -p $f/$v/Resources &&
	ln -s $v/$n $v/Resources $f && ln -s ../../../$n $f/$v &&
	ln -s ../../../../$n-Info.plist $f/$v/Resources/Info.plist &&
	if test $tk_aqua = yes; then ln -s ../../../../$n.rsrc $f/$v/Resources; fi &&
	unset n f v
    ], VERSION=${TK_VERSION} && tk_aqua=${tk_aqua})
    LD_LIBRARY_PATH_VAR="DYLD_FRAMEWORK_PATH"
    AS_IF([test "${libdir}" = '${exec_prefix}/lib'], [
	libdir="/Library/Frameworks"
    ])
    TK_LIB_FILE="Tk"
    TK_LIB_FLAG="-framework Tk"
    TK_BUILD_LIB_SPEC="-F`pwd | sed -e 's/ /\\\\ /g'` -framework Tk"
    TK_LIB_SPEC="-F${libdir} -framework Tk"
    libdir="${libdir}/Tk.framework/Versions/\${VERSION}"
    TK_LIBRARY="${libdir}/Resources/Scripts"
    TK_PKG_DIR="Resources/Scripts"
    TK_RSRC_FILE="Tk.rsrc"
    WISH_RSRC_FILE="Wish.rsrc"
    includedir="${libdir}/Headers"
    PRIVATE_INCLUDE_DIR="${libdir}/PrivateHeaders"
    HTML_DIR="${libdir}/Resources/Documentation/Reference/Tk"
    EXTRA_INSTALL="install-private-headers html-tk"
    EXTRA_BUILD_HTML='@ln -fs contents.htm "$(HTML_INSTALL_DIR)"/TkTOC.html'
    EXTRA_INSTALL_BINARIES='@echo "Installing Info.plist to $(LIB_INSTALL_DIR)/Resources/" && $(INSTALL_DATA_DIR) "$(LIB_INSTALL_DIR)/Resources" && $(INSTALL_DATA) Tk-Info.plist "$(LIB_INSTALL_DIR)/Resources/Info.plist"'
    EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Installing Credits.html to $(LIB_INSTALL_DIR)/Resources/" && $(INSTALL_DATA_DIR) "$(LIB_INSTALL_DIR)/Resources" && $(INSTALL_DATA) Credits.html "$(LIB_INSTALL_DIR)/Resources"'
    EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Installing license.terms to $(LIB_INSTALL_DIR)/Resources/" && $(INSTALL_DATA) "$(TOP_DIR)/license.terms" "$(LIB_INSTALL_DIR)/Resources"'
    AS_IF([test $tk_aqua = yes], [
	EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Installing Images to $(LIB_INSTALL_DIR)/Resources/" && $(INSTALL_DATA_DIR) "$(LIB_INSTALL_DIR)/Resources" && for i in Tk.tiff Tk.icns; do $(INSTALL_DATA) "$(MAC_OSX_DIR)/$$i" "$(LIB_INSTALL_DIR)/Resources"; done'
	EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Installing wish$(VERSION) script to $(INSTALL_ROOT)/'"${bindir}"'/" && $(INSTALL_DATA_DIR) "$(INSTALL_ROOT)/'"${bindir}"'" && printf > "$(INSTALL_ROOT)/'"${bindir}"'/wish$(VERSION)" "#!/bin/sh\n\"\$$(dirname \$$0)'"`eval d="${bindir}"; echo "$d" | sed -e 's#/[^/][^/]*#/..#g'`"'$(bindir)/Wish\" \"\$$@\"" && chmod +x "$(INSTALL_ROOT)/'"${bindir}"'/wish$(VERSION)"'
	bindir="${libdir}/Resources/Wish.app/Contents/MacOS"
	EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Installing Info.plist to $(BIN_INSTALL_DIR)/.." && $(INSTALL_DATA) Wish-Info.plist "$(BIN_INSTALL_DIR)/../Info.plist" && mv -f "$(BIN_INSTALL_DIR)/wish$(VERSION)" "$(BIN_INSTALL_DIR)/Wish"'
	EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Installing Wish.icns to $(BIN_INSTALL_DIR)/../Resources" && $(INSTALL_DATA_DIR) "$(BIN_INSTALL_DIR)/../Resources"'
	EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && $(INSTALL_DATA) "$(MAC_OSX_DIR)/Tk.icns" "$(BIN_INSTALL_DIR)/../Resources/Wish.icns"'
	EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Installing Wish.sdef to $(BIN_INSTALL_DIR)/../Resources" && $(INSTALL_DATA) "$(MAC_OSX_DIR)/Wish.sdef" "$(BIN_INSTALL_DIR)/../Resources"'
	EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Installing Credits.html to $(BIN_INSTALL_DIR)/../Resources" && $(INSTALL_DATA) Credits.html "$(BIN_INSTALL_DIR)/../Resources"'
    ])
    EXTRA_INSTALL_BINARIES="$EXTRA_INSTALL_BINARIES"' && echo "Finalizing Tk.framework" && rm -f "$(LIB_INSTALL_DIR)/../Current" && ln -s "$(VERSION)" "$(LIB_INSTALL_DIR)/../Current" && for f in "$(LIB_FILE)" tkConfig.sh Resources Headers PrivateHeaders; do rm -f "$(LIB_INSTALL_DIR)/../../$$f" && ln -s "Versions/Current/$$f" "$(LIB_INSTALL_DIR)/../.."; done && f="$(STUB_LIB_FILE)" && rm -f "$(LIB_INSTALL_DIR)/../../$$f" && ln -s "Versions/$(VERSION)/$$f" "$(LIB_INSTALL_DIR)/../.."'
    # Don't use AC_DEFINE for the following as the framework version define
    # needs to go into the Makefile even when using autoheader, so that we
    # can pick up a potential make override of VERSION. Also, don't put this
    # into CFLAGS as it should not go into tkConfig.sh
    EXTRA_CC_SWITCHES="$EXTRA_CC_SWITCHES"' -DTK_FRAMEWORK_VERSION=\"$(VERSION)\"'
], [
    AS_IF([test $tk_aqua = yes], [
	EXTRA_INSTALL_BINARIES='@echo "Installing Images to $(LIB_INSTALL_DIR)/" && $(INSTALL_DATA_DIR) "$(LIB_INSTALL_DIR)" && for i in Tk.tiff Tk.icns; do $(INSTALL_DATA) "$(MAC_OSX_DIR)/$$i" "$(LIB_INSTALL_DIR)"; done'
    ])
    eval libdir="$libdir"
    TK_LIB_FLAG="-ltcl9"
    AS_IF([test "${ac_cv_cygwin}" = "yes" -a "$SHARED_BUILD" = "1"], [
	TK_LIB_FLAG="${TK_LIB_FLAG}tk`echo ${TK_VERSION} | tr -d .`"
	TK_BUILD_LIB_SPEC="-L\$(TOP_DIR)/win ${TK_LIB_FLAG}"
    ], [
	AS_IF([test "${TCL_LIB_VERSIONS_OK}" = "ok"], [
	    TK_LIB_FLAG="${TK_LIB_FLAG}tk${TK_VERSION}"
	], [
	    TK_LIB_FLAG="${TK_LIB_FLAG}tk`echo ${TK_VERSION} | tr -d .`"
	])
	TK_BUILD_LIB_SPEC="-L`pwd | sed -e 's/ /\\\\ /g'` ${TK_LIB_FLAG}"
    ])
    TK_LIB_SPEC="-L${libdir} ${TK_LIB_FLAG}"
])

#--------------------------------------------------------------------
#	Zipfs support - Tip 430
#--------------------------------------------------------------------
AC_ARG_ENABLE(zipfs,
    AS_HELP_STRING([--enable-zipfs],[build with Zipfs support (default: on)]),
    [tcl_ok=$enableval], [tcl_ok=yes])
AS_IF([test "$tcl_ok" = "yes" -a "x$enable_framework" != "xyes"], [
    AX_CC_FOR_BUILD
    SC_ZIPFS_SUPPORT
	ZIPFS_BUILD=1
	TK_ZIP_FILE=libtk${TK_MAJOR_VERSION}.${TK_MINOR_VERSION}${TK_PATCH_LEVEL}.zip
], [
	ZIPFS_BUILD=0
	TK_ZIP_FILE=
])
AC_MSG_CHECKING([for building with zipfs])
AS_IF([test "${ZIPFS_BUILD}" = 1], [
    AS_IF([test "${SHARED_BUILD}" = 0], [
       ZIPFS_BUILD=2;
       AC_DEFINE(ZIPFS_BUILD, 2, [Are we building with zipfs enabled?])
       INSTALL_LIBRARIES=install-demos
       AC_MSG_RESULT([yes])
    ], [
       AC_DEFINE(ZIPFS_BUILD, 1, [Are we building with zipfs enabled?])
       INSTALL_LIBRARIES=install-demos
       AC_MSG_RESULT([yes])
    ])
], [
AC_MSG_RESULT([no])
INSTALL_LIBRARIES=install-libraries
INSTALL_MSGS=install-msgs
])
AC_SUBST(ZIPFS_BUILD)
AC_SUBST(TCL_SHARED_BUILD)
AC_SUBST(TK_ZIP_FILE)
AC_SUBST(INSTALL_LIBRARIES)
AC_SUBST(INSTALL_MSGS)

#--------------------------------------------------------------------
#       The statements below define various symbols relating to Tk
#       stub support.
#--------------------------------------------------------------------

TK_STUB_LIB_FILE="libtkstub.a"
TK_STUB_LIB_FLAG="-ltkstub"
eval "TK_STUB_LIB_DIR=\"${libdir}\""

TK_BUILD_STUB_LIB_SPEC="-L`pwd | sed -e 's/ /\\\\ /g'` ${TK_STUB_LIB_FLAG}"
TK_STUB_LIB_SPEC="-L${TK_STUB_LIB_DIR} ${TK_STUB_LIB_FLAG}"
TK_BUILD_STUB_LIB_PATH="`pwd`/${TK_STUB_LIB_FILE}"
TK_STUB_LIB_PATH="${TK_STUB_LIB_DIR}/${TK_STUB_LIB_FILE}"

eval "TK_INCLUDE_SPEC=\"-I${includedir}\""

#------------------------------------------------------------------------
# Demo dir
#------------------------------------------------------------------------

AS_IF([test x"${DEMO_DIR}" = x], [DEMO_DIR='$(TK_LIBRARY)/demos'])
eval "TK_DEMO_DIR=\"`echo ${DEMO_DIR} | tr '()' '{}'`\""
AC_SUBST(DEMO_DIR)
AC_SUBST(TK_DEMO_DIR)

TK_SHARED_BUILD=${SHARED_BUILD}

AC_SUBST(TK_VERSION)
AC_SUBST(TK_MAJOR_VERSION)
AC_SUBST(TK_MINOR_VERSION)
AC_SUBST(TK_PATCH_LEVEL)
AC_SUBST(TK_YEAR)

AC_SUBST(TK_LIB_FILE)
AC_SUBST(TK_LIB_FLAG)
AC_SUBST(TK_LIB_SPEC)
AC_SUBST(TK_STUB_LIB_FILE)
AC_SUBST(TK_STUB_LIB_FLAG)
AC_SUBST(TK_STUB_LIB_SPEC)
AC_SUBST(TK_STUB_LIB_PATH)
AC_SUBST(TK_INCLUDE_SPEC)
AC_SUBST(TK_BUILD_STUB_LIB_SPEC)
AC_SUBST(TK_BUILD_STUB_LIB_PATH)

AC_SUBST(TK_SRC_DIR)

AC_SUBST(TK_SHARED_BUILD)
AC_SUBST(LD_LIBRARY_PATH_VAR)

AC_SUBST(TK_BUILD_LIB_SPEC)

AC_SUBST(TCL_STUB_FLAGS)
AC_SUBST(XINCLUDES)
AC_SUBST(XLIBSW)
AC_SUBST(LOCALES)

AC_SUBST(TK_WINDOWINGSYSTEM)
AC_SUBST(TK_PKG_DIR)
AC_SUBST(TK_LIBRARY)
AC_SUBST(LIB_RUNTIME_DIR)
AC_SUBST(PRIVATE_INCLUDE_DIR)
AC_SUBST(HTML_DIR)

AC_SUBST(EXTRA_CC_SWITCHES)
AC_SUBST(EXTRA_APP_CC_SWITCHES)
AC_SUBST(EXTRA_INSTALL)
AC_SUBST(EXTRA_INSTALL_BINARIES)
AC_SUBST(EXTRA_BUILD_HTML)
AC_SUBST(EXTRA_WISH_LIBS)
AC_SUBST(CFBUNDLELOCALIZATIONS)

AC_SUBST(TK_RSRC_FILE)
AC_SUBST(WISH_RSRC_FILE)
AC_SUBST(LIB_RSRC_FILE)
AC_SUBST(APP_RSRC_FILE)
AC_SUBST(REZ)
AC_SUBST(REZ_FLAGS)

AC_SUBST(BIDI_CFLAGS)
AC_SUBST(HB_CFLAGS)
AC_SUBST(HB_LIBS)
AC_SUBST(UNIX_FONT_OBJS)
AC_SUBST(FONTSYSTEM)

AC_SUBST(ATK_CFLAGS)
AC_SUBST(ATK_LIBS)
AC_SUBST(SPEECHD_CFLAGS)
AC_SUBST(SPEECHD_LIBS)

AC_CONFIG_FILES([
    Makefile:../unix/Makefile.in
    tkConfig.sh:../unix/tkConfig.sh.in
    tk.pc:../unix/tk.pc.in
])
dnl tk.desktop:../unix/desktop.in is conditionally added above (X11/Wayland only)
AC_OUTPUT

dnl Local Variables:
dnl mode: autoconf
dnl End:
