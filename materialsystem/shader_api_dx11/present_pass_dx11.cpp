// Copyright Valve Corporation, All rights reserved.

#include "present_pass_dx11.h"
#include "com_ptr_release_dx11.h"

#include <algorithm>
#include <cstring>
#include <d3dcompiler.h>

#include "tier0/dbg.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

using s1::shaderapidx11::SafeRelease;

namespace {

// Keep in sync with materialsystem/shader_api_dx11/hlsl/present_pass.hlsl.
constexpr char kPresentPassHlsl[]{R"hlsl(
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
)hlsl"};

[[nodiscard]] s1::win::com::com_ptr<ID3DBlob> CompilePresentShader(
    const char *entry_point, const char *target) {
  UINT flags{D3DCOMPILE_ENABLE_STRICTNESS};
#ifndef NDEBUG
  // Warnings fail only debug builds, so a compiler update can't break startup.
  flags |= D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_DEBUG |
           D3DCOMPILE_SKIP_OPTIMIZATION;
#else
  flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

  s1::win::com::com_ptr<ID3DBlob> code, errors;
  const HRESULT hr{D3DCompile(kPresentPassHlsl, sizeof(kPresentPassHlsl) - 1,
                              "present_pass.hlsl", nullptr, nullptr,
                              entry_point, target, flags, 0, &code, &errors)};
  if (FAILED(hr)) {
    Warning("Present pass %s (%s) compile failed w/e %s:\n%s\n", entry_point,
            target, s1::win::com::com_error_category().message(hr).c_str(),
            errors ? static_cast<const char *>(errors->GetBufferPointer())
                   : "<no compiler output>");
    return {};
  }

  return code;
}

}  // namespace

