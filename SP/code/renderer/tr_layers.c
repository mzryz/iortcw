/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// tr_layers.c -- draws the walls with fewer changes of texture and settings
//
// Without multitexture, most walls are drawn twice: a texture, and then the light
// multiplied with it, or the other way around.  Changing textures and settings costs
// the processor more than the walls themselves, and it was done twice for each shader.
//
// Here the first layer of all those walls is drawn, and then the second.  Within a
// layer, walls that use the same image are drawn together.  This works because each
// point of the screen only gets the second layer of the wall that is nearest there.
// Everything else is drawn afterwards, the usual way.

#include "tr_local.h"

#ifdef USE_NATIVE_X11

#define MAX_LAYERED		256		// shaders at a time

typedef struct {
	const image_t	*image[2];
	unsigned		stateBits[2];
	int				coords[2];		// 0 = texture, 1 = light
	cullType_t		cullType;
	int				fogNum;			// 0 if it needs no fog of its own
	shader_t		*shader;
	int				firstIndex, numIndexes;
} layered_t;

static layered_t	walls[MAX_LAYERED];
static int			numWalls;

/*
================
RB_CanLayer

Whether a shader is nothing but a texture and light
================
*/
static qboolean RB_CanLayer( const shader_t *shader ) {
	int		i;

	if ( shader->sort != SS_OPAQUE || shader->numUnfoggedPasses != 2 || shader->isSky || shader->numDeforms ||
		shader->polygonOffset || shader->noFog || shader->multitextureEnv ||
		shader->optimalStageIteratorFunc != RB_StageIteratorGeneric ) {
		return qfalse;
	}
	for ( i = 0 ; i < 2 ; i++ ) {
		const shaderStage_t		*stage = shader->stages[i];
		const textureBundle_t	*bundle = &stage->bundle[0];

		if ( !stage->active || stage->bundle[1].image[0] || !bundle->image[0] || bundle->numImageAnimations > 1 ||
			bundle->isVideoMap || bundle->numTexMods ||
			( bundle->tcGen != TCGEN_TEXTURE && bundle->tcGen != TCGEN_LIGHTMAP ) ) {
			return qfalse;
		}
		if ( stage->rgbGen != CGEN_IDENTITY && !( stage->rgbGen == CGEN_IDENTITY_LIGHTING && tr.identityLight == 1 ) ) {
			return qfalse;
		}
		if ( stage->alphaGen != AGEN_IDENTITY && stage->alphaGen != AGEN_SKIP ) {
			return qfalse;
		}
	}
	if ( shader->stages[0]->stateBits != GLS_DEPTHMASK_TRUE ) {
		return qfalse;
	}
	i = shader->stages[1]->stateBits & ~( GLS_DEPTHMASK_TRUE | GLS_DEPTHFUNC_EQUAL );
	return i == ( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO ) || i == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_SRC_COLOR );
}

static int QDECL RB_CompareWalls0( const void *a, const void *b ) {
	const layered_t	*p = a, *q = b;

	if ( p->coords[0] != q->coords[0] ) {
		return p->coords[0] - q->coords[0];
	}
	if ( p->image[0] != q->image[0] ) {
		return p->image[0]->texnum < q->image[0]->texnum ? -1 : 1;
	}
	return p->firstIndex - q->firstIndex;
}

static int QDECL RB_CompareWalls1( const void *a, const void *b ) {
	const layered_t	*p = a, *q = b;

	if ( p->stateBits[1] != q->stateBits[1] ) {
		return p->stateBits[1] < q->stateBits[1] ? -1 : 1;
	}
	if ( p->coords[1] != q->coords[1] ) {
		return p->coords[1] - q->coords[1];
	}
	if ( p->image[1] != q->image[1] ) {
		return p->image[1]->texnum < q->image[1]->texnum ? -1 : 1;
	}
	return p->firstIndex - q->firstIndex;
}

