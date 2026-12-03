/*
 *  rave_backend.h - Rasterizer interface of the host RAVE engine
 *
 *  The engine (rave.cpp) turns the guest's RAVE calls into batches of
 *  triangles in pixel space; a back end draws them into a host-side colour
 *  and depth buffer and copies the result into guest pixels on request.
 *  rave_soft.cpp is the software back end.
 *
 *  Based on SheepForce by Bill Cavalieri (billcavalieri/macemu)
 *  Part of SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef RAVE_BACKEND_H
#define RAVE_BACKEND_H

// One vertex, in pixel space as RAVE defines it (x right, y down, z in [0, 1])
struct RaveVertex {
	float x, y, z, invW;		// invW = 1/w, for perspective-correct texturing and fog
	float r, g, b, a;
	float uow, vow;			// u/w and v/w
	float kd[3], ks[3];		// diffuse (modulate) and specular (highlight) factors
	float uow2, vow2, invW2;	// second texture layer
	float pad;
};

// Drawing state for a run of triangles (three vertices each)
struct RaveBatch {
	uint32 count;			// number of vertices
	uint8 zfunc;			// kQAZFunction_xxx; 0 (None) disables the depth test
	uint8 zwrite;			// write the depth buffer
	uint8 blend;			// kQABlend_xxx: 0 premultiplied, 1 interpolate
	uint8 texop;			// kQATextureOp_xxx mask: 1 modulate, 2 highlight, 4 decal
	uint8 filter;			// kQATextureFilter_xxx: 0 nearest, 1 linear, 2 linear + mipmaps
	uint8 clamp;			// clamp texture coordinates instead of wrapping
	uint8 fogmode;			// kQAFogMode_xxx: 2 linear, 3 exponential, 4 exponential squared
	uint8 mtop;			// second layer: 0 add, 1 modulate, 2 blend by its alpha, 3 fixed factor
	uint8 mtfilter, mtclamp;	// second layer filter and clamp
	void *tex;			// texture from RaveTexNew(), or NULL
	void *tex2;			// second layer, or NULL
	float mtfactor;			// blend factor of mtop 3
	float fog[8];			// colour a, r, g, b, then start, end, density, maximum depth
};

// Guest pixel types of draw contexts (TQAImagePixelType)
enum { kRavePix_RGB16 = 1, kRavePix_ARGB16 = 2, kRavePix_RGB32 = 3, kRavePix_ARGB32 = 4 };

// Textures: levels of 8-bit RGBA, level 0 first, w[i] x h[i] pixels with rows of 4 * w[i] bytes
extern void *RaveTexNew(int levels, const int *w, const int *h, const uint8 *const *rgba);
extern void RaveTexDelete(void *tex);

// Draw contexts
extern void *RaveCtxNew(int width, int height, bool depth);
extern void RaveCtxDelete(void *ctx);

// Start a frame: colour (rgba[0] = alpha, then r, g, b, like RAVE's tags) and depth
extern void RaveCtxClear(void *ctx, const float rgba[4], bool clear_depth, float depth);

// Draw batch->count / 3 triangles
extern void RaveCtxDraw(void *ctx, const RaveBatch *batch, const RaveVertex *vertices);

// Finish what is queued and write the context's pixels into guest memory at dst
// (pixel 0,0 of the context; pixel_type is a kRavePix_xxx value). mask (one byte per
// context pixel, may be NULL) limits which pixels are written. Returns false on failure.
extern bool RaveCtxResolve(void *ctx, uint8 *dst, int row_bytes, int pixel_type, const uint8 *mask);

// What the read-only tags kQATag_ZMinOffset and kQATag_ZMinScale report for this
// back end's depth buffer: the offset and scale an application applies to z to make
// a polygon pass the kQAZFunction_LT test against one already drawn at the same z
extern void RaveBackendZMin(float *offset, float *scale);

// Diagnostics (pref "ravestats"): triangles, pixels tested, rejected outside z 0..1,
// rejected by the depth test, written. Returns the counts since the last call.
extern void RaveBackendTakeStats(uint64 out[5]);

// Release the back end (after all textures and contexts are gone)
extern void RaveBackendExit(void);

#endif
