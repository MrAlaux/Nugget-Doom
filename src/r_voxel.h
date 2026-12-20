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

#ifndef __R_VOXEL__
#define __R_VOXEL__

#include "doomtype.h"
#include "m_fixed.h"
#include "tables.h"

// [Nugget] CVARs
extern boolean bounded_voxels_rendering;
extern boolean voxel_mipmapping;

void VX_Init (void);

void VX_ClearVoxels (void);

struct mobj_s;

boolean VX_ProjectVoxel(
	struct mobj_s *thing,
	int lightlevel_override,
	fixed_t gx,
	fixed_t gy,
	fixed_t gz,
	angle_t angle,
	fixed_t tran_x,
	fixed_t tran_y
);

struct vissprite_s;
void VX_DrawVoxel (struct vissprite_s * vis);

extern boolean voxels_rendering, default_voxels_rendering;

void VX_IncreaseMaxDist (int step_multipler);

void VX_DecreaseMaxDist (int step_multipler);

void VX_ResetMaxDist (void);

// [Nugget] ==================================================================

// Weapon voxels
boolean VX_ProjectWeaponVoxel(const struct pspdef_s *const psp,
                              int lightlevel_override,
                              boolean translucent);

// Voxel rendering mode
void VX_SetVoxelRenderingMode(void);

#endif  /* __R_VOXEL__ */