/*
================
RB_FinishLayers

Draws what has been collected
================
*/
static void RB_FinishLayers( void ) {
	static const float	white[4] = { 1, 1, 1, 1 };
	int			i, layer, coords;
	const image_t	*image;

	if ( numWalls && !tess.numIndexes ) {
		numWalls = 0;
	}
	if ( !numWalls ) {
		tess.numVertexes = 0;
		return;
	}
	if ( rb_timing ) {
		RB_TimeWork( WORK_COLOURS );
	}

	SetIteratorFog();

	qglDisableClientState( GL_COLOR_ARRAY );
	qglColor4f( 1, 1, 1, 1 );
	qglEnableClientState( GL_TEXTURE_COORD_ARRAY );
	qglVertexPointer( 3, GL_FLOAT, 16, tess.xyz );

	for ( layer = 0 ; layer < 2 ; layer++ ) {
		qsort( walls, numWalls, sizeof( walls[0] ), layer ? RB_CompareWalls1 : RB_CompareWalls0 );
		if ( layer && fogIsOn ) {
			// see RB_IterateStagesGeneric
			R_FogColor( white );
		}
		coords = -1;
		image = NULL;
		for ( i = 0 ; i < numWalls ; i++ ) {
			const layered_t	*wall = &walls[i];

			if ( wall->coords[layer] != coords ) {
				coords = wall->coords[layer];
				qglTexCoordPointer( 2, GL_FLOAT, 16, tess.texCoords[0][coords] );
			}
			if ( rb_timing && image != wall->image[layer] ) {
				RB_CountBatch();
			}
			image = wall->image[layer];
			GL_Bind( (image_t *)image );
			GL_State( wall->stateBits[layer] );
			GL_Cull( wall->cullType );
			R_DrawElements( wall->numIndexes, tess.indexes + wall->firstIndex );
		}
	}
	if ( fogIsOn ) {
		R_FogColor( fogColorNow );
	}
	qglEnableClientState( GL_COLOR_ARRAY );

	// volumes of fog
	for ( i = 0 ; i < numWalls ; i++ ) {
		int		k, fogNum = walls[i].fogNum;

		if ( !fogNum ) {
			continue;
		}
		tess.fogNum = fogNum;
		tess.shader = walls[i].shader;
		RB_SetFogPass();
		if ( rb_timing ) {
			RB_CountBatch();
		}
		for ( k = i ; k < numWalls ; k++ ) {
			if ( walls[k].fogNum == fogNum ) {
				GL_Cull( walls[k].cullType );
				R_DrawElements( walls[k].numIndexes, tess.indexes + walls[k].firstIndex );
				walls[k].fogNum = 0;
			}
		}
	}

	backEnd.pc.c_shaders += numWalls;
	backEnd.pc.c_vertexes += tess.numVertexes;
	backEnd.pc.c_indexes += tess.numIndexes;
	backEnd.pc.c_totalIndexes += tess.numIndexes * 2;
	tess.numVertexes = tess.numIndexes = 0;
	numWalls = 0;
	if ( rb_timing ) {
		RB_TimeWork( WORK_COLLECT );
	}
}

static void RB_AddFace( const srfSurfaceFace_t *face ) {
	const int	*from = (const int *)( (const byte *)face + face->ofsIndices );
	const float	*v = face->points[0];
	glIndex_t	*to = tess.indexes + tess.numIndexes;
	float		*xyz = tess.xyz[tess.numVertexes], *coords = tess.texCoords[tess.numVertexes][0];
	int			i, first = tess.numVertexes, num = face->numIndices;

	for ( i = 0 ; i < num ; i++ ) {
		to[i] = from[i] + first;
	}
	num = face->numPoints;
	for ( i = 0 ; i < num ; i++, v += VERTEXSIZE, xyz += 4, coords += 4 ) {
		xyz[0] = v[0];
		xyz[1] = v[1];
		xyz[2] = v[2];
		coords[0] = v[3];
		coords[1] = v[4];
		coords[2] = v[5];
		coords[3] = v[6];
	}
	tess.numIndexes += face->numIndices;
	tess.numVertexes += num;
}

static void RB_AddMesh( const srfTriangles_t *mesh ) {
	const int			*from = mesh->indexes;
	const drawVert_t	*v = mesh->verts;
	glIndex_t			*to = tess.indexes + tess.numIndexes;
	float				*xyz = tess.xyz[tess.numVertexes], *coords = tess.texCoords[tess.numVertexes][0];
	int					i, first = tess.numVertexes, num = mesh->numIndexes;

	for ( i = 0 ; i < num ; i++ ) {
		to[i] = from[i] + first;
	}
	num = mesh->numVerts;
	for ( i = 0 ; i < num ; i++, v++, xyz += 4, coords += 4 ) {
		xyz[0] = v->xyz[0];
		xyz[1] = v->xyz[1];
		xyz[2] = v->xyz[2];
		coords[0] = v->st[0];
		coords[1] = v->st[1];
		coords[2] = v->lightmap[0];
		coords[3] = v->lightmap[1];
	}
	tess.numIndexes += mesh->numIndexes;
	tess.numVertexes += num;
}

