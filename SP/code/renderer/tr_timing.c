/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// tr_timing.c -- where the time for drawing goes
//
// Only with r_timeParts, which ./bench parts uses:
//	1	the time that this processor takes, including waiting until the graphics card
//		accepts more
//	2	also waits for the card to finish each time that something else is drawn, so
//		that its work counts for what caused it.  Slower altogether.
//
// Everything here runs on the thread that draws.

#include "tr_local.h"

#ifdef USE_NATIVE_X11
#include <sys/time.h>

int		rb_timing, rb_glowsTested;

static const char	*thingNames[THING_COUNT] = { "Starting a frame", "Starting a view", "Walls", "Curves", "Meshes", "Doors", "Models",
	"Characters", "Gun", "Effects", "Sky", "Lamp glows", "Display", "Showing it", "The rest" };
static const char	*workNames[WORK_COUNT] = { "collecting", "colours etc.", "sending", "waiting" };

static double		msec[THING_COUNT][WORK_COUNT];
static int			batches[THING_COUNT], corners[THING_COUNT], strips[THING_COUNT];
static int			frames, stamps;
static timing_t		thing;
static work_t		work;
static double		last;

static double RB_Now( void ) {
	struct timeval tv;

	gettimeofday( &tv, NULL );
	return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0;
}

static void RB_Stamp( void ) {
	double	now = RB_Now();

	msec[thing][work] += now - last;
	last = now;
	stamps++;
}

void RB_TimingStart( void ) {
	rb_timing = r_timeParts->integer;
	thing = THING_REST;
	work = WORK_COLLECT;
	if ( rb_timing ) {
		last = RB_Now();
	}
}

void RB_TimingEnd( void ) {
	if ( rb_timing ) {
		RB_TimeThing( THING_REST );
		RB_Stamp();
	}
	rb_timing = 0;
}

void RB_TimeThing( timing_t what ) {
	if ( what == thing ) {
		return;
	}
	RB_Stamp();
	if ( rb_timing > 1 ) {
		work = WORK_WAIT;
		qglFinish();
		RB_Stamp();
	}
	thing = what;
	work = WORK_COLLECT;
	if ( what == THING_SHOW ) {
		frames++;
	}
}

void RB_TimeWork( work_t what ) {
	if ( what != work ) {
		RB_Stamp();
		work = what;
	}
}

// what the next batch of surfaces belongs to
void RB_TimeSurface( const surfaceType_t *surface, const shader_t *shader ) {
	timing_t	what;

	if ( ( backEnd.refdef.rdflags & RDF_SKYBOXPORTAL ) || shader->isSky ) {
		what = THING_SKY;
	} else if ( backEnd.currentEntity->e.renderfx & RF_FIRST_PERSON ) {
		what = THING_GUN;
	} else {
		switch ( *surface ) {
		case SF_FACE:
		case SF_GRID:
		case SF_TRIANGLES:
			what = backEnd.currentEntity != &tr.worldEntity ? THING_DOORS :
				*surface == SF_FACE ? THING_WALLS : *surface == SF_GRID ? THING_CURVES : THING_MESHES;
			break;
		case SF_MD3:
		case SF_MDC:
			what = THING_MODELS;
			break;
		case SF_MDS:
			what = THING_CHARACTERS;
			break;
		default:
			what = THING_EFFECTS;
			break;
		}
	}
	RB_TimeThing( what );
}

void RB_CountBatch( void ) {
	batches[thing]++;
}

void RB_CountCorners( int numCorners, int numStrips ) {
	corners[thing] += numCorners;
	strips[thing] += numStrips;
}

// called when nothing is being drawn
void R_ReportTiming( void ) {
	int		i, k;
	double	start, each;

	// not for a few loading screens
	if ( frames >= 100 ) {
		start = RB_Now();
		for ( i = 0 ; i < 1000 ; i++ ) {
			RB_Now();
		}
		each = ( RB_Now() - start ) / 1000;

		ri.Printf( PRINT_ALL, "Drawing, part by part, ms a frame over %d frames. The clock itself takes %.2f of it\n",
			frames, each * stamps / frames );
		ri.Printf( PRINT_ALL, "%-16s %7s", "", "all" );
		for ( k = 0 ; k < WORK_COUNT ; k++ ) {
			ri.Printf( PRINT_ALL, " %12s", workNames[k] );
		}
		ri.Printf( PRINT_ALL, " %8s %8s %8s\n", "batches", "strips", "corners" );
		for ( i = 0 ; i <= THING_COUNT ; i++ ) {
			double	sums[WORK_COUNT], all = 0;
			int		t, numBatches = 0, numStrips = 0, numCorners = 0;

			Com_Memset( sums, 0, sizeof( sums ) );
			// the last line is for everything
			for ( t = i < THING_COUNT ? i : 0 ; t < THING_COUNT && ( t == i || i == THING_COUNT ) ; t++ ) {
				for ( k = 0 ; k < WORK_COUNT ; k++ ) {
					sums[k] += msec[t][k] / frames;
					all += msec[t][k] / frames;
				}
				numBatches += batches[t];
				numStrips += strips[t];
				numCorners += corners[t];
			}
			ri.Printf( PRINT_ALL, "%-16s %7.2f", i < THING_COUNT ? thingNames[i] : "Everything", all );
			for ( k = 0 ; k < WORK_COUNT ; k++ ) {
				ri.Printf( PRINT_ALL, " %12.2f", sums[k] );
			}
			ri.Printf( PRINT_ALL, " %8.1f %8.0f %8.0f\n", (float)numBatches / frames, (float)numStrips / frames,
				(float)numCorners / frames );
		}
		ri.Printf( PRINT_ALL, "Lamp glows looked at: %.2f a frame\n", (float)rb_glowsTested / frames );
	}
	Com_Memset( msec, 0, sizeof( msec ) );
	Com_Memset( batches, 0, sizeof( batches ) );
	Com_Memset( strips, 0, sizeof( strips ) );
	Com_Memset( corners, 0, sizeof( corners ) );
	frames = stamps = rb_glowsTested = 0;
}
#endif
