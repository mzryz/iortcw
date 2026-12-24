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

// x11_glimp.c -- native GLX backend, used instead of SDL on IRIX

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../renderer/tr_local.h"
#include "../renderer/qgl.h"

#include "x11_local.h"
#include <GL/glx.h>

typedef enum
{
	RSERR_OK,
	RSERR_INVALID_MODE,
	RSERR_UNKNOWN
} rserr_t;

#define R_MODE_FALLBACK 3 // 640 * 480

#ifndef GLX_VISUAL_CAVEAT_EXT
#define GLX_VISUAL_CAVEAT_EXT	0x20
#endif
#ifndef GLX_NONE_EXT
#define GLX_NONE_EXT			0x8000
#endif
#ifndef GLX_SAMPLES_SGIS
#define GLX_SAMPLES_SGIS		100001
#endif

x11State_t x11;

static GLXContext	glxContext;
static Colormap		colormap;

int qglMajorVersion, qglMinorVersion;
int qglesMajorVersion, qglesMinorVersion;

void (APIENTRYP qglActiveTextureARB) (GLenum texture);
void (APIENTRYP qglClientActiveTextureARB) (GLenum texture);
void (APIENTRYP qglMultiTexCoord2fARB) (GLenum target, GLfloat s, GLfloat t);

void (APIENTRYP qglLockArraysEXT) (GLint first, GLsizei count);
void (APIENTRYP qglUnlockArraysEXT) (void);

// Only what the OpenGL 1 renderer uses.  These are core OpenGL 1.1, so they
// are bound at link time rather than looked up.
#define GLE(ret, name, ...) name##proc * qgl##name = NULL;
QGL_1_1_PROCS;
QGL_1_1_FIXED_FUNCTION_PROCS;
QGL_DESKTOP_1_1_PROCS;
QGL_DESKTOP_1_1_FIXED_FUNCTION_PROCS;
QGL_3_0_PROCS;		// always NULL, but gfxinfo checks it
#undef GLE

/*
===============
GLimp_BindProcs
===============
*/
static void GLimp_BindProcs( void )
{
#define GLE(ret, name, ...) qgl##name = (name##proc *)gl##name;
	QGL_1_1_PROCS;
	QGL_1_1_FIXED_FUNCTION_PROCS;
	QGL_DESKTOP_1_1_PROCS;
	QGL_DESKTOP_1_1_FIXED_FUNCTION_PROCS;
#undef GLE
}

/*
===============
GLimp_GetProc

glXGetProcAddress isn't dependable on IRIX, but libGL is linked in and
exports its extension entry points as ordinary symbols
===============
*/
static void *GLimp_GetProc( const char *name )
{
	static void *self = NULL;

	if( !self )
		self = dlopen( NULL, RTLD_LAZY );

	return self ? dlsym( self, name ) : NULL;
}

/*
===============
GLimp_HaveExtension

Whole word match; strstr would confuse names that are prefixes of others
===============
*/
static qboolean GLimp_HaveExtension( const char *list, const char *name )
{
	size_t len = strlen( name );
	const char *p = list;

	while( p && ( p = strstr( p, name ) ) != NULL )
	{
		if( ( p == list || p[ -1 ] == ' ' ) && ( p[ len ] == ' ' || p[ len ] == '\0' ) )
			return qtrue;

		p += len;
	}

	return qfalse;
}

extern cvar_t *r_smp;
static cvar_t *r_videoSwitch;
static qboolean threadsAllowed;
static volatile qboolean drawToFront;

/*
===============
GLimp_DestroyWindow
===============
*/
static void GLimp_DestroyWindow( void )
{
	if( !x11.dpy )
		return;

	if( glxContext )
	{
		glXMakeCurrent( x11.dpy, None, NULL );
		glXDestroyContext( x11.dpy, glxContext );
		glxContext = NULL;
	}

	if( x11.win )
	{
		XDestroyWindow( x11.dpy, x11.win );
		x11.win = None;
	}

	if( x11.backdrop )
	{
		XDestroyWindow( x11.dpy, x11.backdrop );
		x11.backdrop = None;
	}

	if( colormap )
	{
		XFreeColormap( x11.dpy, colormap );
		colormap = None;
	}

	XSync( x11.dpy, False );
}

