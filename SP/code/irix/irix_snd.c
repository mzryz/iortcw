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
// The mixer expects a ring buffer that hardware reads from.  Here the "DMA
// pointer" is the point up to which the ring has been handed to the Audio
// Library, whose queue is topped up once per frame.  That needs no callback
// thread, and running dry gives silence instead of a looping fragment.

#include <stdlib.h>

#include "../qcommon/q_shared.h"
#include "../client/snd_local.h"
#include "../client/client.h"

#ifdef __sgi

#include <dmedia/audio.h>

#define RING_FRAMES	16384	// must exceed s_mixahead at the highest rate

static ALport	alPort;
static int		ringPos;		// next frame of the ring to hand over
static int		queueTarget;	// frames to keep queued

/*
===============
SNDDMA_Init
===============
*/
qboolean SNDDMA_Init( void )
{
	cvar_t *s_alSpeed, *s_alLatency;
	ALconfig config;
	ALpv param;
	int speed, latency;

	if( alPort )
		return qtrue;

	s_alSpeed = Cvar_Get( "s_alSpeed", "22050", CVAR_ARCHIVE | CVAR_LATCH );
	s_alLatency = Cvar_Get( "s_alLatency", "80", CVAR_ARCHIVE | CVAR_LATCH );

	speed = Com_Clamp( 8000, 48000, s_alSpeed->integer );
	// Must stay well below s_mixahead (200ms), as that's all that gets mixed
	latency = Com_Clamp( 20, 150, s_alLatency->integer );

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

	dma.channels = 2;
	dma.samplebits = 16;
	dma.isfloat = qfalse;
	dma.speed = speed;
	dma.fullsamples = RING_FRAMES;
	dma.samples = RING_FRAMES * dma.channels;
	dma.submission_chunk = 1;
	dma.buffer = calloc( dma.samples, sizeof( short ) );
	if( !dma.buffer )
	{
		alClosePort( alPort );
		alPort = NULL;
		return qfalse;
	}

	ringPos = 0;

	Com_Printf( "Audio Library: %d Hz stereo, %d frames queued\n", speed, queueTarget );
	return qtrue;
}

/*
===============
SNDDMA_GetDMAPos
===============
*/
int SNDDMA_GetDMAPos( void )
{
	int frames, fillable;

	if( !alPort )
		return 0;

	frames = queueTarget - alGetFilled( alPort );
	fillable = alGetFillable( alPort );
	if( frames > fillable )
		frames = fillable;		// alWriteFrames would block

	while( frames > 0 )
	{
		int count = RING_FRAMES - ringPos;

		if( count > frames )
			count = frames;

		alWriteFrames( alPort, (short *)dma.buffer + ringPos * dma.channels, count );
		ringPos = ( ringPos + count ) % RING_FRAMES;
		frames -= count;
	}

	return ringPos * dma.channels;
}

/*
===============
SNDDMA_MaxAhead

SNDDMA_GetDMAPos never takes more than this from the ring at once
===============
*/
int SNDDMA_MaxAhead( void )
{
	return queueTarget + 64;
}

/*
===============
SNDDMA_Shutdown
===============
*/
void SNDDMA_Shutdown( void )
{
	if( !alPort )
		return;

	alClosePort( alPort );
	alPort = NULL;
	free( dma.buffer );
	dma.buffer = NULL;
}

#else

// Lets the rest of the native backend be built and tested on other systems.
// With IORTCW_SOUND_FILE set, this acts as a device that takes the same amount of
// sound each frame, and writes what it would have played to that file.

#define TEST_FRAMES		512
#define TEST_RING		16384

static FILE *testFile;

qboolean SNDDMA_Init( void )
{
	const char *path = getenv( "IORTCW_SOUND_FILE" );

	if( !path || !( testFile = fopen( path, "wb" ) ) )
	{
		Com_Printf( "No sound output on this platform\n" );
		return qfalse;
	}

	dma.channels = 2;
	dma.samplebits = 16;
	dma.isfloat = qfalse;
	dma.speed = 22050;
	dma.fullsamples = TEST_RING;
	dma.samples = TEST_RING * 2;
	dma.submission_chunk = 1;
	dma.buffer = calloc( dma.samples, sizeof( short ) );
	return dma.buffer != NULL;
}

int SNDDMA_GetDMAPos( void )
{
	static int position;

	if( !testFile )
		return 0;

	fwrite( (short *)dma.buffer + position * 2, 4, TEST_FRAMES, testFile );
	position = ( position + TEST_FRAMES ) % TEST_RING;
	return position * 2;
}

int SNDDMA_MaxAhead( void )
{
	return testFile ? 1764 + 64 : 0;
}

void SNDDMA_Shutdown( void )
{
	if( testFile )
	{
		fclose( testFile );
		testFile = NULL;
		free( dma.buffer );
		dma.buffer = NULL;
	}
}

#endif

void SNDDMA_BeginPainting( void )
{
}

void SNDDMA_Submit( void )
{
}
