/*
 *  rave.cpp - Host RAVE engine (Apple's QuickDraw 3D RAVE rasterizer interface)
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

/*
 *  How the guest reaches this engine
 *
 *  The RAVE manager is the shared library "QuickDraw(TM) 3D Accelerator"
 *  (file "QuickDraw(TM) 3D RAVE" in Extensions). It keeps one copy of its
 *  data per application, and when an application first uses it, it loads
 *  every file of type 'shlb' and creator 'tnsl' in the Extensions folder.
 *  Their initialization routines register their engines with
 *  QARegisterEngine(getMethod). So an engine registered once from the
 *  emulator would only be known to one application.
 *
 *  SheepShaver's engine file (tools/rave/mkraveengine.py, "SheepShaver
 *  RAVE") has an initialization routine that reads the guest TVECT of our
 *  getMethod routine from XLM_RAVE_GETMETHOD and passes it to
 *  QARegisterEngine. Every engine and draw method is a small guest stub
 *  (li r11,slot; NATIVE_RAVE_METHOD; blr) that lands in RaveMethod() with
 *  the PowerPC argument registers. Those stubs are in SheepShaver's own
 *  memory, which every application can reach.
 *
 *  QARegisterDrawMethod(context, tag, method) only stores method at
 *  context + 8 + 4 * tag (the manager's code, Mac OS 9.0.4), and its TVECT
 *  differs between applications, so drawPrivateNew writes the methods into
 *  the context itself.
 *
 *  The numeric constants come from Apple's RAVE.h (QuickDraw 3D 1.6 SDK);
 *  the SheepForce engine they come from checked them against that header.
 */

#include "sysdeps.h"
#include "rave.h"
#include "rave_backend.h"

#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <vector>

#ifdef RAVE_HARNESS
// The test harness (tools/rave/harness.cpp) supplies a flat fake guest memory
extern uint32 rave_h_read32(uint32 addr);
extern uint32 rave_h_read16(uint32 addr);
extern void rave_h_write32(uint32 addr, uint32 v);
extern void rave_h_write8(uint32 addr, uint8 v);
extern uint8 *rave_h_host(uint32 addr);
extern uint32 rave_h_slot_tvect(int slot);
#define RAVE_R32 rave_h_read32
#define RAVE_R16 rave_h_read16
#define RAVE_W32 rave_h_write32
#define RAVE_W8 rave_h_write8
#define RAVE_HOST rave_h_host
#define D(x) ;
#else
#include "cpu_emulation.h"
#include "thunks.h"
#include "macos_util.h"
#include "prefs.h"
#include "xlowmem.h"
#define RAVE_R32 ReadMacInt32
#define RAVE_R16 ReadMacInt16
#define RAVE_W32 WriteMacInt32
#define RAVE_W8 WriteMacInt8
#define RAVE_HOST Mac2HostAddr
#define DEBUG 0
#include "debug.h"
#endif

// TQAError
enum {
	kQANoErr = 0, kQAError = 1, kQAOutOfMemory = 2, kQANotSupported = 3,
	kQAOutOfDate = 4, kQAParamErr = 5, kQAGestaltUnknown = 6
};

// TQAEngineMethodTag, passed to getMethod
enum {
	kQADrawPrivateNew = 0, kQADrawPrivateDelete = 1, kQAEngineCheckDevice = 2, kQAEngineGestalt = 3,
	kQATextureNew = 4, kQATextureDetach = 5, kQATextureDelete = 6, kQABitmapNew = 7,
	kQABitmapDetach = 8, kQABitmapDelete = 9, kQAColorTableNew = 10, kQAColorTableDelete = 11,
	kQATextureBindColorTable = 12, kQABitmapBindColorTable = 13, kQAAccessTexture = 14,
	kQAAccessTextureEnd = 15, kQAAccessBitmap = 16, kQAAccessBitmapEnd = 17, kQAEngineMethodCount = 18
};

// TQAGestaltSelector
enum {
	kQAGestalt_OptionalFeatures = 0, kQAGestalt_FastFeatures = 1, kQAGestalt_VendorID = 2,
	kQAGestalt_EngineID = 3, kQAGestalt_Revision = 4, kQAGestalt_ASCIINameLength = 5,
	kQAGestalt_ASCIIName = 6, kQAGestalt_TextureMemory = 7, kQAGestalt_FastTextureMemory = 8,
	kQAGestalt_DrawContextPixelTypesAllowed = 9, kQAGestalt_DrawContextPixelTypesPreferred = 10,
	kQAGestalt_TexturePixelTypesAllowed = 11, kQAGestalt_TexturePixelTypesPreferred = 12,
	kQAGestalt_BitmapPixelTypesAllowed = 13, kQAGestalt_BitmapPixelTypesPreferred = 14,
	kQAGestalt_OptionalFeatures2 = 15, kQAGestalt_MultiTextureMax = 16
};

// TQADrawMethodTag; the manager keeps draw method tag t at context + 8 + 4 * t
enum {
	kQASetFloat = 0, kQASetInt = 1, kQASetPtr = 2, kQAGetFloat = 3, kQAGetInt = 4, kQAGetPtr = 5,
	kQADrawPoint = 6, kQADrawLine = 7, kQADrawTriGouraud = 8, kQADrawTriTexture = 9,
	kQADrawVGouraud = 10, kQADrawVTexture = 11, kQADrawBitmap = 12, kQARenderStart = 13,
	kQARenderEnd = 14, kQARenderAbort = 15, kQAFlush = 16, kQASync = 17,
	kQASubmitVerticesGouraud = 18, kQASubmitVerticesTexture = 19, kQADrawTriMeshGouraud = 20,
	kQADrawTriMeshTexture = 21, kQASetNoticeMethod = 22, kQAGetNoticeMethod = 23,
	kQASubmitMultiTextureParams = 24, kQAAccessDrawBuffer = 25, kQAAccessDrawBufferEnd = 26,
	kQAAccessZBuffer = 27, kQAAccessZBufferEnd = 28, kQAClearDrawBuffer = 29, kQAClearZBuffer = 30,
	kQATextureFromContext = 31, kQABitmapFromContext = 32, kQABusy = 33, kQASwapBuffers = 34,
	kQADrawMethodCount = 35
};

// Tags used (TQATagInt / TQATagFloat)
enum {
	kTag_ZFunction = 0, kTag_ColorBG_a = 1, kTag_ColorBG_r = 2, kTag_ColorBG_g = 3, kTag_ColorBG_b = 4,
	kTag_Width = 5, kTag_ZMinOffset = 6, kTag_ZMinScale = 7, kTag_Antialias = 8, kTag_Blend = 9,
	kTag_TextureFilter = 11, kTag_TextureOp = 12, kTag_Texture = 13, kTag_FogMode = 17,
	kTag_FogColor_a = 18, kTag_FogColor_r = 19, kTag_FogColor_g = 20, kTag_FogColor_b = 21,
	kTag_FogStart = 22, kTag_FogEnd = 23, kTag_FogDensity = 24, kTag_FogMaxDepth = 25,
	kTag_MultiTexture = 26, kTag_ZBufferMask = 28, kTag_MultiTextureEnable = 33, kTag_MultiTextureCurrent = 34,
	kTag_MultiTextureOp = 35, kTag_MultiTextureFilter = 36, kTag_MultiTextureWrapU = 37, kTag_MultiTextureWrapV = 38,
	kTag_MultiTextureFactor = 51,
	kTagGL_TextureWrapU = 101, kTagGL_TextureWrapV = 102,
	kTag_DepthBG = 112, kTagCount = 160
};

// kQATextureOp_xxx (mask) and kQAGL_Clamp
enum { kQATextureOp_Shrink = 1 << 3, kQAGL_Clamp = 1 };

// kQATexture_xxx flags
enum { kQATexture_Mipmap = 1 << 1, kQATexture_FlipOrigin = 1 << 6 };

// TQAImagePixelType values of textures and colour tables (draw contexts use kRavePix_xxx)
enum { kQAPixel_CL4 = 5, kQAPixel_CL8 = 6, kQAPixel_RGB8_332 = 9, kQAPixel_ARGB16_4444 = 10,
       kQAPixel_ACL16_88 = 11, kQAPixel_I8 = 12, kQAPixel_AI16_88 = 13 };

// TQAVertexMode
enum { kQAVertexMode_Point = 0, kQAVertexMode_Line, kQAVertexMode_Polyline, kQAVertexMode_Tri,
       kQAVertexMode_Strip, kQAVertexMode_Fan };

// TQADeviceType. TQADevice = { long deviceType; union { TQADeviceMemory memoryDevice; GDHandle gDevice; } },
// TQADeviceMemory = { long rowBytes; long pixelType; long width; long height; void *baseAddr; }
enum { kQADeviceMemory = 0, kQADeviceGDevice = 1 };

// kQAContext_xxx
enum { kQAContext_NoZBuffer = 1 << 0, kQAContext_DeepZ = 1 << 1 };

// Method stub slots: engine methods use their tag, draw methods 100 + tag
enum { SLOT_ENGINE_BASE = 0, SLOT_DRAW_BASE = 100, SLOT_GETMETHOD = 200 };

static const char kEngineName[] = "SheepShaver";
static const uint32 kEngineVendor = 0x53686565;		// 'Shee'

static bool rave_trace;
static bool rave_stats;
static bool rave_detail;		// log every draw call of the current frame

