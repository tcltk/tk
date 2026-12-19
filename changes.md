The source code for Tk is managed by fossil.  Tk developers coordinate all
changes to the Tk source code at

> [Tk Source Code](https://core.tcl-lang.org/tk/)

Release Tk 9.2a0 arises from the check-in with tag `core-9-2-a0`.

Tk 9.2a0 continues the Tk 9.x series of releases.  The Tk 9.x series
do not support Tcl 8.6.  The Tk 9.2 series extends the Tcl 9.2 series.
To make use of Tk 9.2a0, first a Tcl 9.1 or 9.2 release must be present.
As new Tk features are developed, expect them to appear in Tk 9.2+.

Tk patch releases have the primary purpose of delivering bug fixes
to the userbase.

# Potential incompatibilities to 9.1
 - The minimum needed Tcl version is Tcl 9.1.0.
 - On X11 and Wayland, "make" now installs a custom Tk icon and .desktop file. As a result, unnamed `wish` now has desktop identity `tk` on X11 and Wayland; use `-name` or `tk appname` with a matching `StartupWMClass` `.desktop` file for a distinct app identity and icon.

# 9.2 Features and Interfaces
 - New Wayland port, besides X11, macOS and Windows.
 - [Native dialogs and notifications on X11 and Wayland through the XDG desktop portal](https://core.tcl-lang.org/tips/doc/trunk/tip/763.md)
 - [Dark appearance for Tk on X11 and Wayland](https://core.tcl-lang.org/tips/doc/trunk/tip/766.md)
 - [Follow the desktop's appearance on X11 and Wayland through the XDG desktop portal](https://core.tcl-lang.org/tips/doc/trunk/tip/767.md)
