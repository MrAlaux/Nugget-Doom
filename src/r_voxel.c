//
// Copyright(C)      2023 Andrew Apted
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//

#include <stdlib.h>
#include <string.h>

#include "doomstat.h"
#include "doomtype.h"
#include "hu_crosshair.h"
#include "i_printf.h"
#include "i_video.h"
#include "info.h"
#include "m_fixed.h"
#include "m_misc.h"
#include "m_swap.h"
#include "mn_menu.h"
#include "p_mobj.h"
#include "r_bmaps.h"
#include "r_data.h"
#include "r_defs.h"
#include "r_draw.h"
#include "r_main.h"
#include "r_state.h"
#include "r_things.h"
#include "tables.h"
#include "v_video.h"
#include "w_wad.h"
#include "z_zone.h"

// [Nugget]
#include "r_bsp.h"
#include "r_voxel.h"
#include "wi_stuff.h"

// [Nugget] CVARs
boolean bounded_voxels_rendering;
boolean voxel_mipmapping;

static boolean voxels_found;
boolean voxels_rendering, default_voxels_rendering;

struct Voxel
{
	int  x_size;
	int  y_size;
	int  z_size;

	fixed_t  x_pivot;
	fixed_t  y_pivot;
	fixed_t  z_pivot;

	int  * offsets;
	byte * data;
};

#define MAX_MIPMAPS 5

struct VoxelBatch
{
	int num_mipmaps;
	struct Voxel *mipmaps[MAX_MIPMAPS];
};

#define MAX_FRAMES  29

static struct VoxelBatch ** all_voxels;

#define VX_ITEM_ROTATION_ANGLE (4 * ANG1)

static int vx_rotate_items = 1;


// bits in the `face` byte of a slab
enum VoxelFace
{
	F_LEFT   = 0x01,
	F_RIGHT  = 0x02,
	F_BACK   = 0x04,
	F_FRONT  = 0x08,
	F_TOP    = 0x10,
	F_BOTTOM = 0x20,
};


static void VX_CreateRemapTable (byte * p, byte * table)
{
	byte * pal = W_CacheLumpName ("PLAYPAL", PU_CACHE);

	int c;
	for (c = 0 ; c < 256 ; c++)
	{
		int r = (int)*p++ << 2;
		int g = (int)*p++ << 2;
		int b = (int)*p++ << 2;

		table[c] = I_GetNearestColor (pal, r, g, b);
	}
}


static void VX_RemapSlabColors (struct Voxel * v, int x, int y, byte * table)
{
	int A = v->offsets[y     * v->x_size + x];
	int B = v->offsets[(y+1) * v->x_size + x];

	if (! (A < B))
		return;

	byte * slab = &v->data[A];
	byte * end  = &v->data[B];

	while (slab < end)
	{
		byte top  = *slab++;
		byte len  = *slab++;
		byte face = *slab++;
		byte i;

		(void) top;
		(void) face;

		for (i = 0 ; i < len ; i++, slab++)
		{
			*slab = table[*slab];
		}
	}
}

static void VX_Decode (struct VoxelBatch *const batch, byte * p, int length)
{
	// too short?
	if (length < 40 + 768)
		return;

	// handle palette: create a mapping table
	byte remap_table[256];

	// This is where the mipmaps end and the palette begins
	byte * end_p = p + length - 768;

	VX_CreateRemapTable (end_p, remap_table);

	for (int i = 0; i < MAX_MIPMAPS && p < end_p; i++)
	{
		byte *const orig_p = p;

		struct Voxel *const v = Z_Malloc (sizeof(struct Voxel), PU_STATIC, NULL);

		int numbytes;

		memcpy(&numbytes, p, sizeof(numbytes));
		numbytes = LONG(numbytes);

		p += 4;

		v->x_size = (int)p[0];  p += 4;
		v->y_size = (int)p[0];  p += 4;
		v->z_size = (int)p[0];  p += 4;

		if (v->x_size == 0 || v->y_size == 0 || v->z_size == 0)
		{
			Z_Free(v);
			break;
		}

		v->x_pivot = (p[0] << 8) | (p[1] << 16);  p += 4;
		v->y_pivot = (p[0] << 8) | (p[1] << 16);  p += 4;
		v->z_pivot = (p[0] << 8) | (p[1] << 16);  p += 4;

		// decode the offset values...
		int xoffsets[260];

		int x;
		for (x = 0 ; x <= v->x_size ; x++)
		{
			xoffsets[x] = (int)p[0] | (p[1] << 8) | (p[2] << 16);
			p += 4;
		}

		int num_offsets = v->x_size * (v->y_size + 1);

		int min_offset = (1 << 30);
		int max_offset = 0;

		v->offsets = Z_Malloc (sizeof(int) * num_offsets, PU_STATIC, NULL);

		for (x = 0 ; x < v->x_size ; x++)
		{
			int y;
			for (y = 0 ; y <= v->y_size ; y++)
			{
				int offset = (int)p[0] | (p[1] << 8);
				p += 2;

				offset = offset + xoffsets[x];

				v->offsets[y * v->x_size + x] = offset;

				if (offset < min_offset) min_offset = offset;
				if (offset > max_offset) max_offset = offset;
			}
		}

		int data_size = max_offset - min_offset;
		if (data_size <= 0)
		{
			Z_Free(v->offsets);
			Z_Free(v);
			break;
		}

		for (x = 0 ; x < num_offsets ; x++)
			v->offsets[x] -= min_offset;

		// copy the slab data
		p = orig_p + (7 * 4) + min_offset;

		v->data = Z_Malloc (data_size, PU_STATIC, NULL);

		memcpy (v->data, p, data_size);

		// remap colors...
		for (x = 0 ; x < v->x_size ; x++)
		{
			int y;
			for (y = 0 ; y < v->y_size ; y++)
			{
				VX_RemapSlabColors (v, x, y, remap_table);
			}
		}

		batch->mipmaps[batch->num_mipmaps++] = v;

		p = orig_p + 4 + numbytes;
	}
}


static boolean VX_Load (int spr, int frame)
{
	char frame_ch = 'A' + frame;

	if (frame_ch == '\\')
		frame_ch = '^';

	char lumpname[9] = {0};

	M_snprintf (lumpname, sizeof(lumpname), "%s%c", sprnames[spr], frame_ch);

	int lumpnum = (W_CheckNumForName)(lumpname, ns_voxels);

	if (lumpnum < 0)
	{
		return false;
	}

	// [Nugget] Don't load the voxel if the sprite comes later in the load order
	// /------------------------------------------------------------------------

	const spritedef_t   *const sprdef = &sprites[spr];
	const spriteframe_t *const sprframe = &sprdef->spriteframes[frame];

	if (sprframe)
	{
		const int sprite_lumpnum = sprframe->lump[0] + firstspritelump;

		if (W_FileIndexForLump(lumpnum) < W_FileIndexForLump(sprite_lumpnum))
		{ return false; }
	}

	// [Nugget] ---------------------------------------------------------------/

	byte *buf = W_CacheLumpNum(lumpnum, PU_STATIC);
	int len   = W_LumpLength(lumpnum);

	VX_Decode (&all_voxels[spr][frame], buf, len);

	if (all_voxels[spr][frame].num_mipmaps)
		voxels_found = true;

	Z_Free (buf);

	return true;
}


// [Nugget]
static byte dummy_translation[256];

void VX_Init (void)
{
	int spr, frame;

	all_voxels = Z_Malloc(num_sprites * sizeof(*all_voxels), PU_STATIC, NULL);

	for (spr = 0 ; spr < num_sprites ; spr++)
	{
		all_voxels[spr] =
			Z_Malloc (MAX_FRAMES * sizeof(**all_voxels), PU_STATIC, NULL);

		for (frame = 0 ; frame < MAX_FRAMES ; frame++)
		{
			all_voxels[spr][frame].num_mipmaps = 0;
		}
	}

	I_Printf(VB_INFO, "Loading voxels... ");

	for (spr = 0 ; spr < num_sprites ; spr++)
	{
		for (frame = 0 ; frame < MAX_FRAMES ; frame++)
		{
			if (! VX_Load (spr, frame))
				break;
		}
	}

	voxels_rendering = default_voxels_rendering;

	VX_SetVoxelRenderingMode(); // [Nugget] Voxel rendering mode

	if (!voxels_found)
	{
		voxels_rendering = false;
		MN_DisableVoxelsRenderingItem();
		I_Printf(VB_INFO, "not found.");
	}
	else
	{
		I_Printf (VB_INFO, "done.");
	}

	// [Nugget]
	for (int i = 0;  i < 256;  i++)
	{ dummy_translation[i] = i; }
}

//------------------------------------------------------------------------

#define VX_MINZ         (   4 * FRACUNIT)
#define VX_MAX_DIST     (2048 * FRACUNIT)
#define VX_MIN_DIST     ( 512 * FRACUNIT)
#define VX_DIST_STEP    ( 512 * FRACUNIT)

static int vx_max_dist = VX_MAX_DIST;

void VX_IncreaseMaxDist (int step_multipler)
{
	vx_max_dist = MIN (VX_MAX_DIST, vx_max_dist + VX_DIST_STEP * step_multipler);
}

void VX_DecreaseMaxDist (int step_multipler)
{
	vx_max_dist = MAX (VX_MIN_DIST, vx_max_dist - VX_DIST_STEP * step_multipler);
}

void VX_ResetMaxDist (void)
{
	vx_max_dist = VX_MAX_DIST;
}

struct VisVoxel
{
	struct Voxel * model;

	angle_t  angle;

	// coord of top-left corner (transformed)
	fixed_t  TL_x, TL_y;

	// unit vector toward top-right corner (from TL corner).
	// the vector (s, -c) points toward bottom-left corner.
	fixed_t  c, s;

	fixed_t  scale_mult;
};

static struct VisVoxel * visvoxels;
static int num_visvoxels;

vissprite_t * R_NewVisSprite (void);

static int VX_NewVisVoxel (void)
{
	static int size;

	if (num_visvoxels >= size)
	{
		size = (size ? size * 2 : 128);
		visvoxels = Z_Realloc (visvoxels, size * sizeof(*visvoxels),
				       PU_STATIC, 0);
	}

	return num_visvoxels++;
}


void VX_ClearVoxels (void)
{
	rendered_voxels = num_visvoxels;
	num_visvoxels = 0;
}


static int VX_RotateModeForThing (mobj_t * thing)
{
	// these four spherical items *must* face directly at the camera,
	// otherwise they look very weird.
	switch (thing->sprite)
	{
		case SPR_PINS:
		case SPR_PINV:
		case SPR_SOUL:
		case SPR_MEGA:
			return 2;

		default:
			break;
	}

	if (vx_rotate_items)
	{
		if (thing->flags & MF_DROPPED)
			return 1;

		switch (thing->sprite)
		{
			case SPR_SHOT:
			case SPR_MGUN:
			case SPR_LAUN:
			case SPR_PLAS:
			case SPR_BFUG:
			case SPR_CSAW:
			case SPR_SGN2:
				return 3;

			default:
				break;
		}

		// in most maps, items don't have "nice" facing directions, so this
		// option orientates them in a way similar to sprites.
		if (thing->flags & MF_SPECIAL)
			return 1;
	}

	// use existing angle
	return 0;
}


static angle_t VX_GetItemRotationAngle (void)
{
	static int oldgametic = -1;
	static angle_t oldangle, newangle;

	if (oldgametic < gametic)
	{
		oldangle = newangle;
		newangle = leveltime * VX_ITEM_ROTATION_ANGLE;
		oldgametic = gametic;
	}

	if (uncapped)
	{
		return LerpAngle (oldangle, newangle);
	}
	else
	{
		return newangle;
	}
}


