/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// tr_bake.c -- multiplies the light into the walls' textures when a map loads
//
// Without multitexture, a wall is drawn twice: once with its lightmap, and once
// with its texture.  Here each wall gets its own area of a big texture (a page)
// that already has both, so that it only has to be drawn once.  That takes a lot
// of texture memory, so there's a limit.  Whatever doesn't fit, or does more
// than multiply one texture by its lightmap, is drawn as before.
//
// OpenGL swaps textures in and out if they don't all fit, which is far too slow to
// do each frame.  So a page has walls that are near each other, and a view only
// needs some of the pages.
//
// On V12 this gains little in this game: 7 to 8% indoors with r_bakeDetail 0.6, which
// looks soft, and nothing with 1.  There are more textures to switch between, and
// loading new pages takes up to 0.1 seconds.  So it's off unless asked for.
//
// Where the light is even, or nearly, the corners of the surface can have it instead.
//
// Areas are laid out like the lightmap, scaled up to the detail of the texture.
// Every point of a wall has a place of its own in the lightmap, which isn't true
// of its texture.

#include "tr_local.h"

#ifdef USE_NATIVE_X11
#include "../irix/worker.h"

#ifndef GL_UNSIGNED_SHORT_5_5_5_1
#define GL_UNSIGNED_SHORT_5_5_5_1	0x8034
#endif
#ifndef GL_RGB5_A1
#define GL_RGB5_A1					0x8057
#endif
#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL		0x813D
#endif
#ifndef GL_TEXTURE_RED_SIZE
#define GL_TEXTURE_RED_SIZE			0x805C
#endif

#define MAX_PAGE_SIZE	1024
#define MAX_PAGES		256
#define MAX_LEVEL		3
#define LEAST_CROWDED	0.75f		// of r_bakeDetail, if there are too many walls
#define LEAST_SQUEEZED	0.25f		// of the detail along a wall that is longer than a page
#define GUTTER			4		// copies of the edge around each area, for filtering
#define NEARBY			300		// how many areas to try for the gaps in a page
#define ALIGN			4
#define LUXELS			128		// size of a lightmap
#define MAX_LINE		2048	// size of a texture
#define EVEN			4		// how far off the light may be, of 255

// Three colours in one 64-bit number, 21 bits apart, so that one multiplication
// does all of them
typedef unsigned long long	rgb_t;

#define RGB_SHIFT		21
#define PACK_RGB( c )	( (rgb_t)(c)[0] << ( 2 * RGB_SHIFT ) | (rgb_t)(c)[1] << RGB_SHIFT | (rgb_t)(c)[2] )
#define EACH( x )		( (rgb_t)(x) << ( 2 * RGB_SHIFT ) | (rgb_t)(x) << RGB_SHIFT | (rgb_t)(x) )
// between two, with 8 more bits.  It's right even where b is less than a
#define BLEND( a, b, f )	( ( (a) << 8 ) + ( (b) - (a) ) * (rgb_t)(f) )
#define ROUND_RGB( x )	( ( ( (x) + EACH( 128 ) ) >> 8 ) & EACH( 255 ) )

typedef struct {
	const image_t	*image;
	int				width, height;
	byte			*data;
	rgb_t			*texels;	// the same, but only if they're needed
} source_t;

typedef struct {
	msurface_t	*surf;
	source_t	*base, *light;
	vec3_t		center;
	float		world;			// size in the world
	float		density;		// texels for each unit of that
	float		fine;			// the same for the texture itself
	float		detail;			// how much of that is kept, 1 = all
	vec3_t		bounds[2];
	float		wanted;			// more detail than this wouldn't show
	float		shown;			// how much of the screen it tends to take, summed over the map

	// texel = m * luxel + c, if that's true all over the surface
	qboolean	affine;
	qboolean	aligned;		// texels of the page and the texture coincide
	float		m[2][2], c[2];

	// place on the page = scale * luxel + offset
	float		fullScale[2];
	float		scale[2], offset[2];
	float		minLuxel[2], maxLuxel[2];

	int			width, height;	// including gutters
	int			page, x, y;
	byte		color[4];		// what to multiply it with when drawing
} area_t;

// what one processor needs to make a page
typedef struct {
	int				num, msec;
	byte			*pixels;		// 4 bytes each, with the smaller versions after it
	unsigned short	*packed;		// NULL for 32-bit textures
	int				*map, *empty;	// for bent textures
	byte			*filled;
} page_t;

// the parts of the different kinds of surfaces that matter here
typedef struct {
	int			numVerts, numIndexes;
	const float	*xyz, *st, *lm;
	byte		*color;
	int			stride;			// in floats
	const int	*indexes;
	int			gridWidth;		// of a grid, which has no indexes
} mesh_t;

static source_t		*sources;
static int			numSources, maxSources;
static int			skipped[2];
static int			pageSize;		// 512 or 1024
static float		leastDetail;
static image_t		*bakedImages[MAX_PAGES];
static int			numBaked;

static int			statFrames, statPages, statMost, statStart;

/*
================
RB_CountBakedPages

At the end of each frame, to find out how much of the memory a view needs
================
*/
void RB_CountBakedPages( void ) {
	int	i, latest = 0, used = 0;

	for ( i = 0 ; i < numBaked ; i++ ) {
		latest = MAX( latest, bakedImages[i]->frameUsed );
	}
	for ( i = 0 ; i < numBaked ; i++ ) {
		used += bakedImages[i]->frameUsed == latest;
	}
	// the end of loading a map draws every texture once
	if ( used < numBaked && latest > statStart ) {
		statFrames++;
		statPages += used;
		statMost = MAX( statMost, used );
	}
}

void R_ReportBakedPages( void ) {
	if ( statFrames ) {
		ri.Printf( PRINT_ALL, "Baked pages: %d, a frame used %.1f, at most %d\n", numBaked,
			(float)statPages / statFrames, statMost );
	}
	statFrames = statPages = statMost = numBaked = 0;
}

static void *R_BakeAlloc( size_t size ) {
	void *p = calloc( 1, size ? size : 1 );

	if ( !p ) {
		ri.Error( ERR_DROP, "R_BakeLight: out of memory" );
	}
	return p;
}

/*
================
R_GetSource

What was uploaded, after picmip and any colour changes
================
*/
static source_t *R_GetSource( const image_t *image ) {
	source_t	*source;
	int			i;

	for ( i = 0 ; i < numSources ; i++ ) {
		if ( sources[i].image == image ) {
			return &sources[i];
		}
	}
	if ( numSources == maxSources || image->uploadWidth > MAX_LINE || image->uploadHeight > MAX_LINE ) {
		return NULL;
	}
	source = &sources[numSources];
	source->image = image;
	source->width = image->uploadWidth;
	source->height = image->uploadHeight;
	source->data = R_BakeAlloc( source->width * source->height * 4 );
	numSources++;

	GL_Bind( (image_t *)image );
	glGetTexImage( GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, source->data );
	return source;
}

static void R_PackSource( source_t *source ) {
	int i, count = source->width * source->height;

	source->texels = R_BakeAlloc( count * sizeof( *source->texels ) );
	for ( i = 0 ; i < count ; i++ ) {
		source->texels[i] = PACK_RGB( source->data + i * 4 );
	}
}

