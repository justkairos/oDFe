/*
* Huge thanks to breadsticks! Wouldn't have been able to do any of this
* without his patience nor guidance.
*/

/* kindly adapted from XPC32 and breadsticks */

#include "client.h"
#include "../qcommon/cm_local.h"
#include "../qcommon/cm_patch.h"
#include "cl_ent_defs.h"

// if you dare to exceed this...
#define MAX_FACE_VERTS 64

typedef enum {TRIGGER_BRUSH, CLIP_BRUSH, SLICK_BRUSH, NOIMPACT_BRUSH} visBrushType_t;

typedef struct {
	int numVerts;
	polyVert_t *verts;
	vec3_t mins;
	vec3_t maxs;
} visFace_t;

typedef struct visBrushNode_s {
	int numFaces;
	visFace_t *faces;

	// This is a linked list.
	// Why? I dont know.
	// Let me know if you do.
	struct visBrushNode_s *next;
} visBrushNode_t;


static void add_triggers(void);
static void add_clips(void);
static void add_slicks(void);
static void add_noimpact(void);
static void classify_entities(void);
static void ent_info_map_loaded(void);
static void ent_info_render(const refdef_t *fd);
static qboolean ent_info_render_top(const refdef_t *fd);
static void gen_visible_brush(int brushnum, const vec3_t origin, visBrushType_t type, const vec4_t color, visBrushNode_t **head);
static qboolean intersect_planes(const cplane_t *p1, const cplane_t *p2, const cplane_t *p3, vec3_t p);
static qboolean point_in_brush(const vec3_t point, const cbrush_t *brush);
static int winding_cmp(const void *a, const void *b);
static void add_vert_to_face(visFace_t *face, const vec3_t vert, const vec4_t color, const vec2_t tex_coords);
static float *get_uv_coords(vec2_t uv, const vec3_t vert, const vec3_t normal);
static void free_vis_brushes(visBrushNode_t *brushes);
static void draw(const visBrushNode_t *brush, qhandle_t shader);


static visBrushNode_t *trigger_head = NULL;
static visBrushNode_t *timer_head = NULL; // triggers that start or stop the timer
static visBrushNode_t *noimpact_head = NULL;
static visBrushNode_t *noimpact_sky_head = NULL;
static visBrushNode_t *clip_head = NULL;
static visBrushNode_t *slick_head = NULL;

/* needed for winding_cmp */
static vec3_t w_center, w_normal, w_ref_vec;
static float w_ref_vec_len;

static cvar_t *triggers_draw;
static cvar_t *clips_draw;
static cvar_t *slicks_draw;
static cvar_t *noimpact_draw;
static cvar_t *timers_xray;

static cvar_t *trigger_shader_setting;
static cvar_t *clip_shader_setting;
static cvar_t *slick_shader_setting;
static cvar_t *noimpact_shader_setting;

static qhandle_t trigger_shader;
static qhandle_t clip_shader;
static qhandle_t slick_shader;
static qhandle_t noimpact_shader;

static const vec4_t trigger_color = { 160, 160, 0, 255 };       // yellow: any other trigger
static const vec4_t trigger_start_color = { 0, 128, 0, 255 };   // green: fires a target_startTimer
static const vec4_t trigger_stop_color = { 255, 60, 160, 255 }; // pink: fires a target_stopTimer
static const vec4_t clip_color = { 128, 0, 0, 255 };            // red: player clip
static const vec4_t clip_solid_color = { 230, 110, 0, 255 };    // orange: weapclip / full clip
static const vec4_t slick_color = { 0, 64, 128, 255 };
static const vec4_t noimpact_color = { 140, 0, 255, 255 };       // purple: surfaceparm noimpact

static const cplane_t *frustum;

void tc_vis_init(void) {
	free_vis_brushes(trigger_head);
	free_vis_brushes(clip_head);
	free_vis_brushes(slick_head);
	free_vis_brushes(timer_head);
	free_vis_brushes(noimpact_head);
	free_vis_brushes(noimpact_sky_head);
	noimpact_sky_head = NULL;
	timer_head = NULL;
	noimpact_head = NULL;
	trigger_head = NULL;
	clip_head = NULL;
	slick_head = NULL;

	triggers_draw = Cvar_Get("r_renderTriggerBrushes", "0", CVAR_ARCHIVE_ND);
	clips_draw = Cvar_Get("r_renderClipBrushes", "0", CVAR_ARCHIVE_ND);
	slicks_draw = Cvar_Get("r_renderSlickSurfaces", "0", CVAR_ARCHIVE_ND);
	noimpact_draw = Cvar_Get("r_renderNoimpactSurfaces", "0", CVAR_ARCHIVE_ND);
	Cvar_SetDescription(noimpact_draw, "Overlay solid brush faces whose shader has surfaceparm noimpact, the ones that swallow missiles without an explosion (purple). 2: the sky as well.");
	timers_xray = Cvar_Get("r_renderTriggerBrushesXray", "0", CVAR_ARCHIVE_ND);
	Cvar_SetDescription(timers_xray, "Draw the triggers and buttons that start (green) or stop (pink) the timer through walls, whether or not r_renderTriggerBrushes is on.");

	trigger_shader_setting = Cvar_Get("r_renderTriggerBrushesShader", "tcRenderShader", CVAR_ARCHIVE_ND);
	clip_shader_setting = Cvar_Get("r_renderClipBrushesShader", "tcRenderShader", CVAR_ARCHIVE_ND);
	slick_shader_setting = Cvar_Get("r_renderSlickSurfacesShader", "tcRenderShader", CVAR_ARCHIVE_ND);
	noimpact_shader_setting = Cvar_Get("r_renderNoimpactSurfacesShader", "tcRenderShader", CVAR_ARCHIVE_ND);

	trigger_shader = re.RegisterShader(trigger_shader_setting->string);
	clip_shader = re.RegisterShader(clip_shader_setting->string);
	slick_shader = re.RegisterShader(slick_shader_setting->string);
	noimpact_shader = re.RegisterShader(noimpact_shader_setting->string);

	add_triggers();
	add_clips();
	add_slicks();
	add_noimpact();
	ent_info_map_loaded();
}

