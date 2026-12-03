/*
 *  rave_backend.cpp - Choose the RAVE back end: SDL3 GPU if it works, else software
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

#include <stdio.h>

#if !defined(RAVE_HARNESS)
#include "prefs.h"
#include "my_sdl.h"
#endif

#if !defined(RAVE_HARNESS) && defined(USE_SDL3)
#define HAVE_RAVE_GPU 1
#endif

// The choice is made once, before the first texture or context exists
static int use_gpu = -1;

static bool gpu(void)
{
	if (use_gpu < 0) {
		use_gpu = 0;
#ifdef HAVE_RAVE_GPU
		if (PrefsFindBool("ravegpu"))
			use_gpu = RaveGpuInit() ? 1 : 0;
#endif
		printf("RAVE: %s rasterizer\n", use_gpu ? "GPU" : "software");
	}
	return use_gpu != 0;
}

#ifdef HAVE_RAVE_GPU
#define DISPATCH(gpu_call, soft_call) return gpu() ? gpu_call : soft_call
#else
#define DISPATCH(gpu_call, soft_call) return soft_call
#endif

void *RaveTexNew(int levels, const int *w, const int *h, const uint8 *const *rgba)
{
	DISPATCH(RaveGpuTexNew(levels, w, h, rgba), RaveSoftTexNew(levels, w, h, rgba));
}

void RaveTexDelete(void *tex)
{
	DISPATCH(RaveGpuTexDelete(tex), RaveSoftTexDelete(tex));
}

void *RaveCtxNew(int width, int height, bool depth)
{
	DISPATCH(RaveGpuCtxNew(width, height, depth), RaveSoftCtxNew(width, height, depth));
}

void RaveCtxDelete(void *ctx)
{
	DISPATCH(RaveGpuCtxDelete(ctx), RaveSoftCtxDelete(ctx));
}

void RaveCtxClear(void *ctx, const float rgba[4], bool clear_depth, float depth)
{
	DISPATCH(RaveGpuCtxClear(ctx, rgba, clear_depth, depth), RaveSoftCtxClear(ctx, rgba, clear_depth, depth));
}

void RaveCtxDraw(void *ctx, const RaveBatch *batch, const RaveVertex *vertices)
{
	DISPATCH(RaveGpuCtxDraw(ctx, batch, vertices), RaveSoftCtxDraw(ctx, batch, vertices));
}

bool RaveCtxResolve(void *ctx, uint8 *dst, int row_bytes, int pixel_type, const uint8 *mask)
{
	DISPATCH(RaveGpuCtxResolve(ctx, dst, row_bytes, pixel_type, mask), RaveSoftCtxResolve(ctx, dst, row_bytes, pixel_type, mask));
}

void RaveBackendZMin(float *offset, float *scale)
{
	DISPATCH(RaveGpuZMin(offset, scale), RaveSoftZMin(offset, scale));
}

void RaveBackendTakeStats(uint64 out[5])
{
	DISPATCH(RaveGpuTakeStats(out), RaveSoftTakeStats(out));
}

void RaveBackendExit(void)
{
#ifdef HAVE_RAVE_GPU
	if (use_gpu == 1)
		RaveGpuExit();
#endif
	use_gpu = -1;
}
