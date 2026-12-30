// Copyright Valve Corporation, All rights reserved.
//
// Internal clear / blit shaders of shaderapidx11.  Embedded into
// utility_shaders_dx11.cpp, keep in sync.
cbuffer UtilityConstants : register(b0)
{
  // xy = position scale, zw = position offset (NDC).
  float4 g_position;
  // xy = uv scale, zw = uv offset.
  float4 g_uv;
  float4 g_color;
  // x = depth.
  float4 g_depth;
};

Texture2D<float4> g_source : register(t0);
SamplerState g_sampler : register(s0);

struct VsOutput
{
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

// Full screen quad from vertex id: (0,0) (1,0) (0,1) (1,1) as strip.
VsOutput vs_main(uint id : SV_VertexID)
{
  const float2 t = float2(id & 1, (id >> 1) & 1);

  VsOutput o;
  o.position = float4(t * g_position.xy + g_position.zw, g_depth.x, 1.0);
  o.uv = t * g_uv.xy + g_uv.zw;
  return o;
}

float4 ps_clear(VsOutput i) : SV_Target0
{
  return g_color;
}

float4 ps_blit(VsOutput i) : SV_Target0
{
  return g_source.SampleLevel(g_sampler, i.uv, 0);
}

// dimhotepus: Resolve of a multisampled float render target (float HDR's
// scene), each sample weighted by 1 / (1 + its brightest channel).  Float HDR
// stores exposed values, which clamp to 1 at the end: an average with a sample
// of 3 (bright sky) is above 1 at most edge pixels, so the edge stayed jagged.
// Weighting keeps the dark samples' share, values stay HDR for bloom and
// exposure.  Alpha (depth to dest alpha) is the plain average.
Texture2DMS<float4> g_multisampled : register(t1);

float4 ps_resolve_weighted(VsOutput i) : SV_Target0
{
  uint width, height, samples;
  g_multisampled.GetDimensions(width, height, samples);

  const int2 pixel = int2(i.position.xy);
  float3 color = 0.0;
  float weights = 0.0;
  float alpha = 0.0;
  for (uint s = 0; s < samples; ++s)
  {
    const float4 c = g_multisampled.Load(pixel, s);
    // Finite (FP16 overflows to infinity, and 0 * infinity is NaN) and a
    // positive weight.
    const float3 rgb = min(c.rgb, 65504.0);
    const float w = rcp(1.0 + max(max(rgb.r, rgb.g), max(rgb.b, 0.0)));
    color += rgb * w;
    weights += w;
    alpha += c.a;
  }

  return float4(color / weights, alpha / float(samples));
}
