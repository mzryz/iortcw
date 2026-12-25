iortcw for SGI IRIX
Return to Castle Wolfenstein, single player
===========================================

This is the program only.  You need your own copy of the game for its files.

What you need
-------------
- IRIX 6.5 and an R5000, R8000, R10000 or later processor (MIPS IV)
- graphics with OpenGL
- pak0.pk3 and sp_pak1.pk3 to sp_pak4.pk3 from the "main" folder of
  Return to Castle Wolfenstein

It has only been tested on an Octane with two R12000 processors, V12 graphics
and IRIX 6.5.30.  Other machines may work, but nobody has tried them yet.

Installing the game's files
---------------------------
As root, for everyone:

    cp pak0.pk3 sp_pak*.pk3 /usr/local/games/iortcw/main
    chmod 644 /usr/local/games/iortcw/main/*.pk3

Or only for you, in .iortcw/main in your home folder.  If they are already
somewhere else, start the game once in a terminal with RTCW set to the folder that
has "main" in it.  It remembers that.

Playing
-------
Choose Find > Games on the Toolchest, and open Wolfenstein.  If its icon looks like
any other program, log out and in again.  Or in a terminal:

    /usr/local/bin/iortcw

The first time it opens a 640x480 window.  For the whole screen:

    /usr/local/bin/iortcw +set r_fullscreen 1

The game remembers this.  If the monitor shows nothing, start it with
+set r_videoSwitch 0.

Your settings and saved games are in .iortcw/main in your home folder.  What the
last run said is in .iortcw/log, and the one before in .iortcw/log.old.

Removing it
-----------
    versions remove iortcw

This leaves the game's files that you copied, and your settings and saved games.

Source code and licence
-----------------------
This program is free software under the GNU General Public License, version 3,
with the additional terms from id Software.  See COPYING.txt.  There is no
warranty.  Notices for the libraries in it are in NOTICES.txt.

The source code, with more about settings and problems:

    https://github.com/mzryz/iortcw	(branch irix)

It is based on iortcw, https://github.com/iortcw/iortcw, and is not supported by
its authors, id Software or SGI.
