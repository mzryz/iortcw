/*
===========================================================================
This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// worker.c -- runs one job at a time on another processor

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "worker.h"

struct worker_s {
	pthread_t		thread;
	pthread_mutex_t	lock;
	pthread_cond_t	changed;
	void			(*job)( void );
	int				busy;
	int				quit;
};

int Worker_NumProcessors( void )
{
#if defined( _SC_NPROC_ONLN )			// IRIX
	return (int)sysconf( _SC_NPROC_ONLN );
#elif defined( _SC_NPROCESSORS_ONLN )
	return (int)sysconf( _SC_NPROCESSORS_ONLN );
#else
	return 1;
#endif
}

static void *WorkerMain( void *arg )
{
	worker_t *w = (worker_t *)arg;

	pthread_mutex_lock( &w->lock );
	for( ;; )
	{
		while( !w->busy && !w->quit )
			pthread_cond_wait( &w->changed, &w->lock );
		if( w->quit )
			break;

		pthread_mutex_unlock( &w->lock );
		w->job();
		pthread_mutex_lock( &w->lock );

		w->busy = 0;
		pthread_cond_broadcast( &w->changed );
	}
	pthread_mutex_unlock( &w->lock );

	return NULL;
}

static int StartThread( worker_t *w, int scope )
{
	pthread_attr_t	attr;
	int				failed;

	if( pthread_attr_init( &attr ) )
		return 0;
	pthread_attr_setstacksize( &attr, 1024 * 1024 );
	failed = scope >= 0 && pthread_attr_setscope( &attr, scope );
	if( !failed )
		failed = pthread_create( &w->thread, &attr, WorkerMain, w );
	pthread_attr_destroy( &attr );

	return !failed;
}

worker_t *Worker_Create( const char *name, void (*job)( void ) )
{
	worker_t	*w;
	sigset_t	block, old;
	const char	*how = NULL;

	if( Worker_NumProcessors() < 2 )
	{
		fprintf( stderr, "%s: only one processor\n", name );
		return NULL;
	}

	w = calloc( 1, sizeof( *w ) );
	if( !w )
		return NULL;
	w->job = job;
	pthread_mutex_init( &w->lock, NULL );
	pthread_cond_init( &w->changed, NULL );

	// leave requests to quit to the main thread
	sigemptyset( &block );
	sigaddset( &block, SIGTERM );
	sigaddset( &block, SIGINT );
	sigaddset( &block, SIGHUP );
	sigaddset( &block, SIGQUIT );
	pthread_sigmask( SIG_BLOCK, &block, &old );

	// Ordinary IRIX threads take turns on however many processors the library
	// asks for.  A bound one is scheduled on its own.
#ifdef PTHREAD_SCOPE_BOUND_NP
	if( StartThread( w, PTHREAD_SCOPE_BOUND_NP ) )
		how = "bound";
#endif
#ifdef PTHREAD_SCOPE_SYSTEM
	if( !how && StartThread( w, PTHREAD_SCOPE_SYSTEM ) )
		how = "system";
#endif
	if( !how )
	{
#ifdef __sgi
		void	*self = dlopen( NULL, RTLD_LAZY );
		int		(*setConcurrency)( int );

		// not every version has it
		setConcurrency = self ? (int (*)( int ))dlsym( self, "pthread_setconcurrency" ) : NULL;
		if( setConcurrency )
			setConcurrency( 3 );
#endif
		if( StartThread( w, -1 ) )
			how = "shared";
	}

	pthread_sigmask( SIG_SETMASK, &old, NULL );

	if( !how )
	{
		fprintf( stderr, "%s: couldn't start a thread\n", name );
		pthread_cond_destroy( &w->changed );
		pthread_mutex_destroy( &w->lock );
		free( w );
		return NULL;
	}

	fprintf( stderr, "%s: running in a separate thread (%s)\n", name, how );
	return w;
}

int Worker_IsCurrent( worker_t *w )
{
	return pthread_equal( pthread_self(), w->thread );
}

void Worker_Wait( worker_t *w )
{
	// a crash inside the job ends up here through the shutdown code
	if( !w || pthread_equal( pthread_self(), w->thread ) )
		return;

	pthread_mutex_lock( &w->lock );
	while( w->busy )
		pthread_cond_wait( &w->changed, &w->lock );
	pthread_mutex_unlock( &w->lock );
}

void Worker_Run( worker_t *w )
{
	pthread_mutex_lock( &w->lock );
	while( w->busy )
		pthread_cond_wait( &w->changed, &w->lock );
	w->busy = 1;
	pthread_cond_broadcast( &w->changed );
	pthread_mutex_unlock( &w->lock );
}

void Worker_Destroy( worker_t *w )
{
	if( !w || pthread_equal( pthread_self(), w->thread ) )
		return;

	Worker_Wait( w );
	pthread_mutex_lock( &w->lock );
	w->quit = 1;
	pthread_cond_broadcast( &w->changed );
	pthread_mutex_unlock( &w->lock );
	pthread_join( w->thread, NULL );

	pthread_cond_destroy( &w->changed );
	pthread_mutex_destroy( &w->lock );
	free( w );
}
