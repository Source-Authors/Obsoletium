// Copyright Valve Corporation, All rights reserved.

#include "utility_shaders_dx11.h"

#include <d3dcompiler.h>

#include "shader_device_dx11.h"
#include "com_ptr_release_dx11.h"
#include "tier0/dbg.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

namespace {

// Keep in sync with hlsl/utility_shaders.hlsl.
constexpr char kUtilityShadersHlsl[]{R"hlsl(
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
)hlsl"};

[[nodiscard]] s1::win::com::com_ptr<ID3DBlob> CompileUtilityShader(
    const char *entry_point, const char *target) {
  UINT flags{D3DCOMPILE_ENABLE_STRICTNESS};
#ifndef NDEBUG
  flags |= D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_DEBUG |
           D3DCOMPILE_SKIP_OPTIMIZATION;
#else
  flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

  s1::win::com::com_ptr<ID3DBlob> code, errors;
  const HRESULT hr{D3DCompile(kUtilityShadersHlsl,
                              sizeof(kUtilityShadersHlsl) - 1,
                              "utility_shaders.hlsl", nullptr, nullptr,
                              entry_point, target, flags, 0, &code, &errors)};
  if (FAILED(hr)) {
    Warning("Utility shader %s (%s) compile failed w/e %s:\n%s\n", entry_point,
            target, s1::win::com::com_error_category().message(hr).c_str(),
            errors ? static_cast<const char *>(errors->GetBufferPointer())
                   : "<no compiler output>");
    return {};
  }

  return code;
}

// Rect to NDC transform of a unit quad.
void RectToNdc(const D3D11_RECT &rect, UINT width, UINT height, float out[4]) {
  const float w = static_cast<float>(width);
  const float h = static_cast<float>(height);
  const float x0 = 2.0f * rect.left / w - 1.0f;
  const float x1 = 2.0f * rect.right / w - 1.0f;
  const float y0 = 1.0f - 2.0f * rect.top / h;
  const float y1 = 1.0f - 2.0f * rect.bottom / h;
  out[0] = x1 - x0;
  out[1] = y1 - y0;
  out[2] = x0;
  out[3] = y0;
}

}  // namespace

namespace s1::shaderapidx11 {

bool CUtilityShadersDx11::Init(ID3D11Device *device) {
  Shutdown();

  const auto vs_code = CompileUtilityShader("vs_main", "vs_5_0");
  const auto clear_code = CompileUtilityShader("ps_clear", "ps_5_0");
  const auto blit_code = CompileUtilityShader("ps_blit", "ps_5_0");
  if (!vs_code || !clear_code || !blit_code) return false;

  HRESULT hr{device->CreateVertexShader(vs_code->GetBufferPointer(),
                                        vs_code->GetBufferSize(), nullptr,
                                        &m_vertex_shader)};
  if (SUCCEEDED(hr)) {
    hr = device->CreatePixelShader(clear_code->GetBufferPointer(),
                                   clear_code->GetBufferSize(), nullptr,
                                   &m_clear_pixel_shader);
  }
  if (SUCCEEDED(hr)) {
    hr = device->CreatePixelShader(blit_code->GetBufferPointer(),
                                   blit_code->GetBufferSize(), nullptr,
                                   &m_blit_pixel_shader);
  }

  if (SUCCEEDED(hr)) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = sizeof(Constants);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = device->CreateBuffer(&desc, nullptr, &m_constants);
  }