// Diagnostics (pref "ravestats"): what each draw context was asked to do
struct RaveStats {
	uint32 calls[kQADrawMethodCount];
	uint32 verts;
	float zmin, zmax, wmin, wmax;
	uint32 zfuncs, blends, texops, textured, fogs;
	void reset() { memset(this, 0, sizeof *this); zmin = wmin = 1e30f; zmax = wmax = -1e30f; }
};


/*
 *  Method stubs: li r11,slot; <NATIVE_RAVE_METHOD>; blr, each with its own TVECT
 */

#ifdef RAVE_HARNESS
static uint32 slot_tvect(int slot) { return rave_h_slot_tvect(slot); }
#else
static uint32 engine_tvect[kQAEngineMethodCount], draw_tvect[kQADrawMethodCount], getmethod_tvect;

static uint32 make_stub(int slot)
{
	uint32 base = SheepMem::Reserve(20);
	WriteMacInt32(base + 0, base + 8);		// TVECT: code, TOC (not used)
	WriteMacInt32(base + 4, 0);
	WriteMacInt32(base + 8, 0x39600000 | (uint32)slot);	// li r11,slot
	WriteMacInt32(base + 12, NativeOpcode(NATIVE_RAVE_METHOD));	// returns to lr
	WriteMacInt32(base + 16, 0x4e800020);		// blr
	return base;
}

static uint32 slot_tvect(int slot)
{
	if (slot == SLOT_GETMETHOD)
		return getmethod_tvect;
	if (slot >= SLOT_DRAW_BASE)
		return draw_tvect[slot - SLOT_DRAW_BASE];
	return engine_tvect[slot - SLOT_ENGINE_BASE];
}
#endif


/*
 *  Guest data helpers
 */

// n-th integer argument of a guest call (n counts from 0 for r3); beyond r10 it is on the stack
static uint32 arg(const RaveGuestCall *c, int n)
{
	return n < 8 ? c->r[n] : RAVE_R32(c->sp + 24 + 4 * (uint32)(n - 8));
}

static float rf32(uint32 addr)
{
	const uint32 u = RAVE_R32(addr);
	float f;
	memcpy(&f, &u, sizeof f);
	return f;
}


/*
 *  Textures and colour tables. The guest gets opaque TQATexture * / TQAColorTable *
 *  values; ours are small integers (index + 1). The image memory passed to TextureNew
 *  stays the engine's until TextureDetach, and programs may fill it after TextureNew
 *  (QuickDraw 3D does), so until then the pixels are copied again whenever they change.
 */

struct RaveColorTable {
	std::vector<uint32> rgb;		// 0x00RRGGBB entries
	bool transparent0;
};

struct RaveTexture {
	uint32 pixel_type, flags;
	int levels;
	int w[16], h[16], row[16];
	std::vector<uint8> raw[16];		// level data exactly as the guest gave it
	uint32 pixmap[16];			// guest address of each level, until detached
	bool detached;
	uint32 table;				// bound colour table, 0 if none
	void *back;				// back end texture
};

static std::vector<RaveTexture *> g_tex;
static std::vector<RaveColorTable *> g_tables;

static uint8 e5(uint32 v) { return (uint8)((v << 3) | (v >> 2)); }
static uint8 e4(uint32 v) { return (uint8)(v * 17); }

static bool texture_pixel_type_ok(uint32 t)
{
	return t == kRavePix_RGB16 || t == kRavePix_ARGB16 || t == kRavePix_RGB32 || t == kRavePix_ARGB32 ||
	       t == kQAPixel_CL4 || t == kQAPixel_CL8 || t == kQAPixel_RGB8_332 || t == kQAPixel_ARGB16_4444 ||
	       t == kQAPixel_ACL16_88 || t == kQAPixel_I8 || t == kQAPixel_AI16_88;
}

static bool is_cl(uint32 t) { return t == kQAPixel_CL4 || t == kQAPixel_CL8 || t == kQAPixel_ACL16_88; }

static void table_entry(const RaveColorTable *ct, uint32 idx, uint8 *out, bool want_alpha)
{
	uint32 rgb = 0;
	bool a_on = true;
	if (ct && idx < ct->rgb.size()) {
		rgb = ct->rgb[idx];
		a_on = !(ct->transparent0 && idx == 0);
	}
	out[0] = (uint8)(rgb >> 16);
	out[1] = (uint8)(rgb >> 8);
	out[2] = (uint8)rgb;
	if (want_alpha)
		out[3] = a_on ? 255 : 0;
}

// One image level to 8-bit RGBA, top row first
static void to_rgba(const RaveTexture *t, int level, const RaveColorTable *ct, std::vector<uint8> &out)
{
	const int w = t->w[level], h = t->h[level], row = t->row[level];
	out.assign((size_t)w * (size_t)h * 4, 255);
	const bool flip = (t->flags & kQATexture_FlipOrigin) != 0;
	for (int y = 0; y < h; y++) {
		const uint8 *s = &t->raw[level][(size_t)(flip ? h - 1 - y : y) * (size_t)row];
		uint8 *d = &out[(size_t)y * (size_t)w * 4];
		for (int x = 0; x < w; x++, d += 4) {
			switch (t->pixel_type) {
			case kRavePix_RGB16: case kRavePix_ARGB16: {
				const uint32 v = ((uint32)s[x * 2] << 8) | s[x * 2 + 1];
				d[0] = e5((v >> 10) & 31); d[1] = e5((v >> 5) & 31); d[2] = e5(v & 31);
				d[3] = t->pixel_type == kRavePix_ARGB16 ? ((v & 0x8000) ? 255 : 0) : 255;
				break;
			}
			case kRavePix_RGB32: case kRavePix_ARGB32:
				d[0] = s[x * 4 + 1]; d[1] = s[x * 4 + 2]; d[2] = s[x * 4 + 3];
				d[3] = t->pixel_type == kRavePix_ARGB32 ? s[x * 4] : 255;
				break;
			case kQAPixel_CL4:
				table_entry(ct, (x & 1) ? (s[x >> 1] & 15u) : (s[x >> 1] >> 4), d, true);
				break;
			case kQAPixel_CL8:
				table_entry(ct, s[x], d, true);
				break;
			case kQAPixel_RGB8_332: {
				const uint32 v = s[x];
				d[0] = (uint8)(((v >> 5) & 7) * 255 / 7); d[1] = (uint8)(((v >> 2) & 7) * 255 / 7); d[2] = (uint8)((v & 3) * 85);
				break;
			}
			case kQAPixel_ARGB16_4444: {
				const uint32 v = ((uint32)s[x * 2] << 8) | s[x * 2 + 1];
				d[3] = e4((v >> 12) & 15); d[0] = e4((v >> 8) & 15); d[1] = e4((v >> 4) & 15); d[2] = e4(v & 15);
				break;
			}
			case kQAPixel_ACL16_88:
				table_entry(ct, s[x * 2 + 1], d, false);
				d[3] = s[x * 2];
				break;
			case kQAPixel_I8:
				d[0] = d[1] = d[2] = s[x];
				break;
			case kQAPixel_AI16_88:
				d[0] = d[1] = d[2] = s[x * 2 + 1];
				d[3] = s[x * 2];
				break;
			}
		}
	}
}

static void texture_build(RaveTexture *t)
{
	if (t->back) {
		RaveTexDelete(t->back);
		t->back = NULL;
	}
	const RaveColorTable *ct = t->table >= 1 && t->table <= g_tables.size() ? g_tables[t->table - 1] : NULL;
	if (is_cl(t->pixel_type) && !ct)
		return;			// drawn untextured until a table is bound
	std::vector<std::vector<uint8> > rgba((size_t)t->levels);
	std::vector<const uint8 *> ptrs((size_t)t->levels);
	for (int i = 0; i < t->levels; i++) {
		to_rgba(t, i, ct, rgba[(size_t)i]);
		ptrs[(size_t)i] = rgba[(size_t)i].data();
	}
	t->back = RaveTexNew(t->levels, t->w, t->h, ptrs.data());
	// Diagnostics: write level 0 as a PPM file into the directory named by RAVE_DUMP_DIR
	static const char *dump_dir = getenv("RAVE_DUMP_DIR");
	if (dump_dir) {
		static int serial;
		char path[512];
		snprintf(path, sizeof path, "%s/tex%03d_type%u_%dx%d_row%d.ppm", dump_dir, serial++, (unsigned)t->pixel_type, t->w[0], t->h[0], t->row[0]);
		FILE *f = fopen(path, "wb");
		if (f) {
			fprintf(f, "P6\n%d %d\n255\n", t->w[0], t->h[0]);
			for (size_t i = 0; i < rgba[0].size(); i += 4)
				fwrite(&rgba[0][i], 1, 3, f);
			fclose(f);
		}
	}
}

static RaveTexture *texture_from_guest(uint32 h)
{
	return h >= 1 && h <= g_tex.size() ? g_tex[h - 1] : NULL;
}

// Copy the guest's pixels again if they changed since the last copy
static void texture_refresh(RaveTexture *t)
{
	if (t->detached)
		return;
	bool changed = false;
	for (int i = 0; i < t->levels; i++) {
		const uint8 *src = RAVE_HOST(t->pixmap[i]);
		if (memcmp(t->raw[i].data(), src, t->raw[i].size()) != 0) {
			memcpy(t->raw[i].data(), src, t->raw[i].size());
			changed = true;
		}
	}
	if (changed)
		texture_build(t);
}


/*
 *  Draw contexts
 */