static boolean VX_CheckFrustum (fixed_t x1, fixed_t y1, fixed_t x2, fixed_t y2,
                         fixed_t x3, fixed_t y3, fixed_t x4, fixed_t y4)
{
	// completely behind the viewplane?
	if (y1 < VX_MINZ && y2 < VX_MINZ && y3 < VX_MINZ && y4 < VX_MINZ)
		return false;

	fixed_t c = finecosine[vx_clipangle >> ANGLETOFINESHIFT];
	fixed_t s = finesine  [vx_clipangle >> ANGLETOFINESHIFT];

	// note the funky shifts here, to counter-balance opposite
	// shifts in the R_PointOnSide() code.  Sigh.
	c = c << 12;
	s = s << 12;

	node_t left;

	left.x  = 0;
	left.y  = 0;
	left.dx = -c;
	left.dy =  s;

	if (R_PointOnSide (x1, y1, &left) &&
	    R_PointOnSide (x2, y2, &left) &&
	    R_PointOnSide (x3, y3, &left) &&
	    R_PointOnSide (x4, y4, &left))
	{
		return false;
	}

	node_t right;

	right.x  = 0;
	right.y  = 0;
	right.dx = -c;
	right.dy = -s;

	if (R_PointOnSide (x1, y1, &right) &&
	    R_PointOnSide (x2, y2, &right) &&
	    R_PointOnSide (x3, y3, &right) &&
	    R_PointOnSide (x4, y4, &right))
	{
		return false;
	}

	// some part is visible
	return true;
}


// [Nugget]
static int const *voxellightoffset = NULL;

// [Nugget] Dithered lighting
static byte const *voxellight_ditherlevel = NULL;
static int const *voxellight_nextcolormap = NULL;

boolean VX_ProjectVoxel(
	mobj_t *thing,
	int lightlevel_override,
	fixed_t gx,
	fixed_t gy,
	fixed_t gz,
	angle_t angle,
	fixed_t tran_x,
	fixed_t tran_y
)
{
	// skip the player thing we are viewing from
	// [Nugget] Unless the camera is off the player
	if (thing == viewplayer->mo && !R_CameraOffPlayer())
		return true;

	// does the voxel model exist?
	int spr   = thing->sprite;
	int frame = thing->frame & FF_FRAMEMASK;

	const int num_mipmaps = all_voxels[spr][frame].num_mipmaps;

	if (!num_mipmaps)
		return false;

	// too far away?
	if (abs (tran_x) > vx_max_dist || abs (tran_y) > vx_max_dist)
		return false;

	fixed_t tx = FixedMul (tran_x, viewsin) - FixedMul (tran_y, viewcos);
	fixed_t ty = FixedMul (tran_x, viewcos) + FixedMul (tran_y, viewsin);

	fixed_t xscale;
	int mipmap;

	// [Nugget] Sprite scaling
	const fixed_t info_scale_mult = thing->info ? thing->info->scale : FRACUNIT;

	if (info_scale_mult <= 0) { return true; }

	// thing is behind view plane?  if so, ignore it
	if (ty < VX_MINZ)
	{
		if (ty < -64 * FRACUNIT)
			return true;

		xscale = (15000 * FRACUNIT) - ty;
		mipmap = 0;
	}
	else
	{
		// too far off the side?  if so, ignore it
		if (ty > (64 * FRACUNIT) && abs(tx) / max_project_slope > ty)
			return true;

		xscale = FixedDiv (projection, ty);

		// [Nugget] Sprite scaling
		const fixed_t mscale = FixedMul(xscale, info_scale_mult);

		mipmap = !voxel_mipmapping      ? 0
		       : (mscale > FRACUNIT/2)  ? 0
		       : (mscale > FRACUNIT/4)  ? 1
		       : (mscale > FRACUNIT/8)  ? 2
		       : (mscale > FRACUNIT/16) ? 3
		       :                          4;

		mipmap = MIN(mipmap, num_mipmaps - 1);
	}

	static const fixed_t MIPMAP_SCALE_MULT[] = {
		FRACUNIT, FRACUNIT * 2, FRACUNIT * 4, FRACUNIT * 8, FRACUNIT * 16
	};

	struct Voxel * v = all_voxels[spr][frame].mipmaps[mipmap];
	fixed_t scale_mult = MIPMAP_SCALE_MULT[mipmap];

	// [Nugget] Sprite scaling
	scale_mult = FixedMul(scale_mult, info_scale_mult);

	const fixed_t orig_scale = xscale;

	if (ADJUST_ASPECT())
	{ xscale *= aspect_v_factor; }

	switch (VX_RotateModeForThing (thing))
	{
		case 1:
			angle = viewangle + ANG180;
			break;

		case 2:
			angle = R_PointToAngle (gx, gy) + ANG180;
			break;

		case 3:
			angle = VX_GetItemRotationAngle ();
			break;
	}

	angle_t ang2 = ANG180 - viewangle + angle;

	// unit vector from top-left corner toward top-right corner
	fixed_t c = FixedMul(finecosine[ang2 >> ANGLETOFINESHIFT], scale_mult);
	fixed_t s = FixedMul(finesine  [ang2 >> ANGLETOFINESHIFT], scale_mult);

	// compute coord of top-left corner (transformed)
	fixed_t xp = v->x_pivot;
	fixed_t yp = v->y_pivot;

	fixed_t TL_x = tx - FixedMul (xp, c) - FixedMul (yp, s);
	fixed_t TL_y = ty - FixedMul (xp, s) + FixedMul (yp, c);

	// compute X coords of the other corners
	fixed_t xs = v->x_size;
	fixed_t ys = v->y_size;

	fixed_t BL_x = TL_x + (ys * s);
	fixed_t BL_y = TL_y - (ys * c);

	fixed_t TR_x = TL_x + (xs * c);
	fixed_t TR_y = TL_y + (xs * s);

	fixed_t BR_x = BL_x + (xs * c);
	fixed_t BR_y = BL_y + (xs * s);

	// compute minimum and maximum X coord
	int x1 = viewwidth;
	int x2 = -1;

	int i;
	for (i = 0 ; i < 4 ; i++)
	{
		fixed_t cx = (i == 0) ? BL_x : (i == 1) ? BR_x : (i == 2) ? TL_x : TR_x;
		fixed_t cy = (i == 0) ? BL_y : (i == 1) ? BR_y : (i == 2) ? TL_y : TR_y;

		// when any corner is behind the viewplane, expand to whole screen
		if (cy < FRACUNIT)
		{
			// is it outside the view frustum?
			if (! VX_CheckFrustum (TL_x, TL_y, BL_x, BL_y, BR_x, BR_y, TR_x, TR_y))
				return true;

			x1 = 0;
			x2 = viewwidth - 1;
			break;
		}
		else
		{
			int64_t sx = centerxfrac + FixedMul64 (cx, FixedDiv (projection, cy));

			int isx = sx >> FRACBITS;

			if (isx < x1) x1 = isx;
			if (isx > x2) x2 = isx;
		}
	}

	// clip X range to the screen
	if (x1 < 0)           x1 = 0;
	if (x2 > viewwidth-1) x2 = viewwidth-1;

	// fully clipped?
	if (x1 > x2)
		return true;

	// create the VisVoxel...
	int voxel_index = VX_NewVisVoxel ();
	struct VisVoxel * vv = &visvoxels[voxel_index];

	vv->model  = v;
	vv->angle  = angle;

	vv->TL_x = TL_x;
	vv->TL_y = TL_y;
	vv->c    = c;
	vv->s    = s;

	vv->scale_mult = scale_mult;

	// create the vissprite...
	vissprite_t * vis = R_NewVisSprite ();
	vis->voxel_index = voxel_index;

	vis->heightsec = thing->subsector->sector->heightsec;

	vis->mobjflags = thing->flags;
	vis->mobjflags2 = thing->flags2;
	vis->mobjflags_extra = thing->flags_extra;
	vis->scale = xscale;

	vis->gx  = gx;
	vis->gy  = gy;
	vis->gz  = gz;
	vis->gzt = gz + FixedMul(v->z_pivot, scale_mult);

	vis->x1 = x1;
	vis->x2 = x2;

	// [Nugget]
	vis->yscale = vis->scale;
	vis->lightnum = lightlevel_override >> LIGHTSEGSHIFT;
	vis->flags = 0;

	// get light level...
	vis->tint = GetThingTint(thing, thing->subsector->sector);

	// [Nugget] Thing lighting
	if (thing->tint >= 0) { vis->flags |= VSF_OWN_TINT; }

	// [Nugget] Dithered lighting
	boolean do_dithered_lighting = false;

	if (vis->mobjflags & MF_SHADOW)
	{
		vis->colormap[0] = vis->colormap[1] = 0;
	}
	else if (fixedcolormapoffset)
	{
		vis->colormap[0] = vis->colormap[1] = fixedcolormapoffset;
	}
	else if (thing->frame & FF_FULLBRIGHT)
	{
		vis->colormap[0] = vis->colormap[1] = 0;

		vis->flags |= VSF_FULLBRIGHT; // [Nugget]
	}
	else
	{
		// diminished light

		int lightnum;

		// [Nugget] Thing lighting
		if (STRICTMODE(thing_lighting_mode) == THINGLIGHTING_HITBOX)
		{
			lightnum = R_CalculateHitboxLightLevel(vis->gx, vis->gy, thing->radius, false)
			           >> LIGHTSEGSHIFT;
		}
		else
		{
			lightnum = (demo_version >= DV_MBF)
			         ? (lightlevel_override >> LIGHTSEGSHIFT)
			         : (thing->subsector->sector->lightlevel >> LIGHTSEGSHIFT);
		}

		lightnum += extralight;
		lightnum = CLAMP(lightnum, 0, LIGHTLEVELS - 1);

		const int *const spritelightoffsets = scalelightoffset[lightnum];
		const int index = STRICTMODE(!diminishing_lighting) // [Nugget]
		                  ? 0 : R_GetLightIndex(xscale, 0);

		vis->colormap[0] = spritelightoffsets[index];
		vis->colormap[1] = 0;

		// [Nugget] Dithered lighting
		if (dithered_lighting)
		{
			voxellight_ditherlevel = scalelight_ditherlevel[lightnum];
			voxellight_nextcolormap = scalelight_nextcolormap[lightnum];

			if (index < MAXLIGHTSCALE-1)
			{
				do_dithered_lighting = true;

				vis->nextcolormap[0] = voxellight_nextcolormap[index];
				vis->nextcolormap[1] = vis->colormap[1];

				vis->ditherlevel = voxellight_ditherlevel[dc_rawlightindex >> LIGHTSCALEDITHERSHIFT];
			}
		}

		vis->lightnum = lightnum; // [Nugget]
	}

	// [Nugget] Dithered lighting
	if (!do_dithered_lighting)
	{
		vis->nextcolormap[0] = vis->colormap[0];
		vis->nextcolormap[1] = vis->colormap[1];

		vis->ditherlevel = 0;
	}

	// ID24 per-state tranmap
	// tranmaps do not work with Voxels yet
	vis->tranmap = NULL;

	vis->brightmap = R_BrightmapForSprite(thing->sprite);
	vis->color = thing->bloodcolor;

	// [Alaux] Lock crosshair on target
	if (STRICTMODE(hud_crosshair_lockon) && thing == crosshair_target)
	{
		int x = (centerxfrac + FixedMul(tx, orig_scale)) >> FRACBITS;
		// [Nugget] Removed `actualheight`
		int y = (centeryfrac + FixedMul(viewz - gz - crosshair_target->height / 2, xscale)) >> FRACBITS;
		x = clampi(x, 0, viewwidth - 1);
		y = clampi(y, 0, viewheight - 1);
		HU_UpdateCrosshairLock(x, y);
		crosshair_target = NULL; // Don't update it again until next tic
	}

	return true;
}

