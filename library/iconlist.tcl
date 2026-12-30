# iconlist.tcl
#
#	Implements the icon-list megawidget used in the "Tk" standard file
#	selection dialog boxes.
#
# Copyright © 1994-1998 Sun Microsystems, Inc.
# Copyright © 2009 Donal K. Fellows
#
# See the file "license.terms" for information on usage and redistribution of
# this file, and for a DISCLAIMER OF ALL WARRANTIES.
#
# API Summary:
#	tk::IconList <path> ?<option> <value>? ...
#	<path> add <imageName> <itemList>
#	<path> cget <option>
#	<path> configure ?<option>? ?<value>? ...
#	<path> deleteall
#	<path> focus
#	<path> destroy
#	<path> get <itemIndex>
#	<path> index <index>
#	<path> invoke
#	<path> see <index>
#	<path> selection anchor ?<int>?
#	<path> selection clear <first> ?<last>?
#	<path> selection get
#	<path> selection includes <item>
#	<path> selection set <first> ?<last>?

package require tk

::tk::Megawidget create ::tk::IconList ::tk::FocusableWidget {
    variable w canvas sbar accel accelCB fill font index \
	itemList itemsPerColumn list maxIH maxIW maxTH maxTW noScroll \
	numItems oldX oldY options rect selected selection textList colWidth
    constructor args {
	next {*}$args
	set accelCB {}
    }
    destructor {
	my Reset
	next
    }

    method GetSpecs {} {
	concat [next] {
	    {-command "" "" ""}
	    {-font "" "" "TkIconFont"}
	    {-multiple "" "" "0"}
	}
    }

    # ----------------------------------------------------------------------

    method focus {} {
	focus $canvas
    }

    method index i {
	if {![info exist list]} {
	    set list {}
	}
	switch -regexp -- $i {
	    "^-?[0-9]+$" {
		if {$i < 0} {
		    set i 0
		}
		if {$i >= [llength $list]} {
		    set i [expr {[llength $list] - 1}]
		}
		return $i
	    }
	    "^anchor$" {
		return $index(anchor)
	    }
	    "^end$" {
		return [llength $list]
	    }
	    "@-?[0-9]+,-?[0-9]+" {
		scan $i "@%d,%d" x y
		set item [$canvas find closest \
			[$canvas canvasx $x] [$canvas canvasy $y]]
		return [lindex [$canvas itemcget $item -tags] 1]
	    }
	}
    }

    method selection {op args} {
	switch -exact -- $op {
	    anchor {
		if {[llength $args] == 1} {
		    set index(anchor) [$w index [lindex $args 0]]
		} else {
		    return $index(anchor)
		}
	    }
	    clear {
		switch [llength $args] {
		    2 {
			lassign $args first last
		    }
		    1 {
			set first [set last [lindex $args 0]]
		    }
		    default {
			return -code error -errorcode {TCL WRONGARGS} \
			    "wrong # args: should be\
			    \"[lrange [info level 0] 0 1] first ?last?\""
		    }
		}

		set first [$w index $first]
		set last [$w index $last]
		if {$first > $last} {
		    set tmp $first
		    set first $last
		    set last $tmp
		}
		set ind 0
		foreach item $selection {
		    if {$item >= $first} {
			set first $ind
			break
		    }
		    incr ind
		}
		set ind [expr {[llength $selection] - 1}]
		for {} {$ind >= 0} {incr ind -1} {
		    set item [lindex $selection $ind]
		    if {$item <= $last} {
			set last $ind
			break
		    }
		}

		if {$first > $last} {
		    return
		}
		set selection [lreplace $selection $first $last]
		event generate $w <<ListboxSelect>>
		my DrawSelection
	    }
	    get {
		return $selection
	    }
	    includes {
		return [expr {[lindex $args 0] in $selection}]
	    }
	    set {
		switch [llength $args] {
		    2 {
			lassign $args first last
		    }
		    1 {
			set first [set last [lindex $args 0]]
		    }
		    default {
			return -code error -errorcode {TCL WRONGARGS} \
			    "wrong # args: should be\
			    \"[lrange [info level 0] 0 1] first ?last?\""
		    }
		}

		set first [$w index $first]
		set last [$w index $last]
		if {$first > $last} {
		    set tmp $first
		    set first $last
		    set last $tmp
		}

		for {set i $first} {$i <= $last} {incr i} {
		    lappend selection $i
		}
		set selection [lsort -integer -unique $selection]
		event generate $w <<ListboxSelect>>
		my DrawSelection
		# Speak what is now selected so screen reader users hear it,
		# as the emoji picker does.
		if {$first == $last} {
			my Announce [$w get $first]
		} else {
			my Announce "[expr {$last - $first + 1}] items selected"
		}
	    }
	}
    }

    method get item {
	set rTag [lindex $list $item 2]
	lassign $itemList($rTag) iTag tTag text serial
	return $text
    }

    #	Deletes all the items inside the canvas subwidget and reset the
    #	iconList's state.
    #
    method deleteall {} {
	$canvas delete all
	unset -nocomplain selected rect list itemList
	set maxIW 1
	set maxIH 1
	set maxTW 1
	set maxTH 1
	set numItems 0
	set noScroll 1
	set selection {}
	set index(anchor) ""
	$sbar set 0.0 1.0
	$canvas xview moveto 0
    }

    #	Adds icons into the IconList.  Each entry in $items is treated as a
    #	file path; the basename is used as the display text.  The icons are
    #	taken from the list $icons, or obtained with [tk fileicon $path 24]
    #	if it is empty.  The $image argument is ignored (kept for API
    #	compatibility), as is $infos (for compatibility with tk::DetailList).
    #
    method add {image items {icons {}} {infos {}}} {
	foreach path $items icon $icons {
	    set text [file tail $path]
	    if {$icon eq ""} {
		set icon [tk fileicon [file normalize $path] 24]
	    }

	    set iID item$numItems
	    set iTag [$canvas create image 0 0 -image $icon -anchor nw \
			  -tags [list icon $numItems $iID]]
	    set tTag [$canvas create text  0 0 -text  $text  -anchor nw \
			  -font $options(-font) -fill $fill \
			  -tags [list text $numItems $iID]]
	    set rTag [$canvas create rect  0 0 0 0 -fill "" -outline "" \
			  -tags [list rect $numItems $iID]]

	    lassign [$canvas bbox $iTag] x1 y1 x2 y2
	    set iW [expr {$x2 - $x1}]
	    set iH [expr {$y2 - $y1}]
	    if {$maxIW < $iW} {
		set maxIW $iW
	    }
	    if {$maxIH < $iH} {
		set maxIH $iH
	    }

	    lassign [$canvas bbox $tTag] x1 y1 x2 y2
	    set tW [expr {$x2 - $x1}]
	    set tH [expr {$y2 - $y1}]
	    if {$maxTW < $tW} {
		set maxTW $tW
	    }
	    if {$maxTH < $tH} {
		set maxTH $tH
	    }

	    lappend list [list $iTag $tTag $rTag $iW $iH $tW $tH $numItems]
	    set itemList($rTag) [list $iTag $tTag $text $numItems]
	    set textList($numItems) [string tolower $text]
	    incr numItems
	}
	my WhenIdle Arrange
	return
    }

    #	Gets called when the user invokes the IconList (usually by
    #	double-clicking or pressing the Return key).
    #
    method invoke {} {
	if {$options(-command) ne "" && [llength $selection]} {
	    uplevel #0 $options(-command)
	}
    }

    #	If the item is not (completely) visible, scroll the canvas so that it
    #	becomes visible.
    #
    method see rTag {
	if {$noScroll} {
	    return
	}
	set sRegion [$canvas cget -scrollregion]
	if {$sRegion eq ""} {
	    return
	}

	if {$rTag < 0 || $rTag >= [llength $list]} {
	    return
	}

	set bbox [$canvas bbox item$rTag]
	set pad [expr {[$canvas cget -highlightthickness]+[$canvas cget -bd]}]

	set x1 [lindex $bbox 0]
	set x2 [lindex $bbox 2]
	incr x1 [expr {$pad * -2}]
	incr x2 [expr {$pad * -1}]

	set cW [expr {[winfo width $canvas] - $pad*2}]

	set scrollW [expr {[lindex $sRegion 2]-[lindex $sRegion 0]+1}]
	set dispX [expr {int([lindex [$canvas xview] 0]*$scrollW)}]
	set oldDispX $dispX

	# check if out of the right edge
	#
	if {($x2 - $dispX) >= $cW} {
	    set dispX [expr {$x2 - $cW}]
	}
	# check if out of the left edge
	#
	if {($x1 - $dispX) < 0} {
	    set dispX $x1
	}

	if {$oldDispX ne $dispX} {
	    set fraction [expr {double($dispX) / double($scrollW)}]
	    $canvas xview moveto $fraction
	}
    }

    # ----------------------------------------------------------------------

    #	Places the icons in a column-major arrangement.
    #
    method Arrange {} {
	if {![info exists list]} {
	    if {[info exists canvas] && [winfo exists $canvas]} {
		set noScroll 1
		$sbar configure -command ""
	    }
	    return
	}

	set W [winfo width  $canvas]
	set H [winfo height $canvas]
	set pad [expr {[$canvas cget -highlightthickness]+[$canvas cget -bd]}]
	if {$pad < 2} {
	    set pad 2
	}

	incr W [expr {$pad*-2}]
	incr H [expr {$pad*-2}]

	set dx [expr {$maxIW + $maxTW + 8}]
	if {$maxTH > $maxIH} {
	    set dy $maxTH
	} else {
	    set dy $maxIH
	}
	incr dy 2
	set shift [expr {$maxIW + 4}]

	set x [expr {$pad * 2}]
	set y [expr {$pad * 1}] ; # Why * 1 ?
	set usedColumn 0
	foreach sublist $list {
	    set usedColumn 1
	    lassign $sublist iTag tTag rTag iW iH tW tH

	    set i_dy [expr {($dy - $iH)/2}]
	    set t_dy [expr {($dy - $tH)/2}]

	    $canvas coords $iTag $x [expr {$y + $i_dy}]
	    $canvas coords $tTag [expr {$x + $shift}] [expr {$y + $t_dy}]
	    $canvas coords $rTag $x $y [expr {$x+$dx}] [expr {$y+$dy}]

	    incr y $dy
	    if {($y + $dy) > $H} {
		set y [expr {$pad * 1}] ; # *1 ?
		incr x $dx
		set usedColumn 0
	    }
	}

	if {$usedColumn} {
	    set sW [expr {$x + $dx}]
	} else {
	    set sW $x
	}

	if {$sW < $W} {
	    $canvas configure -scrollregion [list $pad $pad $sW $H]
	    $sbar configure -command ""
	    $canvas xview moveto 0
	    set noScroll 1
	} else {
	    $canvas configure -scrollregion [list $pad $pad $sW $H]
	    $sbar configure -command [list $canvas xview]
	    set noScroll 0
	}

	set colWidth $dx
	set itemsPerColumn [expr {($H-$pad) / $dy}]
	if {$itemsPerColumn < 1} {
	    set itemsPerColumn 1
	}

	my DrawSelection
    }

    method DrawSelection {} {
	$canvas delete selection
	$canvas itemconfigure selectionText -fill $fill
	$canvas dtag selectionText
	set cbg [ttk::style lookup TEntry -selectbackground focus]
	set cfg [ttk::style lookup TEntry -selectforeground focus]
	foreach item $selection {
	    set rTag [lindex $list $item 2]
	    foreach {iTag tTag text serial} $itemList($rTag) {
		break
	    }

	    set bbox [$canvas bbox $tTag]
	    $canvas create rect $bbox -fill $cbg -outline $cbg \
		-tags selection
	    $canvas itemconfigure $tTag -fill $cfg -tags selectionText
	}
	$canvas lower selection
	return
    }

    #	Speak the given text through the accessibility layer if a screen
    #	reader is running and the speak command is available; otherwise do
    #	nothing. Only speaks while the canvas has focus, so programmatic
    #	selection changes (e.g. typing in a file dialog's entry) do not
    #	interrupt other speech.
    #
    method Announce {text} {
	if {$text eq ""} return
	if {![llength [info commands ::tk::accessible::speak]]} return
	if {[focus] ne $canvas} return
	if {[catch {::tk::accessible::check_screenreader} r]} return
	if {$r ne "1"} return
	catch {::tk::accessible::speak $text}
    }

    #	Creates an IconList widget by assembling a canvas widget and a
    #	scrollbar widget. Sets all the bindings necessary for the IconList's
    #	operations.
    #
    method Create {} {
	variable hull
	set sbar [ttk::scrollbar $hull.sbar -orient horizontal -takefocus 0]
	catch {$sbar configure -highlightthickness 0}
	set canvas [canvas $hull.canvas -highlightthick 0 -takefocus 1 \
			-width 300p -height 90p \
			-background [ttk::style lookup Treeview -background {} white]]
	pack $sbar -side bottom -fill x -padx 1.5p -pady {0 1.5p}
	pack $canvas -expand yes -fill both -padx 1.5p -pady {1.5p 0}

	# Override the generic "canvas is not accessible" help text so screen
	# readers describe the list and its navigation keys.
	if {[llength [info commands ::tk::accessible::set_acc_help]]} {
		catch {
			::tk::accessible::set_acc_name $canvas "File list"
			::tk::accessible::set_acc_role $canvas "List"
			::tk::accessible::set_acc_help $canvas \
				"File list. Use arrow keys to move, Return to open."
		}
	}

	$sbar configure -command [list $canvas xview]
	$canvas configure -xscrollcommand [list $sbar set]

	# Initializes the max icon/text width and height and other variables
	#
	set maxIW 1
	set maxIH 1
	set maxTW 1
	set maxTH 1
	set numItems 0
	set noScroll 1
	set selection {}
	set index(anchor) ""
	set fill [ttk::style lookup Treeview -foreground {} black]

	# Creates the event bindings.
	#
	bind $canvas <Configure>	[namespace code {my WhenIdle Arrange}]

	bind $canvas <Button-1>		[namespace code {my Btn1 %x %y}]
	bind $canvas <B1-Motion>	[namespace code {my Motion1 %x %y}]
	bind $canvas <B1-Leave>		[namespace code {my Leave1 %x %y}]
	bind $canvas <Control-Button-1>	[namespace code {my CtrlBtn1 %x %y}]
	bind $canvas <Shift-Button-1>	[namespace code {my ShiftBtn1 %x %y}]
	bind $canvas <B1-Enter>		[list tk::CancelRepeat]
	bind $canvas <ButtonRelease-1>	[list tk::CancelRepeat]
	bind $canvas <Double-ButtonRelease-1> \
	    [namespace code {my Double1 %x %y}]

	bind $canvas <Control-B1-Motion> {;}
	bind $canvas <Control-Double-ButtonRelease-1> {;}
	bind $canvas <Shift-Double-ButtonRelease-1> {;}
	bind $canvas <Shift-B1-Motion>	[namespace code {my ShiftMotion1 %x %y}]

	bind $canvas <Shift-MouseWheel>	[namespace code {my MouseWheel %D}]
	bind $canvas <Option-Shift-MouseWheel>	[namespace code {my MouseWheel %D -12}]


	bind $canvas <<PrevLine>>	[namespace code {my UpDown -1}]
	bind $canvas <<NextLine>>	[namespace code {my UpDown  1}]
	bind $canvas <<PrevChar>>	[namespace code {my LeftRight -1}]
	bind $canvas <<NextChar>>	[namespace code {my LeftRight  1}]
	bind $canvas <Return>		[namespace code {my ReturnKey}]
	bind $canvas <Home>		[namespace code {my MoveTo 0}]
	bind $canvas <End>		[namespace code {my MoveTo end}]
	bind $canvas <Prior>		[namespace code {my Page -1}]
	bind $canvas <Next>		[namespace code {my Page 1}]
	bind $canvas <<SelectAll>>	[namespace code {my SelectAll}]
	if {[tk windowingsystem] ne "aqua"} {
	    bind $canvas <Control-Key-a>	[namespace code {my SelectAll}]
	}
	bind $canvas <Key>		[namespace code {my KeyPress %A}]
	bind $canvas <Alt-Key>		{# nothing}
	bind $canvas <Meta-Key>		{# nothing}
	bind $canvas <Control-Key>	{# nothing}
	bind $canvas <Command-Key>	{# nothing}
	bind $canvas <Fn-Key>		{# nothing}

	bind $canvas <FocusIn>		[namespace code {my FocusIn}]
	bind $canvas <FocusOut>		[namespace code {my FocusOut}]

	return $w
    }

    #	This procedure is invoked when the mouse leaves an entry window with
    #	button 1 down.  It scrolls the window up, down, left, or right,
    #	depending on where the mouse left the window, and reschedules itself
    #	as an "after" command so that the window continues to scroll until the
    #	mouse moves back into the window or the mouse button is released.
    #
    method AutoScan {} {
	if {![winfo exists $w]} return
	set x $oldX
	set y $oldY
	if {$noScroll} {
	    return
	}
	if {$x >= [winfo width $canvas]} {
	    $canvas xview scroll 1 units
	} elseif {$x < 0} {
	    $canvas xview scroll -1 units
	} elseif {$y >= [winfo height $canvas]} {
	    # do nothing
	} elseif {$y < 0} {
	    # do nothing
	} else {
	    return
	}
	my Motion1 $x $y
	set ::tk::Priv(afterId) [after 50 [namespace code {my AutoScan}]]
    }

    # ----------------------------------------------------------------------

    # Event handlers
    method MouseWheel {amount {factor -120.0}} {
	if {$noScroll || $::tk_strictMotif} {
	    return
	}
	$canvas xview scroll [expr {$amount/$factor}] units
    }
    method Btn1 {x y} {
	focus $canvas
	set i [$w index @$x,$y]
	if {$i eq ""} {
	    return
	}
	$w selection clear 0 end
	$w selection set $i
	$w selection anchor $i
    }
    method CtrlBtn1 {x y} {
	if {$options(-multiple)} {
	    focus $canvas
	    set i [$w index @$x,$y]
	    if {$i eq ""} {
		return
	    }
	    if {[$w selection includes $i]} {
		$w selection clear $i
	    } else {
		$w selection set $i
		$w selection anchor $i
	    }
	}
    }
    method ShiftBtn1 {x y} {
	if {$options(-multiple)} {
	    focus $canvas
	    set i [$w index @$x,$y]
	    if {$i eq ""} {
		return
	    }
	    if {[$w index anchor] eq ""} {
		$w selection anchor $i
	    }
	    $w selection clear 0 end
	    $w selection set anchor $i
	}
    }

    #	Gets called on button-1 motions
    #
    method Motion1 {x y} {
	set oldX $x
	set oldY $y
	set i [$w index @$x,$y]
	if {$i eq ""} {
	    return
	}
	$w selection clear 0 end
	$w selection set $i
    }
    method ShiftMotion1 {x y} {
	set oldX $x
	set oldY $y
	set i [$w index @$x,$y]
	if {$i eq ""} {
	    return
	}
	$w selection clear 0 end
	$w selection set anchor $i
    }
    method Double1 {x y} {
	if {[llength $selection]} {
	    $w invoke
	}
    }
    method ReturnKey {} {
	$w invoke
    }
    method Leave1 {x y} {
	set oldX $x
	set oldY $y
	my AutoScan
    }
    method FocusIn {} {
	$w state focus
	if {![info exists list]} {
	    return
	}
	if {[llength $selection]} {
	    my DrawSelection
	}
    }
    method FocusOut {} {
	$w state !focus
    }

    #	Moves the active element up or down by one element
    #
    # Arguments:
    #	amount -	+1 to move down one item, -1 to move back one item.
    #
    method UpDown amount {
	if {![info exists list]} {
	    return
	}
	set curr [$w selection get]
	if {[llength $curr] == 0} {
	    set i 0
	} else {
	    set i [$w index anchor]
	    if {$i eq ""} {
		return
	    }
	    incr i $amount
	}
	$w selection clear 0 end
	$w selection set $i
	$w selection anchor $i
	$w see $i
    }

    #	Moves the active element left or right by one column
    #
    # Arguments:
    #	amount -	+1 to move right one column, -1 to move left one
    #			column
    #
    #	Selects the item at the given index (or "end" for the last item),
    #	moving the anchor there.
    #
    method MoveTo i {
	if {![info exists list] || ![llength $list]} {
	    return
	}
	if {$i eq "end"} {
	    set i [expr {[llength $list] - 1}]
	}
	set i [$w index $i]
	$w selection clear 0 end
	$w selection set $i
	$w selection anchor $i
	$w see $i
    }

    #	Moves the selection by as many items as are visible.
    #
    method Page amount {
	if {![info exists list]} {
	    return
	}
	set columns [expr {max(1, [winfo width $canvas] / $colWidth)}]
	set i [$w index anchor]
	if {[llength [$w selection get]] == 0 || $i eq ""} {
	    set i 0
	} else {
	    incr i [expr {$amount * $columns * $itemsPerColumn}]
	}
	my MoveTo $i
    }

    method SelectAll {} {
	if {$options(-multiple) && [info exists list] && [llength $list]} {
	    $w selection set 0 [expr {[llength $list] - 1}]
	}
    }

    method LeftRight amount {
	if {![info exists list]} {
	    return
	}
	set curr [$w selection get]
	if {[llength $curr] == 0} {
	    set i 0
	} else {
	    set i [$w index anchor]
	    if {$i eq ""} {
		return
	    }
	    incr i [expr {$amount * $itemsPerColumn}]
	}
	$w selection clear 0 end
	$w selection set $i
	$w selection anchor $i
	$w see $i
    }

    #	Gets called when user enters an arbitrary key in the listbox.
    #
    method KeyPress key {
	append accel $key
	my Goto $accel
	after cancel $accelCB
	set accelCB [after 500 [namespace code {my Reset}]]
    }

    method Goto text {
	if {![info exists list]} {
	    return
	}
	if {$text eq "" || $numItems == 0} {
	    return
	}

	if {[llength [$w selection get]]} {
	    set start [$w index anchor]
	} else {
	    set start 0
	}
	set theIndex -1
	set less 0
	set len [string length $text]
	set len0 [expr {$len - 1}]
	set i $start

	# Search forward until we find a filename whose prefix is a
	# case-insensitive match with $text
	while {1} {
	    if {[string equal -nocase -length $len0 $textList($i) $text]} {
		set theIndex $i
		break
	    }
	    incr i
	    if {$i == $numItems} {
		set i 0
	    }
	    if {$i == $start} {
		break
	    }
	}

	if {$theIndex >= 0} {
	    $w selection clear 0 end
	    $w selection set $theIndex
	    $w selection anchor $theIndex
	    $w see $theIndex
	}
    }
    method Reset {} {
	unset -nocomplain accel
    }
}

# tk::DetailList --
#
#	A list of files with their size and modification time, used by the
#	"details" view of the Tk file dialogs.  It has the same interface as
#	tk::IconList, so that the dialogs can use either: the items are added
#	with [add], identified by their index, and [selection get] returns the
#	indices of the selected items.  The items are shown in the order they
#	are added.  Clicking a column heading calls -sortcommand with the
#	column name appended (name, size or modified); the [sortindicator]
#	method shows the sort column and direction.  Typing the beginning of a
#	file name selects the first matching file.

::tk::Megawidget create ::tk::DetailList ::tk::SimpleWidget {
    variable w hull options tree accel accelCB units

    method GetSpecs {} {
	concat [next] {
	    {-command "" "" ""}
	    {-multiple "" "" "0"}
	    {-sortcommand "" "" ""}
	}
    }

    method Create {} {
	set tree [ttk::treeview $hull.tree -columns {size modified} \
		-selectmode browse -height 8 \
		-yscrollcommand [list $hull.sbar set]]
	ttk::scrollbar $hull.sbar -orient vertical -command [list $tree yview]
	pack $hull.sbar -side right -fill y
	pack $tree -expand yes -fill both
	foreach {col name title anchor width stretch} {
		#0 name Name w 180p yes
		size size Size e 50p no
		modified modified Modified w 100p no} {
	    $tree heading $col -text [::tk::msgcat::mc $title] -anchor $anchor \
		-command [namespace code [list my SortCmd $name]]
	    $tree column $col -width [winfo pixels $tree $width] \
		-anchor $anchor -stretch $stretch
	}
	set accel ""
	set accelCB {}
	my TraceOption -multiple UpdateSelectMode
	my UpdateSelectMode

	bind $tree <<TreeviewSelect>> [list event generate $w <<ListboxSelect>>]
	bind $tree <Double-Button-1> [namespace code {my Invoke %x %y}]
	bind $tree <Return> [namespace code {my invoke}]
	bind $tree <Key> [namespace code {my KeyPress %A}]
	# Break so that Treeview's <<LineStart>> (Control-a on X11) does not
	# move the selection.
	bind $tree <<SelectAll>> "[namespace code {my SelectAll}]; break"
	if {[tk windowingsystem] ne "aqua"} {
	    bind $tree <Control-Key-a> "[namespace code {my SelectAll}]; break"
	}

	# Units for size
	if {$::tcl_platform(platform) eq "unix"} {
	    set units [list B KiB MiB GiB TiB PiB EiB]
	} else {
	    set units [list B KB MB GB TB PB EB]
	}

	return $w
    }

    method SelectAll {} {
	if {$options(-multiple) && [$tree size {}]} {
	    $tree selection set [$tree identifier {} 0] [$tree identifier {} end]
	}
    }

    method UpdateSelectMode args {
	$tree configure -selectmode \
		[expr {$options(-multiple) ? "extended" : "browse"}]
    }

    method focus {} {
	focus $tree
    }

    method deleteall {} {
	$tree delete [$tree children {}]
    }

    #	Adds files to the list.  As with tk::IconList, each item is a file
    #	path, its tail is displayed, $image is ignored, and the icons are
    #	taken from the list $icons or obtained with [tk fileicon].  The list
    #	$infos contains for each item a list {isdir size mtime}, as read
    #	with the directory; if it is empty, the file system is queried.
    #
    method add {image items {icons {}} {infos {}}} {
	set index [$tree size {}]
	foreach path $items icon $icons info $infos {
	    if {$info ne ""} {
		lassign $info isdir size mtime
	    } elseif {[catch {file stat $path st}]} {
		lassign {0 -1 0} isdir size mtime
	    } else {
		set isdir [expr {$st(type) eq "directory"}]
		set size [expr {$isdir ? -1 : $st(size)}]
		set mtime $st(mtime)
	    }
	    if {$icon eq ""} {
		set icon [tk fileicon [file normalize $path] 16]
	    }
	    $tree insert {} end -id $index -text [file tail $path] \
		    -image $icon \
		    -values [list [my FormatSize $size] [my FormatDate $mtime]]
	    incr index
	}
	return
    }

    method FormatSize {size} {
	if {$size < 0} {
	    return ""
	}
	foreach unit $units {
	    if {$size < 1024 || $unit eq ""} {
		break
	    }
	    set size [expr {$size / 1024.0}]
	}
	if {$unit eq "B"} {
	    return [format "%d %s" $size $unit]
	} else {
	    return [format "%.1f %s" $size $unit]
	}
    }

    method FormatDate {time} {
	# The date in the format of the user's locale (the regional
	# settings on Windows), the time in hours and minutes.
	if {$time > 0} {
	    return [clock format $time -format "%x %R" -locale system]
	}
    }

    method SortCmd {column} {
	if {$options(-sortcommand) ne ""} {
	    uplevel #0 [list {*}$options(-sortcommand) $column]
	}
    }

    #	Shows the sort indicator in the heading of $column (name, size or
    #	modified).
    #
    method sortindicator {column decreasing} {
	foreach {col name} {#0 name size size modified modified} {
	    if {$name ne $column} {
		$tree heading $col state {!user1 !selected !alternate}
	    } elseif {$decreasing} {
		$tree heading $col state {user1 selected !alternate}
	    } else {
		$tree heading $col state {user1 !selected alternate}
	    }
	}
    }

    #	Selects the first file whose name starts with the typed characters,
    #	starting from the current item.
    #
    method KeyPress key {
	if {$key eq "" || ![string is print $key] || [string is space $key]} {
	    return
	}
	append accel $key
	after cancel $accelCB
	set accelCB [after 500 [list catch [namespace code {set accel ""}]]]
	set start [$tree focus]
	if {$start eq "" || ![$tree exists $start]} {
	    set start [$tree identifier {} 0]
	}
	if {$start eq ""} {
	    return
	}
	set pattern [string map {\\ \\\\ * \\* ? \\? [ \\[ ] \\]} $accel]*
	set item [$tree search {} -glob -nocase -columns #0 \
		-start $start -wraparound $pattern]
	if {$item ne ""} {
	    $tree selection set [list $item]
	    $tree selection anchor $item
	    $tree focus $item
	    $tree see $item
	}
    }

    method get item {
	return [$tree item $item -text]
    }

    method index index {
	return [$tree index {} $index]
    }

    method see item {
	if {[catch {$tree see $item}]} {
	    catch {$tree see [$tree identifier {} 0]}
	}
    }

    method selection {op args} {
	switch -exact -- $op {
	    anchor {
		return [$tree selection anchor {*}$args]
	    }
	    clear {
		if {[llength $args]} {
		    set ids [my Ids {*}$args]
		    if {[llength $ids]} {
			$tree selection remove {*}$ids
		    }
		} else {
		    $tree selection set {}
		}
	    }
	    get {
		return [lsort -integer [$tree selection]]
	    }
	    includes {
		return [$tree selection includes {*}$args]
	    }
	    set {
		set ids [my Ids {*}$args]
		if {![llength $ids]} {
		    return
		}
		set first [lindex $ids 0]
		if {!$options(-multiple)} {
		    $tree selection set $first
		} else {
		    $tree selection add {*}$ids
		}
		$tree selection anchor $first
		$tree focus $first
		$tree see $first
	    }
	}
    }

    #	The item ids for index $first and optionally $last, to be passed
    #	to the treeview as an item or a range of items, or an empty list if
    #	there are no items.
    #
    method Ids {first {last ""}} {
	if {![$tree size {}]} {
	    return {}
	}
	lmap index [list $first {*}$last] {
	    $tree identifier {} $index
	}
    }

    method Invoke {x y} {
	if {[$tree identify region $x $y] in [list "heading" "separator"]} {
	    return
	}
	my invoke
    }

    method invoke {} {
	if {$options(-command) ne "" && [$tree selection present]} {
	    uplevel #0 $options(-command)
	}
    }
}


return

# Local Variables:
# mode: tcl
# fill-column: 78
# End:
