/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// tr_occlude.c -- leaves out what is hidden behind walls
//
// The map's visibility data only says what can be seen from anywhere in a whole
// area, so that a small room also gets everything around it drawn, and then
// covered up.  Here the walls in view are drawn first, into a small picture that
// only has depths.  A surface or model is left out if all of its rectangle on
// that picture, and a bit around it, is covered by something nearer.
//
// The picture is so coarse that it can miss a narrow gap.  So it's shifted a little
// each frame, and only what stays hidden for a few frames is left out.
//
// This is done by the main thread, which has time to spare while another
// processor is drawing.

#include "tr_local.h"

#ifdef USE_NATIVE_X11
#include <sys/time.h>

#define BORDER		2		// beyond the edges of the screen
#define WIDTH		( 160 + 2 * BORDER )
#define HEIGHT		( 120 + 2 * BORDER )
#define NEAREST		4.0f	// walls are cut off here
#define LEAST_AREA	40		// smaller ones hide too little to be worth it
#define PATIENCE	4		// frames that a surface has to be hidden before it's left out
#define TILE		4		// the picture's points are also looked at in squares of this size, which have to fit
#define TRIES		8		// after so many frames with next to nothing hidden,
#define REST		30		// do without for this many
#define MARGIN		8		// how far a model may reach out of its box

static float	depth[HEIGHT][WIDTH];	// 1 / distance along the view, 0 = nothing there
static float	farthest[HEIGHT / TILE][WIDTH / TILE];	// smallest in each square
static qboolean	ready;
static vec3_t	eye, forward, right, down;	// a point is at dot( right ) / dot( forward )
static float	rightScale, downScale;	// 1 / square of their lengths
static float	centerX, centerY;

// the smallest number of whole points that isn't less than x, for x > 0
#define ROUND_UP( x )	( 1024 - (int)( 1024 - ( x ) ) )

typedef struct {
	float		x0, x1, y0, y1;		// around a surface on the picture
	float		nearest;			// 1 / distance
	qboolean	cut;				// some of it is too near or behind the eye
} area_t;

static area_t	areas[MAX_DRAWSURFS];

static int		statFrames, statSurfs, statHiddenSurfs, statModels, statHiddenModels;
static double	statMsec;

static double R_Msec( void ) {
	struct timeval tv;

	gettimeofday( &tv, NULL );
	return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0;
}

/*
================
R_IsWall

Whether nothing can be seen through a surface
================
*/
static qboolean R_IsWall( const shader_t *shader ) {
	const shaderStage_t *stage;

	if ( shader->remappedShader ) {
		shader = shader->remappedShader;
	}
	stage = shader->stages[0];
	return shader->sort == SS_OPAQUE && !shader->isSky && !shader->numDeforms && !shader->polygonOffset &&
		shader->cullType != CT_BACK_SIDED && stage && stage->active &&
		!( stage->stateBits & ( GLS_ATEST_BITS | GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS |
			GLS_POLYMODE_LINE | GLS_DEPTHTEST_DISABLE ) ) && ( stage->stateBits & GLS_DEPTHMASK_TRUE );
}

/*
================
R_DrawOutline

Draws a shape without dents from the points around it.  Then each row has one edge
that goes down and one that goes up.  The depth comes from the plane:
1 / distance = a * x + b * y + c
================
*/
static void R_DrawOutline( const float (*points)[3], int num, float a, float b, float c ) {
	static float	sides[2][HEIGHT];
	int				i, x, y, last, y0 = HEIGHT, y1 = 0;

	for ( i = 0 ; i < num ; i++ ) {
		const float	*p = points[i], *q = points[i + 1 < num ? i + 1 : 0];
		float		*side = sides[0], at, step;

		if ( p[1] > q[1] ) {
			const float *swap = p;

			p = q;
			q = swap;
			side = sides[1];
		}
		if ( q[1] <= 0.5f || p[1] > HEIGHT - 0.5f ) {
			continue;
		}
		y = p[1] <= 0.5f ? 0 : ROUND_UP( p[1] - 0.5f );
		last = q[1] >= HEIGHT ? HEIGHT : ROUND_UP( q[1] - 0.5f );
		if ( y >= last ) {
			continue;
		}
		y0 = MIN( y0, y );
		y1 = MAX( y1, last );
		step = ( q[0] - p[0] ) / ( q[1] - p[1] );
		at = p[0] + ( y + 0.5f - p[1] ) * step;
		for ( ; y < last ; y++, at += step ) {
			side[y] = at;
		}
	}

	c += a * 0.5f + b * 0.5f;
	for ( y = y0 ; y < y1 ; y++ ) {
		float	left = MIN( sides[0][y], sides[1][y] ), end = MAX( sides[0][y], sides[1][y] );
		float	*row = depth[y], z;

		if ( end <= 0.5f || left > WIDTH - 0.5f ) {
			continue;
		}
		x = left <= 0.5f ? 0 : ROUND_UP( left - 0.5f );
		last = end >= WIDTH ? WIDTH : ROUND_UP( end - 0.5f );
		z = b * y + c;
		for ( ; x < last ; x++ ) {
			float	here = z + a * x;

			row[x] = here > row[x] ? here : row[x];
		}
	}
}

/*
================
R_CutOff

Cuts off what is too near or behind the eye.  Points in front of that are on the
picture already.
================
*/
static int R_CutOff( const float **in, int num, float (*out)[3] ) {
	int		k, left = 0;

	for ( k = 0 ; k < num ; k++ ) {
		const float	*p = in[k], *q = in[k + 1 < num ? k + 1 : 0];
		qboolean	pIn = p[2] >= NEAREST, qIn = q[2] >= NEAREST;

		if ( pIn ) {
			VectorCopy( p, out[left] );
			left++;
		}
		if ( pIn != qIn ) {
			float	px = pIn ? ( p[0] - centerX ) * p[2] : p[0], py = pIn ? ( p[1] - centerY ) * p[2] : p[1];
			float	qx = qIn ? ( q[0] - centerX ) * q[2] : q[0], qy = qIn ? ( q[1] - centerY ) * q[2] : q[1];
			float	f = ( NEAREST - p[2] ) / ( q[2] - p[2] );

			out[left][0] = centerX + ( px + f * ( qx - px ) ) / NEAREST;
			out[left][1] = centerY + ( py + f * ( qy - py ) ) / NEAREST;
			out[left][2] = NEAREST;
			left++;
		}
	}
	return left;
}

/*
================
R_FindArea

The rectangle around some points on the picture.  Those too near or behind the eye
are left as they are, and make the area cut.
================
*/
static void R_FindArea( const float *xyz, int stride, int num, float (*points)[3], area_t *area ) {
	float	x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, nearest = 0;
	int		i;

	area->cut = qfalse;
	for ( i = 0 ; i < num ; i++, xyz += stride ) {
		vec3_t	v;
		float	w, px, py;

		VectorSubtract( xyz, eye, v );
		w = DotProduct( v, forward );
		px = DotProduct( v, right );
		py = DotProduct( v, down );
		points[i][2] = w;
		if ( w < NEAREST ) {
			points[i][0] = px;
			points[i][1] = py;
			area->cut = qtrue;
			continue;
		}
		w = 1 / w;
		points[i][0] = px = centerX + px * w;
		points[i][1] = py = centerY + py * w;
		nearest = MAX( nearest, w );
		x0 = MIN( x0, px );
		x1 = MAX( x1, px );
		y0 = MIN( y0, py );
		y1 = MAX( y1, py );
	}
	area->x0 = x0;
	area->x1 = x1;
	area->y0 = y0;
	area->y1 = y1;
	area->nearest = nearest;
}

/*
================
R_DrawWall
================
*/
static void R_DrawWall( const srfSurfaceFace_t *face, float (*points)[3], const area_t *area, qboolean twoSided ) {
	const int	*indexes = (const int *)( (const byte *)face + face->ofsIndices );
	float		dist, a, b, c, out[MAX_FACE_POINTS * 2][3];
	const float	*in[MAX_FACE_POINTS];
	int			i, k, num;

	if ( !area->cut ) {
		float	x0 = MAX( area->x0, 0 ), x1 = MIN( area->x1, WIDTH );
		float	y0 = MAX( area->y0, 0 ), y1 = MIN( area->y1, HEIGHT );

		if ( x1 <= x0 || y1 <= y0 || ( x1 - x0 ) * ( y1 - y0 ) < LEAST_AREA ) {
			return;
		}
	}
	// the eye has to be in front
	dist = face->plane.dist - DotProduct( face->plane.normal, eye );
	if ( twoSided ? fabs( dist ) < 0.5f : dist > -0.5f ) {
		return;
	}

	dist = 1 / dist;
	a = DotProduct( face->plane.normal, right ) * dist * rightScale;
	b = DotProduct( face->plane.normal, down ) * dist * downScale;
	c = DotProduct( face->plane.normal, forward ) * dist - a * centerX - b * centerY;
	// as far as the farthest corner of each point of the picture
	c -= ( fabs( a ) + fabs( b ) ) * 0.5f;

	if ( face->outline ) {
		if ( !area->cut ) {
			R_DrawOutline( (const float (*)[3])points, face->numPoints, a, b, c );
			return;
		}
		for ( i = 0 ; i < face->numPoints ; i++ ) {
			in[i] = points[i];
		}
		num = R_CutOff( in, face->numPoints, out );
		if ( num >= 3 ) {
			R_DrawOutline( (const float (*)[3])out, num, a, b, c );
		}
		return;
	}

	for ( i = 0 ; i + 2 < face->numIndices ; i += 3 ) {
		for ( k = 0 ; k < 3 ; k++ ) {
			in[k] = points[indexes[i + k]];
		}
		num = R_CutOff( in, 3, out );
		if ( num >= 3 ) {
			R_DrawOutline( (const float (*)[3])out, num, a, b, c );
		}
	}
}

/*
================
R_AreaHidden

Whether everything in this rectangle is covered
================
*/
static qboolean R_AreaHidden( const area_t *area ) {
	float	nearest = area->nearest * 1.002f;
	int		x, y, left, end, top, bottom, tileX, tileY;

	if ( area->cut ) {
		return qfalse;
	}
	if ( area->x1 < 0 || area->x0 > WIDTH || area->y1 < 0 || area->y0 > HEIGHT ) {
		return qfalse;		// OpenGL will see to it
	}
	left = MAX( 0, (int)MAX( area->x0, 0 ) - 1 );
	top = MAX( 0, (int)MAX( area->y0, 0 ) - 1 );
	end = MIN( WIDTH - 1, (int)MIN( area->x1, WIDTH ) + 1 );
	bottom = MIN( HEIGHT - 1, (int)MIN( area->y1, HEIGHT ) + 1 );

	for ( tileY = top / TILE ; tileY <= bottom / TILE ; tileY++ ) {
		for ( tileX = left / TILE ; tileX <= end / TILE ; tileX++ ) {
			int lastX, lastY;

			if ( farthest[tileY][tileX] > nearest ) {
				continue;
			}
			// the uncovered point may be outside of the rectangle
			lastX = MIN( end, tileX * TILE + TILE - 1 );
			lastY = MIN( bottom, tileY * TILE + TILE - 1 );
			for ( y = MAX( top, tileY * TILE ) ; y <= lastY ; y++ ) {
				for ( x = MAX( left, tileX * TILE ) ; x <= lastX ; x++ ) {
					if ( depth[y][x] <= nearest ) {
						return qfalse;
					}
				}
			}
		}
	}
	return qtrue;
}

static void R_FindFarthest( void ) {
	int		x, y, i;

	for ( y = 0 ; y < HEIGHT / TILE ; y++ ) {
		float	*tiles = farthest[y];

		for ( x = 0 ; x < WIDTH / TILE ; x++ ) {
			tiles[x] = 1e9f;
		}
		for ( i = 0 ; i < TILE ; i++ ) {
			const float	*row = depth[y * TILE + i];

			for ( x = 0 ; x < WIDTH / TILE ; x++, row += TILE ) {
				float	one = MIN( row[0], row[1] ), two = MIN( row[2], row[3] );

				one = MIN( one, two );
				tiles[x] = MIN( tiles[x], one );
			}
		}
	}
}

static void R_FindBoxArea( vec3_t bounds[2], const orientationr_t *or, float margin, area_t *area ) {
	vec3_t	corners[8], points[8];
	int		i, k;

	for ( i = 0 ; i < 8 ; i++ ) {
		vec3_t	v;

		for ( k = 0 ; k < 3 ; k++ ) {
			v[k] = ( ( i >> k ) & 1 ) ? bounds[1][k] + margin : bounds[0][k] - margin;
		}
		if ( or ) {
			VectorCopy( or->origin, corners[i] );
			for ( k = 0 ; k < 3 ; k++ ) {
				VectorMA( corners[i], v[k], or->axis[k], corners[i] );
			}
		} else {
			VectorCopy( v, corners[i] );
		}
	}
	R_FindArea( corners[0], 3, 8, points, area );
}

