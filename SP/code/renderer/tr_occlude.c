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
#define TILE		4		// the picture's points are also looked at in squares of this size
#define TRIES		8		// after so many frames with next to nothing hidden,
#define REST		30		// do without for this many
#define MARGIN		8		// how far a model may reach out of its box

static float	depth[HEIGHT][WIDTH];	// 1 / distance along the view, 0 = nothing there
static float	farthest[( HEIGHT + TILE - 1 ) / TILE][( WIDTH + TILE - 1 ) / TILE];	// smallest in each square
static qboolean	ready;
static vec3_t	eye, forward, right, down;	// a point is at dot( right ) / dot( forward )
static float	centerX, centerY;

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
R_DrawTriangle

The depth comes from the plane: 1 / distance = a * x + b * y + c
================
*/
static void R_DrawTriangle( const float *p0, const float *p1, const float *p2, float a, float b, float c ) {
	const float	*top = p0, *mid = p1, *bottom = p2, *swap;
	int			y, y0, y1;
	float		longStep, step;

	if ( mid[1] < top[1] ) { swap = top; top = mid; mid = swap; }
	if ( bottom[1] < top[1] ) { swap = top; top = bottom; bottom = swap; }
	if ( bottom[1] < mid[1] ) { swap = mid; mid = bottom; bottom = swap; }
	if ( bottom[1] <= 0 || top[1] >= HEIGHT || bottom[1] - top[1] < 1e-3f ) {
		return;
	}

	// a point of the picture belongs to the triangle if its middle does
	y0 = top[1] <= 0.5f ? 0 : (int)ceil( top[1] - 0.5f );
	y1 = bottom[1] >= HEIGHT ? HEIGHT - 1 : (int)ceil( bottom[1] - 0.5f ) - 1;
	longStep = ( bottom[0] - top[0] ) / ( bottom[1] - top[1] );
	for ( y = y0 ; y <= y1 ; y++ ) {
		float	py = y + 0.5f, left = top[0] + ( py - top[1] ) * longStep, end, z;
		float	*row = depth[y];
		int		x, x1;

		if ( py < mid[1] ) {
			step = ( mid[0] - top[0] ) / ( mid[1] - top[1] );
			end = top[0] + ( py - top[1] ) * step;
		} else {
			step = bottom[1] - mid[1];
			end = step > 1e-6f ? mid[0] + ( py - mid[1] ) * ( bottom[0] - mid[0] ) / step : mid[0];
		}
		if ( end < left ) {
			z = left;
			left = end;
			end = z;
		}
		if ( end <= 0 || left >= WIDTH ) {
			continue;
		}
		x = left <= 0.5f ? 0 : (int)ceil( left - 0.5f );
		x1 = end >= WIDTH ? WIDTH - 1 : (int)ceil( end - 0.5f ) - 1;
		z = a * ( x + 0.5f ) + b * py + c;
		for ( ; x <= x1 ; x++, z += a ) {
			if ( z > row[x] ) {
				row[x] = z;
			}
		}
	}
}

