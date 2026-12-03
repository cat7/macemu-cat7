/*
 *  rave_backends.h - The RAVE back ends behind rave_backend.h (see rave_backend.cpp)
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

#ifndef RAVE_BACKENDS_H
#define RAVE_BACKENDS_H

// Software (rave_soft.cpp)
extern void *RaveSoftTexNew(int levels, const int *w, const int *h, const uint8 *const *rgba);
extern void RaveSoftTexDelete(void *tex);
extern void *RaveSoftCtxNew(int width, int height, bool depth);
extern void RaveSoftCtxDelete(void *ctx);
extern void RaveSoftCtxClear(void *ctx, const float rgba[4], bool clear_depth, float depth);
extern void RaveSoftCtxDraw(void *ctx, const RaveBatch *batch, const RaveVertex *vertices);
extern bool RaveSoftCtxResolve(void *ctx, uint8 *dst, int row_bytes, int pixel_type, const uint8 *mask);
extern void RaveSoftTakeStats(uint64 out[5]);
extern void RaveSoftZMin(float *offset, float *scale);

// SDL3 GPU (rave_sdlgpu.cpp): Metal, Direct3D 12 or Vulkan
extern bool RaveGpuInit(void);		// false: no usable GPU device
extern void RaveGpuExit(void);
extern void *RaveGpuTexNew(int levels, const int *w, const int *h, const uint8 *const *rgba);
extern void RaveGpuTexDelete(void *tex);
extern void *RaveGpuCtxNew(int width, int height, bool depth);
extern void RaveGpuCtxDelete(void *ctx);
extern void RaveGpuCtxClear(void *ctx, const float rgba[4], bool clear_depth, float depth);
extern void RaveGpuCtxDraw(void *ctx, const RaveBatch *batch, const RaveVertex *vertices);
extern bool RaveGpuCtxResolve(void *ctx, uint8 *dst, int row_bytes, int pixel_type, const uint8 *mask);
extern void RaveGpuTakeStats(uint64 out[5]);
extern void RaveGpuZMin(float *offset, float *scale);

#endif