// the timer triggers go into their own scene, drawn over the finished view, when they are to show through walls
static qboolean timers_on_top(const refdef_t *fd) {
	return timers_xray->integer && !(fd->rdflags & RDF_NOWORLDMODEL);
}

// before the scene is rendered
void tc_vis_render(const refdef_t *fd) {
	if (noimpact_draw->integer) {
		draw(noimpact_head, noimpact_shader);
		if (noimpact_draw->integer > 1) {
			draw(noimpact_sky_head, noimpact_shader);
		}
	}
	if (triggers_draw->integer) {
		draw(trigger_head, trigger_shader);
		if (!timers_on_top(fd)) {
			draw(timer_head, trigger_shader);
		}
	}
	if (clips_draw->integer) {
		draw(clip_head, clip_shader);
	}
	if (slicks_draw->integer) {
		draw(slick_head, slick_shader);
	}
	ent_info_render(fd);
}

// What a trigger ends up firing, found by following "target" -> "targetname" links.
#define TIMER_START 1
#define TIMER_STOP  2

// kinds of entity, the words ent_info_show takes
typedef enum {
	EC_NONE, EC_TRIGGER, EC_DOOR, EC_BUTTON, EC_MOVER, EC_TARGET, EC_SPAWN, EC_ITEM, EC_LIGHT, EC_MISC, EC_COUNT
} entCat_t;

typedef struct {
	char classname[MAX_QPATH];
	char target[MAX_QPATH];
	char targetname[MAX_QPATH];
	int model;
	vec3_t origin;
	int timer; // TIMER_* bits

	// for ent_info
	const char *text;     // its keys and values, in vis_text, up to the closing brace
	entCat_t cat;
	qboolean brush;       // has a brush model
	const entDef_t *def;  // Radiant's definition of the class, or NULL
	vec3_t mins, maxs;    // in the world
	vec3_t center;
} visEntity_t;

// the map's entities, kept while the map is loaded
static visEntity_t *vis_ents;
static int vis_num;
static char *vis_text; // own copy of the entity string

static visEntity_t *parse_entities(int *count) {
	const char *entities;
	visEntity_t *ents = NULL;
	int num = 0, max = 0;

	free(vis_text);
	vis_text = strdup(cm.entityString ? cm.entityString : "");
	if (!vis_text)
		Com_Error(ERR_DROP, "tc_vis: out of memory\n");
	entities = vis_text;

	for (;; ) {
		const char *token = COM_Parse(&entities);
		if (!entities)
			break;

		if (token[0] != '{')
			Com_Error(ERR_DROP, "mape is borked\n");

		if (num == max) {
			max = max ? max * 2 : 256;
			ents = realloc(ents, max * sizeof(*ents));
			if (!ents)
				Com_Error(ERR_DROP, "tc_vis: out of memory\n");
		}
		visEntity_t *ent = &ents[num++];
		memset(ent, 0, sizeof(*ent));
		ent->model = -1;
		ent->text = entities;

		for (;; ) {
			token = COM_Parse(&entities);
			if (!entities)
				break; // unterminated entity

			if (token[0] == '}')
				break;

			if (!Q_stricmp(token, "model")) {
				token = COM_Parse(&entities);
				if (token[0] == '*')
					ent->model = atoi(token + 1);
			}
			else if (!Q_stricmp(token, "classname")) {
				token = COM_Parse(&entities);
				Q_strncpyz(ent->classname, token, sizeof(ent->classname));
			}
			else if (!Q_stricmp(token, "target")) {
				token = COM_Parse(&entities);
				Q_strncpyz(ent->target, token, sizeof(ent->target));
			}
			else if (!Q_stricmp(token, "targetname")) {
				token = COM_Parse(&entities);
				Q_strncpyz(ent->targetname, token, sizeof(ent->targetname));
			}
			else if (!Q_stricmp(token, "origin")) {
				token = COM_Parse(&entities);
				sscanf(token, "%f %f %f", &ent->origin[0], &ent->origin[1], &ent->origin[2]);
			}
			else {
				COM_Parse(&entities); // value of a key we don't use
			}

			if (!entities)
				break;
		}

		if (!entities)
			break;
	}

	*count = num;
	return ents;
}

// Marks every entity that fires a target_startTimer or target_stopTimer, directly or through
// a chain of target_* entities (target_relay, target_delay, ...).
static void find_timer_targets(visEntity_t *ents, int count) {
	qboolean changed;
	int i, j;

	for (i = 0; i < count; i++) {
		if (!Q_stricmp(ents[i].classname, "target_startTimer"))
			ents[i].timer = TIMER_START;
		else if (!Q_stricmp(ents[i].classname, "target_stopTimer"))
			ents[i].timer = TIMER_STOP;
	}

	do {
		changed = qfalse;
		for (i = 0; i < count; i++) {
			if (!ents[i].target[0])
				continue;
			for (j = 0; j < count; j++) {
				// only target_* entities pass a use on to their own targets
				if (!ents[j].timer || Q_stricmpn(ents[j].classname, "target_", 7))
					continue;
				if ((ents[i].timer | ents[j].timer) == ents[i].timer)
					continue;
				if (!ents[j].targetname[0] || Q_stricmp(ents[i].target, ents[j].targetname))
					continue;
				ents[i].timer |= ents[j].timer;
				changed = qtrue;
			}
		}
	} while (changed);
}

// after the scene is rendered: every scene starts with a clear depth buffer, so a second one
// holding only what is to show through walls lands on top of the world
void tc_vis_render_post(const refdef_t *fd) {
	refdef_t top;
	qboolean any = qfalse;

	if (fd->rdflags & RDF_NOWORLDMODEL) {
		return;
	}

	if (timers_on_top(fd) && timer_head) {
		draw(timer_head, trigger_shader);
		any = qtrue;
	}
	if (ent_info_render_top(fd)) {
		any = qtrue;
	}
	if (!any) {
		return;
	}

	top = *fd;
	top.rdflags |= RDF_NOWORLDMODEL;
	re.RenderScene(&top);
}