struct RaveCtx {
	uint32 guest;			// the manager's TQADrawContext
	void *back;			// back end context
	uint32 base;			// device memory (guest address of device pixel 0,0)
	int row, pix, w, h;		// device row bytes, pixel type, context size in pixels
	int rl, rt;			// context origin in the device
	bool zbuf;
	uint32 clip_rgn;		// RgnHandle in global coordinates, or 0
	int gl, gt;			// the context rectangle's top-left in the clip region's coordinates
	uint32 ints[kTagCount];
	float floats[kTagCount];
	std::vector<RaveVertex> mesh;	// vertices from SubmitVertices*
	std::vector<float> mesh_mt;	// SubmitMultiTextureParams: invW, uOverW, vOverW per vertex
	uint32 flags;			// kQAContext_xxx it was created with
	RaveStats stats;
};

static std::vector<RaveCtx *> g_ctx;	// drawPrivate = index + 1

static RaveCtx *ctx_from_guest(uint32 guest)
{
	if (!guest)
		return NULL;
	const uint32 id = RAVE_R32(guest);	// drawPrivate is the context's first field
	return id >= 1 && id <= g_ctx.size() ? g_ctx[id - 1] : NULL;
}

static void ctx_defaults(RaveCtx *c)
{
	memset(c->ints, 0, sizeof c->ints);
	memset(c->floats, 0, sizeof c->floats);
	c->ints[kTag_ZBufferMask] = 1;		// kQAZBufferMask_Enable
	c->ints[kTag_ZFunction] = c->zbuf ? 1 : 0;	// RAVE's default: kQAZFunction_LT with a Z buffer, else None
	c->floats[kTag_DepthBG] = 1.0f;
	c->floats[kTag_Width] = 1.0f;
	RaveBackendZMin(&c->floats[kTag_ZMinOffset], &c->floats[kTag_ZMinScale]);
}

static bool pixel_type_ok(uint32 t)
{
	return t == kRavePix_RGB16 || t == kRavePix_ARGB16 || t == kRavePix_RGB32 || t == kRavePix_ARGB32;
}

struct DevInfo {
	uint32 base;		// guest address of device pixel (0,0)
	int row, pix;		// row bytes, pixel type
	int w, h;		// device size in pixels
	int org_x, org_y;	// global coordinates of device pixel (0,0)
};

static bool parse_device(uint32 dev, DevInfo *d)
{
	memset(d, 0, sizeof *d);
	if (!dev)
		return false;
	const uint32 type = RAVE_R32(dev);
	if (type == kQADeviceMemory) {
		d->row = (int32)RAVE_R32(dev + 4);
		d->pix = (int)RAVE_R32(dev + 8);
		d->w = (int32)RAVE_R32(dev + 12);
		d->h = (int32)RAVE_R32(dev + 16);
		d->base = RAVE_R32(dev + 20);
	} else if (type == kQADeviceGDevice) {
		// GDevice: gdPMap (handle to PixMap) at +22, gdRect at +34 (top, left, bottom, right)
		const uint32 gh = RAVE_R32(dev + 4);
		const uint32 gd = gh ? RAVE_R32(gh) : 0;
		if (!gd)
			return false;
		const uint32 pmh = RAVE_R32(gd + 22);
		const uint32 pm = pmh ? RAVE_R32(pmh) : 0;
		if (!pm)
			return false;
		d->base = RAVE_R32(pm + 0);
		d->row = (int)(RAVE_R16(pm + 4) & 0x3fff);
		const int depth = (int)RAVE_R16(pm + 32);	// pixelSize
		d->pix = depth == 32 ? kRavePix_RGB32 : depth == 16 ? kRavePix_RGB16 : 0;
		const int gt = (int16)RAVE_R16(gd + 34), gl = (int16)RAVE_R16(gd + 36);
		const int gb = (int16)RAVE_R16(gd + 38), gr = (int16)RAVE_R16(gd + 40);
		d->w = gr - gl;
		d->h = gb - gt;
		d->org_x = gl;
		d->org_y = gt;
	} else {
		return false;
	}
	return pixel_type_ok((uint32)d->pix) && d->w >= 1 && d->h >= 1 && d->w <= 8192 && d->h <= 8192 &&
	       d->base != 0 && d->row > 0;
}

static uint32 device_check(uint32 dev)
{
	DevInfo d;
	return parse_device(dev, &d) ? kQANoErr : kQANotSupported;
}

// drawPrivateNew(TQADrawContext *newDrawContext, const TQADevice *device, const TQARect *rect,
//                const TQAClip *clip, unsigned long flags)
static uint32 draw_private_new(const RaveGuestCall *c)
{
	const uint32 ctxg = arg(c, 0), dev = arg(c, 1), rect = arg(c, 2), clip = arg(c, 3), flags = arg(c, 4);
	if (!ctxg || !dev || !rect)
		return kQAParamErr;
	DevInfo d;
	if (!parse_device(dev, &d))
		return kQANotSupported;
	uint32 clip_rgn = 0;
	if (clip) {
		if (RAVE_R32(clip) != 0)	// only a Macintosh region (kQAClipRgn)
			return kQANotSupported;
		clip_rgn = RAVE_R32(clip + 4);
	}
	// TQARect is { left, right, top, bottom } in global coordinates
	const int left = (int32)RAVE_R32(rect + 0) - d.org_x, right = (int32)RAVE_R32(rect + 4) - d.org_x;
	const int top = (int32)RAVE_R32(rect + 8) - d.org_y, bottom = (int32)RAVE_R32(rect + 12) - d.org_y;
	if (right - left < 1 || bottom - top < 1 || left < 0 || top < 0 || right > d.w || bottom > d.h)
		return kQAParamErr;
	for (uint32 tag = 0; tag < kQADrawMethodCount; tag++)
		if (!slot_tvect((int)(SLOT_DRAW_BASE + tag)))
			return kQAError;
	RaveCtx *x = new RaveCtx();
	x->guest = ctxg;
	x->row = d.row;
	x->pix = d.pix;
	x->base = d.base;
	x->rl = left;
	x->rt = top;
	x->w = right - left;
	x->h = bottom - top;
	x->zbuf = (flags & kQAContext_NoZBuffer) == 0;
	x->flags = flags;
	x->stats.reset();
	x->clip_rgn = clip_rgn;
	x->gl = (int32)RAVE_R32(rect + 0);
	x->gt = (int32)RAVE_R32(rect + 8);
	ctx_defaults(x);
	x->back = RaveCtxNew(x->w, x->h, x->zbuf);
	if (!x->back) {
		delete x;
		return kQAOutOfMemory;
	}
	// Reuse a free index
	size_t id = 0;
	while (id < g_ctx.size() && g_ctx[id])
		id++;
	if (id == g_ctx.size())
		g_ctx.push_back(x);
	else
		g_ctx[id] = x;
	RAVE_W32(ctxg + 0, (uint32)(id + 1));	// drawPrivate
	RAVE_W32(ctxg + 4, 3);			// version: kQAVersion_1_5
	for (uint32 tag = 0; tag < kQADrawMethodCount; tag++)
		RAVE_W32(ctxg + 8 + 4 * tag, slot_tvect((int)(SLOT_DRAW_BASE + tag)));
	D(bug("RAVE: draw context %u: %dx%d at %d,%d, pixel type %d, z %d%s, device %08x, clip %08x\n",
	      (unsigned)(id + 1), x->w, x->h, x->rl, x->rt, x->pix, (int)x->zbuf,
	      (flags & kQAContext_DeepZ) ? " deep" : "", (unsigned)x->base, (unsigned)clip_rgn));
	return kQANoErr;
}

static void draw_private_delete(uint32 priv)
{
	if (priv >= 1 && priv <= g_ctx.size() && g_ctx[priv - 1]) {
		RaveCtxDelete(g_ctx[priv - 1]->back);
		delete g_ctx[priv - 1];
		g_ctx[priv - 1] = NULL;
	}
}

static RaveBatch batch_for(const RaveCtx *c, uint32 nverts, bool textured)
{
	RaveBatch b;
	memset(&b, 0, sizeof b);
	b.count = nverts;
	const int z = c->zbuf ? (int)c->ints[kTag_ZFunction] : 0;
	b.zfunc = (uint8)z;
	b.zwrite = (z != 0 && c->ints[kTag_ZBufferMask] != 0) ? 1 : 0;
	b.blend = (uint8)c->ints[kTag_Blend];
	b.fogmode = (uint8)c->ints[kTag_FogMode];
	b.fog[0] = c->floats[kTag_FogColor_a]; b.fog[1] = c->floats[kTag_FogColor_r];
	b.fog[2] = c->floats[kTag_FogColor_g]; b.fog[3] = c->floats[kTag_FogColor_b];
	b.fog[4] = c->floats[kTag_FogStart]; b.fog[5] = c->floats[kTag_FogEnd];
	b.fog[6] = c->floats[kTag_FogDensity]; b.fog[7] = c->floats[kTag_FogMaxDepth];
	if (textured) {
		RaveTexture *t = texture_from_guest(c->ints[kTag_Texture]);
		if (t && t->back) {
			b.tex = t->back;
			b.texop = (uint8)c->ints[kTag_TextureOp];
			b.filter = (uint8)c->ints[kTag_TextureFilter];
			b.clamp = ((c->ints[kTag_TextureOp] & kQATextureOp_Shrink) ||
				   c->ints[kTagGL_TextureWrapU] == kQAGL_Clamp || c->ints[kTagGL_TextureWrapV] == kQAGL_Clamp) ? 1 : 0;
		}
	}
	if (b.tex && c->ints[kTag_MultiTextureEnable] >= 1) {
		RaveTexture *t2 = texture_from_guest(c->ints[kTag_MultiTexture]);
		if (t2 && t2->back) {
			b.tex2 = t2->back;
			b.mtop = (uint8)c->ints[kTag_MultiTextureOp];
			b.mtfilter = (uint8)c->ints[kTag_MultiTextureFilter];
			b.mtclamp = (c->ints[kTag_MultiTextureWrapU] == kQAGL_Clamp || c->ints[kTag_MultiTextureWrapV] == kQAGL_Clamp) ? 1 : 0;
			b.mtfactor = c->floats[kTag_MultiTextureFactor];
		}
	}
	return b;
}

