/*
===========================================================================
cl_demoline.c -- draw the path a demo's recording player took, live in-game

	demo_showline <demo>   load a demo's path and draw it (run again with the
	                       same demo to unload just that one); several can be
	                       shown at once
	demo_showline 0        (or "") remove every line
	demo_showline          list the loaded lines
	demo_clearlines        remove every line

The demo is decoded off to the side: its messages are read from the file and
walked with the regular MSG_* readers, but nothing here touches cl / clc, so
the game that is running is not disturbed. Only what is needed to stay in step
with the bitstream is read -- gamestate (for the map name), the playerstate of
every snapshot (origin + velocity), and the packet entities, which are decoded
and thrown away.
===========================================================================
*/

#include "client.h"

#define DL_MAX_LINES		16
#define DL_MIN_STEP			4.0f	// drop samples closer than this to the previous kept one
#define DL_JUMP_DIST		1024.0f	// a bigger hop between two snapshots is a teleport/respawn
#define DL_BATCH_QUADS		512
#define DL_MAX_QUADS		6000	// per frame, all lines together (renderer holds 8192 polys)
#define DL_TELEPORT_BIT		0x00000004	// EF_TELEPORT_BIT (bg_public.h)
#define DL_PM_FREEZE		4		// pm_type >= this: frozen / intermission, not a run

typedef struct {
	vec3_t	pos;
	float	speed;		// horizontal units per second
	byte	brk;		// starts a new strip: do not join to the previous point
} dlPoint_t;

typedef struct {
	char		name[MAX_OSPATH];	// as typed, for toggling
	char		file[MAX_OSPATH];	// resolved path
	dlPoint_t	*pts;
	int			num;
	float		maxSpeed;
	int			colorIndex;
} demoLine_t;

static demoLine_t	lines[DL_MAX_LINES];
static int			numLines;
static int			colorCounter;
static char			linesMap[MAX_QPATH];	// map the loaded lines belong to

static cvar_t *demo_lineGradient;
static cvar_t *demo_lineColor;
static cvar_t *demo_lineWidth;
static cvar_t *demo_lineAlpha;
static cvar_t *demo_lineXray;
static cvar_t *demo_lineOffset;
static cvar_t *demo_lineSpeedMax;
static cvar_t *demo_lineDistance;

static qhandle_t	shaderDepth;	// hidden by walls
static qhandle_t	shaderXray;		// through walls

// one colour per line when the gradient is off and demo_lineColor is not set
static const byte palette[][3] = {
	{ 255, 255, 255 }, { 255, 220, 0 }, { 0, 255, 255 }, { 255, 0, 255 },
	{ 0, 255, 0 }, { 255, 128, 0 }, { 80, 140, 255 }, { 255, 60, 60 },
};

/*
=============================================================================
loading
=============================================================================
*/

static void DL_FreeLine( int i ) {
	if ( lines[i].pts ) {
		free( lines[i].pts );
	}
	if ( i < numLines - 1 ) {
		memmove( &lines[i], &lines[i + 1], ( numLines - 1 - i ) * sizeof( lines[0] ) );
	}
	numLines--;
	Com_Memset( &lines[numLines], 0, sizeof( lines[0] ) );
}

static void DL_ClearAll( void ) {
	while ( numLines > 0 ) {
		DL_FreeLine( numLines - 1 );
	}
	colorCounter = 0;
}

static const char *DL_CurrentMap( void ) {
	const char *info = cl.gameState.stringData + cl.gameState.stringOffsets[ CS_SERVERINFO ];
	return Info_ValueForKey( info, "mapname" );
}

// open demos/<arg>, trying every known demo extension when none was given
static fileHandle_t DL_OpenDemo( const char *arg, char *name, int nameLen, int *length ) {
	fileHandle_t f = FS_INVALID_HANDLE;
	const char *ext;
	int i;

	*length = 0;
	ext = strrchr( arg, '.' );
	if ( ext && !Q_stricmpn( ext + 1, DEMOEXT, (int)strlen( DEMOEXT ) ) ) {
		Com_sprintf( name, nameLen, "demos/%s", arg );
		FS_BypassPure();
		*length = FS_FOpenFileRead( name, &f, qtrue );
		FS_RestorePure();
		return f;
	}

	for ( i = 0; demo_protocols[i]; i++ ) {
		Com_sprintf( name, nameLen, "demos/%s.%s%d", arg, DEMOEXT, demo_protocols[i] );
		FS_BypassPure();
		*length = FS_FOpenFileRead( name, &f, qtrue );
		FS_RestorePure();
		if ( f != FS_INVALID_HANDLE ) {
			return f;
		}
	}
	return FS_INVALID_HANDLE;
}

