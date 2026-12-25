// Copyright Valve Corporation, All rights reserved.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_DEVICE_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_DEVICE_DX11_H_

#include "tier1/utlvector.h"
#include "tier1/utlrbtree.h"
#include "tier1/utllinkedlist.h"
#include "tier1/utlstring.h"

#include "shaderdevicebase.h"

#define NOMINMAX
#include <atomic>
#include <string_view>
#include <vector>
#include <d3d11_4.h>
#include <d3d11shader.h>
#include <dxgi1_6.h>
#include "windows/com_ptr.h"

#include "present_pass_dx11.h"

namespace s1::shaderapidx11 {

// The device is gone and has to be recreated: removed, reset or hung.
[[nodiscard]] constexpr bool IsDeviceRemovedError(HRESULT hr) noexcept {
  return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
         hr == DXGI_ERROR_DEVICE_HUNG;
}

// Shader device manager on DirectX 11 hardware.
class CShaderDeviceMgrDx11 final : public CShaderDeviceMgrBase {
  using BaseClass = CShaderDeviceMgrBase;

 public:
  CShaderDeviceMgrDx11();
  ~CShaderDeviceMgrDx11();

  // Methods of IAppSystem
  bool Connect(CreateInterfaceFn factory) override;
  void Disconnect() override;
  InitReturnVal_t Init() override;
  void Shutdown() override;

  // Methods of IShaderDeviceMgr
  unsigned GetAdapterCount() const override;
  void GetAdapterInfo(unsigned adapter_no,
                      MaterialAdapterInfo_t &info) const override;
  unsigned GetModeCount(unsigned adapter_no) const override;
  void GetModeInfo(ShaderDisplayMode_t *info, unsigned adapter_no,
                   unsigned mode_no) const override;
  void GetCurrentModeInfo(ShaderDisplayMode_t *info,
                          unsigned adapter_no) const override;
  bool SetAdapter(unsigned adapter_no, int flags) override;

  CreateInterfaceFn SetMode(void *hwnd, unsigned adapter_no,
                            const ShaderDeviceInfo_t &mode);

  // Describes the renderer.
  void GetRendererInfo(RendererInfo_t &info) const override;

 private:
  // Initialize adapter information
  bool InitGpuInfo();

  // Determines hardware caps from D3D
  bool ComputeCapsFromD3D(HardwareCaps_t *caps, IDXGIAdapter4 *adapter,
                          IDXGIOutput6 *output);

  // Returns the amount of video memory in bytes for a particular adapter
  size_t GetVidMemBytes(unsigned adapter_no) const;

  // Returns the appropriate adapter output to use
  win::com::com_ptr<IDXGIOutput6> GetAdapterOutput(unsigned adapter_no) const;

  // Returns the adapter interface for a particular adapter
  win::com::com_ptr<IDXGIAdapter4> GetAdapter(unsigned adapter_no) const;

  // Recreates DXGI factory when it is stale (adapters or outputs changed,
  // e.g. HDR toggled in Windows display settings).
  void RefreshDxgiFactoryIfStale();

  // Device recreation after removal: index of the adapter with |luid| (the
  // adapter list is enumerated again when it changed), else the default
  // adapter 0.  UINT_MAX when there is no adapter at all.
  [[nodiscard]] unsigned FindAdapterForRecovery(const LUID &luid);

  // Used to enumerate adapters, attach to windows
  win::com::com_ptr<IDXGIFactory6> m_dxgi_factory;

  // Display modes of the output GetModeCount listed last: the engine asks
  // GetModeCount, then GetModeInfo for each mode, every time the video options
  // open (the list follows the window's monitor).  Without the cache every
  // GetModeInfo enumerated outputs and the whole mode list again.
  void CacheModes(unsigned adapter_no) const;
  // dimhotepus: Display modes of |output| in the adapter format into |modes|
  // (empty on failure), shared by CacheModes and GetCurrentModeInfo.
  [[nodiscard]] static HRESULT ListDisplayModes(
      IDXGIOutput6 *output, std::vector<DXGI_MODE_DESC1> &modes);
  // dimhotepus: Exact rate and format of the |info| current mode (from Windows
  // display settings) from the |output| mode list, see GetCurrentModeInfo.
  static void MatchCurrentModeRate(IDXGIOutput6 *output,
                                   DXGI_MODE_ROTATION rotation,
                                   ShaderDisplayMode_t *info);
  mutable std::vector<DXGI_MODE_DESC1> m_cached_modes;
  mutable unsigned m_cached_modes_adapter{UINT_MAX};

