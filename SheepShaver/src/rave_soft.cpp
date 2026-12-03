/*
 *  rave_soft.cpp - Software back end of the host RAVE engine
 *
 *  Draws like the SheepForce Metal pipeline it stands in for: triangles in
 *  pixel space, sampled at pixel centres with the top-left fill rule;
 *  colour, z, uv/w and 1/w interpolated linearly across the screen (uv/w
 *  divided by 1/w per pixel makes textures perspective-correct); depth
 *  test, texture, decal/modulate/highlight, fog, then blending with
 *  "PreMultiply" (dst = src + (1 - As) * dst) or "Interpolate"
 *  (dst = As * src + (1 - As) * dst).
 *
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

#include "sysdeps.h"
#include "rave_backend.h"
#include "rave_backends.h"

#include <math.h>
#include <string.h>
#include <vector>

// kQAZFunction_xxx
enum { kZ_None = 0, kZ_LT, kZ_EQ, kZ_LE, kZ_GT, kZ_NE, kZ_GE, kZ_True, kZ_False };

struct SoftTex {
	int levels;
	int w[16], h[16];
	std::vector<uint8> px[16];	// RGBA
};

struct SoftCtx {
	int w, h;
	bool has_depth;
	std::vector<float> color;	// RGBA, 0..1
	std::vector<float> depth;
};

static uint64 st_tris, st_tested, st_zrange, st_depth, st_drawn;

// Float depth: scaling z by a little less than 1 always makes it compare less
// (RAVE's documented values for floating-point Z buffers)
void RaveSoftZMin(float *offset, float *scale)
{
	*offset = 0.0f;
	*scale = 0.9999f;
}

void RaveSoftTakeStats(uint64 out[5])
{
	out[0] = st_tris; out[1] = st_tested; out[2] = st_zrange; out[3] = st_depth; out[4] = st_drawn;
	st_tris = st_tested = st_zrange = st_depth = st_drawn = 0;
}

void *RaveSoftTexNew(int levels, const int *w, const int *h, const uint8 *const *rgba)
{
	if (levels < 1 || levels > 16)
		return NULL;
	SoftTex *t = new SoftTex();
	t->levels = levels;
	for (int i = 0; i < levels; i++) {
		if (w[i] < 1 || h[i] < 1) {
			delete t;
			return NULL;
		}
		t->w[i] = w[i];
		t->h[i] = h[i];
		t->px[i].assign(rgba[i], rgba[i] + (size_t)w[i] * (size_t)h[i] * 4);
	}
	return t;
}

void RaveSoftTexDelete(void *tex)
{
	delete (SoftTex *)tex;
}

void *RaveSoftCtxNew(int width, int height, bool depth)
{
	if (width < 1 || height < 1 || width > 8192 || height > 8192)
		return NULL;
	SoftCtx *c = new SoftCtx();
	c->w = width;
	c->h = height;
	c->has_depth = depth;
	c->color.assign((size_t)width * (size_t)height * 4, 0.0f);
	if (depth)
		c->depth.assign((size_t)width * (size_t)height, 1.0f);
	return c;
}

void RaveSoftCtxDelete(void *ctx)
{
	delete (SoftCtx *)ctx;
}

void RaveSoftCtxClear(void *ctx, const float rgba[4], bool clear_depth, float depth)
{
	SoftCtx *c = (SoftCtx *)ctx;
	if (!c)
		return;
	const float r = rgba[1], g = rgba[2], b = rgba[3], a = rgba[0];
	for (size_t i = 0; i < c->color.size(); i += 4) {
		c->color[i] = r;
		c->color[i + 1] = g;
		c->color[i + 2] = b;
		c->color[i + 3] = a;
	}
	if (clear_depth && c->has_depth)
		for (size_t i = 0; i < c->depth.size(); i++)
			c->depth[i] = depth;
}


/*
 *  Texture sampling
 */