typedef struct {
	qboolean		valid;
	int				messageNum;
	playerState_t	ps;
} dlSnap_t;

typedef struct {
	dlSnap_t	snaps[PACKET_BACKUP];
	char		mapname[MAX_QPATH];
	qboolean	gotGamestate;
	qboolean	stop;			// second gamestate (map change) or unreadable data

	dlPoint_t	*pts;
	int			num, max;
	float		maxSpeed;

	qboolean	havePrev;		// a previous usable snapshot exists
	int			prevEFlags;
	vec3_t		prevPos;		// previous snapshot origin (kept or not)
	vec3_t		lastKept;
	qboolean	pendingBreak;
} dlParse_t;

static qboolean DL_AddPoint( dlParse_t *p, const playerState_t *ps ) {
	dlPoint_t *pt;
	qboolean brk = p->pendingBreak;
	float speed;

	if ( p->havePrev ) {
		if ( ( ps->eFlags ^ p->prevEFlags ) & DL_TELEPORT_BIT ) {
			brk = qtrue;
		} else if ( Distance( ps->origin, p->prevPos ) > DL_JUMP_DIST ) {
			brk = qtrue;
		}
	} else {
		brk = qtrue;
	}

	p->havePrev = qtrue;
	p->prevEFlags = ps->eFlags;
	VectorCopy( ps->origin, p->prevPos );

	// standing still / barely moved: nothing new to draw
	if ( !brk && p->num > 0 && Distance( ps->origin, p->lastKept ) < DL_MIN_STEP ) {
		return qtrue;
	}

	if ( p->num == p->max ) {
		dlPoint_t *n;
		p->max = p->max ? p->max * 2 : 4096;
		n = realloc( p->pts, p->max * sizeof( *p->pts ) );
		if ( !n ) {
			return qfalse;
		}
		p->pts = n;
	}

	speed = sqrt( ps->velocity[0] * ps->velocity[0] + ps->velocity[1] * ps->velocity[1] );

	pt = &p->pts[ p->num++ ];
	VectorCopy( ps->origin, pt->pos );
	pt->speed = speed;
	pt->brk = brk;

	if ( speed > p->maxSpeed ) {
		p->maxSpeed = speed;
	}
	VectorCopy( ps->origin, p->lastKept );
	p->pendingBreak = qfalse;
	return qtrue;
}

static void DL_ParseGamestate( dlParse_t *p, msg_t *msg ) {
	entityState_t nullstate, tmp;
	int cmd, i;
	const char *s;

	if ( p->gotGamestate ) {
		// the server changed map while recording; what follows is another level
		p->stop = qtrue;
		return;
	}
	p->gotGamestate = qtrue;

	Com_Memset( &nullstate, 0, sizeof( nullstate ) );

	MSG_ReadLong( msg ); // server command sequence

	while ( 1 ) {
		if ( msg->readcount > msg->cursize ) {
			p->stop = qtrue;
			return;
		}
		cmd = MSG_ReadByte( msg );
		if ( cmd == svc_EOF ) {
			break;
		}
		if ( cmd == svc_configstring ) {
			i = MSG_ReadShort( msg );
			s = MSG_ReadBigString( msg );
			if ( i == CS_SERVERINFO ) {
				Q_strncpyz( p->mapname, Info_ValueForKey( s, "mapname" ), sizeof( p->mapname ) );
			}
		} else if ( cmd == svc_baseline ) {
			i = MSG_ReadEntitynum( msg );
			if ( i < 0 || i >= MAX_GENTITIES ) {
				p->stop = qtrue;
				return;
			}
			MSG_ReadDeltaEntity( msg, &nullstate, &tmp, i );
		} else {
			p->stop = qtrue;
			return;
		}
	}

	MSG_ReadLong( msg ); // clientNum
	MSG_ReadLong( msg ); // checksumFeed
}