  bool m_use_dx_level_from_command_line : 1;

  friend class CShaderDeviceDx11;

  // Enum adapters in order for xGPU to iGPU.
  constexpr inline static DXGI_GPU_PREFERENCE KDxgiGpuPreference{
      DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE};
  // Desired resource data format.
  constexpr inline static DXGI_FORMAT kDxgiAdapterResourceFormat{
      DXGI_FORMAT_B8G8R8A8_UNORM};
  // desired scanline order and/or scaling.
  constexpr inline static UINT kDxgiAdapterEnumFlags{
      DXGI_ENUM_MODES_INTERLACED};
};

// Shader device on DirectX 11 hardware.
class CShaderDeviceDx11 final : public CShaderDeviceBase {
 public:
  CShaderDeviceDx11();
  ~CShaderDeviceDx11();

 public:
  // Methods of IShaderDevice
  bool IsUsingGraphics() const override;
  unsigned GetCurrentAdapter() const override;
  // Window the swap chain presents to, nullptr before the device exists.
  [[nodiscard]] void *GetDeviceWindow() const { return m_hWnd; }
  // Feature level of the device, meaningful only when IsUsingGraphics().
  [[nodiscard]] D3D_FEATURE_LEVEL GetFeatureLevel() const {
    return m_d3d_feature_level;
  }
  ImageFormat GetBackBufferFormat() const override;
  void GetBackBufferDimensions(int &width, int &height) const override;
  void SpewDriverInfo() const override;
  void Present() override;
  IShaderBuffer *CompileShader(const char *pProgram, size_t nBufLen,
                               const char *pShaderVersion) override;
  VertexShaderHandle_t CreateVertexShader(IShaderBuffer *pShader) override;
  void DestroyVertexShader(VertexShaderHandle_t hShader) override;
  GeometryShaderHandle_t CreateGeometryShader(
      IShaderBuffer *pShaderBuffer) override;
  void DestroyGeometryShader(GeometryShaderHandle_t hShader) override;
  PixelShaderHandle_t CreatePixelShader(IShaderBuffer *pShaderBuffer) override;
  void DestroyPixelShader(PixelShaderHandle_t hShader) override;
  void ReleaseResources() override;
  void ReacquireResources() override;
  IMesh *CreateStaticMesh(VertexFormat_t format,
                          const char *pTextureBudgetGroup,
                          IMaterial *pMaterial) override;
  void DestroyStaticMesh(IMesh *mesh) override;
  IVertexBuffer *CreateVertexBuffer(ShaderBufferType_t type, VertexFormat_t fmt,
                                    int nVertexCount,
                                    const char *pTextureBudgetGroup) override;
  void DestroyVertexBuffer(IVertexBuffer *pVertexBuffer) override;
  IIndexBuffer *CreateIndexBuffer(ShaderBufferType_t type,
                                  MaterialIndexFormat_t fmt, int nIndexCount,
                                  const char *pTextureBudgetGroup) override;
  void DestroyIndexBuffer(IIndexBuffer *pIndexBuffer) override;
  IVertexBuffer *GetDynamicVertexBuffer(int nStreamID,
                                        VertexFormat_t vertexFormat,
                                        bool bBuffered = true) override;
  IIndexBuffer *GetDynamicIndexBuffer(MaterialIndexFormat_t fmt,
                                      bool bBuffered = true) override;
  void SetHardwareGammaRamp(float fGamma, float fGammaTVRangeMin,
                            float fGammaTVRangeMax, float fGammaTVExponent,
                            bool bTVEnabled) override;

  // A special path used to tick the front buffer while loading on the 360
  void EnableNonInteractiveMode(MaterialNonInteractiveMode_t,
                                ShaderNonInteractiveInfo_t *) override {}
  void RefreshFrontBufferNonInteractive() override {}
  // Main thread, between frames: recovers from device removal
  // (SHADER_THREAD_DEVICE_LOST).
  void HandleThreadEvent(uint32 thread_event) override;

  const char *GetDisplayDeviceName() override;

  HullShaderHandle_t CreateHullShader(IShaderBuffer *pShaderBuffer) override;
  void DestroyHullShader(HullShaderHandle_t hShader) override;
  DomainShaderHandle_t CreateDomainShader(
      IShaderBuffer *pShaderBuffer) override;
  void DestroyDomainShader(DomainShaderHandle_t hShader) override;
  ComputeShaderHandle_t CreateComputeShader(
      IShaderBuffer *pShaderBuffer) override;
  void DestroyComputeShader(ComputeShaderHandle_t hShader) override;

