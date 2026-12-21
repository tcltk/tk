
The source code for Tk is managed by fossil.  Tk developers coordinate all
changes to the Tk source code at

> [Tk Source Code](https://core.tcl-lang.org/tk/)

Release Tk 9.0.6 arises from the check-in with tag `core-9-0-6`.

Tk 9.0.6 continues the Tk 9.0 series of releases.  The Tk 9.0 series
does not support Tcl 8.6.  The Tk 9.0 series extends the Tcl 9.0 series.
To make use of Tk 9.0.6, first a Tcl 9.0 release must be present.
As new Tk features are developed, expect them to appear in Tk 9, but not
in Tk 8.

Tk patch releases have the primary purpose of delivering bug fixes
to the userbase.

# Bug fixes
 - [menus taller than the _NET_WORKAREA height are truncated](https://core.tcl-lang.org/tk/tktview/cd210f)
 - [Aqua: implement stippling for text](https://core.tcl-lang.org/tk/tktview/4cf7dc)
 - [Aqua: crash after passing zero-pixel image to tk systray create](https://core.tcl-lang.org/tk/tktview/49da37)
 - [Aqua: avoid crash in tk sysnotify](https://core.tcl-lang.org/tk/tktview/005656)
 - [windowing system includes after Tcl includes](https://core.tcl-lang.org/tk/tktview/e24c4c)
 - [Embedded application exits with an X error when its container is destroyed](https://core.tcl-lang.org/tk/tktview/f1fe73)
 - [Aqua: closed canvas line leaves corner artifact](https://core.tcl-lang.org/tk/tktview/d31065)
 - [Windows: heap-use-after-free in DeleteMenuCloneEntries](https://core.tcl-lang.org/tk/tktview/a68052)
 - [Implement stippling for Xft text drawing](https://core.tcl-lang.org/tk/tktview/259848)
 - [canvas postscript returned the error message instead of raising an error](https://core.tcl-lang.org/tk/tktview/4daf12)
 - [Windows: null pointer call in UpdateWrapper with CLSID_TaskbarList (Server Core)](https://core.tcl-lang.org/tk/tktview/6f4ba8)
 - [vsapi element with an odd-length state map crashes](https://core.tcl-lang.org/tk/tktview/9f97bc)
 - [wm attributes -type changes the case of the caller's value on X11](https://core.tcl-lang.org/tk/tktview/c9bf56)

Release Tk 9.0.5 arises from the check-in with tag `core-9-0-5`.

Tk 9.0.5 continues the Tk 9.0 series of releases.  The Tk 9.0 series
does not support Tcl 8.6.  The Tk 9.0 series extends the Tcl 9.0 series.
To make use of Tk 9.0.5, first a Tcl 9.0 release must be present.
As new Tk features are developed, expect them to appear in Tk 9, but not
in Tk 8.

Tk patch releases have the primary purpose of delivering bug fixes
to the userbase.

# Bug fixes
 - [tk inactive returns a negative value on Windows for long inactivity](https://core.tcl-lang.org/tk/tktview/3cb7c4)
 - [nanosvg possible zero malloc on file error](https://github.com/memononen/nanosvg/pull/291)
 - [Scaling on aqua gets unexpectedly reset](https://core.tcl-lang.org/tk/tktview/fe932e)
 - [ttk::entry has a wrong background in clam theme and readonly state](https://core.tcl-lang.org/tk/tktview/2f8570)
 - [Xlib emulation for macOS causes many visual artifacts](https://core.tcl-lang.org/tk/tktview/971a26)
 - [tk console manual errors and undocumented bindings](https://core.tcl-lang.org/tk/tktview/d62ee2)
 - [Usage of private symbol NSWindowDidOrderOnScreenNotification](https://core.tcl-lang.org/tk/tktview/a9969f)
 - [tk.pc omits private pkg-config dependency for static linking](https://core.tcl-lang.org/tk/tktview/3e5d09)
 - [Modal window is not restored after "show desktop"](https://core.tcl-lang.org/tk/tktview/ed6c3a)
 - [tk_getOpenFile -multiple (tkfbox): confirmed files are appended -initialfile](https://core.tcl-lang.org/tk/tktview/56eec5)
 - [ttk::style configure has no effect on options with a non-empty widget default](https://core.tcl-lang.org/tk/tktview/aba849)
 - [MS-Win: Modifier-bindings of non-latin bindings use latin (ex: <Ctrl-c>)](https://core.tcl-lang.org/tk/tktview/433261)
 - [Scrolling a frame in a canvas is very slow since TIP 262](https://core.tcl-lang.org/tk/tktview/9438cc)
 - [Aqua: Tk should not replace signal handlers](https://core.tcl-lang.org/tk/tktview/989b1c)
 - [Partial WM_INPUTLANGCHANGE support ignores keyboard layout changes](https://core.tcl-lang.org/tk/tktview/a9bd2a)
 - [MS-Win: characters entered via an IME or the touch keyboard get the keysym of a function key (F1, F3, F5, ...)](https://core.tcl-lang.org/tk/tktview/f492c3)
 - [Tk textbox not working with "Bengali" set as keyboard input language](https://core.tcl-lang.org/tk/tktview/62f134)
 - [Certain characters (like ț and ș) become question marks in Entry Box on Windows](https://core.tcl-lang.org/tk/tktview/51436f)
 - [Incorrect reproduction of the Azerbaijani letter "əƏ" in the Enter field](https://core.tcl-lang.org/tk/tktview/704842)
 - [spinbox parsing depends on the LC_NUMERIC locale](https://core.tcl-lang.org/tk/tktview/9e8932)
 - ["grid forget" silently resets the forgotten window's own "grid propagate" setting](https://core.tcl-lang.org/tk/tktview/eb0393)
 - [ttk::style command moves ttk::panedwindow sashes](https://core.tcl-lang.org/tk/tktview/b086bb)
 - [MS-Win: Add keysims for non-latin keys + MacOS: correct 338 pre-2004 keysyms](https://core.tcl-lang.org/tk/tktview/52e9b0)
 - [NULL dereference as result of peculiarly formed font name](https://core.tcl-lang.org/tk/tktview/2236352)
 - [ttk::notebook takes the focus when clicked, even with the -takefocus 0 option](https://core.tcl-lang.org/tk/tktview/3de1b7)
 - [Performance problems with "photo copy -to"](https://core.tcl-lang.org/tk/tktview/e7fc29)
 - [Mapped/Unmapped and Iconic State Problems](https://core.tcl-lang.org/tk/tktview/313169)
 - [double click is lost if processing a click takes too long](https://core.tcl-lang.org/tk/tktview/195423)
 - [canvas scrolls when the scrollbar indicates that it cannot](https://core.tcl-lang.org/tk/tktview/214852)
 - [configure: X11 header check always fails](https://core.tcl-lang.org/tk/tktview/9087fa)
 - [creating widgets is slow when an input method is active](https://core.tcl-lang.org/tk/tktview/5d52ad)
 - [menu entries are drawn directly on the screen](https://core.tcl-lang.org/tk/tktview/791527)
 - [slow widget creation if default font is not used](https://core.tcl-lang.org/tk/tktview/8da7af)
 - [window is not focused on create](https://core.tcl-lang.org/tk/tktview/2effa4)
 - [send to a dead application returned "target application died"](https://core.tcl-lang.org/tk/tktview/729f9c)
 - [configure may not find cups.h](https://core.tcl-lang.org/tk/tktview/3ac12f)
 - [MS-Win: fix grab-global window inresponsive after key Win-D](https://core.tcl-lang.org/tk/tktview/3138512)
 - [X11 <KeyRelease> should not fire on repeated key](https://core.tcl-lang.org/tk/tktview/d3b964)
 - [ttk::spinbox -font does not resize buttons](https://core.tcl-lang.org/tk/tktview/330155)
 - [Button should stay in -overrelief state after event](https://core.tcl-lang.org/tk/tktview/110051)
 - [loop race in canvas Enter / Leave bindings](https://core.tcl-lang.org/tk/tktview/181359)
 - [Displaced menus do not stay open](https://core.tcl-lang.org/tk/tktview/470331)
 - [Menu items accidentally selected](https://core.tcl-lang.org/tk/tktview/680660)
 - [Menu behaviour at screen bottom](https://core.tcl-lang.org/tk/tktview/159666)
 - [Linux menu problem if menu near the bottom of screen](https://core.tcl-lang.org/tk/tktview/f9d316)
 - ["$canvas postscript" crashes on X11 with never mapped windows](https://core.tcl-lang.org/tk/tktview/f7d4e4)
 - [ttk::combobox: popdown list goes off screen when it fits neither below nor above](https://core.tcl-lang.org/tk/tktview/001f8d)
 - [possible code issue: return before END_DRAWING](https://core.tcl-lang.org/tk/tktview/1c9965)
 - [ttk::spinbox doesn't expand its height on Linux](https://core.tcl-lang.org/tk/tktview/331303)
 - [spinbox -values overrides the value of the -textvariable](https://core.tcl-lang.org/tk/tktview/143926)
 - [Improper look of ttk::checkbutton -style Toolbutton](https://core.tcl-lang.org/tk/tktview/341467)
 - [ttk Toolbutton has wrong default anchor](https://core.tcl-lang.org/tk/tktview/186783)
 - ["BadAlloc (insufficient resources for operation)" in the grid command](https://core.tcl-lang.org/tk/tktview/bffa79)
 - [X11: wm deiconify loses the position of a window moved by the user](https://core.tcl-lang.org/tk/tktview/4c5184)
 - [reject unknown -format options in the GIF, PNG and PPM photo image handlers](https://core.tcl-lang.org/tk/tktview/fef61f)
 - [console doesn't handle <<PasteSelection>>](https://core.tcl-lang.org/tk/tktview/329543)
 - [macOS: Pressing <Tab> in wish console for command completion loses keyboard input](https://core.tcl-lang.org/tk/tktview/9474bd)
 - [Focused button widgets invoked on Alt-Space](https://core.tcl-lang.org/tk/tktview/169275)
 - ["focus" dumps core with certain extensions](https://core.tcl-lang.org/tk/tktview/704212)
 - [canvas,text,ttk widgets: call scrollbar commands after window mapping (and not with 1x1 initial size)](https://core.tcl-lang.org/tk/tktview/991849)
 - [Cascade in a multi-column menu is posted at the right edge of the whole menu instead of its column](https://core.tcl-lang.org/tk/tktview/fcb139)
 - [MinGW: compilation using installed Tcl fails if Tcl source is not accessible](https://core.tcl-lang.org/tk/tktview/b900dc)
 - [text widget's see subcommand can take many seconds](https://core.tcl-lang.org/tk/tktview/80213d)
 - [Aqua: "pack forget" leaves window on screen](https://core.tcl-lang.org/tk/tktview/2ef5dd)
 - [leak of a new value object of a custom option](https://core.tcl-lang.org/tk/tktview/2b6398)
 - [Make the base chunk of the text layout thread-specific](https://core.tcl-lang.org/tk/tktview/a0c1a9)
 - [Click to the right of the end of a line moves the insert cursor to the next line](https://core.tcl-lang.org/tk/tktview/13aabd)
 - [Mismatch between button number and %b substitution in bindings](https://core.tcl-lang.org/tk/tktview/8f73af)
 - [MS-Win: fix menubutton key invokation (Alt+Underline or F10)](https://core.tcl-lang.org/tk/tktview/222550)
 - [BadFont error when a named font used on another display was changed or recreated](https://core.tcl-lang.org/tk/tktview/483387)
 - [tk sysnotify crashes after the interpreter which used it was deleted](https://core.tcl-lang.org/tk/tktview/35e67b)
 - [XIM input box font size hard coded](https://core.tcl-lang.org/tk/tktview/115170)
 - [Embedded application exits with BadDrawable when its container is destroyed](https://core.tcl-lang.org/tk/tktview/4a25f3)
 - [Windows: wm deiconify restores a maximized window as normal](https://core.tcl-lang.org/tk/tktview/897f66)
 - [linux only: window -zoomed attribute is restored when it should not be](https://core.tcl-lang.org/tk/tktview/fecd6b)
 - [Long dashed lines cause problems on canvases](https://core.tcl-lang.org/tk/tktview/663981)
 - [Free memory read by SetupStacks in tkOption.c](https://core.tcl-lang.org/tk/tktview/165259)
 - [MacOS aqua: <<ContextMenu >> binding sometimes triggers for incorrect toplevel](https://core.tcl-lang.org/tk/tktview/061f63)
 - [errors in ::tk::mac::PerformService were ignored](https://core.tcl-lang.org/tk/tktview/173622)
 - [Tk console extremely slow before first display](https://core.tcl-lang.org/tk/tktview/7d8d10)
 - [crash in Tk_ConfigureWidget when a default value of a canvas item option is invalid](https://core.tcl-lang.org/tk/tktview/434c8d)
 - [Applying canvas move command to objects leaves trails](https://core.tcl-lang.org/tk/tktview/ad9a02)
 - [embedded windows representation offset (horiz.)](https://core.tcl-lang.org/tk/tktview/969636)
 - [wm attributes -fullscreen w/dual monitor opens to fullscreen in the wrong display](https://core.tcl-lang.org/tk/tktview/4face8)
 - [canvas/scrollbar return wrong configure synonym info](https://core.tcl-lang.org/tk/tktview/707778)
 - [Middle-click paste focused a spinbox only when it was disabled](https://core.tcl-lang.org/tk/tktview/c9f675)
 - [Stop indeterminate ttk::progressbar redraws continuously](https://core.tcl-lang.org/tk/tktview/89436b)
 - [Windows: cursor files with non-ASCII names could not be loaded](https://core.tcl-lang.org/tk/tktview/0d4c08)
 - [windows: after using tk_messageBox, parent window remains unresponsive](https://core.tcl-lang.org/tk/tktview/adb71e)
 - [entry can't get the focus after tk_getSaveFile or tk_getOpenFile is called](https://core.tcl-lang.org/tk/tktview/df09b0)
 - ["raise" command fails on recent linux](https://core.tcl-lang.org/tk/tktview/22172f)
 - [Do not crash or leave dangling entries when grid or place is used on a half-dead window](https://core.tcl-lang.org/tk/tktview/302055)
 - [Ttk combobox fails to restore grab](https://core.tcl-lang.org/tk/tktview/218252)
 - [Windows: clipboard clear crashed when its window had not been made yet](https://core.tcl-lang.org/tk/tktview/bd3528)
 - [Bug regarding numeric keypad on solaris](https://core.tcl-lang.org/tk/tktview/481308)
 - [w32: Creating Alt-Key binding on all breaks default handling](https://core.tcl-lang.org/tk/tktview/145727)
 - [Container is not displaying embedded window](https://core.tcl-lang.org/tk/tktview/da5eab)
 - [tk_messageBox unresponsive on global grab](https://core.tcl-lang.org/tk/tktview/281400)
 - [Canvas widget loses track of mouse](https://core.tcl-lang.org/tk/tktview/220902)
 - [tkMenuFind doesn't locate cloned menubars](https://core.tcl-lang.org/tk/tktview/223112)
 - [menubutton scripts are confused about their owning menu](https://core.tcl-lang.org/tk/tktview/680884)
 - [ttk::sizegrip strange behaviour](https://core.tcl-lang.org/tk/tktview/299533)
 - [tk_messageBox can return empty string on Windows](https://core.tcl-lang.org/tk/tktview/300988)
 - [remove empty directories from the zipfs VFS with POSIX find options](https://core.tcl-lang.org/tcl/tktview/9336f1)
 - [tk_dialog is centered over its parent window](https://core.tcl-lang.org/tk/tktview/341469)
 - [the size hints of a toplevel ignore its menubar](https://core.tcl-lang.org/tk/tktview/726351)
 - [focus test failures](https://core.tcl-lang.org/tk/tktview/147446)
 - [missing <Leave> event when posting cascade menus](https://core.tcl-lang.org/tk/tktview/873655)
 - [panedwindow misbehaving when resizing window](https://core.tcl-lang.org/tk/tktview/7c5162)
 - [errors when a menu is destroyed while it is posted](https://core.tcl-lang.org/tk/tktview/a4c72a)
 - [focus changes forgotten during grab](https://core.tcl-lang.org/tk/tktview/220892)
 - [only record windows belonging to an embedded toplevel in the deletedWinTable](https://core.tcl-lang.org/tk/tktview/5f7ba8)
 - [wm overrideredirect zaps additions to system menu](https://core.tcl-lang.org/tk/tktview/220781)
 - [Windows ConfigureNotify uses stale WINDOWPOS x/y](https://core.tcl-lang.org/tk/tktview/90f5cd)
 - [Tk performance regression on X11](https://core.tcl-lang.org/tk/tktview/290ce5)
 - [LastKnownRequestProcessed() assigned to unsigned int](https://core.tcl-lang.org/tk/tktview/451cb3)
 - [Application crash on Windows when destroying toplevel that is "not responding"](https://core.tcl-lang.org/tk/tktview/7f05a1)
 - [Windows: pointer warp could land one pixel short of the requested position](https://core.tcl-lang.org/tk/tktview/3f1ad1)
 - [MS-Win: activation if embedded application within tk window](https://core.tcl-lang.org/tk/tktview/564897)
 - [<Alt-key> bindings and %K do not work with a non-Latin keyboard layout on X11](https://core.tcl-lang.org/tk/tktview/701d8f89)
 - [Segmentation fault in menu-46.1 on MacOS](https://core.tcl-lang.org/tk/tktview/0625d1)
 - [long, fat lines fail on Windows](https://core.tcl-lang.org/tk/tktview/630171)
 - [phantom events with tk_popup](https://core.tcl-lang.org/tk/tktview/869305)
 - [photo: pixels made semi-transparent with "transparency set ... -alpha" are drawn opaque](https://core.tcl-lang.org/tk/tktview/54c2ca)
 - [overrideredirect on linux/mac prevents certain binds from working](https://core.tcl-lang.org/tk/tktview/a53a90)
 - [-command option doesn't seem to work for cascade menu items on unix](https://core.tcl-lang.org/tk/tktview/220868)
 - ["display lineend" landed inside a multi-byte character](https://core.tcl-lang.org/tk/tktview/18f35e)
 - [tk_popup platform differences](https://core.tcl-lang.org/tk/tktview/585003)
 - [Busy canvas grinds after cursor change](https://core.tcl-lang.org/tk/tktview/195483)
 - [Menu geometry info wrong if cascaded](https://core.tcl-lang.org/tk/tktview/911951)
 - [Document undefined bindings](https://core.tcl-lang.org/tk/tktview/853414)
 - [Stipple patterns don't work in arc/oval items on Windows](https://core.tcl-lang.org/tk/tktview/220787)
 - [no longer replace "::" in manual page with "_" on installation](https://core.tcl-lang.org/tk/tktview/360434)
 - [entryconfigure destroys submenus](https://core.tcl-lang.org/tk/tktview/172305)
 - [Named font late creation](https://core.tcl-lang.org/tk/tktview/c81e0c)
 - [transient windows don't appear on Windows](https://core.tcl-lang.org/tk/tktview/562c3a)
 - [option get command responding to invalid input](https://core.tcl-lang.org/tk/tktview/220931)
 - [X error BadDrawable when using ttk::style element create with multiple displays](https://core.tcl-lang.org/tk/tktview/fde9dc)
 - [Own file dialog: the icon list of the file dialog no longer clears the selection when it loses focus](https://core.tcl-lang.org/tk/tktview/600313)
 - [Win32 nonclient double-click causes spurious Button-1 in app](https://core.tcl-lang.org/tk/tktview/139105)
 - [Missing error-handling when MenuNewEntry() returns NULL](https://core.tcl-lang.org/tk/tktview/346407)
 - ["wm forget" did not release the menubar of the toplevel](https://core.tcl-lang.org/tk/tktview/351552)
 - ["wm manage" is deficient and flickering](https://core.tcl-lang.org/tk/tktview/281753)
 - [Canvas inconsistently draws lines on Windows](https://core.tcl-lang.org/tk/tktview/220895)
 - [Ctrl+Left in text skips a one-character word before the cursor](https://core.tcl-lang.org/tk/tktview/cc736f)
 - [X11: a posted menu stays open when the application loses the focus or its toplevel moves](https://core.tcl-lang.org/tk/tktview/2e3d6c)
 - [High number of text widgets block idle queue](https://core.tcl-lang.org/tk/tktview/1348333)
 - [Pendulum demo text not visible under dark mode](https://core.tcl-lang.org/tk/tktview/042da6)
 - [Do not reset the cursor over a window not managed by Tk](https://core.tcl-lang.org/tk/tktview/546607)
 - [Toplevel lost its menubar when the menubar clone was destroyed](https://core.tcl-lang.org/tk/tktview/2903b4)
 - [photo images with -palette 2 were corrupted on Windows](https://core.tcl-lang.org/tk/tktview/481255)
 - [tk_setPalette overrides colours the application set, and records the wrong defaults](https://core.tcl-lang.org/tk/tktview/1c5165)
 - [TIP 645 expects colors not defined by system theming](https://core.tcl-lang.org/tk/tktview/807b2f)
 - [-stipple option for canvas text item disrupts positioning](https://core.tcl-lang.org/tk/tktview/220796)
 - [Grab documentation does not have caveats for windows & mac](https://core.tcl-lang.org/tk/tktview/e02aac)
 - [X11: wm geometry reports the requested position after the window manager moved the window out of a panel's area](https://core.tcl-lang.org/tk/tktview/d1a711)
 - [wm geometry returns wrong position for zoomed toplevels](https://core.tcl-lang.org/tk/tktview/557441)
 - [Window gives false geometry information](https://core.tcl-lang.org/tk/tktview/220791)
 - [X11: under Mutter wm geometry of a zoomed toplevel is offset by the invisible borders](https://core.tcl-lang.org/tk/tktview/6fa236)
 - [X11: wm attributes -zoomed does not maximize the window under xfwm4 and fvwm](https://core.tcl-lang.org/tk/tktview/f126a0)
 - [X11: wm geometry of a toplevel moved while iconified is too low by the title bar under KWin](https://core.tcl-lang.org/tk/tktview/f23a58)
 - [disallow "wm forget ."](https://core.tcl-lang.org/tk/tktview/9ab6e3)
 - [wm iconbitmap/wm iconmask leak previously set bitmap](https://core.tcl-lang.org/tk/tktview/f13541)
 - [Filesystem dialogs conflict with auto_reset (under Linux)](https://core.tcl-lang.org/tk/tktview/3da059)
 - [New test winfo-4.8 fails](https://core.tcl-lang.org/tk/tktview/586f72)
 - [Possible Tk regression when loading into threads](https://core.tcl-lang.org/tk/tktview/b298b9)
 - [bound buttonpress is passed on to other program](https://core.tcl-lang.org/tk/tktview/131adc)
 - [Leaks in image write when reading metadata dict](https://core.tcl-lang.org/tk/tktview/0a62b5450b)
 - [tk panedwindow: cursor changing code does not work well](https://core.tcl-lang.org/tk/tktview/ac7f77)
 - [remove pre-C89 support from tkImgPhoto.h](https://core.tcl-lang.org/tk/tktview/3dcdc9)
 - [Changing menu in fullscreen mode messes with geometry](https://core.tcl-lang.org/tk/tktview/286557)
 - [wm maxsize does not take into account task bar on Windows](https://core.tcl-lang.org/tk/tktview/359856)
 - [select-10.4 hangs](https://core.tcl-lang.org/tk/tktview/610188)
 - [select test cases fail](https://core.tcl-lang.org/tk/tktview/171927)
 - [test suite tests 10.2, 11.1 failed](https://core.tcl-lang.org/tk/tktview/159148)
 - [Every Tk_Init registers another thread exit handler](https://core.tcl-lang.org/tk/tktview/703a7f)
 - [Remove unused troughGC and copyGC from MacScrollbar](https://core.tcl-lang.org/tk/tktview/f64df5)
 - [ttk auto-repeat goes on endlessly if the command raises an error or opens a modal dialog](https://core.tcl-lang.org/tk/tktview/1842c9)
 - [On X11, invoke buttons when mouse button 1 is released](https://core.tcl-lang.org/tk/tktview/356526)
 - ["winfo screenwidth/height" fail to track resolution changes on X11](https://core.tcl-lang.org/tk/tktview/314137)
 - [Windows: access violation in Tk_GetHWND when implicit focus is released on Leave](https://core.tcl-lang.org/tk/tktview/ae18a4)

Release Tk 9.0.4 arises from the check-in with tag `core-9-0-4`.

Tk 9.0.4 continues the Tk 9.0 series of releases.  The Tk 9.0 series
does not support Tcl 8.6.  The Tk 9.0 series extends the Tcl 9.0 series.
To make use of Tk 9.0.4, first a Tcl 9.0 release must be present.
As new Tk features are developed, expect them to appear in Tk 9, but not
in Tk 8.

Tk patch releases have the primary purpose of delivering bug fixes
to the userbase.

# Bug fixes
 - [Improve the look of the ttk::spinbox widgets in the built-in themes](https://core.tcl-lang.org/tk/tktview/4d2baa)
 - [SVG rendering: Correctly paint stroke leftover path](https://core.tcl-lang.org/tk/tktview/c51a56)
 - [Error in ::tk::spinbox::ButtonUp on MacOS](https://core.tcl-lang.org/tk/tktview/fe5549])
 - [crash in text sync subcommand](https://core.tcl-lang.org/tk/tktview/8e4fb0])
 - [Random semantic color values on macOS 10.15.6 Catalina](https://core.tcl-lang.org/tk/tktview/544140])
 - [Widgets on aqua no longer receive <Deactivate> events](https://core.tcl-lang.org/tk/tktview/9654e3])
 - [X11: crash by wm forget on menu](https://core.tcl-lang.org/tk/tktview/c77b42)
 - [fails to build with glibc 2.43](https://core.tcl-lang.org/tk/tktview/5d2061)
 - [Pointer warp relative to the screen's root window fails if the Tk root window is withdrawn](https://core.tcl-lang.org/tk/tktview/e2418c)
 - [Directory library/demos unexpectedly embedded into tcl9tk9x.dll](https://core.tcl-lang.org/tk/tktview/6a9bae)
 - [Use the native selection colors for listbox and ttk::treeview widgets on aqua](https://core.tcl-lang.org/tk/tktview/c6292f)
 - [ttk::entry placeholder length computation confuses string length and character length](https://core.tcl-lang.org/tk/tktview/992d6f)
 - [crash with invalid data in [image create photo]](https://core.tcl-lang.org/tk/tktview/f0b3fa)
 - [Segfault under Windows when executing test file menu.test with "-singleproc 0"](https://core.tcl-lang.org/tk/tktview/d8f964)
 - [Check recursive menu usage to avoid crash](https://core.tcl-lang.org/tk/info/7f67bb40)
 - [Get rid of the ugly Motif-style cascade arrows on X11](https://core.tcl-lang.org/tk/info/aca9953f)
 - ["wm forget ." segfaults](https://core.tcl-lang.org/tk/info/8c362075)
 - [macOS/aqua: <Map> events are generated for windows that are already mapped, and wish crashes](https://core.tcl-lang.org/tk/info/d4d89d13)
 - [Block cursor in text widget may hide the character underneath](https://core.tcl-lang.org/tk/info/556606)
 - [Flip ttk::notebook tab states "first" and "last" for "-tabplacement e*|s*"](https://core.tcl-lang.org/tk/info/011533)
 - [tk image photo svg: nanosvg "Basic style sheets support" #284](https://core.tcl-lang.org/tk/info/c8c8b724)
 - [Error in ::tk::ScrollByUnits](https://core.tcl-lang.org/tk/info/082a30)
 - [Tk_FindPhoto crash](https://core.tcl-lang.org/tk/info/0beaef)
 - [scale, spinbox and place format floating-point values using the LC_NUMERIC locale](https://core.tcl-lang.org/tk/info/348b48)

Release Tk 9.0.3 arises from the check-in with tag `core-9-0-3`.

Tk 9.0.3 continues the Tk 9.0 series of releases.  The Tk 9.0 series
does not support Tcl 8.6.  The Tk 9.0 series extends the Tcl 9.0 series.
To make use of Tk 9.0.3, first a Tcl 9.0 release must be present.
As new Tk features are developed, expect them to appear in Tk 9, but not
in Tk 8.

Tk patch releases have the primary purpose of delivering bug fixes
to the userbase.

# Bug fixes
 - [Pressing Alt-<key> triggers an error popup](https://core.tcl-lang.org/tk/tktview/a30d3e)
 - [error popup on ttk::scale with invisible trough](https://core.tcl-lang.org/tk/tktview/d25b72)
 - [loading windows dll's in Cygwin doesn't work with high-entropy-va](https://core.tcl-lang.org/tk/tktview/06892c)
 - [TIP 604 widget demo: canvas text fill color not specified](https://core.tcl-lang.org/tk/tktview/6cc48b)
 - [Undefined behavior while touchpad scrolling](https://core.tcl-lang.org/tk/tktview/92e408)
 - [leak in XCreateBitmapFromData() in ImgGetPhoto()](https://core.tcl-lang.org/tk/tktview/6c4795)
 - [Add support for Copy/Cut/Paste keys in X11](https://core.tcl-lang.org/tk/tktview/04e173)
 - [Aqua: compiler warning in tkMacOSXImage.c](https://core.tcl-lang.org/tk/tktview/7f3751)
 - [tkpWinRopModes[GXnoop] is R2_NOT, should be R2_NOP](https://core.tcl-lang.org/tk/tktview/95da0f)
 - [image svg: support paint order and fix possible nan race condition](https://core.tcl-lang.org/tk/tktview/b43dbc)
 - [Windows: install man pages](https://core.tcl-lang.org/tk/tktview/816739)
 - [Windows: install pkg-config file](https://core.tcl-lang.org/tk/tktview/2c240b)
 - [Windows: Missing border pixels in alt theme](https://core.tcl-lang.org/tk/tktview/8b725d)
 - [nanosvg upstream changes: #273, #275: add paint order parsing](https://core.tcl-lang.org/tk/tktview/b43dbc0061)
 - [Artifacts in a few themed widgets on x11 and aqua](https://core.tcl-lang.org/tk/tktview/265ff2)
 - [Core dump Tk_GetFontFromObj](https://core.tcl-lang.org/tk/tktview/a80e5f)
 - [MS-Win canvas arcs with small extent are drawn 360 degrees](https://core.tcl-lang.org/tk/info/6051a9)
 - [pixel values can report false list lengths](https://core.tcl-lang.org/tk/info/2a0a83)
 - [Xft text is unusable for 32-bit visual when default visual is 24-bit](https://core.tcl-lang.org/tk/info/c23f79)
 - [tk print: several issues printing i18n text](https://core.tcl-lang.org/tk/info/4e7a78)
 - [tk print, canvas: raw smooth not implemented](https://core.tcl-lang.org/tk/info/e10819)
 - [Aqua: avoid use-after-free during RefocusGrabWindow()](https://core.tcl-lang.org/tk/info/6da885)
 - [Aqua: ttk::notebook tabs](https://core.tcl-lang.org/tk/info/cf296a)
 - [Fix crash on exit due to faulty asm code in DllMain](https://core.tcl-lang.org/tk/info/44b34c)
 - [::tk::startOfCluster (and friends) only understand ICU locale syntax](https://core.tcl-lang.org/tk/info/095db8)

Release Tk 9.0.2 arises from the check-in with tag `core-9-0-2`.

Tk 9.0.2 continues the Tk 9.0 series of releases.  The Tk 9.0 series
does not support Tcl 8.6.  The Tk 9.0 series extends the Tcl 9.0 series.
To make use of Tk 9.0.2, first a Tcl 9.0 release must be present.
As new Tk features are developed, expect them to appear in Tk 9, but not
in Tk 8.

Tk patch releases have the primary purpose of delivering bug fixes
to the userbase.

## Improved widget appearance
 - [Visible grip element added in ttk::panedwindow sashes of most built-in themes](https://core.tcl-lang.org/tk/tktview/9902d8)

# Bug fixes
 - [inaccurate scrollbar error-message](https://core.tcl-lang.org/tk/tktview/f88118)
 - [Build tk 9.0.1 failed on macos 10.13](https://core.tcl-lang.org/tk/tktview/cb5d77)
 - [image svg upstream out of bound read nanosvg#262](https://core.tcl-lang.org/tk/tktview/121786)
 - [wm iconbitmap does not correctly set the icon pixmap hint on macOS](https://core.tcl-lang.org/tk/tktview/13ac26)
 - [Backspace crashes 9.0 interpreter on FreeBSD](https://core.tcl-lang.org/tk/tktview/1da19a)
 - [Bug in the ttk::scale widget of the "default" theme](https://core.tcl-lang.org/tk/tktview/126d07)
 - [Wrong appearance of the ttk::menubutton indicator of the "xpnative" theme](https://core.tcl-lang.org/tk/tktview/525536)
 - [English shortcuts for Chinese locale](https://core.tcl-lang.org/tk/tktview/c99266)
 - [Tk_Get3DBorderColors broken by design](https://core.tcl-lang.org/tk/tktview/517165)
 - [MS-Win: Incorrect system menu entries for transient toplevels](https://core.tcl-lang.org/tk/tktview/159aa5)
 - [MS-Win: Withdrawn Tk transient windows can reappear in Windows taskbar preview](https://core.tcl-lang.org/tk/tktview/91d0e9)
 - [Aqua windows don't always move focus correctly](https://core.tcl-lang.org/tk/tktview/28d33f)
 - [Cross compiling using x86_64-w64-mingw32-gcc](https://core.tcl-lang.org/tk/tktview/f6d40f)
 - [BWidget Drag & Drop no longer works on Aqua](https://core.tcl-lang.org/tk/tktview/855ec4)
 - [tk print command fails with canvas widget](https://core.tcl-lang.org/tk/tktview/d2eac2)
 - [tk print command fails on windows](https://core.tcl-lang.org/tk/tktview/bb5c3d)
 - [tk print fails for canvas items with non integer widths](https://core.tcl-lang.org/tk/tktview/7716cb)
 - [tk print canvas with smooth lines crashes on windows](https://core.tcl-lang.org/tk/tktview/9b23b6)
 - [Collect utility procs for the Tk test suite](https://core.tcl-lang.org/tk/tktview/718cbc)
 - [Setting ttk state may change the a variable passed by value](https://core.tcl-lang.org/tk/info/7231bf)
 - [wm iconbitmap does not support icon files with png images on Windows](https://core.tcl-lang.org/tk/info/17b509)
 - [block cursor size on a tab is too large](https://core.tcl-lang.org/tk/info/5d0bc3)
 - [macOS clipboard managers do not notice clipboard changes done by Tk](https://core.tcl-lang.org/tk/info/e94c8b)
 - [Unsafe child interpreters cannot find Tk if wish is statically linked](https://core.tcl-lang.org/tk/tktview/56d4d1)

# Incompatibilities
 - [The ActiveCodePage element has been removed from the Windows executable manifest for wish](https://core.tcl-lang.org/tips/doc/trunk/tip/716.md)

Release Tk 9.0.1 arises from the check-in with tag `core-9-0-1`.

Tk 9.0.1 continues the Tk 9.0 series of releases.  The Tk 9.0 series
does not support Tcl 8.6.  The Tk 9.0 series extends the Tcl 9.0 series.
To make use of Tk 9.0.1, first a Tcl 9.0 release must be present.
As new Tk features are developed, expect them to appear in Tk 9, but not
in Tk 8.

Tk patch releases have the primary purpose of delivering bug fixes
to the userbase.  As the first patch release in the Tk 9.0 series,
Tk 9.0.1 also includes a small number of interface changes that complete
some incomplete features first delivered in Tk 9.0.0.

# Completed 9.0 Features and Interfaces
 - [TIP #706: Expose three Tk "In Context" functions via stubs table](https://core.tcl-lang.org/tips/doc/trunk/tip/706.md)
 - [Tilde file syntax not available on 9.0 but used by "~/.Xdefaults"](https://core.tcl-lang.org/tk/tktview/fcfddc)
 - [leftover use of tilde in filename string](https://core.tcl-lang.org/tk/tktview/767702)

# Bug fixes
 - [Canvas widget handles pixel objects incorrectly in Tk 9.0](https://core.tcl-lang.org/tk/tktview/610a73)
 - [SIGABRT from Tk_DeleteErrorHandler()](https://core.tcl-lang.org/tk/tktview/f52986)
 - [build failure on macOS < 10.13](https://core.tcl-lang.org/tk/tktview/d48cbf)
 - [Two potentially bogus binding scripts for <TouchpadScroll>](https://core.tcl-lang.org/tk/tktview/73c5e3)
 - [Aqua: canvas items are not always redrawn](https://core.tcl-lang.org/tk/tktview/5869c2)
 - [Aqua: color rgb values do not behave as expected when appearance is changed](https://core.tcl-lang.org/tk/tktview/01f58b)
 - [Aqua: winfo rgb . systemLabelColor returns a weird result on aqua](https://core.tcl-lang.org/tk/tktview/23b57a)
 - [Aqua: background thread became slower](https://core.tcl-lang.org/tk/tktview/547cc6)
 - [Use of Tcl_Obj vs char * in Widget storage](https://core.tcl-lang.org/tk/tktview/f91aa2)
 - [cannot build .chm help file (Windows)](https://core.tcl-lang.org/tk/tktview/bb110c)
 - [Tk initialization overwrites thread specific data](https://core.tcl-lang.org/tk/tktview/bcbf4c)
 - [File clamTheme.tcl misses code related to the -indicatorforeground option](https://core.tcl-lang.org/tk/tktview/a69fd7)
 - [Segfault when using menu(button) with the -font option](https://core.tcl-lang.org/tk/tktview/8ce672)
 - [Bind mechanism vs. GNOME](https://core.tcl-lang.org/tk/tktview/6bdf1a)
 - [many PIXEL options don't keep their configured value](https://core.tcl-lang.org/tk/tktview/29ba53)
 - [Menu entry underline does not consider activeborderwidth](https://core.tcl-lang.org/tk/tktview/844c0b)

Release Tk 9.0.0 arises from the check-in with tag `core-9-0-0`.

Highlighted differences between Tk 9.0 and Tk 8.6 are summarized below,
with focus on changes important to programmers using the Tk library and
writing Tcl scripts containing Tk commands.

## Many improvements to use of platform features and conventions.
 - Built-in widgets and themes are scaling-aware.
 - Improved support of two-finger gestures, where available
 - The `tk windowingsystem` "aqua" needs macOS 10.9 or later

## New commands and options
 - `tk sysnotify` — Access to the OS notifications system
 - `tk systray` — Access to the OS tray facility
 - `tk print` — Access to the OS printing facility

## Widget options
 - New `ttk::progressbar` option: **-text**
 - `$frame ... -backgroundimage $img -tile $bool`
 - `$menu id`, `$menu add|insert ... ?$id? ...`
 - `$image get ... -withalpha ...`
 - All indices now accept the forms **end**, **end-int**, **int+|-int**

## Improved widget appearance
 - `ttk::notebook` with nondefault tab positions

## Images
 - Partial SVG support
 - Read/write access to photo image metadata

## Known bugs
 - [Inconsistent reporting of child geometry changes to grid container](https://core.tcl-lang.org/tk/tktview/beaa8e)
 - [slow widget creation if default font is not used](https://core.tcl-lang.org/tk/tktview/8da7af)
 - [The wm manage command does not work on current macOS versions](https://core.tcl-lang.org/tk/tktview/8a6012)
 - [Slow processing irregular transparencies](https://core.tcl-lang.org/tk/tktview/919066)
 - [text's cursor width on 0th column](https://core.tcl-lang.org/tk/tktview/47fbfc)
 - [text widget breaks graphemes with combining diacritical marks](https://core.tcl-lang.org/tk/tktview/442208)