// ripped from breadsticks
static void add_triggers(void) {
	int count;
	visEntity_t *ents;

	free(vis_ents);
	vis_ents = ents = parse_entities(&count);
	vis_num = count;

	find_timer_targets(ents, count);
	classify_entities();

	for (int e = 0; e < count; e++) {
		const visEntity_t *ent = &ents[e];
		const vec_t *color;
		visBrushNode_t **head = &timer_head;

		if (ent->model <= 0 || ent->model >= cm.numSubModels)
			continue;
		// triggers, and the buttons that start or stop the timer
		if (!Q_stristr(ent->classname, "trigger") && !(ent->timer && !Q_stricmpn(ent->classname, "func_button", 11)))
			continue;

		if (ent->timer & TIMER_START)
			color = trigger_start_color;
		else if (ent->timer & TIMER_STOP)
			color = trigger_stop_color;
		else {
			color = trigger_color;
			head = &trigger_head;
		}

		cLeaf_t *leaf = &cm.cmodels[ent->model].leaf;
		for (int i = 0; i < leaf->numLeafBrushes; i++) {
			gen_visible_brush(cm.leafbrushes[leaf->firstLeafBrush + i], ent->origin, TRIGGER_BRUSH, color, head);
		}
	}
}

static void add_clips(void) {
	for (int i = 0; i < cm.numBrushes; i++) {
		cbrush_t *brush = &cm.brushes[i];
		// weapclip is plain solid, so only its name gives it away
		qboolean weapclip = !Q_stricmp(cm.shaders[brush->shaderNum].shader, "textures/common/weapclip");
		if (weapclip || brush->contents & CONTENTS_PLAYERCLIP) {
			// a player clip that is also solid is a full clip: it stops weapons too
			qboolean solid = weapclip || (brush->contents & CONTENTS_SOLID);
			gen_visible_brush(i, vec3_origin, CLIP_BRUSH, solid ? clip_solid_color : clip_color, &clip_head);
		}
	}
}

static inline qboolean walkable(const cplane_t *plane) {
	return plane->normal[2] >= 0.7 /*MIN_WALK_NORMAL*/;
}

static void add_slicks(void) {
	for (int i = 0; i < cm.numBrushes; i++) {
		cbrush_t *brush = &cm.brushes[i];
		for (int s = 0; s < brush->numsides; s++) {
			cbrushside_t* side = &brush->sides[s];
			if (side->surfaceFlags & SURF_SLICK && walkable(side->plane)) {
				gen_visible_brush(i, vec3_origin, SLICK_BRUSH, slick_color, &slick_head);
				break;
			}
		}
	}
}

// a face the noimpact overlay covers: a missile that hits it is removed without exploding
static inline qboolean noimpact_side(const cbrushside_t *side) {
	return (side->surfaceFlags & SURF_NOIMPACT) != 0;
}

static void add_noimpact(void) {
	// brushes of doors, platforms and other models move, the overlay would not
	byte *in_model = calloc(cm.numBrushes ? cm.numBrushes : 1, 1);
	if (!in_model)
		return;
	for (int m = 1; m < cm.numSubModels; m++) {
		const cLeaf_t *leaf = &cm.cmodels[m].leaf;
		for (int i = 0; i < leaf->numLeafBrushes; i++) {
			int b = cm.leafbrushes[leaf->firstLeafBrush + i];
			if (b >= 0 && b < cm.numBrushes)
				in_model[b] = 1;
		}
	}

	for (int i = 0; i < cm.numBrushes; i++) {
		cbrush_t *brush = &cm.brushes[i];
		// missiles only stop at solid brushes (MASK_SHOT), so a non-solid one, like a player clip, eats nothing
		if (in_model[i] || !(brush->contents & CONTENTS_SOLID))
			continue;
		for (int s = 0; s < brush->numsides; s++) {
			if (noimpact_side(&brush->sides[s])) {
				// the sky is kept apart: it is noimpact on most maps and would fill the view
				qboolean sky = (brush->sides[s].surfaceFlags & SURF_SKY) != 0;
				gen_visible_brush(i, vec3_origin, NOIMPACT_BRUSH, noimpact_color, sky ? &noimpact_sky_head : &noimpact_head);
				break;
			}
		}
	}
	free(in_model);
}

// whether this side of the brush gets a face
static qboolean side_wanted(visBrushType_t type, const cbrushside_t *side) {
	switch (type) {
	case SLICK_BRUSH:
		return walkable(side->plane);
	case NOIMPACT_BRUSH:
		return noimpact_side(side);
	default:
		return qtrue;
	}
}

static void gen_visible_brush(int brushnum, const vec3_t origin, visBrushType_t type, const vec4_t color, visBrushNode_t **head) {
	cbrush_t *brush = &cm.brushes[brushnum];
	visBrushNode_t *node = malloc(sizeof(visBrushNode_t));
	node->numFaces = brush->numsides;
	node->faces = malloc(node->numFaces * sizeof(visFace_t));
	for (int i = 0; i < node->numFaces; i++) {
		node->faces[i].numVerts = 0;
		node->faces[i].verts = malloc(MAX_FACE_VERTS * sizeof(polyVert_t));
	}

	for (int i = 0; i < brush->numsides; i++) {
		cplane_t *p1 = brush->sides[i].plane;
		for (int j = i+1; j < brush->numsides; j++) {
			cplane_t *p2 = brush->sides[j].plane;
			for (int k = j+1; k < brush->numsides; k++) {
				cplane_t *p3 = brush->sides[k].plane;

				vec3_t p;
				if (!intersect_planes(p1, p2, p3, p))
					continue;

				if (!point_in_brush(p, brush))
					continue;

				// translate point to be relative to provided origin
				// looking at you FM
				VectorAdd(p, origin, p);

				// fix z-fighting by slightly moving vertices outwards
				vec3_t v1;
				vec3_t v2;
				vec3_t v3;
				VectorScale(p1->normal, .0625, v1);
				VectorScale(p2->normal, .0625, v2);
				VectorScale(p3->normal, .0625, v3);
				VectorAdd(p, v1, v1);
				VectorAdd(p, v2, v2);
				VectorAdd(p, v3, v3);

				vec2_t uv;
				if (side_wanted(type, &brush->sides[i]))
					add_vert_to_face(&node->faces[i], v1, color, get_uv_coords(uv, p, p1->normal));
				if (side_wanted(type, &brush->sides[j]))
					add_vert_to_face(&node->faces[j], v2, color, get_uv_coords(uv, p, p2->normal));
				if (side_wanted(type, &brush->sides[k]))
					add_vert_to_face(&node->faces[k], v3, color, get_uv_coords(uv, p, p3->normal));
			}
		}
	}

	// winding
	for (int i = 0; i < brush->numsides; i++) {
		visFace_t *face = &node->faces[i];
		VectorCopy(brush->sides[i].plane->normal, w_normal);
		VectorClear(w_center);
		ClearBounds(face->mins, face->maxs);
		for (int j = 0; j < face->numVerts; j++) {
			VectorAdd(w_center, face->verts[j].xyz, w_center);
			AddPointToBounds(face->verts[j].xyz, face->mins, face->maxs);
		}
		VectorScale(w_center, 1.0f / face->numVerts, w_center);
		VectorSubtract(face->verts[0].xyz, w_center, w_ref_vec);
		w_ref_vec_len = VectorLength(w_ref_vec);
		qsort(face->verts, face->numVerts, sizeof(face->verts[0]), winding_cmp);
	}

	node->next = *head;
	*head = node;
}

