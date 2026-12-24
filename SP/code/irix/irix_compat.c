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

// irix_compat.c -- C library functions that IRIX doesn't have

#include <errno.h>
#include <stdlib.h>
#include <string.h>

extern char **environ;

int setenv( const char *name, const char *value, int overwrite );
int unsetenv( const char *name );

/*
===============
setenv
===============
*/
int setenv( const char *name, const char *value, int overwrite )
{
	size_t nameLength, valueLength;
	char *entry;

	if( !name || !*name || strchr( name, '=' ) )
	{
		errno = EINVAL;
		return -1;
	}

	if( !overwrite && getenv( name ) )
		return 0;

	nameLength = strlen( name );
	valueLength = strlen( value );
	entry = malloc( nameLength + valueLength + 2 );
	if( !entry )
		return -1;

	memcpy( entry, name, nameLength );
	entry[ nameLength ] = '=';
	memcpy( entry + nameLength + 1, value, valueLength + 1 );

	// The environment keeps pointing at this, so it can't be freed
	if( putenv( entry ) )
	{
		free( entry );
		return -1;
	}

	return 0;
}

/*
===============
unsetenv
===============
*/
int unsetenv( const char *name )
{
	size_t length;
	char **from, **to;

	if( !name || !*name || strchr( name, '=' ) )
	{
		errno = EINVAL;
		return -1;
	}

	length = strlen( name );
	for( from = to = environ; from && *from; from++ )
	{
		if( strncmp( *from, name, length ) || ( *from )[ length ] != '=' )
			*to++ = *from;
	}

	if( to )
		*to = NULL;

	return 0;
}