/*
===============
GLimp_Shutdown
===============
*/
void GLimp_Shutdown( void )
{
	ri.IN_Shutdown();

	if( !x11.dpy )
		return;

	GLimp_DestroyWindow();
	VidMode_Shutdown( x11.dpy, x11.screen );
	XCloseDisplay( x11.dpy );
	Com_Memset( &x11, 0, sizeof( x11 ) );
}

/*
===============
GLimp_Minimize
===============
*/
void GLimp_Minimize( void )
{
	// Fullscreen windows bypass the window manager, so can't be iconified
	if( x11.win && !x11.fullscreen )
		XIconifyWindow( x11.dpy, x11.win, x11.screen );
}

/*
===============
GLimp_LogComment
===============
*/
void GLimp_LogComment( char *comment )
{
}

/*
===============
GLimp_SetGamma

deviceSupportsGamma is never set, so the renderer applies gamma to textures
===============
*/
void GLimp_SetGamma( unsigned char red[256], unsigned char green[256], unsigned char blue[256] )
{
}

/*
===============
GLimp_ChooseVisual

glXChooseVisual prefers the deepest colour buffer available.  On VPro that
means 10 or 12 bits per component, which costs fill rate and framebuffer
memory for nothing here, so score the visuals ourselves.
===============
*/
static XVisualInfo *GLimp_ChooseVisual( int wantColor, int wantDepth, int wantStencil,
	int wantSamples, qboolean wantStereo )
{
	XVisualInfo template, *list, *result = NULL;
	XVisualInfo *best = NULL;
	int bestScore = 0;
	int i, count = 0;
	const char *glxExtensions = glXQueryExtensionsString( x11.dpy, x11.screen );
	qboolean haveRating = GLimp_HaveExtension( glxExtensions, "GLX_EXT_visual_rating" );
	qboolean haveSamples = GLimp_HaveExtension( glxExtensions, "GLX_SGIS_multisample" ) ||
		GLimp_HaveExtension( glxExtensions, "GLX_ARB_multisample" );

	template.screen = x11.screen;
	list = XGetVisualInfo( x11.dpy, VisualScreenMask, &template, &count );

	for( i = 0; i < count; i++ )
	{
		XVisualInfo *v = &list[ i ];
		int useGL = 0, rgba = 0, db = 0, level = 0, stereo = 0;
		int r = 0, g = 0, b = 0, a = 0, depth = 0, stencil = 0, accum = 0;
		int samples = 0, caveat = GLX_NONE_EXT;
		int score;

		if( glXGetConfig( x11.dpy, v, GLX_USE_GL, &useGL ) || !useGL )
			continue;

		glXGetConfig( x11.dpy, v, GLX_RGBA, &rgba );
		glXGetConfig( x11.dpy, v, GLX_DOUBLEBUFFER, &db );
		glXGetConfig( x11.dpy, v, GLX_LEVEL, &level );
		glXGetConfig( x11.dpy, v, GLX_STEREO, &stereo );
		glXGetConfig( x11.dpy, v, GLX_RED_SIZE, &r );
		glXGetConfig( x11.dpy, v, GLX_GREEN_SIZE, &g );
		glXGetConfig( x11.dpy, v, GLX_BLUE_SIZE, &b );
		glXGetConfig( x11.dpy, v, GLX_ALPHA_SIZE, &a );
		glXGetConfig( x11.dpy, v, GLX_DEPTH_SIZE, &depth );
		glXGetConfig( x11.dpy, v, GLX_STENCIL_SIZE, &stencil );
		glXGetConfig( x11.dpy, v, GLX_ACCUM_RED_SIZE, &accum );
		if( haveRating )
			glXGetConfig( x11.dpy, v, GLX_VISUAL_CAVEAT_EXT, &caveat );
		if( haveSamples )
			glXGetConfig( x11.dpy, v, GLX_SAMPLES_SGIS, &samples );

		// Must haves
		if( !rgba || !db || level != 0 || !depth || !r || !g || !b )
			continue;
		if( !!stereo != !!wantStereo )
			continue;

		// Lowest score wins.  Being short of what was asked for is much worse
		// than having more of it than needed.
		score = 1;
		score += abs( ( r + g + b ) - wantColor ) * ( r + g + b < wantColor ? 40 : 10 );
		score += abs( depth - wantDepth ) * ( depth < wantDepth ? 40 : 2 );
		score += abs( stencil - wantStencil ) * ( stencil < wantStencil ? 40 : 2 );
		score += abs( samples - wantSamples ) * ( samples < wantSamples ? 100 : 200 );
		score += a + ( accum ? 5 : 0 );
		if( caveat != GLX_NONE_EXT )
			score += 10000;

		ri.Printf( PRINT_DEVELOPER, "visual 0x%x: rgba %d/%d/%d/%d z%d s%d ms%d accum%d score %d\n",
			(unsigned int)v->visualid, r, g, b, a, depth, stencil, samples, accum, score );

		if( !best || score < bestScore )
		{
			best = v;
			bestScore = score;
		}
	}

	if( best )
	{
		// Return a copy that can be freed independently of the list
		template.visualid = best->visualid;
		result = XGetVisualInfo( x11.dpy, VisualScreenMask | VisualIDMask, &template, &count );
	}

	if( list )
		XFree( list );

	return result;
}

