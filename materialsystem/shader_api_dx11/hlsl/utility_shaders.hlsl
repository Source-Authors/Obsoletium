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
