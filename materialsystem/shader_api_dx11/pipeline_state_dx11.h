// Copyright Valve Corporation, All rights reserved.
//
// D3D11 pipeline state (blend, depth stencil, rasterizer, sampler) from
// Direct3D 9 style state, see CShaderAPIDx11::CommitPipelineState.
//
// Each state has
// * inputs: the D3D9 style values the description depends on, gathered at
//   draw from the snapshot, the snapshot overrides and the dynamic state;
// * a compact key packed from the inputs: equal keys give equal
//   descriptions (unit tested), so the key is what is cached and compared
//   per draw instead of building and hashing the description;
// * the description builder, used only when a key is seen first and for
//   validation (-dx11_state_validate).

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_PIPELINE_STATE_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_PIPELINE_STATE_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>

#include <cstdint>
#include <cstring>
#include <unordered_map>

#include "locald3dtypes.h"

namespace s1::shaderapidx11 {

// 128 bit state key.
struct StateKey {
  uint64_t a{0};
  uint64_t b{0};

  bool operator==(const StateKey &o) const { return a == o.a && b == o.b; }
  bool operator!=(const StateKey &o) const { return !(*this == o); }
};

struct StateKeyHash {
  size_t operator()(const StateKey &k) const {
    // Mix of two 64 bit halves (splitmix64 finalizer).
    uint64_t h = k.a ^ (k.b * 0x9E3779B97F4A7C15ULL);
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBULL;
    h ^= h >> 31;
    return static_cast<size_t>(h);
  }
};

//-----------------------------------------------------------------------------
// Blend
//-----------------------------------------------------------------------------
struct BlendInputs {
  bool m_bEnable;
  // D3DBLEND_BOTH* already split into source and destination.
  D3DBLEND m_Src;
  D3DBLEND m_Dest;
  D3DBLENDOP m_Op;
  bool m_bSeparateAlpha;
  D3DBLEND m_SrcAlpha;
  D3DBLEND m_DestAlpha;
  D3DBLENDOP m_OpAlpha;
  // D3DCOLORWRITEENABLE bits (same as D3D11_COLOR_WRITE_ENABLE), after the
  // color / alpha write overrides.
  uint8_t m_WriteMask;
  bool m_bAlphaToCoverage;
};

// |src| / |dest|: snapshot blend factors, D3DBLEND_BOTH* are split here.
void SetBlendFactors(BlendInputs &in, D3DBLEND src, D3DBLEND dest);
// Applies the color / alpha write overrides to snapshot write mask.
uint8_t ColorWriteMask(DWORD snapshot_mask, bool override_alpha,
                       bool alpha_value, bool override_color,
                       bool color_value);

StateKey MakeBlendKey(const BlendInputs &in);
D3D11_BLEND_DESC BuildBlendDesc(const BlendInputs &in);

//-----------------------------------------------------------------------------
// Depth stencil
//-----------------------------------------------------------------------------
struct DepthStencilInputs {
  bool m_bDepthEnable;
  bool m_bDepthWrite;
  D3DCMPFUNC m_DepthFunc;

  bool m_bStencilEnable;
  D3DSTENCILOP m_StencilFailOp;
  D3DSTENCILOP m_StencilDepthFailOp;
  D3DSTENCILOP m_StencilPassOp;
  D3DCMPFUNC m_StencilFunc;
  uint32_t m_nStencilTestMask;
  uint32_t m_nStencilWriteMask;
};

StateKey MakeDepthStencilKey(const DepthStencilInputs &in);
D3D11_DEPTH_STENCIL_DESC BuildDepthStencilDesc(const DepthStencilInputs &in);

//-----------------------------------------------------------------------------
// Rasterizer
//-----------------------------------------------------------------------------
struct RasterizerInputs {
  D3DFILLMODE m_FillMode;
  D3DCULL m_CullMode;
  // D3D9 depth bias: a fraction of the depth range.
  float m_flDepthBias;
  float m_flSlopeScaleDepthBias;
  bool m_bScissorEnable;
  bool m_bMultisample;
};

StateKey MakeRasterizerKey(const RasterizerInputs &in);
D3D11_RASTERIZER_DESC BuildRasterizerDesc(const RasterizerInputs &in);

//-----------------------------------------------------------------------------
// Samplers
//-----------------------------------------------------------------------------
struct SamplerInputs {
  D3DTEXTUREFILTERTYPE m_MinFilter;
  D3DTEXTUREFILTERTYPE m_MagFilter;
  D3DTEXTUREFILTERTYPE m_MipFilter;
  D3DTEXTUREADDRESS m_UTexWrap;
  D3DTEXTUREADDRESS m_VTexWrap;
  D3DTEXTUREADDRESS m_WTexWrap;
  float m_LodBias;
  int m_FinestMipmapLevel;
  // Texture has more than one mip level.
  bool m_bMipmapped;
  int m_nAnisotropy;
  // The shader samples with SampleCmp (shadow depth textures).
  bool m_bComparison;
  // mat_mipmaptextures / mat_filtertextures.
  bool m_bConfigMipMapTextures;
  bool m_bConfigFilterTextures;
};

StateKey MakeSamplerKey(const SamplerInputs &in);
D3D11_SAMPLER_DESC BuildSamplerDesc(const SamplerInputs &in);

struct VertexSamplerInputs {
  D3DTEXTUREFILTERTYPE m_MinFilter;
  D3DTEXTUREFILTERTYPE m_MagFilter;
  D3DTEXTUREFILTERTYPE m_MipFilter;
  D3DTEXTUREADDRESS m_UTexWrap;
  D3DTEXTUREADDRESS m_VTexWrap;
};

StateKey MakeVertexSamplerKey(const VertexSamplerInputs &in);
D3D11_SAMPLER_DESC BuildVertexSamplerDesc(const VertexSamplerInputs &in);

// Sampler for a declared sampler without a texture to take its state from.
D3D11_SAMPLER_DESC BuildDefaultSamplerDesc(bool comparison);

//-----------------------------------------------------------------------------
// Key -> state object memo of one state type.  The last key is compared
// first (most draws), then a map of every key seen.  Pointers are owned by
// CStateCacheDx11: Clear() when it is cleared.
//-----------------------------------------------------------------------------
template <typename S>
class CStateMemo {
 public:
  // Returns true and the state when |key| is known.
  bool Find(const StateKey &key, S *&state) {
    if (m_bLastValid && key == m_LastKey) {
      ++m_nLastHits;
      state = m_pLast;
      return true;
    }
    auto it = m_Map.find(key);
    if (it == m_Map.end()) return false;
    ++m_nMapHits;
    Remember(key, it->second);
    state = it->second;
    return true;
  }

  void Add(const StateKey &key, S *state) {
    ++m_nMisses;
    // Failed creations are not remembered: retried next time.
    if (state) m_Map.emplace(key, state);
    Remember(key, state);
  }

  void Clear() {
    m_Map.clear();
    m_bLastValid = false;
    m_pLast = nullptr;
  }

  void ResetStats() { m_nLastHits = m_nMapHits = m_nMisses = 0; }

  unsigned m_nLastHits{0};
  unsigned m_nMapHits{0};
  unsigned m_nMisses{0};

 private:
  void Remember(const StateKey &key, S *state) {
    m_LastKey = key;
    m_pLast = state;
    m_bLastValid = state != nullptr;
  }

  std::unordered_map<StateKey, S *, StateKeyHash> m_Map;
  StateKey m_LastKey;
  S *m_pLast{nullptr};
  bool m_bLastValid{false};
};

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_PIPELINE_STATE_DX11_H_