static void DL_ParseSnapshot( dlParse_t *p, msg_t *msg, int messageNum ) {
	entityState_t nullstate, tmp;
	byte areamask[MAX_MAP_AREA_BYTES];
	dlSnap_t *snap, *old;
	playerState_t ps;
	int deltaNum, areabytes, newnum;
	qboolean valid;

	MSG_ReadLong( msg ); // serverTime
	deltaNum = MSG_ReadByte( msg );
	MSG_ReadByte( msg ); // snapFlags

	old = NULL;
	if ( !deltaNum ) {
		valid = qtrue; // uncompressed frame
	} else {
		deltaNum = messageNum - deltaNum;
		old = &p->snaps[ deltaNum & PACKET_MASK ];
		valid = ( old->valid && old->messageNum == deltaNum );
		if ( !valid ) {
			old = NULL;
		}
	}

	areabytes = MSG_ReadByte( msg );
	if ( areabytes > (int)sizeof( areamask ) ) {
		p->stop = qtrue;
		return;
	}
	MSG_ReadData( msg, areamask, areabytes );

	MSG_ReadDeltaPlayerstate( msg, old ? &old->ps : NULL, &ps );

	// packet entities: the bits read do not depend on the state deltaed from,
	// so they can be decoded against nothing and discarded
	Com_Memset( &nullstate, 0, sizeof( nullstate ) );
	while ( 1 ) {
		if ( msg->readcount > msg->cursize ) {
			p->stop = qtrue;
			return;
		}
		newnum = MSG_ReadEntitynum( msg );
		if ( newnum < 0 || newnum >= MAX_GENTITIES ) {
			p->stop = qtrue;
			return;
		}
		if ( newnum == MAX_GENTITIES - 1 ) {
			break;
		}
		MSG_ReadDeltaEntity( msg, &nullstate, &tmp, newnum );
	}

	snap = &p->snaps[ messageNum & PACKET_MASK ];
	snap->valid = valid;
	snap->messageNum = messageNum;
	snap->ps = ps;

	if ( !valid ) {
		p->pendingBreak = qtrue;
		return;
	}

	if ( ps.pm_type >= DL_PM_FREEZE ) {
		p->pendingBreak = qtrue; // intermission etc: not part of the path
		return;
	}

	if ( !DL_AddPoint( p, &ps ) ) {
		p->stop = qtrue;
	}
}

static void DL_ParseMessage( dlParse_t *p, msg_t *msg, int messageNum ) {
	int cmd;

	MSG_Bitstream( msg );
	MSG_ReadLong( msg ); // reliable acknowledge

	while ( !p->stop ) {
		if ( msg->readcount > msg->cursize ) {
			return;
		}
		cmd = MSG_ReadByte( msg );
		switch ( cmd ) {
		case svc_EOF:
			return;
		case svc_nop:
			break;
		case svc_serverCommand:
			MSG_ReadLong( msg );
			MSG_ReadString( msg );
			break;
		case svc_gamestate:
			DL_ParseGamestate( p, msg );
			break;
		case svc_snapshot:
			DL_ParseSnapshot( p, msg, messageNum );
			break;
		default:
			// download / voip / garbage: nothing more of use in this message
			return;
		}
	}
}

// returns qfalse (with p->pts freed) when nothing usable came out
static qboolean DL_ReadDemo( fileHandle_t f, dlParse_t *p ) {
	static byte bufData[ MAX_MSGLEN_BUF ];
	msg_t buf;
	int seq, len;

	Com_Memset( p, 0, sizeof( *p ) );

	while ( !p->stop ) {
		if ( FS_Read( &seq, 4, f ) != 4 ) {
			break;
		}
		seq = LittleLong( seq );

		MSG_Init( &buf, bufData, MAX_MSGLEN );
		if ( FS_Read( &len, 4, f ) != 4 ) {
			break;
		}
		len = LittleLong( len );
		if ( len < 0 || len > buf.maxsize ) {
			break; // -1 marks the end of a demo
		}
		if ( FS_Read( buf.data, len, f ) != len ) {
			break; // truncated
		}
		buf.cursize = len;
		buf.readcount = 0;

		DL_ParseMessage( p, &buf, seq );
	}

	if ( p->num < 2 ) {
		if ( p->pts ) {
			free( p->pts );
			p->pts = NULL;
		}
		return qfalse;
	}
	return qtrue;
}

/*
=============================================================================
commands
=============================================================================
*/

static void DL_List( void ) {
	int i;
	if ( !numLines ) {
		Com_Printf( "No demo lines loaded.\n" );
		return;
	}
	for ( i = 0; i < numLines; i++ ) {
		Com_Printf( "%2i: %s  (%i points, top speed %i ups)\n", i + 1, lines[i].file, lines[i].num, (int)lines[i].maxSpeed );
	}
}