//------------------------------------------------------------------------

// camera position in model space
static fixed_t  vx_eye_x;
static fixed_t  vx_eye_y;

// [Nugget] Factored out
static void (*DrawColumnCubesLoop)(
	const vissprite_t *const spr,
	const struct Voxel *const v,
	const int ofs1,
	const int ofs2,
	const fixed_t Ax,
	const fixed_t Bx,
	const fixed_t Cx,
	const fixed_t Dx,
	const fixed_t A_xscale,
	const fixed_t B_xscale,
	const fixed_t C_xscale,
	const fixed_t D_xscale,
	const fixed_t scale_mult,
	const fixed_t gzt,
	const byte A_face,
	const byte B_face,
	const boolean shadow,
	fixed_t ux,
	const fixed_t ux2,
	const boolean do_voxel_radial_fog
) = NULL;

// [Nugget] Voxel rendering mode: rename
static void VX_DrawColumnCubes (vissprite_t * spr, int x, int y)
{
	struct VisVoxel * vv = &visvoxels[spr->voxel_index];
	struct Voxel    * v  = vv->model;

	int ofs1 = v->offsets[y     * v->x_size + x];
	int ofs2 = v->offsets[(y+1) * v->x_size + x];

	if (! (ofs1 < ofs2))
		return;

	// determine where camera is in relation to this column
	int qu_x = vx_eye_x < (x << FRACBITS) ? 0 : vx_eye_x < ((x+1) << FRACBITS) ? 1 : 2;
	int qu_y = vx_eye_y < (y << FRACBITS) ? 0 : vx_eye_y < ((y+1) << FRACBITS) ? 1 : 2;

	int quadrant = qu_y * 3 + qu_x;

	if (quadrant == 4)
		return;

	// determine transformed 2D coordinates of the corners.
	// A should be left-most on the screen, B in the middle (at the front),
	// C is the right-most, and D is at the back.
	//
	//       D
	//      / \          D-----C
	//     /   \         |     |
	//    A     C        |     |
	//     \   /         |     |
	//      \ /          A-----B
	//       B
	//
	// ------------------------------- viewplane
	//              ^
	//              |
	//             eye
	//
	// it is possible that B is the right-most corner, and C is at the
	// back and left from B (or has same X coord).  we may also have D
	// with same X coord as A.

	fixed_t c = vv->c;
	fixed_t s = vv->s;

	// the order here is: TL, BL, BR, TR.
	fixed_t tx[4];
	fixed_t ty[4];

	tx[0] = vv->TL_x + x * c + y * s;
	ty[0] = vv->TL_y + x * s - y * c;

	tx[1] = tx[0] + s;
	ty[1] = ty[0] - c;

	tx[2] = tx[1] + c;
	ty[2] = ty[1] + s;

	tx[3] = tx[0] + c;
	ty[3] = ty[0] + s;

	static const int A_corners[9] = { 3, 3, 2, 0, -1, 2, 0, 1, 1 };

	int idx = A_corners[quadrant];

	fixed_t Ax = tx[idx];
	fixed_t Ay = ty[idx];  idx = (idx + 1) & 3;

	fixed_t Bx = tx[idx];
	fixed_t By = ty[idx];  idx = (idx + 1) & 3;

	fixed_t Cx = tx[idx];
	fixed_t Cy = ty[idx];  idx = (idx + 1) & 3;

	fixed_t Dx = tx[idx];
	fixed_t Dy = ty[idx];

	// skip any part which is behind the viewplane
	if (By < VX_MINZ || Ay < VX_MINZ || Cy < VX_MINZ || Dy < VX_MINZ)
		return;

	fixed_t A_xscale = FixedDiv (projection, Ay);
	fixed_t B_xscale = FixedDiv (projection, By);
	fixed_t C_xscale = FixedDiv (projection, Cy);
	fixed_t D_xscale = FixedDiv (projection, Dy);

	fixed_t scale_mult = vv->scale_mult;

	const fixed_t gzt = FixedDiv(spr->gzt - viewz, scale_mult);

	if (ADJUST_ASPECT())
	{
		scale_mult *= aspect_v_factor;
	}

	Ax = centerxfrac + FixedMul (Ax, A_xscale);
	Bx = centerxfrac + FixedMul (Bx, B_xscale);
	Cx = centerxfrac + FixedMul (Cx, C_xscale);
	Dx = centerxfrac + FixedMul (Dx, D_xscale);

	static const byte A_faces[9] = { F_BACK, F_BACK, F_RIGHT, F_LEFT, 0, F_RIGHT, F_LEFT, F_FRONT, F_FRONT };
	static const byte B_faces[9] = { F_LEFT, 0, F_BACK, 0, 0, 0, F_FRONT, 0, F_RIGHT };

	byte A_face = A_faces[quadrant];
	byte B_face = B_faces[quadrant];

	boolean shadow = ((spr->mobjflags & MF_SHADOW) != 0);

	// iterate over screen columns
	fixed_t ux = ((Ax - 1) | FRACMASK) + 1;

	const fixed_t ux2 = MAX(Cx, Bx); // [Nugget] Calculate once

	// [Nugget] Thing lighting, radial fog, dithered lighting /-----------------

	boolean do_voxel_radial_fog = false;

	if (!(spr->flags & VSF_NO_PERC) && !shadow && !fixedcolormapoffset)
	{
		do_voxel_radial_fog = do_radial_fog && !(spr->flags & VSF_FULLBRIGHT);

		if (STRICTMODE(thing_lighting_mode) == THINGLIGHTING_PERCOLUMN)
		{
			const fixed_t xofs = FixedMul(((x << FRACBITS) + FRACUNIT/2) - v->x_pivot, vv->scale_mult),
			              yofs = FixedMul(((y << FRACBITS) + FRACUNIT/2) - v->y_pivot, vv->scale_mult);

			const int fineangle = (vv->angle + ANG90) >> ANGLETOFINESHIFT;

			const fixed_t cosine = finecosine[fineangle],
			                sine =   finesine[fineangle];

			const fixed_t gx = spr->gx + FixedMul(xofs, cosine) + FixedMul(yofs,   sine),
			              gy = spr->gy + FixedMul(xofs,   sine) - FixedMul(yofs, cosine);

			const boolean own_tint = spr->flags & VSF_OWN_TINT;

			int lightnum, tint = 0, *const tint_p = own_tint ? NULL : &tint;

			R_GetLightLevelAndTintInPoint(gx, gy, false, &lightnum, tint_p);

			lightnum = (spr->flags & VSF_FULLBRIGHT)
			         ? LIGHTLEVELS-1
			         : (lightnum >> LIGHTSEGSHIFT) + extralight;

			spr->lightnum = lightnum = CLAMP(lightnum, 0, LIGHTLEVELS-1);

			if (!own_tint) { spr->tint = tint; }

			if (!do_voxel_radial_fog)
			{
				const fixed_t scale = B_xscale * aspect_v_factor;

				const int lightindex = STRICTMODE(!diminishing_lighting)
				                       ? 0 : R_GetLightIndex(scale, 0);

				spr->colormap[0] = scalelightoffset[lightnum][lightindex];

				if (dithered_lighting)
				{
					if (lightindex < MAXLIGHTSCALE-1)
					{
						spr->nextcolormap[0] = scalelight_nextcolormap[lightnum][lightindex];
						R_SetDitherPattern(scalelight_ditherlevel[lightnum][dc_rawlightindex >> LIGHTSCALEDITHERSHIFT]);
					}
					else { R_SetDitherPattern(0); }
				}
			}
			else {
				voxellightoffset = scalelightoffset[lightnum];

				if (dithered_lighting)
				{
					voxellight_ditherlevel = scalelight_ditherlevel[lightnum];
					voxellight_nextcolormap = scalelight_nextcolormap[lightnum];
				}
			}
		}
		else if (do_voxel_radial_fog)
		{
			voxellightoffset = scalelightoffset[spr->lightnum];

			if (dithered_lighting)
			{
				voxellight_ditherlevel = scalelight_ditherlevel[spr->lightnum];
				voxellight_nextcolormap = scalelight_nextcolormap[spr->lightnum];
			}
		}
		else if (dithered_lighting) { R_SetDitherPattern(spr->ditherlevel); }
	}

	// [Nugget] ---------------------------------------------------------------/

	DrawColumnCubesLoop(
		spr,
		v,
		ofs1, ofs2,
		Ax,
		Bx,
		Cx,
		Dx,
		A_xscale,
		B_xscale,
		C_xscale,
		D_xscale,
		scale_mult,
		gzt,
		A_face,
		B_face,
		shadow,
		ux,
		ux2,
		do_voxel_radial_fog
	);
}

static void DrawColumnCubesLoop8(
	const vissprite_t *const spr,
	const struct Voxel *const v,
	const int ofs1,
	const int ofs2,
	const fixed_t Ax,
	const fixed_t Bx,
	const fixed_t Cx,
	const fixed_t Dx,
	const fixed_t A_xscale,
	const fixed_t B_xscale,
	const fixed_t C_xscale,
	const fixed_t D_xscale,
	const fixed_t scale_mult,
	const fixed_t gzt,
	const byte A_face,
	const byte B_face,
	const boolean shadow,
	fixed_t ux,
	const fixed_t ux2,
	const boolean do_voxel_radial_fog
) {
	const int linesize = video.pitch;
	pixel_t * dest = I_VideoBuffer + (viewwindowx * linesize) + viewwindowy;

	const lighttable_t *thiscolormap =
		(spr->tint >= 0) ? colormaps[spr->tint] : fullcolormap;

	const lighttable_t *colormap[2];

	colormap[0] = thiscolormap + spr->colormap[0];
	colormap[1] = thiscolormap + spr->colormap[1];

	const fixed_t
		A_scalestep = FixedDiv(B_xscale - A_xscale, Bx - Ax),
		B_scalestep = FixedDiv(C_xscale - B_xscale, Cx - Bx);

	const fixed_t
		A_wscalestep = FixedDiv(D_xscale - A_xscale, Dx - Ax),
		D_wscalestep = FixedDiv(C_xscale - D_xscale, Cx - Dx),
		C_wscalestep = FixedDiv(B_xscale - C_xscale, Bx - Cx);

	for (; ux < ux2 ; ux += FRACUNIT)
	{
		// clip horizontally
		if (ux >= ((spr->x2 + 1) << FRACBITS)) break;
		if (ux <  ((spr->x1    ) << FRACBITS)) continue;

		fixed_t clip_y1 =  ((int)mceilingclip[ux >> FRACBITS] + 1) << FRACBITS;
		fixed_t clip_y2 = (((int)mfloorclip  [ux >> FRACBITS]    ) << FRACBITS) - 1;

		fixed_t scale;
		fixed_t iscale;

		if (ux > Bx)
			scale = B_xscale + FixedMul(B_scalestep, ux - Bx);
		else
			scale = A_xscale + FixedMul(A_scalestep, ux - Ax);

		// [Nugget] Radial fog
		if (do_voxel_radial_fog)
		{
			const fixed_t rscale = scale * aspect_v_factor;
			colormap[0] = thiscolormap + voxellightoffset[R_GetLightIndex(rscale, ux >> FRACBITS)];
		}

		scale = FixedMul(scale, scale_mult);
		iscale = FixedDiv (FRACUNIT, scale);

		const byte * slab = &v->data[ofs1];
		const byte * end  = &v->data[ofs2];

		byte top, len, face;

		for (; slab < end ; slab += len)
		{
			top  = *slab++;
			len  = *slab++;
			face = *slab++;

			fixed_t top_z = gzt - (top << FRACBITS);

			fixed_t uy1 = centeryfrac - FixedMul (top_z, scale);
			fixed_t uy2 = uy1 + (fixed_t) len * scale;
			fixed_t uy0 = uy1;

			// clip the slab vertically
			if (uy1 >= clip_y2) uy1 = clip_y2;
			if (uy2 <= clip_y1) uy2 = clip_y1;

			if (uy1 < clip_y1) uy1 = clip_y1;
			if (uy2 > clip_y2) uy2 = clip_y2;

			boolean has_side = ((face & (ux > Bx ? B_face : A_face)) != 0
                          && uy1 < clip_y2 && uy2 > clip_y1);

			// handle the fuzz effect for Spectres
			if (shadow)
			{
				if (! has_side)
					continue;

				dc_x  = ux  >> FRACBITS;
				dc_yl = uy1 >> FRACBITS;
				dc_yh = uy2 >> FRACBITS;

				if (dc_yl <= dc_yh)
					R_DrawFuzzColumn ();

				continue;
			}

			boolean has_top    = ((face & F_TOP) && top_z < 0);
			boolean has_bottom = ((face & F_BOTTOM) && top_z > ((int)len << FRACBITS));

			fixed_t wscale = 0;

			if (has_top || has_bottom)
			{
				if (ux > Cx)
					wscale = C_xscale + FixedMul(C_wscalestep, ux - Cx);
				else if (ux > Dx)
					wscale = D_xscale + FixedMul(D_wscalestep, ux - Dx);
				else
					wscale = A_xscale + FixedMul(A_wscalestep, ux - Ax);

				wscale = FixedMul(wscale, scale_mult);
			}

			if (has_top)
			{
				fixed_t uy = centeryfrac - FixedMul (top_z, wscale);

				uy = ((uy - 1) | FRACMASK) + 1;

				if (uy < clip_y1)
					uy = clip_y1;

				byte src = slab[0];
				pixel_t pix = colormap[spr->brightmap[src]][dc_translation[src]]; // [Nugget] Translation

				for (; uy < uy1 ; uy += FRACUNIT)
				{
					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix;
				}
			}
			else if (has_bottom)
			{
				fixed_t uy = centeryfrac - FixedMul (top_z - ((int)len << FRACBITS), wscale);

				if (uy > clip_y2)
					uy = clip_y2;

				byte src = slab[len - 1];
				pixel_t pix = colormap[spr->brightmap[src]][dc_translation[src]]; // [Nugget] Translation

				for (; uy > uy2 ; uy -= FRACUNIT)
				{
					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix;
				}
			}

			if (has_side)
			{
				fixed_t uy = ((uy1 - 1) | FRACMASK) + 1;

				for (; uy <= uy2 ; uy += FRACUNIT)
				{
					int i = (((uy - uy0) >> FRACBITS) * iscale) >> FRACBITS;

					if (i < 0)    i = 0;
					if (i >= len) i = len - 1;

					byte src = slab[i];
					pixel_t pix = colormap[spr->brightmap[src]][dc_translation[src]]; // [Nugget] Translation

					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix;
				}
			}
		}
	}
}

