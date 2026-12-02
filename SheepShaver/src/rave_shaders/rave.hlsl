/*
 *  rave.hlsl - Shaders of the SDL3 GPU RAVE back end (Direct3D 12). Keep in step with
 *  rave.metal and with the software back end (rave_soft.cpp). Compiled to DXIL by
 *  build_dxil.cmd into rave_dxil.h.
 */

cbuffer VU : register(b0, space1) { float4 size; };	// context width, height

struct VIn {
	float4 pos : TEXCOORD0;		// x, y, z, 1/w
	float4 col : TEXCOORD1;		// r, g, b, a
	float2 uv : TEXCOORD2;		// u/w, v/w (v already counted from the top)
	float3 kd : TEXCOORD3;
	float3 ks : TEXCOORD4;
	float3 uvw2 : TEXCOORD5;	// second layer: u/w, v/w, 1/w
};
struct VOut {
	float4 c : TEXCOORD0;
	float3 uvw : TEXCOORD1;
	float3 kd : TEXCOORD2;
	float3 ks : TEXCOORD3;
	float3 uvw2 : TEXCOORD4;
	float4 p : SV_Position;
};

VOut rave_vs(VIn a)
{
	VOut o;
	o.p = float4(a.pos.x / size.x * 2.0 - 1.0, 1.0 - a.pos.y / size.y * 2.0, a.pos.z, 1.0);
	o.c = a.col;
	o.uvw = float3(a.uv, a.pos.w);
	o.kd = a.kd;
	o.ks = a.ks;
	o.uvw2 = a.uvw2;
	return o;
}

Texture2D<float4> tex : register(t0, space2);
Texture2D<float4> tex2 : register(t1, space2);
SamplerState smp : register(s0, space2);
SamplerState smp2 : register(s1, space2);

cbuffer FU : register(b0, space3) {
	float4 fog;		// fog colour r, g, b
	float4 fogp;		// start, end, density, maximum depth
	float4 modes;		// fog mode, texture op mask, textured, second layer op
	float4 mt;		// second layer factor, second layer on
};

float4 rave_fs(VOut i) : SV_Target0
{
	float4 c = i.c;
	const uint texop = (uint)modes.y;
	if (modes.z != 0.0) {
		float4 t = tex.Sample(smp, i.uvw.z != 0.0 ? i.uvw.xy / i.uvw.z : float2(0.0, 0.0));
		if (mt.y != 0.0) {	// second layer: 0 add, 1 modulate, 2 blend by its alpha, 3 fixed factor
			float4 t2 = tex2.Sample(smp2, i.uvw2.z != 0.0 ? i.uvw2.xy / i.uvw2.z : float2(0.0, 0.0));
			const uint op = (uint)modes.w;
			if (op == 0u) t = float4(min(t.rgb + t2.rgb, float3(1.0, 1.0, 1.0)), t.a);
			else if (op == 1u) t = t * t2;
			else t = lerp(t, t2, op == 2u ? t2.a : mt.x);
		}
		if ((texop & 4u) != 0u) {	// decal: texture alpha picks texture over vertex colour
			t.rgb = t.a * t.rgb + (1.0 - t.a) * c.rgb;
			t.a = c.a;
		} else {
			t.a = t.a * c.a;
		}
		if ((texop & 1u) != 0u) t.rgb = min(t.rgb * i.kd, float3(1.0, 1.0, 1.0));	// modulate
		if ((texop & 2u) != 0u) t.rgb = min(t.rgb + i.ks, float3(1.0, 1.0, 1.0));	// highlight
		c = t;
	}
	const uint fogmode = (uint)modes.x;
	if (fogmode >= 2u && i.uvw.z > 0.0) {
		float d = 1.0 / i.uvw.z;
		if (fogp.w > 0.0) d = min(d, fogp.w);
		float k;
		if (fogmode == 2u) k = fogp.y != fogp.x ? (fogp.y - d) / (fogp.y - fogp.x) : 1.0;
		else if (fogmode == 3u) k = exp(-fogp.z * d);
		else k = exp(-(fogp.z * d) * (fogp.z * d));
		c.rgb = lerp(fog.rgb, c.rgb, saturate(k));
	}
	return saturate(c);
}