/*
===============
GLimp_WaitForMap
===============
*/
static Bool GLimp_IsMapNotify( Display *dpy, XEvent *event, XPointer arg )
{
	return event->type == MapNotify && event->xmap.window == *(Window *)arg;
}

/*
===============
GLimp_CreateWindow
===============
*/
static qboolean GLimp_CreateWindow( XVisualInfo *visual, int width, int height,
	qboolean fullscreen, qboolean noborder )
{
	Window root = RootWindow( x11.dpy, x11.screen );
	int screenWidth = DisplayWidth( x11.dpy, x11.screen );
	int screenHeight = DisplayHeight( x11.dpy, x11.screen );
	XSetWindowAttributes attr;
	unsigned long mask;
	XSizeHints hints;
	XEvent event;
	int x = 0, y = 0;
	qboolean center = fullscreen || ri.Cvar_VariableIntegerValue( "r_centerWindow" );
	qboolean switched;
	int shownX, shownY;

	if( center )
	{
		x = ( screenWidth - width ) / 2;
		y = ( screenHeight - height ) / 2;
	}

	switched = fullscreen && r_videoSwitch->integer && ( width < screenWidth || height < screenHeight ) &&
		VidMode_Set( x11.dpy, x11.screen, width, height, &shownX, &shownY );
	if( switched )
	{
		x = shownX;
		y = shownY;
	}
	else
		VidMode_Restore( x11.dpy, x11.screen );

	colormap = XCreateColormap( x11.dpy, root, visual->visual, AllocNone );

	Com_Memset( &attr, 0, sizeof( attr ) );

	if( fullscreen && !switched && ( width < screenWidth || height < screenHeight ) )
	{
		// If the video output can't be switched, smaller modes are shown
		// centred with black all around
		attr.background_pixel = BlackPixel( x11.dpy, x11.screen );
		attr.override_redirect = True;
		x11.backdrop = XCreateWindow( x11.dpy, root, 0, 0, screenWidth, screenHeight, 0,
			CopyFromParent, InputOutput, CopyFromParent,
			CWBackPixel | CWOverrideRedirect, &attr );
		XMapRaised( x11.dpy, x11.backdrop );
	}

	attr.background_pixel = 0;
	attr.border_pixel = 0;
	attr.colormap = colormap;
	attr.override_redirect = fullscreen ? True : False;
	attr.event_mask = KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
		PointerMotionMask | StructureNotifyMask | FocusChangeMask;
	mask = CWBackPixel | CWBorderPixel | CWColormap | CWOverrideRedirect | CWEventMask;

	x11.win = XCreateWindow( x11.dpy, root, x, y, width, height, 0, visual->depth,
		InputOutput, visual->visual, mask, &attr );
	if( !x11.win )
		return qfalse;

	XStoreName( x11.dpy, x11.win, CLIENT_WINDOW_TITLE );
	XSetIconName( x11.dpy, x11.win, CLIENT_WINDOW_TITLE );

	Com_Memset( &hints, 0, sizeof( hints ) );
	hints.flags = PMinSize | PMaxSize | ( center ? USPosition : 0 );
	hints.x = x;
	hints.y = y;
	hints.min_width = hints.max_width = width;
	hints.min_height = hints.max_height = height;
	XSetWMNormalHints( x11.dpy, x11.win, &hints );

	x11.wmDeleteWindow = XInternAtom( x11.dpy, "WM_DELETE_WINDOW", False );
	XSetWMProtocols( x11.dpy, x11.win, &x11.wmDeleteWindow, 1 );

	if( noborder && !fullscreen )
	{
		// Understood by 4Dwm and every other Motif-like window manager
		long mwmHints[ 5 ] = { 2 /* decorations */, 0, 0, 0, 0 };
		Atom prop = XInternAtom( x11.dpy, "_MOTIF_WM_HINTS", False );

		XChangeProperty( x11.dpy, x11.win, prop, prop, 32, PropModeReplace,
			(unsigned char *)mwmHints, 5 );
	}

	XMapRaised( x11.dpy, x11.win );
	XIfEvent( x11.dpy, &event, GLimp_IsMapNotify, (XPointer)&x11.win );

	if( fullscreen )
	{
		// No window manager is going to give an override-redirect window focus
		XSetInputFocus( x11.dpy, x11.win, RevertToPointerRoot, CurrentTime );
	}

	x11.fullscreen = fullscreen;
	x11.width = width;
	x11.height = height;

	return qtrue;
}