/*
================
R_DrawWall
================
*/
static void R_DrawWall( const srfSurfaceFace_t *face, qboolean twoSided ) {
	const int	*indexes = (const int *)( (const byte *)face + face->ofsIndices );
	float		dist = face->plane.dist - DotProduct( face->plane.normal, eye );
	float		a, b, c, points[MAX_FACE_POINTS * 2][3];
	float		x0 = WIDTH, x1 = 0, y0 = HEIGHT, y1 = 0;
	int			i, k;
	qboolean	cut = qfalse;

	// the eye has to be in front
	if ( twoSided ? fabs( dist ) < 0.5f : dist > -0.5f ) {
		return;
	}
	if ( face->numPoints > MAX_FACE_POINTS * 2 ) {
		return;
	}

	a = DotProduct( face->plane.normal, right ) / ( dist * DotProduct( right, right ) );
	b = DotProduct( face->plane.normal, down ) / ( dist * DotProduct( down, down ) );
	c = DotProduct( face->plane.normal, forward ) / dist - a * centerX - b * centerY;
	// as far as the farthest corner of each point of the picture
	c -= ( fabs( a ) + fabs( b ) ) * 0.5f;

	for ( i = 0 ; i < face->numPoints ; i++ ) {
		vec3_t	v;
		float	w;

		VectorSubtract( face->points[i], eye, v );
		w = DotProduct( v, forward );
		points[i][0] = DotProduct( v, right );
		points[i][1] = DotProduct( v, down );
		points[i][2] = w;
		if ( w < NEAREST ) {
			cut = qtrue;
			continue;
		}
		w = 1 / w;
		points[i][0] = centerX + points[i][0] * w;
		points[i][1] = centerY + points[i][1] * w;
		x0 = MIN( x0, points[i][0] );
		x1 = MAX( x1, points[i][0] );
		y0 = MIN( y0, points[i][1] );
		y1 = MAX( y1, points[i][1] );
	}
	if ( !cut ) {
		x0 = MAX( x0, 0 );
		y0 = MAX( y0, 0 );
		x1 = MIN( x1, WIDTH );
		y1 = MIN( y1, HEIGHT );
		if ( x1 <= x0 || y1 <= y0 || ( x1 - x0 ) * ( y1 - y0 ) < LEAST_AREA ) {
			return;
		}
	}

	for ( i = 0 ; i + 2 < face->numIndices ; i += 3 ) {
		const float	*in[3];
		float		out[4][2];
		int			num = 0;

		for ( k = 0 ; k < 3 ; k++ ) {
			in[k] = points[indexes[i + k]];
		}
		if ( !cut || ( in[0][2] >= NEAREST && in[1][2] >= NEAREST && in[2][2] >= NEAREST ) ) {
			R_DrawTriangle( in[0], in[1], in[2], a, b, c );
			continue;
		}
		// cut off what is too near or behind the eye.  Points in front of that are on
		// the picture already.
		for ( k = 0 ; k < 3 ; k++ ) {
			const float	*p = in[k], *q = in[( k + 1 ) % 3];
			qboolean	pIn = p[2] >= NEAREST, qIn = q[2] >= NEAREST;

			if ( pIn ) {
				out[num][0] = p[0];
				out[num][1] = p[1];
				num++;
			}
			if ( pIn != qIn ) {
				float	px = pIn ? ( p[0] - centerX ) * p[2] : p[0], py = pIn ? ( p[1] - centerY ) * p[2] : p[1];
				float	qx = qIn ? ( q[0] - centerX ) * q[2] : q[0], qy = qIn ? ( q[1] - centerY ) * q[2] : q[1];
				float	f = ( NEAREST - p[2] ) / ( q[2] - p[2] );

				out[num][0] = centerX + ( px + f * ( qx - px ) ) / NEAREST;
				out[num][1] = centerY + ( py + f * ( qy - py ) ) / NEAREST;
				num++;
			}
		}
		if ( num >= 3 ) {
			R_DrawTriangle( out[0], out[1], out[2], a, b, c );
		}
		if ( num == 4 ) {
			R_DrawTriangle( out[0], out[2], out[3], a, b, c );
		}
	}
}

