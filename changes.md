
The source code for Tk is managed by fossil.  Tk developers coordinate all
changes to the Tk source code at

> [Tk Source Code](https://core.tcl-lang.org/tk/)

Release Tk 9.1.1 arises from the check-in with tag `core-9-1-1`.

Tk 9.1.1 continues the Tk 9.x series of releases.  The Tk 9.x series
do not support Tcl 8.6.  The Tk 9.1 series extends the Tcl 9.0 series.
To make use of Tk 9.1.1, first a Tcl 9.0 or 9.1 release must be present.
As new Tk features are developed, expect them to appear in Tk 9.2+.

Tk patch releases have the primary purpose of delivering bug fixes
to the userbase.

# Bug fixes
 - All bugfixes released in Tk 9.0.5
 - [menus taller than the _NET_WORKAREA height are truncated](https://core.tcl-lang.org/tk/tktview/cd210f)
 - [Aqua: implement stippling for text](https://core.tcl-lang.org/tk/tktview/4cf7dc)
 - [Aqua: crash after passing zero-pixel image to tk systray create](https://core.tcl-lang.org/tk/tktview/49da37)
 - [Aqua: avoid crash in tk sysnotify](https://core.tcl-lang.org/tk/tktview/005656)
 - [MS-Win: tk_getOpenFile and tk_getSaveFile leak memory when -initialfile is given more than once](https://core.tcl-lang.org/tk/tktview/7ca431)
 - [Text widget: wrong bbox widths for non-ASCII characters with bidi text rendering](https://core.tcl-lang.org/tk/tktview/7579c3)
 - [loop race in canvas Enter / Leave bindings](https://core.tcl-lang.org/tk/tktview/181359)
 - [After "wm withdraw .;wm state . iconic", "wm state ." always returns "withdrawn"](https://core.tcl-lang.org/tk/tktview/d01ec1)
 - [ttk -justify widget option is ignored](https://core.tcl-lang.org/tk/tktview/e6b5b7)
 - [MS-Win: tk_getOpenFile errors out if no toplevel has been mapped yet](https://core.tcl-lang.org/tk/tktview/35a8df)
 - [MS-Win: photo -gamma and -palette are ignored](https://core.tcl-lang.org/tk/tktview/32f2e1)
 - [X11: menus taller than the screen cannot be scrolled](https://core.tcl-lang.org/tk/tktview/4e7fbe)
 - [MS-Win: last cluster of a drawn range loses its trailing glyphs (combining marks)](https://core.tcl-lang.org/tk/tktview/d41b4d)
 - [Tk text line breaks Thai words](https://core.tcl-lang.org/tk/info/b7ded5)
 - [segfault in textDisp-26.14.2](https://core.tcl-lang.org/tk/tktview/7353d9)
 - [wrapped text counts spaces at end of line, splits words, breaks after leading spaces (X11 with bidi, Windows)](https://core.tcl-lang.org/tk/tktview/d08538)
 - [X11 (HarfBuzz/SheenBidi font backend): "font configure" of a font in use leaks the old font](https://core.tcl-lang.org/tk/tktview/e8d4c8)
 - [MS-Win: toplevel menu does not honor font and color](https://core.tcl-lang.org/tk/tktview/11bd4a)
 - [X11 with bidi: a string consisting only of U+FFFD hung text layout](https://core.tcl-lang.org/tk/tktview/6f054b)
 - [MS-Win: winfo isdark crashes on a window which was never mapped](https://core.tcl-lang.org/tk/tktview/458a562c42)
 - [Do not reset the cursor over a window not managed by Tk](https://core.tcl-lang.org/tk/tktview/546607)
 - [the icon list of the file dialog no longer clears the selection when it loses focus](https://core.tcl-lang.org/tk/tktview/600313)
 - [photo images with -palette 2 were corrupted on Windows](https://core.tcl-lang.org/tk/tktview/481255)
 - [to allow select when no open/close indicator](https://core.tcl-lang.org/tk/tktview/7f3bea)
 - [Add Xcursor support on X11](https://core.tcl-lang.org/tk/tktview/316486)
 - [Inconsistency between grid info, place info and pack info](https://core.tcl-lang.org/tk/tktview/3f5867)
 - [Unsafe child interpreters cannot find Tk if wish is statically linked](https://core.tcl-lang.org/tk/tktview/56d4d1)
 - [Windows: -appearance set with wm attributes is lost when the wrapper is recreated](https://core.tcl-lang.org/tk/tktview/354fbe)
 - [X11 accessibility: an idle Tk application wakes up 100 times per second](https://core.tcl-lang.org/tk/tktview/4c6687)
 - [Aqua: tests send-13.1 and send-13.2 fail with "-singleproc 0"](https://core.tcl-lang.org/tk/tktview/e898fa)
 - [make "winfo isdark" answer on X11](https://core.tcl-lang.org/tk/tktview/fb4d58)
 - [windowing system includes after Tcl includes](https://core.tcl-lang.org/tk/tktview/e24c4c)
 - [Embedded application exits with an X error when its container is destroyed](https://core.tcl-lang.org/tk/tktview/f1fe73)
 - [Treeview test suite tk scaling improvements](https://core.tcl-lang.org/tk/tktview/b174f151bb)
 - [Treeview style's -padding becomes the padding of every item and cell, overriding Treeview.Cell -padding](https://core.tcl-lang.org/tk/tktview/f5319b16a0)
 - [Aqua: closed canvas line leaves corner artifact](https://core.tcl-lang.org/tk/tktview/d31065)
 - [Windows: heap-use-after-free in DeleteMenuCloneEntries](https://core.tcl-lang.org/tk/tktview/a68052)
 - [Implement stippling for Xft text drawing](https://core.tcl-lang.org/tk/tktview/259848)
 - [canvas postscript returned the error message instead of raising an error](https://core.tcl-lang.org/tk/tktview/4daf12)
 - [Windows: null pointer call in UpdateWrapper with CLSID_TaskbarList (Server Core)](https://core.tcl-lang.org/tk/tktview/6f4ba8)
 - [vsapi element with an odd-length state map crashes](https://core.tcl-lang.org/tk/tktview/9f97bc)
 - [wm attributes -type changes the case of the caller's value on X11](https://core.tcl-lang.org/tk/tktview/c9bf56)

Release Tk 9.1.0 arises from the check-in with tag `core-9-1-0`.

Tk 9.1.0 continues the Tk 9.x series of releases.  The Tk 9.x series
do not support Tcl 8.6.  The Tk 9.1 series extends the Tcl 9.0 series.
To make use of Tk 9.1.0, first a Tcl 9.0 or 9.1 release must be present.
As new Tk features are developed, expect them to appear in Tk 9.2+.

# Potential incompatibilities to 9.0
 - [MS-Win: Remove the -xpstyle option from tk_chooseDirectory and tk_getOpenFile](https://core.tcl-lang.org/tk/tktview/441c52)
 - [MS-Win: Eliminate the "xpnative" ttk style, in favor of "vista"](https://core.tcl-lang.org/tk/tktview/441c52)
 - [No longer allow negative screen distances in most cases](https://core.tcl-lang.org/tips/doc/trunk/tip/698.md)
 - [BiDi support is now the default build option on X11 and harfbuzz is a hard build dependency](https://core.tcl-lang.org/tk/tktview/1b81ff43a2)

# 9.1 Features and Interfaces
 - [MS-Win: remove Windows XP dialog variants for tk_chooseDirectory and tk_getOpenFile](https://core.tcl-lang.org/tk/tktview/441c52)
 - [Extend Tk_CanvasTextInfo](https://core.tcl-lang.org/tips/doc/trunk/tip/704.md)
 - [Add new states to ttk::treeview and ttk::notebook](https://core.tcl-lang.org/tips/doc/trunk/tip/719.md)
 - [Limit tk_messageBox to physical screen width](https://core.tcl-lang.org/tk/info/e19f1d891)
 - [Constrain own Dialogs to the physical screen size](https://core.tcl-lang.org/tk/info/7c28f835)
 - [Add a ttk::toggleswitch widget to the core](https://core.tcl-lang.org/tips/doc/trunk/tip/727.md)
 - [Add a tk attribtable command to the core](https://core.tcl-lang.org/tips/doc/trunk/tip/729.md)
 - [Implement more X11 region functions on Windows and Aqua](https://core.tcl-lang.org/tk/info/50fdbc36ad)
 - [Add accessibility/screen reader support to the core](https://core.tcl-lang.org/tips/doc/trunk/tip/733.md)
 - [Scroll entry with mouse wheel](https://core.tcl-lang.org/tips/doc/trunk/tip/736.md)
 - [Add a Wide.TSpinbox style to the core](https://core.tcl-lang.org/tips/doc/trunk/tip/739.md)
 - [Add support for native file icons to the core](https://core.tcl-lang.org/tips/doc/trunk/tip/743.md)
 - [Re-implement the Aqua send command](https://core.tcl-lang.org/tk/info/1574913cc772201e)
 - [Make the selection colors of the listbox widget fully native-conform](https://core.tcl-lang.org/tips/doc/trunk/tip/747.md)
 - [Add support for bidrectional text / RTL languages on Windows and X11](https://core.tcl-lang.org/tk/tktview/1b81ff43a2)
 - [Add Mouse Wheel Zoom Support to Tk Console](https://core.tcl-lang.org/tips/doc/trunk/tip/742.md)
 - [Consistent dark mode for Windows and macOS](https://core.tcl-lang.org/tips/doc/trunk/tip/750.md)
 - [Rotated text for label widgets](https://core.tcl-lang.org/tips/doc/trunk/tip/751.md)
 - [ttk::treeview enhancements](https://core.tcl-lang.org/tips/doc/trunk/tip/740.md)
 - [Painting performance improvements for images in ttk widgets](https://core.tcl-lang.org/tk/info/7caf9e9edcfbee42)
 - [Locale support for word handling in text and entry](https://core.tcl-lang.org/tips/doc/trunk/tip/687.md)
 - [Provide access to the full contents of the Info.plist file of a Tk-based macOS app](https://core.tcl-lang.org/tips/doc/trunk/tip/725.md)