static cvar_t	*r_noSwap;
static cvar_t	*r_copyFrame;
static cvar_t	*r_vertexPreclip;

/*
===============
GLimp_SetSwapInterval
===============
*/
static void GLimp_SetSwapInterval( int interval )
{
	const char *glxExtensions = glXQueryExtensionsString( x11.dpy, x11.screen );
	int (*swapInterval)( int ) = NULL;

	if( GLimp_HaveExtension( glxExtensions, "GLX_SGI_swap_control" ) )
		swapInterval = (int (*)( int ))GLimp_GetProc( "glXSwapIntervalSGI" );

	if( !swapInterval )
	{
		ri.Printf( PRINT_ALL, "...GLX_SGI_swap_control not found\n" );
		return;
	}

	// GLX_SGI_swap_control has no way of asking for unsynchronised swaps
	if( interval > 0 && swapInterval( interval ) )
		ri.Printf( PRINT_WARNING, "glXSwapIntervalSGI( %d ) failed\n", interval );
}

/*
===============
GLimp_SetMode
===============
*/
static rserr_t GLimp_SetMode( int mode, qboolean fullscreen, qboolean noborder )
{
	int screenWidth = DisplayWidth( x11.dpy, x11.screen );
	int screenHeight = DisplayHeight( x11.dpy, x11.screen );
	int colorBits, depthBits, stencilBits, samples;
	int r = 0, g = 0, b = 0;
	const char *version;
	XVisualInfo *visual;

	displayAspect = (float)screenWidth / (float)screenHeight;

	ri.Printf( PRINT_ALL, "...setting mode %d:", mode );

	if( mode == -2 )
	{
		glConfig.vidWidth = screenWidth;
		glConfig.vidHeight = screenHeight;
		glConfig.windowAspect = displayAspect;
	}
	else if( !R_GetModeInfo( &glConfig.vidWidth, &glConfig.vidHeight, &glConfig.windowAspect, mode ) )
	{
		ri.Printf( PRINT_ALL, " invalid mode\n" );
		return RSERR_INVALID_MODE;
	}

	ri.Printf( PRINT_ALL, " %d %d\n", glConfig.vidWidth, glConfig.vidHeight );

	if( fullscreen && ( glConfig.vidWidth > screenWidth || glConfig.vidHeight > screenHeight ) )
	{
		ri.Printf( PRINT_ALL, "...mode is larger than the %dx%d screen\n", screenWidth, screenHeight );
		return RSERR_INVALID_MODE;
	}

	GLimp_DestroyWindow();

	colorBits = r_colorbits->integer;
	if( !colorBits || colorBits >= 32 )
		colorBits = 24;
	depthBits = r_depthbits->integer ? r_depthbits->integer : 24;
	stencilBits = r_stencilbits->integer;
	samples = r_ext_multisample->integer;

	visual = GLimp_ChooseVisual( colorBits, depthBits, stencilBits, samples, r_stereoEnabled->integer != 0 );
	if( !visual )
	{
		ri.Printf( PRINT_ALL, "Couldn't get a visual\n" );
		return RSERR_UNKNOWN;
	}

	if( !GLimp_CreateWindow( visual, glConfig.vidWidth, glConfig.vidHeight, fullscreen, noborder ) )
	{
		XFree( visual );
		return RSERR_UNKNOWN;
	}

	glxContext = glXCreateContext( x11.dpy, visual, NULL, True );
	if( !glxContext || !glXMakeCurrent( x11.dpy, x11.win, glxContext ) )
	{
		ri.Printf( PRINT_ALL, "Couldn't create a GLX context\n" );
		XFree( visual );
		GLimp_DestroyWindow();
		return RSERR_UNKNOWN;
	}

	if( !glXIsDirect( x11.dpy, glxContext ) )
		ri.Printf( PRINT_WARNING, "WARNING: indirect rendering, this will be slow\n" );

	glXGetConfig( x11.dpy, visual, GLX_RED_SIZE, &r );
	glXGetConfig( x11.dpy, visual, GLX_GREEN_SIZE, &g );
	glXGetConfig( x11.dpy, visual, GLX_BLUE_SIZE, &b );
	glXGetConfig( x11.dpy, visual, GLX_DEPTH_SIZE, &glConfig.depthBits );
	glXGetConfig( x11.dpy, visual, GLX_STENCIL_SIZE, &glConfig.stencilBits );
	glConfig.colorBits = r + g + b;
	glConfig.isFullscreen = fullscreen;
	glConfig.stereoEnabled = r_stereoEnabled->integer != 0;
	glConfig.displayFrequency = 0;

	ri.Printf( PRINT_ALL, "Using visual 0x%x: %d color bits, %d depth, %d stencil display.\n",
		(unsigned int)visual->visualid, glConfig.colorBits, glConfig.depthBits, glConfig.stencilBits );

	XFree( visual );

	GLimp_BindProcs();

	version = (const char *)qglGetString( GL_VERSION );
	if( !version || sscanf( version, "%d.%d", &qglMajorVersion, &qglMinorVersion ) != 2 ||
		!QGL_VERSION_ATLEAST( 1, 1 ) )
	{
		ri.Error( ERR_FATAL, "Unsupported OpenGL version (%s), OpenGL 1.1 is required",
			version ? version : "unknown" );
	}

	GLimp_SetSwapInterval( r_swapInterval->integer );

	// IRIX can't turn off waiting for the retrace, so to measure speed don't
	// swap at all.  Everything is still drawn, but the window doesn't change.
	r_noSwap = ri.Cvar_Get( "r_noSwap", "0", 0 );

	// Copying the picture to the window instead doesn't have to wait, but it
	// takes time, and the picture can tear.
	r_copyFrame = ri.Cvar_Get( "r_copyFrame", "0", CVAR_ARCHIVE );

	// VPro has no real clipping, and gets polygons wrong that come very close
	// to the eye.  This makes the driver clip those: 1 = fast, 2 = thorough.
	r_vertexPreclip = ri.Cvar_Get( "r_vertexPreclip", "0", CVAR_ARCHIVE | CVAR_LATCH );
	if( r_vertexPreclip->integer && strstr( (const char *)glGetString( GL_EXTENSIONS ), "GL_SGIX_vertex_preclip" ) )
	{
		glEnable( 0x83EE /* GL_VERTEX_PRECLIP_SGIX */ );
		glHint( 0x83EF /* GL_VERTEX_PRECLIP_HINT_SGIX */,
			r_vertexPreclip->integer > 1 ? GL_NICEST : GL_FASTEST );
		ri.Printf( PRINT_ALL, "...using GL_SGIX_vertex_preclip\n" );
	}

	qglClearColor( 0, 0, 0, 1 );
	qglClear( GL_COLOR_BUFFER_BIT );
	glXSwapBuffers( x11.dpy, x11.win );

	return RSERR_OK;
}

