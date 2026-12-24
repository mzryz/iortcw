/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// tr_strips.c -- puts the triangles of a surface in the order that is quickest to draw
//
// Without compiled vertex arrays, R_DrawStripElements sends the triangles to
// OpenGL one corner at a time.  A triangle that carries on from the one before it
// needs a single corner instead of three, but the files hold the triangles in
// whatever order the tools left them, so most didn't.  This sorts them once, when
// they are loaded.  They stay the same triangles, facing the same way.

#include "tr_local.h"

typedef struct {
	const int	*indexes;		// three for each triangle
	const int	*firstCorner;	// for each vertex, where its corners start in corners[]
	const int	*corners;		// positions in indexes[], grouped by vertex
	int			*used;			// for each triangle: -1 = in a strip, else the last walk that passed it
	int			walk;
} stripper_t;

/*
================
FindEdge

Find a free triangle that goes from vertex a to vertex b.  Returns the position of
its third corner in indexes[], or -1.
================
*/
static int FindEdge( const stripper_t *s, int a, int b )
{
	int	i;

	for ( i = s->firstCorner[a]; i < s->firstCorner[a + 1]; i++ )
	{
		int	corner = s->corners[i];
		int	first = corner - corner % 3;
		int	state = s->used[first / 3];

		if ( state != -1 && state != s->walk && s->indexes[first + ( corner - first + 1 ) % 3] == b )
			return first + ( corner - first + 2 ) % 3;
	}

	return -1;
}

/*
================
WalkStrip

Follow a strip from a triangle, starting at one of its corners.  With out, the
triangles are also written there and taken.  Returns how many there are.
================
*/
static int WalkStrip( stripper_t *s, int triangle, int corner, int *out )
{
	const int	*first = s->indexes + triangle * 3;
	int			older = first[( corner + 1 ) % 3];
	int			newer = first[( corner + 2 ) % 3];
	int			count = 1;

	s->walk++;
	s->used[triangle] = out ? -1 : s->walk;

	if ( out )
	{
		*out++ = first[corner];
		*out++ = older;
		*out++ = newer;
	}

	for ( ;; )
	{
		// every other triangle of a strip is turned around
		int	a = ( count & 1 ) ? newer : older;
		int	b = ( count & 1 ) ? older : newer;
		int	third = FindEdge( s, a, b );

		if ( third < 0 )
			return count;

		s->used[third / 3] = out ? -1 : s->walk;

		if ( out )
		{
			*out++ = a;
			*out++ = b;
			*out++ = s->indexes[third];
		}

		older = newer;
		newer = s->indexes[third];
		count++;
	}
}

/*
================
CountCorners

How many corners R_DrawStripElements sends for these triangles
================
*/
static int CountCorners( const int *indexes, int numIndexes )
{
	qboolean	even = qfalse;
	int			i, count = 3;

	for ( i = 3; i < numIndexes; i += 3 )
	{
		const int	*t = indexes + i;

		if ( even ? ( t[1] == t[-1] && t[0] == t[-3] ) : ( t[0] == t[-1] && t[1] == t[-2] ) )
		{
			count++;
			even = !even;
		}
		else
		{
			count += 3;
			even = qfalse;
		}
	}

	return count;
}

/*
================
R_SortIntoStrips

Triangles that are blended with what is behind them have to keep their order, so
this isn't for those.
================
*/
void R_SortIntoStrips( int *indexes, int numIndexes, int numVerts )
{
	stripper_t	s;
	int			numTriangles = numIndexes / 3;
	int			*memory, *sorted, *firstCorner, *corners, *neighbours;
	int			i, j, wanted, numSorted;

	if ( !r_strips->integer || numTriangles < 2 || numVerts < 3 || numIndexes % 3 )
		return;

	for ( i = 0; i < numIndexes; i++ )
	{
		if ( indexes[i] < 0 || indexes[i] >= numVerts )
			return;
	}

	memory = ri.Hunk_AllocateTempMemory( ( numIndexes * 2 + numTriangles * 2 + numVerts + 2 ) * sizeof( int ) );
	sorted = memory;
	corners = sorted + numIndexes;
	s.used = corners + numIndexes;
	neighbours = s.used + numTriangles;
	firstCorner = neighbours + numTriangles;

	// group the corners by vertex
	Com_Memset( firstCorner, 0, ( numVerts + 2 ) * sizeof( int ) );
	for ( i = 0; i < numIndexes; i++ )
		firstCorner[indexes[i] + 2]++;
	for ( i = 2; i < numVerts + 2; i++ )
		firstCorner[i] += firstCorner[i - 1];
	for ( i = 0; i < numIndexes; i++ )
		corners[firstCorner[indexes[i] + 1]++] = i;

	s.indexes = indexes;
	s.firstCorner = firstCorner;
	s.corners = corners;
	s.walk = 0;
	Com_Memset( s.used, 0, numTriangles * sizeof( int ) );

	// start with the triangles at the edges, so that they aren't left over at the end
	s.walk = 1;
	for ( i = 0; i < numTriangles; i++ )
	{
		neighbours[i] = 0;
		for ( j = 0; j < 3; j++ )
		{
			if ( FindEdge( &s, indexes[i * 3 + ( j + 1 ) % 3], indexes[i * 3 + j] ) >= 0 )
				neighbours[i]++;
		}
	}

	numSorted = 0;
	for ( wanted = 0; wanted <= 3; wanted++ )
	{
		for ( i = 0; i < numTriangles; i++ )
		{
			int	best = 0, bestLength = 0;

			if ( neighbours[i] != wanted || s.used[i] == -1 )
				continue;

			for ( j = 0; j < 3; j++ )
			{
				int	length = WalkStrip( &s, i, j, NULL );

				if ( length > bestLength )
				{
					best = j;
					bestLength = length;
				}
			}

			numSorted += WalkStrip( &s, i, best, sorted + numSorted * 3 );
		}
	}

	if ( numSorted == numTriangles && CountCorners( sorted, numIndexes ) < CountCorners( indexes, numIndexes ) )
		Com_Memcpy( indexes, sorted, numIndexes * sizeof( int ) );

	ri.Hunk_FreeTempMemory( memory );
}
