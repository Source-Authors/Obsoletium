// Present pass: scene back buffer -> swap chain back buffer.
// Applies Source's monitor gamma ramp (formerly a hardware ramp) and encodes
// for SDR or HDR (scRGB) outputs.

cbuffer PresentConstants : register(b0)
{
  // x = monitor gamma exponent (gamma / 2.2), y = TV exponent (2.2 / tv exponent),
  // z = TV range scale, w = TV range bias.
  float4 g_gamma_params;
  // x = output mode (0 SDR, 1 HDR scRGB from display-referred SDR scene,
  //     2 HDR scRGB from scene-linear HDR scene),
  // y = paper white in scRGB units (nits / 80), z = TV adjustment enabled,
  // w = display peak in scRGB units (nits / 80).
  float4 g_output_params;
  // xy = 1 / output size, zw = unused.
  float4 g_viewport_params;
};

Texture2D<float4> g_scene : register(t0);
SamplerState g_scene_sampler : register(s0);

struct VsOutput
{
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

// Fullscreen triangle without vertex buffers.
VsOutput vs_main(uint vertex_id : SV_VertexID)
{
  VsOutput output;
  const float2 uv = float2((vertex_id << 1) & 2, vertex_id & 2);
  output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  output.uv = uv;
  return output;
}

float3 ApplyGammaRamp(float3 color)
{
  // Same curve as CShaderDeviceDx8::SetHardwareGammaRamp.
  float3 corrected = saturate(pow(saturate(color), g_gamma_params.x));

  if (g_output_params.z > 0.5)
  {
    corrected = saturate(pow(corrected, g_gamma_params.y));
    corrected = saturate(corrected * g_gamma_params.z + g_gamma_params.w);
  }

  return corrected;
}

// Rec.709 primaries are shared by sRGB and scRGB, so no gamut conversion.
float3 TonemapToPeak(float3 linear_color)
{
  // Input: 1.0 is paper white.  Identity below the knee, smooth shoulder
  // above it that approaches display peak.  Applied on the max channel so
  // hue is kept and no channel clips.
  const float paper_white = g_output_params.y;
  const float max_value = max(g_output_params.w / paper_white, 1.0);
  const float knee = 0.75 * max_value;
  const float range = max(max_value - knee, 1e-4);

  const float x = max(max(max(linear_color.r, linear_color.g), linear_color.b), 0.0);
  const float t = max(x - knee, 0.0) / range;
  const float y = x > knee ? knee + range * (t / (1.0 + t)) : x;
  const float scale = x > 0.0 ? y / x : 0.0;

  return linear_color * (scale * paper_white);
}

float4 ps_main(VsOutput input) : SV_Target
{
  const float4 scene = g_scene.SampleLevel(g_scene_sampler, input.uv, 0.0);
  const float mode = g_output_params.x;

  float3 color;
  if (mode < 0.5)
  {
    // SDR: display referred, apply user gamma.
    color = ApplyGammaRamp(scene.rgb);
  }
  else if (mode < 1.5)
  {
    // HDR display, SDR content: decode gamma 2.2 and place at paper white.
    const float3 display = saturate(pow(saturate(scene.rgb), g_gamma_params.x));
    color = pow(display, 2.2) * g_output_params.y;
  }
  else
  {
    // HDR display, scene-linear content.
    color = TonemapToPeak(max(scene.rgb, 0.0));
  }

  return float4(color, 1.0);
}