 public:
  // Methods of CShaderDeviceBase
  bool InitDevice(void *hwnd, unsigned nAdapter,
                  const ShaderDeviceInfo_t &mode) override;
  void ShutdownDevice() override;
  bool IsDeactivated() const override {
    return m_is_device_removed.load(std::memory_order_acquire);
  }
  bool IsAAEnabled() const override { return m_scene_samples.Count > 1; }
  int StencilBufferBits() const override { return 8; }
  bool DetermineHardwareCaps();

  // Changes swap chain / scene targets for a new mode on the same device and
  // window, keeping all other resources.  Returns false if the device must be
  // recreated instead.
  [[nodiscard]] bool ReconfigureMode(void *hwnd, const ShaderDeviceInfo_t &mode);

  // Queues a video mode change, applied at the end of the next Present.
  void QueueVideoModeChange(const ShaderDeviceInfo_t &mode);

  // Called at frame start: waits for swap chain frame latency, restores
  // exclusive fullscreen after Alt+Tab and follows display HDR changes.
  void BeginFrame();

  // A D3D call returned DXGI_ERROR_DEVICE_REMOVED / RESET / HUNG (any
  // thread): rendering stops and the device is recreated on the main thread
  // at the end of the frame.
  void NotifyDeviceRemoved(HRESULT hr) { HandleDeviceRemoved(hr, false); }
  // mat_dx11_simulate_device_removed: same path without a real removal.
  void SimulateDeviceRemoved() {
    HandleDeviceRemoved(DXGI_ERROR_DEVICE_REMOVED, true);
  }

  // Replaces the device (same window) on |adapter_no|, or on the adapter of
  // the current device when |is_same_adapter|.  Call between
  // ReleaseResources and ReacquireResources: the shader API keeps its
  // snapshots, shader handles and static buffers.
  [[nodiscard]] bool RecreateDevice(void *hwnd, unsigned adapter_no,
                                    const ShaderDeviceInfo_t &mode,
                                    bool is_same_adapter);

  // Binds scene color (UNORM or sRGB view) + depth as render targets.
  void BindSceneRenderTargets(bool is_srgb_write = false);

  // Other public methods
  ID3D11VertexShader *GetVertexShader(VertexShaderHandle_t hShader) const;
  ID3D11GeometryShader *GetGeometryShader(GeometryShaderHandle_t hShader) const;
  ID3D11PixelShader *GetPixelShader(PixelShaderHandle_t hShader) const;
  ID3D11HullShader *GetHullShader(HullShaderHandle_t hShader) const;
  ID3D11DomainShader *GetDomainShader(DomainShaderHandle_t hShader) const;
  ID3D11ComputeShader *GetComputeShader(ComputeShaderHandle_t hShader) const;
  ID3D11InputLayout *GetInputLayout(VertexShaderHandle_t hShader,
                                    VertexFormat_t format);

  inline win::com::com_ptr<ID3D11Device5> D3D11Device() {
    return m_d3d11_device;
  }

  inline win::com::com_ptr<ID3D11DeviceContext4> D3D11DeviceContext() {
    return m_d3d11_immediate_context;
  }

  // Non owning accessors for hot paths (no AddRef / Release).  Valid while
  // the device exists.
  [[nodiscard]] ID3D11Device5 *Device() const {
    return m_d3d11_device.GetInterfacePtr();
  }
  [[nodiscard]] ID3D11DeviceContext4 *Context() const {
    return m_d3d11_immediate_context.GetInterfacePtr();
  }

  // Scene (engine back buffer) color view.  Engine renders here, Present
  // copies it to the swap chain.
  inline ID3D11RenderTargetView *D3D11RenderTargetView(
      bool is_srgb = false) const {
    return is_srgb ? m_scene_rtv_srgb.GetInterfacePtr()
                   : m_scene_rtv.GetInterfacePtr();
  }

  // Scene depth stencil view.
  inline ID3D11DepthStencilView *D3D11DepthStencilView() const {
    return m_scene_dsv.GetInterfacePtr();
  }

  // Scene color texture (multisampled when AA is enabled).
  inline ID3D11Texture2D *SceneColorTexture() const {
    return m_scene_color.GetInterfacePtr();
  }

