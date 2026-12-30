//
//  Copyright (C) 1999 by
//  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
//
//  This program is free software; you can redistribute it and/or
//  modify it under the terms of the GNU General Public License
//  as published by the Free Software Foundation; either version 2
//  of the License, or (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
// DESCRIPTION:
//      System specific interface stuff.
//
//-----------------------------------------------------------------------------

#ifndef __R_DRAW__
#define __R_DRAW__

#include "doomtype.h"
#include "m_fixed.h"

extern const lighttable_t *dc_colormap[2];
extern const lighttable32_t *dc_colormap32[2];

// [Nugget] Dithered lighting
extern const lighttable_t *dc_nextcolormap[2];
extern const lighttable32_t *dc_nextcolormap32[2];

extern int      dc_x;
extern int      dc_yl;
extern int      dc_yh;
extern fixed_t  dc_iscale;
extern fixed_t  dc_texturemid;
extern int      dc_texheight;    // killough
extern byte     dc_skycolor;

// first pixel in a column
extern byte     *dc_source;         
extern const byte *dc_brightmap;

// The span blitting interface.
// Hook in assembler or system specific BLT here.

extern void (*R_DrawColumn)(void);
extern void (*R_DrawTLColumn)(void);      // drawing translucent textures // phares
extern void (*R_DrawFuzzColumn)(void);    // The Spectre/Invisibility effect.

// [Nugget] Sprite shadows
void R_InitSpriteShadowsColormap(void);
extern void (*R_DrawColumnShadow)(void);

// [crispy] draw fuzz effect independent of rendering frame rate
void R_SetFuzzPosTic(void);
void R_SetFuzzPosDraw(void);

// [FG] spectre drawing mode
typedef enum
{
    FUZZ_BLOCKY,
    FUZZ_REFRACTION,
    FUZZ_SHADOW,
    FUZZ_ORIGINAL
} fuzzmode_t;

extern fuzzmode_t fuzzmode;
void R_SetFuzzColumnMode(void);

// [Nugget - ceski] Selective fuzz darkening
extern boolean fuzzdark_mode;

extern void (*R_DrawSkyColumn)(void);
void R_DrawSkyColumnMasked(void);

// Draw with color translation tables, for player sprite rendering,
//  Green/Red/Blue/Indigo shirts.

extern void (*R_DrawTranslatedColumn)(void);
extern void (*R_DrawTRTLColumn)(void);

extern const lighttable_t *ds_colormap[2];
extern const lighttable32_t *ds_colormap32[2];

// [Nugget] Dithered lighting
extern const lighttable_t *ds_nextcolormap[2];
extern const lighttable32_t *ds_nextcolormap32[2];

extern int     ds_y;
extern int     ds_x1;
extern int     ds_x2;
extern uint32_t ds_xfrac;
extern uint32_t ds_yfrac;
extern uint32_t ds_xstep;
extern uint32_t ds_ystep;

// start of a 64*64 tile image
extern byte *ds_source;              
extern byte *translationtables;
extern byte *dc_translation;
extern const byte *ds_brightmap;

// Span blitting for rows, floor/ceiling. No Spectre effect needed.
extern void (*R_DrawSpan)(void);

extern void (*R_DrawSpanWithRadialFog)(void); // [Nugget] Radial fog

// [Nugget] /=================================================================

boolean R_InitDrawFunctionsPending(void);
void R_DeferredInitDrawFunctions(void);

// Draw to texture
void R_InitYLookup(void);

void R_DrawLine(
  fixed_t x1,
  fixed_t y1,
  fixed_t z1,
  fixed_t x2,
  fixed_t y2,
  fixed_t z2,
  pixel_t color
);

// Dithered lighting ---------------------------------------------------------

#define NUM_DITHER_LEVELS_BITS 3
#define NUM_DITHER_LEVELS (1 << NUM_DITHER_LEVELS_BITS)

#define DITHER_PATTERN_WIDTH  4
#define DITHER_PATTERN_HEIGHT 4

#define DITHER_PATTERN_WIDTH_MASK  (DITHER_PATTERN_WIDTH  - 1)
#define DITHER_PATTERN_HEIGHT_MASK (DITHER_PATTERN_HEIGHT - 1)

extern const byte dither_patterns[NUM_DITHER_LEVELS][DITHER_PATTERN_HEIGHT][DITHER_PATTERN_WIDTH];
extern const byte (*dither_pattern)[DITHER_PATTERN_WIDTH];

void R_SetDitherPattern(int index);

// [Nugget] =================================================================/

void R_InitBuffer(void);

// Initialize color translation tables, for player rendering etc.
void R_InitTranslationTables(void);

// Rendering function.
void R_FillBackScreen(void);
void R_DrawBorder(int x, int y, int w, int h);

// If the view size is not full screen, draws a border around it.
void R_DrawViewBorder(void);

void R_InitBufferRes(void);

void R_InitDrawColorFunctions(void);

#endif

//----------------------------------------------------------------------------
//
// $Log: r_draw.h,v $
// Revision 1.5  1998/05/03  22:42:23  killough
// beautification, extra declarations
//
// Revision 1.4  1998/04/12  01:58:11  killough
// Add main_tranmap
//
// Revision 1.3  1998/03/02  11:51:55  killough
// Add translucency declarations
//
// Revision 1.2  1998/01/26  19:27:38  phares
// First rev with no ^Ms
//
// Revision 1.1.1.1  1998/01/19  14:03:09  rand
// Lee's Jan 19 sources
//
//
//----------------------------------------------------------------------------
