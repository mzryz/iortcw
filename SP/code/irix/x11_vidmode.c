/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// x11_vidmode.c -- changes the video output format for fullscreen modes
//
// The desktop keeps its size.  The output shows its top left corner, and it's
// up to the monitor to fill the screen with that.  The same approach is known
// to work from Technomancer's SDL2 for IRIX, github.com/techomancer/SDL.
//
// Don't list the available formats with XSGIvcListVideoFormats: asking for all
// of them has brought down the X server on VPro.  Go by name instead.

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../renderer/tr_local.h"
#include "x11_local.h"

#ifdef __sgi
#include <X11/extensions/XSGIvc.h>
#define RESTORE_COMMAND	"/usr/gfx/setmon -n"
#else
#define RESTORE_COMMAND	"echo restoring"
#endif

#define VIDEO_CHANNEL	0

extern cvar_t *r_displayRefresh;

static char		originalFormat[128];	// empty while it's in use
static FILE		*guardian;
static qboolean	failed;
static qboolean	restarting;

static int VidMode_Error( Display *dpy, XErrorEvent *event )
{
	failed = qtrue;
	return 0;
}

/*
===============
VidMode_Query

The name of the current format, and the part of the desktop it shows
===============
*/
static qboolean VidMode_Query( Display *dpy, int screen, char *name, int nameSize,
	int *x, int *y, int *width, int *height )
{
#ifdef __sgi
	XSGIvcChannelInfo	*info = NULL;
	qboolean			ok;

	if( !XSGIvcQueryChannelInfo( dpy, screen, VIDEO_CHANNEL, &info ) || !info )
		return qfalse;

	ok = info->active && info->vfinfo.name[ 0 ];
	if( ok )
	{
		Q_strncpyz( name, info->vfinfo.name, nameSize );
		*x = (int)info->source.x;
		*y = (int)info->source.y;
		*width = info->vfinfo.width;
		*height = info->vfinfo.height;
	}
	XFree( info );
	return ok;
#else
	// pretend, so that the rest can be tested elsewhere
	static char	current[128];
	const char	*fake = getenv( "IOQ3_FAKE_VIDEO" );

	if( !fake )
		return qfalse;
	if( !current[ 0 ] )
		Q_strncpyz( current, fake, sizeof( current ) );
	if( nameSize < 0 )
	{
		Q_strncpyz( current, name, sizeof( current ) );
		return qtrue;
	}
	Q_strncpyz( name, current, nameSize );
	*x = *y = 0;
	return sscanf( current, "%dx%d", width, height ) == 2;
#endif
}

static qboolean VidMode_Load( Display *dpy, int screen, char *name )
{
	int		(*oldHandler)( Display *, XErrorEvent * );
	Status	status;

	XSync( dpy, False );
	failed = qfalse;
	oldHandler = XSetErrorHandler( VidMode_Error );

	// nothing else should draw meanwhile
	XGrabServer( dpy );
#ifdef __sgi
	status = XSGIvcLoadVideoFormatByName( dpy, screen, VIDEO_CHANNEL, name );
#else
	status = VidMode_Query( dpy, screen, name, -1, NULL, NULL, NULL, NULL );
#endif
	XUngrabServer( dpy );
	XSync( dpy, False );

	XSetErrorHandler( oldHandler );
	return status && !failed;
}

/*
===============
VidMode_Exists

Only ask for formats that are known to be there
===============
*/
static qboolean VidMode_Exists( Display *dpy, int screen, const char *name )
{
#ifdef __sgi
	XSGIvcScreenInfo	info;
	FILE				*file;
	char				start[8];
	qboolean			ok;

	Com_Memset( &info, 0, sizeof( info ) );
	if( !XSGIvcQueryVideoScreenInfo( dpy, screen, &info ) || Q_stricmp( info.graphicsType, "odyssey" ) )
		return qfalse;		// only tried on VPro

	// make sure that it really is one, as the X server may not
	file = fopen( va( "/usr/gfx/ucode/ODSY/vof/%s.vfo", name ), "rb" );
	if( !file )
		return qfalse;
	ok = fread( start, 1, sizeof( start ), file ) == sizeof( start ) && !memcmp( start, "\0\0\0\4sdb ", 8 );
	fclose( file );
	if( !ok )
		ri.Printf( PRINT_WARNING, "WARNING: %s.vfo is damaged, not using it\n", name );
	return ok;
#else
	return !strcmp( name, "800x600_60" ) || !strcmp( name, "1024x768_75" );
#endif
}