/*
================
R_CanBake

Whether a shader only multiplies one texture by the lightmap
================
*/
static qboolean R_CanBake( const shader_t *shader, const image_t **base, const image_t **light ) {
	const shaderStage_t	*stage;
	int					i, blend;

	if ( shader->isSky || shader->defaultShader || shader->remappedShader || shader->numDeforms ||
		shader->polygonOffset || shader->sort != SS_OPAQUE || shader->numUnfoggedPasses != 2 ) {
		return qfalse;
	}
	*base = *light = NULL;
	for ( i = 0 ; i < 2 ; i++ ) {
		const textureBundle_t *bundle;

		stage = shader->stages[i];
		if ( shader->noFog && stage && stage->isFogged != shader->stages[0]->isFogged ) {
			return qfalse;
		}
		if ( !stage || !stage->active || stage->bundle[1].image[0] || stage->rgbGen != CGEN_IDENTITY ) {
			return qfalse;
		}
		blend = stage->stateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS );
		if ( stage->stateBits & ( GLS_ATEST_BITS | GLS_POLYMODE_LINE | GLS_DEPTHTEST_DISABLE ) ) {
			return qfalse;
		}
		if ( i == 0 && blend && blend != ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO ) ) {
			return qfalse;
		}
		if ( i == 1 && blend != ( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO ) &&
			blend != ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_SRC_COLOR ) ) {
			return qfalse;
		}

		bundle = &stage->bundle[0];
		if ( bundle->numImageAnimations > 1 || bundle->isVideoMap || bundle->numTexMods || !bundle->image[0] ) {
			return qfalse;
		}
		if ( bundle->isLightmap && bundle->tcGen == TCGEN_LIGHTMAP ) {
			*light = bundle->image[0];
		} else if ( !bundle->isLightmap && bundle->tcGen == TCGEN_TEXTURE &&
			!( bundle->image[0]->flags & IMGFLAG_CLAMPTOEDGE ) ) {
			*base = bundle->image[0];
		}
	}
	return *base && *light;
}

/*
================
R_GetMesh
================
*/
static qboolean R_GetMesh( const msurface_t *surf, mesh_t *mesh ) {
	Com_Memset( mesh, 0, sizeof( *mesh ) );

	switch ( *surf->data ) {
	case SF_FACE: {
		const srfSurfaceFace_t *face = (const srfSurfaceFace_t *)surf->data;

		mesh->numVerts = face->numPoints;
		mesh->numIndexes = face->numIndices;
		mesh->indexes = (const int *)( (const byte *)face + face->ofsIndices );
		mesh->xyz = face->points[0];
		mesh->st = face->points[0] + 3;
		mesh->lm = face->points[0] + 5;
		mesh->color = (byte *)( face->points[0] + 7 );
		mesh->stride = VERTEXSIZE;
		return qtrue;
	}
	case SF_GRID: {
		const srfGridMesh_t *grid = (const srfGridMesh_t *)surf->data;

		mesh->gridWidth = grid->width;
		mesh->numVerts = grid->width * grid->height;
		mesh->numIndexes = ( grid->width - 1 ) * ( grid->height - 1 ) * 6;
		mesh->xyz = grid->verts[0].xyz;
		mesh->st = grid->verts[0].st;
		mesh->lm = grid->verts[0].lightmap;
		mesh->color = (byte *)grid->verts[0].color;
		mesh->stride = sizeof( drawVert_t ) / sizeof( float );
		return qtrue;
	}
	default:
		return qfalse;
	}
}

static int R_MeshIndex( const mesh_t *mesh, int i ) {
	static const int	across[6] = { 0, 0, 1, 1, 0, 1 }, down[6] = { 0, 1, 0, 0, 1, 1 };
	int					quad, corner;

	if ( !mesh->gridWidth ) {
		return mesh->indexes[i];
	}
	quad = i / 6;
	corner = i % 6;
	return ( quad / ( mesh->gridWidth - 1 ) + down[corner] ) * mesh->gridWidth +
		quad % ( mesh->gridWidth - 1 ) + across[corner];
}

static void R_LightAt( const source_t *light, const float *lm, float *color ) {
	float	u = Com_Clamp( 0, LUXELS - 1, lm[0] * LUXELS - 0.5f ), v = Com_Clamp( 0, LUXELS - 1, lm[1] * LUXELS - 0.5f );
	int		x = (int)u, y = (int)v, right = x < LUXELS - 1 ? 4 : 0, down = y < LUXELS - 1 ? LUXELS * 4 : 0, k;
	const byte	*at = light->data + ( y * LUXELS + x ) * 4;

	u -= x;
	v -= y;
	for ( k = 0 ; k < 3 ; k++ ) {
		color[k] = ( at[k] * ( 1 - u ) + at[right + k] * u ) * ( 1 - v ) +
			( at[down + k] * ( 1 - u ) + at[down + right + k] * u ) * v;
	}
}

/*
================
R_IsEven

Whether the light on a surface is so even, or changes so steadily, that it can be
in the colours of its corners.  That takes no texture memory and loses no detail.
================
*/
static qboolean R_IsEven( const msurface_t *surf, const source_t *light ) {
	mesh_t	mesh;
	int		i, k, x, y;

	if ( !R_GetMesh( surf, &mesh ) || mesh.numVerts < 3 ) {
		return qfalse;
	}
	for ( i = 0 ; i + 2 < mesh.numIndexes ; i += 3 ) {
		float	p[3][2], c[3][3], d, x0 = LUXELS, x1 = 0, y0 = LUXELS, y1 = 0;

		for ( k = 0 ; k < 3 ; k++ ) {
			const float	*lm = mesh.lm + R_MeshIndex( &mesh, i + k ) * mesh.stride;

			R_LightAt( light, lm, c[k] );
			p[k][0] = lm[0] * LUXELS - 0.5f;
			p[k][1] = lm[1] * LUXELS - 0.5f;
			x0 = MIN( x0, p[k][0] );
			x1 = MAX( x1, p[k][0] );
			y0 = MIN( y0, p[k][1] );
			y1 = MAX( y1, p[k][1] );
		}
		d = ( p[1][0] - p[0][0] ) * ( p[2][1] - p[0][1] ) - ( p[2][0] - p[0][0] ) * ( p[1][1] - p[0][1] );
		if ( fabs( d ) < 1e-3f ) {
			// all on one line, so it has to be the same everywhere
			for ( k = 0 ; k < 9 ; k++ ) {
				if ( fabs( c[k / 3][k % 3] - c[0][k % 3] ) > EVEN ) {
					return qfalse;
				}
			}
			continue;
		}
		d = 1 / d;
		for ( k = 0 ; k < 3 ; k++ ) {
			c[1][k] -= c[0][k];
			c[2][k] -= c[0][k];
		}
		for ( y = MAX( 0, (int)y0 ) ; y <= y1 + 1 && y < LUXELS ; y++ ) {
			for ( x = MAX( 0, (int)x0 ) ; x <= x1 + 1 && x < LUXELS ; x++ ) {
				const byte	*at = light->data + ( y * LUXELS + x ) * 4;
				float		px = x - p[0][0], py = y - p[0][1];
				float		b1 = ( px * ( p[2][1] - p[0][1] ) - py * ( p[2][0] - p[0][0] ) ) * d;
				float		b2 = ( py * ( p[1][0] - p[0][0] ) - px * ( p[1][1] - p[0][1] ) ) * d;

				if ( b1 < -0.01f || b2 < -0.01f || b1 + b2 > 1.01f ) {
					continue;
				}
				for ( k = 0 ; k < 3 ; k++ ) {
					if ( fabs( c[0][k] + b1 * c[1][k] + b2 * c[2][k] - at[k] ) > EVEN ) {
						return qfalse;
					}
				}
			}
		}
	}
	return qtrue;
}

static void R_LightCorners( msurface_t *surf, const source_t *light, const image_t *base ) {
	mesh_t	mesh;
	int		i, k;

	R_GetMesh( surf, &mesh );
	for ( i = 0 ; i < mesh.numVerts ; i++ ) {
		byte	*out = mesh.color + i * mesh.stride * sizeof( float );
		float	color[3];

		R_LightAt( light, mesh.lm + i * mesh.stride, color );
		for ( k = 0 ; k < 3 ; k++ ) {
			out[k] = (byte)( color[k] + 0.5f );
		}
		out[3] = 255;
	}
	surf->shader = R_BakedShader( surf->shader, (image_t *)base, -(int)base->texnum );
}