  // Scene target size and sample count.
  [[nodiscard]] unsigned SceneWidth() const { return m_scene_width; }
  [[nodiscard]] unsigned SceneHeight() const { return m_scene_height; }
  [[nodiscard]] UINT SceneSampleCount() const { return m_scene_samples.Count; }
  [[nodiscard]] UINT SceneSampleQuality() const {
    return m_scene_samples.Quality;
  }
  // Scene color format (UNORM view).
  [[nodiscard]] static constexpr DXGI_FORMAT SceneColorFormat() {
    return DXGI_FORMAT_B8G8R8A8_UNORM;
  }

  [[nodiscard]] bool IsHdrOutputActive() const {
    return m_swap_chain_color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  }

  [[nodiscard]] bool IsExclusiveFullscreen() const {
    return !m_mode.m_bWindowed;
  }

  void SetAdapterAndDriver(unsigned adapter_no, D3D_DRIVER_TYPE driver_type) {
    m_dxgi_adapter_index = adapter_no;
    m_d3d_driver_type = driver_type;
  }

 private:
  struct InputLayout_t {
    s1::win::com::com_ptr<ID3D11InputLayout> m_pInputLayout;
    VertexFormat_t m_VertexFormat;
  };

  using InputLayoutDict_t = CUtlRBTree<InputLayout_t, unsigned short>;

  static bool InputLayoutLessFunc(const InputLayout_t &lhs,
                                  const InputLayout_t &rhs) {
    return lhs.m_VertexFormat < rhs.m_VertexFormat;
  }

  template <typename TShader>
  struct BaseShader_t {
    using interface_concept = s1::win::com::com_interface_concept<TShader>;

    s1::win::com::com_ptr<TShader> m_pShader;
    s1::win::com::com_ptr<ID3D11ShaderReflection> m_pInfo;
  };

  struct VertexShader_t : public BaseShader_t<ID3D11VertexShader> {
    unsigned char *m_pByteCode;
    size_t m_nByteCodeLen;
    InputLayoutDict_t m_InputLayouts;

    VertexShader_t()
        : m_pByteCode{nullptr},
          m_nByteCodeLen{0},
          m_InputLayouts(0, 0, InputLayoutLessFunc) {}
  };

  struct GeometryShader_t : public BaseShader_t<ID3D11GeometryShader> {};

  struct PixelShader_t : public BaseShader_t<ID3D11PixelShader> {};

  struct HullShader_t : public BaseShader_t<ID3D11HullShader> {};

  struct DomainShader_t : public BaseShader_t<ID3D11DomainShader> {};

  struct ComputeShader_t : public BaseShader_t<ID3D11ComputeShader> {};

  using VertexShaderIndex_t = CUtlFixedLinkedList<VertexShader_t>::IndexType_t;
  using GeometryShaderIndex_t =
      CUtlFixedLinkedList<GeometryShader_t>::IndexType_t;
  using PixelShaderIndex_t = CUtlFixedLinkedList<PixelShader_t>::IndexType_t;
  using HullShaderIndex_t = CUtlFixedLinkedList<HullShader_t>::IndexType_t;
  using DomainShaderIndex_t = CUtlFixedLinkedList<DomainShader_t>::IndexType_t;
  using ComputeShaderIndex_t =
      CUtlFixedLinkedList<ComputeShader_t>::IndexType_t;

  void ReleaseInputLayouts(VertexShaderIndex_t nIndex);

  // Swap chain.
  [[nodiscard]] bool CreateSwapChain(HWND hwnd);
  void DestroySwapChain();
  [[nodiscard]] bool ResizeSwapChain(unsigned width, unsigned height,
                                     DXGI_FORMAT format);
  [[nodiscard]] bool CreateSwapChainViews();
  [[nodiscard]] bool ApplyFullscreenState();
  // Sets maximum frame latency: on the swap chain when it has a frame latency
  // waitable object, else on the device.
  [[nodiscard]] bool ApplyFrameLatency(UINT frame_latency);
  // Resizes swap chain buffers when they differ from GetSwapChainSize: the
  // mode size in fullscreen, the client size in windowed mode.
  void EnsureSwapChainSize();
  // mat_modechange_spew line for a mode change step.
  void SpewModeChange(const char *step) const;
  // Exclusive fullscreen failed for good: the window covers its monitor, the
  // mode sized buffers are stretched to it.
  void CoverMonitorWithWindow();
  // Restores the window BeginFrame minimized on focus loss once it is in front
  // again.
  void RestoreWindowMinimizedOnFocusLoss();
  void GetSwapChainSize(unsigned &width, unsigned &height) const;

