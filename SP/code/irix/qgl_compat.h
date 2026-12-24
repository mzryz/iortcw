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

// qgl_compat.h -- declarations the renderer wants that a GL 1.1/1.2 era gl.h
// lacks.  The IRIX headers stop at OpenGL 1.2 plus SGI extensions.

#ifndef QGL_COMPAT_H
#define QGL_COMPAT_H

#include <stddef.h>

#ifndef APIENTRY
#define APIENTRY
#endif
#ifndef APIENTRYP
#define APIENTRYP APIENTRY *
#endif

// Only needed so qgl.h can declare prototypes for entry points that the
// OpenGL 1 renderer never calls.
#ifndef GL_VERSION_1_5
typedef ptrdiff_t	GLsizeiptr;
typedef ptrdiff_t	GLintptr;
#endif
#ifndef GL_VERSION_2_0
typedef char		GLchar;
#endif

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE						0x812F
#endif
#ifndef GL_MAX_TEXTURE_UNITS_ARB
#define GL_MAX_TEXTURE_UNITS_ARB				0x84E2
#endif
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB							0x84C0
#define GL_TEXTURE1_ARB							0x84C1
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT			0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT		0x84FF
#endif

#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS						0x821D
#endif

// Formats that tr_image.c only names in order to report texture memory use
#ifndef GL_RGB4_S3TC
#define GL_RGB4_S3TC							0x83A1
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT		0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT		0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT		0x83F3
#endif
#ifndef GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT	0x8C4D
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT	0x8C4E
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT	0x8C4F
#endif
#ifndef GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT
#define GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT	0x8C72
#endif
#ifndef GL_SRGB_EXT
#define GL_SRGB_EXT								0x8C40
#define GL_SRGB8_EXT							0x8C41
#define GL_SRGB_ALPHA_EXT						0x8C42
#define GL_SRGB8_ALPHA8_EXT						0x8C43
#define GL_SLUMINANCE_ALPHA_EXT					0x8C44
#define GL_SLUMINANCE8_ALPHA8_EXT				0x8C45
#define GL_SLUMINANCE_EXT						0x8C46
#define GL_SLUMINANCE8_EXT						0x8C47
#endif

#endif
