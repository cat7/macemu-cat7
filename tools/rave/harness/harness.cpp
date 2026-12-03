/*
 *  harness.cpp - Tests of SheepShaver's host RAVE engine without a guest
 *
 *  Builds SheepShaver/src/rave.cpp and rave_soft.cpp against a flat fake
 *  guest memory and calls the engine and draw methods through their slots,
 *  in the same argument order the guest's PowerPC calls use.
 *
 *  make -C tools/rave/harness && tools/rave/harness/rave_harness
 */

#include "sysdeps.h"
#include "rave.h"
#include "rave_backend.h"

#include <stdio.h>
#include <string.h>
#include <vector>

static std::vector<uint8> mem(16 << 20);

uint32 rave_h_read32(uint32 a) { return ((uint32)mem[a] << 24) | ((uint32)mem[a + 1] << 16) | ((uint32)mem[a + 2] << 8) | mem[a + 3]; }
uint32 rave_h_read16(uint32 a) { return ((uint32)mem[a] << 8) | mem[a + 1]; }
void rave_h_write32(uint32 a, uint32 v) { mem[a] = v >> 24; mem[a + 1] = v >> 16; mem[a + 2] = v >> 8; mem[a + 3] = v; }
void rave_h_write8(uint32 a, uint8 v) { mem[a] = v; }
uint8 *rave_h_host(uint32 a) { return &mem[a]; }
uint32 rave_h_slot_tvect(int slot) { return 0x10000 + 16 * (uint32)slot; }	// fake, never called

static uint32 heap = 0x100000;
static uint32 alloc(uint32 size) { uint32 a = heap; heap += (size + 15) & ~15u; return a; }

static void wf(uint32 a, float f) { uint32 u; memcpy(&u, &f, 4); rave_h_write32(a, u); }

static int failures;
static void check(bool ok, const char *what, uint32 got, uint32 want)
{
	printf("%s %s (got %08x, want %08x)\n", ok ? "PASS" : "FAIL", what, (unsigned)got, (unsigned)want);
	if (!ok)
		failures++;
}

// Engine slots are the method tags, draw methods 100 + tag
static uint32 call(int slot, uint32 r3 = 0, uint32 r4 = 0, uint32 r5 = 0, uint32 r6 = 0, uint32 r7 = 0, uint32 r8 = 0, double f1 = 0)
{
	RaveGuestCall c;
	memset(&c, 0, sizeof c);
	c.r[0] = r3; c.r[1] = r4; c.r[2] = r5; c.r[3] = r6; c.r[4] = r7; c.r[5] = r8;
	c.f[0] = f1;
	RaveGuestResult res;
	RaveMethod((uint32)slot, &c, &res);
	return res.r3;
}

// Draw method returning a float (getFloat)
static float callf(int slot, uint32 r3 = 0, uint32 r4 = 0)
{
	RaveGuestCall c;
	memset(&c, 0, sizeof c);
	c.r[0] = r3; c.r[1] = r4;
	RaveGuestResult res;
	RaveMethod((uint32)slot, &c, &res);
	return (float)res.f1;
}

enum { DrawPrivateNew = 0, EngineGestalt = 3, TextureNew = 4, TextureDetach = 5, TextureDelete = 6, GetMethod = 200 };
enum { SetFloat = 100, SetInt = 101, SetPtr = 102, DrawTriGouraud = 108, DrawTriTexture = 109,
       GetFloat = 103, RenderStart = 113, RenderEnd = 114, SubmitVerticesGouraud = 118, DrawTriMeshGouraud = 120 };

static const int W = 64, H = 48;

struct Context {
	uint32 ctx, buf, row;
	int pixsize;
};