static void DrawColumnCubesLoop32(
	const vissprite_t *const spr,
	const struct Voxel *const v,
	const int ofs1,
	const int ofs2,
	const fixed_t Ax,
	const fixed_t Bx,
	const fixed_t Cx,
	const fixed_t Dx,
	const fixed_t A_xscale,
	const fixed_t B_xscale,
	const fixed_t C_xscale,
	const fixed_t D_xscale,
	const fixed_t scale_mult,
	const fixed_t gzt,
	const byte A_face,
	const byte B_face,
	const boolean shadow,
	fixed_t ux,
	const fixed_t ux2,
	const boolean do_voxel_radial_fog
) {
	const int linesize = video.pitch;
	pixel32_t * dest = I_VideoBuffer32 + (viewwindowx * linesize) + viewwindowy;

	const lighttable32_t *thiscolormap =
		(spr->tint >= 0) ? colormaps32[spr->tint] : fullcolormap32;

	const lighttable32_t *colormap[2];

	colormap[0] = thiscolormap + spr->colormap[0];
	colormap[1] = thiscolormap + spr->colormap[1];

	const fixed_t
		A_scalestep = FixedDiv(B_xscale - A_xscale, Bx - Ax),
		B_scalestep = FixedDiv(C_xscale - B_xscale, Cx - Bx);

	const fixed_t
		A_wscalestep = FixedDiv(D_xscale - A_xscale, Dx - Ax),
		D_wscalestep = FixedDiv(C_xscale - D_xscale, Cx - Dx),
		C_wscalestep = FixedDiv(B_xscale - C_xscale, Bx - Cx);

	for (; ux < ux2 ; ux += FRACUNIT)
	{
		if (ux >= ((spr->x2 + 1) << FRACBITS)) break;
		if (ux <  ((spr->x1    ) << FRACBITS)) continue;

		fixed_t clip_y1 =  ((int)mceilingclip[ux >> FRACBITS] + 1) << FRACBITS;
		fixed_t clip_y2 = (((int)mfloorclip  [ux >> FRACBITS]    ) << FRACBITS) - 1;

		fixed_t scale;
		fixed_t iscale;

		if (ux > Bx)
			scale = B_xscale + FixedMul(B_scalestep, ux - Bx);
		else
			scale = A_xscale + FixedMul(A_scalestep, ux - Ax);

		// [Nugget] Radial fog
		if (do_voxel_radial_fog)
		{
			const fixed_t rscale = scale * aspect_v_factor;
			colormap[0] = thiscolormap + voxellightoffset[R_GetLightIndex(rscale, ux >> FRACBITS)];
		}

		scale = FixedMul(scale, scale_mult);
		iscale = FixedDiv (FRACUNIT, scale);

		const byte * slab = &v->data[ofs1];
		const byte * end  = &v->data[ofs2];

		byte top, len, face;

		for (; slab < end ; slab += len)
		{
			top  = *slab++;
			len  = *slab++;
			face = *slab++;

			fixed_t top_z = gzt - (top << FRACBITS);

			fixed_t uy1 = centeryfrac - FixedMul (top_z, scale);
			fixed_t uy2 = uy1 + (fixed_t) len * scale;
			fixed_t uy0 = uy1;

			if (uy1 >= clip_y2) uy1 = clip_y2;
			if (uy2 <= clip_y1) uy2 = clip_y1;

			if (uy1 < clip_y1) uy1 = clip_y1;
			if (uy2 > clip_y2) uy2 = clip_y2;

			boolean has_side = ((face & (ux > Bx ? B_face : A_face)) != 0
                          && uy1 < clip_y2 && uy2 > clip_y1);

			if (shadow)
			{
				if (! has_side)
					continue;

				dc_x  = ux  >> FRACBITS;
				dc_yl = uy1 >> FRACBITS;
				dc_yh = uy2 >> FRACBITS;

				if (dc_yl <= dc_yh)
					R_DrawFuzzColumn ();

				continue;
			}

			boolean has_top    = ((face & F_TOP) && top_z < 0);
			boolean has_bottom = ((face & F_BOTTOM) && top_z > ((int)len << FRACBITS));

			fixed_t wscale = 0;

			if (has_top || has_bottom)
			{
				if (ux > Cx)
					wscale = C_xscale + FixedMul(C_wscalestep, ux - Cx);
				else if (ux > Dx)
					wscale = D_xscale + FixedMul(D_wscalestep, ux - Dx);
				else
					wscale = A_xscale + FixedMul(A_wscalestep, ux - Ax);

				wscale = FixedMul(wscale, scale_mult);
			}

			if (has_top)
			{
				fixed_t uy = centeryfrac - FixedMul (top_z, wscale);

				uy = ((uy - 1) | FRACMASK) + 1;

				if (uy < clip_y1)
					uy = clip_y1;

				byte src = slab[0];
				pixel32_t pix = colormap[spr->brightmap[src]][dc_translation[src]]; // [Nugget] Translation

				for (; uy < uy1 ; uy += FRACUNIT)
				{
					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix;
				}
			}
			else if (has_bottom)
			{
				fixed_t uy = centeryfrac - FixedMul (top_z - ((int)len << FRACBITS), wscale);

				if (uy > clip_y2)
					uy = clip_y2;

				byte src = slab[len - 1];
				pixel32_t pix = colormap[spr->brightmap[src]][dc_translation[src]]; // [Nugget] Translation

				for (; uy > uy2 ; uy -= FRACUNIT)
				{
					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix;
				}
			}

			if (has_side)
			{
				fixed_t uy = ((uy1 - 1) | FRACMASK) + 1;

				for (; uy <= uy2 ; uy += FRACUNIT)
				{
					int i = (((uy - uy0) >> FRACBITS) * iscale) >> FRACBITS;

					if (i < 0)    i = 0;
					if (i >= len) i = len - 1;

					byte src = slab[i];
					pixel32_t pix = colormap[spr->brightmap[src]][dc_translation[src]]; // [Nugget] Translation

					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix;
				}
			}
		}
	}
}

// [Nugget] Dithered lighting /-----------------------------------------------

