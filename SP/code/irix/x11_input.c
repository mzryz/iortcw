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

// x11_input.c -- native X11 keyboard and mouse, used instead of SDL on IRIX

#include <X11/keysym.h>
#include <stdlib.h>

#include "../client/client.h"
#include "../sys/sys_local.h"
#include "x11_local.h"

#define CTRL(a) ((a)-'a'+1)
#define MAX_CONSOLE_KEYS 16

static cvar_t	*in_keyboardDebug;
static cvar_t	*in_mouse;
static cvar_t	*in_nograb;

static qboolean	inputActive;
static qboolean	mouseAvailable;
static qboolean	mouseActive;
static qboolean	haveFocus;

static Cursor	nullCursor;
static int		mouseX, mouseY;			// last known pointer position
static qboolean	warpPending;			// waiting for our own warp to be reported
static int		accelNumerator, accelDenominator, accelThreshold;

static int		in_eventTime;

/*
===============
IN_IsConsoleKey
===============
*/
static qboolean IN_IsConsoleKey( keyNum_t key, int character )
{
	typedef struct consoleKey_s
	{
		enum
		{
			QUAKE_KEY,
			CHARACTER
		} type;

		union
		{
			keyNum_t key;
			int character;
		} u;
	} consoleKey_t;

	static consoleKey_t consoleKeys[ MAX_CONSOLE_KEYS ];
	static int numConsoleKeys = 0;
	int i;

	// Only parse the variable when it changes
	if( cl_consoleKeys->modified )
	{
		char *text_p, *token;

		cl_consoleKeys->modified = qfalse;
		text_p = cl_consoleKeys->string;
		numConsoleKeys = 0;

		while( numConsoleKeys < MAX_CONSOLE_KEYS )
		{
			consoleKey_t *c = &consoleKeys[ numConsoleKeys ];
			int charCode = 0;

			token = COM_Parse( &text_p );
			if( !token[ 0 ] )
				break;

			charCode = Com_HexStrToInt( token );

			if( charCode > 0 )
			{
				c->type = CHARACTER;
				c->u.character = charCode;
			}
			else
			{
				c->type = QUAKE_KEY;
				c->u.key = Key_StringToKeynum( token );

				// 0 isn't a key
				if( c->u.key <= 0 )
					continue;
			}

			numConsoleKeys++;
		}
	}

	// If the character is the same as the key, prefer the character
	if( key == character )
		key = 0;

	for( i = 0; i < numConsoleKeys; i++ )
	{
		consoleKey_t *c = &consoleKeys[ i ];

		switch( c->type )
		{
			case QUAKE_KEY:
				if( key && c->u.key == key )
					return qtrue;
				break;

			case CHARACTER:
				if( c->u.character == character )
					return qtrue;
				break;
		}
	}

	return qfalse;
}