  // Scene targets (engine back buffer).
  [[nodiscard]] bool CreateSceneTargets(unsigned width, unsigned height);
  void DestroySceneTargets();
  [[nodiscard]] DXGI_SAMPLE_DESC ChooseSampleDesc() const;

  // HDR output.
  [[nodiscard]] bool UpdateOutputColorSpace(bool should_force);
  [[nodiscard]] win::com::com_ptr<IDXGIOutput6> FindWindowOutput() const;
  [[nodiscard]] PresentPassParams GetPresentPassParams() const;

  // Device removal.
  void RegisterDeviceRemovedEvent();
  void UnregisterDeviceRemovedEvent();
  // |hr| is the failing call result.  |is_simulated| for
  // mat_dx11_simulate_device_removed.
  void HandleDeviceRemoved(HRESULT hr, bool is_simulated);
  void RecoverFromDeviceRemoved();
  // ShutdownDevice, optionally keeping shader manager lookups (handles) for
  // RecreateDevice.
  void DestroyDevice(bool keep_shader_lookups);
  // Releases shaders created through IShaderDevice::Create*Shader.  Returns
  // how many there were: they have no byte code to be created again.
  int ReleaseDeviceShaders();

  void ApplyPendingVideoModeChange();

  win::com::com_ptr<IDXGIOutput6> m_dxgi_output;
  win::com::com_ptr<ID3D11Device5> m_d3d11_device;
  win::com::com_ptr<ID3D11DeviceContext4> m_d3d11_immediate_context;
  win::com::com_ptr<IDXGISwapChain4> m_dxgi_swap_chain;
  win::com::com_ptr<ID3D11RenderTargetView> m_swap_chain_rtv;

  // Scene targets.
  win::com::com_ptr<ID3D11Texture2D> m_scene_color;
  win::com::com_ptr<ID3D11RenderTargetView> m_scene_rtv;
  win::com::com_ptr<ID3D11RenderTargetView> m_scene_rtv_srgb;
  // Single sample copy of scene color for Present when AA is enabled.
  win::com::com_ptr<ID3D11Texture2D> m_scene_resolved;
  win::com::com_ptr<ID3D11ShaderResourceView> m_scene_present_srv;
  win::com::com_ptr<ID3D11Texture2D> m_scene_depth;
  win::com::com_ptr<ID3D11DepthStencilView> m_scene_dsv;
  unsigned m_scene_width;
  unsigned m_scene_height;
  DXGI_SAMPLE_DESC m_scene_samples;

  CPresentPassDx11 m_present_pass;
  PresentGammaRamp m_gamma_ramp;

  // Current and pending modes.
  ShaderDeviceInfo_t m_mode;
  ShaderDeviceInfo_t m_pending_mode;
  bool m_has_pending_mode;

  // Swap chain.
  HANDLE m_frame_latency_waitable;
  UINT m_frame_latency;
  // False after a failure to enter exclusive fullscreen that retrying won't
  // fix (BeginFrame retries only transient ones).  Reset per mode change.
  bool m_is_fullscreen_retry_allowed{true};
  // Display mode last given to DXGI with ResizeTarget in exclusive
  // fullscreen, 0 when not exclusive.
  UINT m_fullscreen_target_width{0};
  UINT m_fullscreen_target_height{0};
  DXGI_RATIONAL m_fullscreen_target_refresh{0, 0};
  // Buffer size EnsureSwapChainSize failed to resize to, not retried every
  // frame (0 none).
  UINT m_failed_resize_width{0};
  UINT m_failed_resize_height{0};
  UINT m_swap_chain_flags;
  DXGI_FORMAT m_swap_chain_format;
  DXGI_COLOR_SPACE_TYPE m_swap_chain_color_space;
  // Monitor swap chain was last checked for HDR on.
  HMONITOR m_output_monitor;
  // Display peak luminance, nits.
  float m_display_peak_nits;
  // Last applied mat_hdr_output.
  int m_hdr_output_setting;
  bool m_is_tearing_supported;
  // Swap chain is in exclusive fullscreen now.
  bool m_is_fullscreen;
  // BeginFrame minimized the window when another app took the focus, and the
  // window has not been in front since.  Only BeginFrame uses it: on the main
  // thread during a map load, else on the render thread, never both at once.
  bool m_is_window_minimized_on_focus_loss{false};