static void DemoLine_Show_f( void ) {
	char name[MAX_OSPATH], arg[MAX_OSPATH];
	static dlParse_t parse;
	const char *curMap;
	fileHandle_t f;
	demoLine_t *line;
	int i, length;

	if ( Cmd_Argc() < 2 ) {
		Com_Printf( "Usage: demo_showline <demo>   (same demo again: unload it; 0 or \"\": unload all)\n" );
		DL_List();
		return;
	}

	Q_strncpyz( arg, Cmd_Argv( 1 ), sizeof( arg ) );

	if ( !arg[0] || !strcmp( arg, "0" ) ) {
		DL_ClearAll();
		return;
	}

	// a demo name may be given with or without the leading demos/
	if ( !Q_stricmpn( arg, "demos/", 6 ) || !Q_stricmpn( arg, "demos\\", 6 ) ) {
		memmove( arg, arg + 6, strlen( arg + 6 ) + 1 );
	}

	if ( cls.state != CA_ACTIVE ) {
		Com_Printf( "demo_showline: load a map first.\n" );
		return;
	}

	f = DL_OpenDemo( arg, name, sizeof( name ), &length );
	if ( f == FS_INVALID_HANDLE ) {
		Com_Printf( S_COLOR_YELLOW "demo_showline: couldn't open demos/%s\n", arg );
		return;
	}

	// already shown: this call unloads it
	for ( i = 0; i < numLines; i++ ) {
		if ( !Q_stricmp( lines[i].file, name ) ) {
			FS_FCloseFile( f );
			DL_FreeLine( i );
			Com_Printf( "Removed line %s\n", name );
			return;
		}
	}

	if ( numLines >= DL_MAX_LINES ) {
		FS_FCloseFile( f );
		Com_Printf( S_COLOR_YELLOW "demo_showline: %i lines are loaded already, unload one first.\n", DL_MAX_LINES );
		return;
	}

	i = DL_ReadDemo( f, &parse );
	FS_FCloseFile( f );

	curMap = DL_CurrentMap();
	if ( !parse.gotGamestate ) {
		Com_Printf( S_COLOR_YELLOW "demo_showline: %s is not a readable demo.\n", name );
		if ( parse.pts ) free( parse.pts );
		return;
	}
	if ( Q_stricmp( parse.mapname, curMap ) ) {
		Com_Printf( S_COLOR_YELLOW "demo_showline: %s was recorded on %s, the current map is %s.\n", name, parse.mapname, curMap );
		if ( parse.pts ) free( parse.pts );
		return;
	}
	if ( !i ) {
		Com_Printf( S_COLOR_YELLOW "demo_showline: no movement found in %s.\n", name );
		return;
	}

	// lines left over from another map are of no use any more
	if ( Q_stricmp( linesMap, curMap ) ) {
		DL_ClearAll();
		Q_strncpyz( linesMap, curMap, sizeof( linesMap ) );
	}

	line = &lines[ numLines++ ];
	Q_strncpyz( line->name, arg, sizeof( line->name ) );
	Q_strncpyz( line->file, name, sizeof( line->file ) );
	line->pts = parse.pts;
	line->num = parse.num;
	line->maxSpeed = parse.maxSpeed;
	line->colorIndex = colorCounter++;

	Com_Printf( "Showing line %s  (%i points, top speed %i ups)\n", name, line->num, (int)line->maxSpeed );
}

static void DemoLine_Clear_f( void ) {
	DL_ClearAll();
}

/*
=============================================================================
drawing
=============================================================================
*/

// slow = blue, through cyan / green / yellow, to fast = red
static void DL_SpeedColor( float t, byte *rgb ) {
	float r, g, b;

	if ( t < 0.0f ) t = 0.0f;
	if ( t > 1.0f ) t = 1.0f;
	t *= 4.0f;

	if ( t < 1.0f )      { r = 0.0f;     g = t;          b = 1.0f; }
	else if ( t < 2.0f ) { r = 0.0f;     g = 1.0f;       b = 2.0f - t; }
	else if ( t < 3.0f ) { r = t - 2.0f; g = 1.0f;       b = 0.0f; }
	else                 { r = 1.0f;     g = 4.0f - t;   b = 0.0f; }

	rgb[0] = (byte)( r * 255.0f );
	rgb[1] = (byte)( g * 255.0f );
	rgb[2] = (byte)( b * 255.0f );
}