  if (SUCCEEDED(hr)) {
    D3D11_SAMPLER_DESC desc{};
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.MaxAnisotropy = 1;
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    desc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&desc, &m_point_sampler);
    if (SUCCEEDED(hr)) {
      desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      hr = device->CreateSamplerState(&desc, &m_linear_sampler);
    }
  }

  if (SUCCEEDED(hr)) {
    D3D11_RASTERIZER_DESC desc{};
    desc.FillMode = D3D11_FILL_SOLID;
    desc.CullMode = D3D11_CULL_NONE;
    desc.DepthClipEnable = FALSE;
    desc.ScissorEnable = FALSE;
    hr = device->CreateRasterizerState(&desc, &m_rasterizer);
  }

  for (int write = 0; write < 2 && SUCCEEDED(hr); ++write) {
    D3D11_BLEND_DESC desc{};
    desc.RenderTarget[0].RenderTargetWriteMask =
        write ? D3D11_COLOR_WRITE_ENABLE_ALL : 0;
    desc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    desc.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    hr = device->CreateBlendState(&desc, &m_blend[write]);
  }

  for (int depth = 0; depth < 2 && SUCCEEDED(hr); ++depth) {
    for (int stencil = 0; stencil < 2 && SUCCEEDED(hr); ++stencil) {
      D3D11_DEPTH_STENCIL_DESC desc{};
      desc.DepthEnable = depth ? TRUE : FALSE;
      desc.DepthWriteMask =
          depth ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
      desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
      desc.StencilEnable = stencil ? TRUE : FALSE;
      desc.StencilReadMask = 0xFF;
      desc.StencilWriteMask = 0xFF;
      desc.FrontFace.StencilFailOp = D3D11_STENCIL_OP_REPLACE;
      desc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_REPLACE;
      desc.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
      desc.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
      desc.BackFace = desc.FrontFace;
      hr = device->CreateDepthStencilState(&desc, &m_depth_stencil[depth][stencil]);
    }
  }

  if (FAILED(hr)) {
    Warning("Utility shaders creation failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    Shutdown();
    return false;
  }

  // dimhotepus: Optional, ResolveSubresource resolves without it.
  if (const auto resolve_code =
          CompileUtilityShader("ps_resolve_weighted", "ps_5_0")) {
    hr = device->CreatePixelShader(resolve_code->GetBufferPointer(),
                                   resolve_code->GetBufferSize(), nullptr,
                                   &m_resolve_weighted_pixel_shader);
    if (FAILED(hr)) {
      Warning("Weighted resolve shader creation failed w/e %s.\n",
              win::com::com_error_category().message(hr).c_str());
      SafeRelease(m_resolve_weighted_pixel_shader);
    }
  }

  return true;
}

void CUtilityShadersDx11::Shutdown() {
  SafeRelease(m_vertex_shader);
  SafeRelease(m_clear_pixel_shader);
  SafeRelease(m_blit_pixel_shader);
  SafeRelease(m_resolve_weighted_pixel_shader);
  SafeRelease(m_constants);
  SafeRelease(m_point_sampler);
  SafeRelease(m_linear_sampler);
  SafeRelease(m_rasterizer);
  for (auto &b : m_blend) SafeRelease(b);
  for (auto &d : m_depth_stencil)
    for (auto &s : d) SafeRelease(s);
}

void CUtilityShadersDx11::UpdateConstants(ID3D11DeviceContext *context,
                                          const Constants &c) {
  context->UpdateSubresource(m_constants, 0, nullptr, &c, 0, 0);
}

// NOTE: Never pass &m_constants (or &any com_ptr) to *Set* calls: _com_ptr_t
// operator& releases the held interface first (it is meant for out
// parameters), which destroyed the constant buffer.  Bind raw pointers.

void CUtilityShadersDx11::ClearRect(ID3D11DeviceContext *context,
                                    ID3D11RenderTargetView *rtv,
                                    ID3D11DepthStencilView *dsv,
                                    const D3D11_RECT &rect, UINT targetWidth,
                                    UINT targetHeight, bool bClearColor,
                                    const float color[4], bool bClearDepth,
                                    float depth, bool bClearStencil,
                                    UINT8 stencil) {
  if (!m_vertex_shader || !m_constants) return;
  if (rect.right <= rect.left || rect.bottom <= rect.top) return;
  if (!dsv) bClearDepth = bClearStencil = false;
  if (!rtv) bClearColor = false;
  if (!bClearColor && !bClearDepth && !bClearStencil) return;

  Constants c{};
  RectToNdc(rect, targetWidth, targetHeight, c.position);
  c.uv[0] = c.uv[1] = 1.0f;
  if (color) memcpy(c.color, color, sizeof(c.color));
  c.depth[0] = depth;
  UpdateConstants(context, c);

  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(targetWidth);
  viewport.Height = static_cast<float>(targetHeight);
  viewport.MaxDepth = 1.0f;

  context->OMSetRenderTargets(rtv ? 1 : 0, &rtv, dsv);
  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  ID3D11Buffer *constants{m_constants.GetInterfacePtr()};
  context->VSSetShader(m_vertex_shader, nullptr, 0);
  context->VSSetConstantBuffers(0, 1, &constants);
  // Depth comes from the vertex shader: depth / stencil only clears need no
  // pixel shader (one writing SV_Target without a bound render target makes
  // the debug layer warn).
  context->PSSetShader(bClearColor ? m_clear_pixel_shader.GetInterfacePtr()
                                   : nullptr,
                       nullptr, 0);
  context->PSSetConstantBuffers(0, 1, &constants);
  context->RSSetState(m_rasterizer);
  context->RSSetViewports(1, &viewport);
  context->OMSetBlendState(m_blend[bClearColor ? 1 : 0], nullptr, 0xFFFFFFFF);
  context->OMSetDepthStencilState(
      m_depth_stencil[bClearDepth ? 1 : 0][bClearStencil ? 1 : 0], stencil);
  context->Draw(4, 0);
}