static qboolean intersect_planes(const cplane_t *p1, const cplane_t *p2, const cplane_t *p3, vec3_t p) {
	// thanks Real-Time Collision Detection
	vec3_t u, v;
	CrossProduct(p2->normal, p3->normal, u);
	float denom = DotProduct(p1->normal, u);
	// brushes with non-AA planes + AA bevel planes create invalid intersections
	// EPSILON 1e-5 too small => 1e-3
	if (fabs(denom) < 1e-3)
		return qfalse;

	for (int i = 0; i < 3; i++)
		p[i] = p3->dist * p2->normal[i] - p2->dist * p3->normal[i];

	CrossProduct(p1->normal, p, v);
	VectorMA(v, p1->dist, u, p);
	VectorScale(p, 1.0f / denom, p);
	return qtrue;
}

static qboolean point_in_brush(const vec3_t point, const cbrush_t *brush) {
	for (int i = 0; i < brush->numsides; i++) {
		float d = DotProduct(point, brush->sides[i].plane->normal);
		// brushes with non-AA planes + AA bevel planes create too much intersections
		// EPSILON 1e-1 too big => 1e-3
		if (d - brush->sides[i].plane->dist > 1e-3)
			return qfalse;
	}
	return qtrue;
}

// This function was initially supposed to obtain the ccw angle from w_ref_vec
// for ac and bc and compare them. However, we don't really need the exact angle.
// We just need to know which point lies further ccw relative to the ref.
// So a linear substitute is instead used to preserve the monotone decrease of acos.
static int winding_cmp(const void *a, const void *b) {
	vec3_t ac, bc, n1, n2;

	VectorSubtract(((polyVert_t *)a)->xyz, w_center, ac);
	VectorSubtract(((polyVert_t *)b)->xyz, w_center, bc);

	float proj_ac = DotProduct(ac, w_ref_vec) / VectorLength(ac);
	float proj_bc = DotProduct(bc, w_ref_vec) / VectorLength(bc);

	float a_diff = w_ref_vec_len - proj_ac;
	float b_diff  = w_ref_vec_len - proj_bc;

	// todo: get rid of cross products
	CrossProduct(ac, w_ref_vec, n1);
	CrossProduct(bc, w_ref_vec, n2);

	if (DotProduct(n1, w_normal) < 0)
		a_diff = 4.f * w_ref_vec_len - a_diff;
	if (DotProduct(n2, w_normal) < 0)
		b_diff = 4.f * w_ref_vec_len - b_diff;

	if (a_diff < b_diff)
		return -1;
	if (a_diff > b_diff)
		return 1;

	return 0;
}

static void add_vert_to_face(visFace_t *face, const vec3_t vert, const vec4_t color, const vec2_t tex_coords) {
	if (face->numVerts >= MAX_FACE_VERTS)
		return;

	VectorCopy(vert, face->verts[face->numVerts].xyz);
	Vector4Copy(color, face->verts[face->numVerts].modulate.rgba);
	face->verts[face->numVerts].st[0] = tex_coords[0];
	face->verts[face->numVerts].st[1] = tex_coords[1];
	face->numVerts++;
}

static float *get_uv_coords(vec2_t uv, const vec3_t vert, const vec3_t normal) {
	float x = fabsf(normal[0]), y = fabsf(normal[1]), z = fabsf(normal[2]);
	if (x >= y && x >= z) {
		uv[0] = -vert[1] / 32.f;
		uv[1] = -vert[2] / 32.f;
	}
	else if (y > x && y >= z) {
		uv[0] = -vert[0] / 32.f;
		uv[1] = -vert[2] / 32.f;
	}
	else {
		uv[0] = -vert[0] / 32.f;
		uv[1] = -vert[1] / 32.f;
	}

	return uv;
}

static void free_vis_brushes(visBrushNode_t *brushes) {
	while (brushes != NULL)
	{
		visBrushNode_t *next = brushes->next;
		for (int i = 0; i < brushes->numFaces; i++)
			free(brushes->faces[i].verts);
		free(brushes->faces);
		free(brushes);
		brushes = next;
	}
}

static qboolean CullFace(const visFace_t *face) {
	if (!face->numVerts) return qtrue;

	for (int i = 0; i < 5; ++i) {
		const int s = BoxOnPlaneSide(face->mins, face->maxs, frustum + i);
		if (s == 2) return qtrue;
	}
	return qfalse;
}

static void draw(const visBrushNode_t *brush, qhandle_t shader) {
	frustum = re.GetFrustum();
	while (brush) {
		for (int i = 0; i < brush->numFaces; ++i) {
			if (CullFace(brush->faces + i)) continue;
			re.AddPolyToScene(shader, brush->faces[i].numVerts, brush->faces[i].verts, 1);
		}
		brush = brush->next;
	}
}