// demo_lineColor: "RRGGBB" hex, anything else means one palette colour per line
static qboolean DL_ParseColor( const char *s, byte *rgb ) {
	int i, v[6];

	if ( *s == '#' ) s++;
	if ( strlen( s ) != 6 ) {
		return qfalse;
	}
	for ( i = 0; i < 6; i++ ) {
		char c = s[i];
		if ( c >= '0' && c <= '9' ) v[i] = c - '0';
		else if ( c >= 'a' && c <= 'f' ) v[i] = c - 'a' + 10;
		else if ( c >= 'A' && c <= 'F' ) v[i] = c - 'A' + 10;
		else return qfalse;
	}
	rgb[0] = v[0] * 16 + v[1];
	rgb[1] = v[2] * 16 + v[3];
	rgb[2] = v[4] * 16 + v[5];
	return qtrue;
}

void DemoLine_Render( const refdef_t *fd ) {
	static polyVert_t verts[ DL_BATCH_QUADS * 4 ];
	int batched = 0, total = 0;
	qhandle_t shader;
	qboolean gradient, fixedColor;
	byte fixedRGB[3], alpha;
	float halfWidth, zofs, maxDist, speedMax;
	int l, i;

	if ( !numLines || ( fd->rdflags & RDF_NOWORLDMODEL ) ) {
		return;
	}

	shader = demo_lineXray->integer ? shaderXray : shaderDepth;
	if ( !shader ) {
		shader = shaderXray;
	}

	gradient = demo_lineGradient->integer ? qtrue : qfalse;
	fixedColor = DL_ParseColor( demo_lineColor->string, fixedRGB );
	halfWidth = demo_lineWidth->value * 0.5f;
	if ( halfWidth < 0.1f ) halfWidth = 0.1f;
	zofs = demo_lineOffset->value;
	maxDist = demo_lineDistance->value;
	i = (int)( demo_lineAlpha->value * 255.0f );
	alpha = (byte)( i < 0 ? 0 : i > 255 ? 255 : i );

	// one scale for all lines, so they can be compared against each other
	speedMax = demo_lineSpeedMax->value;
	if ( speedMax <= 0.0f ) {
		for ( l = 0; l < numLines; l++ ) {
			if ( lines[l].maxSpeed > speedMax ) speedMax = lines[l].maxSpeed;
		}
	}
	if ( speedMax < 1.0f ) speedMax = 1.0f;

	for ( l = 0; l < numLines; l++ ) {
		const demoLine_t *line = &lines[l];
		const byte *lineRGB = fixedColor ? fixedRGB : palette[ line->colorIndex % ARRAY_LEN( palette ) ];

		i = 0;
		while ( i < line->num - 1 ) {
			const dlPoint_t *a = &line->pts[i], *b;
			vec3_t pa, pb, dir, toView, side;
			byte rgbA[3], rgbB[3];
			polyVert_t *v;
			float dist, da, db;
			int step, j, k;

			VectorCopy( a->pos, pa );
			pa[2] += zofs;
			VectorSubtract( pa, fd->vieworg, toView );
			dist = VectorLength( toView );

			// far away: join several samples into one segment
			step = 1;
			if ( dist > 1024.0f ) {
				step = (int)( dist / 512.0f );
				if ( step > 16 ) step = 16;
			}
			for ( j = i + 1, k = 1; k < step && j < line->num - 1 && !line->pts[j].brk && !line->pts[j + 1].brk; j++, k++ )
				;
			b = &line->pts[j];
			i = j;

			if ( b->brk ) {
				continue; // b starts a new strip
			}
			if ( maxDist > 0.0f && dist > maxDist ) {
				continue;
			}

			VectorCopy( b->pos, pb );
			pb[2] += zofs;

			// both ends behind the view plane
			da = DotProduct( toView, fd->viewaxis[0] );
			VectorSubtract( pb, fd->vieworg, dir );
			db = DotProduct( dir, fd->viewaxis[0] );
			if ( da < 0.0f && db < 0.0f ) {
				continue;
			}

			// a quad along the segment, turned to face the viewer
			VectorSubtract( pb, pa, dir );
			CrossProduct( dir, toView, side );
			if ( VectorNormalize( side ) < 0.001f ) {
				continue; // looking straight down the segment
			}
			VectorScale( side, halfWidth, side );

			if ( gradient ) {
				DL_SpeedColor( a->speed / speedMax, rgbA );
				DL_SpeedColor( b->speed / speedMax, rgbB );
			} else {
				rgbA[0] = rgbB[0] = lineRGB[0];
				rgbA[1] = rgbB[1] = lineRGB[1];
				rgbA[2] = rgbB[2] = lineRGB[2];
			}

			v = &verts[ batched * 4 ];
			VectorAdd( pa, side, v[0].xyz );
			VectorAdd( pb, side, v[1].xyz );
			VectorSubtract( pb, side, v[2].xyz );
			VectorSubtract( pa, side, v[3].xyz );
			v[0].st[0] = 0; v[0].st[1] = 0;
			v[1].st[0] = 1; v[1].st[1] = 0;
			v[2].st[0] = 1; v[2].st[1] = 1;
			v[3].st[0] = 0; v[3].st[1] = 1;
			v[0].modulate.rgba[0] = v[3].modulate.rgba[0] = rgbA[0];
			v[0].modulate.rgba[1] = v[3].modulate.rgba[1] = rgbA[1];
			v[0].modulate.rgba[2] = v[3].modulate.rgba[2] = rgbA[2];
			v[1].modulate.rgba[0] = v[2].modulate.rgba[0] = rgbB[0];
			v[1].modulate.rgba[1] = v[2].modulate.rgba[1] = rgbB[1];
			v[1].modulate.rgba[2] = v[2].modulate.rgba[2] = rgbB[2];
			v[0].modulate.rgba[3] = v[1].modulate.rgba[3] = v[2].modulate.rgba[3] = v[3].modulate.rgba[3] = alpha;

			if ( ++batched == DL_BATCH_QUADS ) {
				re.AddPolyToScene( shader, 4, verts, batched );
				batched = 0;
			}
			if ( ++total >= DL_MAX_QUADS ) {
				goto done;
			}
		}
	}

done:
	if ( batched ) {
		re.AddPolyToScene( shader, 4, verts, batched );
	}
}