// TQAVGouraud: x, y, z, invW, r, g, b, a (32 bytes)
static void read_gouraud(uint32 a, RaveVertex *v)
{
	memset(v, 0, sizeof *v);
	v->x = rf32(a + 0); v->y = rf32(a + 4); v->z = rf32(a + 8); v->invW = rf32(a + 12);
	v->r = rf32(a + 16); v->g = rf32(a + 20); v->b = rf32(a + 24); v->a = rf32(a + 28);
}

// TQAVTexture: the same, then uOverW, vOverW, kd_r, kd_g, kd_b, ks_r, ks_g, ks_b (64 bytes).
// RAVE's v runs from the bottom of the image (v = 0) to the top (v = 1), while the back
// end reads image row 0 at v = 0: use 1 - v, that is invW - vOverW.
static void read_texture(uint32 a, RaveVertex *v)
{
	read_gouraud(a, v);
	v->uow = rf32(a + 32); v->vow = v->invW - rf32(a + 36);
	v->kd[0] = rf32(a + 40); v->kd[1] = rf32(a + 44); v->kd[2] = rf32(a + 48);
	v->ks[0] = rf32(a + 52); v->ks[1] = rf32(a + 56); v->ks[2] = rf32(a + 60);
}

static void emit(RaveCtx *c, const RaveVertex *v, uint32 n, bool textured = false, bool multi = false)
{
	RaveBatch b = batch_for(c, n, textured);
	if (!multi)
		b.tex2 = NULL;		// second-layer coordinates only come with submitted vertex arrays
	if (rave_detail) {
		float mn[8], mx[8];
		for (int k = 0; k < 8; k++) { mn[k] = 1e30f; mx[k] = -1e30f; }
		for (uint32 i = 0; i < n; i++) {
			const float f[8] = { v[i].r, v[i].g, v[i].b, v[i].a, v[i].kd[0], v[i].kd[1], v[i].kd[2], v[i].ks[0] };
			for (int k = 0; k < 8; k++) { if (f[k] < mn[k]) mn[k] = f[k]; if (f[k] > mx[k]) mx[k] = f[k]; }
		}
		printf("RAVE detail:   %u verts tex %u texop %u filter %u blend %u | rgb %.2f..%.2f %.2f..%.2f %.2f..%.2f a %.2f..%.2f | kd %.2f..%.2f %.2f..%.2f %.2f..%.2f ks %.2f..%.2f\n",
		       (unsigned)n, textured ? (unsigned)c->ints[kTag_Texture] : 0, (unsigned)b.texop, (unsigned)b.filter, (unsigned)b.blend,
		       mn[0], mx[0], mn[1], mx[1], mn[2], mx[2], mn[3], mx[3], mn[4], mx[4], mn[5], mx[5], mn[6], mx[6], mn[7], mx[7]);
	}
	if (rave_stats) {
		RaveStats &s = c->stats;
		s.verts += n;
		for (uint32 i = 0; i < n; i++) {
			if (v[i].z < s.zmin) s.zmin = v[i].z;
			if (v[i].z > s.zmax) s.zmax = v[i].z;
			if (v[i].invW < s.wmin) s.wmin = v[i].invW;
			if (v[i].invW > s.wmax) s.wmax = v[i].invW;
		}
		s.zfuncs |= 1u << (b.zfunc & 31);
		s.blends |= 1u << (b.blend & 31);
		s.texops |= 1u << (b.texop & 31);
		s.fogs |= 1u << (b.fogmode & 31);
		if (b.tex)
			s.textured += n;
	}
	RaveCtxDraw(c->back, &b, v);
}

// A line as a quad of the current width
static void emit_line(RaveCtx *c, const RaveVertex &a, const RaveVertex &b)
{
	float dx = b.x - a.x, dy = b.y - a.y;
	const float len = sqrtf(dx * dx + dy * dy);
	const float hw = 0.5f * (c->floats[kTag_Width] > 0.0f ? c->floats[kTag_Width] : 1.0f);
	if (len < 1e-6f) {
		dx = 1.0f;
		dy = 0.0f;
	} else {
		dx /= len;
		dy /= len;
	}
	const float nx = -dy * hw, ny = dx * hw;
	RaveVertex q[4] = { a, a, b, b };
	q[0].x += nx; q[0].y += ny;
	q[1].x -= nx; q[1].y -= ny;
	q[2].x += nx; q[2].y += ny;
	q[3].x -= nx; q[3].y -= ny;
	const RaveVertex tri[6] = { q[0], q[1], q[2], q[2], q[1], q[3] };
	emit(c, tri, 6);
}

// A point as a square of the current width
static void emit_point(RaveCtx *c, const RaveVertex &p)
{
	const float hw = 0.5f * (c->floats[kTag_Width] > 0.0f ? c->floats[kTag_Width] : 1.0f);
	RaveVertex q[4] = { p, p, p, p };
	q[0].x -= hw; q[0].y -= hw;
	q[1].x += hw; q[1].y -= hw;
	q[2].x -= hw; q[2].y += hw;
	q[3].x += hw; q[3].y += hw;
	const RaveVertex tri[6] = { q[0], q[1], q[2], q[2], q[1], q[3] };
	emit(c, tri, 6);
}

// Triangles of a vertex list in kQAVertexMode_Tri, _Strip or _Fan order
static void triangulate(const std::vector<RaveVertex> &v, uint32 mode, std::vector<RaveVertex> &out)
{
	const size_t n = v.size();
	if (mode == kQAVertexMode_Tri) {
		for (size_t i = 0; i + 2 < n; i += 3) {
			out.push_back(v[i]); out.push_back(v[i + 1]); out.push_back(v[i + 2]);
		}
	} else if (mode == kQAVertexMode_Strip) {
		for (size_t i = 0; i + 2 < n; i++) {
			const bool odd = (i & 1) != 0;
			out.push_back(v[i]); out.push_back(v[odd ? i + 2 : i + 1]); out.push_back(v[odd ? i + 1 : i + 2]);
		}
	} else if (mode == kQAVertexMode_Fan) {
		for (size_t i = 1; i + 1 < n; i++) {
			out.push_back(v[0]); out.push_back(v[i]); out.push_back(v[i + 1]);
		}
	}
}

/*
 *  The context's 2D clip is a QuickDraw region (rgnSize, rgnBBox, then per scan line: y, the
 *  inversion points, 0x7fff; a final y of 0x7fff ends it). Fill mask[w*h] with 1 where the
 *  context pixel (x, y) lies inside it.
 */
static bool region_mask(uint32 handle, int gl, int gt, int w, int h, std::vector<uint8> &mask)
{
	const uint32 rgn = handle ? RAVE_R32(handle) : 0;
	if (!rgn)
		return false;
	const unsigned size = RAVE_R16(rgn);
	if (size < 10 || size > 32768)
		return false;
	const int t = (int16)RAVE_R16(rgn + 2), l = (int16)RAVE_R16(rgn + 4);
	const int b = (int16)RAVE_R16(rgn + 6), r = (int16)RAVE_R16(rgn + 8);
	mask.assign((size_t)w * (size_t)h, 0);
	struct Filler {
		std::vector<uint8> &mask; int gl, gt, w, h;
		void operator()(int y, const int *pts, int np) {
			if (y < gt || y >= gt + h)
				return;
			uint8 *row = &mask[(size_t)(y - gt) * (size_t)w];
			for (int i = 0; i + 1 < np; i += 2)
				for (int x = pts[i] > gl ? pts[i] : gl; x < pts[i + 1] && x < gl + w; x++)
					row[x - gl] = 1;
		}
	} fill = { mask, gl, gt, w, h };
	if (size == 10) {	// rectangular
		const int pts[2] = { l, r };
		for (int y = t; y < b; y++)
			fill(y, pts, 2);
		return true;
	}
	int pts[64], np = 0, cur = t;
	uint32 a = rgn + 10;
	const uint32 end = rgn + size;
	for (;;) {
		if (a + 2 > end)
			return false;
		const int y = (int16)RAVE_R16(a);
		a += 2;
		for (; cur < y && cur < b; cur++)
			fill(cur, pts, np);
		if (y == 0x7fff)
			return true;
		int line[64], nl = 0;
		for (;;) {
			if (a + 2 > end)
				return false;
			const int x = (int16)RAVE_R16(a);
			a += 2;
			if (x == 0x7fff)
				break;
			if (nl < 64)
				line[nl++] = x;
		}
		// The new inversion points toggle the current ones
		int merged[128], nm = 0, i = 0, j = 0;
		while (i < np || j < nl) {
			if (j >= nl || (i < np && pts[i] < line[j]))
				merged[nm++] = pts[i++];
			else if (i >= np || line[j] < pts[i])
				merged[nm++] = line[j++];
			else {
				i++;
				j++;
			}
		}
		np = nm > 64 ? 64 : nm;
		memcpy(pts, merged, (size_t)np * sizeof(int));
		cur = y;
	}
}

