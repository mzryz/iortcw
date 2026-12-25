/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// profile.c -- a small sampling profiler, for systems without a better one
//
// Set IORTCW_PROFILE to a file name.  From the start of a timedemo, or while the game
// starts and loads a level if IORTCW_PROFILE_LOADING is set too, a timer notes which
// instruction is executing, and the file gets one line for each address seen:
// "count address return-address library offset-in-library name second"

#ifndef __sgi
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <ucontext.h>

int Sys_Milliseconds( void );

#if defined( __sgi )
#ifndef CTX_EPC
#define CTX_RA	31
#define CTX_EPC	35
#endif
#define SAMPLE_PC( uc )	( (unsigned long)(uc)->uc_mcontext.gregs[CTX_EPC] )
#define SAMPLE_RA( uc )	( (unsigned long)(uc)->uc_mcontext.gregs[CTX_RA] )
#elif defined( __linux__ ) && defined( __x86_64__ )
#define SAMPLE_PC( uc )	( (unsigned long)(uc)->uc_mcontext.gregs[REG_RIP] )
#define SAMPLE_RA( uc )	0ul
#endif

void Sys_ProfileStart( void );
void Sys_ProfileLoading( void );
void Sys_ProfileLoaded( void );
void Sys_ProfileModule( const char *name, void *address );

#ifdef SAMPLE_PC

#define MAX_SAMPLES	65536

typedef struct {
	unsigned long	pc, ra;
	int				second;		// only while loading
} sample_t;

// the start of what every system's Dl_info looks like
typedef struct {
	const char	*fname;
	void		*fbase;
	const char	*sname;
	void		*saddr;
	long		spare[8];
} libInfo_t;

static sample_t			samples[MAX_SAMPLES];
static volatile int		numSamples;
static volatile int		lostSamples;
static int				loading;

static void ProfileTick( int sig, siginfo_t *info, void *context )
{
	ucontext_t *uc = (ucontext_t *)context;

	if( !uc )
		return;
	if( numSamples >= MAX_SAMPLES )
	{
		lostSamples++;
		return;
	}
	samples[ numSamples ].pc = SAMPLE_PC( uc );
	samples[ numSamples ].ra = SAMPLE_RA( uc );
	samples[ numSamples ].second = loading ? Sys_Milliseconds() / 1000 : 0;
	numSamples++;
}

static int CompareSamples( const void *a, const void *b )
{
	const sample_t *x = a, *y = b;

	if( x->pc != y->pc )
		return x->pc < y->pc ? -1 : 1;
	if( x->ra != y->ra )
		return x->ra < y->ra ? -1 : 1;
	return x->second - y->second;
}

static const char *landmarks[] = {
	"glBegin", "glEnd", "glVertex3fv", "glTexCoord2fv", "glColor4ubv", "glArrayElement", "glDrawElements",
	"glVertexPointer", "glBindTexture", "glEnable", "glBlendFunc", "glDepthRange", "glFlush", "glTexSubImage2D",
	"glXSwapBuffers", "glLoadMatrixf", "glEnableClientState", "glTexEnvf", "memcpy", "memset", "sin", "cos",
	"sqrt", "atan2", "floor", "lrintf", "qsort", "malloc", "read", "write", "select", "ioctl", "gettimeofday",
	"alWriteFrames", "alGetFilled", "alGetFillable", "XPending", "XSync"
};

static struct {
	char			name[32];
	unsigned long	address;
} modules[16];
static int numModules;

static void ProfileWrite( void )
{
	static int			written;
	struct itimerval	off;
	int					(*lookup)( void *, void * );
	void				*self;
	FILE				*f;
	int					i, j;

	if( written )
		return;
	written = 1;

	memset( &off, 0, sizeof( off ) );
	setitimer( ITIMER_PROF, &off, NULL );

	f = fopen( getenv( "IORTCW_PROFILE" ), "w" );
	if( !f )
		return;

	// not every version of IRIX has dladdr
	self = dlopen( NULL, RTLD_LAZY );
	lookup = self ? (int (*)( void *, void * ))dlsym( self, "dladdr" ) : NULL;

	fprintf( f, "# %d samples, %d lost\n", numSamples, lostSamples );
	// some landmarks, for working out what the unknown addresses are
	for( i = 0; self && i < (int)( sizeof( landmarks ) / sizeof( landmarks[0] ) ); i++ )
	{
		void *address = dlsym( self, landmarks[i] );

		if( address )
			fprintf( f, "# at %lx %s\n", (unsigned long)address, landmarks[i] );
	}

	for( i = 0; i < numModules; i++ )
		fprintf( f, "# module %lx %s\n", modules[i].address, modules[i].name );

	qsort( samples, numSamples, sizeof( samples[0] ), CompareSamples );
	for( i = 0; i < numSamples; i = j )
	{
		libInfo_t	info;

		for( j = i + 1; j < numSamples && !CompareSamples( &samples[i], &samples[j] ); j++ )
			;
		memset( &info, 0, sizeof( info ) );
		if( !lookup || !lookup( (void *)samples[i].pc, &info ) || !info.fname )
		{
			info.fname = "?";
			info.fbase = NULL;
			info.sname = NULL;
		}
		fprintf( f, "%d %lx %lx %s %lx %s %d\n", j - i, samples[i].pc, samples[i].ra,
			info.fname, samples[i].pc - (unsigned long)info.fbase, info.sname ? info.sname : "-", samples[i].second );
	}
	fclose( f );
}

// remembers the address of a module's vmMain
void Sys_ProfileModule( const char *name, void *address )
{
	if( numModules < (int)( sizeof( modules ) / sizeof( modules[0] ) ) )
	{
		const char *slash = strrchr( name, '/' );

		strncpy( modules[numModules].name, slash ? slash + 1 : name, sizeof( modules[0].name ) - 1 );
		modules[numModules++].address = (unsigned long)address;
	}
}

void Sys_ProfileStart( void )
{
	struct sigaction	sa;
	static int			started;
	struct itimerval	tick;
	const char			*path = getenv( "IORTCW_PROFILE" );

	if( started || !path || !*path )
		return;
	started = 1;

	memset( &sa, 0, sizeof( sa ) );
	sa.sa_sigaction = ProfileTick;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigemptyset( &sa.sa_mask );
	if( sigaction( SIGPROF, &sa, NULL ) )
		return;

	atexit( ProfileWrite );

	tick.it_interval.tv_sec = tick.it_value.tv_sec = 0;
	tick.it_interval.tv_usec = tick.it_value.tv_usec = getenv( "IORTCW_PROFILE_LOADING" ) ? 1000 : 10000;
	setitimer( ITIMER_PROF, &tick, NULL );
	fprintf( stderr, "Profiling to %s\n", path );
}

void Sys_ProfileLoading( void )
{
	if( getenv( "IORTCW_PROFILE_LOADING" ) )
	{
		loading = 1;
		Sys_ProfileStart();
	}
}

void Sys_ProfileLoaded( void )
{
	if( getenv( "IORTCW_PROFILE" ) && getenv( "IORTCW_PROFILE_LOADING" ) )
		ProfileWrite();
}

#else

void Sys_ProfileLoading( void )
{
}

void Sys_ProfileLoaded( void )
{
}

void Sys_ProfileModule( const char *name, void *address )
{
}

void Sys_ProfileStart( void )
{
}

#endif