/*
================
R_IsOutline

Whether the points of a wall go around it in order, without any dents, and the
triangles fill all of that.  Called when loading a level.
================
*/
qboolean R_IsOutline( const srfSurfaceFace_t *face ) {
	const float	(*points)[VERTEXSIZE] = (const float (*)[VERTEXSIZE])face->points[0];
	const int	*indexes = (const int *)( (const byte *)face + face->ofsIndices );
	float		all = 0, filled = 0, size;
	vec3_t		a, b, cross;
	int			i, num = face->numPoints;

	for ( i = 1 ; i + 1 < num ; i++ ) {
		VectorSubtract( points[i], points[0], a );
		VectorSubtract( points[i + 1], points[0], b );
		CrossProduct( a, b, cross );
		all += DotProduct( cross, face->plane.normal );
	}
	if ( fabs( all ) < 1 ) {
		return qfalse;
	}
	for ( i = 0 ; i < num ; i++ ) {
		const float	*p = points[i], *q = points[( i + 1 ) % num], *r = points[( i + 2 ) % num];
		float		longest;

		// each corner has to turn the same way, seen from its neighbours and from the first point
		VectorSubtract( q, p, a );
		VectorSubtract( r, q, b );
		CrossProduct( a, b, cross );
		size = DotProduct( cross, face->plane.normal );
		longest = MAX( DotProduct( a, a ), DotProduct( b, b ) );
		if ( ( all > 0 ? size : -size ) < -0.001f * longest ) {
			return qfalse;
		}
		VectorSubtract( p, points[0], a );
		VectorSubtract( q, points[0], b );
		CrossProduct( a, b, cross );
		size = DotProduct( cross, face->plane.normal );
		longest = MAX( DotProduct( a, a ), DotProduct( b, b ) );
		if ( ( all > 0 ? size : -size ) < -0.001f * longest ) {
			return qfalse;
		}
	}
	for ( i = 0 ; i + 2 < face->numIndices ; i += 3 ) {
		if ( (unsigned)indexes[i] >= num || (unsigned)indexes[i + 1] >= num || (unsigned)indexes[i + 2] >= num ) {
			return qfalse;
		}
		VectorSubtract( points[indexes[i + 1]], points[indexes[i]], a );
		VectorSubtract( points[indexes[i + 2]], points[indexes[i]], b );
		CrossProduct( a, b, cross );
		filled += DotProduct( cross, face->plane.normal );
	}
	return fabs( fabs( filled ) - fabs( all ) ) <= 0.001f * fabs( all );
}