// Write the finished frame into the device
static uint32 resolve(RaveCtx *c)
{
	const size_t bpp = (c->pix == kRavePix_RGB16 || c->pix == kRavePix_ARGB16) ? 2 : 4;
	uint8 *origin = RAVE_HOST(c->base) + (size_t)c->rt * (size_t)c->row + (size_t)c->rl * bpp;
	std::vector<uint8> mask;
	const bool clipped = c->clip_rgn && region_mask(c->clip_rgn, c->gl, c->gt, c->w, c->h, mask);
	if (!RaveCtxResolve(c->back, origin, c->row, c->pix, clipped ? mask.data() : NULL))
		return kQAError;
	return kQANoErr;
}


static const char *const short_name[kQADrawMethodCount] = {
	"SetF", "SetI", "SetP", "GetF", "GetI", "GetP", "Point", "Line", "TriG", "TriT", "VG", "VT", "Bitmap",
	"Start", "End", "Abort", "Flush", "Sync", "SubG", "SubT", "MeshG", "MeshT", "SetNotice", "GetNotice",
	"SubMT", "AccDB", "AccDBEnd", "AccZ", "AccZEnd", "ClrDB", "ClrZ", "TexFromCtx", "BmpFromCtx", "Busy", "Swap"
};

static const char *draw_method_name(uint32 tag)
{
	return short_name[tag];
}

// Every two seconds: one line per draw context, then the back end's pixel counts;
// the frame after that is logged call by call
static void print_stats(void)
{
	static time_t last;
	const time_t now = time(NULL);
	if (rave_detail) {
		rave_detail = false;
		printf("RAVE detail: end of frame\n");
	}
	if (now - last < 2)
		return;
	last = now;
	rave_detail = true;
	for (size_t i = 0; i < g_ctx.size(); i++) {
		RaveCtx *c = g_ctx[i];
		if (!c)
			continue;
		RaveStats &s = c->stats;
		printf("RAVE stats: ctx %u %dx%d flags %x zbuf %d | verts %u (textured %u) z %g..%g invW %g..%g | zfunc %x blend %x texop %x fog %x |",
		       (unsigned)(i + 1), c->w, c->h, (unsigned)c->flags, (int)c->zbuf, (unsigned)s.verts, (unsigned)s.textured,
		       s.verts ? s.zmin : 0, s.verts ? s.zmax : 0, s.verts ? s.wmin : 0, s.verts ? s.wmax : 0,
		       (unsigned)s.zfuncs, (unsigned)s.blends, (unsigned)s.texops, (unsigned)s.fogs);
		for (int t = 0; t < kQADrawMethodCount; t++)
			if (s.calls[t])
				printf(" %s %u", short_name[t], (unsigned)s.calls[t]);
		printf("\n");
		s.reset();
	}
	uint64 b[5];
	RaveBackendTakeStats(b);
	printf("RAVE stats: triangles %llu, pixels tested %llu, outside z 0..1 %llu, failed depth test %llu, written %llu\n",
	       (unsigned long long)b[0], (unsigned long long)b[1], (unsigned long long)b[2], (unsigned long long)b[3], (unsigned long long)b[4]);
	fflush(stdout);
}


/*
 *  Draw methods: r3 is the draw context, floats arrive in f1
 */

static void draw_method(uint32 tag, const RaveGuestCall *call, RaveGuestResult *res)
{
	RaveCtx *c = ctx_from_guest(arg(call, 0));
	if (!c) {
		res->r3 = kQAParamErr;
		return;
	}
	if (rave_stats && tag < kQADrawMethodCount)
		c->stats.calls[tag]++;
	if (rave_detail && tag != kQAGetInt && tag != kQAGetFloat && tag != kQAGetPtr)
		printf("RAVE detail: %s(%08x, %08x, %08x) f1 %g\n", tag <= kQASwapBuffers ? draw_method_name(tag) : "?",
		       (unsigned)arg(call, 1), (unsigned)arg(call, 2), (unsigned)arg(call, 3), call->f[0]);
	switch (tag) {
	case kQASetFloat: {		// (ctx, tag, float)
		const uint32 t = arg(call, 1);
		if (t < kTagCount && t != kTag_ZMinOffset && t != kTag_ZMinScale)	// those two are read-only
			c->floats[t] = (float)call->f[0];
		break;
	}
	case kQASetInt:			// (ctx, tag, long)
	case kQASetPtr: {		// (ctx, tag, const void *)
		const uint32 t = arg(call, 1);
		if (t < kTagCount)
			c->ints[t] = arg(call, 2);
		break;
	}
	case kQAGetFloat: {
		const uint32 t = arg(call, 1);
		res->f1 = t < kTagCount ? c->floats[t] : 0.0f;
		res->is_float = true;
		break;
	}
	case kQAGetInt:
	case kQAGetPtr: {
		const uint32 t = arg(call, 1);
		res->r3 = t < kTagCount ? c->ints[t] : 0;
		break;
	}
	case kQADrawPoint: {		// (ctx, const TQAVGouraud *)
		RaveVertex v;
		read_gouraud(arg(call, 1), &v);
		emit_point(c, v);
		break;
	}
	case kQADrawLine: {		// (ctx, v0, v1)
		RaveVertex a, b;
		read_gouraud(arg(call, 1), &a);
		read_gouraud(arg(call, 2), &b);
		emit_line(c, a, b);
		break;
	}
	case kQADrawTriGouraud: {	// (ctx, v0, v1, v2, flags)
		RaveVertex v[3];
		for (int i = 0; i < 3; i++)
			read_gouraud(arg(call, 1 + i), &v[i]);
		emit(c, v, 3);
		break;
	}
	case kQADrawTriTexture: {
		RaveVertex v[3];
		for (int i = 0; i < 3; i++)
			read_texture(arg(call, 1 + i), &v[i]);
		emit(c, v, 3, true);
		break;
	}
	case kQADrawVGouraud: {		// (ctx, nVertices, vertexMode, vertices[], flags[])
		const uint32 n = arg(call, 1), mode = arg(call, 2), verts = arg(call, 3);
		if (n > 65536 || !verts)
			break;
		std::vector<RaveVertex> v(n);
		for (uint32 i = 0; i < n; i++)
			read_gouraud(verts + i * 32, &v[i]);
		if (mode == kQAVertexMode_Point) {
			for (uint32 i = 0; i < n; i++)
				emit_point(c, v[i]);
		} else if (mode == kQAVertexMode_Line) {
			for (uint32 i = 0; i + 1 < n; i += 2)
				emit_line(c, v[i], v[i + 1]);
		} else if (mode == kQAVertexMode_Polyline) {
			for (uint32 i = 0; i + 1 < n; i++)
				emit_line(c, v[i], v[i + 1]);
		} else {
			std::vector<RaveVertex> out;
			triangulate(v, mode, out);
			if (!out.empty())
				emit(c, out.data(), (uint32)out.size());
		}
		break;
	}
	case kQADrawVTexture: {		// triangles, strips and fans only
		const uint32 n = arg(call, 1), mode = arg(call, 2), verts = arg(call, 3);
		if (n > 65536 || !verts || mode < kQAVertexMode_Tri || mode > kQAVertexMode_Fan)
			break;
		std::vector<RaveVertex> v(n), out;
		for (uint32 i = 0; i < n; i++)
			read_texture(verts + i * 64, &v[i]);
		triangulate(v, mode, out);
		if (!out.empty())
			emit(c, out.data(), (uint32)out.size(), true);
		break;
	}
	case kQASubmitVerticesGouraud:	// (ctx, nVertices, vertices)
	case kQASubmitVerticesTexture: {
		const uint32 n = arg(call, 1), verts = arg(call, 2);
		const bool tex = tag == kQASubmitVerticesTexture;
		c->mesh.clear();
		if (n > 1000000 || !verts)
			break;
		c->mesh.resize(n);
		for (uint32 i = 0; i < n; i++) {
			if (tex)
				read_texture(verts + i * 64, &c->mesh[i]);
			else
				read_gouraud(verts + i * 32, &c->mesh[i]);
		}
		break;
	}
	case kQASubmitMultiTextureParams: {	// (ctx, nParams, params[]): invW, uOverW, vOverW per vertex
		const uint32 n = arg(call, 1), params = arg(call, 2);
		c->mesh_mt.clear();
		if (n > 1000000 || !params)
			break;
		c->mesh_mt.resize((size_t)n * 3);
		for (uint32 i = 0; i < n * 3; i++)
			c->mesh_mt[i] = rf32(params + i * 4);
		break;
	}
	case kQADrawTriMeshGouraud:	// (ctx, nTriangles, TQAIndexedTriangle[]): flags, then three indices
	case kQADrawTriMeshTexture: {
		const uint32 n = arg(call, 1), tris = arg(call, 2);
		const bool tex = tag == kQADrawTriMeshTexture;
		if (n > 1000000 || !tris)
			break;
		std::vector<RaveVertex> out;
		out.reserve((size_t)n * 3);
		for (uint32 i = 0; i < n; i++) {
			const uint32 t = tris + i * 16;
			const uint32 idx[3] = { RAVE_R32(t + 4), RAVE_R32(t + 8), RAVE_R32(t + 12) };
			if (idx[0] >= c->mesh.size() || idx[1] >= c->mesh.size() || idx[2] >= c->mesh.size())
				continue;
			for (int k = 0; k < 3; k++) {
				RaveVertex v = c->mesh[idx[k]];
				if (tex && (size_t)idx[k] * 3 + 2 < c->mesh_mt.size()) {
					v.invW2 = c->mesh_mt[idx[k] * 3 + 0];
					v.uow2 = c->mesh_mt[idx[k] * 3 + 1];
					v.vow2 = v.invW2 - c->mesh_mt[idx[k] * 3 + 2];	// 1 - v, as in read_texture()
				}
				out.push_back(v);
			}
		}
		if (!out.empty())
			emit(c, out.data(), (uint32)out.size(), tex, tex);
		break;
	}
	case kQARenderStart: {		// (ctx, const TQARect *dirtyRect, const TQADrawContext *initialContext)
		for (size_t i = 0; i < g_tex.size(); i++)
			if (g_tex[i] && !g_tex[i]->detached)
				texture_refresh(g_tex[i]);
		const float rgba[4] = { c->floats[kTag_ColorBG_a], c->floats[kTag_ColorBG_r],
					c->floats[kTag_ColorBG_g], c->floats[kTag_ColorBG_b] };
		RaveCtxClear(c->back, rgba, c->zbuf, c->floats[kTag_DepthBG]);
		break;
	}
	case kQARenderEnd:		// (ctx, const TQARect *modifiedRect)
		res->r3 = resolve(c);
		if (rave_stats)
			print_stats();
		break;
	case kQARenderAbort:
	case kQAFlush:			// drawing is kept until the frame ends
	case kQASync:
	case kQASwapBuffers:
		break;
	case kQABusy:
		res->r3 = 0;
		break;
	case kQADrawBitmap:		// not offered by the gestalt
	default:
		res->r3 = kQANotSupported;
		break;
	}
}