/*
================
R_PointsHidden

Whether everything between these points is covered
================
*/
static qboolean R_PointsHidden( const float *xyz, int stride, int num ) {
	float	x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, nearest = 0;
	int		i, x, y, left, end, top, bottom, tileX, tileY;

	for ( i = 0 ; i < num ; i++, xyz += stride ) {
		vec3_t	v;
		float	w, px, py;

		VectorSubtract( xyz, eye, v );
		w = DotProduct( v, forward );
		if ( w < NEAREST ) {
			return qfalse;
		}
		w = 1 / w;
		px = centerX + DotProduct( v, right ) * w;
		py = centerY + DotProduct( v, down ) * w;
		nearest = MAX( nearest, w );
		x0 = MIN( x0, px );
		x1 = MAX( x1, px );
		y0 = MIN( y0, py );
		y1 = MAX( y1, py );
	}
	if ( x1 < 0 || x0 > WIDTH || y1 < 0 || y0 > HEIGHT ) {
		return qfalse;		// OpenGL will see to it
	}
	left = MAX( 0, (int)MAX( x0, 0 ) - 1 );
	top = MAX( 0, (int)MAX( y0, 0 ) - 1 );
	end = MIN( WIDTH - 1, (int)MIN( x1, WIDTH ) + 1 );
	bottom = MIN( HEIGHT - 1, (int)MIN( y1, HEIGHT ) + 1 );

	nearest *= 1.002f;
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
	int		x, y, tileX;

	for ( y = 0 ; y < HEIGHT ; y++ ) {
		const float	*row = depth[y];
		float		*tiles = farthest[y / TILE];

		for ( x = tileX = 0 ; x < WIDTH ; x += TILE, tileX++ ) {
			float	least = ( y % TILE ) ? tiles[tileX] : 1e9f;
			int		i, last = MIN( x + TILE, WIDTH );

			for ( i = x ; i < last ; i++ ) {
				if ( row[i] < least ) {
					least = row[i];
				}
			}
			tiles[tileX] = least;
		}
	}
}

static qboolean R_BoxHidden( vec3_t bounds[2], const orientationr_t *or, float margin ) {
	vec3_t	corners[8];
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
	return R_PointsHidden( corners[0], 3, 8 );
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
	Com_Memset( depth, 0, sizeof( depth ) );

	for ( i = first ; i < num ; i++ ) {
		if ( *list[i].surface == SF_FACE ) {
			const shader_t *shader = tr.sortedShaders[( list[i].sort >> QSORT_SHADERNUM_SHIFT ) & ( MAX_SHADERS - 1 )];

			const srfSurfaceFace_t *face = (const srfSurfaceFace_t *)list[i].surface;

			// what was hidden just now is behind something that hides as much
			if ( face->lastListed == frame - 1 && (unsigned)( frame - face->lastShown ) > PATIENCE ) {
				continue;
			}
			if ( R_IsWall( shader ) ) {
				R_DrawWall( (const srfSurfaceFace_t *)list[i].surface, shader->cullType == CT_TWO_SIDED );
			}
		}
	}

	R_FindFarthest();

	for ( i = first ; i < num ; i++ ) {
		qboolean hidden = qfalse;
		int *lastShown = NULL, *lastListed = NULL;

		switch ( *list[i].surface ) {
		case SF_FACE: {
			const srfSurfaceFace_t *face = (const srfSurfaceFace_t *)list[i].surface;

			lastShown = &( (srfSurfaceFace_t *)list[i].surface )->lastShown;
			lastListed = &( (srfSurfaceFace_t *)list[i].surface )->lastListed;
			hidden = R_PointsHidden( face->points[0], VERTEXSIZE, face->numPoints );
			break;
		}
		case SF_GRID:
			lastShown = &( (srfGridMesh_t *)list[i].surface )->lastShown;
			lastListed = &( (srfGridMesh_t *)list[i].surface )->lastListed;
			hidden = R_BoxHidden( ( (srfGridMesh_t *)list[i].surface )->meshBounds, NULL, 0 );
			break;
		case SF_TRIANGLES:
			lastShown = &( (srfTriangles_t *)list[i].surface )->lastShown;
			lastListed = &( (srfTriangles_t *)list[i].surface )->lastListed;
			hidden = R_BoxHidden( ( (srfTriangles_t *)list[i].surface )->bounds, NULL, 0 );
			break;
		default:
			break;
		}
		if ( lastShown ) {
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
	hidden = R_BoxHidden( bounds, &tr.or, model->type == MOD_BRUSH ? 0 : MARGIN );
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