static void DrawColumnCubesLoopDithered8(
	const vissprite_t *const spr,
	const struct Voxel *const v,
	const int ofs1,
	const int ofs2,
	const fixed_t Ax,
	const fixed_t Bx,
	const fixed_t Cx,
	const fixed_t Dx,
	const fixed_t A_xscale,
	const fixed_t B_xscale,
	const fixed_t C_xscale,
	const fixed_t D_xscale,
	const fixed_t scale_mult,
	const fixed_t gzt,
	const byte A_face,
	const byte B_face,
	const boolean shadow,
	fixed_t ux,
	const fixed_t ux2,
	const boolean do_voxel_radial_fog
) {
	const int linesize = video.pitch;
	pixel_t * dest = I_VideoBuffer + (viewwindowx * linesize) + viewwindowy;

	const lighttable_t *thiscolormap =
		(spr->tint >= 0) ? colormaps[spr->tint] : fullcolormap;

	const lighttable_t *colormap[2][2];

	colormap[0][0] = thiscolormap + spr->colormap[0];
	colormap[0][1] = thiscolormap + spr->colormap[1];
	colormap[1][0] = thiscolormap + spr->nextcolormap[0];
	colormap[1][1] = thiscolormap + spr->nextcolormap[1];

	const fixed_t
		A_scalestep = FixedDiv(B_xscale - A_xscale, Bx - Ax),
		B_scalestep = FixedDiv(C_xscale - B_xscale, Cx - Bx);

	const fixed_t
		A_wscalestep = FixedDiv(D_xscale - A_xscale, Dx - Ax),
		D_wscalestep = FixedDiv(C_xscale - D_xscale, Cx - Dx),
		C_wscalestep = FixedDiv(B_xscale - C_xscale, Bx - Cx);

	for (; ux < ux2 ; ux += FRACUNIT)
	{
		if (ux >= ((spr->x2 + 1) << FRACBITS)) break;
		if (ux <  ((spr->x1    ) << FRACBITS)) continue;

		fixed_t clip_y1 =  ((int)mceilingclip[ux >> FRACBITS] + 1) << FRACBITS;
		fixed_t clip_y2 = (((int)mfloorclip  [ux >> FRACBITS]    ) << FRACBITS) - 1;

		fixed_t scale;
		fixed_t iscale;

		if (ux > Bx)
			scale = B_xscale + FixedMul(B_scalestep, ux - Bx);
		else
			scale = A_xscale + FixedMul(A_scalestep, ux - Ax);

		// [Nugget] Radial fog
		if (do_voxel_radial_fog)
		{
			const fixed_t rscale = scale * aspect_v_factor;
			const int index = R_GetLightIndex(rscale, ux >> FRACBITS);

			colormap[0][0] = thiscolormap + voxellightoffset[index];

			if (index < MAXLIGHTSCALE-1)
			{
				colormap[1][0] = thiscolormap + voxellight_nextcolormap[index];
				R_SetDitherPattern(voxellight_ditherlevel[dc_rawlightindex >> LIGHTSCALEDITHERSHIFT]);
			}
			else { R_SetDitherPattern(0); }
		}

		scale = FixedMul(scale, scale_mult);
		iscale = FixedDiv (FRACUNIT, scale);

		const byte * slab = &v->data[ofs1];
		const byte * end  = &v->data[ofs2];

		byte top, len, face;

		byte const dy = (ux >> FRACBITS) & DITHER_PATTERN_HEIGHT_MASK;
		const byte *const dither_pattern_row = dither_pattern[dy];

		for (; slab < end ; slab += len)
		{
			top  = *slab++;
			len  = *slab++;
			face = *slab++;

			fixed_t top_z = gzt - (top << FRACBITS);

			fixed_t uy1 = centeryfrac - FixedMul (top_z, scale);
			fixed_t uy2 = uy1 + (fixed_t) len * scale;
			fixed_t uy0 = uy1;

			if (uy1 >= clip_y2) uy1 = clip_y2;
			if (uy2 <= clip_y1) uy2 = clip_y1;

			if (uy1 < clip_y1) uy1 = clip_y1;
			if (uy2 > clip_y2) uy2 = clip_y2;

			boolean has_side = ((face & (ux > Bx ? B_face : A_face)) != 0
                          && uy1 < clip_y2 && uy2 > clip_y1);

			if (shadow)
			{
				if (! has_side)
					continue;

				dc_x  = ux  >> FRACBITS;
				dc_yl = uy1 >> FRACBITS;
				dc_yh = uy2 >> FRACBITS;

				if (dc_yl <= dc_yh)
					R_DrawFuzzColumn ();

				continue;
			}

			boolean has_top    = ((face & F_TOP) && top_z < 0);
			boolean has_bottom = ((face & F_BOTTOM) && top_z > ((int)len << FRACBITS));

			fixed_t wscale = 0;

			if (has_top || has_bottom)
			{
				if (ux > Cx)
					wscale = C_xscale + FixedMul(C_wscalestep, ux - Cx);
				else if (ux > Dx)
					wscale = D_xscale + FixedMul(D_wscalestep, ux - Dx);
				else
					wscale = A_xscale + FixedMul(A_wscalestep, ux - Ax);

				wscale = FixedMul(wscale, scale_mult);
			}

			if (has_top)
			{
				fixed_t uy = centeryfrac - FixedMul (top_z, wscale);

				uy = ((uy - 1) | FRACMASK) + 1;

				if (uy < clip_y1)
					uy = clip_y1;

				byte dx = (uy >> FRACBITS) & DITHER_PATTERN_WIDTH_MASK;

				const byte src = slab[0];
				const pixel_t pix[2] = {
					colormap[0][spr->brightmap[src]][dc_translation[src]],
					colormap[1][spr->brightmap[src]][dc_translation[src]]
				};

				for (; uy < uy1 ; uy += FRACUNIT)
				{
					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix[dither_pattern_row[dx]];
					dx = (dx + 1) & DITHER_PATTERN_WIDTH_MASK;
				}
			}
			else if (has_bottom)
			{
				fixed_t uy = centeryfrac - FixedMul (top_z - ((int)len << FRACBITS), wscale);

				if (uy > clip_y2)
					uy = clip_y2;

				byte dx = (uy >> FRACBITS) & DITHER_PATTERN_WIDTH_MASK;

				const byte src = slab[len - 1];
				const pixel_t pix[2] = {
					colormap[0][spr->brightmap[src]][dc_translation[src]],
					colormap[1][spr->brightmap[src]][dc_translation[src]]
				};

				for (; uy > uy2 ; uy -= FRACUNIT)
				{
					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix[dither_pattern_row[dx]];
					dx = (dx + 1) & DITHER_PATTERN_WIDTH_MASK;
				}
			}

			if (has_side)
			{
				fixed_t uy = ((uy1 - 1) | FRACMASK) + 1;
				byte dx = (uy >> FRACBITS) & DITHER_PATTERN_WIDTH_MASK;

				for (; uy <= uy2 ; uy += FRACUNIT)
				{
					int i = (((uy - uy0) >> FRACBITS) * iscale) >> FRACBITS;

					if (i < 0)    i = 0;
					if (i >= len) i = len - 1;

					const byte src = slab[i];
					const pixel_t pix = colormap[dither_pattern_row[dx]][spr->brightmap[src]][dc_translation[src]];

					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix;
					dx = (dx + 1) & DITHER_PATTERN_WIDTH_MASK;
				}
			}
		}
	}
}

static void DrawColumnCubesLoopDithered32(
	const vissprite_t *const spr,
	const struct Voxel *const v,
	const int ofs1,
	const int ofs2,
	const fixed_t Ax,
	const fixed_t Bx,
	const fixed_t Cx,
	const fixed_t Dx,
	const fixed_t A_xscale,
	const fixed_t B_xscale,
	const fixed_t C_xscale,
	const fixed_t D_xscale,
	const fixed_t scale_mult,
	const fixed_t gzt,
	const byte A_face,
	const byte B_face,
	const boolean shadow,
	fixed_t ux,
	const fixed_t ux2,
	const boolean do_voxel_radial_fog
) {
	const int linesize = video.pitch;
	pixel32_t * dest = I_VideoBuffer32 + (viewwindowx * linesize) + viewwindowy;

	const lighttable32_t *thiscolormap =
		(spr->tint >= 0) ? colormaps32[spr->tint] : fullcolormap32;

	const lighttable32_t *colormap[2][2];

	colormap[0][0] = thiscolormap + spr->colormap[0];
	colormap[0][1] = thiscolormap + spr->colormap[1];
	colormap[1][0] = thiscolormap + spr->nextcolormap[0];
	colormap[1][1] = thiscolormap + spr->nextcolormap[1];

	const fixed_t
		A_scalestep = FixedDiv(B_xscale - A_xscale, Bx - Ax),
		B_scalestep = FixedDiv(C_xscale - B_xscale, Cx - Bx);

	const fixed_t
		A_wscalestep = FixedDiv(D_xscale - A_xscale, Dx - Ax),
		D_wscalestep = FixedDiv(C_xscale - D_xscale, Cx - Dx),
		C_wscalestep = FixedDiv(B_xscale - C_xscale, Bx - Cx);

	for (; ux < ux2 ; ux += FRACUNIT)
	{
		if (ux >= ((spr->x2 + 1) << FRACBITS)) break;
		if (ux <  ((spr->x1    ) << FRACBITS)) continue;

		fixed_t clip_y1 =  ((int)mceilingclip[ux >> FRACBITS] + 1) << FRACBITS;
		fixed_t clip_y2 = (((int)mfloorclip  [ux >> FRACBITS]    ) << FRACBITS) - 1;

		fixed_t scale;
		fixed_t iscale;

		if (ux > Bx)
			scale = B_xscale + FixedMul(B_scalestep, ux - Bx);
		else
			scale = A_xscale + FixedMul(A_scalestep, ux - Ax);

		// [Nugget] Radial fog
		if (do_voxel_radial_fog)
		{
			const fixed_t rscale = scale * aspect_v_factor;
			const int index = R_GetLightIndex(rscale, ux >> FRACBITS);

			colormap[0][0] = thiscolormap + voxellightoffset[index];

			if (index < MAXLIGHTSCALE-1)
			{
				colormap[1][0] = thiscolormap + voxellight_nextcolormap[index];
				R_SetDitherPattern(voxellight_ditherlevel[dc_rawlightindex >> LIGHTSCALEDITHERSHIFT]);
			}
			else { R_SetDitherPattern(0); }
		}

		scale = FixedMul(scale, scale_mult);
		iscale = FixedDiv (FRACUNIT, scale);

		const byte * slab = &v->data[ofs1];
		const byte * end  = &v->data[ofs2];

		byte top, len, face;

		byte const dy = (ux >> FRACBITS) & DITHER_PATTERN_HEIGHT_MASK;
		const byte *const dither_pattern_row = dither_pattern[dy];

		for (; slab < end ; slab += len)
		{
			top  = *slab++;
			len  = *slab++;
			face = *slab++;

			fixed_t top_z = gzt - (top << FRACBITS);

			fixed_t uy1 = centeryfrac - FixedMul (top_z, scale);
			fixed_t uy2 = uy1 + (fixed_t) len * scale;
			fixed_t uy0 = uy1;

			if (uy1 >= clip_y2) uy1 = clip_y2;
			if (uy2 <= clip_y1) uy2 = clip_y1;

			if (uy1 < clip_y1) uy1 = clip_y1;
			if (uy2 > clip_y2) uy2 = clip_y2;

			boolean has_side = ((face & (ux > Bx ? B_face : A_face)) != 0
                          && uy1 < clip_y2 && uy2 > clip_y1);

			if (shadow)
			{
				if (! has_side)
					continue;

				dc_x  = ux  >> FRACBITS;
				dc_yl = uy1 >> FRACBITS;
				dc_yh = uy2 >> FRACBITS;

				if (dc_yl <= dc_yh)
					R_DrawFuzzColumn ();

				continue;
			}

			boolean has_top    = ((face & F_TOP) && top_z < 0);
			boolean has_bottom = ((face & F_BOTTOM) && top_z > ((int)len << FRACBITS));

			fixed_t wscale = 0;

			if (has_top || has_bottom)
			{
				if (ux > Cx)
					wscale = C_xscale + FixedMul(C_wscalestep, ux - Cx);
				else if (ux > Dx)
					wscale = D_xscale + FixedMul(D_wscalestep, ux - Dx);
				else
					wscale = A_xscale + FixedMul(A_wscalestep, ux - Ax);

				wscale = FixedMul(wscale, scale_mult);
			}

			if (has_top)
			{
				fixed_t uy = centeryfrac - FixedMul (top_z, wscale);

				uy = ((uy - 1) | FRACMASK) + 1;

				if (uy < clip_y1)
					uy = clip_y1;

				byte dx = (uy >> FRACBITS) & DITHER_PATTERN_WIDTH_MASK;

				const byte src = slab[0];
				const pixel32_t pix[2] = {
					colormap[0][spr->brightmap[src]][dc_translation[src]],
					colormap[1][spr->brightmap[src]][dc_translation[src]]
				};

				for (; uy < uy1 ; uy += FRACUNIT)
				{
					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix[dither_pattern_row[dx]];
					dx = (dx + 1) & DITHER_PATTERN_WIDTH_MASK;
				}
			}
			else if (has_bottom)
			{
				fixed_t uy = centeryfrac - FixedMul (top_z - ((int)len << FRACBITS), wscale);

				if (uy > clip_y2)
					uy = clip_y2;

				byte dx = (uy >> FRACBITS) & DITHER_PATTERN_WIDTH_MASK;

				const byte src = slab[len - 1];
				const pixel32_t pix[2] = {
					colormap[0][spr->brightmap[src]][dc_translation[src]],
					colormap[1][spr->brightmap[src]][dc_translation[src]]
				};

				for (; uy > uy2 ; uy -= FRACUNIT)
				{
					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix[dither_pattern_row[dx]];
					dx = (dx + 1) & DITHER_PATTERN_WIDTH_MASK;
				}
			}

			if (has_side)
			{
				fixed_t uy = ((uy1 - 1) | FRACMASK) + 1;
				byte dx = (uy >> FRACBITS) & DITHER_PATTERN_WIDTH_MASK;

				for (; uy <= uy2 ; uy += FRACUNIT)
				{
					int i = (((uy - uy0) >> FRACBITS) * iscale) >> FRACBITS;

					if (i < 0)    i = 0;
					if (i >= len) i = len - 1;

					const byte src = slab[i];
					const pixel32_t pix = colormap[dither_pattern_row[dx]][spr->brightmap[src]][dc_translation[src]];

					dest[(ux >> FRACBITS) * linesize + (uy >> FRACBITS)] = pix;
					dx = (dx + 1) & DITHER_PATTERN_WIDTH_MASK;
				}
			}
		}
	}
}