/*
 *  Engine methods
 */

// colorTableNew(tableType, pixelData, transparentIndexFlag, &newTable)
static uint32 color_table_new(const RaveGuestCall *c)
{
	const uint32 type = arg(c, 0), data = arg(c, 1), transparent = arg(c, 2), out = arg(c, 3);
	const uint32 n = type == 0 ? 256 : type == 1 ? 16 : 0;	// kQAColorTable_CL8_RGB32, _CL4_RGB32
	if (!n || !data || !out)
		return kQAParamErr;
	RaveColorTable *t = new RaveColorTable();
	for (uint32 i = 0; i < n; i++)
		t->rgb.push_back(RAVE_R32(data + i * 4) & 0xffffff);
	t->transparent0 = transparent != 0;
	g_tables.push_back(t);
	RAVE_W32(out, (uint32)g_tables.size());
	return kQANoErr;
}

// textureNew(flags, pixelType, const TQAImage images[], &newTexture); TQAImage is
// { width, height, rowBytes, pixmap }
static uint32 texture_new(const RaveGuestCall *c)
{
	const uint32 flags = arg(c, 0), type = arg(c, 1), images = arg(c, 2), out = arg(c, 3);
	if (!images || !out || !texture_pixel_type_ok(type))
		return kQANotSupported;
	const int w = (int32)RAVE_R32(images + 0), h = (int32)RAVE_R32(images + 4);
	if (w < 1 || h < 1 || w > 4096 || h > 4096)
		return kQAParamErr;
	int levels = 1;
	if (flags & kQATexture_Mipmap)
		for (int ww = w, hh = h; ww > 1 || hh > 1; levels++) {
			ww = ww > 1 ? ww / 2 : 1;
			hh = hh > 1 ? hh / 2 : 1;
		}
	if (levels > 16)
		return kQAParamErr;
	RaveTexture *t = new RaveTexture();
	t->pixel_type = type;
	t->flags = flags;
	t->levels = levels;
	t->table = 0;
	t->back = NULL;
	const int bits = type == kQAPixel_CL4 ? 4 : (type == kQAPixel_CL8 || type == kQAPixel_RGB8_332 || type == kQAPixel_I8) ? 8
		       : (type == kRavePix_RGB32 || type == kRavePix_ARGB32) ? 32 : 16;
	for (int i = 0; i < levels; i++) {
		const uint32 im = images + (uint32)i * 16;
		t->w[i] = (int32)RAVE_R32(im + 0);
		t->h[i] = (int32)RAVE_R32(im + 4);
		t->row[i] = (int32)RAVE_R32(im + 8);
		const uint32 px = RAVE_R32(im + 12);
		const size_t need = (size_t)t->row[i] * (size_t)t->h[i];
		if (t->w[i] < 1 || t->h[i] < 1 || t->w[i] > 4096 || t->h[i] > 4096 || !px ||
		    t->row[i] < (t->w[i] * bits + 7) / 8 || need > (64u << 20)) {
			delete t;
			return kQAParamErr;
		}
		t->raw[i].assign(RAVE_HOST(px), RAVE_HOST(px) + need);
		t->pixmap[i] = px;
	}
	t->detached = false;
	g_tex.push_back(t);
	texture_build(t);
	RAVE_W32(out, (uint32)g_tex.size());
	return kQANoErr;
}

static uint32 engine_gestalt(uint32 selector, uint32 response)
{
	if (!response)
		return kQAParamErr;
	uint32 v = 0;
	switch (selector) {
	case kQAGestalt_OptionalFeatures:
		// DeepZ, Texture, TextureHQ, TextureColor, Blend, BlendAlpha, CL4, CL8, NoDither, FogDepth,
		// MultiTextures. Not Antialias: neither back end antialiases.
		v = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 13) |
		    (1u << 14) | (1u << 16) | (1u << 18) | (1u << 19);
		break;
	case kQAGestalt_OptionalFeatures2:
		v = 0;
		break;
	case kQAGestalt_FastFeatures:
		// Line, Gouraud, Texture, Blend, FogDepth, MultiTextures
		v = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 4) | (1u << 10) | (1u << 11);
		break;
	case kQAGestalt_VendorID:
		v = kEngineVendor;
		break;
	case kQAGestalt_EngineID:
	case kQAGestalt_Revision:
		v = 1;
		break;
	case kQAGestalt_ASCIINameLength:
		v = (uint32)strlen(kEngineName);
		break;
	case kQAGestalt_ASCIIName:
		for (size_t i = 0; i <= strlen(kEngineName); i++)
			RAVE_W8(response + (uint32)i, (uint8)kEngineName[i]);
		return kQANoErr;
	case kQAGestalt_TextureMemory:
	case kQAGestalt_FastTextureMemory:
		v = 64u << 20;
		break;
	case kQAGestalt_MultiTextureMax:
		v = 2;			// the primary layer and one more
		break;
	case kQAGestalt_BitmapPixelTypesAllowed:
	case kQAGestalt_BitmapPixelTypesPreferred:
		v = 0;
		break;
	case kQAGestalt_TexturePixelTypesAllowed:
		v = (1u << kRavePix_RGB16) | (1u << kRavePix_ARGB16) | (1u << kRavePix_RGB32) | (1u << kRavePix_ARGB32) |
		    (1u << kQAPixel_CL4) | (1u << kQAPixel_CL8) | (1u << kQAPixel_RGB8_332) | (1u << kQAPixel_ARGB16_4444) |
		    (1u << kQAPixel_ACL16_88) | (1u << kQAPixel_I8) | (1u << kQAPixel_AI16_88);
		break;
	case kQAGestalt_TexturePixelTypesPreferred:
		v = (1u << kRavePix_RGB32) | (1u << kRavePix_ARGB32);
		break;
	case kQAGestalt_DrawContextPixelTypesAllowed:
		v = (1u << kRavePix_RGB16) | (1u << kRavePix_ARGB16) | (1u << kRavePix_RGB32) | (1u << kRavePix_ARGB32);
		break;
	case kQAGestalt_DrawContextPixelTypesPreferred:
		v = (1u << kRavePix_RGB32) | (1u << kRavePix_ARGB32);
		break;
	default:
		return kQAGestaltUnknown;
	}
	RAVE_W32(response, v);
	return kQANoErr;
}