/*
===============
IN_TranslateKey
===============
*/
static keyNum_t IN_TranslateKey( XKeyEvent *event )
{
	// The unshifted symbol identifies the key whatever modifiers are held
	KeySym sym = XLookupKeysym( event, 0 );
	keyNum_t key = 0;

	// Always map the number row as such, even on layouts where digits are shifted
	KeySym shifted = XLookupKeysym( event, 1 );
	if( shifted >= XK_0 && shifted <= XK_9 && !( sym >= XK_0 && sym <= XK_9 ) )
		sym = shifted;

	if( sym >= XK_F1 && sym <= XK_F15 )
		key = K_F1 + ( sym - XK_F1 );
	else if( sym >= XK_A && sym <= XK_Z )
		key = 'a' + ( sym - XK_A );
	else if( sym >= XK_space && sym <= XK_asciitilde )
		key = (keyNum_t)sym;
	else if( sym >= XK_nobreakspace && sym <= XK_ydiaeresis )
		key = K_WORLD_0 + ( sym - XK_nobreakspace );
	else switch( sym )
	{
		case XK_Escape:			key = K_ESCAPE;			break;
		case XK_Return:			key = K_ENTER;			break;
		case XK_Tab:			key = K_TAB;			break;
		case XK_BackSpace:		key = K_BACKSPACE;		break;
		case XK_Delete:			key = K_DEL;			break;
		case XK_Insert:			key = K_INS;			break;
		case XK_Home:			key = K_HOME;			break;
		case XK_End:			key = K_END;			break;
		case XK_Page_Up:		key = K_PGUP;			break;
		case XK_Page_Down:		key = K_PGDN;			break;
		case XK_Left:			key = K_LEFTARROW;		break;
		case XK_Right:			key = K_RIGHTARROW;		break;
		case XK_Up:				key = K_UPARROW;		break;
		case XK_Down:			key = K_DOWNARROW;		break;
		case XK_Pause:			key = K_PAUSE;			break;

		case XK_Shift_L:
		case XK_Shift_R:		key = K_SHIFT;			break;
		case XK_Control_L:
		case XK_Control_R:		key = K_CTRL;			break;
		case XK_Meta_L:
		case XK_Meta_R:
		case XK_Alt_L:
		case XK_Alt_R:			key = K_ALT;			break;
		case XK_Super_L:
		case XK_Super_R:		key = K_SUPER;			break;
		case XK_Mode_switch:	key = K_MODE;			break;
		case XK_Caps_Lock:		key = K_CAPSLOCK;		break;
		case XK_Num_Lock:		key = K_KP_NUMLOCK;		break;
		case XK_Scroll_Lock:	key = K_SCROLLOCK;		break;
		case XK_Print:			key = K_PRINT;			break;
		case XK_Menu:			key = K_MENU;			break;
		case XK_Help:			key = K_HELP;			break;
		case XK_Undo:			key = K_UNDO;			break;

		case XK_KP_Enter:		key = K_KP_ENTER;		break;
		case XK_KP_Home:
		case XK_KP_7:			key = K_KP_HOME;		break;
		case XK_KP_Up:
		case XK_KP_8:			key = K_KP_UPARROW;		break;
		case XK_KP_Page_Up:
		case XK_KP_9:			key = K_KP_PGUP;		break;
		case XK_KP_Left:
		case XK_KP_4:			key = K_KP_LEFTARROW;	break;
		case XK_KP_Begin:
		case XK_KP_5:			key = K_KP_5;			break;
		case XK_KP_Right:
		case XK_KP_6:			key = K_KP_RIGHTARROW;	break;
		case XK_KP_End:
		case XK_KP_1:			key = K_KP_END;			break;
		case XK_KP_Down:
		case XK_KP_2:			key = K_KP_DOWNARROW;	break;
		case XK_KP_Page_Down:
		case XK_KP_3:			key = K_KP_PGDN;		break;
		case XK_KP_Insert:
		case XK_KP_0:			key = K_KP_INS;			break;
		case XK_KP_Delete:
		case XK_KP_Decimal:		key = K_KP_DEL;			break;
		case XK_KP_Divide:		key = K_KP_SLASH;		break;
		case XK_KP_Multiply:	key = K_KP_STAR;		break;
		case XK_KP_Subtract:	key = K_KP_MINUS;		break;
		case XK_KP_Add:			key = K_KP_PLUS;		break;
		case XK_KP_Equal:		key = K_KP_EQUALS;		break;
		default:				break;
	}

	if( in_keyboardDebug->integer )
	{
		Com_Printf( "%s keycode 0x%02x keysym 0x%04x Q:0x%02x(%s)\n",
			event->type == KeyPress ? "+" : " ", event->keycode, (unsigned int)sym,
			key, Key_KeynumToString( key, qfalse ) );
	}

	// Console keys can't be bound or generate characters
	if( IN_IsConsoleKey( key, 0 ) )
		key = K_CONSOLE;

	return key;
}

/*
===============
IN_IsRepeat

X reports a held key as release/press pairs carrying the same timestamp.
Returns qtrue if this release is the first half of such a pair.
===============
*/
static qboolean IN_IsRepeat( XEvent *release )
{
	XEvent next;

	if( !XEventsQueued( x11.dpy, QueuedAfterReading ) )
		return qfalse;

	XPeekEvent( x11.dpy, &next );

	return next.type == KeyPress &&
		next.xkey.keycode == release->xkey.keycode &&
		next.xkey.time - release->xkey.time < 2;
}

/*
===============
IN_WarpToCenter
===============
*/
static void IN_WarpToCenter( void )
{
	XWarpPointer( x11.dpy, None, x11.win, 0, 0, 0, 0, x11.width / 2, x11.height / 2 );
	warpPending = qtrue;
}

/*
===============
IN_ActivateMouse
===============
*/
static void IN_ActivateMouse( void )
{
	XEvent dummy;

	if( !mouseAvailable || mouseActive )
		return;

	if( XGrabPointer( x11.dpy, x11.win, False,
			ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
			GrabModeAsync, GrabModeAsync, x11.win, nullCursor, CurrentTime ) != GrabSuccess )
		return;		// not viewable yet, or something else has it; try again next frame

	// The game applies its own acceleration
	XGetPointerControl( x11.dpy, &accelNumerator, &accelDenominator, &accelThreshold );
	XChangePointerControl( x11.dpy, True, True, 1, 1, 0 );

	// Start from a known position and forget how the pointer got there
	XWarpPointer( x11.dpy, None, x11.win, 0, 0, 0, 0, x11.width / 2, x11.height / 2 );
	XSync( x11.dpy, False );
	while( XCheckTypedWindowEvent( x11.dpy, x11.win, MotionNotify, &dummy ) )
		;

	mouseX = x11.width / 2;
	mouseY = x11.height / 2;
	warpPending = qfalse;
	mouseActive = qtrue;
}

