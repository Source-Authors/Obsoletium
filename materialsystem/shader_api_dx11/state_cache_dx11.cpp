// Copyright Valve Corporation, All rights reserved.

#include "state_cache_dx11.h"

#include <iterator>

#include "shader_device_dx11.h"
#include "com_ptr_release_dx11.h"
#include "tier0/dbg.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

namespace s1::shaderapidx11 {

D3D11_COMPARISON_FUNC ToD3D11(D3DCMPFUNC func) {
  // D3DCMPFUNC and D3D11_COMPARISON_FUNC have the same values.
  static_assert(static_cast<int>(D3DCMP_NEVER) ==
                static_cast<int>(D3D11_COMPARISON_NEVER));
  static_assert(static_cast<int>(D3DCMP_ALWAYS) ==
                static_cast<int>(D3D11_COMPARISON_ALWAYS));
  if (func < D3DCMP_NEVER || func > D3DCMP_ALWAYS) return D3D11_COMPARISON_ALWAYS;
  return static_cast<D3D11_COMPARISON_FUNC>(func);
}

D3D11_BLEND ToD3D11(D3DBLEND blend, bool bAlpha) {
  switch (blend) {
    case D3DBLEND_ZERO:
      return D3D11_BLEND_ZERO;
    case D3DBLEND_ONE:
      return D3D11_BLEND_ONE;
    case D3DBLEND_SRCCOLOR:
      return bAlpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case D3DBLEND_INVSRCCOLOR:
      return bAlpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case D3DBLEND_SRCALPHA:
      return D3D11_BLEND_SRC_ALPHA;
    case D3DBLEND_INVSRCALPHA:
      return D3D11_BLEND_INV_SRC_ALPHA;
    case D3DBLEND_DESTALPHA:
      return D3D11_BLEND_DEST_ALPHA;
    case D3DBLEND_INVDESTALPHA:
      return D3D11_BLEND_INV_DEST_ALPHA;
    case D3DBLEND_DESTCOLOR:
      return bAlpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case D3DBLEND_INVDESTCOLOR:
      return bAlpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case D3DBLEND_SRCALPHASAT:
      return D3D11_BLEND_SRC_ALPHA_SAT;
    case D3DBLEND_BLENDFACTOR:
      return D3D11_BLEND_BLEND_FACTOR;
    case D3DBLEND_INVBLENDFACTOR:
      return D3D11_BLEND_INV_BLEND_FACTOR;
    // D3DBLEND_BOTHSRCALPHA: src = SRCALPHA, dest = INVSRCALPHA.
    case D3DBLEND_BOTHSRCALPHA:
      return D3D11_BLEND_SRC_ALPHA;
    case D3DBLEND_BOTHINVSRCALPHA:
      return D3D11_BLEND_INV_SRC_ALPHA;
    default:
      return D3D11_BLEND_ONE;
  }
}

D3D11_BLEND_OP ToD3D11(D3DBLENDOP op) {
  switch (op) {
    case D3DBLENDOP_ADD:
      return D3D11_BLEND_OP_ADD;
    case D3DBLENDOP_SUBTRACT:
      return D3D11_BLEND_OP_SUBTRACT;
    case D3DBLENDOP_REVSUBTRACT:
      return D3D11_BLEND_OP_REV_SUBTRACT;
    case D3DBLENDOP_MIN:
      return D3D11_BLEND_OP_MIN;
    case D3DBLENDOP_MAX:
      return D3D11_BLEND_OP_MAX;
    default:
      return D3D11_BLEND_OP_ADD;
  }
}

D3D11_STENCIL_OP ToD3D11(D3DSTENCILOP op) {
  // Same values.
  static_assert(static_cast<int>(D3DSTENCILOP_KEEP) ==
                static_cast<int>(D3D11_STENCIL_OP_KEEP));
  static_assert(static_cast<int>(D3DSTENCILOP_DECR) ==
                static_cast<int>(D3D11_STENCIL_OP_DECR));
  if (op < D3DSTENCILOP_KEEP || op > D3DSTENCILOP_DECR)
    return D3D11_STENCIL_OP_KEEP;
  return static_cast<D3D11_STENCIL_OP>(op);
}

D3D11_TEXTURE_ADDRESS_MODE ToD3D11(D3DTEXTUREADDRESS address) {
  // Same values.
  static_assert(static_cast<int>(D3DTADDRESS_WRAP) ==
                static_cast<int>(D3D11_TEXTURE_ADDRESS_WRAP));
  static_assert(static_cast<int>(D3DTADDRESS_MIRRORONCE) ==
                static_cast<int>(D3D11_TEXTURE_ADDRESS_MIRROR_ONCE));
  if (address < D3DTADDRESS_WRAP || address > D3DTADDRESS_MIRRORONCE)
    return D3D11_TEXTURE_ADDRESS_CLAMP;
  return static_cast<D3D11_TEXTURE_ADDRESS_MODE>(address);
}

D3D11_FILL_MODE ToD3D11(D3DFILLMODE mode) {
  // No point fill mode in D3D11.
  return mode == D3DFILL_SOLID ? D3D11_FILL_SOLID : D3D11_FILL_WIREFRAME;
}

D3D11_PRIMITIVE_TOPOLOGY ToD3D11(D3DPRIMITIVETYPE type) {
  switch (type) {
    case D3DPT_POINTLIST:
      return D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
    case D3DPT_LINELIST:
      return D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
    case D3DPT_LINESTRIP:
      return D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case D3DPT_TRIANGLELIST:
      return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    case D3DPT_TRIANGLESTRIP:
      return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    // No triangle fans in D3D11, the mesh code never emits them.
    case D3DPT_TRIANGLEFAN:
    default:
      AssertMsg(false, "Unsupported primitive type %d.", type);
      return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
  }
}

UINT VertexCountForPrimitives(D3DPRIMITIVETYPE type, UINT primitiveCount) {
  switch (type) {
    case D3DPT_POINTLIST:
      return primitiveCount;
    case D3DPT_LINELIST:
      return primitiveCount * 2;
    case D3DPT_LINESTRIP:
      return primitiveCount + 1;
    case D3DPT_TRIANGLELIST:
      return primitiveCount * 3;
    case D3DPT_TRIANGLESTRIP:
    case D3DPT_TRIANGLEFAN:
      return primitiveCount + 2;
    default:
      return 0;
  }
}

D3D11_FILTER ToD3D11Filter(D3DTEXTUREFILTERTYPE minFilter,
                           D3DTEXTUREFILTERTYPE magFilter,
                           D3DTEXTUREFILTERTYPE mipFilter, bool bAnisotropic,
                           bool bComparison) {
  if (bAnisotropic || minFilter == D3DTEXF_ANISOTROPIC ||
      magFilter == D3DTEXF_ANISOTROPIC) {
    return bComparison ? D3D11_FILTER_COMPARISON_ANISOTROPIC
                       : D3D11_FILTER_ANISOTROPIC;
  }

  const bool min_linear = minFilter >= D3DTEXF_LINEAR;
  const bool mag_linear = magFilter >= D3DTEXF_LINEAR;
  // D3DTEXF_NONE for mip filter means no mipmapping: point sampling of the
  // finest mip, max LOD is clamped by the sampler builder.
  const bool mip_linear = mipFilter >= D3DTEXF_LINEAR;

  const D3D11_FILTER_TYPE min_type =
      min_linear ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT;
  const D3D11_FILTER_TYPE mag_type =
      mag_linear ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT;
  const D3D11_FILTER_TYPE mip_type =
      mip_linear ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT;

  // D3D11_ENCODE_BASIC_FILTER, comparison reduction is 1.
  return static_cast<D3D11_FILTER>(
      ((static_cast<unsigned>(min_type) & 3) << 4) |
      ((static_cast<unsigned>(mag_type) & 3) << 2) |
      (static_cast<unsigned>(mip_type) & 3) | ((bComparison ? 1u : 0u) << 7));
}

void CStateCacheDx11::Init(ID3D11Device *device) {
  Shutdown();
  m_device.Attach(device, true);
  if (FAILED(m_device.QueryInterface(IID_PPV_ARGS(&m_device1)))) {
    SafeRelease(m_device1);
  }
  if (FAILED(m_device.QueryInterface(IID_PPV_ARGS(&m_device3)))) {
    SafeRelease(m_device3);
  }
}

void CStateCacheDx11::Shutdown() {
  m_Blend.clear();
  m_DepthStencil.clear();
  m_Rasterizer.clear();
  m_Sampler.clear();
  SafeRelease(m_device3);
  SafeRelease(m_device1);
  SafeRelease(m_device);
  ++m_generation;
}

ID3D11BlendState *CStateCacheDx11::GetBlendState(const D3D11_BLEND_DESC &desc) {
  const DescKey<D3D11_BLEND_DESC> key{desc};
  auto it = m_Blend.find(key);
  if (it != m_Blend.end()) return it->second.GetInterfacePtr();

  win::com::com_ptr<ID3D11BlendState> state;
  HRESULT hr;
  if (m_device1) {
    D3D11_BLEND_DESC1 desc1;
    memset(&desc1, 0, sizeof(desc1));
    desc1.AlphaToCoverageEnable = desc.AlphaToCoverageEnable;
    desc1.IndependentBlendEnable = desc.IndependentBlendEnable;
    for (size_t i = 0; i < std::size(desc.RenderTarget); ++i) {
      const D3D11_RENDER_TARGET_BLEND_DESC &rt = desc.RenderTarget[i];
      D3D11_RENDER_TARGET_BLEND_DESC1 &rt1 = desc1.RenderTarget[i];
      rt1.BlendEnable = rt.BlendEnable;
      rt1.LogicOpEnable = FALSE;
      rt1.SrcBlend = rt.SrcBlend;
      rt1.DestBlend = rt.DestBlend;
      rt1.BlendOp = rt.BlendOp;
      rt1.SrcBlendAlpha = rt.SrcBlendAlpha;
      rt1.DestBlendAlpha = rt.DestBlendAlpha;
      rt1.BlendOpAlpha = rt.BlendOpAlpha;
      rt1.LogicOp = D3D11_LOGIC_OP_NOOP;
      rt1.RenderTargetWriteMask = rt.RenderTargetWriteMask;
    }
    win::com::com_ptr<ID3D11BlendState1> state1;
    hr = m_device1->CreateBlendState1(&desc1, &state1);
    if (SUCCEEDED(hr)) state.Attach(state1.Detach(), false);
  } else {
    hr = m_device->CreateBlendState(&desc, &state);
  }
  if (FAILED(hr)) {
    Warning("ID3D11Device::CreateBlendState failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return nullptr;
  }
  SetDebugName(state, "Source Blend State");
  return m_Blend.emplace(key, state).first->second.GetInterfacePtr();
}

ID3D11DepthStencilState *CStateCacheDx11::GetDepthStencilState(
    const D3D11_DEPTH_STENCIL_DESC &desc) {
  const DescKey<D3D11_DEPTH_STENCIL_DESC> key{desc};
  auto it = m_DepthStencil.find(key);
  if (it != m_DepthStencil.end()) return it->second.GetInterfacePtr();

  win::com::com_ptr<ID3D11DepthStencilState> state;
  const HRESULT hr{m_device->CreateDepthStencilState(&desc, &state)};
  if (FAILED(hr)) {
    Warning("ID3D11Device::CreateDepthStencilState failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return nullptr;
  }
  SetDebugName(state, "Source Depth Stencil State");
  return m_DepthStencil.emplace(key, state).first->second.GetInterfacePtr();
}

ID3D11RasterizerState *CStateCacheDx11::GetRasterizerState(
    const D3D11_RASTERIZER_DESC &desc) {
  const DescKey<D3D11_RASTERIZER_DESC> key{desc};
  auto it = m_Rasterizer.find(key);
  if (it != m_Rasterizer.end()) return it->second.GetInterfacePtr();

  win::com::com_ptr<ID3D11RasterizerState> state;
  HRESULT hr;
  if (m_device3) {
    D3D11_RASTERIZER_DESC2 desc2;
    memset(&desc2, 0, sizeof(desc2));
    desc2.FillMode = desc.FillMode;
    desc2.CullMode = desc.CullMode;
    desc2.FrontCounterClockwise = desc.FrontCounterClockwise;
    desc2.DepthBias = desc.DepthBias;
    desc2.DepthBiasClamp = desc.DepthBiasClamp;
    desc2.SlopeScaledDepthBias = desc.SlopeScaledDepthBias;
    desc2.DepthClipEnable = desc.DepthClipEnable;
    desc2.ScissorEnable = desc.ScissorEnable;
    desc2.MultisampleEnable = desc.MultisampleEnable;
    desc2.AntialiasedLineEnable = desc.AntialiasedLineEnable;
    desc2.ForcedSampleCount = 0;
    desc2.ConservativeRaster = D3D11_CONSERVATIVE_RASTERIZATION_MODE_OFF;
    win::com::com_ptr<ID3D11RasterizerState2> state2;
    hr = m_device3->CreateRasterizerState2(&desc2, &state2);
    if (SUCCEEDED(hr)) state.Attach(state2.Detach(), false);
  } else {
    hr = m_device->CreateRasterizerState(&desc, &state);
  }
  if (FAILED(hr)) {
    Warning("ID3D11Device::CreateRasterizerState failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return nullptr;
  }
  SetDebugName(state, "Source Rasterizer State");
  return m_Rasterizer.emplace(key, state).first->second.GetInterfacePtr();
}

ID3D11SamplerState *CStateCacheDx11::GetSamplerState(
    const D3D11_SAMPLER_DESC &desc) {
  const DescKey<D3D11_SAMPLER_DESC> key{desc};
  auto it = m_Sampler.find(key);
  if (it != m_Sampler.end()) return it->second.GetInterfacePtr();

  win::com::com_ptr<ID3D11SamplerState> state;
  const HRESULT hr{m_device->CreateSamplerState(&desc, &state)};
  if (FAILED(hr)) {
    Warning("ID3D11Device::CreateSamplerState failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return nullptr;
  }
  SetDebugName(state, "Source Sampler State");
  return m_Sampler.emplace(key, state).first->second.GetInterfacePtr();
}

}  // namespace s1::shaderapidx11