/*
===============
GLimp_StartDriverAndSetMode
===============
*/
static qboolean GLimp_StartDriverAndSetMode( int mode, qboolean fullscreen, qboolean noborder )
{
	if( !x11.dpy )
	{
		int errorBase, eventBase;

		// this has to come before anything else that uses X
		if( r_smp->integer && !threadsAllowed )
			threadsAllowed = XInitThreads() ? qtrue : qfalse;

		x11.dpy = XOpenDisplay( NULL );
		if( !x11.dpy )
		{
			ri.Printf( PRINT_ALL, "Couldn't open X display \"%s\"\n", XDisplayName( NULL ) );
			return qfalse;
		}

		x11.screen = DefaultScreen( x11.dpy );

		if( !glXQueryExtension( x11.dpy, &errorBase, &eventBase ) )
			ri.Error( ERR_FATAL, "The X server has no GLX extension" );
	}

	if( fullscreen && ri.Cvar_VariableIntegerValue( "in_nograb" ) )
	{
		ri.Printf( PRINT_ALL, "Fullscreen not allowed with in_nograb 1\n" );
		ri.Cvar_Set( "r_fullscreen", "0" );
		fullscreen = qfalse;
	}

	return GLimp_SetMode( mode, fullscreen, noborder ) == RSERR_OK;
}