/*
================
R_LayOutArea

qfalse if it's too big for a page
================
*/
static qboolean R_LayOutArea( area_t *area, float detail, qboolean squeeze ) {
	int		i, j;

	area->detail = detail;
	for ( j = 0 ; j < 2 ; j++ ) {
		area->scale[j] = MAX( 1, area->fullScale[j] * detail );		// the light needs 1
		if ( squeeze ) {
			// a long wall only loses detail along its length
			float	most = ( pageSize - 2 * GUTTER - ALIGN ) / MAX( 1, area->maxLuxel[j] - area->minLuxel[j] );

			if ( area->scale[j] > most ) {
				if ( most < 1 || most < area->fullScale[j] * LEAST_SQUEEZED ) {
					return qfalse;
				}
				area->scale[j] = most;
			}
		}
		area->offset[j] = GUTTER - floor( area->minLuxel[j] * area->scale[j] );
	}

	// If the texture isn't turned, use its own texels instead of blurring them
	area->aligned = qfalse;
	if ( area->affine && detail == 1 ) {
		int swap = fabs( area->m[0][1] ) > fabs( area->m[0][0] );

		if ( fabs( area->m[0][!swap] ) < 1e-3f && fabs( area->m[1][swap] ) < 1e-3f &&
			fabs( area->m[0][swap] ) >= 1 && fabs( area->m[1][!swap] ) >= 1 ) {
			area->aligned = qtrue;
			for ( i = 0 ; i < 2 ; i++ ) {
				int axis = i ^ swap;	// of the page

				area->offset[axis] += area->m[i][axis] > 0 ?
					area->c[i] - floor( area->c[i] ) : ceil( area->c[i] ) - area->c[i];
			}
		}
	}

	area->width = ceil( area->maxLuxel[0] * area->scale[0] + area->offset[0] ) + GUTTER;
	area->height = ceil( area->maxLuxel[1] * area->scale[1] + area->offset[1] ) + GUTTER;
	area->width = ( area->width + ALIGN - 1 ) & ~( ALIGN - 1 );
	area->height = ( area->height + ALIGN - 1 ) & ~( ALIGN - 1 );
	area->density = area->width * area->height / MAX( area->shown, 1e-9f );
	return area->width <= pageSize && area->height <= pageSize;
}

/*
================
R_SizeArea

Takes away detail from a texture that's finer than the limit, or too big for a page
================
*/
static qboolean R_SizeArea( area_t *area, float limit ) {
	float	detail = area->fine > limit ? sqrt( limit / area->fine ) : 1;
	float	least = MIN( leastDetail, area->wanted );

	detail = MIN( MAX( detail, least ), area->wanted );
	while ( !R_LayOutArea( area, detail, qfalse ) ) {
		if ( detail <= least ) {
			return R_LayOutArea( area, detail, qtrue );
		}
		detail = MAX( detail * 0.95f, least );
	}
	return qtrue;
}

static double R_SizeAreas( area_t *areas, int numAreas, float limit ) {
	double	total = 0;
	int		i;

	for ( i = 0 ; i < numAreas ; i++ ) {
		R_SizeArea( &areas[i], limit );
		total += areas[i].width * areas[i].height;
	}
	return total;
}

/*
================
R_FitArea

Decides how a surface is laid out, qfalse if it can't be
================
*/
static qboolean R_FitArea( area_t *area ) {
	mesh_t	mesh;
	float	size[2], mean[4], uu, uv, vv, us[2], vs[2], det, error, world, lit, used[2];
	int		i, j, k;

	if ( !R_GetMesh( area->surf, &mesh ) || mesh.numVerts < 3 ) {
		return qfalse;
	}
	size[0] = area->base->width;
	size[1] = area->base->height;

	// the best fit for texels as a function of luxels
	Com_Memset( mean, 0, sizeof( mean ) );
	for ( i = 0 ; i < mesh.numVerts ; i++ ) {
		const float *st = mesh.st + i * mesh.stride, *lm = mesh.lm + i * mesh.stride;

		for ( j = 0 ; j < 2 ; j++ ) {
			float luxel = lm[j] * LUXELS;

			mean[j] += luxel / mesh.numVerts;
			mean[2 + j] += st[j] * size[j] / mesh.numVerts;
			if ( !i || luxel < area->minLuxel[j] ) area->minLuxel[j] = luxel;
			if ( !i || luxel > area->maxLuxel[j] ) area->maxLuxel[j] = luxel;
		}
	}
	uu = uv = vv = us[0] = us[1] = vs[0] = vs[1] = 0;
	for ( i = 0 ; i < mesh.numVerts ; i++ ) {
		const float *st = mesh.st + i * mesh.stride, *lm = mesh.lm + i * mesh.stride;
		float		u = lm[0] * LUXELS - mean[0], v = lm[1] * LUXELS - mean[1];

		uu += u * u;
		uv += u * v;
		vv += v * v;
		for ( j = 0 ; j < 2 ; j++ ) {
			us[j] += u * ( st[j] * size[j] - mean[2 + j] );
			vs[j] += v * ( st[j] * size[j] - mean[2 + j] );
		}
	}
	det = uu * vv - uv * uv;
	if ( det <= 1e-4f * uu * vv || uu <= 0 || vv <= 0 ) {
		return qfalse;
	}
	for ( j = 0 ; j < 2 ; j++ ) {
		area->m[j][0] = ( us[j] * vv - vs[j] * uv ) / det;
		area->m[j][1] = ( vs[j] * uu - us[j] * uv ) / det;
		area->c[j] = mean[2 + j] - area->m[j][0] * mean[0] - area->m[j][1] * mean[1];
	}
	error = 0;
	for ( i = 0 ; i < mesh.numVerts ; i++ ) {
		const float *st = mesh.st + i * mesh.stride, *lm = mesh.lm + i * mesh.stride;

		for ( j = 0 ; j < 2 ; j++ ) {
			float off = fabs( area->m[j][0] * lm[0] * LUXELS + area->m[j][1] * lm[1] * LUXELS +
				area->c[j] - st[j] * size[j] );

			if ( off > error ) error = off;
		}
	}
	area->affine = error < 0.1f;

	// as many texels as the texture has
	world = lit = used[0] = used[1] = 0;
	VectorClear( area->center );
	ClearBounds( area->bounds[0], area->bounds[1] );
	for ( i = 0 ; i < mesh.numVerts ; i++ ) {
		AddPointToBounds( mesh.xyz + i * mesh.stride, area->bounds[0], area->bounds[1] );
		VectorMA( area->center, 1.0f / mesh.numVerts, mesh.xyz + i * mesh.stride, area->center );
	}
	for ( i = 0 ; i + 2 < mesh.numIndexes ; i += 3 ) {
		vec3_t		edge[2], cross;
		float		l[2][2], s[2][2], d, a;
		const float	*xyz[3], *st[3], *lm[3];

		for ( k = 0 ; k < 3 ; k++ ) {
			int v = R_MeshIndex( &mesh, i + k ) * mesh.stride;

			xyz[k] = mesh.xyz + v;
			st[k] = mesh.st + v;
			lm[k] = mesh.lm + v;
		}
		VectorSubtract( xyz[1], xyz[0], edge[0] );
		VectorSubtract( xyz[2], xyz[0], edge[1] );
		CrossProduct( edge[0], edge[1], cross );
		a = VectorLength( cross ) * 0.5f;
		world += a;
		for ( k = 0 ; k < 2 ; k++ ) {
			for ( j = 0 ; j < 2 ; j++ ) {
				l[k][j] = ( lm[k + 1][j] - lm[0][j] ) * LUXELS;
				s[k][j] = ( st[k + 1][j] - st[0][j] ) * size[j];
			}
		}
		d = l[0][0] * l[1][1] - l[0][1] * l[1][0];
		lit += fabs( d ) * 0.5f;
		if ( area->affine || fabs( d ) < 1e-3f ) {
			continue;
		}
		used[0] += a * sqrt( Square( ( s[0][0] * l[1][1] - s[1][0] * l[0][1] ) / d ) +
			Square( ( s[0][1] * l[1][1] - s[1][1] * l[0][1] ) / d ) );
		used[1] += a * sqrt( Square( ( s[1][0] * l[0][0] - s[0][0] * l[1][0] ) / d ) +
			Square( ( s[1][1] * l[0][0] - s[0][1] * l[1][0] ) / d ) );
	}
	if ( world <= 0 ) {
		return qfalse;
	}
	for ( j = 0 ; j < 2 ; j++ ) {
		area->fullScale[j] = area->affine ? sqrt( Square( area->m[0][j] ) + Square( area->m[1][j] ) ) : used[j] / world;
	}
	area->world = world;
	area->fine = area->fullScale[0] * area->fullScale[1] * lit / world;
	area->wanted = area->shown = 1;
	return R_SizeArea( area, 0 );
}