/*
================
R_HideSurfaces

Takes what is hidden off the end of the list of surfaces, which has the world from
first on.
================
*/
void R_HideSurfaces( int first ) {
	static const float shift[4][2] = { { -0.375f, -0.125f }, { 0.125f, -0.375f }, { 0.375f, 0.125f }, { -0.125f, 0.375f } };
	static int	frame = PATIENCE, tries, rest;
	drawSurf_t	*list = tr.refdef.drawSurfs;
	int			i, num = tr.refdef.numDrawSurfs, left = first, numCovered = 0;
	float		scale;
	double		start;

	ready = qfalse;
	if ( !r_occlude->integer || tr.viewParms.isPortal || ( tr.refdef.rdflags & ( RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL ) ) ||
		num > MAX_DRAWSURFS || r_drawworld->integer != 1 || r_nocull->integer || r_showtris->integer ) {
		return;
	}
	if ( rest > 0 ) {
		if ( !--rest ) {
			frame++;		// so that everything counts as new
		}
		statFrames++;
		statSurfs += num - first;
		return;
	}
	start = R_Msec();

	VectorCopy( tr.viewParms.or.origin, eye );
	VectorCopy( tr.viewParms.or.axis[0], forward );
	frame++;
	centerX = WIDTH * 0.5f + shift[frame & 3][0];
	centerY = HEIGHT * 0.5f + shift[frame & 3][1];
	scale = -( WIDTH * 0.5f - BORDER ) / tan( tr.viewParms.fovX * M_PI / 360 );
	VectorScale( tr.viewParms.or.axis[1], scale, right );
	scale = -( HEIGHT * 0.5f - BORDER ) / tan( tr.viewParms.fovY * M_PI / 360 );
	VectorScale( tr.viewParms.or.axis[2], scale, down );
	rightScale = 1 / DotProduct( right, right );
	downScale = 1 / DotProduct( down, down );
	Com_Memset( depth, 0, sizeof( depth ) );

	for ( i = first ; i < num ; i++ ) {
		area_t	*area = &areas[i];

		switch ( *list[i].surface ) {
		case SF_FACE: {
			const srfSurfaceFace_t	*face = (const srfSurfaceFace_t *)list[i].surface;
			const shader_t			*shader;
			float					points[MAX_FACE_POINTS][3];

			R_FindArea( face->points[0], VERTEXSIZE, face->numPoints, points, area );
			// what was hidden just now is behind something that hides as much
			if ( face->lastListed == frame - 1 && (unsigned)( frame - face->lastShown ) > PATIENCE ) {
				break;
			}
			shader = tr.sortedShaders[( list[i].sort >> QSORT_SHADERNUM_SHIFT ) & ( MAX_SHADERS - 1 )];
			if ( R_IsWall( shader ) ) {
				R_DrawWall( face, points, area, shader->cullType == CT_TWO_SIDED );
			}
			break;
		}
		case SF_GRID:
			R_FindBoxArea( ( (srfGridMesh_t *)list[i].surface )->meshBounds, NULL, 0, area );
			break;
		case SF_TRIANGLES:
			R_FindBoxArea( ( (srfTriangles_t *)list[i].surface )->bounds, NULL, 0, area );
			break;
		default:
			break;
		}
	}

	R_FindFarthest();

	for ( i = first ; i < num ; i++ ) {
		qboolean hidden = qfalse;
		int *lastShown = NULL, *lastListed = NULL;

		switch ( *list[i].surface ) {
		case SF_FACE:
			lastShown = &( (srfSurfaceFace_t *)list[i].surface )->lastShown;
			lastListed = &( (srfSurfaceFace_t *)list[i].surface )->lastListed;
			break;
		case SF_GRID:
			lastShown = &( (srfGridMesh_t *)list[i].surface )->lastShown;
			lastListed = &( (srfGridMesh_t *)list[i].surface )->lastListed;
			break;
		case SF_TRIANGLES:
			lastShown = &( (srfTriangles_t *)list[i].surface )->lastShown;
			lastListed = &( (srfTriangles_t *)list[i].surface )->lastListed;
			break;
		default:
			break;
		}
		if ( lastShown ) {
			hidden = R_AreaHidden( &areas[i] );
			numCovered += hidden;
			// one that has just come into view counts as shown until now
			if ( !hidden || *lastListed != frame - 1 ) {
				*lastShown = frame;
			}
			*lastListed = frame;
			if ( (unsigned)( frame - *lastShown ) < PATIENCE ) {
				hidden = qfalse;
			}
		}
		if ( !hidden ) {
			list[left++] = list[i];
		}
	}
	tr.refdef.numDrawSurfs = left;
	ready = qtrue;

	if ( numCovered * 20 >= num - first ) {
		tries = 0;
	} else if ( ++tries >= TRIES ) {
		tries = 0;
		rest = REST;
	}

	statFrames++;
	statSurfs += num - first;
	statHiddenSurfs += num - left;
	statMsec += R_Msec() - start;
}