static Context new_context(int pixtype, uint32 flags = 0, uint32 clip = 0)
{
	Context c;
	c.pixsize = pixtype <= 2 ? 2 : 4;
	c.row = W * c.pixsize + 16;
	c.buf = alloc(c.row * H);
	memset(&mem[c.buf], 0x55, c.row * H);
	const uint32 dev = alloc(24), rect = alloc(16);
	rave_h_write32(dev + 0, 0);			// kQADeviceMemory
	rave_h_write32(dev + 4, c.row);
	rave_h_write32(dev + 8, (uint32)pixtype);
	rave_h_write32(dev + 12, W);
	rave_h_write32(dev + 16, H);
	rave_h_write32(dev + 20, c.buf);
	rave_h_write32(rect + 0, 0); rave_h_write32(rect + 4, W); rave_h_write32(rect + 8, 0); rave_h_write32(rect + 12, H);
	c.ctx = alloc(8 + 4 * 35);
	const uint32 err = call(DrawPrivateNew, c.ctx, dev, rect, clip, flags);
	check(err == 0, "drawPrivateNew", err, 0);
	check(rave_h_read32(c.ctx + 8 + 4 * 14) == rave_h_slot_tvect(114), "renderEnd method in the context",
	      rave_h_read32(c.ctx + 8 + 4 * 14), rave_h_slot_tvect(114));
	return c;
}

static uint32 px32(const Context &c, int x, int y) { return rave_h_read32(c.buf + y * c.row + x * 4); }
static uint32 px16(const Context &c, int x, int y) { return rave_h_read16(c.buf + y * c.row + x * 2); }

static void background(const Context &c, float a, float r, float g, float b)
{
	call(SetFloat, c.ctx, 1, 0, 0, 0, 0, a);
	call(SetFloat, c.ctx, 2, 0, 0, 0, 0, r);
	call(SetFloat, c.ctx, 3, 0, 0, 0, 0, g);
	call(SetFloat, c.ctx, 4, 0, 0, 0, 0, b);
}

static uint32 gouraud(float x, float y, float z, float r, float g, float b, float a = 1)
{
	const uint32 v = alloc(32);
	const float f[8] = { x, y, z, 1, r, g, b, a };
	for (int i = 0; i < 8; i++)
		wf(v + i * 4, f[i]);
	return v;
}

