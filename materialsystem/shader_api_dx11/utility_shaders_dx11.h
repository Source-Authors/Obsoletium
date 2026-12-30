// Copyright Valve Corporation, All rights reserved.
//
// Internal draws the D3D9 shader API got from the D3D9 runtime:
// * Clear of part of a render target depth / stencil (D3D9 Clear obeys the
//   viewport, D3D11 ClearDepthStencilView clears everything).  Partial color
//   clears use ID3D11DeviceContext1::ClearView.
// * StretchRect between surfaces of different size or format.
// * dimhotepus: Resolve of multisampled float render targets weighted by
//   brightness (float HDR's scene drawn with anti-aliasing).

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_UTILITY_SHADERS_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_UTILITY_SHADERS_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>

#include "windows/com_ptr.h"

namespace s1::shaderapidx11 {

class CUtilityShadersDx11 {
 public:
  CUtilityShadersDx11() = default;
  CUtilityShadersDx11(const CUtilityShadersDx11 &) = delete;
  CUtilityShadersDx11 &operator=(const CUtilityShadersDx11 &) = delete;

  [[nodiscard]] bool Init(ID3D11Device *device);
  void Shutdown();

  // Clears |rect| of the bound render targets.  Changes device context
  // state: the caller must invalidate its state cache afterwards.
  void ClearRect(ID3D11DeviceContext *context, ID3D11RenderTargetView *rtv,
                 ID3D11DepthStencilView *dsv, const D3D11_RECT &rect,
                 UINT targetWidth, UINT targetHeight, bool bClearColor,
                 const float color[4], bool bClearDepth, float depth,
                 bool bClearStencil, UINT8 stencil);

  // Draws |srcRect| of |src| (width x height) into |dstRect| of |dst|.
  // Changes device context state like ClearRect.
  void Blit(ID3D11DeviceContext *context, ID3D11ShaderResourceView *src,
            UINT srcWidth, UINT srcHeight, const D3D11_RECT &srcRect,
            ID3D11RenderTargetView *dst, UINT dstWidth, UINT dstHeight,
            const D3D11_RECT &dstRect, bool bLinear);

  // dimhotepus: Resolves the multisampled |src| (Texture2DMS view) into |dst|
  // of the same size (width x height), each sample weighted by
  // 1 / (1 + its brightest channel), see ps_resolve_weighted.  Changes device
  // context state like ClearRect.
  void ResolveWeighted(ID3D11DeviceContext *context,
                       ID3D11ShaderResourceView *src,
                       ID3D11RenderTargetView *dst, UINT width, UINT height);
  // False when its shader failed to compile: ResolveSubresource then.
  [[nodiscard]] bool CanResolveWeighted() const {
    return m_resolve_weighted_pixel_shader.GetInterfacePtr() != nullptr;
  }

 private:
  struct alignas(16) Constants {
    // xy = position scale, zw = position offset (NDC).
    float position[4];
    // xy = uv scale, zw = uv offset.
    float uv[4];
    float color[4];
    // x = depth.
    float depth[4];
  };

  void UpdateConstants(ID3D11DeviceContext *context, const Constants &c);

  win::com::com_ptr<ID3D11VertexShader> m_vertex_shader;
  win::com::com_ptr<ID3D11PixelShader> m_clear_pixel_shader;
  win::com::com_ptr<ID3D11PixelShader> m_blit_pixel_shader;
  win::com::com_ptr<ID3D11PixelShader> m_resolve_weighted_pixel_shader;
  win::com::com_ptr<ID3D11Buffer> m_constants;
  win::com::com_ptr<ID3D11SamplerState> m_point_sampler;
  win::com::com_ptr<ID3D11SamplerState> m_linear_sampler;
  win::com::com_ptr<ID3D11RasterizerState> m_rasterizer;
  // [color write]
  win::com::com_ptr<ID3D11BlendState> m_blend[2];
  // [depth][stencil]
  win::com::com_ptr<ID3D11DepthStencilState> m_depth_stencil[2][2];
};

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_UTILITY_SHADERS_DX11_H_
