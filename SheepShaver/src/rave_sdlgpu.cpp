/*
 *  rave_sdlgpu.cpp - SDL3 GPU back end of the host RAVE engine (Metal, Direct3D 12)
 *
 *  Draws exactly like the software back end (rave_soft.cpp), on the GPU: each
 *  draw context is a colour texture and, if it has a Z buffer, a depth texture.
 *  Triangles are queued per frame and drawn, then read back into guest memory,
 *  when the frame ends (RaveCtxResolve).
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
#include "my_sdl.h"

#if defined(USE_SDL3) && !defined(RAVE_HARNESS)

#include "rave_backend.h"
#include "rave_backends.h"
#include "rave_shaders/rave_metal.h"
#include "rave_shaders/rave_dxil.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>

// kQAZFunction_xxx
enum { kZ_None = 0, kZ_LT, kZ_EQ, kZ_LE, kZ_GT, kZ_NE, kZ_GE, kZ_True, kZ_False };

static SDL_GPUDevice *dev;
static SDL_GPUShader *vs, *fs;
static SDL_GPUTextureFormat depth_format;
static std::map<int, SDL_GPUGraphicsPipeline *> pipelines;
static SDL_GPUSampler *samplers[3][2];	// [nearest, linear, linear + mipmaps][wrap, clamp]
static SDL_GPUTexture *white;		// bound when a batch has no texture
static SDL_GPUBuffer *vbuf;		// vertices of the frame being drawn
static uint32 vbuf_size;
static SDL_GPUTransferBuffer *upload, *download;
static uint32 upload_size, download_size;
static uint64 st_tris;

struct GpuTex {
	SDL_GPUTexture *tex;
};

struct GpuCtx {
	int w, h;
	SDL_GPUTexture *color, *depth;
	std::vector<RaveVertex> verts;
	std::vector<RaveBatch> batches;
	std::vector<uint32> first;		// first vertex of each batch
	bool clear_color, clear_depth, ever_drawn;
	float clear_rgba[4];			// r, g, b, a
	float clear_z;
};

// Uniforms (rave.metal / rave.hlsl)
struct VertexUniforms { float size[4]; };
struct FragmentUniforms { float fog[4], fogp[4], modes[4], mt[4]; };


/*
 *  Setup
 */

static SDL_GPUShader *make_shader(SDL_GPUShaderFormat format, SDL_GPUShaderStage stage, int samplers_used, int uniforms_used)
{
	SDL_GPUShaderCreateInfo info;
	SDL_zero(info);
	info.stage = stage;
	info.format = format;
	info.num_samplers = (Uint32)samplers_used;
	info.num_uniform_buffers = (Uint32)uniforms_used;
	if (format == SDL_GPU_SHADERFORMAT_MSL) {
		info.code = rave_metal_src;
		info.code_size = rave_metal_src_size;
		info.entrypoint = stage == SDL_GPU_SHADERSTAGE_VERTEX ? "rave_vs" : "rave_fs";
	} else {
		info.code = stage == SDL_GPU_SHADERSTAGE_VERTEX ? rave_vs_dxil : rave_fs_dxil;
		info.code_size = stage == SDL_GPU_SHADERSTAGE_VERTEX ? rave_vs_dxil_size : rave_fs_dxil_size;
		info.entrypoint = stage == SDL_GPU_SHADERSTAGE_VERTEX ? "rave_vs" : "rave_fs";
	}
	SDL_GPUShader *s = SDL_CreateGPUShader(dev, &info);
	if (!s)
		printf("RAVE: GPU shader failed: %s\n", SDL_GetError());
	return s;
}