/*
===============
GLimp_InitExtensions
===============
*/
static void GLimp_InitExtensions( void )
{
	const char *extensions = (const char *)qglGetString( GL_EXTENSIONS );

	glConfig.textureCompression = TC_NONE;
	glConfig.textureEnvAddAvailable = qfalse;
	glConfig.numTextureUnits = 0;
	qglMultiTexCoord2fARB = NULL;
	qglActiveTextureARB = NULL;
	qglClientActiveTextureARB = NULL;
	qglLockArraysEXT = NULL;
	qglUnlockArraysEXT = NULL;
	textureFilterAnisotropic = qfalse;
	maxAnisotropy = 0;
	haveClampToEdge = qfalse;

	if( !r_allowExtensions->integer )
	{
		ri.Printf( PRINT_ALL, "* IGNORING OPENGL EXTENSIONS *\n" );
		return;
	}

	ri.Printf( PRINT_ALL, "Initializing OpenGL extensions\n" );

	if( r_ext_compressed_textures->integer &&
		GLimp_HaveExtension( extensions, "GL_ARB_texture_compression" ) &&
		GLimp_HaveExtension( extensions, "GL_EXT_texture_compression_s3tc" ) )
	{
		glConfig.textureCompression = TC_S3TC_ARB;
		ri.Printf( PRINT_ALL, "...using GL_EXT_texture_compression_s3tc\n" );
	}

	if( r_ext_texture_env_add->integer &&
		( GLimp_HaveExtension( extensions, "GL_EXT_texture_env_add" ) ||
		  GLimp_HaveExtension( extensions, "GL_ARB_texture_env_add" ) ) )
	{
		glConfig.textureEnvAddAvailable = qtrue;
		ri.Printf( PRINT_ALL, "...using GL_EXT_texture_env_add\n" );
	}
	else
		ri.Printf( PRINT_ALL, "...not using GL_EXT_texture_env_add\n" );

	if( r_ext_multitexture->integer && GLimp_HaveExtension( extensions, "GL_ARB_multitexture" ) )
	{
		GLint units = 0;

		qglMultiTexCoord2fARB = (void (APIENTRYP)( GLenum, GLfloat, GLfloat ))GLimp_GetProc( "glMultiTexCoord2fARB" );
		qglActiveTextureARB = (void (APIENTRYP)( GLenum ))GLimp_GetProc( "glActiveTextureARB" );
		qglClientActiveTextureARB = (void (APIENTRYP)( GLenum ))GLimp_GetProc( "glClientActiveTextureARB" );
		qglGetIntegerv( GL_MAX_TEXTURE_UNITS_ARB, &units );

		if( qglMultiTexCoord2fARB && qglActiveTextureARB && qglClientActiveTextureARB && units > 1 )
			glConfig.numTextureUnits = units;
		else
		{
			qglMultiTexCoord2fARB = NULL;
			qglActiveTextureARB = NULL;
			qglClientActiveTextureARB = NULL;
		}
	}
	ri.Printf( PRINT_ALL, qglActiveTextureARB ? "...using GL_ARB_multitexture\n" :
		"...not using GL_ARB_multitexture\n" );

	if( r_ext_compiled_vertex_array->integer &&
		GLimp_HaveExtension( extensions, "GL_EXT_compiled_vertex_array" ) )
	{
		qglLockArraysEXT = (void (APIENTRYP)( GLint, GLsizei ))GLimp_GetProc( "glLockArraysEXT" );
		qglUnlockArraysEXT = (void (APIENTRYP)( void ))GLimp_GetProc( "glUnlockArraysEXT" );

		if( !qglLockArraysEXT || !qglUnlockArraysEXT )
		{
			qglLockArraysEXT = NULL;
			qglUnlockArraysEXT = NULL;
		}
	}
	ri.Printf( PRINT_ALL, qglLockArraysEXT ? "...using GL_EXT_compiled_vertex_array\n" :
		"...not using GL_EXT_compiled_vertex_array\n" );

	if( r_ext_texture_filter_anisotropic->integer &&
		GLimp_HaveExtension( extensions, "GL_EXT_texture_filter_anisotropic" ) )
	{
		GLint anisotropy = 0;

		qglGetIntegerv( GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &anisotropy );
		if( anisotropy > 0 )
		{
			maxAnisotropy = anisotropy;
			textureFilterAnisotropic = qtrue;
			ri.Printf( PRINT_ALL, "...using GL_EXT_texture_filter_anisotropic (max: %i)\n", maxAnisotropy );
		}
	}

	if( QGL_VERSION_ATLEAST( 1, 2 ) || GLimp_HaveExtension( extensions, "GL_SGIS_texture_edge_clamp" ) )
	{
		haveClampToEdge = qtrue;
		ri.Printf( PRINT_ALL, "...using GL_SGIS_texture_edge_clamp\n" );
	}
	else
		ri.Printf( PRINT_ALL, "...GL_SGIS_texture_edge_clamp not found\n" );
}