static uint32 engine_method(uint32 tag, const RaveGuestCall *c)
{
	if (rave_stats && tag == kQATextureNew) {
		const uint32 images = arg(c, 2);
		const uint32 r = texture_new(c);
		printf("RAVE stats: textureNew flags %x type %u %ux%u rowBytes %u -> %u (texture %u)\n",
		       (unsigned)arg(c, 0), (unsigned)arg(c, 1), images ? (unsigned)RAVE_R32(images) : 0,
		       images ? (unsigned)RAVE_R32(images + 4) : 0, images ? (unsigned)RAVE_R32(images + 8) : 0,
		       (unsigned)r, r == kQANoErr && arg(c, 3) ? (unsigned)RAVE_R32(arg(c, 3)) : 0);
		return r;
	}
	if (rave_stats && (tag == kQATextureDetach || tag == kQAColorTableNew || tag == kQATextureBindColorTable || tag == kQABitmapNew || tag == kQAAccessTexture))
		printf("RAVE stats: engine method %u (%08x, %08x, %08x)\n", (unsigned)tag, (unsigned)arg(c, 0), (unsigned)arg(c, 1), (unsigned)arg(c, 2));
	switch (tag) {
	case kQAEngineGestalt:
		return engine_gestalt(arg(c, 0), arg(c, 1));
	case kQAEngineCheckDevice:
		return device_check(arg(c, 0));
	case kQADrawPrivateNew:
		return draw_private_new(c);
	case kQADrawPrivateDelete:
		draw_private_delete(arg(c, 0));
		return kQANoErr;
	case kQATextureNew:
		return texture_new(c);
	case kQATextureDetach: {	// the image memory is the program's again: take the final pixels
		RaveTexture *t = texture_from_guest(arg(c, 0));
		if (t) {
			texture_refresh(t);
			t->detached = true;
		}
		return kQANoErr;
	}
	case kQATextureDelete: {
		const uint32 h = arg(c, 0);
		RaveTexture *t = texture_from_guest(h);
		if (t) {
			if (t->back)
				RaveTexDelete(t->back);
			delete t;
			g_tex[h - 1] = NULL;
		}
		return kQANoErr;
	}
	case kQAColorTableNew:
		return color_table_new(c);
	case kQAColorTableDelete: {
		const uint32 h = arg(c, 0);
		if (h >= 1 && h <= g_tables.size()) {
			delete g_tables[h - 1];
			g_tables[h - 1] = NULL;
		}
		return kQANoErr;
	}
	case kQATextureBindColorTable: {
		RaveTexture *t = texture_from_guest(arg(c, 0));
		if (!t)
			return kQAParamErr;
		t->table = arg(c, 1);
		texture_build(t);
		return kQANoErr;
	}
	case kQABitmapDelete:
		return kQANoErr;
	default:
		return kQANotSupported;
	}
}

// getMethod(TQAEngineMethodTag, TQAEngineMethod *method)
static uint32 engine_get_method(const RaveGuestCall *c)
{
	const uint32 tag = arg(c, 0), out = arg(c, 1);
	if (tag >= kQAEngineMethodCount || !out)
		return kQAParamErr;
	const uint32 tvect = slot_tvect((int)(SLOT_ENGINE_BASE + tag));
	if (!tvect)
		return kQAOutOfMemory;
	RAVE_W32(out, tvect);
	return kQANoErr;
}

void RaveMethod(uint32 slot, const RaveGuestCall *c, RaveGuestResult *res)
{
	res->r3 = kQANoErr;
	res->f1 = 0;
	res->is_float = false;
	if (rave_trace)
		printf("RAVE: slot %u (%08x, %08x, %08x)\n", (unsigned)slot,
		       (unsigned)arg(c, 0), (unsigned)arg(c, 1), (unsigned)arg(c, 2));
	if (slot == SLOT_GETMETHOD)
		res->r3 = engine_get_method(c);
	else if (slot < SLOT_ENGINE_BASE + kQAEngineMethodCount)
		res->r3 = engine_method(slot - SLOT_ENGINE_BASE, c);
	else if (slot >= SLOT_DRAW_BASE && slot < SLOT_DRAW_BASE + kQADrawMethodCount)
		draw_method(slot - SLOT_DRAW_BASE, c, res);
	else
		res->r3 = kQAParamErr;
}

void RaveReset(void)
{
	for (size_t i = 0; i < g_ctx.size(); i++)
		if (g_ctx[i]) {
			RaveCtxDelete(g_ctx[i]->back);
			delete g_ctx[i];
		}
	g_ctx.clear();
	for (size_t i = 0; i < g_tex.size(); i++)
		if (g_tex[i]) {
			if (g_tex[i]->back)
				RaveTexDelete(g_tex[i]->back);
			delete g_tex[i];
		}
	g_tex.clear();
	for (size_t i = 0; i < g_tables.size(); i++)
		delete g_tables[i];
	g_tables.clear();
}


#ifndef RAVE_HARNESS

/*
 *  Initialization
 */

uint32 RaveInit(void)
{
	if (!PrefsFindBool("rave"))
		return 0;
	rave_trace = PrefsFindBool("ravetrace");
	rave_stats = PrefsFindBool("ravestats");
#if EMULATED_PPC
	for (int i = 0; i < kQAEngineMethodCount; i++)
		engine_tvect[i] = make_stub(SLOT_ENGINE_BASE + i);
	for (int i = 0; i < kQADrawMethodCount; i++)
		draw_tvect[i] = make_stub(SLOT_DRAW_BASE + i);
	getmethod_tvect = make_stub(SLOT_GETMETHOD);
	return getmethod_tvect;
#else
	return 0;	// the stubs need r11, which only the PowerPC emulator passes on
#endif
}

void RaveExit(void)
{
	RaveReset();
	RaveBackendExit();
}

void RaveIdle(void)
{
	static int state = -1;		// -1: not decided yet, 0: nothing to do, 1: waiting
	static time_t start;
	if (state == 0)
		return;
	if (state < 0) {
		state = PrefsFindBool("ravetest") ? 1 : 0;
		start = time(NULL);
		return;
	}
	if (time(NULL) - start < 15)	// let the Finder finish starting up
		return;
	state = 0;
#if EMULATED_PPC
	// We are in an EMUL_OP, inside the 68k emulator: calling PowerPC code from here with
	// CallMacOS() would clobber its registers, so switch to native code first
	ExecuteNative(NATIVE_RAVE_SELFTEST);
#endif
}


/*
 *  Self test through the guest's RAVE manager and real PowerPC calls: create a draw
 *  context on a memory device with our engine, draw a triangle and a textured quad,
 *  and check the pixels. Needs the engine file in the Extensions folder.
 */

static uint32 f_bits(float f)
{
	uint32 u;
	memcpy(&u, &f, sizeof u);
	return u;
}

static void test_print(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fflush(stdout);
}