// [Nugget] -----------------------------------------------------------------/


// [Nugget] Voxel rendering mode: new function /==============================

static void (*DrawColumnBoundedLoop)(
  const vissprite_t *const spr,
  const struct Voxel *const v,
  const int ofs1,
  const int ofs2,
  const fixed_t frontscale,
  const fixed_t backscale,
  const fixed_t midscale,
  const fixed_t imidscale,
  const fixed_t gzt,
  const byte visible_h_faces,
  const boolean shadow,
  int uxi,
  const int uxi2,
  const boolean do_voxel_radial_fog
) = NULL;

static void VX_DrawColumnBounded(vissprite_t *const spr, const int x, const int y)
{
  const struct VisVoxel *const vv = &visvoxels[spr->voxel_index];
  const struct Voxel    *const v  = vv->model;

  const int ofs1 = v->offsets[ y    * v->x_size + x];
  const int ofs2 = v->offsets[(y+1) * v->x_size + x];

  if (!(ofs1 < ofs2)) { return; }

  const int qu_x = vx_eye_x < IntToFixed(x) ? 0 : vx_eye_x < IntToFixed(x+1) ? 1 : 2;
  const int qu_y = vx_eye_y < IntToFixed(y) ? 0 : vx_eye_y < IntToFixed(y+1) ? 1 : 2;

  const int quadrant = qu_y * 3 + qu_x;

  if (quadrant == 4) { return; }

  const fixed_t c = vv->c;
  const fixed_t s = vv->s;

  fixed_t tx[4];
  fixed_t ty[4];

  tx[0] = vv->TL_x + x * c + y * s;
  ty[0] = vv->TL_y + x * s - y * c;

  tx[1] = tx[0] + s;
  ty[1] = ty[0] - c;

  tx[2] = tx[1] + c;
  ty[2] = ty[1] + s;

  tx[3] = tx[0] + c;
  ty[3] = ty[0] + s;

  static const int A_corners[9] = { 3, 3, 2, 0, -1, 2, 0, 1, 1 };

  int idx = A_corners[quadrant];

  fixed_t       Ax = tx[idx];
  fixed_t const Ay = ty[idx];
  idx = (idx + 1) & 3;

  fixed_t       Bx = tx[idx];
  fixed_t const By = ty[idx];
  idx = (idx + 1) & 3;

  if (By < VX_MINZ) { return; }

  fixed_t       Cx = tx[idx];
  fixed_t const Cy = ty[idx];
  idx = (idx + 1) & 3;

  fixed_t const Dy = ty[idx];

  const fixed_t
    A_xscale = FixedDiv(projection, Ay),
    B_xscale = FixedDiv(projection, By),
    C_xscale = FixedDiv(projection, Cy),
    D_xscale = FixedDiv(projection, Dy);

  Ax = centerxfrac + FixedMul(Ax, A_xscale);
  Bx = centerxfrac + FixedMul(Bx, B_xscale);
  Cx = centerxfrac + FixedMul(Cx, C_xscale);

  fixed_t
    frontscale = MAX(B_xscale, MAX(C_xscale, A_xscale)),
     backscale = MIN(D_xscale, MIN(C_xscale, A_xscale));

  if (ADJUST_ASPECT())
  {
    frontscale *= aspect_v_factor;
    backscale *= aspect_v_factor;
  }

  const fixed_t midscale = ((int64_t) frontscale + backscale) / 2;

  frontscale = FixedMul(frontscale, vv->scale_mult);
  backscale  = FixedMul(backscale,  vv->scale_mult);

  const fixed_t imidscale =
    FixedDiv(FRACUNIT, ((int64_t) frontscale + backscale) / 2);

  const fixed_t gzt = FixedDiv(spr->gzt - viewz, vv->scale_mult);

  static const byte A_faces[9] = { F_BACK, F_BACK, F_RIGHT, F_LEFT, 0, F_RIGHT, F_LEFT,  F_FRONT, F_FRONT };
  static const byte B_faces[9] = { F_LEFT,      0, F_BACK,       0, 0,       0, F_FRONT,       0, F_RIGHT };

  const byte visible_h_faces = A_faces[quadrant] | B_faces[quadrant];

  const boolean shadow = ((spr->mobjflags & MF_SHADOW) != 0);

  int uxi  = FixedToInt(Ax + FRACMASK);
  int uxi2 = FixedToInt(MAX(Cx, Bx));

  uxi  = MAX(uxi,  spr->x1);
  uxi2 = MIN(uxi2, spr->x2) + 1;

  // [Nugget] Thing lighting, radial fog, dithered lighting /-----------------

  boolean do_voxel_radial_fog = false;

  if (!(spr->flags & VSF_NO_PERC) && !shadow && !fixedcolormapoffset)
  {
    do_voxel_radial_fog = do_radial_fog && !(spr->flags & VSF_FULLBRIGHT);

    if (STRICTMODE(thing_lighting_mode) == THINGLIGHTING_PERCOLUMN)
    {
      const fixed_t xofs = FixedMul(((x << FRACBITS) + FRACUNIT/2) - v->x_pivot, vv->scale_mult),
                    yofs = FixedMul(((y << FRACBITS) + FRACUNIT/2) - v->y_pivot, vv->scale_mult);

      const int fineangle = (vv->angle + ANG90) >> ANGLETOFINESHIFT;

      const fixed_t cosine = finecosine[fineangle],
                      sine =   finesine[fineangle];

      const fixed_t gx = spr->gx + FixedMul(xofs, cosine) + FixedMul(yofs,   sine),
                    gy = spr->gy + FixedMul(xofs,   sine) - FixedMul(yofs, cosine);

      const boolean own_tint = spr->flags & VSF_OWN_TINT;

      int lightnum, tint = 0, *const tint_p = own_tint ? NULL : &tint;

      R_GetLightLevelAndTintInPoint(gx, gy, false, &lightnum, tint_p);

      lightnum = (spr->flags & VSF_FULLBRIGHT)
               ? LIGHTLEVELS-1
               : (lightnum >> LIGHTSEGSHIFT) + extralight;

      spr->lightnum = lightnum = CLAMP(lightnum, 0, LIGHTLEVELS-1);

      if (!own_tint) { spr->tint = tint; }

      if (!do_voxel_radial_fog)
      {
        const int lightindex = STRICTMODE(!diminishing_lighting)
                               ? 0 : R_GetLightIndex(midscale, 0);

        spr->colormap[0] = scalelightoffset[lightnum][lightindex];

        if (dithered_lighting)
        {
          if (lightindex < MAXLIGHTSCALE-1)
          {
            spr->nextcolormap[0] = scalelight_nextcolormap[lightnum][lightindex];
            R_SetDitherPattern(scalelight_ditherlevel[lightnum][dc_rawlightindex >> LIGHTSCALEDITHERSHIFT]);
          }
          else { R_SetDitherPattern(0); }
        }
      }
      else {
        voxellightoffset = scalelightoffset[lightnum];

        if (dithered_lighting)
        {
          voxellight_ditherlevel = scalelight_ditherlevel[lightnum];
          voxellight_nextcolormap = scalelight_nextcolormap[lightnum];
        }
      }
    }
    else if (do_voxel_radial_fog)
    {
      voxellightoffset = scalelightoffset[spr->lightnum];

      if (dithered_lighting)
      {
        voxellight_ditherlevel = scalelight_ditherlevel[spr->lightnum];
        voxellight_nextcolormap = scalelight_nextcolormap[spr->lightnum];
      }
    }
    else if (dithered_lighting) { R_SetDitherPattern(spr->ditherlevel); }
  }

  // [Nugget] ---------------------------------------------------------------/

  DrawColumnBoundedLoop(
    spr,
    v,
    ofs1,
    ofs2,
    frontscale,
    backscale,
    midscale,
    imidscale,
    gzt,
    visible_h_faces,
    shadow,
    uxi,
    uxi2,
    do_voxel_radial_fog
  );
}

#define MAX_CACHED_POSTS 32

typedef struct cachedvoxelpost_s
{
  int yl, yh;
} cachedvoxelpost_t;

static void DrawColumnBoundedLoop8(
  const vissprite_t *const spr,
  const struct Voxel *const v,
  const int ofs1,
  const int ofs2,
  const fixed_t frontscale,
  const fixed_t backscale,
  const fixed_t midscale,
  const fixed_t imidscale,
  const fixed_t gzt,
  const byte visible_h_faces,
  const boolean shadow,
  int uxi,
  const int uxi2,
  const boolean do_voxel_radial_fog

) {
  const int linesize = video.pitch;
  pixel_t *dest = I_VideoBuffer + (viewwindowx + uxi) * linesize + viewwindowy,
          *last_dest;

  const lighttable_t *thiscolormap =
    (spr->tint >= 0) ? colormaps[spr->tint] : fullcolormap;

  const lighttable_t *colormap[2];

  colormap[0] = thiscolormap + spr->colormap[0];
  colormap[1] = thiscolormap + spr->colormap[1];

  boolean can_copy_column = false;
  int copy_column_yl, copy_column_yh;
  int copy_column_uyl, copy_column_uyh;

  cachedvoxelpost_t cached_posts[MAX_CACHED_POSTS];
  int num_cached_posts;

  boolean try_copy_column = uxi2 - uxi > 1 && !shadow;

  const lighttable_t *last_colormap = NULL;

  for (; uxi < uxi2;  uxi++, dest += linesize)
  {
    const fixed_t clip_y1 = IntToFixed(mceilingclip[uxi] + 1),
                  clip_y2 = IntToFixed(mfloorclip  [uxi]    ) - 1;

    // Radial fog
    if (do_voxel_radial_fog)
    {
      colormap[0] = thiscolormap + voxellightoffset[R_GetLightIndex(midscale, uxi)];
    }

    if (try_copy_column)
    {
      if (last_colormap == colormap[0] && can_copy_column)
      {
        const int
          clip_yi1 = FixedToInt(clip_y1),
          clip_yi2 = FixedToInt(clip_y2);

        const int
          cyl = MAX(copy_column_uyl, clip_yi1),
          cyh = MIN(copy_column_uyh, clip_yi2);

        if (!(cyl < copy_column_yl || copy_column_yh < cyh))
        {
          for (int i = 0;  i < num_cached_posts;  i++)
          {
            const int
              pyl = MAX(cached_posts[i].yl, cyl),
              pyh = MIN(cached_posts[i].yh, cyh);

            if (pyl <= pyh)
            { memcpy(dest + pyl, last_dest + pyl, pyh - pyl + 1); }
          }

          continue;
        }
      }
      else {
        last_colormap = colormap[0];
        num_cached_posts = 0;
        last_dest = dest;
      }
    }

    const byte *      slab = &v->data[ofs1],
               *const  end = &v->data[ofs2];

    for (byte top, len, face;  slab < end;  slab += len)
    {
      top  = *slab++;
      len  = *slab++;
      face = *slab++;

      const fixed_t top_z = gzt - IntToFixed(top);

      const byte visible_v_face = (top_z < 0)               ? F_TOP
                                : (top_z > IntToFixed(len)) ? F_BOTTOM
                                :                             0;

      if (!(face & (visible_h_faces | visible_v_face))) { continue; }

      const fixed_t bottomscale = (visible_v_face == F_BOTTOM) ? backscale : frontscale,
                       topscale = (visible_v_face == F_TOP)    ? backscale : frontscale;

      fixed_t uy1 = centeryfrac - FixedMul(top_z, topscale);
      fixed_t uy2 = centeryfrac - FixedMul(top_z, bottomscale) + len * bottomscale;

      if (uy1 >= clip_y2) break;
      if (uy2 <= clip_y1) continue;

      const int
        uyl = FixedToInt(uy1 + FRACMASK),
        uyh = FixedToInt(uy2);

      const fixed_t uy0 = centeryfrac - FixedMul(top_z, frontscale);

      uy1 = MAX(uy1, clip_y1);
      uy2 = MIN(uy2, clip_y2);

      if (shadow)
      {
        dc_x  = uxi;
        dc_yl = FixedToInt(uy1);
        dc_yh = FixedToInt(uy2);

        R_DrawFuzzColumn();

        continue;
      }

      fixed_t uy = (uy1 + FRACMASK) & ~FRACMASK;
      const int uyi = FixedToInt(uy);
      int uyi2 = uyi - 1;

      pixel_t *dest2 = dest + uyi;

      for (; uy <= uy2;  uy += FRACUNIT, uyi2++, dest2++)
      {
        int i = FixedToInt(FixedToInt(uy - uy0) * imidscale);
            i = CLAMP(i, 0, len - 1);

        const byte src = slab[i];
        const pixel_t pix = colormap[spr->brightmap[src]][dc_translation[src]];

        *dest2 = pix;
      }

      if (try_copy_column)
      {
        if (!num_cached_posts)
        {
          copy_column_yl = cached_posts[0].yl = uyi;
          copy_column_yh = cached_posts[0].yh = uyi2;

          copy_column_uyl = uyl;
          copy_column_uyh = uyh;

          num_cached_posts++;
          can_copy_column = true;
        }
        else if (uyi - copy_column_yh <= 1)
        {
          copy_column_yh = uyi2;
          copy_column_uyh = uyh;

          cached_posts[num_cached_posts - 1].yh = uyi2;
        }
        else
        if (num_cached_posts < MAX_CACHED_POSTS)
        {
          copy_column_yh = uyi2;
          copy_column_uyh = uyh;

          cached_posts[num_cached_posts].yl = uyi;
          cached_posts[num_cached_posts].yh = uyi2;

          num_cached_posts++;
        }
        else
        {
          try_copy_column = can_copy_column = false;
        }
      }
    }
  }
}

