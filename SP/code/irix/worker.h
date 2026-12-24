/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// worker.h -- runs one job at a time on another processor

typedef struct worker_s worker_t;

int			Worker_NumProcessors( void );

// returns NULL if there is only one processor, or no thread could be started
worker_t	*Worker_Create( const char *name, void (*job)( void ) );
void		Worker_Run( worker_t *worker );		// waits for the previous job first
void		Worker_Wait( worker_t *worker );	// returns once it has nothing to do
int			Worker_IsCurrent( worker_t *worker );	// called from inside its job?
void		Worker_Destroy( worker_t *worker );