/*
===============
IN_DeactivateMouse
===============
*/
static void IN_DeactivateMouse( void )
{
	if( !mouseActive )
		return;

	XChangePointerControl( x11.dpy, True, True, accelNumerator, accelDenominator, accelThreshold );
	XUngrabPointer( x11.dpy, CurrentTime );
	XFlush( x11.dpy );

	mouseActive = qfalse;
}

/*
===============
IN_MouseMove
===============
*/
static void IN_MouseMove( int x, int y )
{
	int centerX = x11.width / 2;
	int centerY = x11.height / 2;
	int dx, dy;

	if( !mouseActive )
		return;

	if( warpPending && x == centerX && y == centerY )
	{
		// Our own doing, not the player's
		mouseX = x;
		mouseY = y;
		warpPending = qfalse;
		return;
	}

	dx = x - mouseX;
	dy = y - mouseY;
	mouseX = x;
	mouseY = y;

	if( dx || dy )
		Com_QueueEvent( in_eventTime, SE_MOUSE, dx, dy, 0, NULL );

	// Keep clear of the edges, but only warp when it's really necessary
	if( !warpPending && ( abs( x - centerX ) > x11.width / 4 || abs( y - centerY ) > x11.height / 4 ) )
		IN_WarpToCenter();
}

/*
===============
IN_KeyDown
===============
*/
static void IN_KeyDown( XKeyEvent *event, qboolean repeat )
{
	unsigned char text[ 16 ];
	KeySym sym;
	keyNum_t key;
	int i, length;

	if( repeat && Key_GetCatcher() == 0 )
		return;

	key = IN_TranslateKey( event );
	if( key )
		Com_QueueEvent( in_eventTime, SE_KEY, key, qtrue, 0, NULL );

	if( key == K_CONSOLE )
		return;

	if( key == K_BACKSPACE )
	{
		Com_QueueEvent( in_eventTime, SE_CHAR, CTRL( 'h' ), 0, 0, NULL );
		return;
	}

	if( ( event->state & ControlMask ) && key >= 'a' && key <= 'z' )
	{
		Com_QueueEvent( in_eventTime, SE_CHAR, CTRL( key ), 0, 0, NULL );
		return;
	}

	// XLookupString yields ISO 8859-1, which matches Unicode in this range
	length = XLookupString( event, (char *)text, sizeof( text ), &sym, NULL );
	for( i = 0; i < length; i++ )
	{
		if( text[ i ] < ' ' || text[ i ] == 127 )
			continue;

		if( IN_IsConsoleKey( 0, text[ i ] ) )
		{
			Com_QueueEvent( in_eventTime, SE_KEY, K_CONSOLE, qtrue, 0, NULL );
			Com_QueueEvent( in_eventTime, SE_KEY, K_CONSOLE, qfalse, 0, NULL );
		}
		else
			Com_QueueEvent( in_eventTime, SE_CHAR, text[ i ], 0, 0, NULL );
	}
}

/*
===============
IN_Button
===============
*/
static void IN_Button( unsigned int button, qboolean down )
{
	int key;

	switch( button )
	{
		case 1:		key = K_MOUSE1;		break;
		case 2:		key = K_MOUSE3;		break;
		case 3:		key = K_MOUSE2;		break;
		case 4:		key = K_MWHEELUP;	break;
		case 5:		key = K_MWHEELDOWN;	break;
		case 6:
		case 7:		return;				// horizontal scrolling
		case 8:		key = K_MOUSE4;		break;
		case 9:		key = K_MOUSE5;		break;
		default:	key = K_AUX1 + ( button - 10 ) % 16; break;
	}

	Com_QueueEvent( in_eventTime, SE_KEY, key, down, 0, NULL );
}

