/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/
// tr_smp.c -- draws on another processor while the next frame is prepared

#include "tr_local.h"

#ifdef USE_NATIVE_X11
#include <setjmp.h>
#include "../irix/worker.h"

/*
Only one thread at a time can use OpenGL.  Whole frames are drawn by the
render thread.  Anything else (loading, cinematics, screenshots, debugging) is
drawn by the main thread, which first waits for the render thread to finish and
then takes over the context.  It keeps it until the end of the next frame that
didn't need it.

The render thread mustn't call back into the rest of the engine, so what it
prints is kept for the main thread, and so are errors.
*/

typedef enum { JOB_DRAW, JOB_RELEASE, JOB_TEST } job_t;

static worker_t		*renderer;
static job_t		job;
static const void	*jobCommands;
static qboolean		mainHasContext = qtrue;
static qboolean		mainDrawsFrame;		// until the end of this frame
static qboolean		mainDrawsAlways;	// until the next restart
static qboolean		jobFailed;

static jmp_buf		jobError;
static qboolean		errorPending;
static int			errorCode;
static char			errorText[1024];
static char			printText[8192];
static int			printUsed;

static refimport_t	realImport;

// where the time goes, reported when the thread stops
static int			framesDrawn, msecDrawing, msecWaiting;

static qboolean R_OnRenderThread( void ) {
	return renderer && Worker_IsCurrent( renderer );
}

static void QDECL R_ThreadPrintf( int level, const char *fmt, ... ) __attribute__ ((format (printf, 2, 3)));
static void QDECL R_ThreadError( int level, const char *fmt, ... ) __attribute__ ((noreturn, format (printf, 2, 3)));

