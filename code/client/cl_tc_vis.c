/*
* Huge thanks to breadsticks! Wouldn't have been able to do any of this
* without his patience nor guidance.
*/

/* kindly adapted from XPC32 and breadsticks */

#include "client.h"
#include "../qcommon/cm_local.h"
#include "../qcommon/cm_patch.h"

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
	Cvar_SetDescription(timers_xray, "Draw the triggers that start (green) or stop (pink) the timer through walls, whether or not r_renderTriggerBrushes is on.");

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
}

// What a trigger ends up firing, found by following "target" -> "targetname" links.
#define TIMER_START 1
#define TIMER_STOP  2

typedef struct {
	char classname[MAX_QPATH];
	char target[MAX_QPATH];
	char targetname[MAX_QPATH];
	int model;
	vec3_t origin;
	int timer; // TIMER_* bits
} visEntity_t;

static visEntity_t *parse_entities(int *count) {
	const char *entities = cm.entityString;
	visEntity_t *ents = NULL;
	int num = 0, max = 0;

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
// holding only the timer triggers lands on top of the world
void tc_vis_render_post(const refdef_t *fd) {
	refdef_t top;

	if (!timers_on_top(fd) || !timer_head) {
		return;
	}

	top = *fd;
	top.rdflags |= RDF_NOWORLDMODEL;
	draw(timer_head, trigger_shader);
	re.RenderScene(&top);
}

// ripped from breadsticks
static void add_triggers(void) {
	int count;
	visEntity_t *ents = parse_entities(&count);

	find_timer_targets(ents, count);

	for (int e = 0; e < count; e++) {
		const visEntity_t *ent = &ents[e];
		const vec_t *color;
		visBrushNode_t **head = &timer_head;

		if (!Q_stristr(ent->classname, "trigger") || ent->model <= 0 || ent->model >= cm.numSubModels)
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

	free(ents);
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