/*
================
R_ModelHidden

For the current entity and model, after R_RotateForEntity
================
*/
qboolean R_ModelHidden( const trRefEntity_t *ent ) {
	const model_t	*model = tr.currentModel;
	const float		*box[2];
	vec3_t			bounds[2];
	area_t			area;
	int				frames[2], i, k;
	qboolean		hidden;

	if ( !ready || ( ent->e.renderfx & ( RF_FIRST_PERSON | RF_DEPTHHACK ) ) || ent->e.nonNormalizedAxes ) {
		return qfalse;
	}
	frames[0] = ent->e.frame;
	frames[1] = ent->e.oldframe;

	for ( i = 0 ; i < 2 ; i++ ) {
		switch ( model->type ) {
		case MOD_BRUSH:
			box[i] = model->bmodel->bounds[0];
			break;
		case MOD_MESH: {
			const md3Header_t *header = model->md3[0];

			if ( frames[i] < 0 || frames[i] >= header->numFrames ) {
				return qfalse;
			}
			box[i] = ( (const md3Frame_t *)( (const byte *)header + header->ofsFrames ) + frames[i] )->bounds[0];
			break;
		}
		case MOD_MDC: {
			const mdcHeader_t *header = model->mdc[0];

			if ( frames[i] < 0 || frames[i] >= header->numFrames ) {
				return qfalse;
			}
			box[i] = ( (const md3Frame_t *)( (const byte *)header + header->ofsFrames ) + frames[i] )->bounds[0];
			break;
		}
		case MOD_MDS: {
			const mdsHeader_t	*header = model->mds;
			int					size = (int)( sizeof( mdsFrame_t ) - sizeof( mdsBoneFrameCompressed_t ) +
				header->numBones * sizeof( mdsBoneFrameCompressed_t ) );

			if ( frames[i] < 0 || frames[i] >= header->numFrames ) {
				return qfalse;
			}
			box[i] = ( (const mdsFrame_t *)( (const byte *)header + header->ofsFrames + frames[i] * size ) )->bounds[0];
			break;
		}
		default:
			return qfalse;
		}
	}
	for ( k = 0 ; k < 3 ; k++ ) {
		bounds[0][k] = MIN( box[0][k], box[1][k] );
		bounds[1][k] = MAX( box[0][3 + k], box[1][3 + k] );
	}
	R_FindBoxArea( bounds, &tr.or, model->type == MOD_BRUSH ? 0 : MARGIN, &area );
	hidden = R_AreaHidden( &area );
	statModels++;
	statHiddenModels += hidden;
	return hidden;
}

/*
================
RB_ShowFrame

Shows the picture, and keeps track of how long that and each whole frame took
================
*/
static int		paceFrames, paceCounts[4];
static double	paceMsec, paceShowing, paceLast;

void RB_ShowFrame( void ) {
	double	before = R_Msec(), after, msec;

	GLimp_EndFrame();

	after = R_Msec();
	msec = after - paceLast;
	paceLast = after;
	if ( msec < 1000 && !( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) ) {
		paceFrames++;
		paceMsec += msec;
		paceShowing += after - before;
		paceCounts[msec < 20 ? 0 : msec < 36 ? 1 : msec < 53 ? 2 : 3]++;
	}
}

void R_ReportHidden( void ) {
	if ( paceFrames ) {
		float each = 100.0f / paceFrames;

		ri.Printf( PRINT_ALL, "Frames: %d, %.1f ms on average, %.1f of that showing them; under 20 ms %.0f%%, 36 ms %.0f%%, 53 ms %.0f%%, longer %.0f%%\n",
			paceFrames, paceMsec / paceFrames, paceShowing / paceFrames,
			paceCounts[0] * each, paceCounts[1] * each, paceCounts[2] * each, paceCounts[3] * each );
	}
	if ( paceFrames ) {
		ri.Printf( PRINT_ALL, "Preparing the lists to draw: %.1f ms a frame\n", (float)tr.frontEndTotal / paceFrames );
	}
	if ( tr.skiesSkipped ) {
		ri.Printf( PRINT_ALL, "Portal sky out of sight in %d frames\n", tr.skiesSkipped );
	}
	tr.skiesSkipped = 0;
	tr.frontEndTotal = 0;
	paceFrames = 0;
	paceMsec = paceShowing = 0;
	Com_Memset( paceCounts, 0, sizeof( paceCounts ) );

	if ( statFrames ) {
		ri.Printf( PRINT_ALL, "Hidden behind walls: %.0f of %.0f surfaces, %.1f of %.1f models, took %.2f ms a frame\n",
			(float)statHiddenSurfs / statFrames, (float)statSurfs / statFrames, (float)statHiddenModels / statFrames,
			(float)statModels / statFrames, statMsec / statFrames );
	}
	statFrames = statSurfs = statHiddenSurfs = statModels = statHiddenModels = 0;
	statMsec = 0;
	ready = qfalse;
}
#endif
