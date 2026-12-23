// Copyright Valve Corporation, All rights reserved.
//
// D3D11 state objects built from Direct3D 9 style state, cached by
// description.  D3D11 itself returns the same object for an identical
// description (up to 4096 unique objects per type), the cache only avoids
// the API call and the hashing in the runtime.  Per draw lookups go through
// the compact keys of pipeline_state_dx11.h, this cache is hit only when a
// key is seen first.
//
// Blend and rasterizer states are created with the D3D11.1 / D3D11.3 calls
// (CreateBlendState1, CreateRasterizerState2) when the device has them, with
// logic ops and conservative rasterization off: same rendering as the D3D11.0
// objects, ready for those features.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_STATE_CACHE_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_STATE_CACHE_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>

#include <cstring>
#include <unordered_map>

#include "locald3dtypes.h"
#include "windows/com_ptr.h"

namespace s1::shaderapidx11 {

// D3D9 -> D3D11 enum conversions.
D3D11_COMPARISON_FUNC ToD3D11(D3DCMPFUNC func);
D3D11_BLEND ToD3D11(D3DBLEND blend, bool bAlpha);
D3D11_BLEND_OP ToD3D11(D3DBLENDOP op);
D3D11_STENCIL_OP ToD3D11(D3DSTENCILOP op);
D3D11_TEXTURE_ADDRESS_MODE ToD3D11(D3DTEXTUREADDRESS address);
D3D11_FILL_MODE ToD3D11(D3DFILLMODE mode);
D3D11_PRIMITIVE_TOPOLOGY ToD3D11(D3DPRIMITIVETYPE type);
D3D11_FILTER ToD3D11Filter(D3DTEXTUREFILTERTYPE minFilter,
                           D3DTEXTUREFILTERTYPE magFilter,
                           D3DTEXTUREFILTERTYPE mipFilter, bool bAnisotropic,
                           bool bComparison);
// Index count of |primitiveCount| primitives.
UINT VertexCountForPrimitives(D3DPRIMITIVETYPE type, UINT primitiveCount);

class CStateCacheDx11 {
 public:
  CStateCacheDx11() = default;
  CStateCacheDx11(const CStateCacheDx11 &) = delete;
  CStateCacheDx11 &operator=(const CStateCacheDx11 &) = delete;

  void Init(ID3D11Device *device);
  void Shutdown();

  // |desc| must be zero initialized before filling, it is hashed as bytes.
  ID3D11BlendState *GetBlendState(const D3D11_BLEND_DESC &desc);
  ID3D11DepthStencilState *GetDepthStencilState(
      const D3D11_DEPTH_STENCIL_DESC &desc);
  ID3D11RasterizerState *GetRasterizerState(const D3D11_RASTERIZER_DESC &desc);
  ID3D11SamplerState *GetSamplerState(const D3D11_SAMPLER_DESC &desc);

  // Changes when the cached objects are released: pointers taken from the
  // cache before are dangling then.
  [[nodiscard]] unsigned Generation() const { return m_generation; }

  [[nodiscard]] size_t Count() const {
    return m_Blend.size() + m_DepthStencil.size() + m_Rasterizer.size() +
           m_Sampler.size();
  }

 private:
  template <typename T>
  struct DescKey {
    T desc;

    bool operator==(const DescKey &o) const {
      return std::memcmp(&desc, &o.desc, sizeof(T)) == 0;
    }
  };

  template <typename T>
  struct DescHash {
    size_t operator()(const DescKey<T> &k) const {
      // FNV-1a
      const auto *p = reinterpret_cast<const unsigned char *>(&k.desc);
      size_t h = 14695981039346656037ULL;
      for (size_t i = 0; i < sizeof(T); ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
      }
      return h;
    }
  };

  template <typename T, typename S>
  using Map = std::unordered_map<DescKey<T>, win::com::com_ptr<S>, DescHash<T>>;

  win::com::com_ptr<ID3D11Device> m_device;
  // D3D11.1 (CreateBlendState1) and D3D11.3 (CreateRasterizerState2).
  win::com::com_ptr<ID3D11Device1> m_device1;
  win::com::com_ptr<ID3D11Device3> m_device3;
  unsigned m_generation{1};
  Map<D3D11_BLEND_DESC, ID3D11BlendState> m_Blend;
  Map<D3D11_DEPTH_STENCIL_DESC, ID3D11DepthStencilState> m_DepthStencil;
  Map<D3D11_RASTERIZER_DESC, ID3D11RasterizerState> m_Rasterizer;
  Map<D3D11_SAMPLER_DESC, ID3D11SamplerState> m_Sampler;
};

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_STATE_CACHE_DX11_H_