/*
===============
GLimp_Init
===============
*/
void GLimp_Init( qboolean fixedFunction )
{
	int length;

	if( !fixedFunction )
		ri.Error( ERR_FATAL, "Only the OpenGL 1 renderer is supported by the native X11 backend" );

	ri.Cvar_Get( "r_centerWindow", "0", CVAR_ARCHIVE | CVAR_LATCH );
	r_videoSwitch = ri.Cvar_Get( "r_videoSwitch", "1", CVAR_ARCHIVE | CVAR_LATCH );
	ri.Cvar_Get( "r_availableModes", "", CVAR_ROM );

	if( ri.Cvar_VariableIntegerValue( "com_abnormalExit" ) )
	{
		ri.Cvar_Set( "r_mode", va( "%d", R_MODE_FALLBACK ) );
		ri.Cvar_Set( "r_fullscreen", "0" );
		ri.Cvar_Set( "r_centerWindow", "0" );
		ri.Cvar_Set( "com_abnormalExit", "0" );
	}

	ri.Sys_GLimpInit();

	if( !GLimp_StartDriverAndSetMode( r_mode->integer, r_fullscreen->integer, r_noborder->integer ) )
	{
		ri.Printf( PRINT_ALL, "Setting r_mode %d failed, falling back on r_mode %d\n",
			r_mode->integer, R_MODE_FALLBACK );

		if( !GLimp_StartDriverAndSetMode( R_MODE_FALLBACK, qfalse, qfalse ) )
			ri.Error( ERR_FATAL, "GLimp_Init() - could not load OpenGL subsystem" );
	}

	r_fullscreen->modified = qfalse;

	glConfig.driverType = GLDRV_ICD;
	glConfig.hardwareType = GLHW_GENERIC;
	glConfig.deviceSupportsGamma = qfalse;

	Q_strncpyz( glConfig.vendor_string, (const char *)qglGetString( GL_VENDOR ), sizeof( glConfig.vendor_string ) );
	Q_strncpyz( glConfig.renderer_string, (const char *)qglGetString( GL_RENDERER ), sizeof( glConfig.renderer_string ) );
	Q_strncpyz( glConfig.version_string, (const char *)qglGetString( GL_VERSION ), sizeof( glConfig.version_string ) );
	Q_strncpyz( glConfig.extensions_string, (const char *)qglGetString( GL_EXTENSIONS ), sizeof( glConfig.extensions_string ) );

	length = strlen( glConfig.renderer_string );
	if( length && glConfig.renderer_string[ length - 1 ] == '\n' )
		glConfig.renderer_string[ length - 1 ] = '\0';

	ri.Printf( PRINT_ALL, "GL_RENDERER: %s\n", glConfig.renderer_string );

	GLimp_InitExtensions();

	ri.IN_Init( &x11 );
}