/*
==============================================================================

ent_info: what is the entity under the crosshair

While ent_info is 1 or +ent_info is held, the entity aimed at is outlined, lines run to the
entities it targets and from those that target it, and its keys are printed to the console
together with what Radiant's entity definitions say about them (cl_ent_defs.h).

==============================================================================
*/

#define ENT_INFO_RANGE   16384.0f
#define ENT_INFO_DWELL   300      // msec the aim has to rest on an entity before it is printed
#define POINT_BOX_RANGE  4096.0f
#define MAX_POINT_BOXES  400
#define MAX_LINE_QUADS   4096

#define EC_POINT_MASK ((1 << EC_TARGET) | (1 << EC_SPAWN) | (1 << EC_ITEM) | (1 << EC_LIGHT) | (1 << EC_MISC))
#define EC_BRUSH_MASK ((1 << EC_TRIGGER) | (1 << EC_DOOR) | (1 << EC_BUTTON) | (1 << EC_MOVER))

static const char *const entCatNames[EC_COUNT] = {
	"", "triggers", "doors", "buttons", "movers", "targets", "spawns", "items", "lights", "misc"
};

static cvar_t *ent_info;
static cvar_t *ent_info_show;
static cvar_t *ent_info_help;
static cvar_t *points_draw;

static qboolean ent_info_held;   // +ent_info
static qboolean ent_info_was_active;
static int ent_show_mask;
static int ent_show_mod = -1;
static int ent_sel = -1;         // entity aimed at
static int ent_sel_time;
static int ent_printed = -1;     // last one printed
static visBrushNode_t *sel_head; // faces of the selected brush entity
static qhandle_t line_shader;

static const byte color_selected[4] = { 255, 255, 255, 255 };
static const byte color_selected_fill[4] = { 255, 255, 255, 40 };
static const byte color_link_out[4] = { 0, 255, 255, 255 }; // cyan: what the selected entity targets
static const byte color_link_in[4] = { 255, 160, 0, 255 };  // orange: what targets the selected entity

static const entDef_t *find_def(const char *classname) {
	for (int i = 0; i < ARRAY_LEN(entDefs); i++) {
		if (!Q_stricmp(entDefs[i].name, classname))
			return &entDefs[i];
	}
	return NULL;
}

static void classify_entities(void) {
	static const vec3_t default_mins = { -8, -8, -8 }, default_maxs = { 8, 8, 8 };

	for (int i = 0; i < vis_num; i++) {
		visEntity_t *ent = &vis_ents[i];
		const char *c = ent->classname;

		ent->def = find_def(c);
		ent->brush = ent->model > 0 && ent->model < cm.numSubModels;

		if (ent->brush) {
			CM_ModelBounds(CM_InlineModel(ent->model), ent->mins, ent->maxs);
			VectorAdd(ent->mins, ent->origin, ent->mins);
			VectorAdd(ent->maxs, ent->origin, ent->maxs);

			if (Q_stristr(c, "trigger"))
				ent->cat = EC_TRIGGER;
			else if (!Q_stricmpn(c, "func_door", 9))
				ent->cat = EC_DOOR;
			else if (!Q_stricmpn(c, "func_button", 11))
				ent->cat = EC_BUTTON;
			else
				ent->cat = EC_MOVER;
		}
		else {
			VectorAdd(ent->origin, ent->def ? ent->def->mins : default_mins, ent->mins);
			VectorAdd(ent->origin, ent->def ? ent->def->maxs : default_maxs, ent->maxs);

			if (!c[0] || !Q_stricmp(c, "worldspawn"))
				ent->cat = EC_NONE;
			else if (!Q_stricmpn(c, "target_", 7))
				ent->cat = EC_TARGET;
			else if (!Q_stricmpn(c, "info_player", 11) || !Q_stricmpn(c, "info_spectator", 14)
				|| (!Q_stricmpn(c, "team_", 5) && (Q_stristr(c, "player") || Q_stristr(c, "spawn"))))
				ent->cat = EC_SPAWN;
			else if (!Q_stricmpn(c, "weapon_", 7) || !Q_stricmpn(c, "ammo_", 5) || !Q_stricmpn(c, "item_", 5)
				|| !Q_stricmpn(c, "holdable_", 9) || !Q_stricmpn(c, "team_", 5))
				ent->cat = EC_ITEM;
			else if (!Q_stricmpn(c, "light", 5))
				ent->cat = EC_LIGHT;
			else
				ent->cat = EC_MISC;
		}

		for (int k = 0; k < 3; k++)
			ent->center[k] = (ent->mins[k] + ent->maxs[k]) * 0.5f;
	}
}

// ent_info_show: the kinds of entity that can be picked and drawn
static void update_show_mask(void) {
	const char *s;

	if (ent_show_mod == ent_info_show->modificationCount)
		return;
	ent_show_mod = ent_info_show->modificationCount;
	ent_show_mask = 0;

	s = ent_info_show->string;
	while (s) {
		char word[64];
		int len, c;
		const char *token = COM_Parse(&s);

		if (!token[0])
			break;
		Q_strncpyz(word, token, sizeof(word));
		len = strlen(word);
		while (len && (word[len - 1] == ',' || word[len - 1] == ';'))
			word[--len] = '\0';
		if (!len)
			continue;

		if (!Q_stricmp(word, "all")) {
			ent_show_mask |= EC_POINT_MASK | EC_BRUSH_MASK;
			continue;
		}
		if (!Q_stricmp(word, "points")) {
			ent_show_mask |= EC_POINT_MASK & ~(1 << EC_LIGHT);
			continue;
		}
		if (!Q_stricmp(word, "brushes")) {
			ent_show_mask |= EC_BRUSH_MASK;
			continue;
		}
		for (c = 1; c < EC_COUNT; c++) {
			// "trigger" and "triggers" are both fine
			if (!Q_stricmp(word, entCatNames[c]) || (!Q_stricmpn(word, entCatNames[c], len) && len == (int)strlen(entCatNames[c]) - 1)) {
				ent_show_mask |= 1 << c;
				break;
			}
		}
		if (c == EC_COUNT) {
			Com_Printf("ent_info_show: unknown kind \"%s\". Kinds:", word);
			for (c = 1; c < EC_COUNT; c++)
				Com_Printf(" %s", entCatNames[c]);
			Com_Printf(" (and: points brushes all)\n");
		}
	}
}