  // Device removal.
  HANDLE m_device_removed_event;
  DWORD m_device_removed_cookie;
  std::atomic_bool m_is_device_removed;
  // Removal reason, for messages.
  HRESULT m_device_removed_reason{S_OK};
  // mat_dx11_simulate_device_removed: not counted for the recovery limit.
  bool m_is_device_removal_simulated{false};
  // RecoverFromDeviceRemoved is running (main thread).
  bool m_is_recovering{false};
  // Adapter of the device, to find it again after removal.
  LUID m_adapter_luid{};
  // Times of the last recoveries, to give up on a driver that keeps failing.
  static constexpr int kMaxDeviceRecoveries{3};
  static constexpr double kDeviceRecoveryWindowSeconds{60.0};
  double m_device_recovery_times[kMaxDeviceRecoveries]{};
  int m_next_device_recovery{0};

  int m_release_resources_refcount;

  CUtlFixedLinkedList<VertexShader_t> m_VertexShaderDict;
  CUtlFixedLinkedList<GeometryShader_t> m_GeometryShaderDict;
  CUtlFixedLinkedList<PixelShader_t> m_PixelShaderDict;
  CUtlFixedLinkedList<HullShader_t> m_HullShaderDict;
  CUtlFixedLinkedList<DomainShader_t> m_DomainShaderDict;
  CUtlFixedLinkedList<ComputeShader_t> m_ComputeShaderDict;

  // Current display device name.
  CUtlString m_display_device_name;

  // Current display adapter index.
  UINT m_dxgi_adapter_index;
  // DirectX driver type.
  D3D_DRIVER_TYPE m_d3d_driver_type;
  // Feature level supported by the DirectX 11 device.
  D3D_FEATURE_LEVEL m_d3d_feature_level;

  // Rendering is occluded by another window.
  bool m_is_rendering_occluded;
};

// Inline methods of CShaderDeviceDx11
inline ID3D11VertexShader *CShaderDeviceDx11::GetVertexShader(
    VertexShaderHandle_t hShader) const {
  if (hShader != VERTEX_SHADER_HANDLE_INVALID)
    return m_VertexShaderDict[(VertexShaderIndex_t)hShader].m_pShader;
  return NULL;
}

inline ID3D11GeometryShader *CShaderDeviceDx11::GetGeometryShader(
    GeometryShaderHandle_t hShader) const {
  if (hShader != GEOMETRY_SHADER_HANDLE_INVALID)
    return m_GeometryShaderDict[(GeometryShaderIndex_t)hShader].m_pShader;
  return NULL;
}

inline ID3D11PixelShader *CShaderDeviceDx11::GetPixelShader(
    PixelShaderHandle_t hShader) const {
  if (hShader != PIXEL_SHADER_HANDLE_INVALID)
    return m_PixelShaderDict[(PixelShaderIndex_t)hShader].m_pShader;
  return NULL;
}

inline ID3D11HullShader *CShaderDeviceDx11::GetHullShader(
    HullShaderHandle_t hShader) const {
  if (hShader != HULL_SHADER_HANDLE_INVALID)
    return m_HullShaderDict[(HullShaderIndex_t)hShader].m_pShader;
  return NULL;
}

inline ID3D11DomainShader *CShaderDeviceDx11::GetDomainShader(
    DomainShaderHandle_t hShader) const {
  if (hShader != DOMAIN_SHADER_HANDLE_INVALID)
    return m_DomainShaderDict[(DomainShaderIndex_t)hShader].m_pShader;
  return NULL;
}

inline ID3D11ComputeShader *CShaderDeviceDx11::GetComputeShader(
    ComputeShaderHandle_t hShader) const {
  if (hShader != COMPUTE_SHADER_HANDLE_INVALID)
    return m_ComputeShaderDict[(ComputeShaderIndex_t)hShader].m_pShader;
  return NULL;
}

// Singleton
extern CShaderDeviceDx11 *g_pShaderDeviceDx11;

// Attach name to device child for debug layer.
inline void SetDebugName(ID3D11DeviceChild *child, std::string_view name) {
#ifdef DEBUG
  HRESULT hr{child->SetPrivateData(WKPDID_D3DDebugObjectName,
                                   static_cast<unsigned>(name.size()),
                                   name.data())};
  Assert(SUCCEEDED(hr));
#endif
}

// Attach name to device child for debug layer.
template <size_t size>
inline void SetDebugName(ID3D11DeviceChild *child, const char (&name)[size]) {
#ifdef DEBUG
  SetDebugName(child, std::string_view{name, size});
#endif
}

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_DEVICE_DX11_H_
