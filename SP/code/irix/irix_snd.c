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

// irix_snd.c -- sound output through the IRIX Audio Library
//
// The mixer expects a ring buffer that hardware reads from.  Here a thread
// hands the ring to the Audio Library a little at a time, so that a slow frame
// doesn't interrupt the sound as long as enough was mixed ahead.  It stops at
// the end of what has been mixed, which gives silence instead of old sound.

#include <pthread.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "../qcommon/q_shared.h"
#include "../client/snd_local.h"
#include "../client/client.h"
#include "worker.h"

#define RING_FRAMES	16384	// must exceed s_mixahead at the highest rate
#define FEED_MSEC	10

static int		queueTarget;	// frames to keep queued

// Output_Open sets dma.speed and queueTarget.  Output_Write never has to wait,
// as the queue has room for twice the target.
static qboolean	Output_Open( int speed, int latency );
static int		Output_Filled( void );
static void		Output_Write( const short *frames, int count );
static void		Output_Close( void );

static qboolean	isOpen;
static worker_t	*feeder;
static volatile int stopFeeding;

static pthread_mutex_t feedLock = PTHREAD_MUTEX_INITIALIZER;
// these belong to whoever has the lock
static int		ringPos;		// next frame of the ring to hand over
static int		ringEnd;		// where the mixed sound ends
static struct {
	qboolean	started;
	double		dry;			// when the queue was found empty, or 0
	qboolean	nothingMixed;	// it was the game that was late
	int			lateGame, lateFeeder;
	double		longest;
} gaps;

static double Msec( void )
{
	struct timeval tv;

	gettimeofday( &tv, NULL );
	return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0;
}

/*
===============
Feed

Tops up the queue
===============
*/
static void Feed( void )
{
	int filled, frames, mixed;

	pthread_mutex_lock( &feedLock );

	filled = Output_Filled();
	frames = queueTarget - filled;
	mixed = ( ringEnd - ringPos + RING_FRAMES ) % RING_FRAMES;
	if( mixed > RING_FRAMES * 3 / 4 )
		mixed = 0;		// already went past the end

	if( filled <= 0 && gaps.started && !gaps.dry )
	{
		gaps.dry = Msec();
		gaps.nothingMixed = !mixed;
	}

	if( frames > mixed )
		frames = mixed;

	if( frames > 0 )
	{
		if( gaps.dry )
		{
			double length = Msec() - gaps.dry;

			// longer ones are levels being loaded
			if( length < 1000 )
			{
				if( gaps.nothingMixed )
					gaps.lateGame++;
				else
					gaps.lateFeeder++;
				if( length > gaps.longest )
					gaps.longest = length;
			}
			gaps.dry = 0;
		}
		gaps.started = qtrue;
	}

	while( frames > 0 )
	{
		int count = RING_FRAMES - ringPos;

		if( count > frames )
			count = frames;

		Output_Write( (short *)dma.buffer + ringPos * 2, count );
		ringPos = ( ringPos + count ) % RING_FRAMES;
		frames -= count;
	}

	pthread_mutex_unlock( &feedLock );
}

static void FeedLoop( void )
{
	struct timespec pause;

	pause.tv_sec = 0;
	pause.tv_nsec = FEED_MSEC * 1000000;
	while( !stopFeeding )
	{
		Feed();
		nanosleep( &pause, NULL );
	}
}

/*
===============
SNDDMA_Init
===============
*/
qboolean SNDDMA_Init( void )
{
	cvar_t *s_alSpeed, *s_alLatency;

	if( isOpen )
		return qtrue;

	s_alSpeed = Cvar_Get( "s_alSpeed", "22050", CVAR_ARCHIVE | CVAR_LATCH );
	s_alLatency = Cvar_Get( "s_alLatency", "80", CVAR_ARCHIVE | CVAR_LATCH );

	if( !Output_Open( Com_Clamp( 8000, 48000, s_alSpeed->integer ),
		Com_Clamp( 20, 150, s_alLatency->integer ) ) )
		return qfalse;

	dma.channels = 2;
	dma.samplebits = 16;
	dma.isfloat = qfalse;
	dma.fullsamples = RING_FRAMES;
	dma.samples = RING_FRAMES * dma.channels;
	dma.submission_chunk = 1;
	dma.buffer = calloc( dma.samples, sizeof( short ) );
	if( !dma.buffer )
	{
		Output_Close();
		return qfalse;
	}

	ringPos = ringEnd = 0;
	Com_Memset( &gaps, 0, sizeof( gaps ) );
	isOpen = qtrue;

	stopFeeding = 0;
	feeder = Worker_Create( "Sound output", FeedLoop );
	if( feeder )
		Worker_Run( feeder );

	return qtrue;
}

/*
===============
SNDDMA_GetDMAPos
===============
*/
int SNDDMA_GetDMAPos( void )
{
	int pos;

	if( !isOpen )
		return 0;

	if( !feeder )
		Feed();

	pthread_mutex_lock( &feedLock );
	pos = ringPos;
	pthread_mutex_unlock( &feedLock );

	return pos * dma.channels;
}