void CUtilityShadersDx11::Blit(ID3D11DeviceContext *context,
                               ID3D11ShaderResourceView *src, UINT srcWidth,
                               UINT srcHeight, const D3D11_RECT &srcRect,
                               ID3D11RenderTargetView *dst, UINT dstWidth,
                               UINT dstHeight, const D3D11_RECT &dstRect,
                               bool bLinear) {
  if (!m_vertex_shader || !m_constants || !src || !dst) return;

  Constants c{};
  RectToNdc(dstRect, dstWidth, dstHeight, c.position);
  c.uv[0] = static_cast<float>(srcRect.right - srcRect.left) / srcWidth;
  c.uv[1] = static_cast<float>(srcRect.bottom - srcRect.top) / srcHeight;
  c.uv[2] = static_cast<float>(srcRect.left) / srcWidth;
  c.uv[3] = static_cast<float>(srcRect.top) / srcHeight;
  UpdateConstants(context, c);

  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(dstWidth);
  viewport.Height = static_cast<float>(dstHeight);
  viewport.MaxDepth = 1.0f;

  // Unbind the source from outputs and destination from inputs.
  ID3D11ShaderResourceView *null_srv = nullptr;
  context->PSSetShaderResources(0, 1, &null_srv);
  context->OMSetRenderTargets(1, &dst, nullptr);

  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  ID3D11Buffer *constants{m_constants.GetInterfacePtr()};
  context->VSSetShader(m_vertex_shader, nullptr, 0);
  context->VSSetConstantBuffers(0, 1, &constants);
  context->PSSetShader(m_blit_pixel_shader, nullptr, 0);
  context->PSSetConstantBuffers(0, 1, &constants);
  context->PSSetShaderResources(0, 1, &src);
  ID3D11SamplerState *sampler =
      bLinear ? m_linear_sampler.GetInterfacePtr() : m_point_sampler.GetInterfacePtr();
  context->PSSetSamplers(0, 1, &sampler);
  context->RSSetState(m_rasterizer);
  context->RSSetViewports(1, &viewport);
  context->OMSetBlendState(m_blend[1], nullptr, 0xFFFFFFFF);
  context->OMSetDepthStencilState(m_depth_stencil[0][0], 0);
  context->Draw(4, 0);

  context->PSSetShaderResources(0, 1, &null_srv);
}

void CUtilityShadersDx11::ResolveWeighted(ID3D11DeviceContext *context,
                                          ID3D11ShaderResourceView *src,
                                          ID3D11RenderTargetView *dst,
                                          UINT width, UINT height) {
  if (!m_vertex_shader || !m_constants || !m_resolve_weighted_pixel_shader ||
      !src || !dst || !width || !height)
    return;

  // The whole target, pixel for pixel: the shader loads the samples of the
  // pixel it draws.
  Constants c{};
  const D3D11_RECT rect{0, 0, static_cast<LONG>(width),
                        static_cast<LONG>(height)};
  RectToNdc(rect, width, height, c.position);
  UpdateConstants(context, c);

  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(width);
  viewport.Height = static_cast<float>(height);
  viewport.MaxDepth = 1.0f;

  // Slot 1 is ps_resolve_weighted's g_multisampled.
  ID3D11ShaderResourceView *null_srv = nullptr;
  context->PSSetShaderResources(1, 1, &null_srv);
  context->OMSetRenderTargets(1, &dst, nullptr);

  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  ID3D11Buffer *constants{m_constants.GetInterfacePtr()};
  context->VSSetShader(m_vertex_shader, nullptr, 0);
  context->VSSetConstantBuffers(0, 1, &constants);
  context->PSSetShader(m_resolve_weighted_pixel_shader, nullptr, 0);
  context->PSSetShaderResources(1, 1, &src);
  context->RSSetState(m_rasterizer);
  context->RSSetViewports(1, &viewport);
  context->OMSetBlendState(m_blend[1], nullptr, 0xFFFFFFFF);
  context->OMSetDepthStencilState(m_depth_stencil[0][0], 0);
  context->Draw(4, 0);

  context->PSSetShaderResources(1, 1, &null_srv);
}

}  // namespace s1::shaderapidx11