/*
===============
VidMode_StartGuardian

Puts the format back if the game dies without doing so.  That closes the pipe,
which ends the read without an answer.
===============
*/
static void VidMode_StartGuardian( void )
{
	char command[256];

	Com_sprintf( command, sizeof( command ),
		"trap '' 1 2 3 15; read x; [ \"$x\" = done ] || " RESTORE_COMMAND " '%s' < /dev/null", originalFormat );
	fflush( stdout );
	guardian = popen( command, "w" );
	if( guardian )
		fcntl( fileno( guardian ), F_SETFD, FD_CLOEXEC );
}

static void VidMode_StopGuardian( void )
{
	void (*oldHandler)( int );

	if( !guardian )
		return;

	oldHandler = signal( SIGPIPE, SIG_IGN );
	fputs( "done\n", guardian );
	pclose( guardian );
	guardian = NULL;
	signal( SIGPIPE, oldHandler );
}

/*
===============
VidMode_Set

Make the output show width x height pixels, starting at x, y
===============
*/
qboolean VidMode_Set( Display *dpy, int screen, int width, int height, int *x, int *y )
{
	char	current[128], wanted[128];
	int		shownWidth = 0, shownHeight = 0;
	int		tries, waited;
	qboolean	loaded;
	static const int rates[] = { 60, 75, 72 };
	int		i;

	if( !VidMode_Query( dpy, screen, current, sizeof( current ), x, y, &shownWidth, &shownHeight ) )
		return qfalse;
	if( shownWidth == width && shownHeight == height )
		return qtrue;

	for( i = 0; i < ARRAY_LEN( rates ); i++ )
	{
		Com_sprintf( wanted, sizeof( wanted ), "%dx%d_%d", width, height,
			r_displayRefresh->integer ? r_displayRefresh->integer : rates[ i ] );
		if( VidMode_Exists( dpy, screen, wanted ) )
			break;
		if( r_displayRefresh->integer || i == ARRAY_LEN( rates ) - 1 )
		{
			ri.Printf( PRINT_ALL, "...no video format for %dx%d\n", width, height );
			return qfalse;
		}
	}

	if( !originalFormat[ 0 ] )
	{
		Q_strncpyz( originalFormat, current, sizeof( originalFormat ) );
		VidMode_StartGuardian();
	}

	ri.Printf( PRINT_ALL, "...switching the video output from %s to %s\n", current, wanted );
	for( tries = 1; tries <= 3; tries++ )
	{
		loaded = VidMode_Load( dpy, screen, wanted );

		// it may take a moment before it says that it has changed
		for( waited = 0; loaded && waited < 10; waited++ )
		{
			if( VidMode_Query( dpy, screen, current, sizeof( current ), x, y, &shownWidth, &shownHeight ) &&
				shownWidth == width && shownHeight == height )
			{
				ri.Printf( PRINT_ALL, "...the video output is %s, showing the desktop from %d,%d\n", current, *x, *y );
				return qtrue;
			}
			usleep( 100000 );
		}
		ri.Printf( PRINT_WARNING, "WARNING: try %d: %s, the video output is %s\n", tries,
			failed ? "X error" : loaded ? "accepted but not changed" : "refused", current );
		usleep( 500000 );
	}

	return qfalse;
}

/*
===============
VidMode_Restarting

The renderer is about to be shut down and started again, so leave the video
output alone until it's known what is wanted next
===============
*/
void VidMode_Restarting( void )
{
	restarting = qtrue;
}

/*
===============
VidMode_Shutdown
===============
*/
void VidMode_Shutdown( Display *dpy, int screen )
{
	if( !restarting )
		VidMode_Restore( dpy, screen );
	restarting = qfalse;
}

/*
===============
VidMode_Restore
===============
*/
void VidMode_Restore( Display *dpy, int screen )
{
	if( !originalFormat[ 0 ] )
		return;

	ri.Printf( PRINT_ALL, "...putting the video output back to %s\n", originalFormat );
	if( VidMode_Load( dpy, screen, originalFormat ) )
		VidMode_StopGuardian();
	else if( guardian )
	{
		// closing it without an answer makes it have a go
		pclose( guardian );
		guardian = NULL;
	}
	originalFormat[ 0 ] = '\0';
}