bool RaveGpuInit(void)
{
	SDL_GPUShaderFormat ours = SDL_GPU_SHADERFORMAT_MSL;
	if (rave_vs_dxil_size && rave_fs_dxil_size)
		ours |= SDL_GPU_SHADERFORMAT_DXIL;
	dev = SDL_CreateGPUDevice(ours, false, NULL);
	if (!dev) {
		printf("RAVE: no GPU device: %s\n", SDL_GetError());
		return false;
	}
	const SDL_GPUShaderFormat format = (SDL_GetGPUShaderFormats(dev) & SDL_GPU_SHADERFORMAT_MSL) ? SDL_GPU_SHADERFORMAT_MSL : SDL_GPU_SHADERFORMAT_DXIL;
	vs = make_shader(format, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	fs = make_shader(format, SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);

	static const SDL_GPUTextureFormat depths[] = {
		SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTUREFORMAT_D24_UNORM, SDL_GPU_TEXTUREFORMAT_D16_UNORM
	};
	depth_format = SDL_GPU_TEXTUREFORMAT_INVALID;
	for (size_t i = 0; i < sizeof depths / sizeof depths[0] && depth_format == SDL_GPU_TEXTUREFORMAT_INVALID; i++)
		if (SDL_GPUTextureSupportsFormat(dev, depths[i], SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
			depth_format = depths[i];

	for (int f = 0; f < 3; f++)
		for (int c = 0; c < 2; c++) {
			SDL_GPUSamplerCreateInfo si;
			SDL_zero(si);
			si.min_filter = si.mag_filter = f == 0 ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
			si.mipmap_mode = f == 2 ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
			si.address_mode_u = si.address_mode_v = si.address_mode_w =
				c ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
			si.min_lod = 0.0f;
			si.max_lod = f == 0 ? 0.0f : 1000.0f;	// nearest: level 0 only
			samplers[f][c] = SDL_CreateGPUSampler(dev, &si);
		}

	static const uint8 white_px[4] = { 255, 255, 255, 255 };
	const int one = 1;
	const uint8 *white_level = white_px;
	GpuTex *t = (GpuTex *)RaveGpuTexNew(1, &one, &one, &white_level);
	if (t) {
		white = t->tex;
		delete t;
	}

	if (!vs || !fs || !white || depth_format == SDL_GPU_TEXTUREFORMAT_INVALID) {
		printf("RAVE: GPU set-up failed\n");
		RaveGpuExit();
		return false;
	}
	printf("RAVE: GPU device \"%s\"\n", SDL_GetGPUDeviceDriver(dev));
	return true;
}

void RaveGpuExit(void)
{
	if (!dev)
		return;
	SDL_WaitForGPUIdle(dev);
	for (std::map<int, SDL_GPUGraphicsPipeline *>::iterator i = pipelines.begin(); i != pipelines.end(); ++i)
		SDL_ReleaseGPUGraphicsPipeline(dev, i->second);
	pipelines.clear();
	for (int f = 0; f < 3; f++)
		for (int c = 0; c < 2; c++)
			if (samplers[f][c]) {
				SDL_ReleaseGPUSampler(dev, samplers[f][c]);
				samplers[f][c] = NULL;
			}
	if (white) SDL_ReleaseGPUTexture(dev, white);
	if (vbuf) SDL_ReleaseGPUBuffer(dev, vbuf);
	if (upload) SDL_ReleaseGPUTransferBuffer(dev, upload);
	if (download) SDL_ReleaseGPUTransferBuffer(dev, download);
	if (vs) SDL_ReleaseGPUShader(dev, vs);
	if (fs) SDL_ReleaseGPUShader(dev, fs);
	white = NULL; vbuf = NULL; upload = download = NULL; vs = fs = NULL;
	vbuf_size = upload_size = download_size = 0;
	SDL_DestroyGPUDevice(dev);
	dev = NULL;
}

// A pipeline for each combination of blend mode, depth function, depth writes and depth buffer
static SDL_GPUGraphicsPipeline *pipeline(int blend, int zfunc, bool zwrite, bool has_depth)
{
	if (zfunc < 0 || zfunc > kZ_False)
		zfunc = kZ_None;
	if (!has_depth) {
		zfunc = kZ_None;
		zwrite = false;
	}
	if (zfunc == kZ_None || zfunc == kZ_False)
		zwrite = false;
	const int key = (blend == 1 ? 1 : 0) | (zfunc << 1) | (zwrite ? 1 << 5 : 0) | (has_depth ? 1 << 6 : 0);
	std::map<int, SDL_GPUGraphicsPipeline *>::iterator found = pipelines.find(key);
	if (found != pipelines.end())
		return found->second;

	SDL_GPUVertexBufferDescription vb;
	SDL_zero(vb);
	vb.slot = 0;
	vb.pitch = sizeof(RaveVertex);
	vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
	SDL_GPUVertexAttribute attr[6];
	SDL_zeroa(attr);
	const struct { SDL_GPUVertexElementFormat format; size_t offset; } a[6] = {
		{ SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(RaveVertex, x) },
		{ SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(RaveVertex, r) },
		{ SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(RaveVertex, uow) },
		{ SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(RaveVertex, kd) },
		{ SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(RaveVertex, ks) },
		{ SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(RaveVertex, uow2) },
	};
	for (int i = 0; i < 6; i++) {
		attr[i].location = (Uint32)i;
		attr[i].buffer_slot = 0;
		attr[i].format = a[i].format;
		attr[i].offset = (Uint32)a[i].offset;
	}

	SDL_GPUColorTargetDescription ct;
	SDL_zero(ct);
	ct.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	// PreMultiply: dst = src + (1 - As) dst; Interpolate: dst = As src + (1 - As) dst.
	// Alpha: As + (1 - As) Ad in both.
	ct.blend_state.enable_blend = true;
	ct.blend_state.src_color_blendfactor = blend == 1 ? SDL_GPU_BLENDFACTOR_SRC_ALPHA : SDL_GPU_BLENDFACTOR_ONE;
	ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
	ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
	ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
	ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
	ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;

	SDL_GPUGraphicsPipelineCreateInfo pi;
	SDL_zero(pi);
	pi.vertex_shader = vs;
	pi.fragment_shader = fs;
	pi.vertex_input_state.vertex_buffer_descriptions = &vb;
	pi.vertex_input_state.num_vertex_buffers = 1;
	pi.vertex_input_state.vertex_attributes = attr;
	pi.vertex_input_state.num_vertex_attributes = 6;
	pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
	pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
	pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
	pi.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
	if (has_depth) {
		static const SDL_GPUCompareOp ops[] = {
			SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_LESS, SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_LESS_OR_EQUAL,
			SDL_GPU_COMPAREOP_GREATER, SDL_GPU_COMPAREOP_NOT_EQUAL, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
			SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_NEVER
		};
		pi.depth_stencil_state.enable_depth_test = true;
		pi.depth_stencil_state.compare_op = ops[zfunc];
		pi.depth_stencil_state.enable_depth_write = zwrite;
		pi.target_info.depth_stencil_format = depth_format;
		pi.target_info.has_depth_stencil_target = true;
	}
	pi.target_info.color_target_descriptions = &ct;
	pi.target_info.num_color_targets = 1;
	SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(dev, &pi);
	if (!p)
		printf("RAVE: GPU pipeline failed: %s\n", SDL_GetError());
	pipelines[key] = p;
	return p;
}

// Transfer buffers grow as needed
static SDL_GPUTransferBuffer *transfer(SDL_GPUTransferBuffer *&tb, uint32 &size, uint32 need, SDL_GPUTransferBufferUsage usage)
{
	if (tb && size >= need)
		return tb;
	if (tb)
		SDL_ReleaseGPUTransferBuffer(dev, tb);
	uint32 n = 64 * 1024;
	while (n < need)
		n *= 2;
	SDL_GPUTransferBufferCreateInfo info;
	SDL_zero(info);
	info.usage = usage;
	info.size = n;
	tb = SDL_CreateGPUTransferBuffer(dev, &info);
	size = tb ? n : 0;
	return tb;
}


/*
 *  Textures
 */

void *RaveGpuTexNew(int levels, const int *w, const int *h, const uint8 *const *rgba)
{
	if (!dev || levels < 1 || levels > 16)
		return NULL;
	SDL_GPUTextureCreateInfo ti;
	SDL_zero(ti);
	ti.type = SDL_GPU_TEXTURETYPE_2D;
	ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	ti.width = (Uint32)w[0];
	ti.height = (Uint32)h[0];
	ti.layer_count_or_depth = 1;
	ti.num_levels = (Uint32)levels;
	SDL_GPUTexture *tex = SDL_CreateGPUTexture(dev, &ti);
	if (!tex)
		return NULL;
	uint32 total = 0;
	for (int i = 0; i < levels; i++)
		total += (uint32)w[i] * (uint32)h[i] * 4;
	if (!transfer(upload, upload_size, total, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD)) {
		SDL_ReleaseGPUTexture(dev, tex);
		return NULL;
	}
	uint8 *p = (uint8 *)SDL_MapGPUTransferBuffer(dev, upload, true);
	uint32 off = 0;
	for (int i = 0; i < levels; i++) {
		memcpy(p + off, rgba[i], (size_t)w[i] * (size_t)h[i] * 4);
		off += (uint32)w[i] * (uint32)h[i] * 4;
	}
	SDL_UnmapGPUTransferBuffer(dev, upload);
	SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
	SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
	off = 0;
	for (int i = 0; i < levels; i++) {
		SDL_GPUTextureTransferInfo src;
		SDL_zero(src);
		src.transfer_buffer = upload;
		src.offset = off;
		src.pixels_per_row = (Uint32)w[i];
		src.rows_per_layer = (Uint32)h[i];
		SDL_GPUTextureRegion dst;
		SDL_zero(dst);
		dst.texture = tex;
		dst.mip_level = (Uint32)i;
		dst.w = (Uint32)w[i];
		dst.h = (Uint32)h[i];
		dst.d = 1;
		SDL_UploadToGPUTexture(cp, &src, &dst, false);
		off += (uint32)w[i] * (uint32)h[i] * 4;
	}
	SDL_EndGPUCopyPass(cp);
	SDL_SubmitGPUCommandBuffer(cb);
	GpuTex *t = new GpuTex;
	t->tex = tex;
	return t;
}

void RaveGpuTexDelete(void *tex)
{
	GpuTex *t = (GpuTex *)tex;
	if (!t)
		return;
	if (dev)
		SDL_ReleaseGPUTexture(dev, t->tex);
	delete t;
}


/*
 *  Draw contexts
 */

void *RaveGpuCtxNew(int width, int height, bool depth)
{
	if (!dev || width < 1 || height < 1 || width > 8192 || height > 8192)
		return NULL;
	SDL_GPUTextureCreateInfo ti;
	SDL_zero(ti);
	ti.type = SDL_GPU_TEXTURETYPE_2D;
	ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
	ti.width = (Uint32)width;
	ti.height = (Uint32)height;
	ti.layer_count_or_depth = 1;
	ti.num_levels = 1;
	GpuCtx *c = new GpuCtx();
	c->w = width;
	c->h = height;
	c->color = SDL_CreateGPUTexture(dev, &ti);
	c->depth = NULL;
	if (depth) {
		ti.format = depth_format;
		ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
		c->depth = SDL_CreateGPUTexture(dev, &ti);
	}
	if (!c->color || (depth && !c->depth)) {
		RaveGpuCtxDelete(c);
		return NULL;
	}
	c->clear_color = true;
	c->clear_depth = depth;
	c->ever_drawn = false;
	c->clear_rgba[0] = c->clear_rgba[1] = c->clear_rgba[2] = c->clear_rgba[3] = 0.0f;
	c->clear_z = 1.0f;
	return c;
}

void RaveGpuCtxDelete(void *ctx)
{
	GpuCtx *c = (GpuCtx *)ctx;
	if (!c)
		return;
	if (dev) {
		if (c->color) SDL_ReleaseGPUTexture(dev, c->color);
		if (c->depth) SDL_ReleaseGPUTexture(dev, c->depth);
	}
	delete c;
}

void RaveGpuCtxClear(void *ctx, const float rgba[4], bool clear_depth, float depth)
{
	GpuCtx *c = (GpuCtx *)ctx;
	if (!c)
		return;
	// A new frame replaces whatever was queued but not drawn
	c->verts.clear();
	c->batches.clear();
	c->first.clear();
	c->clear_rgba[0] = rgba[1];
	c->clear_rgba[1] = rgba[2];
	c->clear_rgba[2] = rgba[3];
	c->clear_rgba[3] = rgba[0];
	c->clear_color = true;
	c->clear_depth = clear_depth && c->depth != NULL;
	c->clear_z = depth;
}

static bool same_state(const RaveBatch &a, const RaveBatch &b)
{
	return a.zfunc == b.zfunc && a.zwrite == b.zwrite && a.blend == b.blend && a.texop == b.texop &&
	       a.filter == b.filter && a.clamp == b.clamp && a.fogmode == b.fogmode && a.mtop == b.mtop &&
	       a.mtfilter == b.mtfilter && a.mtclamp == b.mtclamp && a.tex == b.tex && a.tex2 == b.tex2 &&
	       a.mtfactor == b.mtfactor && memcmp(a.fog, b.fog, sizeof a.fog) == 0;
}

void RaveGpuCtxDraw(void *ctx, const RaveBatch *batch, const RaveVertex *vertices)
{
	GpuCtx *c = (GpuCtx *)ctx;
	if (!c || !batch || !vertices)
		return;
	const uint32 n = batch->count - batch->count % 3;
	if (n == 0)
		return;
	st_tris += n / 3;
	const uint32 start = (uint32)c->verts.size();
	c->verts.insert(c->verts.end(), vertices, vertices + n);
	// Merge with the previous batch when the state is the same
	if (!c->batches.empty() && same_state(c->batches.back(), *batch) && c->first.back() + c->batches.back().count == start) {
		c->batches.back().count += n;
		return;
	}
	RaveBatch b = *batch;
	b.count = n;
	c->batches.push_back(b);
	c->first.push_back(start);
}

bool RaveGpuCtxResolve(void *ctx, uint8 *dst, int row_bytes, int pixel_type, const uint8 *mask)
{
	GpuCtx *c = (GpuCtx *)ctx;
	if (!c || !dst || !dev)
		return false;
	SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
	if (!cb)
		return false;

	// Vertices of the frame
	const uint32 vbytes = (uint32)(c->verts.size() * sizeof(RaveVertex));
	if (vbytes) {
		if (!vbuf || vbuf_size < vbytes) {
			if (vbuf)
				SDL_ReleaseGPUBuffer(dev, vbuf);
			uint32 n = 256 * 1024;
			while (n < vbytes)
				n *= 2;
			SDL_GPUBufferCreateInfo bi;
			SDL_zero(bi);
			bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
			bi.size = n;
			vbuf = SDL_CreateGPUBuffer(dev, &bi);
			vbuf_size = vbuf ? n : 0;
		}
		if (!vbuf || !transfer(upload, upload_size, vbytes, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD)) {
			SDL_CancelGPUCommandBuffer(cb);
			return false;
		}
		void *p = SDL_MapGPUTransferBuffer(dev, upload, true);
		memcpy(p, c->verts.data(), vbytes);
		SDL_UnmapGPUTransferBuffer(dev, upload);
		SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
		SDL_GPUTransferBufferLocation src;
		SDL_zero(src);
		src.transfer_buffer = upload;
		SDL_GPUBufferRegion region;
		SDL_zero(region);
		region.buffer = vbuf;
		region.size = vbytes;
		SDL_UploadToGPUBuffer(cp, &src, &region, true);
		SDL_EndGPUCopyPass(cp);
	}

	// Draw
	if (c->clear_color || c->clear_depth || !c->batches.empty() || !c->ever_drawn) {
		SDL_GPUColorTargetInfo color;
		SDL_zero(color);
		color.texture = c->color;
		color.clear_color.r = c->clear_rgba[0];
		color.clear_color.g = c->clear_rgba[1];
		color.clear_color.b = c->clear_rgba[2];
		color.clear_color.a = c->clear_rgba[3];
		color.load_op = (c->clear_color || !c->ever_drawn) ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
		color.store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPUDepthStencilTargetInfo depth;
		SDL_zero(depth);
		if (c->depth) {
			depth.texture = c->depth;
			depth.clear_depth = c->clear_z;
			depth.load_op = (c->clear_depth || !c->ever_drawn) ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
			depth.store_op = SDL_GPU_STOREOP_STORE;
			depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
			depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		}
		SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cb, &color, 1, c->depth ? &depth : NULL);
		if (!c->batches.empty()) {
			const VertexUniforms vu = { { (float)c->w, (float)c->h, 0.0f, 0.0f } };
			SDL_PushGPUVertexUniformData(cb, 0, &vu, sizeof vu);
			SDL_GPUBufferBinding vb;
			SDL_zero(vb);
			vb.buffer = vbuf;
			SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
			for (size_t i = 0; i < c->batches.size(); i++) {
				const RaveBatch &b = c->batches[i];
				SDL_GPUGraphicsPipeline *p = pipeline(b.blend, b.zfunc, b.zwrite != 0, c->depth != NULL);
				if (!p)
					continue;
				SDL_BindGPUGraphicsPipeline(pass, p);
				FragmentUniforms fu;
				memset(&fu, 0, sizeof fu);
				fu.fog[0] = b.fog[1]; fu.fog[1] = b.fog[2]; fu.fog[2] = b.fog[3]; fu.fog[3] = b.fog[0];
				fu.fogp[0] = b.fog[4]; fu.fogp[1] = b.fog[5]; fu.fogp[2] = b.fog[6]; fu.fogp[3] = b.fog[7];
				fu.modes[0] = b.fogmode;
				fu.modes[1] = b.texop;
				fu.modes[2] = b.tex ? 1.0f : 0.0f;
				fu.modes[3] = b.mtop;
				fu.mt[0] = b.mtfactor;
				fu.mt[1] = (b.tex && b.tex2) ? 1.0f : 0.0f;
				SDL_PushGPUFragmentUniformData(cb, 0, &fu, sizeof fu);
				SDL_GPUTextureSamplerBinding ts[2];
				const int f1 = b.filter <= 0 ? 0 : b.filter == 1 ? 1 : 2, f2 = b.mtfilter <= 0 ? 0 : 1;
				ts[0].texture = b.tex ? ((GpuTex *)b.tex)->tex : white;
				ts[0].sampler = samplers[f1][b.clamp ? 1 : 0];
				ts[1].texture = b.tex2 ? ((GpuTex *)b.tex2)->tex : white;
				ts[1].sampler = samplers[f2][b.mtclamp ? 1 : 0];
				SDL_BindGPUFragmentSamplers(pass, 0, ts, 2);
				SDL_DrawGPUPrimitives(pass, b.count, 1, c->first[i], 0);
			}
		}
		SDL_EndGPURenderPass(pass);
		c->ever_drawn = true;
		c->clear_color = c->clear_depth = false;
		c->verts.clear();
		c->batches.clear();
		c->first.clear();
	}

	// Read the frame back
	const uint32 bytes = (uint32)c->w * (uint32)c->h * 4;
	if (!transfer(download, download_size, bytes, SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD)) {
		SDL_CancelGPUCommandBuffer(cb);
		return false;
	}
	SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
	SDL_GPUTextureRegion src;
	SDL_zero(src);
	src.texture = c->color;
	src.w = (Uint32)c->w;
	src.h = (Uint32)c->h;
	src.d = 1;
	SDL_GPUTextureTransferInfo to;
	SDL_zero(to);
	to.transfer_buffer = download;
	to.pixels_per_row = (Uint32)c->w;
	to.rows_per_layer = (Uint32)c->h;
	SDL_DownloadFromGPUTexture(cp, &src, &to);
	SDL_EndGPUCopyPass(cp);
	SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
	if (!fence)
		return false;
	SDL_WaitForGPUFences(dev, true, &fence, 1);
	SDL_ReleaseGPUFence(dev, fence);

	const uint8 *pixels = (const uint8 *)SDL_MapGPUTransferBuffer(dev, download, false);
	if (!pixels)
		return false;
	for (int y = 0; y < c->h; y++) {
		const uint8 *s = pixels + (size_t)y * (size_t)c->w * 4;
		uint8 *d = dst + (size_t)y * (size_t)row_bytes;
		const uint8 *m = mask ? mask + (size_t)y * (size_t)c->w : NULL;
		if (pixel_type == kRavePix_RGB32 || pixel_type == kRavePix_ARGB32) {
			for (int x = 0; x < c->w; x++, s += 4, d += 4) {
				if (m && !m[x])
					continue;
				d[0] = pixel_type == kRavePix_ARGB32 ? s[3] : 0;
				d[1] = s[0];
				d[2] = s[1];
				d[3] = s[2];
			}
		} else {
			for (int x = 0; x < c->w; x++, s += 4, d += 2) {
				if (m && !m[x])
					continue;
				uint16 v = (uint16)(((s[0] >> 3) << 10) | ((s[1] >> 3) << 5) | (s[2] >> 3));
				if (pixel_type == kRavePix_ARGB16 && s[3] >= 128)
					v |= 0x8000;
				d[0] = (uint8)(v >> 8);
				d[1] = (uint8)v;
			}
		}
	}
	SDL_UnmapGPUTransferBuffer(dev, download);
	return true;
}

// Float depth works like the software back end; with integer depth the step of
// the format matters, so report an offset of two steps (RAVE's documented way for
// fixed-point Z buffers)
void RaveGpuZMin(float *offset, float *scale)
{
	if (depth_format == SDL_GPU_TEXTUREFORMAT_D24_UNORM) {
		*offset = -2.0f / 16777215.0f;
		*scale = 1.0f;
	} else if (depth_format == SDL_GPU_TEXTUREFORMAT_D16_UNORM) {
		*offset = -2.0f / 65535.0f;
		*scale = 1.0f;
	} else {
		*offset = 0.0f;
		*scale = 0.9999f;
	}
}

void RaveGpuTakeStats(uint64 out[5])
{
	out[0] = st_tris;
	out[1] = out[2] = out[3] = out[4] = 0;	// per-pixel counts are not available on the GPU
	st_tris = 0;
}

#endif