/*
===============
SNDDMA_Mixed

Everything before endtime is ready to be played.  May be called by the mixer's
thread.
===============
*/
void SNDDMA_Mixed( int endtime )
{
	if( !isOpen )
		return;

	pthread_mutex_lock( &feedLock );
	ringEnd = endtime % RING_FRAMES;
	pthread_mutex_unlock( &feedLock );
}

/*
===============
SNDDMA_MaxAhead

How far to mix ahead.  All of it is mixed again each frame, so this goes by how
long frames have been taking lately.  What is in the queue comes on top.
===============
*/
int SNDDMA_MaxAhead( void )
{
	static double last, peak;
	double now = Msec(), frame = now - last;

	last = now;
	if( frame < 0 || frame > 500 )
		frame = 0;
	peak *= 0.99;
	if( frame > peak )
		peak = frame;

	return dma.speed * Com_Clamp( 120, 200, 30 + peak * 1.5 ) / 1000;
}

/*
===============
SNDDMA_Shutdown
===============
*/
void SNDDMA_Shutdown( void )
{
	if( !isOpen )
		return;

	stopFeeding = 1;
	Worker_Destroy( feeder );
	feeder = NULL;
	isOpen = qfalse;

	Com_Printf( "Sound output: %d gaps from slow frames, %d from a late thread, longest %.0f ms\n",
		gaps.lateGame, gaps.lateFeeder, gaps.longest );

	Output_Close();
	free( dma.buffer );
	dma.buffer = NULL;
}

void SNDDMA_BeginPainting( void )
{
}

void SNDDMA_Submit( void )
{
}

#ifdef __sgi

#include <dmedia/audio.h>

static ALport	alPort;

static qboolean Output_Open( int speed, int latency )
{
	ALconfig config;
	ALpv param;

	param.param = AL_RATE;
	param.value.ll = alDoubleToFixed( (double)speed );
	if( alSetParams( AL_DEFAULT_OUTPUT, &param, 1 ) < 0 || param.sizeOut < 0 )
		Com_Printf( "Couldn't set output rate to %d: %s\n", speed, alGetErrorString( oserror() ) );

	// Another program may have the final say, so use what we actually got
	param.param = AL_RATE;
	if( alGetParams( AL_DEFAULT_OUTPUT, &param, 1 ) >= 0 && param.sizeOut >= 0 )
	{
		int actual = (int)( alFixedToDouble( param.value.ll ) + 0.5 );

		if( actual > 0 )
			speed = actual;
	}

	config = alNewConfig();
	if( !config )
	{
		Com_Printf( "alNewConfig failed: %s\n", alGetErrorString( oserror() ) );
		return qfalse;
	}

	queueTarget = speed * latency / 1000;

	alSetSampFmt( config, AL_SAMPFMT_TWOSCOMP );
	alSetWidth( config, AL_SAMPLE_16 );
	alSetChannels( config, 2 );
	alSetQueueSize( config, queueTarget * 2 );

	alPort = alOpenPort( "iortcw", "w", config );
	alFreeConfig( config );
	if( !alPort )
	{
		Com_Printf( "alOpenPort failed: %s\n", alGetErrorString( oserror() ) );
		return qfalse;
	}

	dma.speed = speed;
	Com_Printf( "Audio Library: %d Hz stereo, %d frames queued\n", speed, queueTarget );
	return qtrue;
}

static int Output_Filled( void )
{
	return alGetFilled( alPort );
}

static void Output_Write( const short *frames, int count )
{
	alWriteFrames( alPort, (void *)frames, count );
}

static void Output_Close( void )
{
	alClosePort( alPort );
	alPort = NULL;
}

#else

// Lets the rest of the native backend be built and tested on other systems.
// With IORTCW_SOUND_FILE set, this plays in real time to that file, with
// silence wherever a real device would have run out.

static FILE		*testFile;
static double	testStart;
static double	testWritten;

static qboolean Output_Open( int speed, int latency )
{
	const char *path = getenv( "IORTCW_SOUND_FILE" );

	if( !path || !( testFile = fopen( path, "wb" ) ) )
	{
		Com_Printf( "No sound output on this platform\n" );
		return qfalse;
	}

	dma.speed = speed;
	queueTarget = speed * latency / 1000;
	testStart = 0;
	testWritten = 0;
	return qtrue;
}

static int Output_Filled( void )
{
	static const short silence[2];
	double played;

	if( !testStart )
		return 0;

	played = ( Msec() - testStart ) * dma.speed / 1000;
	for( ; testWritten < played; testWritten++ )
		fwrite( silence, 4, 1, testFile );
	return (int)( testWritten - played );
}

static void Output_Write( const short *frames, int count )
{
	if( !testStart )
		testStart = Msec();
	fwrite( frames, 4, count, testFile );
	testWritten += count;
}

static void Output_Close( void )
{
	fclose( testFile );
	testFile = NULL;
}

#endif