/*
================
R_ViewAreas

Finds out from the map's visibility data how near to each area one can get, and so
how much of its detail could ever be seen.  Many of the largest walls are only
there to be looked at from afar.  Returns the number of areas that can be seen.
================
*/
static int R_ViewAreas( const world_t *world, area_t *areas, int numAreas ) {
	int		bytes = world->clusterBytes, num = world->numClusters;
	int		*areaOf, i, j, k, left = 0;
	byte	*seenFrom;		// a bit for each cluster, for each area
	byte	*stands;		// whether there is a floor
	vec3_t	(*bounds)[2];
	float	pixels = MAX( glConfig.vidWidth, 640 ) * 0.5f;		// at a distance of 1, 90 degrees wide
	double	shownAll = 0, worldAll = 0;

	if ( !world->vis || num <= 0 ) {
		return numAreas;
	}
	areaOf = R_BakeAlloc( world->numsurfaces * sizeof( *areaOf ) );
	seenFrom = R_BakeAlloc( numAreas * bytes );
	stands = R_BakeAlloc( num );
	bounds = R_BakeAlloc( num * sizeof( *bounds ) );
	for ( i = 0 ; i < num ; i++ ) {
		ClearBounds( bounds[i][0], bounds[i][1] );
	}
	for ( i = 0 ; i < numAreas ; i++ ) {
		areaOf[areas[i].surf - world->surfaces] = i + 1;
	}

	for ( i = world->numDecisionNodes ; i < world->numnodes ; i++ ) {
		const mnode_t	*leaf = &world->nodes[i];
		const byte		*pvs;
		qboolean		floor = qfalse;

		if ( leaf->cluster < 0 || leaf->cluster >= num ) {
			continue;
		}
		pvs = world->vis + leaf->cluster * bytes;
		for ( j = 0 ; j < leaf->nummarksurfaces ; j++ ) {
			const msurface_t	*surf = leaf->firstmarksurface[j];
			int					at = areaOf[surf - world->surfaces] - 1;

			if ( *surf->data == SF_TRIANGLES || *surf->data == SF_GRID ||
				( *surf->data == SF_FACE && ( (const srfSurfaceFace_t *)surf->data )->plane.normal[2] > 0.7f ) ) {
				floor = qtrue;
			}
			if ( at >= 0 ) {
				byte *seen = seenFrom + at * bytes;

				for ( k = 0 ; k < bytes ; k++ ) {
					seen[k] |= pvs[k];
				}
			}
		}
		if ( floor ) {
			stands[leaf->cluster] = 1;
			AddPointToBounds( leaf->mins, bounds[leaf->cluster][0], bounds[leaf->cluster][1] );
			AddPointToBounds( leaf->maxs, bounds[leaf->cluster][0], bounds[leaf->cluster][1] );
		}
	}

	for ( i = 0 ; i < numAreas ; i++ ) {
		area_t		*area = &areas[i];
		const byte	*seen = seenFrom + i * bytes;
		float		nearest = 1e18f, shown = 0;
		qboolean	placed = qfalse;

		for ( j = 0 ; j < num ; j++ ) {
			float	dist = 0;

			if ( !( j & 7 ) && !seen[j >> 3] ) {
				j += 7;
				continue;
			}
			if ( !( seen[j >> 3] & ( 1 << ( j & 7 ) ) ) ) {
				continue;
			}
			placed = qtrue;
			if ( !stands[j] ) {
				continue;
			}
			for ( k = 0 ; k < 3 ; k++ ) {
				float	gap = MAX( bounds[j][0][k] - area->bounds[1][k], area->bounds[0][k] - bounds[j][1][k] );

				if ( gap > 0 ) {
					dist += gap * gap;
				}
			}
			nearest = MIN( nearest, dist );
			shown += MIN( 1, area->world / ( dist + 128 * 128 ) );
		}
		if ( !placed ) {
			area->shown = -1;		// part of a door or the like
			continue;
		}
		area->shown = shown;
		shownAll += shown;
		worldAll += area->world;
		if ( nearest > 0 && area->fine > 0 ) {
			// some to spare, for scopes and wider views
			area->wanted = Com_Clamp( 0.05f, 1, 1.5f * pixels / ( sqrt( nearest ) * sqrt( area->fine ) ) );
		}
	}

	for ( i = 0 ; i < numAreas ; i++ ) {
		if ( areas[i].shown < 0 ) {
			areas[i].shown = worldAll > 0 ? areas[i].world * shownAll / worldAll : 1;
		}
		if ( areas[i].shown > 0 ) {
			areas[left++] = areas[i];
		}
	}
	free( areaOf );
	free( seenFrom );
	free( stands );
	free( bounds );
	return left;
}

static int R_CompareDensity( const void *a, const void *b ) {
	const area_t	*x = a, *y = b;

	return x->density < y->density ? -1 : x->density > y->density;
}

static int R_CompareHeight( const void *a, const void *b ) {
	const area_t	*x = a, *y = b;

	return x->height != y->height ? y->height - x->height : y->width - x->width;
}

// How far down each column of the page that's being filled is taken
static int	columns[MAX_PAGE_SIZE / ALIGN];

static qboolean R_PackArea( area_t *area, int page ) {
	int		num = pageSize / ALIGN, w = area->width / ALIGN;
	int		x, i, best = -1, bestY = pageSize - area->height + 1;

	for ( x = 0 ; x + w <= num ; x++ ) {
		int y = 0;

		for ( i = x + w - 1 ; i >= x ; i-- ) {
			if ( columns[i] > y ) {
				y = columns[i];
				if ( y >= bestY ) {
					break;
				}
			}
		}
		if ( i >= x ) {
			x = i;		// nothing that covers this column will do
			continue;
		}
		bestY = y;
		best = x;
		if ( !y ) {
			break;
		}
	}
	if ( best < 0 ) {
		return qfalse;
	}
	for ( i = best ; i < best + w ; i++ ) {
		columns[i] = bestY + area->height;
	}
	area->page = page;
	area->x = best * ALIGN;
	area->y = bestY;
	return qtrue;
}

