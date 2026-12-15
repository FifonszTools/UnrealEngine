// Sample input for pp_demo. Try: pp_demo -DQUALITY=2 sample.hlsl
#include "common.hlsli"
#include "common.hlsli"

#ifndef QUALITY
#define QUALITY 1
#endif

#pragma message("building sample.hlsl")

DECLARE_TEXTURE(Albedo)

#define GREETING hello_world

float4 Main(float2 uv : TEXCOORD0) : SV_Target
{
	// UPPER is a custom macro implemented by a pp_demo callback; GREETING expands first
	float UPPER(GREETING) = 1.0;
	float3 tint = Lookup(STRINGIFY(QUALITY));

	float area = PI * SQUARE(uv.x);
	LOG("area %f at %s:%d", area, __FILE__, __LINE__);

#if QUALITY >= 2 && defined(PP_DEMO)
	int id = __COUNTER__;
	return Albedo.Sample(AlbedoSampler, uv) * area;
#else
	return float4(area, 0, 0, 1);
#endif
}

// pp_demo turns this from silently accepted into a warning
#undef NOT_DEFINED

// pragmas the preprocessor doesn't handle itself pass through to the output
#pragma pack_matrix(row_major)