/*
================
RB_DrawLayers

Draws the walls that are nothing but a texture and light, and marks them as done
================
*/
void RB_DrawLayers( drawSurf_t *drawSurfs, int numDrawSurfs, byte *done ) {
	unsigned	oldSort = 0;
	qboolean	use = qfalse, started = qfalse;
	shader_t	*shader = NULL;
	int			i, fog = 0;

	Com_Memset( done, 0, numDrawSurfs );
	if ( !r_layers->integer || !tr.world || r_lightmap->integer || r_showtris->integer || r_shownormals->integer ||
		r_debugSort->integer || ( backEnd.refdef.rdflags & ( RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL | RDF_SNOOPERVIEW | RDF_HYPERSPACE ) ) ) {
		return;
	}

	numWalls = 0;
	for ( i = 0 ; i < numDrawSurfs ; i++ ) {
		const surfaceType_t	*surface = drawSurfs[i].surface;
		int					vertexes, indexes;

		if ( !i || drawSurfs[i].sort != oldSort ) {
			int			entityNum, fogNum, dlighted, atiTess;
			shader_t	*real;

			oldSort = drawSurfs[i].sort;
			R_DecomposeSort( oldSort, &entityNum, &shader, &fogNum, &dlighted, &atiTess );
			if ( shader->sort > SS_OPAQUE ) {
				break;
			}
			real = shader->remappedShader ? shader->remappedShader : shader;
			use = entityNum == REFENTITYNUM_WORLD && !dlighted && shader->sort == SS_OPAQUE && RB_CanLayer( real );
			fog = real->fogPass ? fogNum : 0;
			if ( use ) {
				shader = real;
			}
			if ( numWalls ) {
				walls[numWalls - 1].numIndexes = tess.numIndexes - walls[numWalls - 1].firstIndex;
			}
			if ( use && numWalls == MAX_LAYERED ) {
				RB_FinishLayers();
			}
		}
		if ( !use ) {
			continue;
		}

		switch ( *surface ) {
		case SF_FACE:
			vertexes = ( (const srfSurfaceFace_t *)surface )->numPoints;
			indexes = ( (const srfSurfaceFace_t *)surface )->numIndices;
			break;
		case SF_TRIANGLES:
			vertexes = ( (const srfTriangles_t *)surface )->numVerts;
			indexes = ( (const srfTriangles_t *)surface )->numIndexes;
			break;
		default:
			continue;
		}
		if ( vertexes >= SHADER_MAX_VERTEXES / 2 || indexes >= SHADER_MAX_INDEXES / 2 ) {
			continue;
		}

		if ( !started ) {
			started = qtrue;
			if ( rb_timing ) {
				RB_TimeThing( THING_WALLS );
			}
			backEnd.currentEntity = &tr.worldEntity;
			backEnd.or = backEnd.viewParms.world;
			qglLoadMatrixf( backEnd.or.modelMatrix );
			tess.numVertexes = tess.numIndexes = 0;
		}
		if ( tess.numVertexes + vertexes >= SHADER_MAX_VERTEXES || tess.numIndexes + indexes >= SHADER_MAX_INDEXES ) {
			walls[numWalls - 1].numIndexes = tess.numIndexes - walls[numWalls - 1].firstIndex;
			RB_FinishLayers();
		}
		if ( !numWalls || walls[numWalls - 1].numIndexes >= 0 ) {
			layered_t	*wall = &walls[numWalls++];
			int			k;

			for ( k = 0 ; k < 2 ; k++ ) {
				wall->image[k] = shader->stages[k]->bundle[0].image[0];
				wall->stateBits[k] = shader->stages[k]->stateBits;
				wall->coords[k] = shader->stages[k]->bundle[0].tcGen == TCGEN_LIGHTMAP;
			}
			wall->cullType = shader->cullType;
			wall->fogNum = fog;
			wall->shader = shader;
			wall->firstIndex = tess.numIndexes;
			wall->numIndexes = -1;		// still open
		}
		if ( *surface == SF_FACE ) {
			RB_AddFace( (const srfSurfaceFace_t *)surface );
		} else {
			RB_AddMesh( (const srfTriangles_t *)surface );
		}
		done[i] = 1;
	}
	if ( numWalls && walls[numWalls - 1].numIndexes < 0 ) {
		walls[numWalls - 1].numIndexes = tess.numIndexes - walls[numWalls - 1].firstIndex;
	}
	if ( started ) {
		RB_FinishLayers();
	}
}
#endif