namespace s1::shaderapidx11 {

bool CPresentPassDx11::Init(ID3D11Device *device) {
  Shutdown();

  const auto vs_code = CompilePresentShader("vs_main", "vs_5_0");
  if (!vs_code) return false;

  const auto ps_code = CompilePresentShader("ps_main", "ps_5_0");
  if (!ps_code) return false;

  HRESULT hr{device->CreateVertexShader(vs_code->GetBufferPointer(),
                                        vs_code->GetBufferSize(), nullptr,
                                        &m_vertex_shader)};
  if (FAILED(hr)) {
    Warning("Present pass vertex shader creation failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    Shutdown();
    return false;
  }

  hr = device->CreatePixelShader(ps_code->GetBufferPointer(),
                                 ps_code->GetBufferSize(), nullptr,
                                 &m_pixel_shader);
  if (FAILED(hr)) {
    Warning("Present pass pixel shader creation failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    Shutdown();
    return false;
  }

  D3D11_BUFFER_DESC constants_desc{};
  constants_desc.ByteWidth = sizeof(Constants);
  constants_desc.Usage = D3D11_USAGE_DEFAULT;
  constants_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  hr = device->CreateBuffer(&constants_desc, nullptr, &m_constants);
  if (FAILED(hr)) {
    Warning("Present pass constant buffer creation failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    Shutdown();
    return false;
  }

  D3D11_SAMPLER_DESC sampler_desc{};
  // Linear: scene and swap chain sizes differ while a resizable window is
  // dragged.  When they match, UVs hit texel centers and filtering is exact.
  sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.MaxAnisotropy = 1;
  sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
  hr = device->CreateSamplerState(&sampler_desc, &m_sampler);
  if (FAILED(hr)) {
    Warning("Present pass sampler creation failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    Shutdown();
    return false;
  }

  D3D11_RASTERIZER_DESC rasterizer_desc{};
  rasterizer_desc.FillMode = D3D11_FILL_SOLID;
  rasterizer_desc.CullMode = D3D11_CULL_NONE;
  rasterizer_desc.DepthClipEnable = TRUE;
  hr = device->CreateRasterizerState(&rasterizer_desc, &m_rasterizer);
  if (FAILED(hr)) {
    Warning("Present pass rasterizer state creation failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    Shutdown();
    return false;
  }

  D3D11_BLEND_DESC blend_desc{};
  blend_desc.RenderTarget[0].BlendEnable = FALSE;
  blend_desc.RenderTarget[0].RenderTargetWriteMask =
      D3D11_COLOR_WRITE_ENABLE_ALL;
  hr = device->CreateBlendState(&blend_desc, &m_blend);
  if (FAILED(hr)) {
    Warning("Present pass blend state creation failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    Shutdown();
    return false;
  }

  D3D11_DEPTH_STENCIL_DESC depth_stencil_desc{};
  depth_stencil_desc.DepthEnable = FALSE;
  depth_stencil_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
  depth_stencil_desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
  depth_stencil_desc.StencilEnable = FALSE;
  hr = device->CreateDepthStencilState(&depth_stencil_desc, &m_depth_stencil);
  if (FAILED(hr)) {
    Warning("Present pass depth stencil state creation failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    Shutdown();
    return false;
  }

  m_has_constants = false;
  return true;
}

void CPresentPassDx11::Shutdown() {
  SafeRelease(m_depth_stencil);
  SafeRelease(m_blend);
  SafeRelease(m_rasterizer);
  SafeRelease(m_sampler);
  SafeRelease(m_constants);
  SafeRelease(m_pixel_shader);
  SafeRelease(m_vertex_shader);
  m_has_constants = false;
}

void CPresentPassDx11::UpdateConstants(ID3D11DeviceContext *context,
                                       unsigned width, unsigned height,
                                       const PresentPassParams &params) {
  const PresentGammaRamp &ramp{params.gamma_ramp};

  Constants constants{};
  constants.gamma_params[0] = ramp.gamma / 2.2f;
  constants.gamma_params[1] =
      ramp.tv_exponent > 0.0f ? 2.2f / ramp.tv_exponent : 1.0f;
  constants.gamma_params[2] = (ramp.tv_range_max - ramp.tv_range_min) / 255.0f;
  constants.gamma_params[3] = ramp.tv_range_min / 255.0f;

  // scRGB: 1.0 is 80 nits.
  constexpr float kScRgbNits{80.0f};

  constants.output_params[0] = static_cast<float>(params.mode);
  constants.output_params[1] =
      std::max(params.paper_white_nits, kScRgbNits) / kScRgbNits;
  constants.output_params[2] = ramp.is_tv_enabled ? 1.0f : 0.0f;
  constants.output_params[3] =
      std::max(params.peak_nits, params.paper_white_nits) / kScRgbNits;

  constants.viewport_params[0] = width ? 1.0f / width : 0.0f;
  constants.viewport_params[1] = height ? 1.0f / height : 0.0f;

  if (m_has_constants &&
      !std::memcmp(&constants, &m_last_constants, sizeof(constants))) {
    return;
  }

  context->UpdateSubresource(m_constants, 0, nullptr, &constants, 0, 0);
  m_last_constants = constants;
  m_has_constants = true;
}

void CPresentPassDx11::Draw(ID3D11DeviceContext *context,
                            ID3D11ShaderResourceView *scene,
                            ID3D11RenderTargetView *target, unsigned width,
                            unsigned height, const PresentPassParams &params) {
  Assert(IsInitialized());
  if (!IsInitialized() || !scene || !target || !width || !height) return;

  UpdateConstants(context, width, height, params);

  ID3D11RenderTargetView *targets[]{target};
  context->OMSetRenderTargets(1, targets, nullptr);
  context->OMSetBlendState(m_blend, nullptr, 0xFFFFFFFFU);
  context->OMSetDepthStencilState(m_depth_stencil, 0);

  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(width);
  viewport.Height = static_cast<float>(height);
  viewport.MaxDepth = 1.0f;
  context->RSSetViewports(1, &viewport);
  context->RSSetState(m_rasterizer);

  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

  context->VSSetShader(m_vertex_shader, nullptr, 0);
  context->HSSetShader(nullptr, nullptr, 0);
  context->DSSetShader(nullptr, nullptr, 0);
  context->GSSetShader(nullptr, nullptr, 0);
  context->PSSetShader(m_pixel_shader, nullptr, 0);

  ID3D11Buffer *buffers[]{m_constants};
  context->PSSetConstantBuffers(0, 1, buffers);
  ID3D11SamplerState *samplers[]{m_sampler};
  context->PSSetSamplers(0, 1, samplers);
  ID3D11ShaderResourceView *views[]{scene};
  context->PSSetShaderResources(0, 1, views);

  context->Draw(3, 0);

  // Unbind scene so it can be bound as render target again.
  ID3D11ShaderResourceView *null_views[]{nullptr};
  context->PSSetShaderResources(0, 1, null_views);
}

}  // namespace s1::shaderapidx11