/*
===============
IN_ProcessEvents
===============
*/
static void IN_ProcessEvents( void )
{
	XEvent event;
	qboolean repeat = qfalse;
	keyNum_t key;

	while( XPending( x11.dpy ) )
	{
		XNextEvent( x11.dpy, &event );

		switch( event.type )
		{
			case KeyPress:
				IN_KeyDown( &event.xkey, repeat );
				repeat = qfalse;
				break;

			case KeyRelease:
				repeat = IN_IsRepeat( &event );
				if( !repeat && ( key = IN_TranslateKey( &event.xkey ) ) )
					Com_QueueEvent( in_eventTime, SE_KEY, key, qfalse, 0, NULL );
				break;

			case MotionNotify:
				IN_MouseMove( event.xmotion.x, event.xmotion.y );
				break;

			case ButtonPress:
			case ButtonRelease:
				IN_Button( event.xbutton.button, event.type == ButtonPress );
				break;

			case FocusIn:
			case FocusOut:
				// Grabs also generate focus events, which don't mean anything here
				if( event.xfocus.mode == NotifyGrab || event.xfocus.mode == NotifyUngrab ||
					event.xfocus.detail == NotifyPointer )
					break;

				haveFocus = event.type == FocusIn;
				Cvar_SetValue( "com_unfocused", !haveFocus );

				// We won't see the releases of anything held at this point
				if( !haveFocus )
					Key_ClearStates();
				break;

			case MapNotify:
			case UnmapNotify:
				if( event.xany.window == x11.win )
					Cvar_SetValue( "com_minimized", event.type == UnmapNotify );
				break;

			case ClientMessage:
				if( (Atom)event.xclient.data.l[ 0 ] == x11.wmDeleteWindow )
				{
					Cbuf_ExecuteText( EXEC_NOW, "quit Closed window\n" );
					return;
				}
				break;

			case MappingNotify:
				XRefreshKeyboardMapping( &event.xmapping );
				break;

			default:
				break;
		}
	}
}

/*
===============
IN_Frame
===============
*/
void IN_Frame( void )
{
	qboolean loading;

	if( !inputActive )
		return;

	// If not DISCONNECTED (main menu) or ACTIVE (in game), we're loading
	loading = ( clc.state != CA_DISCONNECTED && clc.state != CA_ACTIVE );

	if( !haveFocus )
		IN_DeactivateMouse();
	else if( !x11.fullscreen &&
		( loading || in_nograb->integer || ( Key_GetCatcher() & KEYCATCH_CONSOLE ) ) )
		IN_DeactivateMouse();
	else
		IN_ActivateMouse();

	IN_ProcessEvents();

	// Set event time for next frame to earliest possible time an event could happen
	in_eventTime = Sys_Milliseconds();
}

/*
===============
IN_CreateNullCursor
===============
*/
static Cursor IN_CreateNullCursor( void )
{
	static char bits[ 1 ] = { 0 };
	Pixmap pixmap = XCreateBitmapFromData( x11.dpy, x11.win, bits, 1, 1 );
	XColor black;
	Cursor cursor;

	Com_Memset( &black, 0, sizeof( black ) );
	cursor = XCreatePixmapCursor( x11.dpy, pixmap, pixmap, &black, &black, 0, 0 );
	XFreePixmap( x11.dpy, pixmap );

	return cursor;
}

/*
===============
IN_Init
===============
*/
void IN_Init( void *windowData )
{
	Window focus;
	int revert;

	if( !x11.win )
	{
		Com_Error( ERR_FATAL, "IN_Init called before the window was created" );
		return;
	}

	Com_DPrintf( "\n------- Input Initialization -------\n" );

	in_keyboardDebug = Cvar_Get( "in_keyboardDebug", "0", CVAR_ARCHIVE );
	in_mouse = Cvar_Get( "in_mouse", "1", CVAR_ARCHIVE );
	in_nograb = Cvar_Get( "in_nograb", "0", CVAR_ARCHIVE );

	mouseAvailable = ( in_mouse->integer != 0 );
	mouseActive = qfalse;
	nullCursor = IN_CreateNullCursor();

	XGetInputFocus( x11.dpy, &focus, &revert );
	haveFocus = ( focus == x11.win );
	Cvar_SetValue( "com_unfocused", !haveFocus );
	Cvar_SetValue( "com_minimized", 0 );

	inputActive = qtrue;

	Com_DPrintf( "------------------------------------\n" );
}

/*
===============
IN_Shutdown
===============
*/
void IN_Shutdown( void )
{
	if( !inputActive )
		return;

	IN_DeactivateMouse();
	XFreeCursor( x11.dpy, nullCursor );
	nullCursor = None;
	mouseAvailable = qfalse;
	inputActive = qfalse;
}

/*
===============
IN_Restart
===============
*/
void IN_Restart( void )
{
	if( !x11.win )
	{
		Com_Printf( "in_restart: Cannot restart input while video is shutdown\n" );
		return;
	}

	IN_Shutdown();
	IN_Init( &x11 );
}
