/*
 *  rave.metal - Shaders of the SDL3 GPU RAVE back end (Metal). Keep in step with rave.hlsl
 *  and with the software back end (rave_soft.cpp).
 *
 *  Triangles arrive in pixel space; colour, z, uv/w and 1/w are interpolated across the
 *  screen (the vertex shader outputs w = 1), and uv/w divided by 1/w per pixel makes
 *  textures perspective-correct.
 */
#include <metal_stdlib>
using namespace metal;

struct VIn {
	float4 pos [[attribute(0)]];		// x, y, z, 1/w
	float4 col [[attribute(1)]];		// r, g, b, a
	float2 uv [[attribute(2)]];		// u/w, v/w (v already counted from the top)
	float3 kd [[attribute(3)]];
	float3 ks [[attribute(4)]];
	float3 uvw2 [[attribute(5)]];		// second layer: u/w, v/w, 1/w
};
struct VOut {
	float4 p [[position]];
	float4 c;
	float3 uvw;
	float3 kd;
	float3 ks;
	float3 uvw2;
};
struct VU { float4 size; };			// context width, height

vertex VOut rave_vs(VIn a [[stage_in]], constant VU &u [[buffer(0)]])
{
	VOut o;
	o.p = float4(a.pos.x / u.size.x * 2.0 - 1.0, 1.0 - a.pos.y / u.size.y * 2.0, a.pos.z, 1.0);
	o.c = a.col;
	o.uvw = float3(a.uv, a.pos.w);
	o.kd = a.kd;
	o.ks = a.ks;
	o.uvw2 = a.uvw2;
	return o;
}

struct FU {
	float4 fog;		// fog colour r, g, b
	float4 fogp;		// start, end, density, maximum depth
	float4 modes;		// fog mode, texture op mask, textured, second layer op
	float4 mt;		// second layer factor, second layer on
};

fragment float4 rave_fs(VOut in [[stage_in]], constant FU &f [[buffer(0)]],
			texture2d<float> tex [[texture(0)]], sampler smp [[sampler(0)]],
			texture2d<float> tex2 [[texture(1)]], sampler smp2 [[sampler(1)]])
{
	float4 c = in.c;
	const uint texop = uint(f.modes.y);
	if (f.modes.z != 0.0) {
		float4 t = tex.sample(smp, in.uvw.z != 0.0 ? in.uvw.xy / in.uvw.z : float2(0.0));
		if (f.mt.y != 0.0) {	// second layer: 0 add, 1 modulate, 2 blend by its alpha, 3 fixed factor
			float4 t2 = tex2.sample(smp2, in.uvw2.z != 0.0 ? in.uvw2.xy / in.uvw2.z : float2(0.0));
			const uint op = uint(f.modes.w);
			if (op == 0u) t = float4(min(t.rgb + t2.rgb, float3(1.0)), t.a);
			else if (op == 1u) t = t * t2;
			else t = mix(t, t2, op == 2u ? t2.a : f.mt.x);
		}
		if ((texop & 4u) != 0u) {		// decal: texture alpha picks texture over vertex colour
			t.rgb = t.a * t.rgb + (1.0 - t.a) * c.rgb;
			t.a = c.a;
		} else {
			t.a = t.a * c.a;
		}
		if ((texop & 1u) != 0u) t.rgb = min(t.rgb * in.kd, float3(1.0));	// modulate
		if ((texop & 2u) != 0u) t.rgb = min(t.rgb + in.ks, float3(1.0));	// highlight
		c = t;
	}
	const uint fogmode = uint(f.modes.x);
	if (fogmode >= 2u && in.uvw.z > 0.0) {
		float d = 1.0 / in.uvw.z;
		if (f.fogp.w > 0.0) d = min(d, f.fogp.w);
		float k;
		if (fogmode == 2u) k = f.fogp.y != f.fogp.x ? (f.fogp.y - d) / (f.fogp.y - f.fogp.x) : 1.0;
		else if (fogmode == 3u) k = exp(-f.fogp.z * d);
		else k = exp(-(f.fogp.z * d) * (f.fogp.z * d));
		c.rgb = mix(f.fog.rgb, c.rgb, clamp(k, 0.0, 1.0));
	}
	return clamp(c, 0.0, 1.0);
}
