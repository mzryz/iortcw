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
// up to the monitor to fill the screen with that.  This finds and loads formats
// in the same way as Technomancer's SDL2 for IRIX, github.com/techomancer/SDL,
// so nothing here depends on the kind of graphics card.
//
// Only list formats that match the monitor.  Asking XSGIvcListVideoFormats for
// all of them has brought down the X server on VPro.

#include <fcntl.h>
#include <math.h>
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
#define MAX_FORMATS		1000

typedef struct
{
	char	name[128];
	int		width, height;
	float	rate;
	int		fields;
} videoFormat_t;

extern cvar_t *r_displayRefresh;

static char		originalFormat[128];	// empty while it's in use
static FILE		*guardian;
static qboolean	failed;
static qboolean	restarting;

static videoFormat_t	*formats;		// what the monitor can show
static int				numFormats;
static qboolean			listed;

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
VidMode_List

Finds out once which formats there are for this card and monitor
===============
*/
static void VidMode_List( Display *dpy, int screen )
{
#ifdef __sgi
	XSGIvcVideoFormatInfo	pattern, *list;
	XSGIvcScreenInfo		info;
	int						(*oldHandler)( Display *, XErrorEvent * );
	int						i, count = 0;
#endif

	if( listed )
		return;
	listed = qtrue;

#ifdef __sgi
	Com_Memset( &pattern, 0, sizeof( pattern ) );
	Com_Memset( &info, 0, sizeof( info ) );

	XSync( dpy, False );
	oldHandler = XSetErrorHandler( VidMode_Error );
	if( XSGIvcQueryVideoScreenInfo( dpy, screen, &info ) )
		ri.Printf( PRINT_ALL, "...graphics type %s\n", info.graphicsType );

	// True is for only those that match the monitor, see above
	list = XSGIvcListVideoFormats( dpy, screen, VIDEO_CHANNEL, &pattern, 0, True, MAX_FORMATS, &count );
	XSync( dpy, False );
	XSetErrorHandler( oldHandler );

	if( !list )
		return;
	if( count > 0 )
		formats = malloc( count * sizeof( *formats ) );
	for( i = 0; formats && i < count; i++ )
	{
		videoFormat_t *format = &formats[ numFormats++ ];

		Q_strncpyz( format->name, list[ i ].name, sizeof( format->name ) );
		format->width = list[ i ].width;
		format->height = list[ i ].height;
		format->rate = list[ i ].verticalRetraceRate;
		format->fields = list[ i ].fieldCount;
	}
	XSGIvcFreeVideoFormatInfo( list );
	ri.Printf( PRINT_ALL, "...%d video formats match the monitor\n", numFormats );
#else
	{
		static videoFormat_t pretend[] = {
			{ "1600x1200_60", 1600, 1200, 60.0f, 1 },
			{ "1024x768_96s", 1024, 768, 96.0f, 2 },
			{ "1024x768_75", 1024, 768, 75.03f, 1 },
			{ "1024x768_60", 1024, 768, 59.94f, 1 },
			{ "800x600_72", 800, 600, 72.0f, 1 },
			{ "800x600_60i", 800, 600, 60.0f, 2 },
			{ "800x600_75", 800, 600, 75.0f, 1 },
			{ "640x480_50", 640, 480, 50.0f, 1 }
		};

		formats = pretend;
		numFormats = ARRAY_LEN( pretend );
	}
#endif
}

/*
===============
VidMode_Find

The best format of this size, or NULL
===============
*/
static const videoFormat_t *VidMode_Find( Display *dpy, int screen, int width, int height )
{
	const videoFormat_t	*best = NULL;
	float				bestScore = 0;
	int					i, sizes = 0;

	VidMode_List( dpy, screen );
	for( i = 0; i < numFormats; i++ )
	{
		const videoFormat_t	*format = &formats[ i ];
		int					rate = (int)( format->rate + 0.5f );
		float				score;

		if( format->width != width || format->height != height )
			continue;
		sizes++;

		if( r_displayRefresh->integer )
		{
			if( rate != r_displayRefresh->integer )
				continue;
			score = 0;
		}
		else if( rate < 55 )
			continue;
		else if( rate == 60 )
			score = 0;
		else if( rate == 75 )
			score = 1;
		else if( rate == 72 )
			score = 2;
		else
			score = 3 + fabs( format->rate - 60 );

		// interlaced and stereo ones only if there is nothing else
		if( format->fields > 1 )
			score += 1000;

		if( !best || score < bestScore )
		{
			best = format;
			bestScore = score;
		}
	}

	if( !best )
		ri.Printf( PRINT_ALL, "...no video format for %dx%d: %d of %d that match the monitor have this size\n",
			width, height, sizes, numFormats );
	return best;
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
	const videoFormat_t	*format;

	if( !VidMode_Query( dpy, screen, current, sizeof( current ), x, y, &shownWidth, &shownHeight ) )
		return qfalse;
	if( shownWidth == width && shownHeight == height )
		return qtrue;

	format = VidMode_Find( dpy, screen, width, height );
	if( !format )
		return qfalse;
	Q_strncpyz( wanted, format->name, sizeof( wanted ) );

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