static void DrawColumnBoundedLoop32(
  const vissprite_t *const spr,
  const struct Voxel *const v,
  const int ofs1,
  const int ofs2,
  const fixed_t frontscale,
  const fixed_t backscale,
  const fixed_t midscale,
  const fixed_t imidscale,
  const fixed_t gzt,
  const byte visible_h_faces,
  const boolean shadow,
  int uxi,
  const int uxi2,
  const boolean do_voxel_radial_fog
) {
  const int linesize = video.pitch;
  pixel32_t *dest = I_VideoBuffer32 + (viewwindowx + uxi) * linesize + viewwindowy,
            *last_dest;

  const lighttable32_t *thiscolormap =
    (spr->tint >= 0) ? colormaps32[spr->tint] : fullcolormap32;

  const lighttable32_t *colormap[2];

  colormap[0] = thiscolormap + spr->colormap[0];
  colormap[1] = thiscolormap + spr->colormap[1];

  boolean can_copy_column = false;
  int copy_column_yl, copy_column_yh;
  int copy_column_uyl, copy_column_uyh;

  cachedvoxelpost_t cached_posts[MAX_CACHED_POSTS];
  int num_cached_posts;

  boolean try_copy_column = uxi2 - uxi > 1 && !shadow;

  const lighttable32_t *last_colormap = NULL;

  for (; uxi < uxi2;  uxi++, dest += linesize)
  {
    const fixed_t clip_y1 = IntToFixed(mceilingclip[uxi] + 1),
                  clip_y2 = IntToFixed(mfloorclip  [uxi]    ) - 1;

    // Radial fog
    if (do_voxel_radial_fog)
    {
      colormap[0] = thiscolormap + voxellightoffset[R_GetLightIndex(midscale, uxi)];
    }

    if (try_copy_column)
    {
      if (last_colormap == colormap[0] && can_copy_column)
      {
        const int
          clip_yi1 = FixedToInt(clip_y1),
          clip_yi2 = FixedToInt(clip_y2);

        const int
          cyl = MAX(copy_column_uyl, clip_yi1),
          cyh = MIN(copy_column_uyh, clip_yi2);

        if (!(cyl < copy_column_yl || copy_column_yh < cyh))
        {
          for (int i = 0;  i < num_cached_posts;  i++)
          {
            const int
              pyl = MAX(cached_posts[i].yl, cyl),
              pyh = MIN(cached_posts[i].yh, cyh);

            if (pyl <= pyh)
            { V_RGBCopy(dest + pyl, last_dest + pyl, pyh - pyl + 1); }
          }

          continue;
        }
      }
      else {
        last_colormap = colormap[0];
        num_cached_posts = 0;
        last_dest = dest;
      }
    }

    const byte *      slab = &v->data[ofs1],
               *const  end = &v->data[ofs2];

    for (byte top, len, face;  slab < end;  slab += len)
    {
      top  = *slab++;
      len  = *slab++;
      face = *slab++;

      const fixed_t top_z = gzt - IntToFixed(top);

      const byte visible_v_face = (top_z < 0)               ? F_TOP
                                : (top_z > IntToFixed(len)) ? F_BOTTOM
                                :                             0;

      if (!(face & (visible_h_faces | visible_v_face))) { continue; }

      const fixed_t bottomscale = (visible_v_face == F_BOTTOM) ? backscale : frontscale,
                       topscale = (visible_v_face == F_TOP)    ? backscale : frontscale;

      fixed_t uy1 = centeryfrac - FixedMul(top_z, topscale);
      fixed_t uy2 = centeryfrac - FixedMul(top_z, bottomscale) + len * bottomscale;

      if (uy1 >= clip_y2) break;
      if (uy2 <= clip_y1) continue;

      const int
        uyl = FixedToInt(uy1 + FRACMASK),
        uyh = FixedToInt(uy2);

      const fixed_t uy0 = centeryfrac - FixedMul(top_z, frontscale);

      uy1 = MAX(uy1, clip_y1);
      uy2 = MIN(uy2, clip_y2);

      if (shadow)
      {
        dc_x  = uxi;
        dc_yl = FixedToInt(uy1);
        dc_yh = FixedToInt(uy2);

        R_DrawFuzzColumn();

        continue;
      }

      fixed_t uy = (uy1 + FRACMASK) & ~FRACMASK;
      const int uyi = FixedToInt(uy);
      int uyi2 = uyi - 1;

      pixel32_t *dest2 = dest + uyi;

      for (; uy <= uy2;  uy += FRACUNIT, uyi2++, dest2++)
      {
        int i = FixedToInt(FixedToInt(uy - uy0) * imidscale);
            i = CLAMP(i, 0, len - 1);

        const byte src = slab[i];
        const pixel32_t pix = colormap[spr->brightmap[src]][dc_translation[src]];

        *dest2 = pix;
      }

      if (try_copy_column)
      {
        if (!num_cached_posts)
        {
          copy_column_yl = cached_posts[0].yl = uyi;
          copy_column_yh = cached_posts[0].yh = uyi2;

          copy_column_uyl = uyl;
          copy_column_uyh = uyh;

          num_cached_posts++;
          can_copy_column = true;
        }
        else if (uyi - copy_column_yh <= 1)
        {
          copy_column_yh = uyi2;
          copy_column_uyh = uyh;

          cached_posts[num_cached_posts - 1].yh = uyi2;
        }
        else
        if (num_cached_posts < MAX_CACHED_POSTS)
        {
          copy_column_yh = uyi2;
          copy_column_uyh = uyh;

          cached_posts[num_cached_posts].yl = uyi;
          cached_posts[num_cached_posts].yh = uyi2;

          num_cached_posts++;
        }
        else
        {
          try_copy_column = can_copy_column = false;
        }
      }
    }
  }
}

// Dithered lighting ---------------------------------------------------------

static void DrawColumnBoundedLoopDithered8(
  const vissprite_t *const spr,
  const struct Voxel *const v,
  const int ofs1,
  const int ofs2,
  const fixed_t frontscale,
  const fixed_t backscale,
  const fixed_t midscale,
  const fixed_t imidscale,
  const fixed_t gzt,
  const byte visible_h_faces,
  const boolean shadow,
  int uxi,
  const int uxi2,
  const boolean do_voxel_radial_fog
) {
  const int linesize = video.pitch;
  pixel_t *dest = I_VideoBuffer + (viewwindowx + uxi) * linesize + viewwindowy;

  const lighttable_t *thiscolormap =
    (spr->tint >= 0) ? colormaps[spr->tint] : fullcolormap;

  const lighttable_t *colormap[2][2];

  colormap[0][0] = thiscolormap + spr->colormap[0];
  colormap[0][1] = thiscolormap + spr->colormap[1];
  colormap[1][0] = thiscolormap + spr->nextcolormap[0];
  colormap[1][1] = thiscolormap + spr->nextcolormap[1];

  for (; uxi < uxi2;  uxi++, dest += linesize)
  {
    const fixed_t clip_y1 = IntToFixed(mceilingclip[uxi] + 1),
                  clip_y2 = IntToFixed(mfloorclip  [uxi]    ) - 1;

    // Radial fog
    if (do_voxel_radial_fog)
    {
      const int index = R_GetLightIndex(midscale, uxi);

      colormap[0][0] = thiscolormap + voxellightoffset[index];

      if (index < MAXLIGHTSCALE-1)
      {
        colormap[1][0] = thiscolormap + voxellight_nextcolormap[index];
        R_SetDitherPattern(voxellight_ditherlevel[dc_rawlightindex >> LIGHTSCALEDITHERSHIFT]);
      }
      else { R_SetDitherPattern(0); }
    }

    const byte *      slab = &v->data[ofs1],
               *const  end = &v->data[ofs2];

    byte const dy = uxi & DITHER_PATTERN_HEIGHT_MASK;
    const byte *const restrict dither_pattern_row = dither_pattern[dy];

    for (byte top, len, face;  slab < end;  slab += len)
    {
      top  = *slab++;
      len  = *slab++;
      face = *slab++;

      const fixed_t top_z = gzt - IntToFixed(top);

      const byte visible_v_face = (top_z < 0)               ? F_TOP
                                : (top_z > IntToFixed(len)) ? F_BOTTOM
                                :                             0;

      if (!(face & (visible_h_faces | visible_v_face))) { continue; }

      const fixed_t bottomscale = (visible_v_face == F_BOTTOM) ? backscale : frontscale,
                       topscale = (visible_v_face == F_TOP)    ? backscale : frontscale;

      fixed_t uy1 = centeryfrac - FixedMul(top_z, topscale);
      fixed_t uy2 = centeryfrac - FixedMul(top_z, bottomscale) + len * bottomscale;

      if (uy1 >= clip_y2) break;
      if (uy2 <= clip_y1) continue;

      const fixed_t uy0 = centeryfrac - FixedMul(top_z, frontscale);

      uy1 = MAX(uy1, clip_y1);
      uy2 = MIN(uy2, clip_y2);

      if (shadow)
      {
        dc_x  = uxi;
        dc_yl = FixedToInt(uy1);
        dc_yh = FixedToInt(uy2);

        R_DrawFuzzColumn();

        continue;
      }

      fixed_t uy = (uy1 + FRACMASK) & ~FRACMASK;
      const int uyi = FixedToInt(uy);

      pixel_t *dest2 = dest + uyi;

      byte dx = uyi & DITHER_PATTERN_WIDTH_MASK;

      for (; uy <= uy2;  uy += FRACUNIT, dest2++)
      {
        int i = FixedToInt(FixedToInt(uy - uy0) * imidscale);
            i = CLAMP(i, 0, len - 1);

        const byte src = slab[i];
        const pixel_t pix = colormap[dither_pattern_row[dx]][spr->brightmap[src]][dc_translation[src]];

        *dest2 = pix;
        dx = (dx + 1) & DITHER_PATTERN_WIDTH_MASK;
      }
    }
  }
}