static qboolean ent_info_active(void) {
	return ent_info->integer || ent_info_held;
}

/*
---------------------------------------------------------------------------
lines: quads facing the camera, a fixed number of pixels wide
---------------------------------------------------------------------------
*/

static polyVert_t line_verts[MAX_LINE_QUADS * 4];
static int line_quads;
static const refdef_t *line_fd;
static float line_unit; // world units a pixel covers at distance 1

static void lines_begin(const refdef_t *fd) {
	line_fd = fd;
	line_quads = 0;
	line_unit = 2.0f * tan(DEG2RAD(fd->fov_x) * 0.5f) / (fd->width > 0 ? fd->width : 640);
}

static void lines_end(void) {
	if (line_quads)
		re.AddPolyToScene(line_shader, 4, line_verts, line_quads);
	line_quads = 0;
}

static void add_line(const vec3_t from, const vec3_t to, const byte *rgba, float pixels) {
	const float nearDist = 2.0f;
	vec3_t a, b, dir, toA, side;
	float da, db;
	polyVert_t *v;

	if (line_quads >= MAX_LINE_QUADS)
		return;

	VectorCopy(from, a);
	VectorCopy(to, b);
	VectorSubtract(a, line_fd->vieworg, toA);
	da = DotProduct(toA, line_fd->viewaxis[0]);
	VectorSubtract(b, line_fd->vieworg, dir);
	db = DotProduct(dir, line_fd->viewaxis[0]);

	// cut off what is behind the camera
	if (da < nearDist && db < nearDist)
		return;
	VectorSubtract(b, a, dir);
	if (da < nearDist) {
		VectorMA(a, (nearDist - da) / (db - da), dir, a);
		da = nearDist;
	}
	else if (db < nearDist) {
		VectorMA(a, (nearDist - da) / (db - da), dir, b);
		db = nearDist;
	}

	VectorSubtract(b, a, dir);
	VectorSubtract(a, line_fd->vieworg, toA);
	CrossProduct(dir, toA, side);
	if (VectorNormalize(side) == 0.0f)
		return; // seen end on

	da *= pixels * 0.5f * line_unit;
	db *= pixels * 0.5f * line_unit;

	v = &line_verts[line_quads * 4];
	VectorMA(a, -da, side, v[0].xyz);
	VectorMA(a, da, side, v[1].xyz);
	VectorMA(b, db, side, v[2].xyz);
	VectorMA(b, -db, side, v[3].xyz);
	for (int i = 0; i < 4; i++) {
		v[i].st[0] = v[i].st[1] = 0.0f;
		Com_Memcpy(v[i].modulate.rgba, rgba, 4);
	}
	line_quads++;
}