/*
=============================================================================
setup
=============================================================================
*/

// a map (or the renderer) was just loaded
void DemoLine_MapLoaded( void ) {
	// "demoLine" is built into the renderers; "*white" as a 2D shader ignores depth
	shaderDepth = re.RegisterShader( "demoLine" );
	shaderXray = re.RegisterShader( "*white" );

	if ( numLines && Q_stricmp( linesMap, DL_CurrentMap() ) ) {
		DL_ClearAll();
	}
}

void DemoLine_Init( void ) {
	demo_lineGradient = Cvar_Get( "demo_lineGradient", "1", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( demo_lineGradient, "Colour demo_showline lines by speed (blue = slow, red = fast). 0: one colour per line." );
	demo_lineColor = Cvar_Get( "demo_lineColor", "", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( demo_lineColor, "Colour of demo_showline lines when demo_lineGradient is 0, as RRGGBB hex. Empty: a different colour for each line." );
	demo_lineWidth = Cvar_Get( "demo_lineWidth", "2", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( demo_lineWidth, "Width of demo_showline lines, in game units." );
	demo_lineAlpha = Cvar_Get( "demo_lineAlpha", "0.8", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( demo_lineAlpha, "Opacity of demo_showline lines, 0 to 1." );
	demo_lineXray = Cvar_Get( "demo_lineXray", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( demo_lineXray, "Draw demo_showline lines through walls." );
	demo_lineOffset = Cvar_Get( "demo_lineOffset", "-20", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( demo_lineOffset, "Height of demo_showline lines relative to the player origin. -24 is the feet, 0 the middle of the player." );
	demo_lineSpeedMax = Cvar_Get( "demo_lineSpeedMax", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( demo_lineSpeedMax, "Speed (ups) shown as red by demo_lineGradient. 0: the top speed of the loaded lines." );
	demo_lineDistance = Cvar_Get( "demo_lineDistance", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( demo_lineDistance, "Do not draw demo_showline lines further away than this. 0: no limit." );

	Cmd_AddCommand( "demo_showline", DemoLine_Show_f );
	Cmd_AddCommand( "demo_clearlines", DemoLine_Clear_f );
}

void DemoLine_Shutdown( void ) {
	Cmd_RemoveCommand( "demo_showline" );
	Cmd_RemoveCommand( "demo_clearlines" );
	DL_ClearAll();
}