static void QDECL R_ThreadPrintf( int level, const char *fmt, ... ) {
	va_list	argptr;
	char	text[4096];
	int		len;

	va_start( argptr, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	if ( !R_OnRenderThread() ) {
		realImport.Printf( level, "%s", text );
		return;
	}
	if ( level == PRINT_DEVELOPER ) {
		return;
	}
	len = strlen( text );
	if ( printUsed + len < sizeof( printText ) ) {
		memcpy( printText + printUsed, text, len + 1 );
		printUsed += len;
	}
}

static void QDECL R_ThreadError( int level, const char *fmt, ... ) {
	va_list	argptr;
	char	text[1024];

	va_start( argptr, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	if ( R_OnRenderThread() ) {
		Q_strncpyz( errorText, text, sizeof( errorText ) );
		errorCode = level;
		errorPending = qtrue;
		longjmp( jobError, 1 );
	}
	realImport.Error( level, "%s", text );
}

void R_WrapImports( void ) {
	realImport = ri;
	ri.Printf = R_ThreadPrintf;
	ri.Error = R_ThreadError;
}

static void R_RenderJob( void ) {
	static qboolean	haveContext;		// only used by this thread's jobs

	if ( job == JOB_RELEASE ) {
		GLimp_MakeCurrent( qfalse );
		haveContext = qfalse;
		return;
	}

	if ( job == JOB_TEST ) {
		haveContext = qfalse;
	}
	if ( !haveContext ) {
		if ( !GLimp_MakeCurrent( qtrue ) ) {
			jobFailed = qtrue;
			return;
		}
		haveContext = qtrue;
	}

	if ( job == JOB_TEST ) {
		jobFailed = qglGetString( GL_RENDERER ) == NULL;
		return;
	}

	if ( !setjmp( jobError ) ) {
		RB_ExecuteRenderCommands( jobCommands );
		framesDrawn++;
		msecDrawing += backEnd.pc.msec;
	}
}

/*
R_WaitForRenderThread

Afterwards nothing is being drawn, so what it uses can be changed
*/
static void R_WaitForDrawing( qboolean raiseErrors ) {
	int		start;

	if ( !renderer || R_OnRenderThread() ) {
		return;
	}
	start = ri.Milliseconds();
	Worker_Wait( renderer );
	msecWaiting += ri.Milliseconds() - start;

	if ( printUsed ) {
		realImport.Printf( PRINT_ALL, "%s", printText );
		printUsed = 0;
	}
	if ( errorPending ) {
		errorPending = qfalse;
		if ( raiseErrors ) {
			realImport.Error( errorCode, "%s", errorText );
		}
	}
}

void R_WaitForRenderThread( void ) {
	R_WaitForDrawing( qtrue );
}

static void R_TakeBackContext( void ) {
	if ( mainHasContext ) {
		return;
	}
	job = JOB_RELEASE;
	Worker_Run( renderer );
	Worker_Wait( renderer );
	mainHasContext = GLimp_MakeCurrent( qtrue );
	if ( !mainHasContext ) {
		realImport.Error( ERR_FATAL, "Couldn't take OpenGL back from the render thread" );
	}
}

/*
R_TakeContext

Afterwards the main thread can use OpenGL for the rest of the frame
*/
void R_TakeContext( void ) {
	if ( !renderer || R_OnRenderThread() ) {
		return;
	}
	mainDrawsFrame = qtrue;
	R_WaitForDrawing( qtrue );
	R_TakeBackContext();
}

void R_DrawOnMainThread( qboolean always ) {
	mainDrawsFrame = qtrue;
	if ( always ) {
		mainDrawsAlways = qtrue;
	}
}

qboolean R_HaveRenderThread( void ) {
	return renderer != NULL;
}

// some of these change cvars, or allocate memory
static qboolean R_DebuggingDrawing( void ) {
	return r_measureOverdraw->integer || r_showImages->integer || r_debugSurface->integer;
}

/*
R_DrawInBackground

Called at the end of a frame, once the previous one is finished.  Returns
qfalse if the main thread should draw this one.
*/
qboolean R_DrawInBackground( const void *commands ) {
	qboolean onMain = mainDrawsFrame || mainDrawsAlways || R_DebuggingDrawing();

	mainDrawsFrame = qfalse;

	if ( !renderer ) {
		return qfalse;
	}
	if ( jobFailed ) {
		realImport.Printf( PRINT_WARNING, "WARNING: the render thread lost OpenGL, drawing without it\n" );
		jobFailed = qfalse;
		mainDrawsAlways = qtrue;
		onMain = qtrue;
	}
	if ( onMain ) {
		R_TakeBackContext();
		return qfalse;
	}

	if ( mainHasContext ) {
		GLimp_MakeCurrent( qfalse );
		mainHasContext = qfalse;
	}
	job = JOB_DRAW;
	jobCommands = commands;
	Worker_Run( renderer );
	return qtrue;
}

void R_StartRenderThread( void ) {
	mainHasContext = qtrue;
	mainDrawsFrame = qfalse;
	mainDrawsAlways = qfalse;
	errorPending = qfalse;
	jobFailed = qfalse;
	printUsed = 0;
	framesDrawn = msecDrawing = msecWaiting = 0;
	ri.Cvar_Set( "r_threadActive", "0" );

	if ( !r_smp->integer || renderer ) {
		return;
	}
	if ( !GLimp_ThreadsAllowed() ) {
		ri.Printf( PRINT_ALL, "...render thread not used, X can't be shared between threads\n" );
		return;
	}

	renderer = Worker_Create( "Renderer", R_RenderJob );
	if ( !renderer ) {
		return;
	}

	// make sure that OpenGL can be handed over and back before relying on it
	GLimp_MakeCurrent( qfalse );
	mainHasContext = qfalse;
	job = JOB_TEST;
	Worker_Run( renderer );
	Worker_Wait( renderer );
	R_TakeBackContext();

	if ( jobFailed ) {
		jobFailed = qfalse;
		ri.Printf( PRINT_WARNING, "...render thread not used, it couldn't use OpenGL\n" );
		Worker_Destroy( renderer );
		renderer = NULL;
		return;
	}
	ri.Cvar_Set( "r_threadActive", "1" );
	ri.Printf( PRINT_ALL, "...drawing in a separate thread\n" );
}

void R_StopRenderThread( void ) {
	if ( !renderer || R_OnRenderThread() ) {
		return;
	}
	// this can be part of handling an error, so don't raise another
	R_WaitForDrawing( qfalse );
	R_TakeBackContext();
	Worker_Destroy( renderer );
	renderer = NULL;
	if ( framesDrawn ) {
		ri.Printf( PRINT_ALL, "Render thread: %d frames, %.1f ms drawing, %.1f ms waited for it\n", framesDrawn,
			(float)msecDrawing / framesDrawn, (float)msecWaiting / framesDrawn );
	}
}
#endif
