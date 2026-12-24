/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// x11_local.h -- state shared by the native X11 video and input code

#ifndef X11_LOCAL_H
#define X11_LOCAL_H

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>

typedef struct
{
	Display		*dpy;
	int			screen;
	Window		win;
	Window		backdrop;		// blanks the desktop around a smaller fullscreen mode
	Atom		wmDeleteWindow;
	qboolean	fullscreen;
	int			width, height;
} x11State_t;

// Owned by x11_glimp.c.  The renderer is always linked statically with this
// backend, so the input code can simply share it.
extern x11State_t x11;

// x11_vidmode.c
qboolean	VidMode_Set( Display *dpy, int screen, int width, int height, int *x, int *y );
void		VidMode_Restarting( void );
void		VidMode_Shutdown( Display *dpy, int screen );
void		VidMode_Restore( Display *dpy, int screen );

#endif
