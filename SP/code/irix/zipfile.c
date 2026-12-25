/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// zipfile.c -- reads pk3 files in large pieces
//
// Each read has a fixed cost on IRIX, and the standard library only asks for 4 KB
// at a time.  It also starts again whenever the position changes, which is several
// times for each file in a pk3.  This keeps two pieces, as opening a file goes back
// and forth between the index and the file itself.  Moving around in those costs nothing.

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "../zlib-1.2.11/unzip.h"

#define FIRST_PIECE	8192		// after moving somewhere else
#define PIECE		65536		// when carrying on from there

typedef struct {
	int			fd;
	int			error;
	off_t		size, position;
	int			last;			// the piece used last
	struct {
		off_t	start;
		size_t	length;
		char	data[PIECE];
	} pieces[2];
} zipStream_t;

static voidpf ZCALLBACK Zip_Open( voidpf opaque, const void *name, int mode )
{
	zipStream_t	*s;

	if( ( mode & ZLIB_FILEFUNC_MODE_READWRITEFILTER ) != ZLIB_FILEFUNC_MODE_READ )
		return NULL;
	s = malloc( sizeof( *s ) );
	if( !s )
		return NULL;

	s->fd = open( (const char *)name, O_RDONLY );
	s->size = s->fd < 0 ? -1 : lseek( s->fd, 0, SEEK_END );
	if( s->size < 0 )
	{
		if( s->fd >= 0 )
			close( s->fd );
		free( s );
		return NULL;
	}
	s->error = 0;
	s->position = 0;
	s->last = 0;
	s->pieces[0].start = s->pieces[1].start = 0;
	s->pieces[0].length = s->pieces[1].length = 0;
	return s;
}

static uLong ZCALLBACK Zip_Read( voidpf opaque, voidpf stream, void *buf, uLong size )
{
	zipStream_t	*s = stream;
	uLong		done = 0;

	while( done < size && s->position < s->size )
	{
		int		i = s->last;
		size_t	offset, count;

		if( s->position < s->pieces[i].start || s->position >= s->pieces[i].start + (off_t)s->pieces[i].length )
			i ^= 1;
		if( s->position < s->pieces[i].start || s->position >= s->pieces[i].start + (off_t)s->pieces[i].length )
		{
			size_t	wanted = FIRST_PIECE;
			ssize_t	got;

			// carrying on after the last piece replaces that one, else the older one goes
			if( s->position == s->pieces[i ^ 1].start + (off_t)s->pieces[i ^ 1].length )
				i ^= 1;
			if( s->position == s->pieces[i].start + (off_t)s->pieces[i].length && s->position )
				wanted = PIECE;

			s->pieces[i].length = 0;
			if( lseek( s->fd, s->position, SEEK_SET ) != s->position ||
				( got = read( s->fd, s->pieces[i].data, wanted ) ) <= 0 )
			{
				s->error = 1;
				break;
			}
			s->pieces[i].start = s->position;
			s->pieces[i].length = got;
		}
		s->last = i;

		offset = s->position - s->pieces[i].start;
		count = s->pieces[i].length - offset;
		if( count > size - done )
			count = size - done;
		memcpy( (char *)buf + done, s->pieces[i].data + offset, count );
		done += count;
		s->position += count;
	}
	return done;
}

static uLong ZCALLBACK Zip_Write( voidpf opaque, voidpf stream, const void *buf, uLong size )
{
	return 0;
}

static ZPOS64_T ZCALLBACK Zip_Tell( voidpf opaque, voidpf stream )
{
	return ( (zipStream_t *)stream )->position;
}

static long ZCALLBACK Zip_Seek( voidpf opaque, voidpf stream, ZPOS64_T offset, int origin )
{
	zipStream_t	*s = stream;
	off_t		from = 0;

	if( origin == ZLIB_FILEFUNC_SEEK_CUR )
		from = s->position;
	else if( origin == ZLIB_FILEFUNC_SEEK_END )
		from = s->size;
	else if( origin != ZLIB_FILEFUNC_SEEK_SET )
		return -1;

	from += (off_t)offset;
	if( from < 0 )
		return -1;
	s->position = from;
	return 0;
}

static int ZCALLBACK Zip_Close( voidpf opaque, voidpf stream )
{
	zipStream_t	*s = stream;
	int			result = close( s->fd );

	free( s );
	return result;
}

static int ZCALLBACK Zip_Error( voidpf opaque, voidpf stream )
{
	return ( (zipStream_t *)stream )->error;
}

unzFile Sys_OpenZip( const char *name )
{
	zlib_filefunc64_def	functions;

	functions.zopen64_file = Zip_Open;
	functions.zread_file = Zip_Read;
	functions.zwrite_file = Zip_Write;
	functions.ztell64_file = Zip_Tell;
	functions.zseek64_file = Zip_Seek;
	functions.zclose_file = Zip_Close;
	functions.zerror_file = Zip_Error;
	functions.opaque = NULL;
	return unzOpen2_64( name, &functions );
}