/*
================
R_PackPage

Starts a page with areas that are sorted by height.  qfalse if they don't all fit.
================
*/
static qboolean R_PackPage( area_t *areas, int numAreas, int page ) {
	int		i;

	Com_Memset( columns, 0, sizeof( columns ) );
	for ( i = 0 ; i < numAreas ; i++ ) {
		if ( !R_PackArea( &areas[i], page ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

static int	sortAxis;

static int R_CompareCenter( const void *a, const void *b ) {
	const area_t	*x = a, *y = b;

	return x->center[sortAxis] < y->center[sortAxis] ? -1 : x->center[sortAxis] > y->center[sortAxis];
}

/*
================
R_OrderAreas

Puts areas that are near each other in the world next to each other in the list
================
*/
static void R_OrderAreas( area_t *areas, int numAreas ) {
	vec3_t	bounds[2];
	int		i;

	while ( numAreas > 2 ) {
		ClearBounds( bounds[0], bounds[1] );
		for ( i = 0 ; i < numAreas ; i++ ) {
			AddPointToBounds( areas[i].center, bounds[0], bounds[1] );
		}
		sortAxis = 0;
		for ( i = 1 ; i < 3 ; i++ ) {
			if ( bounds[1][i] - bounds[0][i] > bounds[1][sortAxis] - bounds[0][sortAxis] ) {
				sortAxis = i;
			}
		}
		qsort( areas, numAreas, sizeof( *areas ), R_CompareCenter );
		R_OrderAreas( areas, numAreas / 2 );
		areas += numAreas / 2;
		numAreas -= numAreas / 2;
	}
}

/*
================
R_PackAreas

Fills one page after another with as much as fits.  Returns the number of areas
that found a place.
================
*/
static int R_PackAreas( area_t *areas, int numAreas, int maxPages, int *numPages ) {
	area_t	*trial = R_BakeAlloc( numAreas * sizeof( *trial ) );
	int		done = 0;

	R_OrderAreas( areas, numAreas );
	for ( *numPages = 0 ; done < numAreas && *numPages < maxPages ; ( *numPages )++ ) {
		int		fits = 0, fails, count;
		double	total = 0;

		for ( fails = 0 ; done + fails < numAreas && total <= pageSize * pageSize ; fails++ ) {
			total += areas[done + fails].width * areas[done + fails].height;
		}
		fails++;
		while ( fits + 1 < fails ) {
			count = ( fits + fails ) / 2;
			Com_Memcpy( trial, areas + done, count * sizeof( *trial ) );
			qsort( trial, count, sizeof( *trial ), R_CompareHeight );
			if ( R_PackPage( trial, count, *numPages ) ) {
				fits = count;
			} else {
				fails = count;
			}
		}
		qsort( areas + done, fits, sizeof( *areas ), R_CompareHeight );
		R_PackPage( areas + done, fits, *numPages );
		done += fits;

		// the next ones that are small enough go in the gaps
		for ( count = done ; count < numAreas && count < done + NEARBY ; count++ ) {
			area_t	area = areas[count];

			if ( R_PackArea( &area, *numPages ) ) {
				memmove( areas + done + 1, areas + done, ( count - done ) * sizeof( *areas ) );
				areas[done++] = area;
			}
		}
	}
	free( trial );
	return done;
}

static ID_INLINE int R_Floor( float f ) {
	int i = (int)f;

	return i - ( i > f );
}

/*
================
R_MapTexels

For surfaces whose texture is bent: finds the texel for each point of the area,
in 24.8 fixed point
================
*/
static void R_MapTexels( const area_t *area, int *map, byte *filled, int *empty ) {
	mesh_t	mesh;
	int		i, k, x, y, pass, numEmpty = 0;
	int		w = area->width, h = area->height;

	R_GetMesh( area->surf, &mesh );
	Com_Memset( filled, 0, w * h );
	for ( i = 0 ; i + 2 < mesh.numIndexes ; i += 3 ) {
		float	p[3][2], s[3][2], d, step1, step2;
		int		x0 = w, x1 = -1, y0 = h, y1 = -1;

		for ( k = 0 ; k < 3 ; k++ ) {
			int v = R_MeshIndex( &mesh, i + k ) * mesh.stride;

			p[k][0] = mesh.lm[v] * LUXELS * area->scale[0] + area->offset[0];
			p[k][1] = mesh.lm[v + 1] * LUXELS * area->scale[1] + area->offset[1];
			s[k][0] = ( mesh.st[v] * area->base->width - 0.5f ) * 256;
			s[k][1] = ( mesh.st[v + 1] * area->base->height - 0.5f ) * 256;
			x0 = MIN( x0, (int)p[k][0] - 1 );
			x1 = MAX( x1, (int)p[k][0] + 1 );
			y0 = MIN( y0, (int)p[k][1] - 1 );
			y1 = MAX( y1, (int)p[k][1] + 1 );
		}
		d = ( p[1][0] - p[0][0] ) * ( p[2][1] - p[0][1] ) - ( p[2][0] - p[0][0] ) * ( p[1][1] - p[0][1] );
		if ( fabs( d ) < 1e-3f ) {
			continue;
		}
		d = 1 / d;
		step1 = ( p[2][1] - p[0][1] ) * d;
		step2 = ( p[0][1] - p[1][1] ) * d;
		for ( k = 1 ; k < 3 ; k++ ) {
			s[k][0] -= s[0][0];
			s[k][1] -= s[0][1];
		}
		x0 = MAX( x0, 0 );
		y0 = MAX( y0, 0 );
		x1 = MIN( x1, w - 1 );
		y1 = MIN( y1, h - 1 );
		for ( y = y0 ; y <= y1 ; y++ ) {
			float	py = y + 0.5f - p[0][1];
			float	row1 = -py * ( p[2][0] - p[0][0] ) * d, row2 = py * ( p[1][0] - p[0][0] ) * d;

			for ( x = x0 ; x <= x1 ; x++ ) {
				float	px = x + 0.5f - p[0][0];
				float	b1 = row1 + px * step1, b2 = row2 + px * step2;

				if ( b1 < -0.001f || b2 < -0.001f || b1 + b2 > 1.001f ) {
					continue;
				}
				k = y * w + x;
				map[k * 2] = R_Floor( s[0][0] + b1 * s[1][0] + b2 * s[2][0] );
				map[k * 2 + 1] = R_Floor( s[0][1] + b1 * s[1][1] + b2 * s[2][1] );
				filled[k] = 1;
			}
		}
	}

	// spread the edges outwards
	for ( i = 0 ; i < w * h ; i++ ) {
		if ( !filled[i] ) {
			empty[numEmpty++] = i;
		}
	}
	for ( pass = 1 ; pass <= GUTTER + ALIGN + 1 && numEmpty ; pass++ ) {
		int left = 0;

		for ( i = 0 ; i < numEmpty ; i++ ) {
			int	at = empty[i], n;

			x = at % w;
			if ( x > 0 && filled[at - 1] && filled[at - 1] <= pass ) {
				n = at - 1;
			} else if ( x < w - 1 && filled[at + 1] && filled[at + 1] <= pass ) {
				n = at + 1;
			} else if ( at >= w && filled[at - w] && filled[at - w] <= pass ) {
				n = at - w;
			} else if ( at < w * ( h - 1 ) && filled[at + w] && filled[at + w] <= pass ) {
				n = at + w;
			} else {
				empty[left++] = at;
				continue;
			}
			map[at * 2] = map[n * 2];
			map[at * 2 + 1] = map[n * 2 + 1];
			filled[at] = pass + 1;
		}
		numEmpty = left;
	}
}

/*
================
R_LightRow

One row of the lightmap, scaled up the way that OpenGL would.  Each colour has 13
extra bits.
================
*/
static void R_LightRow( const area_t *area, int y, rgb_t *out ) {
	const byte	*rows[2];
	rgb_t		row[LUXELS + 1];
	float		v, step;
	int			i, y0, fy, u = 0, du, lo, hi, last;

	v = ( y + 0.5f - area->offset[1] ) / area->scale[1];
	v = Com_Clamp( area->minLuxel[1], area->maxLuxel[1], v ) - 0.5f;
	v = Com_Clamp( 0, LUXELS - 1, v );
	y0 = (int)v;
	fy = (int)( ( v - y0 ) * 256 );
	rows[0] = area->light->data + y0 * LUXELS * 4;
	rows[1] = area->light->data + MIN( y0 + 1, LUXELS - 1 ) * LUXELS * 4;

	step = 65536.0f / area->scale[0];
	du = (int)step;
	lo = (int)( Com_Clamp( 0, LUXELS - 1, area->minLuxel[0] - 0.5f ) * 65536 );
	hi = (int)( Com_Clamp( 0, LUXELS - 1, area->maxLuxel[0] - 0.5f ) * 65536 );

	// only the part that this surface uses
	last = MIN( ( hi >> 16 ) + 1, LUXELS - 1 );
	for ( i = lo >> 16 ; i <= last ; i++ ) {
		rgb_t a = PACK_RGB( rows[0] + i * 4 ), b = PACK_RGB( rows[1] + i * 4 );

		row[i] = ( BLEND( a, b, fy ) >> 3 ) & EACH( 0x1fff );
	}
	row[last + 1] = row[last];

	for ( i = 0 ; i < area->width ; i++ ) {
		int x0, fx;

		// start afresh now and then, so that rounding doesn't add up
		if ( !( i & 63 ) ) {
			u = (int)( ( ( i + 0.5f - area->offset[0] ) / area->scale[0] - 0.5f ) * 65536 );
		} else {
			u += du;
		}
		x0 = u < lo ? lo : u > hi ? hi : u;
		fx = ( x0 >> 8 ) & 255;
		x0 >>= 16;
		out[i] = BLEND( row[x0], row[x0 + 1], fx );
	}
}

// a colour times the light, which has 8 extra bits here, without dividing by 255 * 256
#define LIT( texel, light )	( ( (unsigned)( ( texel ) * ( light ) ) * 257u + 0x800000u ) >> 24 )
#define LIGHT_R( l )		( (unsigned)( (l) >> ( 2 * RGB_SHIFT + 5 ) ) & 0xffff )
#define LIGHT_G( l )		( (unsigned)( (l) >> ( RGB_SHIFT + 5 ) ) & 0xffff )
#define LIGHT_B( l )		( (unsigned)( (l) >> 5 ) & 0xffff )

static ID_INLINE void R_LitTexel( byte *out, rgb_t c, rgb_t l ) {
	out[0] = LIT( (unsigned)( c >> ( 2 * RGB_SHIFT ) ) & 255, LIGHT_R( l ) );
	out[1] = LIT( (unsigned)( c >> RGB_SHIFT ) & 255, LIGHT_G( l ) );
	out[2] = LIT( (unsigned)c & 255, LIGHT_B( l ) );
	out[3] = 255;
}

/*
================
R_BlendRow

For a row that follows s or t exactly, so that it stays between the same two lines
of texels.  Those are blended first, and only once if the texture repeats.
================
*/
static void R_BlendRow( const rgb_t *line0, const rgb_t *line1, int stride, int mask, int across,
		int fixed, int step, int width, const rgb_t *light, byte *out ) {
	rgb_t	line[MAX_LINE];
	int		first = fixed >> 12, last = ( fixed + step * ( width - 1 ) ) >> 12, i, count;

	if ( first > last ) {
		i = first;
		first = last;
		last = i;
	}
	count = MIN( last + 2 - first, mask + 1 );
	for ( i = first ; i < first + count ; i++ ) {
		int		k = i & mask;
		rgb_t	c = BLEND( line0[k * stride], line1[k * stride], across );

		line[k] = ROUND_RGB( c );
	}
	for ( i = 0 ; i < width ; i++, fixed += step, out += 4 ) {
		int		k = fixed >> 12, f = ( fixed >> 4 ) & 255;
		rgb_t	c = BLEND( line[k & mask], line[( k + 1 ) & mask], f );

		R_LitTexel( out, ROUND_RGB( c ), light[i] );
	}
}

/*
================
R_BakeArea
================
*/
static void R_BakeArea( const area_t *area, page_t *page ) {
	const byte	*data = area->base->data;
	const int	*texels = (const int *)data;
	const rgb_t	*packed = area->base->texels;
	int			maskS = area->base->width - 1, maskT = area->base->height - 1;
	int			width = area->base->width;
	rgb_t		light[MAX_PAGE_SIZE];
	int			x, y;

	if ( !area->affine ) {
		R_MapTexels( area, page->map, page->filled, page->empty );
	}
	for ( y = 0 ; y < area->height ; y++ ) {
		byte	*out = page->pixels + ( ( area->y + y ) * pageSize + area->x ) * 4;
		float	s, t, ds, dt, u, v;
		int		fixS, fixT, stepS, stepT;

		R_LightRow( area, y, light );
		if ( !area->affine ) {
			const int	*map = page->map + y * area->width * 2;
			const byte	*filled = page->filled + y * area->width;

			for ( x = 0 ; x < area->width ; x++, out += 4, map += 2 ) {
				if ( filled[x] ) {
					int			is = map[0] >> 8, it = map[1] >> 8, fs = map[0] & 255;
					const rgb_t	*row0 = packed + ( it & maskT ) * width, *row1 = packed + ( ( it + 1 ) & maskT ) * width;
					rgb_t		c0 = BLEND( row0[is & maskS], row0[( is + 1 ) & maskS], fs );
					rgb_t		c1 = BLEND( row1[is & maskS], row1[( is + 1 ) & maskS], fs );

					c0 = ROUND_RGB( c0 );
					c1 = ROUND_RGB( c1 );
					c0 = BLEND( c0, c1, map[1] & 255 );
					R_LitTexel( out, ROUND_RGB( c0 ), light[x] );
				}
			}
			continue;
		}

		v = ( y + 0.5f - area->offset[1] ) / area->scale[1];
		u = ( 0.5f - area->offset[0] ) / area->scale[0];
		s = area->m[0][0] * u + area->m[0][1] * v + area->c[0];
		t = area->m[1][0] * u + area->m[1][1] * v + area->c[1];
		ds = area->m[0][0] / area->scale[0];
		dt = area->m[1][0] / area->scale[0];

		if ( area->aligned ) {
			// each step is a whole texel, along s or t
			int is = (int)floor( s ), it = (int)floor( t );

			stepS = ds > 0.5f ? 1 : ds < -0.5f ? -1 : 0;
			stepT = dt > 0.5f ? 1 : dt < -0.5f ? -1 : 0;
			for ( x = 0 ; x < area->width ; x++, out += 4, is += stepS, it += stepT ) {
				const byte *in = (const byte *)&texels[( it & maskT ) * width + ( is & maskS )];

				out[0] = LIT( in[0], LIGHT_R( light[x] ) );
				out[1] = LIT( in[1], LIGHT_G( light[x] ) );
				out[2] = LIT( in[2], LIGHT_B( light[x] ) );
				out[3] = 255;
			}
			continue;
		}

		fixS = (int)floor( ( s - 0.5f ) * 4096 );
		fixT = (int)floor( ( t - 0.5f ) * 4096 );
		stepS = (int)floor( ds * 4096 + 0.5f );
		stepT = (int)floor( dt * 4096 + 0.5f );
		if ( !stepT ) {
			R_BlendRow( packed + ( ( fixT >> 12 ) & maskT ) * width, packed + ( ( ( fixT >> 12 ) + 1 ) & maskT ) * width,
				1, maskS, ( fixT >> 4 ) & 255, fixS, stepS, area->width, light, out );
			continue;
		}
		if ( !stepS ) {
			R_BlendRow( packed + ( ( fixS >> 12 ) & maskS ), packed + ( ( ( fixS >> 12 ) + 1 ) & maskS ),
				width, maskT, ( fixS >> 4 ) & 255, fixT, stepT, area->width, light, out );
			continue;
		}
		for ( x = 0 ; x < area->width ; x++, out += 4, fixS += stepS, fixT += stepT ) {
			int			is = fixS >> 12, it = fixT >> 12, fs = ( fixS >> 4 ) & 255;
			const rgb_t	*row0 = packed + ( it & maskT ) * width, *row1 = packed + ( ( it + 1 ) & maskT ) * width;
			rgb_t		c0 = BLEND( row0[is & maskS], row0[( is + 1 ) & maskS], fs );
			rgb_t		c1 = BLEND( row1[is & maskS], row1[( is + 1 ) & maskS], fs );

			c0 = ROUND_RGB( c0 );
			c1 = ROUND_RGB( c1 );
			c0 = BLEND( c0, c1, ( fixT >> 4 ) & 255 );
			R_LitTexel( out, ROUND_RGB( c0 ), light[x] );
		}
	}
}

/*
================
R_StretchArea

5 bits are too few for dark walls.  So each colour is made as bright as it can be,
and drawing darkens it again.
================
*/
static void R_StretchArea( area_t *area, const page_t *page ) {
	unsigned	*start = (unsigned *)page->pixels + area->y * pageSize + area->x;
	byte		table[3][256];
	int			most[3] = { 1, 1, 1 };
	int			x, y, i, k;

	for ( y = 0 ; y < area->height ; y++ ) {
		const byte *in = (const byte *)( start + y * pageSize );

		for ( x = 0 ; x < area->width ; x++, in += 4 ) {
			if ( in[0] > most[0] ) most[0] = in[0];
			if ( in[1] > most[1] ) most[1] = in[1];
			if ( in[2] > most[2] ) most[2] = in[2];
		}
	}
	for ( k = 0 ; k < 3 ; k++ ) {
		area->color[k] = most[k];
		for ( i = 0 ; i <= most[k] ; i++ ) {
			table[k][i] = ( i * 255 + most[k] / 2 ) / most[k];
		}
	}
	area->color[3] = 255;
	if ( most[0] > 240 && most[1] > 240 && most[2] > 240 ) {
		area->color[0] = area->color[1] = area->color[2] = 255;
		return;		// not worth it
	}
	for ( y = 0 ; y < area->height ; y++ ) {
		byte *out = (byte *)( start + y * pageSize );

		for ( x = 0 ; x < area->width ; x++, out += 4 ) {
			out[0] = table[0][out[0]];
			out[1] = table[1][out[1]];
			out[2] = table[2][out[2]];
		}
	}
}

// 0-255 to 0-31, for each of 8 amounts of dither
static byte	fiveBits[8][256];

/*
================
R_FinishPage

Makes the smaller versions, and turns them all into 16 bits.  They end up one after
another.
================
*/
static void R_FinishPage( page_t *page ) {
	// spreads what 5 bits can't show over neighbouring pixels.  Green, which is about
	// as bright as the others together, does the opposite, to hide the pattern.
	static const byte dither[4][4] = { { 0, 4, 1, 5 }, { 6, 2, 7, 3 }, { 1, 5, 0, 4 }, { 7, 3, 6, 2 } };
	const byte		*in = page->pixels;
	unsigned short	*out = page->packed;
	int				level, size, x, y, i;

	for ( level = 0, size = pageSize ; level <= MAX_LEVEL ; level++, size >>= 1 ) {
		if ( level ) {
			const unsigned	*from = (const unsigned *)in;
			unsigned		*to = (unsigned *)( in + size * size * 4 * 4 );
			int				row = size * 2;

			in = (const byte *)to;
			for ( y = 0 ; y < size ; y++, from += row ) {
				for ( x = 0 ; x < size ; x++, from += 2 ) {
					unsigned a = from[0], b = from[1], c = from[row], d = from[row + 1];
					// two of the four bytes at a time
					unsigned even = ( a & 0xff00ff ) + ( b & 0xff00ff ) + ( c & 0xff00ff ) + ( d & 0xff00ff ) + 0x20002;
					unsigned odd = ( ( a >> 8 ) & 0xff00ff ) + ( ( b >> 8 ) & 0xff00ff ) +
						( ( c >> 8 ) & 0xff00ff ) + ( ( d >> 8 ) & 0xff00ff ) + 0x20002;

					*to++ = ( ( even >> 2 ) & 0xff00ff ) | ( ( odd << 6 ) & 0xff00ff00 );
				}
			}
		}
		if ( out ) {
			const byte *pixel = in;

			for ( y = 0 ; y < size ; y++ ) {
				const byte *table[4], *green[4];

				for ( i = 0 ; i < 4 ; i++ ) {
					table[i] = fiveBits[dither[y & 3][i]];
					green[i] = fiveBits[7 - dither[y & 3][i]];
				}
				for ( x = 0 ; x < size ; x++, pixel += 4 ) {
					const byte *five = table[x & 3];

					*out++ = (unsigned short)( five[pixel[0]] << 11 | green[x & 3][pixel[1]] << 6 | five[pixel[2]] << 1 | 1 );
				}
			}
		}
	}
}

static void R_UploadPage( const page_t *page ) {
	const byte				*pixels = page->pixels;
	const unsigned short	*packed = page->packed;
	int						level, size;

	for ( level = 0, size = pageSize ; level <= MAX_LEVEL ; level++, size >>= 1 ) {
		if ( packed ) {
			qglTexImage2D( GL_TEXTURE_2D, level, GL_RGB5_A1, size, size, 0, GL_RGBA,
				GL_UNSIGNED_SHORT_5_5_5_1, packed );
			packed += size * size;
		} else {
			qglTexImage2D( GL_TEXTURE_2D, level, GL_RGB8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels );
			pixels += size * size * 4;
		}
	}
	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, MAX_LEVEL );
}

/*
================
R_UseArea

Points a surface at its place on the page
================
*/
static void R_UseArea( const area_t *area, shader_t *shader ) {
	mesh_t	mesh;
	int		i, j;

	R_GetMesh( area->surf, &mesh );
	for ( i = 0 ; i < mesh.numVerts ; i++ ) {
		float		*st = (float *)mesh.st + i * mesh.stride;
		const float	*lm = mesh.lm + i * mesh.stride;

		for ( j = 0 ; j < 2 ; j++ ) {
			st[j] = ( lm[j] * LUXELS * area->scale[j] + area->offset[j] + ( j ? area->y : area->x ) ) / pageSize;
		}
		Com_Memcpy( mesh.color + i * mesh.stride * sizeof( float ), area->color, 4 );
	}
	area->surf->shader = shader;
}

static area_t		*jobAreas;
static int			jobNumAreas;
static page_t		*jobPage;		// for the other processor

static void R_BakePage( page_t *page ) {
	int i, start = ri.Milliseconds();

	Com_Memset( page->pixels, 0, pageSize * pageSize * 4 );
	for ( i = 0 ; i < jobNumAreas ; i++ ) {
		if ( jobAreas[i].page == page->num ) {
			R_BakeArea( &jobAreas[i], page );
			if ( page->packed ) {
				R_StretchArea( &jobAreas[i], page );
			} else {
				Com_Memset( jobAreas[i].color, 255, 4 );
			}
		}
	}
	R_FinishPage( page );
	page->msec = ri.Milliseconds() - start;
}

static void R_BakeJob( void ) {
	R_BakePage( jobPage );
}

static void R_AllocPage( page_t *page, qboolean deep ) {
	int texels = pageSize * pageSize;

	page->pixels = R_BakeAlloc( texels * 4 + texels * 4 / 2 );		// with the smaller versions
	page->packed = deep ? NULL : R_BakeAlloc( texels * 2 + texels );
	page->map = R_BakeAlloc( texels * 2 * sizeof( *page->map ) );
	page->empty = R_BakeAlloc( texels * sizeof( *page->empty ) );
	page->filled = R_BakeAlloc( texels );
}

static void R_FreePage( page_t *page ) {
	free( page->pixels );
	free( page->packed );
	free( page->map );
	free( page->empty );
	free( page->filled );
}

/*
================
R_MakePages

The other processor makes the even pages.  This one uploads, and makes the odd ones
in the time that's left.
================
*/
static int R_MakePages( area_t *areas, int numAreas, int numPages, qboolean deep ) {
	static byte	blank[4] = { 0, 0, 0, 255 };
	page_t		pages[4];
	worker_t	*worker;
	GLint		bits = 0;
	int			i, p, k, start, baking = 0, uploading = 0, waiting = 0;

	for ( i = 0 ; i < 256 ; i++ ) {
		for ( k = 0 ; k < 8 ; k++ ) {
			fiveBits[k][i] = ( ( i * 249 + 128 ) / 256 + k ) >> 3;
		}
	}
	for ( i = 0 ; i < 4 ; i++ ) {
		R_AllocPage( &pages[i], deep );
	}
	jobAreas = areas;
	jobNumAreas = numAreas;
	worker = numPages > 1 ? Worker_Create( "Baking", R_BakeJob ) : NULL;

	for ( p = -2 ; p < numPages ; p += 2 ) {
		// the next two
		page_t *even = &pages[( p + 2 ) & 3], *odd = &pages[( p + 3 ) & 3];

		even->num = p + 2;
		odd->num = p + 3;
		if ( even->num < numPages ) {
			jobPage = even;
			if ( worker ) {
				Worker_Run( worker );
			} else {
				R_BakeJob();
			}
		}
		start = ri.Milliseconds();
		for ( i = MAX( p, 0 ) ; i < p + 2 && i < numPages ; i++ ) {
			image_t *image = R_CreateImage( va( "*baked%d", i ), blank, 1, 1, IMGTYPE_COLORALPHA,
				IMGFLAG_MIPMAP | IMGFLAG_NOLIGHTSCALE | IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE, 0 );

			GL_Bind( image );
			R_UploadPage( &pages[i & 3] );
			image->width = image->height = image->uploadWidth = image->uploadHeight = pageSize;
			image->internalFormat = deep ? GL_RGB8 : GL_RGB5_A1;
			glGetTexLevelParameteriv( GL_TEXTURE_2D, 0, GL_TEXTURE_RED_SIZE, &bits );
			bakedImages[i] = image;
		}
		uploading += ri.Milliseconds() - start;
		if ( odd->num < numPages ) {
			R_BakePage( odd );
			baking += odd->msec;
		}
		start = ri.Milliseconds();
		Worker_Wait( worker );
		waiting += ri.Milliseconds() - start;
		if ( even->num < numPages ) {
			baking += even->msec;
		}
	}
	Worker_Destroy( worker );
	for ( i = 0 ; i < 4 ; i++ ) {
		R_FreePage( &pages[i] );
	}
	ri.Printf( PRINT_ALL, "...making them took %.1f seconds between the processors, uploading %.1f, waiting %.1f\n",
		baking * 0.001f, uploading * 0.001f, waiting * 0.001f );
	return bits;
}

/*
================
R_BakeLight
================
*/
void R_BakeLight( world_t *world ) {
	area_t			*areas;
	int				bits;
	int				numAreas = 0, numPages = 0, i, start, prepared, baked;
	int				maxPages, pageBytes, want, kept;
	double			total = 0, needed = 0, worldAll = 0, worldBaked = 0, detailAll = 0, space;
	float			finest = 0, fill, high;
	double			most;
	int				reduced = 0, tries = 0, hidden, numEven = 0;
	qboolean		deep = r_bakeLight->integer > 1;

	R_ReportBakedPages();
	leastDetail = Com_Clamp( 0.25f, 1, r_bakeDetail->value );
	pageSize = r_bakePage->integer > 512 ? 1024 : 512;
	if ( r_bakeLight->integer <= 0 || r_vertexLight->integer || r_fullbright->integer || r_lightmap->integer ||
		r_singleShader->integer || !tr.numLightmaps || glConfig.maxTextureSize < pageSize ) {
		return;
	}
	start = ri.Milliseconds();
	R_IssuePendingRenderCommands();
	R_TakeContext();

	Com_Memset( skipped, 0, sizeof( skipped ) );
	numSources = 0;
	maxSources = tr.numImages;
	sources = R_BakeAlloc( maxSources * sizeof( *sources ) );
	areas = R_BakeAlloc( world->numsurfaces * sizeof( *areas ) );

	for ( i = 0 ; i < world->numsurfaces ; i++ ) {
		msurface_t		*surf = &world->surfaces[i];
		const image_t	*base, *light;
		area_t			*area = &areas[numAreas];

		if ( *surf->data != SF_FACE && *surf->data != SF_GRID ) {
			continue;
		}
		if ( !R_CanBake( surf->shader, &base, &light ) ) {
			skipped[0]++;
			continue;
		}
		Com_Memset( area, 0, sizeof( *area ) );
		area->surf = surf;
		area->light = R_GetSource( light );
		if ( area->light && area->light->width == LUXELS && area->light->height == LUXELS &&
			R_IsEven( surf, area->light ) ) {
			R_LightCorners( surf, area->light, base );
			numEven++;
			continue;
		}
		area->base = R_GetSource( base );
		if ( !area->base || !area->light || area->light->width != LUXELS || area->light->height != LUXELS ||
			!R_FitArea( area ) ) {
			skipped[1]++;
			continue;
		}
		numAreas++;
	}
	hidden = numAreas;
	numAreas = R_ViewAreas( world, areas, numAreas );
	hidden -= numAreas;

	// keep to the limit by leaving out what takes the most for its size
	pageBytes = pageSize * pageSize * ( deep ? 4 : 2 );
	pageBytes += pageBytes / 3;
	maxPages = Com_Clamp( 0, MAX_PAGES, r_bakeMegs->value * 1024 * 1024 / pageBytes );
	space = (double)maxPages * pageSize * pageSize;
	for ( i = 0 ; i < numAreas ; i++ ) {
		worldAll += areas[i].shown;
		finest = MAX( finest, areas[i].fine );
	}

	// a little less detail everywhere is better than leaving walls out
	while ( leastDetail > r_bakeDetail->value * LEAST_CROWDED && leastDetail > 0.25f
		&& R_SizeAreas( areas, numAreas, 0 ) > 0.9 * space ) {
		leastDetail *= 0.97f;
	}
	want = kept = numAreas;
	needed = most = R_SizeAreas( areas, numAreas, finest );
	high = finest;
	for ( fill = 0.94f ; fill > 0.8f ; fill -= 0.03f ) {
		// find the finest limit that fits, or nearly
		float	low = 0;
		double	goal = fill * space, least;

		total = needed;
		if ( needed > goal ) {
			total = least = R_SizeAreas( areas, numAreas, 0 );
			for ( i = 0 ; i < 20 && least < goal * 0.99 ; i++ ) {
				// guess from the two ends, but halve every other time: one very fine
				// texture can make the guesses useless
				float guess = ( i & 1 ) ? 0.5f : Com_Clamp( 0.05f, 0.95f, ( goal * 0.995 - least ) / ( most - least ) );
				float limit = low + ( high - low ) * guess;

				total = R_SizeAreas( areas, numAreas, limit );
				tries++;
				if ( total > goal ) {
					high = limit;
					most = total;
				} else {
					low = limit;
					least = total;
				}
			}
			if ( total != least ) {
				total = R_SizeAreas( areas, numAreas, low );
			}
			// if that can't be packed, the next one has to be lower
			high = low;
			most = total;
		}
		if ( total > fill * space ) {
			break;		// not even with the least detail
		}
		kept = R_PackAreas( areas, numAreas, maxPages, &numPages );
		if ( kept == numAreas ) {
			break;
		}
	}
	if ( !numPages || kept < numAreas ) {
		// leave out what takes the most for its size
		R_SizeAreas( areas, numAreas, 0 );
		qsort( areas, numAreas, sizeof( *areas ), R_CompareDensity );
		for ( kept = 0, total = 0 ; kept < numAreas ; kept++ ) {
			total += areas[kept].width * areas[kept].height;
			if ( total > 0.94 * space ) {
				break;
			}
		}
		kept = R_PackAreas( areas, kept, maxPages, &numPages );
	}
	for ( i = 0 ; i < kept ; i++ ) {
		detailAll += areas[i].detail / areas[i].wanted * areas[i].shown;
		reduced += areas[i].detail < areas[i].wanted;
	}
	prepared = ri.Milliseconds();

	for ( i = 0 ; i < kept ; i++ ) {
		if ( !areas[i].aligned && !areas[i].base->texels ) {
			R_PackSource( areas[i].base );
		}
	}
	bits = numPages ? R_MakePages( areas, kept, numPages, deep ) : 0;
	numBaked = numPages;
	statStart = tr.frameCount + 1;		// making them counts as using them
	for ( i = 0, baked = 0 ; i < kept ; i++ ) {
		R_UseArea( &areas[i], R_BakedShader( areas[i].surf->shader, bakedImages[areas[i].page], areas[i].page ) );
		worldBaked += areas[i].shown;
		baked++;
	}
	GL_CheckErrors();

	for ( i = 0 ; i < numSources ; i++ ) {
		free( sources[i].data );
		free( sources[i].texels );
	}
	free( sources );
	free( areas );
	sources = NULL;
	numSources = maxSources = 0;

	ri.Printf( PRINT_ALL, "...%d surfaces have even light, which is in their corners now\n", numEven );
	ri.Printf( PRINT_ALL, "...baked the light into %d of the other %d, %d don't fit, %d are too complex, %d are too large or have odd coordinates\n",
		baked, want + skipped[0] + skipped[1], want - kept, skipped[0], skipped[1] );
	ri.Printf( PRINT_ALL, "...that's %.0f%% of what is seen of the suitable ones, all of them would take %.0f MB\n",
		worldAll ? 100 * worldBaked / worldAll : 0, needed * pageBytes / ( (double)pageSize * pageSize * 1024 * 1024 ) );
	ri.Printf( PRINT_ALL, "...%d have less detail than would show, on average they all have %.0f%% of it (after %d tries), %d are never seen\n",
		reduced, worldBaked ? 100 * detailAll / worldBaked : 0, tries, hidden );
	ri.Printf( PRINT_ALL, "...using %d textures of %dx%d, %d bits for each colour, %.0f MB, in %.1f + %.1f seconds\n", numPages,
		pageSize, pageSize, (int)bits, numPages * (float)pageBytes / ( 1024 * 1024 ), ( prepared - start ) * 0.001f, ( ri.Milliseconds() - prepared ) * 0.001f );
}
#endif