int main()
{
	// getMethod hands out the engine method stubs
	const uint32 out = alloc(256);
	uint32 err = call(GetMethod, 4, out);
	check(err == 0 && rave_h_read32(out) == rave_h_slot_tvect(4), "getMethod(textureNew)", rave_h_read32(out), rave_h_slot_tvect(4));
	err = call(EngineGestalt, 2, out);
	check(err == 0 && rave_h_read32(out) == 0x53686565, "gestalt vendor", rave_h_read32(out), 0x53686565);

	// Antialiasing is not offered (kQAOptional_Antialias, kQAFast_Antialiasing)
	err = call(EngineGestalt, 0, out);
	check(err == 0 && (rave_h_read32(out) & (1u << 6)) == 0, "gestalt: no optional antialias", rave_h_read32(out), 0);
	err = call(EngineGestalt, 1, out);
	check(err == 0 && (rave_h_read32(out) & (1u << 5)) == 0, "gestalt: no fast antialiasing", rave_h_read32(out), 0);

	// ZMinOffset/ZMinScale are read-only and make a coplanar polygon pass kQAZFunction_LT
	{
		Context c = new_context(4);
		const float off = callf(GetFloat, c.ctx, 6), scale = callf(GetFloat, c.ctx, 7);
		check(off <= 0.0f && scale > 0.99f && scale <= 1.0f && (off < 0.0f || scale < 1.0f), "ZMin values usable",
		      (uint32)(scale * 1e6f), 999900);
		call(SetFloat, c.ctx, 7, 0, 0, 0, 0, 5.0);
		check(callf(GetFloat, c.ctx, 7) == scale, "ZMinScale read-only", (uint32)(callf(GetFloat, c.ctx, 7) * 1e6f), (uint32)(scale * 1e6f));
		background(c, 1, 0, 0, 0);
		const float z = 0.5f, z2 = z * scale + off;
		call(RenderStart, c.ctx);
		call(DrawTriGouraud, c.ctx, gouraud(0, 0, z, 0, 1, 0), gouraud(64, 0, z, 0, 1, 0), gouraud(0, 48, z, 0, 1, 0));
		call(DrawTriGouraud, c.ctx, gouraud(0, 0, z, 1, 0, 0), gouraud(64, 0, z, 1, 0, 0), gouraud(0, 24, z, 1, 0, 0));
		call(DrawTriGouraud, c.ctx, gouraud(0, 24, z2, 0, 0, 1), gouraud(64, 0, z2, 0, 0, 1), gouraud(0, 48, z2, 0, 0, 1));
		call(RenderEnd, c.ctx);
		check(px32(c, 4, 4) == 0xff00ff00, "same z does not pass LT", px32(c, 4, 4), 0xff00ff00);
		check(px32(c, 4, 40) == 0xff0000ff, "z scaled by ZMin values passes LT", px32(c, 4, 40), 0xff0000ff);
	}

	// A red triangle on blue, ARGB32
	{
		Context c = new_context(4);
		background(c, 1, 0, 0, 1);
		call(RenderStart, c.ctx);
		call(DrawTriGouraud, c.ctx, gouraud(8, 8, 0.5f, 1, 0, 0), gouraud(56, 8, 0.5f, 1, 0, 0), gouraud(8, 40, 0.5f, 1, 0, 0));
		call(RenderEnd, c.ctx);
		check(px32(c, 16, 16) == 0xffff0000, "triangle inside", px32(c, 16, 16), 0xffff0000);
		check(px32(c, 50, 40) == 0xff0000ff, "triangle outside", px32(c, 50, 40), 0xff0000ff);
		// Top-left rule: the top edge (y = 8) covers row 8, the hypotenuse is exclusive
		check(px32(c, 10, 8) == 0xffff0000, "top edge row included", px32(c, 10, 8), 0xffff0000);
		check(px32(c, 10, 7) == 0xff0000ff, "row above excluded", px32(c, 10, 7), 0xff0000ff);
		check(rave_h_read32(c.buf + c.row - 4) == 0x55555555, "bytes past the row untouched", rave_h_read32(c.buf + c.row - 4), 0x55555555);
	}

	// Z buffer: green at z 0.3 drawn first, red at z 0.6 behind it (kQAZFunction_LT)
	{
		Context c = new_context(4);
		background(c, 1, 0, 0, 0);
		call(SetInt, c.ctx, 0, 1);		// kQATag_ZFunction = LT
		call(RenderStart, c.ctx);
		call(DrawTriGouraud, c.ctx, gouraud(0, 0, 0.3f, 0, 1, 0), gouraud(64, 0, 0.3f, 0, 1, 0), gouraud(0, 48, 0.3f, 0, 1, 0));
		call(DrawTriGouraud, c.ctx, gouraud(0, 0, 0.6f, 1, 0, 0), gouraud(64, 0, 0.6f, 1, 0, 0), gouraud(64, 48, 0.6f, 1, 0, 0));
		call(RenderEnd, c.ctx);
		check(px32(c, 10, 2) == 0xff00ff00, "nearer triangle wins", px32(c, 10, 2), 0xff00ff00);
		check(px32(c, 60, 40) == 0xffff0000, "farther triangle where alone", px32(c, 60, 40), 0xffff0000);
	}

	// The same without setting kQATag_ZFunction: RAVE's default for a Z-buffered context is LT
	{
		Context c = new_context(4);
		background(c, 1, 0, 0, 0);
		call(RenderStart, c.ctx);
		call(DrawTriGouraud, c.ctx, gouraud(0, 0, 0.3f, 0, 1, 0), gouraud(64, 0, 0.3f, 0, 1, 0), gouraud(0, 48, 0.3f, 0, 1, 0));
		call(DrawTriGouraud, c.ctx, gouraud(0, 0, 0.6f, 1, 0, 0), gouraud(64, 0, 0.6f, 1, 0, 0), gouraud(64, 48, 0.6f, 1, 0, 0));
		call(RenderEnd, c.ctx);
		check(px32(c, 10, 2) == 0xff00ff00, "default depth function LT", px32(c, 10, 2), 0xff00ff00);
	}

	// Interpolate blending: half-transparent white over black gives grey
	{
		Context c = new_context(4, 1);		// kQAContext_NoZBuffer
		background(c, 1, 0, 0, 0);
		call(SetInt, c.ctx, 9, 1);		// kQATag_Blend = Interpolate
		call(RenderStart, c.ctx);
		call(DrawTriGouraud, c.ctx, gouraud(0, 0, 0.5f, 1, 1, 1, 0.5f), gouraud(64, 0, 0.5f, 1, 1, 1, 0.5f), gouraud(0, 48, 0.5f, 1, 1, 1, 0.5f));
		call(RenderEnd, c.ctx);
		const uint32 p = px32(c, 4, 4);
		check((p & 0xffffff) == 0x808080, "interpolate blend", p, 0xff808080);
	}

	// Texture: 2x2 (red green / blue white) over the whole context, nearest
	{
		Context c = new_context(4);
		const uint32 texpx = alloc(16), img = alloc(16), tex_out = alloc(4);
		const uint32 texels[4] = { 0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff };
		for (int i = 0; i < 4; i++)
			rave_h_write32(texpx + i * 4, texels[i]);
		rave_h_write32(img + 0, 2); rave_h_write32(img + 4, 2); rave_h_write32(img + 8, 8); rave_h_write32(img + 12, texpx);
		err = call(TextureNew, 0, 4, img, tex_out);
		check(err == 0 && rave_h_read32(tex_out) != 0, "textureNew", err, 0);
		call(SetPtr, c.ctx, 13, rave_h_read32(tex_out));
		const float quad[4][4] = { {0, 0, 0, 1}, {64, 0, 1, 1}, {0, 48, 0, 0}, {64, 48, 1, 0} };	// x, y, u, v (v = 0 at the bottom)
		uint32 tv[4];
		for (int k = 0; k < 4; k++) {
			tv[k] = alloc(64);
			const float f[16] = { quad[k][0], quad[k][1], 0.5f, 1, 1, 1, 1, 1, quad[k][2], quad[k][3], 1, 1, 1, 0, 0, 0 };
			for (int i = 0; i < 16; i++)
				wf(tv[k] + i * 4, f[i]);
		}
		call(RenderStart, c.ctx);
		call(DrawTriTexture, c.ctx, tv[0], tv[1], tv[2]);
		call(DrawTriTexture, c.ctx, tv[1], tv[3], tv[2]);
		call(RenderEnd, c.ctx);
		check(px32(c, 16, 12) == 0xffff0000, "texture top left red", px32(c, 16, 12), 0xffff0000);
		check(px32(c, 48, 12) == 0xff00ff00, "texture top right green", px32(c, 48, 12), 0xff00ff00);
		check(px32(c, 16, 36) == 0xff0000ff, "texture bottom left blue", px32(c, 16, 36), 0xff0000ff);
		check(px32(c, 48, 36) == 0xffffffff, "texture bottom right white", px32(c, 48, 36), 0xffffffff);
		// Modulate by kd = 0.5: white becomes grey
		for (int k = 0; k < 4; k++)
			for (int i = 10; i < 13; i++)
				wf(tv[k] + i * 4, 0.5f);
		call(SetInt, c.ctx, 12, 1);		// kQATag_TextureOp = Modulate
		call(RenderStart, c.ctx);
		call(DrawTriTexture, c.ctx, tv[0], tv[1], tv[2]);
		call(DrawTriTexture, c.ctx, tv[1], tv[3], tv[2]);
		call(RenderEnd, c.ctx);
		check(px32(c, 48, 36) == 0xff808080, "texture modulate", px32(c, 48, 36), 0xff808080);
		// The program fills the image after TextureNew: the next frame must use the new pixels,
		// and after TextureDetach the image memory is no longer read
		call(SetInt, c.ctx, 12, 0);
		for (int i = 0; i < 4; i++)
			rave_h_write32(texpx + i * 4, 0xff00ffff);	// cyan
		call(RenderStart, c.ctx);
		call(DrawTriTexture, c.ctx, tv[0], tv[1], tv[2]);
		call(DrawTriTexture, c.ctx, tv[1], tv[3], tv[2]);
		call(RenderEnd, c.ctx);
		check(px32(c, 16, 12) == 0xff00ffff, "texture pixels written after textureNew", px32(c, 16, 12), 0xff00ffff);
		call(TextureDetach, rave_h_read32(tex_out));
		for (int i = 0; i < 4; i++)
			rave_h_write32(texpx + i * 4, 0xffff00ff);	// magenta, too late
		call(RenderStart, c.ctx);
		call(DrawTriTexture, c.ctx, tv[0], tv[1], tv[2]);
		call(DrawTriTexture, c.ctx, tv[1], tv[3], tv[2]);
		call(RenderEnd, c.ctx);
		check(px32(c, 16, 12) == 0xff00ffff, "texture pixels written after textureDetach ignored", px32(c, 16, 12), 0xff00ffff);
		call(TextureDelete, rave_h_read32(tex_out));
	}

	// Indexed triangle mesh, 16-bit RGB output
	{
		Context c = new_context(1);		// kQAPixel_RGB16
		background(c, 1, 0, 0, 0);
		const uint32 verts = alloc(4 * 32), tris = alloc(2 * 16);
		const float pos[4][2] = { {0, 0}, {64, 0}, {0, 48}, {64, 48} };
		for (int k = 0; k < 4; k++) {
			const float f[8] = { pos[k][0], pos[k][1], 0.5f, 1, 1, 1, 0, 1 };	// yellow
			for (int i = 0; i < 8; i++)
				wf(verts + k * 32 + i * 4, f[i]);
		}
		const uint32 idx[2][3] = { {0, 1, 2}, {1, 3, 2} };
		for (int t = 0; t < 2; t++) {
			rave_h_write32(tris + t * 16, 0);
			for (int k = 0; k < 3; k++)
				rave_h_write32(tris + t * 16 + 4 + k * 4, idx[t][k]);
		}
		call(RenderStart, c.ctx);
		call(SubmitVerticesGouraud, c.ctx, 4, verts);
		call(DrawTriMeshGouraud, c.ctx, 2, tris);
		call(RenderEnd, c.ctx);
		check(px16(c, 1, 1) == 0x7fe0 && px16(c, 62, 46) == 0x7fe0, "mesh in RGB16", px16(c, 62, 46), 0x7fe0);
	}

	// Clip region: a rectangle region keeps the drawing inside it
	{
		const uint32 rgn = alloc(10), rgn_h = alloc(4), clip = alloc(8);
		rave_h_write32(rgn_h, rgn);
		mem[rgn] = 0; mem[rgn + 1] = 10;			// rgnSize
		mem[rgn + 2] = 0; mem[rgn + 3] = 10;			// top
		mem[rgn + 4] = 0; mem[rgn + 5] = 20;			// left
		mem[rgn + 6] = 0; mem[rgn + 7] = 30;			// bottom
		mem[rgn + 8] = 0; mem[rgn + 9] = 40;			// right
		rave_h_write32(clip, 0);				// kQAClipRgn
		rave_h_write32(clip + 4, rgn_h);
		Context c = new_context(4, 0, clip);
		background(c, 1, 1, 1, 1);
		call(RenderStart, c.ctx);
		call(RenderEnd, c.ctx);
		check(px32(c, 25, 15) == 0xffffffff, "inside the clip region", px32(c, 25, 15), 0xffffffff);
		check(px32(c, 5, 5) == 0x55555555, "outside the clip region untouched", px32(c, 5, 5), 0x55555555);
	}

	RaveReset();
	printf("%s: %d failure%s\n", failures ? "FAIL" : "PASS", failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