static void DrawColumnBoundedLoopDithered32(
  const vissprite_t *const spr,
  const struct Voxel *const v,
  const int ofs1,
  const int ofs2,
  const fixed_t frontscale,
  const fixed_t backscale,
  const fixed_t midscale,
  const fixed_t imidscale,
  const fixed_t gzt,
  const byte visible_h_faces,
  const boolean shadow,
  int uxi,
  const int uxi2,
  const boolean do_voxel_radial_fog
) {
  const int linesize = video.pitch;
  pixel32_t *dest = I_VideoBuffer32 + (viewwindowx + uxi) * linesize + viewwindowy;

  const lighttable32_t *thiscolormap =
    (spr->tint >= 0) ? colormaps32[spr->tint] : fullcolormap32;

  const lighttable32_t *colormap[2][2];

  colormap[0][0] = thiscolormap + spr->colormap[0];
  colormap[0][1] = thiscolormap + spr->colormap[1];
  colormap[1][0] = thiscolormap + spr->nextcolormap[0];
  colormap[1][1] = thiscolormap + spr->nextcolormap[1];

  for (; uxi < uxi2;  uxi++, dest += linesize)
  {
    const fixed_t clip_y1 = IntToFixed(mceilingclip[uxi] + 1),
                  clip_y2 = IntToFixed(mfloorclip  [uxi]    ) - 1;

    // Radial fog
    if (do_voxel_radial_fog)
    {
      const int index = R_GetLightIndex(midscale, uxi);

      colormap[0][0] = thiscolormap + voxellightoffset[index];

      if (index < MAXLIGHTSCALE-1)
      {
        colormap[1][0] = thiscolormap + voxellight_nextcolormap[index];
        R_SetDitherPattern(voxellight_ditherlevel[dc_rawlightindex >> LIGHTSCALEDITHERSHIFT]);
      }
      else { R_SetDitherPattern(0); }
    }

    const byte *      slab = &v->data[ofs1],
               *const  end = &v->data[ofs2];

    byte const dy = uxi & DITHER_PATTERN_HEIGHT_MASK;
    const byte *const restrict dither_pattern_row = dither_pattern[dy];

    for (byte top, len, face;  slab < end;  slab += len)
    {
      top  = *slab++;
      len  = *slab++;
      face = *slab++;

      const fixed_t top_z = gzt - IntToFixed(top);

      const byte visible_v_face = (top_z < 0)               ? F_TOP
                                : (top_z > IntToFixed(len)) ? F_BOTTOM
                                :                             0;

      if (!(face & (visible_h_faces | visible_v_face))) { continue; }

      const fixed_t bottomscale = (visible_v_face == F_BOTTOM) ? backscale : frontscale,
                       topscale = (visible_v_face == F_TOP)    ? backscale : frontscale;

      fixed_t uy1 = centeryfrac - FixedMul(top_z, topscale);
      fixed_t uy2 = centeryfrac - FixedMul(top_z, bottomscale) + len * bottomscale;

      if (uy1 >= clip_y2) break;
      if (uy2 <= clip_y1) continue;

      const fixed_t uy0 = centeryfrac - FixedMul(top_z, frontscale);

      uy1 = MAX(uy1, clip_y1);
      uy2 = MIN(uy2, clip_y2);

      if (shadow)
      {
        dc_x  = uxi;
        dc_yl = FixedToInt(uy1);
        dc_yh = FixedToInt(uy2);

        R_DrawFuzzColumn();

        continue;
      }

      fixed_t uy = (uy1 + FRACMASK) & ~FRACMASK;
      const int uyi = FixedToInt(uy);

      pixel32_t *dest2 = dest + uyi;

      byte dx = uyi & DITHER_PATTERN_WIDTH_MASK;

      for (; uy <= uy2;  uy += FRACUNIT, dest2++)
      {
        int i = FixedToInt(FixedToInt(uy - uy0) * imidscale);
            i = CLAMP(i, 0, len - 1);

        const byte src = slab[i];
        const pixel32_t pix = colormap[dither_pattern_row[dx]][spr->brightmap[src]][dc_translation[src]];

        *dest2 = pix;
        dx = (dx + 1) & DITHER_PATTERN_WIDTH_MASK;
      }
    }
  }
}

// [Nugget] =================================================================/


// [Nugget] Voxel rendering mode: function pointer /--------------------------

static void (*VX_DrawColumn) (vissprite_t*, int, int) = VX_DrawColumnCubes;

void VX_SetVoxelRenderingMode(void)
{
  // [Nugget]
  if (truecolor_rendering)
  {
    if (dithered_lighting)
    {
      DrawColumnCubesLoop = DrawColumnCubesLoopDithered32;
      DrawColumnBoundedLoop = DrawColumnBoundedLoopDithered32;
    }
    else {
      DrawColumnCubesLoop = DrawColumnCubesLoop32;
      DrawColumnBoundedLoop = DrawColumnBoundedLoop32;
    }
  }
  else {
    if (dithered_lighting)
    {
      DrawColumnCubesLoop = DrawColumnCubesLoopDithered8;
      DrawColumnBoundedLoop = DrawColumnBoundedLoopDithered8;
    }
    else {
      DrawColumnCubesLoop = DrawColumnCubesLoop8;
      DrawColumnBoundedLoop = DrawColumnBoundedLoop8;
    }
  }

  VX_DrawColumn = bounded_voxels_rendering ? VX_DrawColumnBounded : VX_DrawColumnCubes;
}

// [Nugget] -----------------------------------------------------------------/


static void VX_RecursiveDraw (vissprite_t * spr, int x, int y, int w, int h)
{
loop:
	// reached a single column?
	if (w == 1 && h == 1)
	{
		VX_DrawColumn (spr, x, y);
		return;
	}

	// split either horizontally or vertically, and recursively
	// visit the section furthest from the camera, then visit the
	// section nearest the camera.

	if (w >= h)
	{
		if (vx_eye_x < ((x * 2 + w) << (FRACBITS-1)))
		{
			VX_RecursiveDraw (spr, x + w / 2, y, (w+1) / 2, h);
			w = w / 2;
		}
		else
		{
			VX_RecursiveDraw (spr, x, y, w / 2, h);
			x += w / 2;
			w = (w+1) / 2;
		}
	}
	else
	{
		if (vx_eye_y < ((y * 2 + h) << (FRACBITS-1)))
		{
			VX_RecursiveDraw (spr, x, y + h / 2, w, (h+1) / 2);
			h = h / 2;
		}
		else
		{
			VX_RecursiveDraw (spr, x, y, w, h / 2);
			y += h / 2;
			h = (h+1) / 2;
		}
	}

	goto loop;
}


void VX_DrawVoxel (vissprite_t * spr)
{
	struct VisVoxel * vv = &visvoxels[spr->voxel_index];
	struct Voxel    * v  = vv->model;

	// check that some part is visible
	while (spr->x1 <= spr->x2 && mfloorclip[spr->x1] - mceilingclip[spr->x1] < 2)
		spr->x1 += 1;

	while (spr->x2 >= spr->x1 && mfloorclip[spr->x2] - mceilingclip[spr->x2] < 2)
		spr->x2 -= 1;

	if (spr->x1 > spr->x2)
		return;

	// handle translated colors (for players in coop or deathmatch).
	// we build a new map, rather than complicate the slab drawing code.
	// [Nugget] For simplicity, let's just "complicate the slab drawing code":
	// always pass the source color through a translation table, selected here
	if ((spr->mobjflags_extra & MFX_COLOREDBLOOD) && !(spr->mobjflags & MF_SHADOW))
	{
		dc_translation = xlat[spr->color].lump;
	}
	else if ((spr->mobjflags & MF_TRANSLATION) && !(spr->mobjflags & MF_SHADOW))
	{
		dc_translation = translationtables - 256 +
			( (spr->mobjflags & MF_TRANSLATION) >> (MF_TRANSSHIFT-8) );
	}
	else
	{
		dc_translation = dummy_translation;
	}

	// perform reverse transform, place camera in relation to model

	unsigned int ang = (vv->angle + ANG90) >> ANGLETOFINESHIFT;

	fixed_t c = finecosine[ang];
	fixed_t s = finesine  [ang];

	fixed_t delta_x = viewx - spr->gx;
	fixed_t delta_y = viewy - spr->gy;

	if (vv->scale_mult != FRACUNIT)
	{
		delta_x = FixedDiv(delta_x, vv->scale_mult);
		delta_y = FixedDiv(delta_y, vv->scale_mult);
	}

	vx_eye_x = v->x_pivot + FixedMul (delta_x, c) + FixedMul (delta_y, s);
	vx_eye_y = v->y_pivot + FixedMul (delta_x, s) - FixedMul (delta_y, c);

	VX_RecursiveDraw (spr, 0, 0, v->x_size, v->y_size);
}

// [Nugget] Weapon voxels
boolean VX_ProjectWeaponVoxel(const pspdef_t *const psp,
                              const int lightlevel_override,
                              const boolean translucent)
{
  if (STRICTMODE(hide_weapon)
      || R_CameraOffPlayer()
      || (WI_AltInterpicOn() && gamestate == GS_INTERMISSION)) // Alt. intermission background
  {
    return false;
  }

  mobj_t thing = {0};

  fixed_t sx2, sy2, wix, wiy;

  if (uncapped && oldleveltime < leveltime)
  {
    sx2 = LerpFixed(psp->oldsx2, psp->sx2);
    sy2 = LerpFixed(psp->oldsy2, psp->sy2);
    wix = LerpFixed(psp->oldwix, psp->wix);
    wiy = LerpFixed(psp->oldwiy, psp->wiy);
  }
  else {
    sx2 = psp->sx2;
    sy2 = psp->sy2;
    wix = psp->wix;
    wiy = psp->wiy;
  }

  fixed_t x = sx2,
          y = sy2 - 32*FRACUNIT;

  if (P_WeaponInertiaOn())
  {
    x += wix / 2;

    if (default_vertical_aiming != VERTAIM_AUTO)
    { y += wiy / 2; }
  }

  x /= 5;
  y /= 5;

  thing.x = thing.oldx = viewx + FixedMul(x,   finesine[viewangle >> ANGLETOFINESHIFT]);
  thing.y = thing.oldy = viewy - FixedMul(x, finecosine[viewangle >> ANGLETOFINESHIFT]);
  thing.z = thing.oldz = viewz - y;

  thing.angle = thing.oldangle = viewangle - ANG90;

  thing.sprite = psp->state->sprite;
  thing.frame  = psp->state->frame;

  if (POWER_RUNOUT(viewplayer->powers[pw_invisibility]) && !beta_emulation)
  { thing.flags |= MF_SHADOW; }

  const mobj_t *const playermo = players[displayplayer].mo;

  thing.subsector = playermo->subsector;
  thing.tint = playermo->tint;

  // Thing lighting: use the player's radius
  thing.radius = playermo->radius;

  const fixed_t
    tr_x = thing.x - viewx,
    tr_y = thing.y - viewy;

  return
    VX_ProjectVoxel(
      &thing, lightlevel_override,
      thing.x, thing.y, thing.z, thing.angle, tr_x, tr_y
    );
}