static inline float clamp01(float v)
{
	return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

static inline int wrap_coord(int i, int n, bool clamp)
{
	if (clamp)
		return i < 0 ? 0 : i >= n ? n - 1 : i;
	i %= n;
	return i < 0 ? i + n : i;
}

static void texel(const SoftTex *t, int level, int x, int y, float out[4])
{
	const uint8 *p = &t->px[level][((size_t)y * (size_t)t->w[level] + (size_t)x) * 4];
	out[0] = p[0] * (1.0f / 255.0f);
	out[1] = p[1] * (1.0f / 255.0f);
	out[2] = p[2] * (1.0f / 255.0f);
	out[3] = p[3] * (1.0f / 255.0f);
}

static void sample_level(const SoftTex *t, int level, float u, float v, bool linear, bool clamp, float out[4])
{
	const int w = t->w[level], h = t->h[level];
	if (clamp) {
		u = clamp01(u);
		v = clamp01(v);
	}
	if (!linear) {
		const int x = wrap_coord((int)floorf(u * w), w, clamp), y = wrap_coord((int)floorf(v * h), h, clamp);
		texel(t, level, x, y, out);
		return;
	}
	const float fx = u * w - 0.5f, fy = v * h - 0.5f;
	const float x0f = floorf(fx), y0f = floorf(fy);
	const float ax = fx - x0f, ay = fy - y0f;
	const int x0 = wrap_coord((int)x0f, w, clamp), x1 = wrap_coord((int)x0f + 1, w, clamp);
	const int y0 = wrap_coord((int)y0f, h, clamp), y1 = wrap_coord((int)y0f + 1, h, clamp);
	float a[4], b[4], c[4], d[4];
	texel(t, level, x0, y0, a);
	texel(t, level, x1, y0, b);
	texel(t, level, x0, y1, c);
	texel(t, level, x1, y1, d);
	for (int i = 0; i < 4; i++)
		out[i] = (a[i] * (1 - ax) + b[i] * ax) * (1 - ay) + (c[i] * (1 - ax) + d[i] * ax) * ay;
}

// filter: 0 nearest, level 0 only; 1 linear, nearest mip level; 2 linear between levels.
// lod is log2 of the texels per pixel at level 0.
static void sample(const SoftTex *t, float u, float v, int filter, bool clamp, float lod, float out[4])
{
	if (!t) {
		out[0] = out[1] = out[2] = out[3] = 1.0f;	// a white texture
		return;
	}
	if (filter <= 0 || t->levels == 1) {
		sample_level(t, 0, u, v, filter > 0, clamp, out);
		return;
	}
	const float max_lod = (float)(t->levels - 1);
	if (lod < 0.0f)
		lod = 0.0f;
	if (lod > max_lod)
		lod = max_lod;
	if (filter == 1) {
		sample_level(t, (int)(lod + 0.5f), u, v, true, clamp, out);
		return;
	}
	const int l0 = (int)lod;
	const int l1 = l0 + 1 <= (int)max_lod ? l0 + 1 : l0;
	const float f = lod - (float)l0;
	float a[4], b[4];
	sample_level(t, l0, u, v, true, clamp, a);
	sample_level(t, l1, u, v, true, clamp, b);
	for (int i = 0; i < 4; i++)
		out[i] = a[i] * (1 - f) + b[i] * f;
}

static float lod_of(const SoftTex *t, float dudx, float dvdx, float dudy, float dvdy)
{
	if (!t)
		return 0.0f;
	const float w = (float)t->w[0], h = (float)t->h[0];
	const float lx = (dudx * w) * (dudx * w) + (dvdx * h) * (dvdx * h);
	const float ly = (dudy * w) * (dudy * w) + (dvdy * h) * (dvdy * h);
	const float m = lx > ly ? lx : ly;
	return m > 0.0f ? 0.5f * log2f(m) : 0.0f;
}


/*
 *  Triangles
 */

// Interpolated values, in this order
enum { A_Z, A_R, A_G, A_B, A_A, A_U, A_V, A_W, A_KDR, A_KDG, A_KDB, A_KSR, A_KSG, A_KSB, A_U2, A_V2, A_W2, A_COUNT };

static void attributes(const RaveVertex &v, float *a)
{
	a[A_Z] = v.z;
	a[A_R] = v.r; a[A_G] = v.g; a[A_B] = v.b; a[A_A] = v.a;
	a[A_U] = v.uow; a[A_V] = v.vow; a[A_W] = v.invW;
	a[A_KDR] = v.kd[0]; a[A_KDG] = v.kd[1]; a[A_KDB] = v.kd[2];
	a[A_KSR] = v.ks[0]; a[A_KSG] = v.ks[1]; a[A_KSB] = v.ks[2];
	a[A_U2] = v.uow2; a[A_V2] = v.vow2; a[A_W2] = v.invW2;
}

static bool depth_pass(int func, float z, float stored)
{
	switch (func) {
	case kZ_LT: return z < stored;
	case kZ_EQ: return z == stored;
	case kZ_LE: return z <= stored;
	case kZ_GT: return z > stored;
	case kZ_NE: return z != stored;
	case kZ_GE: return z >= stored;
	case kZ_False: return false;
	default: return true;		// None, True
	}
}

// Edge from a to b: the pixel centres on it belong to the triangle if it is a top or left edge
// (with the vertices ordered so that the area is positive, y pointing down)
static inline bool top_left(float ax, float ay, float bx, float by)
{
	const float dx = bx - ax, dy = by - ay;
	return (dy == 0.0f && dx > 0.0f) || dy < 0.0f;
}

static inline float edge(float ax, float ay, float bx, float by, float px, float py)
{
	return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

static void draw_triangle(SoftCtx *c, const RaveBatch *b, const RaveVertex *v0, const RaveVertex *v1, const RaveVertex *v2)
{
	float area = edge(v0->x, v0->y, v1->x, v1->y, v2->x, v2->y);
	if (!(fabsf(area) > 1e-12f))
		return;				// degenerate (or NaN)
	if (area < 0.0f) {
		const RaveVertex *t = v1;
		v1 = v2;
		v2 = t;
		area = -area;
	}
	const float x0 = v0->x, y0 = v0->y, x1 = v1->x, y1 = v1->y, x2 = v2->x, y2 = v2->y;
	st_tris++;

	// Bounding box of the covered pixel centres
	float minx = x0 < x1 ? x0 : x1; if (x2 < minx) minx = x2;
	float maxx = x0 > x1 ? x0 : x1; if (x2 > maxx) maxx = x2;
	float miny = y0 < y1 ? y0 : y1; if (y2 < miny) miny = y2;
	float maxy = y0 > y1 ? y0 : y1; if (y2 > maxy) maxy = y2;
	if (!(maxx > -1e6f && minx < 1e6f && maxy > -1e6f && miny < 1e6f))
		return;
	int ix0 = (int)floorf(minx - 0.5f), ix1 = (int)ceilf(maxx - 0.5f);
	int iy0 = (int)floorf(miny - 0.5f), iy1 = (int)ceilf(maxy - 0.5f);
	if (ix0 < 0) ix0 = 0;
	if (iy0 < 0) iy0 = 0;
	if (ix1 > c->w - 1) ix1 = c->w - 1;
	if (iy1 > c->h - 1) iy1 = c->h - 1;
	if (ix0 > ix1 || iy0 > iy1)
		return;

	const bool tl12 = top_left(x1, y1, x2, y2), tl20 = top_left(x2, y2, x0, y0), tl01 = top_left(x0, y0, x1, y1);

	// Attribute planes: value = a0 + l1 * (a1 - a0) + l2 * (a2 - a0)
	float a0[A_COUNT], a1[A_COUNT], a2[A_COUNT], d1[A_COUNT], d2[A_COUNT];
	attributes(*v0, a0);
	attributes(*v1, a1);
	attributes(*v2, a2);
	for (int i = 0; i < A_COUNT; i++) {
		d1[i] = a1[i] - a0[i];
		d2[i] = a2[i] - a0[i];
	}
	const float inv_area = 1.0f / area;
	// l1 = edge(v2, v0, p) / area, l2 = edge(v0, v1, p) / area; their steps per pixel
	const float l1dx = -(y0 - y2) * inv_area, l1dy = (x0 - x2) * inv_area;
	const float l2dx = -(y1 - y0) * inv_area, l2dy = (x1 - x0) * inv_area;

	const SoftTex *tex = (const SoftTex *)b->tex;
	const SoftTex *tex2 = (const SoftTex *)b->tex2;
	const bool textured = tex != NULL;
	const bool multi = textured && tex2 != NULL;
	const bool test_depth = c->has_depth;
	const bool write_depth = c->has_depth && b->zwrite && b->zfunc != kZ_None && b->zfunc != kZ_False;
	const float fog_r = b->fog[1], fog_g = b->fog[2], fog_b = b->fog[3];
	const float fog_start = b->fog[4], fog_end = b->fog[5], fog_density = b->fog[6], fog_max = b->fog[7];

	for (int py = iy0; py <= iy1; py++) {
		const float cy = py + 0.5f;
		for (int px = ix0; px <= ix1; px++) {
			const float cx = px + 0.5f;
			const float e0 = edge(x1, y1, x2, y2, cx, cy);
			const float e1 = edge(x2, y2, x0, y0, cx, cy);
			const float e2 = edge(x0, y0, x1, y1, cx, cy);
			if (e0 < 0.0f || e1 < 0.0f || e2 < 0.0f)
				continue;
			if ((e0 == 0.0f && !tl12) || (e1 == 0.0f && !tl20) || (e2 == 0.0f && !tl01))
				continue;
			const float l1 = e1 * inv_area, l2 = e2 * inv_area;
			st_tested++;
#define ATTR(i) (a0[i] + l1 * d1[i] + l2 * d2[i])
			const float z = ATTR(A_Z);
			if (z < 0.0f || z > 1.0f) {
				st_zrange++;
				continue;		// outside the depth range: clipped
			}
			const size_t pi = (size_t)py * (size_t)c->w + (size_t)px;
			if (test_depth && !depth_pass(b->zfunc, z, c->depth[pi])) {
				st_depth++;
				continue;
			}
			st_drawn++;

			float col[4] = { ATTR(A_R), ATTR(A_G), ATTR(A_B), ATTR(A_A) };
			const float w = ATTR(A_W);
			if (textured) {
				const float u = ATTR(A_U), vv = ATTR(A_V);
				float t[4];
				float lod = 0.0f;
				if (b->filter > 0 && tex->levels > 1 && w != 0.0f) {
					// uv one pixel to the right and one down
					const float wx = w + l1dx * d1[A_W] + l2dx * d2[A_W], wy = w + l1dy * d1[A_W] + l2dy * d2[A_W];
					const float ux = u + l1dx * d1[A_U] + l2dx * d2[A_U], uy = u + l1dy * d1[A_U] + l2dy * d2[A_U];
					const float vx = vv + l1dx * d1[A_V] + l2dx * d2[A_V], vy = vv + l1dy * d1[A_V] + l2dy * d2[A_V];
					const float s = u / w, tt = vv / w;
					lod = lod_of(tex, wx != 0.0f ? ux / wx - s : 0.0f, wx != 0.0f ? vx / wx - tt : 0.0f,
						     wy != 0.0f ? uy / wy - s : 0.0f, wy != 0.0f ? vy / wy - tt : 0.0f);
				}
				sample(tex, w != 0.0f ? u / w : 0.0f, w != 0.0f ? vv / w : 0.0f, b->filter, b->clamp != 0, lod, t);
				if (multi) {
					// Second layer: 0 add, 1 modulate, 2 blend by its alpha, 3 fixed factor
					const float w2 = ATTR(A_W2);
					float t2[4];
					sample(tex2, w2 != 0.0f ? ATTR(A_U2) / w2 : 0.0f, w2 != 0.0f ? ATTR(A_V2) / w2 : 0.0f,
					       b->mtfilter > 0 ? 1 : 0, b->mtclamp != 0, 0.0f, t2);
					if (b->mtop == 0) {
						for (int i = 0; i < 3; i++)
							t[i] = t[i] + t2[i] > 1.0f ? 1.0f : t[i] + t2[i];
					} else if (b->mtop == 1) {
						for (int i = 0; i < 4; i++)
							t[i] *= t2[i];
					} else {
						const float k = b->mtop == 2 ? t2[3] : b->mtfactor;
						for (int i = 0; i < 4; i++)
							t[i] = t[i] + (t2[i] - t[i]) * k;
					}
				}
				if (b->texop & 4) {		// decal: texture alpha picks texture over vertex colour
					for (int i = 0; i < 3; i++)
						t[i] = t[3] * t[i] + (1.0f - t[3]) * col[i];
					t[3] = col[3];
				} else
					t[3] *= col[3];
				if (b->texop & 1) {		// modulate
					t[0] *= ATTR(A_KDR); t[1] *= ATTR(A_KDG); t[2] *= ATTR(A_KDB);
					for (int i = 0; i < 3; i++)
						if (t[i] > 1.0f) t[i] = 1.0f;
				}
				if (b->texop & 2) {		// highlight
					t[0] += ATTR(A_KSR); t[1] += ATTR(A_KSG); t[2] += ATTR(A_KSB);
					for (int i = 0; i < 3; i++)
						if (t[i] > 1.0f) t[i] = 1.0f;
				}
				for (int i = 0; i < 4; i++)
					col[i] = t[i];
			}
			if (b->fogmode >= 2 && w > 0.0f) {
				float d = 1.0f / w;
				if (fog_max > 0.0f && d > fog_max)
					d = fog_max;
				float k;
				if (b->fogmode == 2)
					k = fog_end != fog_start ? (fog_end - d) / (fog_end - fog_start) : 1.0f;
				else if (b->fogmode == 3)
					k = expf(-fog_density * d);
				else
					k = expf(-(fog_density * d) * (fog_density * d));
				k = clamp01(k);
				col[0] = fog_r + (col[0] - fog_r) * k;
				col[1] = fog_g + (col[1] - fog_g) * k;
				col[2] = fog_b + (col[2] - fog_b) * k;
			}
#undef ATTR
			for (int i = 0; i < 4; i++)
				col[i] = clamp01(col[i]);

			float *dst = &c->color[pi * 4];
			const float as = col[3], inv = 1.0f - as;
			if (b->blend == 1) {		// interpolate
				dst[0] = as * col[0] + inv * dst[0];
				dst[1] = as * col[1] + inv * dst[1];
				dst[2] = as * col[2] + inv * dst[2];
			} else {			// premultiplied
				dst[0] = clamp01(col[0] + inv * dst[0]);
				dst[1] = clamp01(col[1] + inv * dst[1]);
				dst[2] = clamp01(col[2] + inv * dst[2]);
			}
			dst[3] = clamp01(as + inv * dst[3]);
			if (write_depth)
				c->depth[pi] = z;
		}
	}
}

void RaveSoftCtxDraw(void *ctx, const RaveBatch *batch, const RaveVertex *vertices)
{
	SoftCtx *c = (SoftCtx *)ctx;
	if (!c || !batch || !vertices)
		return;
	for (uint32 i = 0; i + 2 < batch->count; i += 3)
		draw_triangle(c, batch, &vertices[i], &vertices[i + 1], &vertices[i + 2]);
}

static inline uint8 to8(float v)
{
	return (uint8)(clamp01(v) * 255.0f + 0.5f);
}

bool RaveSoftCtxResolve(void *ctx, uint8 *dst, int row_bytes, int pixel_type, const uint8 *mask)
{
	SoftCtx *c = (SoftCtx *)ctx;
	if (!c || !dst)
		return false;
	for (int y = 0; y < c->h; y++) {
		const float *s = &c->color[(size_t)y * (size_t)c->w * 4];
		uint8 *d = dst + (size_t)y * (size_t)row_bytes;
		const uint8 *m = mask ? mask + (size_t)y * (size_t)c->w : NULL;
		switch (pixel_type) {
		case kRavePix_RGB32:
		case kRavePix_ARGB32:
			for (int x = 0; x < c->w; x++, s += 4, d += 4) {
				if (m && !m[x])
					continue;
				d[0] = pixel_type == kRavePix_ARGB32 ? to8(s[3]) : 0;
				d[1] = to8(s[0]);
				d[2] = to8(s[1]);
				d[3] = to8(s[2]);
			}
			break;
		case kRavePix_RGB16:
		case kRavePix_ARGB16:
			for (int x = 0; x < c->w; x++, s += 4, d += 2) {
				if (m && !m[x])
					continue;
				uint16 v = (uint16)(((to8(s[0]) >> 3) << 10) | ((to8(s[1]) >> 3) << 5) | (to8(s[2]) >> 3));
				if (pixel_type == kRavePix_ARGB16 && to8(s[3]) >= 128)
					v |= 0x8000;
				d[0] = (uint8)(v >> 8);
				d[1] = (uint8)v;
			}
			break;
		default:
			return false;
		}
	}
	return true;
}
