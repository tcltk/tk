# all.tcl --
#
# This file contains a top-level script to run all of the Tk
# tests. Execute it by invoking "source all.tcl" when running tktest
# in this directory.
#
# Copyright © 1998-1999 Scriptics Corporation.
#
# See the file "license.terms" for information on usage and redistribution
# of this file, and for a DISCLAIMER OF ALL WARRANTIES.

#
# REQUIREMENTS
#
package require tk ;# This is the Tk test suite; fail early if no Tk!
package require tcltest 2.2

#
# CONFIGURATION FOR TCLTEST AND THE TK TEST SUITE
#

# Temporary configuration for branch ftd-progstate
tcltest::configure -file testutils.test -constraints testutils -verbose beps
tcltest::configure -match "eval* wait* mwe-* after-*"
catch {tcltest::configure -iterations 5}; # supported by tcltest >= 2.6.0


# Options provided by the package tcltest
#
# defaults for the Tk test suite
tcltest::configure -singleproc 1
#
# options not configurable for the Tk test suite
set ignoredOptions [list -testdir]

#
# Non-tcltest options that are specific for the Tk test suite:
#
# -eyefriendly	: if set to one, test execution halts at appropriate places to
#		  allow the human eye to follow the changes on the screen.
#
array set tktestConf {
    -eyefriendly 0
}

# Process command line parameters
if {[llength $argv] & 1} {
    puts stderr "error: the number of command line parameters must be even (name - value pairs)."
    exit 1
}
set index 0
array set indices {
    ignored {}
    tkTestSuite {}
}
foreach {key value} $argv {
    if {$key in $ignoredOptions} {
	lappend indices(ignored) $index
	puts stderr "warning: the Tk test suite ignores the option \"$key\" on the command line."
    } elseif {$key in [array names tktestConf]} {
	set tktestConf($key) $value
	lappend indices(tkTestSuite) $index
    }
    incr index 2
}
set tcltestOptions $argv
foreach index [lsort -integer -decreasing [concat $indices(ignored) $indices(tkTestSuite)]] {
    set tcltestOptions [lreplace $tcltestOptions $index [expr {$index + 1}]]
}
tcltest::configure {*}$tcltestOptions
unset ignoredOptions index indices tcltestOptions

if {[tcltest::configure -singleproc] == 0} {
    #
    # Store non-tcltest settings specific for the Tk test suite in a
    # dedicated environment variable, so that they can be picked up by
    # testfiles that run in a separate process ("-singleproc 0").
    # Further processing takes place in main.tcl.
    #
    set env(TK_TESTFLAGS) [array get tktestConf]
}

# Set tcltest options that are not user-configurable for the Tk test suite
tcltest::configure -testdir [file normalize [file dirname [info script]]]

# Determine test files to skip
set skipFiles [tcltest::configure -notfile]
foreach {constraint definition fileList} {
    testutils	{}		    testutils.test
    unix	TCLTEST_BUILT_IN    {unixButton.test unixEmbed.test unixFont.test unixMenu.test \
					    unixSelect.test unixWm.test}
    win		TCLTEST_BUILT_IN    {winButton.test winClipboard.test winDialog.test winFont.test \
					    winMenu.test winMsgbox.test winSend.test winWm.test}
    wayland	{}		    {}
} {
    set toSkip 0
    if {$definition eq "TCLTEST_BUILT_IN"} {
	if {! [tcltest::testConstraint $constraint]} {
	    set toSkip 1
	}
    } elseif {$definition eq ""} {
	if {$constraint ni [tcltest::configure -constraints]} {
	    set toSkip 1
	}
    }
    if {$toSkip} {
	set skipFiles [concat $skipFiles $fileList]
    }
}

# Files to skip when running under Wayland
if {[tk windowingsystem] eq "wayland"} {
    lappend skipFiles embed.test safePrimarySelection.test
}
tcltest::configure -notfile [lsort -unique $skipFiles]
unset constraint definition fileList skipFiles toSkip

#
# RUN ALL TESTS
#

# Note: the environment variable ERROR_ON_FAILURES is set by Github CI
# The ttk tests are run separately, see ttk/all.tcl.
tcltest::configure -asidefromdir [concat [tcltest::configure -asidefromdir] ttk]

# Under Tk, tcltest::cleanupTests ends the process with exit status 0 when
# runAllTests calls it after the last test file, so runAllTests would neither
# list the test files that exited with errors nor return whether anything
# failed. Prevent that exit with the "interactive" constraint: at that point
# all tests have run, so it no longer affects which tests run.
# Tcl ticket 7abc1460c0; not needed with a tcltest where it is fixed.
rename tcltest::cleanupTests tcltest::CleanupTestsAndExit
proc tcltest::cleanupTests {{calledFromAllFile 0}} {
    if {$calledFromAllFile} {
	testConstraint interactive 1
    }
    tailcall CleanupTestsAndExit $calledFromAllFile
}

set failed [tcltest::runAllTests]
exit [expr {$failed && [info exists env(ERROR_ON_FAILURES)]}]
