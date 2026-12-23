// Copyright Valve Corporation, All rights reserved.

#include "pipeline_state_dx11.h"

#include "state_cache_dx11.h"

namespace s1::shaderapidx11 {

namespace {

// |v| when it fits |bits|, else 0.  Every D3D9 -> D3D11 enum conversion maps
// 0 and too large values to the same default, so this keeps "equal keys,
// equal descriptions".
constexpr uint64_t Field(uint32_t v, unsigned bits) {
  return v < (1u << bits) ? v : 0u;
}

// Filters are compared with == D3DTEXF_NONE / D3DTEXF_ANISOTROPIC and
// >= D3DTEXF_LINEAR (signed): too large values act as 15 (linear), negative
// ones as D3DTEXF_POINT.
constexpr uint64_t FilterField(int32_t v) {
  return v < 0 ? 1u : v < 15 ? static_cast<uint64_t>(v) : 15u;
}

uint64_t FloatBits(float f) {
  uint32_t bits;
  std::memcpy(&bits, &f, sizeof(bits));
  return bits;
}

}  // namespace

//-----------------------------------------------------------------------------
// Blend
//-----------------------------------------------------------------------------
void SetBlendFactors(BlendInputs &in, D3DBLEND src, D3DBLEND dest) {
  if (src == D3DBLEND_BOTHSRCALPHA) {
    src = D3DBLEND_SRCALPHA;
    dest = D3DBLEND_INVSRCALPHA;
  } else if (src == D3DBLEND_BOTHINVSRCALPHA) {
    src = D3DBLEND_INVSRCALPHA;
    dest = D3DBLEND_SRCALPHA;
  }
  in.m_Src = src;
  in.m_Dest = dest;
}

uint8_t ColorWriteMask(DWORD snapshot_mask, bool override_alpha,
                       bool alpha_value, bool override_color,
                       bool color_value) {
  DWORD write = snapshot_mask;
  if (override_alpha) {
    write &= ~D3DCOLORWRITEENABLE_ALPHA;
    write |= alpha_value ? D3DCOLORWRITEENABLE_ALPHA : 0;
  }
  if (override_color) {
    constexpr DWORD rgb = D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
                          D3DCOLORWRITEENABLE_BLUE;
    write &= ~rgb;
    write |= color_value ? rgb : 0;
  }
  // Same bits as D3D11_COLOR_WRITE_ENABLE.
  return static_cast<uint8_t>(write & 0xF);
}

StateKey MakeBlendKey(const BlendInputs &in) {
  uint64_t a = (static_cast<uint64_t>(in.m_WriteMask & 0xF) << 28) |
               (static_cast<uint64_t>(in.m_bAlphaToCoverage) << 32);
  if (in.m_bEnable) {
    a |= 1u | (Field(in.m_Src, 5) << 1) | (Field(in.m_Dest, 5) << 6) |
         (Field(in.m_Op, 3) << 11);
    if (in.m_bSeparateAlpha) {
      a |= (1u << 14) | (Field(in.m_SrcAlpha, 5) << 15) |
           (Field(in.m_DestAlpha, 5) << 20) | (Field(in.m_OpAlpha, 3) << 25);
    }
  }
  return StateKey{a, 0};
}

D3D11_BLEND_DESC BuildBlendDesc(const BlendInputs &in) {
  D3D11_BLEND_DESC desc;
  memset(&desc, 0, sizeof(desc));

  desc.AlphaToCoverageEnable = in.m_bAlphaToCoverage ? TRUE : FALSE;
  desc.IndependentBlendEnable = FALSE;

  D3D11_RENDER_TARGET_BLEND_DESC &rt = desc.RenderTarget[0];
  if (in.m_bEnable) {
    rt.BlendEnable = TRUE;
    rt.SrcBlend = ToD3D11(in.m_Src, false);
    rt.DestBlend = ToD3D11(in.m_Dest, false);
    rt.BlendOp = ToD3D11(in.m_Op);

    if (in.m_bSeparateAlpha) {
      rt.SrcBlendAlpha = ToD3D11(in.m_SrcAlpha, true);
      rt.DestBlendAlpha = ToD3D11(in.m_DestAlpha, true);
      rt.BlendOpAlpha = ToD3D11(in.m_OpAlpha);
    } else {
      rt.SrcBlendAlpha = ToD3D11(in.m_Src, true);
      rt.DestBlendAlpha = ToD3D11(in.m_Dest, true);
      rt.BlendOpAlpha = rt.BlendOp;
    }
  } else {
    rt.BlendEnable = FALSE;
    rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_ZERO;
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
  }
  rt.RenderTargetWriteMask = static_cast<UINT8>(in.m_WriteMask & 0xF);

  return desc;
}

//-----------------------------------------------------------------------------
// Depth stencil
//-----------------------------------------------------------------------------
StateKey MakeDepthStencilKey(const DepthStencilInputs &in) {
  uint64_t a = static_cast<uint64_t>(in.m_bDepthEnable) |
               (static_cast<uint64_t>(in.m_bDepthWrite) << 1) |
               (Field(in.m_DepthFunc, 4) << 2);
  if (in.m_bStencilEnable) {
    a |= (1ull << 6) | (Field(in.m_StencilFailOp, 4) << 7) |
         (Field(in.m_StencilDepthFailOp, 4) << 11) |
         (Field(in.m_StencilPassOp, 4) << 15) |
         (Field(in.m_StencilFunc, 4) << 19) |
         (static_cast<uint64_t>(in.m_nStencilTestMask & 0xFF) << 23) |
         (static_cast<uint64_t>(in.m_nStencilWriteMask & 0xFF) << 31);
  }
  return StateKey{a, 0};
}

D3D11_DEPTH_STENCIL_DESC BuildDepthStencilDesc(const DepthStencilInputs &in) {
  D3D11_DEPTH_STENCIL_DESC desc;
  memset(&desc, 0, sizeof(desc));

  desc.DepthEnable = in.m_bDepthEnable ? TRUE : FALSE;
  desc.DepthWriteMask = in.m_bDepthWrite ? D3D11_DEPTH_WRITE_MASK_ALL
                                         : D3D11_DEPTH_WRITE_MASK_ZERO;
  desc.DepthFunc = ToD3D11(in.m_DepthFunc);

  desc.StencilEnable = in.m_bStencilEnable ? TRUE : FALSE;
  if (in.m_bStencilEnable) {
    desc.StencilReadMask = static_cast<UINT8>(in.m_nStencilTestMask & 0xFF);
    desc.StencilWriteMask = static_cast<UINT8>(in.m_nStencilWriteMask & 0xFF);
    desc.FrontFace.StencilFailOp = ToD3D11(in.m_StencilFailOp);
    desc.FrontFace.StencilDepthFailOp = ToD3D11(in.m_StencilDepthFailOp);
    desc.FrontFace.StencilPassOp = ToD3D11(in.m_StencilPassOp);
    desc.FrontFace.StencilFunc = ToD3D11(in.m_StencilFunc);
  } else {
    desc.StencilReadMask = desc.StencilWriteMask = 0xFF;
    desc.FrontFace.StencilFailOp = desc.FrontFace.StencilDepthFailOp =
        desc.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
    desc.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
  }
  // D3D9 two sided stencil is off: back faces use the same state.
  desc.BackFace = desc.FrontFace;

  return desc;
}

//-----------------------------------------------------------------------------
// Rasterizer
//-----------------------------------------------------------------------------
namespace {

// 0 - none, 1 - front, 2 - back, see BuildRasterizerDesc.
uint64_t CullCode(D3DCULL cull) {
  switch (cull) {
    case D3DCULL_NONE:
      return 0;
    case D3DCULL_CW:
      return 1;
    case D3DCULL_CCW:
    default:
      return 2;
  }
}

}  // namespace

StateKey MakeRasterizerKey(const RasterizerInputs &in) {
  const uint64_t a = static_cast<uint64_t>(in.m_FillMode == D3DFILL_SOLID) |
                     (CullCode(in.m_CullMode) << 1) |
                     (static_cast<uint64_t>(in.m_bScissorEnable) << 3) |
                     (static_cast<uint64_t>(in.m_bMultisample) << 4);
  const uint64_t b = FloatBits(in.m_flDepthBias) |
                     (FloatBits(in.m_flSlopeScaleDepthBias) << 32);
  return StateKey{a, b};
}

D3D11_RASTERIZER_DESC BuildRasterizerDesc(const RasterizerInputs &in) {
  D3D11_RASTERIZER_DESC desc;
  memset(&desc, 0, sizeof(desc));

  desc.FillMode = ToD3D11(in.m_FillMode);
  switch (in.m_CullMode) {
    case D3DCULL_NONE:
      desc.CullMode = D3D11_CULL_NONE;
      break;
    // D3D9 culls counter clockwise faces with D3DCULL_CCW: front faces are
    // clockwise, the D3D11 default.
    case D3DCULL_CW:
      desc.CullMode = D3D11_CULL_FRONT;
      break;
    case D3DCULL_CCW:
    default:
      desc.CullMode = D3D11_CULL_BACK;
      break;
  }
  desc.FrontCounterClockwise = FALSE;

  // D3D9 depth bias is a fraction of the depth range, D3D11 one is in
  // minimum resolvable units: 2^-24 for 24 bit depth buffers.
  const float bias = in.m_flDepthBias * 16777216.0f;
  desc.DepthBias = static_cast<INT>(bias < 0 ? bias - 0.5f : bias + 0.5f);
  desc.DepthBiasClamp = 0.0f;
  desc.SlopeScaledDepthBias = in.m_flSlopeScaleDepthBias;
  desc.DepthClipEnable = TRUE;
  desc.ScissorEnable = in.m_bScissorEnable ? TRUE : FALSE;
  desc.MultisampleEnable = in.m_bMultisample ? TRUE : FALSE;
  desc.AntialiasedLineEnable = FALSE;

  return desc;
}

//-----------------------------------------------------------------------------
// Samplers
//-----------------------------------------------------------------------------
namespace {

int ClampAnisotropy(int anisotropy) {
  return anisotropy < 1 ? 1 : anisotropy > 16 ? 16 : anisotropy;
}

}  // namespace

StateKey MakeSamplerKey(const SamplerInputs &in) {
  const uint64_t a =
      FilterField(in.m_MinFilter) | (FilterField(in.m_MagFilter) << 4) |
      (FilterField(in.m_MipFilter) << 8) | (Field(in.m_UTexWrap, 3) << 12) |
      (Field(in.m_VTexWrap, 3) << 15) | (Field(in.m_WTexWrap, 3) << 18) |
      (static_cast<uint64_t>(in.m_bMipmapped) << 21) |
      (static_cast<uint64_t>(ClampAnisotropy(in.m_nAnisotropy)) << 22) |
      (static_cast<uint64_t>(in.m_bComparison) << 27) |
      (static_cast<uint64_t>(in.m_bConfigMipMapTextures) << 28) |
      (static_cast<uint64_t>(in.m_bConfigFilterTextures) << 29) |
      (static_cast<uint64_t>(static_cast<uint32_t>(in.m_FinestMipmapLevel))
       << 32);
  return StateKey{a, FloatBits(in.m_LodBias)};
}

D3D11_SAMPLER_DESC BuildSamplerDesc(const SamplerInputs &in) {
  D3DTEXTUREFILTERTYPE minFilter = in.m_MinFilter;
  D3DTEXTUREFILTERTYPE magFilter = in.m_MagFilter;
  D3DTEXTUREFILTERTYPE mipFilter = in.m_MipFilter;

  if (!in.m_bConfigMipMapTextures) {
    mipFilter = D3DTEXF_NONE;
  }

  if (!in.m_bConfigFilterTextures && in.m_bMipmapped) {
    minFilter = D3DTEXF_NONE;
    magFilter = D3DTEXF_NONE;
    mipFilter = D3DTEXF_POINT;
  }

  // Shadow depth textures: D3D9 drivers compared them with the projected
  // depth and filtered the results (NVIDIA hardware PCF).  Shaders use
  // SampleCmp on them, see SHADOW_DEPTH_COMPARE.
  if (in.m_bComparison) {
    minFilter = magFilter = D3DTEXF_LINEAR;
    mipFilter = D3DTEXF_NONE;
  }

  D3D11_SAMPLER_DESC desc;
  memset(&desc, 0, sizeof(desc));

  const bool anisotropic =
      !in.m_bComparison && (minFilter == D3DTEXF_ANISOTROPIC ||
                            magFilter == D3DTEXF_ANISOTROPIC);
  desc.Filter = ToD3D11Filter(minFilter, magFilter, mipFilter, anisotropic,
                              in.m_bComparison);
  desc.AddressU = ToD3D11(in.m_UTexWrap);
  desc.AddressV = ToD3D11(in.m_VTexWrap);
  desc.AddressW = ToD3D11(in.m_WTexWrap);
  desc.MipLODBias = in.m_LodBias;
  desc.MaxAnisotropy =
      anisotropic ? static_cast<UINT>(ClampAnisotropy(in.m_nAnisotropy)) : 1;
  // Lit when the receiver depth is <= stored depth, like D3D9 hardware PCF.
  desc.ComparisonFunc =
      in.m_bComparison ? D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_NEVER;
  // D3D9 border color is black (RGB(0,0,0)) with zero alpha.
  desc.BorderColor[0] = desc.BorderColor[1] = desc.BorderColor[2] =
      desc.BorderColor[3] = 0.0f;
  // D3DSAMP_MAXMIPLEVEL is the finest mip: D3D11 MinLOD.
  desc.MinLOD = static_cast<float>(in.m_FinestMipmapLevel);
  // D3DTEXF_NONE mip filter: no mipmapping, use the finest level only.
  desc.MaxLOD = mipFilter == D3DTEXF_NONE ? desc.MinLOD : D3D11_FLOAT32_MAX;

  return desc;
}

StateKey MakeVertexSamplerKey(const VertexSamplerInputs &in) {
  const uint64_t a = FilterField(in.m_MinFilter) |
                     (FilterField(in.m_MagFilter) << 4) |
                     (FilterField(in.m_MipFilter) << 8) |
                     (Field(in.m_UTexWrap, 3) << 12) |
                     (Field(in.m_VTexWrap, 3) << 15);
  return StateKey{a, 0};
}

// Vertex texture samplers use the D3D9 vertex sampler state (point / clamp
// by default), not the texture filtering: vertex textures are often float
// formats.
D3D11_SAMPLER_DESC BuildVertexSamplerDesc(const VertexSamplerInputs &in) {
  D3D11_SAMPLER_DESC desc;
  memset(&desc, 0, sizeof(desc));

  desc.Filter =
      ToD3D11Filter(in.m_MinFilter, in.m_MagFilter, in.m_MipFilter, false, false);
  desc.AddressU = ToD3D11(in.m_UTexWrap);
  desc.AddressV = ToD3D11(in.m_VTexWrap);
  desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  desc.MaxAnisotropy = 1;
  desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  desc.MinLOD = 0.0f;
  desc.MaxLOD = D3D11_FLOAT32_MAX;
  return desc;
}

D3D11_SAMPLER_DESC BuildDefaultSamplerDesc(bool comparison) {
  D3D11_SAMPLER_DESC desc;
  memset(&desc, 0, sizeof(desc));
  desc.Filter = comparison ? D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT
                           : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  desc.MaxAnisotropy = 1;
  desc.ComparisonFunc =
      comparison ? D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_NEVER;
  desc.MinLOD = 0.0f;
  desc.MaxLOD = D3D11_FLOAT32_MAX;
  return desc;
}

}  // namespace s1::shaderapidx11