/*
===============
GLimp_ThreadsAllowed

Whether the window can be drawn to from another thread
===============
*/
qboolean GLimp_ThreadsAllowed( void )
{
	return threadsAllowed;
}

/*
===============
GLimp_MakeCurrent

Take or give up OpenGL for the calling thread
===============
*/
qboolean GLimp_MakeCurrent( qboolean current )
{
	if( current )
		return glXMakeCurrent( x11.dpy, x11.win, glxContext ) ? qtrue : qfalse;
	return glXMakeCurrent( x11.dpy, None, NULL ) ? qtrue : qfalse;
}

/*
===============
GLimp_CheckFullscreen
===============
*/
void GLimp_CheckFullscreen( void )
{
	// this belongs to the main thread, so note it for GLimp_EndFrame
	drawToFront = !Q_stricmp( r_drawBuffer->string, "GL_FRONT" );

	if( !r_fullscreen->modified )
		return;
	r_fullscreen->modified = qfalse;

	if( r_fullscreen->integer && ri.Cvar_VariableIntegerValue( "in_nograb" ) )
	{
		ri.Printf( PRINT_ALL, "Fullscreen not allowed with in_nograb 1\n" );
		ri.Cvar_Set( "r_fullscreen", "0" );
		r_fullscreen->modified = qfalse;
	}
	else if( !!r_fullscreen->integer != x11.fullscreen )
		ri.Cmd_ExecuteText( EXEC_APPEND, "vid_restart\n" );
}

/*
===============
GLimp_CopyFrame

Show the finished picture without swapping, so without waiting for the retrace
===============
*/
static void GLimp_CopyFrame( void )
{
	// everything that the renderer keeps track of has to stay as it was
	glPushAttrib( GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_CURRENT_BIT |
		GL_PIXEL_MODE_BIT | GL_TRANSFORM_BIT | GL_VIEWPORT_BIT );

	glDisable( GL_ALPHA_TEST );
	glDisable( GL_BLEND );
	glDisable( GL_CLIP_PLANE0 );
	glDisable( GL_DEPTH_TEST );
	glDisable( GL_DITHER );
	glDisable( GL_FOG );
	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	glDisable( GL_TEXTURE_2D );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

	glViewport( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
	glMatrixMode( GL_PROJECTION );
	glPushMatrix();
	glLoadIdentity();
	glMatrixMode( GL_MODELVIEW );
	glPushMatrix();
	glLoadIdentity();

	glReadBuffer( GL_BACK );
	glDrawBuffer( GL_FRONT );
	glRasterPos2f( -1, -1 );
	glCopyPixels( 0, 0, glConfig.vidWidth, glConfig.vidHeight, GL_COLOR );

	glPopMatrix();
	glMatrixMode( GL_PROJECTION );
	glPopMatrix();
	glPopAttrib();
	glFlush();
}

/*
===============
GLimp_EndFrame

May be called from the render thread
===============
*/
void GLimp_EndFrame( void )
{
	// don't flip if drawing to front buffer
	if( r_noSwap->integer )
		glFlush();
	else if( !drawToFront )
	{
		if( r_copyFrame->integer )
			GLimp_CopyFrame();
		else
			glXSwapBuffers( x11.dpy, x11.win );
	}
}