static void add_box(const vec3_t mins, const vec3_t maxs, const byte *rgba, float pixels) {
	static const byte edges[12][2] = {
		{ 0, 1 }, { 1, 3 }, { 3, 2 }, { 2, 0 }, { 4, 5 }, { 5, 7 }, { 7, 6 }, { 6, 4 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
	};
	vec3_t c[8];

	for (int i = 0; i < 8; i++) {
		c[i][0] = (i & 1) ? maxs[0] : mins[0];
		c[i][1] = (i & 2) ? maxs[1] : mins[1];
		c[i][2] = (i & 4) ? maxs[2] : mins[2];
	}
	for (int i = 0; i < 12; i++)
		add_line(c[edges[i][0]], c[edges[i][1]], rgba, pixels);
}

/*
---------------------------------------------------------------------------
picking
---------------------------------------------------------------------------
*/

// where the segment start + t * dir, t in 0..1, enters the box
static qboolean ray_box(const vec3_t start, const vec3_t dir, const vec3_t mins, const vec3_t maxs, float *frac) {
	float t0 = 0.0f, t1 = 1.0f;

	for (int i = 0; i < 3; i++) {
		if (fabs(dir[i]) < 1e-6f) {
			if (start[i] < mins[i] || start[i] > maxs[i])
				return qfalse;
		}
		else {
			float a = (mins[i] - start[i]) / dir[i];
			float b = (maxs[i] - start[i]) / dir[i];
			if (a > b) {
				float t = a; a = b; b = t;
			}
			if (a > t0) t0 = a;
			if (b < t1) t1 = b;
			if (t0 > t1)
				return qfalse;
		}
	}
	*frac = t0;
	return qtrue;
}

// the nearest entity of a shown kind on the line of sight, -1 if there is none
static int pick_entity(const refdef_t *fd) {
	vec3_t start, end, dir;
	trace_t tr;
	float wall, bestFrac = 3.0f;
	int best = -1;
	qboolean throughWalls = points_draw->integer > 1;

	VectorCopy(fd->vieworg, start);
	VectorScale(fd->viewaxis[0], ENT_INFO_RANGE, dir);
	VectorAdd(start, dir, end);

	CM_BoxTrace(&tr, start, end, NULL, NULL, 0, CONTENTS_SOLID, qfalse);
	wall = tr.fraction;

	for (int i = 0; i < vis_num; i++) {
		const visEntity_t *ent = &vis_ents[i];
		float frac;

		if (!(ent_show_mask & (1 << ent->cat)))
			continue;

		if (ent->brush) {
			CM_TransformedBoxTrace(&tr, start, end, NULL, NULL, CM_InlineModel(ent->model), -1, ent->origin, vec3_origin, qfalse);
			if (tr.startsolid)
				frac = 2.0f; // the camera is inside it: only if nothing else is aimed at
			else if (tr.fraction < 1.0f)
				frac = tr.fraction;
			else
				continue;
			if (frac <= 1.0f && frac > wall + 1e-4f)
				continue; // behind a wall
		}
		else {
			if (!ray_box(start, dir, ent->mins, ent->maxs, &frac))
				continue;
			if (!throughWalls && frac > wall)
				continue;
		}

		if (frac < bestFrac) {
			bestFrac = frac;
			best = i;
		}
	}
	return best;
}

static void select_entity(int index) {
	static const vec4_t white = { 255, 255, 255, 255 };

	if (index == ent_sel)
		return;

	free_vis_brushes(sel_head);
	sel_head = NULL;
	ent_sel = index;
	ent_sel_time = cls.realtime;

	if (index >= 0 && vis_ents[index].brush) {
		const visEntity_t *ent = &vis_ents[index];
		const cLeaf_t *leaf = &cm.cmodels[ent->model].leaf;
		for (int i = 0; i < leaf->numLeafBrushes; i++)
			gen_visible_brush(cm.leafbrushes[leaf->firstLeafBrush + i], ent->origin, TRIGGER_BRUSH, white, &sel_head);
	}
}

/*
---------------------------------------------------------------------------
console output
---------------------------------------------------------------------------
*/

static const char *def_key_desc(const entDef_t *def, const char *key) {
	if (!def)
		return NULL;
	for (int i = 0; i < def->numKeys; i++) {
		if (def->keys[i].bit < 0 && !Q_stricmp(def->keys[i].key, key))
			return def->keys[i].desc[0] ? def->keys[i].desc : NULL;
	}
	return NULL;
}

static void print_spawnflags(const entDef_t *def, int flags, qboolean help) {
	int known = 0;

	Com_Printf("  ^5spawnflags ^7\"%d\"\n", flags);
	if (def) {
		for (int i = 0; i < def->numKeys; i++) {
			const entDefKey_t *k = &def->keys[i];
			qboolean set;

			if (k->bit < 0 || k->bit > 30)
				continue;
			known |= 1 << k->bit;
			set = (flags & (1 << k->bit)) != 0;
			if (!set && !help)
				continue;
			Com_Printf("    %s ^7%-5d %s", set ? "^2[x]" : "^7[ ]", 1 << k->bit, k->key);
			if (help && k->desc[0])
				Com_Printf(" - %s", k->desc);
			Com_Printf("\n");
		}
	}
	for (int bit = 0; bit <= 30; bit++) {
		if ((flags & (1 << bit)) && !(known & (1 << bit)))
			Com_Printf("    ^2[x] ^7%-5d (not in the entity definitions)\n", 1 << bit);
	}
}

static void print_links(const visEntity_t *ent, int index, qboolean out) {
	const char *name = out ? ent->target : ent->targetname;
	int n = 0;

	if (!name[0])
		return;
	for (int j = 0; j < vis_num; j++) {
		const visEntity_t *other = &vis_ents[j];
		const char *theirs = out ? other->targetname : other->target;

		if (j == index || !theirs[0] || Q_stricmp(name, theirs))
			continue;
		if (!n++)
			Com_Printf(out ? "  ^5targets ^7(cyan lines):\n" : "  ^5targeted by ^7(orange lines):\n");
		Com_Printf("    entity %d ^3%s\n", j, other->classname[0] ? other->classname : "(no classname)");
	}
	if (!n)
		Com_Printf(out ? "  ^5targets ^7nothing: no entity is named \"%s\"\n" : "  ^5targeted by ^7nothing: no entity targets \"%s\"\n", name);
}

static void print_entity(int index) {
	const visEntity_t *ent = &vis_ents[index];
	const entDef_t *def = ent->def;
	const char *p = ent->text;
	qboolean help = ent_info_help->integer != 0;
	qboolean hadFlags = qfalse;

	Com_Printf("^3---- %s ^7(entity %d", ent->classname[0] ? ent->classname : "(no classname)", index);
	if (ent->brush)
		Com_Printf(", model *%d", ent->model);
	Com_Printf(", %s) ^3----\n", entCatNames[ent->cat]);
	if (help) {
		if (def && def->desc[0])
			Com_Printf("^7%s\n", def->desc);
		else if (!def)
			Com_Printf("^7(not in the entity definitions)\n");
	}

	while (p) {
		char key[MAX_TOKEN_CHARS], value[MAX_TOKEN_CHARS];
		const char *token, *desc;

		token = COM_Parse(&p);
		if (!p || token[0] == '}')
			break;
		Q_strncpyz(key, token, sizeof(key));
		token = COM_Parse(&p);
		if (!p)
			break;
		Q_strncpyz(value, token, sizeof(value));

		if (!Q_stricmp(key, "classname"))
			continue;
		if (!Q_stricmp(key, "spawnflags")) {
			print_spawnflags(def, atoi(value), help);
			hadFlags = qtrue;
			continue;
		}
		desc = help ? def_key_desc(def, key) : NULL;
		Com_Printf("  ^5%s ^7\"%s\"", key, value);
		if (desc)
			Com_Printf(" - %s", desc);
		Com_Printf("\n");
	}

	// no spawnflags key: say which ones the class has
	if (!hadFlags && help && def) {
		int n = 0;
		for (int i = 0; i < def->numKeys; i++) {
			if (def->keys[i].bit < 0 || def->keys[i].bit > 30)
				continue;
			if (!n++)
				Com_Printf("  ^5spawnflags ^7none set. This class has:");
			Com_Printf(" %s(%d)", def->keys[i].key, 1 << def->keys[i].bit);
		}
		if (n)
			Com_Printf("\n");
	}

	if (ent->brush)
		Com_Printf("  ^5centre ^7(%.0f %.0f %.0f)\n", ent->center[0], ent->center[1], ent->center[2]);
	if (ent->timer & TIMER_START)
		Com_Printf("  ^5fires ^7the start timer\n");
	if (ent->timer & TIMER_STOP)
		Com_Printf("  ^5fires ^7the stop timer\n");
	print_links(ent, index, qtrue);
	print_links(ent, index, qfalse);
}

/*
---------------------------------------------------------------------------
drawing
---------------------------------------------------------------------------
*/

// boxes around the point entities of the shown kinds, in the colours Radiant gives them
static void draw_point_boxes(const refdef_t *fd) {
	int drawn = 0;

	for (int i = 0; i < vis_num && drawn < MAX_POINT_BOXES; i++) {
		const visEntity_t *ent = &vis_ents[i];
		vec3_t to;
		byte rgba[4];

		if (ent->brush || !(ent_show_mask & (1 << ent->cat)))
			continue;
		VectorSubtract(ent->center, fd->vieworg, to);
		if (DotProduct(to, fd->viewaxis[0]) < 0.0f || VectorLengthSquared(to) > POINT_BOX_RANGE * POINT_BOX_RANGE)
			continue;

		for (int k = 0; k < 3; k++)
			rgba[k] = ent->def ? (byte)(ent->def->color[k] * 255.0f) : 255;
		rgba[3] = 255;
		add_box(ent->mins, ent->maxs, rgba, 1.5f);
		drawn++;
	}
}

// the selected entity, and lines to and from what it is linked with
static int draw_selection(void) {
	const visEntity_t *sel = &vis_ents[ent_sel];
	int fills = 0;

	if (sel->brush) {
		for (const visBrushNode_t *node = sel_head; node; node = node->next) {
			for (int f = 0; f < node->numFaces; f++) {
				const visFace_t *face = &node->faces[f];
				polyVert_t fill[MAX_FACE_VERTS];

				if (face->numVerts < 3)
					continue;
				for (int v = 0; v < face->numVerts; v++) {
					fill[v] = face->verts[v];
					Com_Memcpy(fill[v].modulate.rgba, color_selected_fill, 4);
					add_line(face->verts[v].xyz, face->verts[(v + 1) % face->numVerts].xyz, color_selected, 2.0f);
				}
				re.AddPolyToScene(line_shader, face->numVerts, fill, 1);
				fills++;
			}
		}
	}
	else {
		add_box(sel->mins, sel->maxs, color_selected, 3.0f);
	}

	for (int j = 0; j < vis_num; j++) {
		const visEntity_t *other = &vis_ents[j];
		const byte *color;

		if (j == ent_sel)
			continue;
		if (sel->target[0] && other->targetname[0] && !Q_stricmp(sel->target, other->targetname))
			color = color_link_out;
		else if (sel->targetname[0] && other->target[0] && !Q_stricmp(sel->targetname, other->target))
			color = color_link_in;
		else
			continue;

		add_line(sel->center, other->center, color, 2.0f);
		add_box(other->mins, other->maxs, color, 2.0f);
	}
	return fills;
}

// before the scene is rendered: pick, print, and draw what walls should hide
static void ent_info_render(const refdef_t *fd) {
	qboolean active;

	if (!ent_info || !vis_num || (fd->rdflags & RDF_NOWORLDMODEL))
		return;

	update_show_mask();
	active = ent_info_active();

	if (!active) {
		if (ent_info_was_active) {
			// a tap of +ent_info still prints what was aimed at
			if (ent_sel >= 0 && ent_sel != ent_printed)
				print_entity(ent_sel);
			select_entity(-1);
			ent_printed = -1;
		}
	}
	else if (fd->width * 2 > cls.glconfig.vidWidth) { // the main view, not a small extra one
		select_entity(pick_entity(fd));
		if (ent_sel >= 0 && ent_sel != ent_printed && cls.realtime - ent_sel_time >= ENT_INFO_DWELL) {
			print_entity(ent_sel);
			ent_printed = ent_sel;
		}
	}
	ent_info_was_active = active;

	if (points_draw->integer == 1 || (active && points_draw->integer < 1)) {
		lines_begin(fd);
		draw_point_boxes(fd);
		lines_end();
	}
}

// after the scene is rendered: what shows through walls. True if anything was added.
static qboolean ent_info_render_top(const refdef_t *fd) {
	qboolean any;
	int fills = 0;

	if (!ent_info || !vis_num)
		return qfalse;

	lines_begin(fd);
	if (points_draw->integer > 1)
		draw_point_boxes(fd);
	if (ent_info_active() && ent_sel >= 0 && ent_sel < vis_num)
		fills = draw_selection();
	any = line_quads > 0 || fills > 0;
	lines_end();
	return any;
}

static void ent_info_map_loaded(void) {
	free_vis_brushes(sel_head);
	sel_head = NULL;
	ent_sel = -1;
	ent_printed = -1;
	ent_info_was_active = qfalse;

	line_shader = re.RegisterShader("demoLine"); // vertex coloured, blended (see CreateInternalShaders)
	if (!line_shader)
		line_shader = re.RegisterShader("*white");
}

static void EntInfo_Down_f(void) {
	ent_info_held = qtrue;
}

static void EntInfo_Up_f(void) {
	ent_info_held = qfalse;
}

void tc_vis_register(void) {
	ent_info = Cvar_Get("ent_info", "0", 0);
	Cvar_SetDescription(ent_info, "1: outline the entity under the crosshair, draw lines to what it targets (cyan) and from what targets it (orange), and print its keys and spawnflags to the console. +ent_info does the same while held.");
	ent_info_show = Cvar_Get("ent_info_show", "triggers doors buttons movers targets spawns items misc", CVAR_ARCHIVE_ND);
	Cvar_SetDescription(ent_info_show, "The kinds of entity ent_info picks and r_renderPointEntities draws: triggers doors buttons movers targets spawns items lights misc (also: points brushes all).");
	ent_info_help = Cvar_Get("ent_info_help", "1", CVAR_ARCHIVE_ND);
	Cvar_SetDescription(ent_info_help, "1: ent_info also prints what Radiant's entity definitions say about the class, its keys and all its spawnflags. 0: only the keys and the set spawnflags.");
	points_draw = Cvar_Get("r_renderPointEntities", "0", CVAR_ARCHIVE_ND);
	Cvar_SetDescription(points_draw, "Draw a box around point entities (target_*, spawn points, items...) of the kinds in ent_info_show, in Radiant's colours. 1: hidden by walls, 2: through walls. They are also drawn while ent_info is active.");

	Cmd_AddCommand("+ent_info", EntInfo_Down_f);
	Cmd_AddCommand("-ent_info", EntInfo_Up_f);
}

void tc_vis_unregister(void) {
	Cmd_RemoveCommand("+ent_info");
	Cmd_RemoveCommand("-ent_info");
}