void RaveSelfTest(void)
{
	static const char lib[] = "\031QuickDraw\xaa 3D Accelerator";
	typedef uint32 (*fn1)(uint32);
	typedef uint32 (*fn2)(uint32, uint32);
	typedef uint32 (*fn3)(uint32, uint32, uint32);
	typedef uint32 (*fn4)(uint32, uint32, uint32, uint32);
	typedef uint32 (*fn5)(uint32, uint32, uint32, uint32, uint32);
	typedef uint32 (*fn6)(uint32, uint32, uint32, uint32, uint32, uint32);
	if (!getmethod_tvect) {
		test_print("RAVE self test: the engine is off (pref rave)\n");
		return;
	}
	const uint32 first = FindLibSymbol(lib, "\026QADeviceGetFirstEngine");
	const uint32 next = FindLibSymbol(lib, "\025QADeviceGetNextEngine");
	const uint32 gestalt = FindLibSymbol(lib, "\017QAEngineGestalt");
	const uint32 ctx_new = FindLibSymbol(lib, "\020QADrawContextNew");
	const uint32 ctx_delete = FindLibSymbol(lib, "\023QADrawContextDelete");
	const uint32 tex_new = FindLibSymbol(lib, "\014QATextureNew");
	const uint32 tex_delete = FindLibSymbol(lib, "\017QATextureDelete");
	if (!first || !next || !gestalt || !ctx_new || !ctx_delete) {
		test_print("RAVE self test: RAVE manager not found (is QuickDraw 3D installed?)\n");
		return;
	}

	const int W = 64, H = 48;
	const uint32 buf = Mac_sysalloc(W * H * 4);
	const uint32 scratch = Mac_sysalloc(1024);
	const uint32 stub = Mac_sysalloc(32);
	if (!buf || !scratch || !stub) {
		test_print("RAVE self test: out of guest memory\n");
		return;
	}
	for (int i = 0; i < W * H; i++)
		WriteMacInt32(buf + i * 4, 0x55555555);
	const uint32 dev = scratch, rect = scratch + 32, out = scratch + 48, name = scratch + 64;
	WriteMacInt32(dev + 0, kQADeviceMemory);
	WriteMacInt32(dev + 4, W * 4);
	WriteMacInt32(dev + 8, kRavePix_ARGB32);
	WriteMacInt32(dev + 12, W);
	WriteMacInt32(dev + 16, H);
	WriteMacInt32(dev + 20, buf);
	WriteMacInt32(rect + 0, 0); WriteMacInt32(rect + 4, W); WriteMacInt32(rect + 8, 0); WriteMacInt32(rect + 12, H);

	// Find our engine among those that take the device
	uint32 eng = CallMacOS1(fn1, first, dev), ours = 0;
	for (int n = 0; eng && n < 16 && !ours; n++) {
		WriteMacInt8(name, 0);
		uint32 vendor = 0;
		if (CallMacOS3(fn3, gestalt, eng, kQAGestalt_VendorID, out) == 0)
			vendor = ReadMacInt32(out);
		CallMacOS3(fn3, gestalt, eng, kQAGestalt_ASCIIName, name);
		test_print("RAVE self test: engine %08x vendor %08x \"%s\"\n", (unsigned)eng, (unsigned)vendor, (const char *)Mac2HostAddr(name));
		if (vendor == kEngineVendor)
			ours = eng;
		else
			eng = CallMacOS2(fn2, next, dev, eng);
	}
	bool pass = false;
	if (!ours) {
		test_print("RAVE self test: FAIL, our engine is not registered (is \"SheepShaver RAVE\" in the Extensions folder?)\n");
		goto done;
	}
	{
		WriteMacInt32(out, 0);
		const uint32 err = CallMacOS6(fn6, ctx_new, dev, rect, 0, ours, 0, out);
		const uint32 ctx = ReadMacInt32(out);
		if (err != 0 || !ctx) {
			test_print("RAVE self test: FAIL, QADrawContextNew returned %d\n", (int)err);
			goto done;
		}
		const uint32 set_float = ReadMacInt32(ctx + 8 + 4 * kQASetFloat), set_int = ReadMacInt32(ctx + 8 + 4 * kQASetInt);
		const uint32 set_ptr = ReadMacInt32(ctx + 8 + 4 * kQASetPtr);
		const uint32 draw_tri = ReadMacInt32(ctx + 8 + 4 * kQADrawTriGouraud);
		const uint32 draw_tri_tex = ReadMacInt32(ctx + 8 + 4 * kQADrawTriTexture);
		const uint32 render_start = ReadMacInt32(ctx + 8 + 4 * kQARenderStart);
		const uint32 render_end = ReadMacInt32(ctx + 8 + 4 * kQARenderEnd);

		// SetFloat takes its value in f1: lfs f1,0(r5); lwz r12,0(r6); lwz r2,4(r6); mtctr r12; bctr
		WriteMacInt32(stub + 0, 0xc0250000); WriteMacInt32(stub + 4, 0x81860000); WriteMacInt32(stub + 8, 0x80460004);
		WriteMacInt32(stub + 12, 0x7d8903a6); WriteMacInt32(stub + 16, 0x4e800420);
		WriteMacInt32(stub + 24, stub); WriteMacInt32(stub + 28, 0);
		const uint32 fv = scratch + 96;
		const float bg[4] = { 1.0f, 0.0f, 0.0f, 1.0f };	// background a, r, g, b: opaque blue
		for (int i = 0; i < 4; i++) {
			WriteMacInt32(fv, f_bits(bg[i]));
			CallMacOS4(fn4, stub + 24, ctx, kTag_ColorBG_a + i, fv, set_float);
		}
		const uint32 v = scratch + 128;
		const float tri[3][2] = { {8, 8}, {56, 8}, {8, 40} };
		for (int k = 0; k < 3; k++) {
			const float f[8] = { tri[k][0], tri[k][1], 0.5f, 1.0f, 1, 0, 0, 1 };	// red
			for (int i = 0; i < 8; i++)
				WriteMacInt32(v + k * 32 + i * 4, f_bits(f[i]));
		}
		CallMacOS3(fn3, render_start, ctx, 0, 0);
		CallMacOS5(fn5, draw_tri, ctx, v, v + 32, v + 64, 0);
		CallMacOS2(fn2, render_end, ctx, 0);
		const uint32 in = ReadMacInt32(buf + (16 * W + 16) * 4), outside = ReadMacInt32(buf + (40 * W + 50) * 4);
		pass = in == 0xffff0000 && outside == 0xff0000ff;
		test_print("RAVE self test: triangle %s (inside %08x, expected ffff0000; outside %08x, expected ff0000ff)\n",
		       pass ? "PASS" : "FAIL", (unsigned)in, (unsigned)outside);

		// Depth with RAVE's default depth function: green at z 0.3, then red at z 0.6 behind it
		{
			const float tris[2][3][2] = { { {0, 0}, {64, 0}, {0, 48} }, { {0, 0}, {64, 0}, {64, 48} } };
			const float zs[2] = { 0.3f, 0.6f }, rgb[2][3] = { {0, 1, 0}, {1, 0, 0} };
			CallMacOS3(fn3, render_start, ctx, 0, 0);
			for (int t = 0; t < 2; t++) {
				for (int k = 0; k < 3; k++) {
					const float f[8] = { tris[t][k][0], tris[t][k][1], zs[t], 1.0f, rgb[t][0], rgb[t][1], rgb[t][2], 1 };
					for (int i = 0; i < 8; i++)
						WriteMacInt32(v + k * 32 + i * 4, f_bits(f[i]));
				}
				CallMacOS5(fn5, draw_tri, ctx, v, v + 32, v + 64, 0);
			}
			CallMacOS2(fn2, render_end, ctx, 0);
			const uint32 front = ReadMacInt32(buf + (2 * W + 10) * 4), back = ReadMacInt32(buf + (40 * W + 60) * 4);
			const bool zpass = front == 0xff00ff00 && back == 0xffff0000;
			test_print("RAVE self test: depth %s (in front %08x, expected ff00ff00; behind alone %08x, expected ffff0000)\n",
				   zpass ? "PASS" : "FAIL", (unsigned)front, (unsigned)back);
			pass = pass && zpass;
		}

		// Coplanar polygons: at the same z, red does not pass LT over green; blue at
		// z * ZMinScale + ZMinOffset (the values the engine reports) does
		if (RaveCtx *hc = ctx_from_guest(ctx)) {
			const float z = 0.5f, z2 = z * hc->floats[kTag_ZMinScale] + hc->floats[kTag_ZMinOffset];
			const float tris[3][3][2] = { { {0, 0}, {64, 0}, {0, 48} }, { {0, 0}, {64, 0}, {0, 24} }, { {0, 24}, {64, 0}, {0, 48} } };
			const float zs[3] = { z, z, z2 }, rgb[3][3] = { {0, 1, 0}, {1, 0, 0}, {0, 0, 1} };
			CallMacOS3(fn3, render_start, ctx, 0, 0);
			for (int t = 0; t < 3; t++) {
				for (int k = 0; k < 3; k++) {
					const float f[8] = { tris[t][k][0], tris[t][k][1], zs[t], 1.0f, rgb[t][0], rgb[t][1], rgb[t][2], 1 };
					for (int i = 0; i < 8; i++)
						WriteMacInt32(v + k * 32 + i * 4, f_bits(f[i]));
				}
				CallMacOS5(fn5, draw_tri, ctx, v, v + 32, v + 64, 0);
			}
			CallMacOS2(fn2, render_end, ctx, 0);
			const uint32 same = ReadMacInt32(buf + (4 * W + 4) * 4), offs = ReadMacInt32(buf + (40 * W + 4) * 4);
			const bool cpass = same == 0xff00ff00 && offs == 0xff0000ff;
			test_print("RAVE self test: coplanar %s (same z %08x, expected ff00ff00; z by ZMin %g/%g %08x, expected ff0000ff)\n",
				   cpass ? "PASS" : "FAIL", (unsigned)same, hc->floats[kTag_ZMinOffset], hc->floats[kTag_ZMinScale], (unsigned)offs);
			pass = pass && cpass;
		}

		// A 2x2 texture (red green / blue white) on a quad over the whole context
		if (tex_new) {
			const uint32 texpx = scratch + 400, img = scratch + 416, tex_out = scratch + 432;
			const uint32 texels[4] = { 0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff };
			for (int i = 0; i < 4; i++)
				WriteMacInt32(texpx + i * 4, texels[i]);
			WriteMacInt32(img + 0, 2); WriteMacInt32(img + 4, 2); WriteMacInt32(img + 8, 8); WriteMacInt32(img + 12, texpx);
			WriteMacInt32(tex_out, 0);
			CallMacOS5(fn5, tex_new, ours, 0, kRavePix_ARGB32, img, tex_out);
			const uint32 tex = ReadMacInt32(tex_out);
			bool tpass = false;
			if (tex) {
				CallMacOS3(fn3, set_ptr, ctx, kTag_Texture, tex);
				CallMacOS3(fn3, set_int, ctx, kTag_TextureOp, 0);
				CallMacOS3(fn3, set_int, ctx, kTag_TextureFilter, 0);	// nearest
				const float quad[4][4] = { {0, 0, 0, 1}, {64, 0, 1, 1}, {0, 48, 0, 0}, {64, 48, 1, 0} };	// x, y, u, v (v = 0 at the bottom)
				const uint32 tv = scratch + 512;
				for (int k = 0; k < 4; k++) {
					const float f[16] = { quad[k][0], quad[k][1], 0.5f, 1.0f, 1, 1, 1, 1, quad[k][2], quad[k][3], 1, 1, 1, 0, 0, 0 };
					for (int i = 0; i < 16; i++)
						WriteMacInt32(tv + k * 64 + i * 4, f_bits(f[i]));
				}
				CallMacOS3(fn3, render_start, ctx, 0, 0);
				CallMacOS5(fn5, draw_tri_tex, ctx, tv, tv + 64, tv + 128, 0);
				CallMacOS5(fn5, draw_tri_tex, ctx, tv + 64, tv + 192, tv + 128, 0);
				CallMacOS2(fn2, render_end, ctx, 0);
				const uint32 tl = ReadMacInt32(buf + (12 * W + 16) * 4), br = ReadMacInt32(buf + (36 * W + 48) * 4);
				tpass = (tl & 0xffffff) == 0xff0000 && (br & 0xffffff) == 0xffffff;
				test_print("RAVE self test: texture %s (top left %08x, expected red; bottom right %08x, expected white)\n",
				       tpass ? "PASS" : "FAIL", (unsigned)tl, (unsigned)br);
				if (tex_delete)
					CallMacOS2(fn2, tex_delete, ours, tex);
			} else
				test_print("RAVE self test: texture FAIL (QATextureNew gave no texture)\n");
			pass = pass && tpass;
		}
		CallMacOS1(fn1, ctx_delete, ctx);
	}
done:
	test_print("RAVE self test: %s\n", pass ? "PASS" : "FAIL");
	Mac_sysfree(buf);
	Mac_sysfree(scratch);
	Mac_sysfree(stub);
}

#endif // !RAVE_HARNESS
