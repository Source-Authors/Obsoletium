// Copyright Valve Corporation, All rights reserved.
//
// Final pass that copies the engine back buffer (scene target) to the swap
// chain back buffer.  It replaces D3D9 hardware gamma ramps, which DXGI only
// supports in exclusive fullscreen, and encodes the image for SDR or HDR
// (scRGB) displays.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_PRESENT_PASS_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_PRESENT_PASS_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>

#include "windows/com_ptr.h"

namespace s1::shaderapidx11 {

// How scene target content is encoded for the display.
enum class PresentOutputMode : unsigned {
  // SDR display, display-referred scene.  Applies monitor gamma.
  kSdr = 0,
  // HDR display (scRGB), display-referred SDR scene at paper white.
  kHdrFromSdrScene = 1,
  // HDR display (scRGB), scene-linear HDR scene tonemapped to display peak.
  kHdrFromLinearScene = 2,
};

// Monitor gamma ramp settings, see IShaderDevice::SetHardwareGammaRamp.
struct PresentGammaRamp {
  float gamma{2.2f};
  float tv_range_min{16.0f};
  float tv_range_max{255.0f};
  float tv_exponent{2.5f};
  bool is_tv_enabled{false};
};

struct PresentPassParams {
  PresentOutputMode mode{PresentOutputMode::kSdr};
  PresentGammaRamp gamma_ramp;
  // Brightness of SDR white on HDR displays, in nits.
  float paper_white_nits{200.0f};
  // Display peak brightness, in nits.
  float peak_nits{1000.0f};
};

class CPresentPassDx11 {
 public:
  CPresentPassDx11() = default;
  ~CPresentPassDx11() = default;

  CPresentPassDx11(const CPresentPassDx11 &) = delete;
  CPresentPassDx11 &operator=(const CPresentPassDx11 &) = delete;

  // Creates shaders and states.  Shaders are compiled from embedded HLSL with
  // the inbox d3dcompiler_47.
  [[nodiscard]] bool Init(ID3D11Device *device);
  void Shutdown();

  [[nodiscard]] bool IsInitialized() const { return !!m_vertex_shader; }

  // Draws |scene| into |target| covering |width| x |height|.  Changes device
  // context state: caller must invalidate its state cache afterwards.
  void Draw(ID3D11DeviceContext *context, ID3D11ShaderResourceView *scene,
            ID3D11RenderTargetView *target, unsigned width, unsigned height,
            const PresentPassParams &params);

 private:
  struct alignas(16) Constants {
    float gamma_params[4];
    float output_params[4];
    float viewport_params[4];
  };
  static_assert(sizeof(Constants) % 16 == 0);

  void UpdateConstants(ID3D11DeviceContext *context, unsigned width,
                       unsigned height, const PresentPassParams &params);

  win::com::com_ptr<ID3D11VertexShader> m_vertex_shader;
  win::com::com_ptr<ID3D11PixelShader> m_pixel_shader;
  win::com::com_ptr<ID3D11Buffer> m_constants;
  win::com::com_ptr<ID3D11SamplerState> m_sampler;
  win::com::com_ptr<ID3D11RasterizerState> m_rasterizer;
  win::com::com_ptr<ID3D11BlendState> m_blend;
  win::com::com_ptr<ID3D11DepthStencilState> m_depth_stencil;

  Constants m_last_constants{};
  bool m_has_constants{false};
};

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_PRESENT_PASS_DX11_H_
