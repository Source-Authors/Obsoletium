// Copyright Valve Corporation, All rights reserved.

#include "shader_device_dx11.h"
#include "com_ptr_release_dx11.h"

#include "shader_api_dx11.h"
#include "shader_api_dx11_global.h"
#include "shader_shadow_dx11.h"
#include "mesh_dx11.h"
#include "input_layout_dx11.h"
#include "shader_manager_dx11.h"

#include "shaderapibase.h"
#include "shaderapi/ishaderutil.h"
#include "materialsystem/materialsystem_config.h"

#include "tier0/icommandline.h"
#include "tier1/KeyValues.h"
#include "tier2/tier2.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <string>
#include <system_error>
#include <type_traits>
#include <dxgi1_6.h>

#ifndef NDEBUG
#include <dxgidebug.h>
#endif

#if !defined(NDEBUG)
// dimhotepus: For WKPDID_D3DDebugObjectName
#pragma comment(lib, "dxguid.lib")
#endif

#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

using s1::shaderapidx11::SafeRelease;

// For testing Fast Clip
ConVar mat_fastclip("mat_fastclip", "0", FCVAR_CHEAT);

// HDR output.
static ConVar mat_hdr_output(
    "mat_hdr_output", "1", FCVAR_ARCHIVE,
    "HDR display output: 0 - off (SDR), 1 - on when Windows HDR is enabled "
    "for the display.",
    true, 0, true, 1);
static ConVar mat_hdr_paperwhite_nits(
    "mat_hdr_paperwhite_nits", "200", FCVAR_ARCHIVE,
    "Brightness of SDR white on HDR displays, in nits.", true, 80, true, 1000);
static ConVar mat_hdr_peak_nits(
    "mat_hdr_peak_nits", "0", FCVAR_ARCHIVE,
    "Peak brightness of HDR display, in nits.  0 - use value reported by the "
    "display.",
    true, 0, true, 10000);

// Tests device removal recovery without a driver reset (see also
// dxcap -forcetdr from Windows Graphics Tools for a real one).
CON_COMMAND(mat_dx11_simulate_device_removed,
            "Simulates GPU device removal: the DirectX 11 device is recreated "
            "and all resources are restored.") {
  using s1::shaderapidx11::g_pShaderDeviceDx11;
  if (g_pShaderDeviceDx11 && g_pShaderDeviceDx11->IsUsingGraphics()) {
    g_pShaderDeviceDx11->SimulateDeviceRemoved();
  }
}

// Frame latency.
static ConVar mat_dx11_max_frame_latency(
    "mat_dx11_max_frame_latency", "2", FCVAR_ARCHIVE,
    "Maximum number of frames CPU may queue ahead of GPU (1-3).  Lower reduces "
    "input latency.",
    true, 1, true, 3);

// Explicit instantiation of shader buffer implementation
template class CShaderBuffer<ID3DBlob>;

namespace {

// DX level reported by DirectX 11.4 shader API.
constexpr int kDxLevel{114};

// Minimum feature level is 11_0, Windows 11 guarantees it for DX12 GPUs.
constexpr D3D_FEATURE_LEVEL kD3dFeatureLevels[]{
    D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1,
    D3D_FEATURE_LEVEL_11_0};

// Engine back buffer (scene target) formats.
constexpr DXGI_FORMAT kSceneColorTypelessFormat{DXGI_FORMAT_B8G8R8A8_TYPELESS};
constexpr DXGI_FORMAT kSceneColorFormat{DXGI_FORMAT_B8G8R8A8_UNORM};
constexpr DXGI_FORMAT kSceneColorSrgbFormat{DXGI_FORMAT_B8G8R8A8_UNORM_SRGB};
constexpr DXGI_FORMAT kSceneDepthFormat{DXGI_FORMAT_D24_UNORM_S8_UINT};

// Swap chain formats.
constexpr DXGI_FORMAT kSdrSwapChainFormat{DXGI_FORMAT_B8G8R8A8_UNORM};
constexpr DXGI_FORMAT kHdrSwapChainFormat{DXGI_FORMAT_R16G16B16A16_FLOAT};

// When display doesn't report peak luminance.
constexpr float kDefaultPeakNits{1000.0f};

// See https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-error
[[nodiscard]] const char *GetDXGIErrorDescription(HRESULT error) {
  switch (error) {
    case DXGI_ERROR_ACCESS_DENIED:
      return "You tried to use a resource to which you did not have the "
             "required access privileges.\nThis error is most typically caused "
             "when you write to a shared resource with read-only access.";
    case DXGI_ERROR_ACCESS_LOST:
      return "The desktop duplication interface is invalid.\nThe desktop "
             "duplication interface typically becomes invalid when "
             "a different type of image is displayed on the desktop.";
    case DXGI_ERROR_ALREADY_EXISTS:
      return "The desired element already exists.\nThis is returned by "
             "DXGIDeclareAdapterRemovalSupport if it is not the first time "
             "that the function is called.";
    case DXGI_ERROR_CANNOT_PROTECT_CONTENT:
      return "DXGI can't provide content protection on the swap chain.\n"
             "This error is typically caused by an older driver, or when you "
             "use a swap chain that is incompatible with content protection.";
    case DXGI_ERROR_DEVICE_HUNG:
      return "The application's device failed due to badly formed commands "
             "sent by the application.\nThis is a design-time issue that "
             "should be investigated and fixed.";
    case DXGI_ERROR_DEVICE_REMOVED:
      return "The video card has been physically removed from the system, or a "
             "driver upgrade for the video card has occurred.\nThe application "
             "should destroy and recreate the device. For help debugging the "
             "problem, call ID3D10Device::GetDeviceRemovedReason.";
    case DXGI_ERROR_DEVICE_RESET:
      return "The device failed due to a badly formed command.\nThis is a "
             "run-time issue; The application should destroy and recreate the "
             "device.";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
      return "The driver encountered a problem and was put into the device "
             "removed state.";
    case DXGI_ERROR_FRAME_STATISTICS_DISJOINT:
      return "An event (for example, a power cycle) interrupted the gathering "
             "of presentation statistics.";
    case DXGI_ERROR_GRAPHICS_VIDPN_SOURCE_IN_USE:
      return "The application attempted to acquire exclusive ownership of an "
             "output, but failed because some other application (or device "
             "within the application) already acquired ownership.";
    case DXGI_ERROR_INVALID_CALL:
      return "The application provided invalid parameter data; this must be "
             "debugged and fixed before the application is released.";
    case DXGI_ERROR_MORE_DATA:
      return "The buffer supplied by the application is not big enough to hold "
             "the requested data.";
    case DXGI_ERROR_NAME_ALREADY_EXISTS:
      return "The supplied name of a resource in a call to "
             "IDXGIResource1::CreateSharedHandle is already associated with "
             "some other resource.";
    case DXGI_ERROR_NONEXCLUSIVE:
      return "A global counter resource is in use, and the Direct3D device "
             "can't currently use the counter resource.";
    case DXGI_ERROR_NOT_CURRENTLY_AVAILABLE:
      return "The resource or request is not currently available, but it might "
             "become available later.";
    case DXGI_ERROR_NOT_FOUND:
      return "When calling IDXGIObject::GetPrivateData, the GUID passed in is "
             "not recognized as one previously passed to "
             "IDXGIObject::SetPrivateData or "
             "IDXGIObject::SetPrivateDataInterface. When calling "
             "IDXGIFactory::EnumAdapters or IDXGIAdapter::EnumOutputs, the "
             "enumerated ordinal is out of range.";
    case DXGI_ERROR_REMOTE_CLIENT_DISCONNECTED:
      return "DXGI_ERROR_REMOTE_CLIENT_DISCONNECTED";
    case DXGI_ERROR_REMOTE_OUTOFMEMORY:
      return "DXGI_ERROR_REMOTE_OUTOFMEMORY";
    case DXGI_ERROR_RESTRICT_TO_OUTPUT_STALE:
      return "The DXGI output(monitor) to which the swap chain content was "
             "restricted is now disconnected or changed.";
    case DXGI_ERROR_SDK_COMPONENT_MISSING:
      return "The operation depends on an SDK component that is missing or "
             "mismatched";
    case DXGI_ERROR_SESSION_DISCONNECTED:
      return "The Remote Desktop Services session is currently disconnected.";
    case DXGI_ERROR_UNSUPPORTED:
      return "The requested functionality is not supported by the device or "
             "the driver.";
    case DXGI_ERROR_WAIT_TIMEOUT:
      return "The time-out interval elapsed before the next desktop frame was "
             "available.";
    case DXGI_ERROR_WAS_STILL_DRAWING:
      return "The GPU was busy at the moment when a call was made to perform "
             "an operation, and did not execute or schedule the operation.";
    case S_OK:
      return "The method succeeded without an error.";
  }

  return "Unknown DXGI error.";
}

[[nodiscard]] const char *GetD3DFeatureLevelDescription(
    D3D_FEATURE_LEVEL feature_level) {
  switch (feature_level) {
    case D3D_FEATURE_LEVEL_1_0_GENERIC:
      return "Generic";
    case D3D_FEATURE_LEVEL_1_0_CORE:
      return "Core";
    case D3D_FEATURE_LEVEL_9_1:
      return "9.1";
    case D3D_FEATURE_LEVEL_9_2:
      return "9.2";
    case D3D_FEATURE_LEVEL_9_3:
      return "9.3";
    case D3D_FEATURE_LEVEL_10_0:
      return "10.0";
    case D3D_FEATURE_LEVEL_10_1:
      return "10.1";
    case D3D_FEATURE_LEVEL_11_0:
      return "11.0";
    case D3D_FEATURE_LEVEL_11_1:
      return "11.1";
    case D3D_FEATURE_LEVEL_12_0:
      return "12.0";
    case D3D_FEATURE_LEVEL_12_1:
      return "12.1";
    case D3D_FEATURE_LEVEL_12_2:
      return "12.2";
    default:
      AssertMsg(false, "Unknown D3D feature level 0x%x.", feature_level);
      return "Unknown";
  }
}

// dimhotepus: A window of another process is in front (or none is): what
// WM_ACTIVATEAPP reports.  Our own windows (assert dialogs, message boxes)
// don't count.
[[nodiscard]] bool IsOtherProcessInForeground() {
  const HWND foreground{::GetForegroundWindow()};
  DWORD process_id{0};
  if (foreground) {
    ::GetWindowThreadProcessId(foreground, &process_id);
  }
  return process_id != ::GetCurrentProcessId();
}

// Window state ShowWindowNoWait sets.
enum class WindowShow { kMinimized, kRestored };

// dimhotepus: Minimizes or restores the window without changing which window
// is active and without waiting for another thread.  Returns the Win32 error,
// ERROR_SUCCESS when done or queued.
// ShowWindowAsync only queues the request for the window's thread, which runs
// it when it next reads its messages.  In queued mode that is the main thread,
// which reads them every frame.  But during a map load the engine draws from
// the main thread, which owns the window and reads no messages until the load
// ends, so the window stayed on the desktop the whole load.  On the window's
// own thread ShowWindow sends its messages straight to the window procedure.
// No activation either way: during a load this thread has not handled its own
// focus changes yet, and the window is in front when it is restored.
[[nodiscard]] DWORD ShowWindowNoWait(HWND window, WindowShow show) {
  const bool should_minimize{show == WindowShow::kMinimized};
  const int command{should_minimize ? SW_SHOWMINNOACTIVE : SW_SHOWNOACTIVATE};
  constexpr DWORD kNoError{ERROR_SUCCESS};

  if (::GetWindowThreadProcessId(window, nullptr) == ::GetCurrentThreadId()) {
    // Returns the previous visibility and sets no error: check the result.
    ::ShowWindow(window, command);
    const bool is_minimized{::IsIconic(window) != FALSE};
    if (is_minimized == should_minimize) {
      // Minimizing took the keyboard focus (keys came as WM_SYSKEYDOWN, no
      // WM_CHAR), and SW_SHOWNOACTIVATE does not give it back: do what
      // activation would.  Focus and active window are this thread's.
      if (!is_minimized && ::GetActiveWindow() == window && !::GetFocus()) {
        ::SetFocus(window);
      }
      return kNoError;
    }

    // Refused (a CBT hook can do that).
    constexpr DWORD kRefused{ERROR_CANCELLED};
    return kRefused;
  }

  return ::ShowWindowAsync(window, command) ? kNoError : ::GetLastError();
}

// Win32 error text for warnings.
[[nodiscard]] std::string Win32ErrorText(DWORD error) {
  static_assert(sizeof(error) <= sizeof(int),
                "Win32 error codes fit std::error_code values.");
  return std::system_category().message(static_cast<int>(error));
}

s1::shaderapidx11::CShaderDeviceMgrDx11 g_ShaderDeviceMgrDx11;

}  // namespace

EXPOSE_SINGLE_INTERFACE_GLOBALVAR(CShaderDeviceMgrDx11, IShaderDeviceMgr,
                                  SHADER_DEVICE_MGR_INTERFACE_VERSION,
                                  g_ShaderDeviceMgrDx11)

namespace {

s1::shaderapidx11::CShaderDeviceDx11 g_ShaderDeviceDx11;

}  // namespace

namespace s1::shaderapidx11 {

CShaderDeviceDx11 *g_pShaderDeviceDx11 = &g_ShaderDeviceDx11;

}  // namespace s1::shaderapidx11

EXPOSE_SINGLE_INTERFACE_GLOBALVAR(CShaderDeviceDx11, IShaderDevice,
                                  SHADER_DEVICE_INTERFACE_VERSION,
                                  g_ShaderDeviceDx11)

namespace s1::shaderapidx11 {

CShaderDeviceMgrDx11::CShaderDeviceMgrDx11()
    : m_use_dx_level_from_command_line{true} {}

CShaderDeviceMgrDx11::~CShaderDeviceMgrDx11() {}

bool CShaderDeviceMgrDx11::Connect(CreateInterfaceFn factory) {
  LOCK_SHADERAPI();

  if (!BaseClass::Connect(factory)) return false;

  win::com::com_ptr<IDXGIFactory1> dxgi_factory;
  HRESULT hr{CreateDXGIFactory1(IID_PPV_ARGS(&dxgi_factory))};
  if (FAILED(hr)) {
    Warning("CreateDXGIFactory1 failed w/e %s.\n",
            s1::win::com::com_error_category().message(hr).c_str());
    return false;
  }

  hr = dxgi_factory.QueryInterface(IID_PPV_ARGS(&m_dxgi_factory));
  if (FAILED(hr)) {
    Warning("IDXGIFactory1::QueryInterface(IDXGIFactory6) failed w/e %s.\n",
            s1::win::com::com_error_category().message(hr).c_str());
    return false;
  }

  if (!InitGpuInfo()) {
    Warning("No suitable GPU device. Do you have a GPU?\n");
    return false;
  }

  return true;
}

void CShaderDeviceMgrDx11::Disconnect() {
  LOCK_SHADERAPI();

  SafeRelease(m_dxgi_factory);

  BaseClass::Disconnect();
}

InitReturnVal_t CShaderDeviceMgrDx11::Init() {
  LOCK_SHADERAPI();

  return INIT_OK;
}

void CShaderDeviceMgrDx11::Shutdown() {
  LOCK_SHADERAPI();

  // Same as DX9: the shader API releases its D3D objects (state, constant
  // and dynamic buffers, utility shaders, queries, ...) before the device
  // goes away.  SetMode does this on device recreation, but nothing did on
  // final shutdown, so they were reported as live objects.
  if (g_pShaderAPI) {
    g_pShaderAPI->OnDeviceShutdown();
  }

  if (g_pShaderDevice) {
    g_pShaderDevice->ShutdownDevice();
    g_pShaderDevice = nullptr;
  }
}

// Initialize adapter information.
bool CShaderDeviceMgrDx11::InitGpuInfo() {
  m_Adapters.RemoveAll();

  bool has_any_adapter = false;
  s1::win::com::com_ptr<IDXGIAdapter4> adapter;

  for (UINT adapter_idx{0}; m_dxgi_factory->EnumAdapterByGpuPreference(
                                adapter_idx, KDxgiGpuPreference,
                                IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND;
       ++adapter_idx) {
    AdapterInfo_t &info{m_Adapters[m_Adapters.AddToTail()]};
#ifndef NDEBUG
    memset(&info.m_ActualCaps, 0xDD, sizeof(info.m_ActualCaps));
#endif

    s1::win::com::com_ptr<IDXGIOutput6> output{GetAdapterOutput(adapter_idx)};

    info.m_ActualCaps.m_bDeviceOk =
        ComputeCapsFromD3D(&info.m_ActualCaps, adapter, output);
    if (!info.m_ActualCaps.m_bDeviceOk) continue;

    // dimhotepus: dxsupport.cfg DX levels are for Direct3D 9 parts, ignore
    // them.  Card specific caps overrides still apply.
    ReadHardwareCaps(info.m_ActualCaps, kDxLevel);
    info.m_ActualCaps.m_nDXSupportLevel = kDxLevel;
    info.m_ActualCaps.m_nMaxDXSupportLevel = kDxLevel;

    // What's in "-shader" overrides dxsupport.cfg
    const char *override = CommandLine()->ParmValue("-shader");
    if (override) V_strcpy_safe(info.m_ActualCaps.m_pShaderDLL, override);

    has_any_adapter = true;
  }

  return has_any_adapter;
}

// Determines hardware caps from D3D.
bool CShaderDeviceMgrDx11::ComputeCapsFromD3D(HardwareCaps_t *caps,
                                              IDXGIAdapter4 *adapter,
                                              IDXGIOutput6 *output) {
  DXGI_ADAPTER_DESC3 desc;
  HRESULT hr{adapter->GetDesc3(&desc)};
  Assert(SUCCEEDED(hr));
  if (FAILED(hr) || (desc.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE)) return false;

  // Device must support at least feature level 11_0.
  D3D_FEATURE_LEVEL feature_level{D3D_FEATURE_LEVEL_1_0_CORE};
  hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                         kD3dFeatureLevels, std::size(kD3dFeatureLevels),
                         D3D11_SDK_VERSION, nullptr, &feature_level, nullptr);
  if (FAILED(hr)) {
    char adapter_name[MATERIAL_ADAPTER_NAME_LENGTH];
    Q_UnicodeToUTF8(desc.Description, adapter_name, sizeof(adapter_name));

    Warning("GPU %s doesn't support Direct3D 11 feature level 11.0 w/e %s.\n",
            adapter_name, win::com::com_error_category().message(hr).c_str());
    return false;
  }

  BOOL is_allow_tearing{FALSE};
  hr = m_dxgi_factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                           &is_allow_tearing,
                                           sizeof(is_allow_tearing));
  if (FAILED(hr)) is_allow_tearing = FALSE;

  Q_UnicodeToUTF8(desc.Description, caps->m_pDriverName,
                  MATERIAL_ADAPTER_NAME_LENGTH);
  caps->m_VendorID = static_cast<VendorId>(desc.VendorId);
  caps->m_DeviceID = desc.DeviceId;
  caps->m_SubSysID = desc.SubSysId;
  caps->m_Revision = desc.Revision;
  caps->m_nDriverVersionHigh = 0;
  caps->m_nDriverVersionLow = 0;
  {
    LARGE_INTEGER umd_version;
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice),
                                                 &umd_version))) {
      caps->m_nDriverVersionHigh = umd_version.HighPart;
      caps->m_nDriverVersionLow = umd_version.LowPart;
    }
  }
  caps->m_nDXSupportLevel = kDxLevel;
  caps->m_nMaxDXSupportLevel = kDxLevel;

  // Samplers: D3D11 has 16 sampler slots per stage.  Source uses 16 pixel
  // samplers and 4 vertex texture samplers, like SM3.
  caps->m_NumSamplers = 16;
  caps->m_NumTextureStages = 0;
  // Gamma ramp is emulated in the present pass for all window modes.
  caps->m_HasSetDeviceGammaRamp = true;
  caps->m_bSoftwareVertexProcessing = false;

  // stdshader_dx11 is built from the same shader C++ as stdshader_dx9 and
  // takes the most capable (SM3) paths there, compiled for SM5.
  caps->m_SupportsVertexShaders = true;
  caps->m_SupportsVertexShaders_2_0 = true;
  caps->m_SupportsPixelShaders = true;
  caps->m_SupportsPixelShaders_1_4 = true;
  caps->m_SupportsPixelShaders_2_0 = true;
  caps->m_SupportsPixelShaders_2_b = true;
  caps->m_SupportsShaderModel_3_0 = true;
  caps->m_SupportsShaderModel_4_0 = true;
  caps->m_SupportsShaderModel_5_0 = true;
  caps->m_SupportsShaderModel_5_1 = false;
  caps->m_SupportsShaderModel_6_0 = false;
  caps->m_SupportsHullShaders = true;
  caps->m_SupportsDomainShaders = true;
  caps->m_SupportsComputeShaders = true;
  caps->m_bSupportsStaticControlFlow = true;

  caps->m_SupportsCompressedTextures = COMPRESSED_TEXTURES_ON;
  // D3D11 has no UBYTE4 as float vertex format: compressed normals and
  // tangents can't be decoded by the input assembler like D3D9 does.
  caps->m_SupportsCompressedVertices = VERTEX_COMPRESSION_NONE;
  caps->m_bSupportsAnisotropicFiltering = true;
  caps->m_bSupportsMagAnisotropicFiltering = true;
  caps->m_bSupportsVertexTextures = true;
  caps->m_nMaxAnisotropy = D3D11_REQ_MAXANISOTROPY;
  caps->m_MaxTextureWidth = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  caps->m_MaxTextureHeight = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  caps->m_MaxTextureDepth = D3D11_REQ_TEXTURE3D_U_V_OR_W_DIMENSION;
  caps->m_MaxTextureAspectRatio = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  caps->m_MaxPrimitiveCount = (1ULL << D3D11_IA_PRIMITIVE_ID_BIT_COUNT) - 1;
  caps->m_ZBiasAndSlopeScaledDepthBiasSupported = true;
  caps->m_SupportsMipmapping = true;
  caps->m_SupportsOverbright = true;
  caps->m_SupportsCubeMaps = true;

  // Shaders are written for SM3 register files: 256 vs / 224 ps float
  // constants, 16 bool and 16 int constants.  Flex weights at c1024+ are
  // handled by the constant buffer emulation separately.
  caps->m_NumPixelShaderConstants = 224;
  caps->m_NumBooleanPixelShaderConstants = 16;
  caps->m_NumIntegerPixelShaderConstants = 16;
  caps->m_NumVertexShaderConstants = 256;
  caps->m_NumBooleanVertexShaderConstants = 16;
  caps->m_NumIntegerVertexShaderConstants = 16;

  caps->m_TextureMemorySize = desc.DedicatedVideoMemory;
  caps->m_MaxNumLights = 4;
  caps->m_SupportsHardwareLighting = false;
  caps->m_MaxBlendMatrices = 0;
  caps->m_MaxBlendMatrixIndices = 0;
  // cModel[53] in common_vs_fxc.h.
  caps->m_MaxVertexShaderBlendMatrices = 53;
  caps->m_SupportsMipmappedCubemaps = true;
  caps->m_SupportsNonPow2Textures = true;
  caps->m_PreferDynamicTextures = false;
  caps->m_HasProjectedBumpEnv = true;
  // No user clip planes: stdshaders don't write SV_ClipDistance.  The engine
  // uses fast clip (oblique projection) instead.
  caps->m_MaxUserClipPlanes = 0;
  caps->m_HDRType = HDR_TYPE_FLOAT;
  caps->m_MaxHDRType = HDR_TYPE_FLOAT;
  caps->m_SupportsSRGB = true;
  // Real sRGB render target views, no shader sRGB write emulation.
  caps->m_FakeSRGBWrite = false;
  caps->m_CanDoSRGBReadFromRTs = true;
  caps->m_bSupportsSpheremapping = true;
  caps->m_UseFastClipping = true;
  caps->m_pShaderDLL[0] = 0;
  caps->m_bNeedsATICentroidHack = false;
  caps->m_bDisableShaderOptimizations = false;
  caps->m_bColorOnSecondStream = true;
  caps->m_bSupportsStreamOffset = true;
  // D3D10+ blends sRGB targets in linear space and fog is done in shaders.
  caps->m_bFogColorSpecifiedInLinearSpace = true;
  caps->m_bFogColorAlwaysLinearSpace = false;
  caps->m_nVertexTextureCount = 4;
  caps->m_nMaxVertexTextureDimension = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  // https://learn.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-blend-state#alpha-to-coverage
  caps->m_bSupportsAlphaToCoverage = true;
  caps->m_AlphaToCoverageState = 0;
  caps->m_AlphaToCoverageEnableValue = 0;
  caps->m_AlphaToCoverageDisableValue = 0;
  // Depth textures are sampled natively, with comparison samplers.
  // Depth textures are sampled with comparison samplers (bilinear PCF, like
  // D3D9 NVIDIA drivers), see SHADOW_DEPTH_COMPARE in common_flashlight_fxc.h.
  caps->m_bSupportsShadowDepthTextures = true;
  // NVIDIA style 24 bit shadow depth: selects NVIDIA_PCF_POISSON filtering in
  // stdshaders (hardware compare + bilinear filter).
  caps->m_ShadowDepthTextureFormat = IMAGE_FORMAT_NV_DST24;
  // Depth only rendering needs no color buffer in D3D11: NV_NULL render
  // targets get no D3D11 resource.
  caps->m_NullTextureFormat = IMAGE_FORMAT_NV_NULL;
  // No ATI Fetch4 in D3D11, Gather is different.
  caps->m_bSupportsFetch4 = false;
  caps->m_bSupportsBorderColor = true;
  caps->m_bScissorSupported = true;
  caps->m_bSupportsFloat32RenderTargets = true;
  caps->m_bDX10Card = true;
  caps->m_bDX10Blending = true;
  caps->m_bSupportsGLMixedSizeTargets = false;
  caps->m_nMaxViewports =
      D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  caps->m_bCanStretchRectFromTextures = true;
  caps->m_MaxVertexShader30InstructionSlots = 32768;
  caps->m_MaxPixelShader30InstructionSlots = 32768;
  caps->m_MaxSimultaneousRenderTargets = 4;

  // Present pass emulates gamma ramp, so use D3D9-like ramp of 256 points.
  caps->m_flMinGammaControlPoint = 0.0f;
  caps->m_flMaxGammaControlPoint = 65535.0f;
  caps->m_nGammaControlPointCount = 256;
  (void)output;

  caps->m_bPresentAllowTearing = is_allow_tearing != FALSE;

  return true;
}

void CShaderDeviceMgrDx11::RefreshDxgiFactoryIfStale() {
  if (m_dxgi_factory && m_dxgi_factory->IsCurrent()) return;

  win::com::com_ptr<IDXGIFactory6> factory;
  const HRESULT hr{CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))};
  if (FAILED(hr)) {
    Warning("CreateDXGIFactory2 failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return;
  }

  m_dxgi_factory = factory;
}

unsigned CShaderDeviceMgrDx11::FindAdapterForRecovery(const LUID &luid) {
  LOCK_SHADERAPI();

  const bool was_current{m_dxgi_factory && m_dxgi_factory->IsCurrent()};
  RefreshDxgiFactoryIfStale();
  if (!m_dxgi_factory) return UINT_MAX;

  const auto find = [this, &luid]() -> unsigned {
    const unsigned count{GetAdapterCount()};
    for (unsigned i{0}; i < count; ++i) {
      s1::win::com::com_ptr<IDXGIAdapter4> adapter;
      if (FAILED(m_dxgi_factory->EnumAdapterByGpuPreference(
              i, KDxgiGpuPreference, IID_PPV_ARGS(&adapter)))) {
        break;
      }

      DXGI_ADAPTER_DESC1 desc;
      if (SUCCEEDED(adapter->GetDesc1(&desc)) &&
          desc.AdapterLuid.LowPart == luid.LowPart &&
          desc.AdapterLuid.HighPart == luid.HighPart) {
        return i;
      }
    }
    return UINT_MAX;
  };

  unsigned adapter_no{find()};
  if (adapter_no == UINT_MAX && !was_current) {
    // Adapters changed (driver update, GPU removed): enumerate them again.
    m_cached_modes_adapter = UINT_MAX;
    m_cached_modes.clear();
    if (!InitGpuInfo()) return UINT_MAX;
    adapter_no = find();
  }

  if (adapter_no == UINT_MAX) {
    if (!GetAdapterCount()) return UINT_MAX;

    Warning("GPU adapter of the removed device is gone, using the default "
            "adapter.\n");
    adapter_no = 0;
  }

  return adapter_no;
}

// Gets the number of adapters...
unsigned CShaderDeviceMgrDx11::GetAdapterCount() const {
  return static_cast<unsigned>(m_Adapters.Count());
}

// Returns info about each adapter.
void CShaderDeviceMgrDx11::GetAdapterInfo(unsigned adapter_no,
                                          MaterialAdapterInfo_t &info) const {
  LOCK_SHADERAPI();

  Assert((intp)adapter_no < m_Adapters.Count());

  const HardwareCaps_t &caps = m_Adapters[adapter_no].m_ActualCaps;
  memcpy(&info, &caps, sizeof(MaterialAdapterInfo_t));
}

// Returns the adapter interface for a particular adapter.
s1::win::com::com_ptr<IDXGIAdapter4> CShaderDeviceMgrDx11::GetAdapter(
    unsigned adapter_no) const {
  LOCK_SHADERAPI();

  Assert(m_dxgi_factory && adapter_no < GetAdapterCount());

  s1::win::com::com_ptr<IDXGIAdapter4> adapter;
  const HRESULT hr{m_dxgi_factory->EnumAdapterByGpuPreference(
      adapter_no, KDxgiGpuPreference, IID_PPV_ARGS(&adapter))};

  Assert(!FAILED(hr));

  return SUCCEEDED(hr) ? adapter : s1::win::com::com_ptr<IDXGIAdapter4>{};
}

// Returns the amount of video memory in bytes for a particular adapter.
size_t CShaderDeviceMgrDx11::GetVidMemBytes(unsigned adapter_no) const {
  LOCK_SHADERAPI();

  s1::win::com::com_ptr<IDXGIAdapter4> adapter{GetAdapter(adapter_no)};
  if (!adapter) return 0;

  DXGI_ADAPTER_DESC1 desc;
  const HRESULT hr{adapter->GetDesc1(&desc)};

  Assert(!FAILED(hr));

  return SUCCEEDED(hr) ? desc.DedicatedVideoMemory : 0;
}

void CShaderDeviceMgrDx11::GetRendererInfo(RendererInfo_t &info) const {
  info = RendererInfo_t{};

  // The device is always ID3D11Device5 (Direct3D 11.4 runtime).
  info.m_eApi = RendererApi::Direct3D11;
  info.m_nMajorVersion = 11;
  info.m_nMinorVersion = 4;
  V_strcpy_safe(info.m_szName, "Direct3D 11.4");

  if (g_pShaderDeviceDx11 && g_pShaderDeviceDx11->IsUsingGraphics()) {
    // D3D_FEATURE_LEVEL_12_1 is 0xc100: major in bits 12-15, minor in 8-11.
    const auto feature_level =
        static_cast<unsigned>(g_pShaderDeviceDx11->GetFeatureLevel());
    V_sprintf_safe(info.m_szDetail, "FL %u_%u", (feature_level >> 12) & 0xfU,
                   (feature_level >> 8) & 0xfU);
  }
}

// Returns the appropriate adapter output to use
s1::win::com::com_ptr<IDXGIOutput6> CShaderDeviceMgrDx11::GetAdapterOutput(
    unsigned adapter_no) const {
  LOCK_SHADERAPI();

  s1::win::com::com_ptr<IDXGIAdapter4> adapter{GetAdapter(adapter_no)};
  if (!adapter) return {};

  // The output the game window is on when the device runs on this adapter:
  // mode lists, the current mode and the display device name follow the
  // window (exclusive fullscreen goes to that output too).  Else the first
  // output attached to the desktop.
  HMONITOR window_monitor{nullptr};
  if (g_pShaderDeviceDx11 && g_pShaderDeviceDx11->IsUsingGraphics() &&
      g_pShaderDeviceDx11->GetCurrentAdapter() == adapter_no &&
      g_pShaderDeviceDx11->GetDeviceWindow()) {
    window_monitor = ::MonitorFromWindow(
        static_cast<HWND>(g_pShaderDeviceDx11->GetDeviceWindow()),
        MONITOR_DEFAULTTONULL);
  }

  DXGI_OUTPUT_DESC desc;
  s1::win::com::com_ptr<IDXGIOutput> output;
  s1::win::com::com_ptr<IDXGIOutput6> first_output;

  // dimhotepus: Stop on any failure, not only NOT_FOUND: other errors (e.g.
  // NOT_CURRENTLY_AVAILABLE in session 0) left |output| null and looped on.
  for (UINT i{0}; SUCCEEDED(adapter->EnumOutputs(i, &output)); ++i) {
    HRESULT hr{output->GetDesc(&desc)};
    if (FAILED(hr)) continue;

    if (!desc.AttachedToDesktop) continue;

    s1::win::com::com_ptr<IDXGIOutput6> output6;
    hr = output.QueryInterface(IID_PPV_ARGS(&output6));
    if (FAILED(hr)) continue;

    if (!window_monitor || desc.Monitor == window_monitor) return output6;
    if (!first_output) first_output = output6;
  }

  // Window on an output of another adapter: first output of this one.
  return first_output;
}

void CShaderDeviceMgrDx11::CacheModes(unsigned adapter_no) const {
  m_cached_modes.clear();
  m_cached_modes_adapter = UINT_MAX;

  s1::win::com::com_ptr<IDXGIOutput6> output{GetAdapterOutput(adapter_no)};
  if (!output) return;

  const HRESULT hr{ListDisplayModes(output.GetInterfacePtr(), m_cached_modes)};
  if (SUCCEEDED(hr)) {
    m_cached_modes_adapter = adapter_no;
    return;
  }

  Warning("Unable to list display modes of adapter %u w/e %s.\n", adapter_no,
          win::com::com_error_category().message(hr).c_str());
}

HRESULT CShaderDeviceMgrDx11::ListDisplayModes(
    IDXGIOutput6 *output, std::vector<DXGI_MODE_DESC1> &modes) {
  constexpr DXGI_FORMAT format = kDxgiAdapterResourceFormat;
  constexpr UINT flags = kDxgiAdapterEnumFlags;

  modes.clear();

  // The list can change between the calls (display configuration change):
  // retry while DXGI says the buffer is too small.
  HRESULT hr{DXGI_ERROR_MORE_DATA};
  for (int attempt{0}; attempt < 3 && hr == DXGI_ERROR_MORE_DATA; ++attempt) {
    UINT modes_count{0};
    hr = output->GetDisplayModeList1(format, flags, &modes_count, nullptr);
    if (SUCCEEDED(hr) && modes_count) {
      modes.resize(modes_count);
      hr = output->GetDisplayModeList1(format, flags, &modes_count,
                                       modes.data());
    }
    if (SUCCEEDED(hr)) modes.resize(modes_count);
  }

  if (FAILED(hr)) modes.clear();
  return hr;
}

// Returns the number of modes.  Lists them anew: the output follows the game
// window, see GetAdapterOutput.
unsigned CShaderDeviceMgrDx11::GetModeCount(unsigned adapter_no) const {
  LOCK_SHADERAPI();
  Assert(m_dxgi_factory && (adapter_no < GetAdapterCount()));

  CacheModes(adapter_no);
  return static_cast<unsigned>(m_cached_modes.size());
}

// Returns mode information, from the list GetModeCount made.
void CShaderDeviceMgrDx11::GetModeInfo(ShaderDisplayMode_t *info,
                                       unsigned adapter_no,
                                       unsigned mode_no) const {
  // Default error state
  info->m_nWidth = info->m_nHeight = 0;
  info->m_Format = IMAGE_FORMAT_UNKNOWN;
  info->m_nRefreshRateNumerator = info->m_nRefreshRateDenominator = 0;

  LOCK_SHADERAPI();
  Assert(m_dxgi_factory && (adapter_no < GetAdapterCount()));

  // Called without GetModeCount first (or for another adapter): list now.
  if (m_cached_modes_adapter != adapter_no) CacheModes(adapter_no);
  if (mode_no >= m_cached_modes.size()) return;

  const DXGI_MODE_DESC1 &mode{m_cached_modes[mode_no]};
  info->m_nWidth = mode.Width;
  info->m_nHeight = mode.Height;
  info->m_Format = ImageLoader::DxgiFormatToImageFormat(mode.Format);
  info->m_nRefreshRateNumerator = mode.RefreshRate.Numerator;
  info->m_nRefreshRateDenominator = mode.RefreshRate.Denominator;
}

// dimhotepus: Rate of the |output| mode matching |info| (size and integer
// rate from Windows display settings), when one does: the exact rational rate
// and format.  Windows truncates rates (59.94 Hz is 59), so the closest rate
// within 1 Hz.  Rotated outputs can list modes unrotated.
void CShaderDeviceMgrDx11::MatchCurrentModeRate(IDXGIOutput6 *output,
                                                DXGI_MODE_ROTATION rotation,
                                                ShaderDisplayMode_t *info) {
  // Rate parts ShaderDisplayMode_t can hold.
  using Rate = decltype(ShaderDisplayMode_t::m_nRefreshRateNumerator);
  static_assert(
      std::is_same_v<Rate, decltype(ShaderDisplayMode_t::m_nRefreshRateDenominator)>,
      "Refresh rate numerator and denominator have the same type.");
  static_assert(std::is_signed_v<Rate> && sizeof(Rate) <= sizeof(UINT),
                "Rate maximum converts to UINT without loss.");
  constexpr auto kMaxRatePart{static_cast<UINT>(std::numeric_limits<Rate>::max())};
  // Windows truncates rates (59.94 Hz is 59).
  constexpr double kMaxRateDistance{1.0};

  std::vector<DXGI_MODE_DESC1> modes;
  if (SUCCEEDED(ListDisplayModes(output, modes))) {
    const bool rotated{rotation == DXGI_MODE_ROTATION_ROTATE90 ||
                       rotation == DXGI_MODE_ROTATION_ROTATE270};
    const auto width = static_cast<UINT>(info->m_nWidth);
    const auto height = static_cast<UINT>(info->m_nHeight);
    const auto windows_rate = static_cast<double>(info->m_nRefreshRateNumerator);

    const DXGI_MODE_DESC1 *best{nullptr};
    double best_distance{kMaxRateDistance};

    for (const DXGI_MODE_DESC1 &mode : modes) {
      const DXGI_RATIONAL &rate{mode.RefreshRate};
      // Same size and a rate ShaderDisplayMode_t can hold.
      if (((mode.Width == width && mode.Height == height) ||
           (rotated && mode.Width == height && mode.Height == width)) &&
          rate.Denominator != 0 && rate.Numerator <= kMaxRatePart &&
          rate.Denominator <= kMaxRatePart) {
        const double distance{std::abs(
            static_cast<double>(rate.Numerator) / rate.Denominator -
            windows_rate)};
        if (distance < best_distance) {
          best_distance = distance;
          best = &mode;
        }
      }
    }

    if (best) {
      info->m_Format = ImageLoader::DxgiFormatToImageFormat(best->Format);
      info->m_nRefreshRateNumerator =
          static_cast<Rate>(best->RefreshRate.Numerator);
      info->m_nRefreshRateDenominator =
          static_cast<Rate>(best->RefreshRate.Denominator);
    }
  }
}

// Returns the current mode for an adapter: of its output the game window is
// on (see GetAdapterOutput).
void CShaderDeviceMgrDx11::GetCurrentModeInfo(ShaderDisplayMode_t *info,
                                              unsigned adapter_no) const {
  Assert(info->m_nVersion == SHADER_DISPLAY_MODE_VERSION);

  // Default error state, in the adapter format.
  const ImageFormat adapter_format{
      ImageLoader::DxgiFormatToImageFormat(kDxgiAdapterResourceFormat)};
  info->m_nWidth = info->m_nHeight = 0;
  info->m_Format = adapter_format;
  info->m_nRefreshRateNumerator = info->m_nRefreshRateDenominator = 0;

  LOCK_SHADERAPI();

  Assert(m_dxgi_factory && (adapter_no < GetAdapterCount()));

  // dimhotepus: The current mode, as the D3D9 API reports.  Was the highest
  // rate listed at the output desktop size (rates compared by numerator only,
  // 59940/1000 beat 144/1), 0 x 0 when no listed mode had that size (desktop
  // coordinates are DPI scaled for DPI unaware processes), and failures only
  // asserted (uninitialized output desc, mode count of a failed list call).
  // DXGI has no current mode query: size and integer rate from Windows display
  // settings of the output's monitor, the primary one without an output
  // (adapter without outputs, output gone), exact rate from the DXGI list.
  s1::win::com::com_ptr<IDXGIOutput6> output{GetAdapterOutput(adapter_no)};
  DXGI_OUTPUT_DESC1 output_desc{};
  const bool has_output_desc{output && SUCCEEDED(output->GetDesc1(&output_desc))};

  // Warn once per run of failures, again after a success.
  static std::atomic_bool warned{false};

  bool of_output_monitor{false};
  if (GetMonitorCurrentDisplayMode(
          has_output_desc ? output_desc.Monitor : nullptr, adapter_format,
          info, &of_output_monitor)) {
    warned.store(false, std::memory_order_relaxed);

    // Match only the output's own monitor mode: the primary monitor's (the
    // output's monitor went away since GetDesc1) is not in the output's list.
    // Default rate (0 / 0): nothing to match.
    if (of_output_monitor && info->m_nRefreshRateDenominator != 0) {
      MatchCurrentModeRate(output.GetInterfacePtr(), output_desc.Rotation,
                           info);
    }
    return;
  }

  if (!warned.exchange(true, std::memory_order_relaxed)) {
    Warning("Unable to get current display mode of adapter %u. No display mode.\n",
            adapter_no);
  }
}

bool CShaderDeviceMgrDx11::SetAdapter(unsigned adapter_no, int flags) {
  LOCK_SHADERAPI();

  if (flags & MATERIAL_INIT_REFERENCE_RASTERIZER) {
    // Reference rasterizer can't be created on explicit adapter, and is not
    // shipped with Windows anyway.
    Warning("Reference rasterizer is not supported by DirectX 11, ignoring.\n");
  }

  // D3D_DRIVER_TYPE_UNKNOWN is the only one supported when adapter is passed
  // to D3D11CreateDevice.
  g_pShaderDeviceDx11->SetAdapterAndDriver(
      std::clamp(adapter_no, 0U, GetAdapterCount() - 1),
      D3D_DRIVER_TYPE_UNKNOWN);

  if (!g_pShaderDeviceDx11->DetermineHardwareCaps()) return false;

  // DirectX 11 shader API runs only at its own DX level, as stdshader_dx11 has
  // no fallbacks to older shader models.
  const int requested_dx_level{CommandLine()->ParmValue("-dxlevel", kDxLevel)};
  if (requested_dx_level != kDxLevel) {
    Warning("DirectX 11 shader API supports only -dxlevel %d, ignoring %d.\n",
            kDxLevel, requested_dx_level);
  }

  g_pHardwareConfig->SetupHardwareCaps(kDxLevel,
                                       g_pHardwareConfig->ActualCaps());

  g_pShaderDevice = g_pShaderDeviceDx11;

  return true;
}

// Sets the mode
CreateInterfaceFn CShaderDeviceMgrDx11::SetMode(
    void *hwnd, unsigned adapter_no, const ShaderDeviceInfo_t &mode) {
  LOCK_SHADERAPI();

  Assert(adapter_no < GetAdapterCount());

  if (mode.m_nDXLevel != 0 && mode.m_nDXLevel != kDxLevel) {
    DevMsg("DirectX 11 shader API runs at -dxlevel %d, not %d.\n", kDxLevel,
           mode.m_nDXLevel);
  }

  ShaderDeviceInfo_t set_mode = mode;
  set_mode.m_nDXLevel = kDxLevel;

  // Same device and adapter: reconfigure swap chain and scene targets only.
  // Textures, buffers and shaders survive, unlike Direct3D 9 device reset.
  if (g_pShaderDevice == g_pShaderDeviceDx11 &&
      g_pShaderDeviceDx11->IsUsingGraphics() &&
      g_pShaderDeviceDx11->GetCurrentAdapter() == adapter_no) {
    if (g_pShaderDeviceDx11->ReconfigureMode(hwnd, set_mode)) {
      g_pShaderAPI = g_pShaderAPIDx11;
      g_pShaderShadow = g_pShaderShadowDx11;
      return ShaderInterfaceFactory;
    }

    Warning("Unable to reconfigure DirectX 11 swap chain, recreating device.\n");
  }

  if (g_pShaderDeviceDx11->IsUsingGraphics()) {
    // Other adapter (or the swap chain couldn't be reconfigured): new device.
    // Like after device removal the shader API keeps snapshots, shader
    // handles and static buffers, the material system restores the rest.
    g_pShaderDeviceDx11->ReleaseResources();
    if (!g_pShaderDeviceDx11->RecreateDevice(hwnd, adapter_no, set_mode,
                                             false)) {
      return nullptr;
    }

    g_pShaderDevice = g_pShaderDeviceDx11;
    g_pShaderAPI = g_pShaderAPIDx11;
    g_pShaderShadow = g_pShaderShadowDx11;

    g_pShaderDeviceDx11->ReacquireResources();
    return ShaderInterfaceFactory;
  }

  // First mode set: no device yet.
  if (g_pShaderAPI) {
    g_pShaderAPI->OnDeviceShutdown();
    g_pShaderAPI = nullptr;
  }

  if (g_pShaderDevice) {
    g_pShaderDevice->ShutdownDevice();
    g_pShaderDevice = nullptr;
  }

  g_pShaderShadow = nullptr;

  if (!g_pShaderDeviceDx11->InitDevice(hwnd, adapter_no, set_mode)) {
    return nullptr;
  }

  g_pShaderDevice = g_pShaderDeviceDx11;
  g_pShaderAPI = g_pShaderAPIDx11;
  g_pShaderShadow = g_pShaderShadowDx11;

  if (!g_pShaderAPIDx11->OnDeviceInit()) return nullptr;

  return ShaderInterfaceFactory;
}

CShaderDeviceDx11::CShaderDeviceDx11()
    : m_scene_width{0},
      m_scene_height{0},
      m_scene_samples{1, 0},
      m_has_pending_mode{false},
      m_frame_latency_waitable{nullptr},
      m_frame_latency{2},
      m_swap_chain_flags{0},
      m_swap_chain_format{DXGI_FORMAT_UNKNOWN},
      m_swap_chain_color_space{DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709},
      m_output_monitor{nullptr},
      m_display_peak_nits{kDefaultPeakNits},
      m_hdr_output_setting{-1},
      m_is_tearing_supported{false},
      m_is_fullscreen{false},
      m_device_removed_event{nullptr},
      m_device_removed_cookie{0},
      m_is_device_removed{false},
      m_release_resources_refcount{0},
      m_dxgi_adapter_index(UINT_MAX),
      m_d3d_driver_type(D3D_DRIVER_TYPE_UNKNOWN),
      m_d3d_feature_level{D3D_FEATURE_LEVEL_1_0_GENERIC},
      m_is_rendering_occluded{false} {}

CShaderDeviceDx11::~CShaderDeviceDx11() {}

// Sets the mode
bool CShaderDeviceDx11::InitDevice(void *hwnd, unsigned adapter_no,
                                   const ShaderDeviceInfo_t &mode) {
  // Make sure we've been shutdown previously
  if (m_nAdapter != UINT_MAX) {
    Warning(
        "CShaderDeviceDx11::InitDevice: Previous mode %u has not been shut "
        "down!\n",
        m_nAdapter);
    return false;
  }

  LOCK_SHADERAPI();

  const HardwareCaps_t &hardware_caps{
      g_ShaderDeviceMgrDx11.GetHardwareCaps(adapter_no)};
  m_is_tearing_supported = hardware_caps.m_bPresentAllowTearing;

  s1::win::com::com_ptr<IDXGIAdapter4> adapter{
      g_ShaderDeviceMgrDx11.GetAdapter(adapter_no)};
  if (!adapter) return false;

  // To find the adapter again after device removal (its index may change).
  {
    DXGI_ADAPTER_DESC1 adapter_desc;
    m_adapter_luid = SUCCEEDED(adapter->GetDesc1(&adapter_desc))
                         ? adapter_desc.AdapterLuid
                         : LUID{};
  }

  UINT device_flags{0};
#if !defined(NDEBUG)
  device_flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

  win::com::com_ptr<ID3D11Device> device;
  win::com::com_ptr<ID3D11DeviceContext> device_context;

  HRESULT hr{D3D11CreateDevice(adapter, m_d3d_driver_type, nullptr,
                               device_flags, kD3dFeatureLevels,
                               std::size(kD3dFeatureLevels), D3D11_SDK_VERSION,
                               &device, &m_d3d_feature_level, &device_context)};
#if !defined(NDEBUG)
  if (hr == DXGI_ERROR_SDK_COMPONENT_MISSING) {
    // Debug layer is an optional Windows feature ("Graphics Tools").
    Warning(
        "Direct3D 11 debug layer is not installed (Settings > System > "
        "Optional features > Graphics Tools).  Using non-debug device.\n");
    device_flags &= ~D3D11_CREATE_DEVICE_DEBUG;
    hr = D3D11CreateDevice(adapter, m_d3d_driver_type, nullptr, device_flags,
                           kD3dFeatureLevels, std::size(kD3dFeatureLevels),
                           D3D11_SDK_VERSION, &device, &m_d3d_feature_level,
                           &device_context);
  }
#endif
  if (FAILED(hr)) {
    Warning("Unable to create DirectX 11 render device w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

  hr = device.QueryInterface(IID_PPV_ARGS(&m_d3d11_device));
  if (FAILED(hr)) {
    Warning("Unable to query ID3D11Device5 interface w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    ShutdownDevice();
    return false;
  }

  hr = device_context.QueryInterface(IID_PPV_ARGS(&m_d3d11_immediate_context));
  if (FAILED(hr)) {
    Warning("Unable to query ID3D11DeviceContext4 interface w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    ShutdownDevice();
    return false;
  }

  Msg("Created DirectX 11 device (FL %s).\n",
      GetD3DFeatureLevelDescription(m_d3d_feature_level));

// https://walbourn.github.io/dxgi-debug-device/
#ifndef NDEBUG
  if (device_flags & D3D11_CREATE_DEVICE_DEBUG) {
    // Expected D3D11 messages, hidden in both the D3D11 and the DXGI info
    // queues: D3D11 messages reach the debugger output through the DXGI one
    // too (producer DXGI_DEBUG_D3D11).
    D3D11_MESSAGE_ID hide_ids[] = {
        D3D11_MESSAGE_ID_SETPRIVATEDATA_CHANGINGPARAMS,
        // dimhotepus: Valid D3D9 style use: the occlusion query manager
        // re-issues queries whose results it no longer needs without
        // reading them (ResetOcclusionQueryObject, e.g. pixel visibility
        // tests of sprites / lens flares after a view change).
        D3D11_MESSAGE_ID_QUERY_BEGIN_ABANDONING_PREVIOUS_RESULTS,
        // dimhotepus: Depth-only passes (flashlight / shadow depth maps)
        // render with the NULL format color target, which has no D3D11
        // render target view: pixel shaders still run for clip() (alpha
        // tested shadows), their color is discarded like on D3D9.
        D3D11_MESSAGE_ID_DEVICE_DRAW_RENDERTARGETVIEW_NOT_SET,
    };

    s1::win::com::com_ptr<IDXGIInfoQueue> dxgi_info_queue;
    if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgi_info_queue)))) {
      hr = dxgi_info_queue->SetBreakOnSeverity(
          DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR, true);
      Assert(SUCCEEDED(hr));
      hr = dxgi_info_queue->SetBreakOnSeverity(
          DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_CORRUPTION, true);
      Assert(SUCCEEDED(hr));

      // DXGI_DEBUG_D3D11 (d3d11sdklayers.h), local: not in every dxguid.lib.
      constexpr GUID kDxgiDebugD3D11{
          0x4b99317b, 0xac39, 0x4aa6,
          {0xbb, 0x0b, 0xba, 0xa0, 0x47, 0x84, 0x79, 0x8f}};

      DXGI_INFO_QUEUE_MESSAGE_ID dxgi_hide_ids[std::size(hide_ids)];
      for (size_t i = 0; i < std::size(hide_ids); ++i) {
        dxgi_hide_ids[i] = static_cast<DXGI_INFO_QUEUE_MESSAGE_ID>(hide_ids[i]);
      }

      DXGI_INFO_QUEUE_FILTER dxgi_filter = {};
      dxgi_filter.DenyList.NumIDs = static_cast<UINT>(std::size(dxgi_hide_ids));
      dxgi_filter.DenyList.pIDList = dxgi_hide_ids;

      hr = dxgi_info_queue->AddStorageFilterEntries(kDxgiDebugD3D11, &dxgi_filter);
      Assert(SUCCEEDED(hr));
    }

    s1::win::com::com_ptr<ID3D11InfoQueue> d3d11_info_queue;
    hr = m_d3d11_device.QueryInterface(IID_PPV_ARGS(&d3d11_info_queue));
    if (SUCCEEDED(hr)) {
      hr = d3d11_info_queue->SetBreakOnSeverity(
          D3D11_MESSAGE_SEVERITY_CORRUPTION, true);
      Assert(SUCCEEDED(hr));
      hr = d3d11_info_queue->SetBreakOnSeverity(D3D11_MESSAGE_SEVERITY_ERROR,
                                                true);
      Assert(SUCCEEDED(hr));
      // dimhotepus: Break on warnings only with -dx11_break_on_warnings.
      // Port is in progress, warnings are expected.
      hr = d3d11_info_queue->SetBreakOnSeverity(
          D3D11_MESSAGE_SEVERITY_WARNING,
          CommandLine()->HasParm("-dx11_break_on_warnings"));
      Assert(SUCCEEDED(hr));

      D3D11_INFO_QUEUE_FILTER filter = {};
      filter.DenyList.NumIDs = std::size(hide_ids);
      filter.DenyList.pIDList = hide_ids;

      hr = d3d11_info_queue->AddStorageFilterEntries(&filter);
      Assert(SUCCEEDED(hr));
    }
  }
#endif

  RegisterDeviceRemovedEvent();
  m_is_device_removed = false;

  if (!m_present_pass.Init(m_d3d11_device)) {
    Warning("Unable to create DirectX 11 present pass.\n");
    ShutdownDevice();
    return false;
  }

  g_pShaderManagerDx11->Init(m_d3d11_device);

  m_mode = mode;
  m_has_pending_mode = false;
  m_hWnd = hwnd;
  m_nAdapter = m_dxgi_adapter_index = adapter_no;

  m_dxgi_output = FindWindowOutput();
  if (!m_dxgi_output) {
    m_dxgi_output = g_ShaderDeviceMgrDx11.GetAdapterOutput(adapter_no);
  }

  if (!CreateSwapChain(static_cast<HWND>(hwnd))) {
    ShutdownDevice();
    return false;
  }

  unsigned scene_width, scene_height;
  GetSwapChainSize(scene_width, scene_height);
  if (mode.m_DisplayMode.m_nWidth > 0 && mode.m_DisplayMode.m_nHeight > 0) {
    scene_width = mode.m_DisplayMode.m_nWidth;
    scene_height = mode.m_DisplayMode.m_nHeight;
  }

  if (!CreateSceneTargets(scene_width, scene_height)) {
    ShutdownDevice();
    return false;
  }

  BindSceneRenderTargets();

  // This is our current view.
  m_ViewHWnd = hwnd;
  GetWindowSize(m_nWindowWidth, m_nWindowHeight);

  g_pHardwareConfig->SetupHardwareCaps(
      mode, g_ShaderDeviceMgrDx11.GetHardwareCaps(adapter_no));

  // Like D3D9: marks the window as a material system one for the IPC messages
  // instances send when they set their mode.  DX11 has no managed pool and
  // ignores the messages it gets (OtherAppInitializing is the base no-op).
  InstallWindowHook(m_hWnd);

  return true;
}

// Shuts down the mode
void CShaderDeviceDx11::ShutdownDevice() { DestroyDevice(false); }

int CShaderDeviceDx11::ReleaseDeviceShaders() {
  int count{0};

  for (auto i = m_VertexShaderDict.Head(); i != m_VertexShaderDict.InvalidIndex();
       i = m_VertexShaderDict.Next(i)) {
    ReleaseInputLayouts(i);
    count += !!m_VertexShaderDict[i].m_pShader;
    SafeRelease(m_VertexShaderDict[i].m_pShader);
  }

  const auto release = [&count](auto &dict) {
    for (auto i = dict.Head(); i != dict.InvalidIndex(); i = dict.Next(i)) {
      count += !!dict[i].m_pShader;
      SafeRelease(dict[i].m_pShader);
    }
  };
  release(m_GeometryShaderDict);
  release(m_PixelShaderDict);
  release(m_HullShaderDict);
  release(m_DomainShaderDict);
  release(m_ComputeShaderDict);

  return count;
}

void CShaderDeviceDx11::DestroyDevice(bool keep_shader_lookups) {
  LOCK_SHADERAPI();

  if (m_d3d11_immediate_context) {
    m_d3d11_immediate_context->ClearState();
    m_d3d11_immediate_context->Flush();
  }

  DestroySceneTargets();
  DestroySwapChain();

  if (keep_shader_lookups) {
    // Shader handles stay valid, combos are loaded again on the new device.
    g_pShaderManagerDx11->ReleaseDeviceObjects();

    // Not used by the game, created from IShaderBuffer without keeping the
    // byte code: they can't come back.
    if (const int lost{ReleaseDeviceShaders()}; lost > 0) {
      Warning("shaderapidx11: %d shader(s) created with IShaderDevice are "
              "lost with the device.\n",
              lost);
    }
  } else {
    g_pShaderManagerDx11->Shutdown();
  }
  m_present_pass.Shutdown();

  UnregisterDeviceRemovedEvent();

  // Objects released above (swap chain, shaders, scene targets) are destroyed
  // lazily by the immediate context and keep the device referenced until
  // then.  ClearState + Flush destroys them now, before the live object report
  // and the final device release.
  if (m_d3d11_immediate_context) {
    m_d3d11_immediate_context->ClearState();
    m_d3d11_immediate_context->Flush();
  }

  SafeRelease(m_d3d11_immediate_context);
  SafeRelease(m_dxgi_output);

#ifndef NDEBUG
  // Report leaked D3D objects.  Device itself is still alive here.
  if (m_d3d11_device) {
    s1::win::com::com_ptr<ID3D11Debug> d3d11_debug;
    if (SUCCEEDED(m_d3d11_device.QueryInterface(IID_PPV_ARGS(&d3d11_debug)))) {
      // The device refcount includes this ID3D11Debug and m_d3d11_device.
      d3d11_debug->ReportLiveDeviceObjects(D3D11_RLDO_SUMMARY |
                                           D3D11_RLDO_IGNORE_INTERNAL);
    }
  }
#endif

  // Last reference: anything left means leaked D3D objects or references.
  if (m_d3d11_device) {
    const ULONG references{m_d3d11_device.Detach()->Release()};
    if (references) {
      Warning("DirectX 11 device still has %lu reference(s) after shutdown, "
              "D3D objects or references leaked.\n",
              references);
    }
  }

  if (m_hWnd) RemoveWindowHook(m_hWnd);
  m_hWnd = nullptr;
  m_nAdapter = UINT_MAX;
  m_dxgi_adapter_index = UINT_MAX;
  m_has_pending_mode = false;
  m_is_rendering_occluded = false;
  m_output_monitor = nullptr;
  m_hdr_output_setting = -1;
}

// Are we using graphics?
bool CShaderDeviceDx11::IsUsingGraphics() const { return !!m_d3d11_device; }

unsigned CShaderDeviceDx11::GetCurrentAdapter() const {
  return m_dxgi_adapter_index;
}

ImageFormat CShaderDeviceDx11::GetBackBufferFormat() const {
  // Engine back buffer is the scene target, not the swap chain.
  return IMAGE_FORMAT_BGRA8888;
}

void CShaderDeviceDx11::GetBackBufferDimensions(int &width, int &height) const {
  width = static_cast<int>(m_scene_width);
  height = static_cast<int>(m_scene_height);
}

// Use this to spew information about the 3D layer.
void CShaderDeviceDx11::SpewDriverInfo() const {
  LOCK_SHADERAPI();

  MaterialAdapterInfo_t adapter;
  g_pShaderDeviceMgr->GetAdapterInfo(GetCurrentAdapter(), adapter);

  Msg("GPU Driver Info:\nDriver: %s (v. %u.%u)\n",
    adapter.m_pDriverName, adapter.m_nDriverVersionHigh,
    adapter.m_nDriverVersionLow);
  Msg("GPU version %u.%u.%u.%u\n", adapter.m_VendorID, adapter.m_DeviceID,
    adapter.m_SubSysID, adapter.m_Revision);

  // Desktop mode of the adapter output, not game resolution: engine uses it as
  // desktop size (resolution clamps, recommended config, power savings).
  ShaderDisplayMode_t mode;
  g_pShaderDeviceMgr->GetCurrentModeInfo(&mode, m_nAdapter);
  Msg("Desktop display mode: %d x %d @ %.2f Hz (%s)\n", mode.m_nWidth,
    mode.m_nHeight,
    mode.m_nRefreshRateDenominator
        ? static_cast<double>(mode.m_nRefreshRateNumerator) /
              mode.m_nRefreshRateDenominator
        : 0.0,
    ImageLoader::GetName(mode.m_Format));

  // Game back buffer (scene target) and swap chain.
  Msg("Back buffer: %u x %u, %ux MSAA (quality %u), %s\n", m_scene_width,
    m_scene_height, m_scene_samples.Count, m_scene_samples.Quality,
    m_mode.m_bWindowed ? "windowed" : "exclusive fullscreen");

  if (m_dxgi_swap_chain) {
    DXGI_SWAP_CHAIN_DESC1 swap_chain_desc;
    if (SUCCEEDED(m_dxgi_swap_chain->GetDesc1(&swap_chain_desc))) {
      Msg("Swap chain: %u x %u, %u buffers, format %s, %s, %s%s\n",
        swap_chain_desc.Width, swap_chain_desc.Height,
        swap_chain_desc.BufferCount,
        ImageLoader::GetName(
            ImageLoader::DxgiFormatToImageFormat(swap_chain_desc.Format)),
        IsHdrOutputActive() ? "HDR scRGB" : "SDR",
        m_is_fullscreen ? "exclusive" : "flip",
        m_is_tearing_supported ? ", tearing supported" : "");
    }
  }

  Msg("Size of Texture Memory: %zu KiB\n",
    g_pHardwareConfig->Caps().m_TextureMemorySize / 1024);

  Msg("vendor id: 0x%x\n", g_pHardwareConfig->ActualCaps().m_VendorID);
  Msg("device id: 0x%x\n", g_pHardwareConfig->ActualCaps().m_DeviceID);

  Msg("SHADERAPI CAPS:\n");
  Msg("m_NumSamplers: %d\n", g_pHardwareConfig->Caps().m_NumSamplers);
  Msg("m_NumTextureStages: %d\n",
    g_pHardwareConfig->Caps().m_NumTextureStages);
  Msg("m_HasSetDeviceGammaRamp: %s\n",
    g_pHardwareConfig->Caps().m_HasSetDeviceGammaRamp ? "yes" : "no");
  Msg("m_SupportsVertexShaders (1.1): %s\n",
    g_pHardwareConfig->Caps().m_SupportsVertexShaders ? "yes" : "no");
  Msg("m_SupportsVertexShaders_2_0: %s\n",
    g_pHardwareConfig->Caps().m_SupportsVertexShaders_2_0 ? "yes" : "no");
  Msg("m_SupportsPixelShaders (1.1): %s\n",
    g_pHardwareConfig->Caps().m_SupportsPixelShaders ? "yes" : "no");
  Msg("m_SupportsPixelShaders_1_4: %s\n",
    g_pHardwareConfig->Caps().m_SupportsPixelShaders_1_4 ? "yes" : "no");
  Msg("m_SupportsPixelShaders_2_0: %s\n",
    g_pHardwareConfig->Caps().m_SupportsPixelShaders_2_0 ? "yes" : "no");
  Msg("m_SupportsPixelShaders_2_b: %s\n",
    g_pHardwareConfig->Caps().m_SupportsPixelShaders_2_b ? "yes" : "no");
  Msg("m_SupportsHullShaders: %s\n",
    g_pHardwareConfig->Caps().m_SupportsHullShaders ? "yes" : "no");
  Msg("m_SupportsDomainShaders: %s\n",
    g_pHardwareConfig->Caps().m_SupportsDomainShaders ? "yes" : "no");
  Msg("m_SupportsComputeShaders: %s\n",
    g_pHardwareConfig->Caps().m_SupportsComputeShaders ? "yes" : "no");
  Msg("m_SupportsShaderModel_3_0: %s\n",
    g_pHardwareConfig->Caps().m_SupportsShaderModel_3_0 ? "yes" : "no");
  Msg("m_SupportsShaderModel_4_0: %s\n",
    g_pHardwareConfig->Caps().m_SupportsShaderModel_4_0 ? "yes" : "no");
  Msg("m_SupportsShaderModel_5_0: %s\n",
    g_pHardwareConfig->Caps().m_SupportsShaderModel_5_0 ? "yes" : "no");
  Msg("m_SupportsShaderModel_5_1: %s\n",
    g_pHardwareConfig->Caps().m_SupportsShaderModel_5_1 ? "yes" : "no");
  Msg("m_SupportsShaderModel_6_0: %s\n",
    g_pHardwareConfig->Caps().m_SupportsShaderModel_6_0 ? "yes" : "no");

  switch (g_pHardwareConfig->Caps().m_SupportsCompressedTextures) {
    case COMPRESSED_TEXTURES_ON:
      Msg("m_SupportsCompressedTextures: COMPRESSED_TEXTURES_ON\n");
      break;
    case COMPRESSED_TEXTURES_OFF:
      Msg("m_SupportsCompressedTextures: COMPRESSED_TEXTURES_OFF\n");
      break;
    case COMPRESSED_TEXTURES_NOT_INITIALIZED:
      Msg(
          "m_SupportsCompressedTextures: "
          "COMPRESSED_TEXTURES_NOT_INITIALIZED\n");
      break;
    default:
      Assert(0);
      break;
  }
  Msg("m_SupportsCompressedVertices: %d\n",
    g_pHardwareConfig->Caps().m_SupportsCompressedVertices);
  Msg("m_bSupportsAnisotropicFiltering: %s\n",
    g_pHardwareConfig->Caps().m_bSupportsAnisotropicFiltering ? "yes" : "no");
  Msg("m_nMaxAnisotropy: %d\n", g_pHardwareConfig->Caps().m_nMaxAnisotropy);
  Msg("m_MaxTextureWidth: %d\n",
    g_pHardwareConfig->Caps().m_MaxTextureWidth);
  Msg("m_MaxTextureHeight: %d\n",
    g_pHardwareConfig->Caps().m_MaxTextureHeight);
  Msg("m_MaxTextureAspectRatio: %d\n",
    g_pHardwareConfig->Caps().m_MaxTextureAspectRatio);
  Msg("m_MaxPrimitiveCount: %u\n",
    g_pHardwareConfig->Caps().m_MaxPrimitiveCount);
  Msg("m_ZBiasAndSlopeScaledDepthBiasSupported: %s\n",
    g_pHardwareConfig->Caps().m_ZBiasAndSlopeScaledDepthBiasSupported
      ? "yes"
      : "no");
  Msg("m_SupportsMipmapping: %s\n",
    g_pHardwareConfig->Caps().m_SupportsMipmapping ? "yes" : "no");
  Msg("m_SupportsOverbright: %s\n",
    g_pHardwareConfig->Caps().m_SupportsOverbright ? "yes" : "no");
  Msg("m_SupportsCubeMaps: %s\n",
    g_pHardwareConfig->Caps().m_SupportsCubeMaps ? "yes" : "no");
  Msg("m_NumPixelShaderConstants: %d\n",
    g_pHardwareConfig->Caps().m_NumPixelShaderConstants);
  Msg("m_NumVertexShaderConstants: %d\n",
    g_pHardwareConfig->Caps().m_NumVertexShaderConstants);
  Msg("m_NumBooleanVertexShaderConstants: %d\n",
    g_pHardwareConfig->Caps().m_NumBooleanVertexShaderConstants);
  Msg("m_NumIntegerVertexShaderConstants: %d\n",
    g_pHardwareConfig->Caps().m_NumIntegerVertexShaderConstants);
  Msg("m_TextureMemorySize: %zu\n",
    g_pHardwareConfig->Caps().m_TextureMemorySize);
  Msg("m_MaxNumLights: %d\n", g_pHardwareConfig->Caps().m_MaxNumLights);
  Msg("m_SupportsHardwareLighting: %s\n",
    g_pHardwareConfig->Caps().m_SupportsHardwareLighting ? "yes" : "no");
  Msg("m_MaxBlendMatrices: %d\n",
    g_pHardwareConfig->Caps().m_MaxBlendMatrices);
  Msg("m_MaxBlendMatrixIndices: %d\n",
    g_pHardwareConfig->Caps().m_MaxBlendMatrixIndices);
  Msg("m_MaxVertexShaderBlendMatrices: %d\n",
    g_pHardwareConfig->Caps().m_MaxVertexShaderBlendMatrices);
  Msg("m_SupportsMipmappedCubemaps: %s\n",
    g_pHardwareConfig->Caps().m_SupportsMipmappedCubemaps ? "yes" : "no");
  Msg("m_SupportsNonPow2Textures: %s\n",
    g_pHardwareConfig->Caps().m_SupportsNonPow2Textures ? "yes" : "no");
  Msg("m_nDXSupportLevel: %d\n",
    g_pHardwareConfig->Caps().m_nDXSupportLevel);
  Msg("m_PreferDynamicTextures: %s\n",
    g_pHardwareConfig->Caps().m_PreferDynamicTextures ? "yes" : "no");
  Msg("m_HasProjectedBumpEnv: %s\n",
    g_pHardwareConfig->Caps().m_HasProjectedBumpEnv ? "yes" : "no");
  Msg("m_MaxUserClipPlanes: %d\n",
    g_pHardwareConfig->Caps().m_MaxUserClipPlanes);
  Msg("m_SupportsSRGB: %s\n",
    g_pHardwareConfig->Caps().m_SupportsSRGB ? "yes" : "no");
  switch (g_pHardwareConfig->Caps().m_HDRType) {
    case HDR_TYPE_NONE:
      Msg("m_HDRType: HDR_TYPE_NONE\n");
      break;
    case HDR_TYPE_INTEGER:
      Msg("m_HDRType: HDR_TYPE_INTEGER\n");
      break;
    case HDR_TYPE_FLOAT:
      Msg("m_HDRType: HDR_TYPE_FLOAT\n");
      break;
    default:
      Assert(0);
      break;
  }
  Msg("m_bSupportsSpheremapping: %s\n",
    g_pHardwareConfig->Caps().m_bSupportsSpheremapping ? "yes" : "no");
  Msg("m_UseFastClipping: %s\n",
    g_pHardwareConfig->Caps().m_UseFastClipping ? "yes" : "no");
  Msg("m_pShaderDLL: %s\n", g_pHardwareConfig->Caps().m_pShaderDLL);
  Msg("m_bNeedsATICentroidHack: %s\n",
    g_pHardwareConfig->Caps().m_bNeedsATICentroidHack ? "yes" : "no");
  Msg("m_bDisableShaderOptimizations: %s\n",
    g_pHardwareConfig->Caps().m_bDisableShaderOptimizations ? "yes" : "no");
  Msg("m_bColorOnSecondStream: %s\n",
    g_pHardwareConfig->Caps().m_bColorOnSecondStream ? "yes" : "no");
  Msg("m_MaxSimultaneousRenderTargets: %d\n",
    g_pHardwareConfig->Caps().m_MaxSimultaneousRenderTargets);

  Msg("m_bPresentAllowTearing: %s\n",
    g_pHardwareConfig->Caps().m_bPresentAllowTearing ? "yes" : "no");
}

// Swap buffers
void CShaderDeviceDx11::Present() {
  LOCK_SHADERAPI();

  if (m_is_device_removed || !m_dxgi_swap_chain) return;

  // Draw buffered primitives first.
  if (g_pShaderAPIDx11) {
    g_pShaderAPIDx11->FlushBufferedPrimitives();
  }

  ID3D11DeviceContext4 *context{m_d3d11_immediate_context};

  if (!m_is_rendering_occluded) {
    if (m_scene_samples.Count > 1) {
      context->ResolveSubresource(m_scene_resolved, 0, m_scene_color, 0,
                                  kSceneColorFormat);
    }

    DXGI_SWAP_CHAIN_DESC1 swap_chain_desc;
    if (SUCCEEDED(m_dxgi_swap_chain->GetDesc1(&swap_chain_desc))) {
      m_present_pass.Draw(context, m_scene_present_srv, m_swap_chain_rtv,
                          swap_chain_desc.Width, swap_chain_desc.Height,
                          GetPresentPassParams());
    }
  }

  // For the flip model:
  // 0 - Cancel the remaining time on the previously presented frame and
  // discard this frame if a newer frame is queued.
  // 1 through 4 - Synchronize presentation for at least n vertical blanks.
  // Read live: the material system changes the video mode for a vsync toggle
  // only in fullscreen (D3D9 needs a reset), and DX11 picks it up per Present
  // in every mode.
  const bool is_vsync{ShaderUtil() ? ShaderUtil()->GetConfig().WaitForVSync()
                                   : m_mode.m_bWaitForVSync};
  const UINT sync_interval{is_vsync ? 1U : 0U};

  UINT present_flags{0};
  if (m_is_rendering_occluded) {
    present_flags |= DXGI_PRESENT_TEST;
  } else if (!is_vsync && m_is_tearing_supported && !m_is_fullscreen) {
    // Variable refresh rate displays need tearing.  Not allowed in exclusive
    // fullscreen.
    present_flags |= DXGI_PRESENT_ALLOW_TEARING;
  }

  // For now update entire frame.
  DXGI_PRESENT_PARAMETERS present_params = {};
  const HRESULT hr{m_dxgi_swap_chain->Present1(sync_interval, present_flags,
                                               &present_params)};
  if (hr == DXGI_STATUS_OCCLUDED) {
    // There is a window covering our entire rendering area.
    // Don't render until we're visible again.
    m_is_rendering_occluded = true;
  } else if (IsDeviceRemovedError(hr)) {
    HandleDeviceRemoved(hr, false);
    return;
  } else if (SUCCEEDED(hr)) {
    // Now that we're no longer occluded allow us to render again.
    m_is_rendering_occluded = false;
  } else {
    Warning("IDXGISwapChain1::Present1 failed w/e %s.\n",
            s1::win::com::com_error_category().message(hr).c_str());
  }

  // Dynamic buffers start from the beginning (discard) each frame, like
  // D3D9.
  MeshMgr()->DiscardVertexBuffers();

  // Present pass changed render targets and pipeline state.
  BindSceneRenderTargets();
  g_pShaderAPIDx11->InvalidateDeviceState();

  ApplyPendingVideoModeChange();
}

// Camma ramp
void CShaderDeviceDx11::SetHardwareGammaRamp(float fGamma,
                                             float fGammaTVRangeMin,
                                             float fGammaTVRangeMax,
                                             float fGammaTVExponent,
                                             bool bTVEnabled) {
  DevMsg(2, "CShaderDeviceDx11::SetHardwareGammaRamp( %f )\n", fGamma);

  // DXGI gamma control works only in exclusive fullscreen and changes the
  // whole display.  Present pass applies the same curve in all window modes.
  m_gamma_ramp.gamma = fGamma;
  m_gamma_ramp.tv_range_min = fGammaTVRangeMin;
  m_gamma_ramp.tv_range_max = fGammaTVRangeMax;
  m_gamma_ramp.tv_exponent = fGammaTVExponent;
  m_gamma_ramp.is_tv_enabled = bTVEnabled;
}

// Compiles all manner of shaders.
IShaderBuffer *CShaderDeviceDx11::CompileShader(const char *program,
                                                size_t program_size,
                                                const char *shader_version) {
  unsigned compile_flags = D3DCOMPILE_AVOID_FLOW_CONTROL;
  compile_flags |= D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY;

#ifndef NDEBUG
  compile_flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_OPTIMIZATION_LEVEL0;
#else
  compile_flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

  s1::win::com::com_ptr<ID3DBlob> compiled_shader, error_messages;
  HRESULT hr = D3DCompile(program, program_size, nullptr, nullptr, nullptr,
                          "main", shader_version, compile_flags, 0,
                          &compiled_shader, &error_messages);

  if (FAILED(hr)) {
    if (auto *error = error_messages ? static_cast<const char *>(
                                           error_messages->GetBufferPointer())
                                     : nullptr;
        error) {
      Warning(
          "Vertex shader:\n\n%s\n\ncompilation failed! Reported the "
          "following "
          "errors:\n%s\n",
          program, error);
    }

    return nullptr;
  }

  // NOTE: This uses small block heap allocator; so I'm not going
  // to bother creating a memory pool.
  return new CShaderBuffer(std::move(compiled_shader));
}

// Release input layouts
void CShaderDeviceDx11::ReleaseInputLayouts(VertexShaderIndex_t nIndex) {
  InputLayoutDict_t &dict = m_VertexShaderDict[nIndex].m_InputLayouts;
  unsigned short it = dict.FirstInorder();
  while (it != dict.InvalidIndex()) {
    SafeRelease(dict[it].m_pInputLayout);
    it = dict.NextInorder(it);
  }
}

// Create, destroy vertex shader
VertexShaderHandle_t CShaderDeviceDx11::CreateVertexShader(
    IShaderBuffer *pShaderBuffer) {
  // Create the vertex shader
  s1::win::com::com_ptr<ID3D11VertexShader> pShader;
  HRESULT hr = m_d3d11_device->CreateVertexShader(
      pShaderBuffer->GetBits(), pShaderBuffer->GetSize(), nullptr, &pShader);
  if (FAILED(hr) || !pShader) return VERTEX_SHADER_HANDLE_INVALID;

  s1::win::com::com_ptr<ID3D11ShaderReflection> pInfo;
  hr = D3DReflect(pShaderBuffer->GetBits(), pShaderBuffer->GetSize(),
                  IID_PPV_ARGS(&pInfo));
  if (FAILED(hr) || !pInfo) return VERTEX_SHADER_HANDLE_INVALID;

  // Insert the shader into the dictionary of shaders
  VertexShaderIndex_t i = m_VertexShaderDict.AddToTail();
  VertexShader_t &dict = m_VertexShaderDict[i];
  dict.m_pShader = std::move(pShader);
  dict.m_pInfo = std::move(pInfo);
  dict.m_nByteCodeLen = pShaderBuffer->GetSize();
  dict.m_pByteCode = new unsigned char[dict.m_nByteCodeLen];
  memcpy(dict.m_pByteCode, pShaderBuffer->GetBits(), dict.m_nByteCodeLen);
  return (VertexShaderHandle_t)i;
}

void CShaderDeviceDx11::DestroyVertexShader(VertexShaderHandle_t hShader) {
  if (hShader == VERTEX_SHADER_HANDLE_INVALID) return;

  g_pShaderAPIDx11->Unbind(hShader);

  auto i = (VertexShaderIndex_t)hShader;
  VertexShader_t &dict = m_VertexShaderDict[i];
  SafeRelease(dict.m_pShader);
  SafeRelease(dict.m_pInfo);
  delete[] dict.m_pByteCode;
  ReleaseInputLayouts(i);
  m_VertexShaderDict.Remove(i);
}

// Create, destroy geometry shader
GeometryShaderHandle_t CShaderDeviceDx11::CreateGeometryShader(
    IShaderBuffer *pShaderBuffer) {
  // Create the geometry shader
  s1::win::com::com_ptr<ID3D11GeometryShader> pShader;
  HRESULT hr = m_d3d11_device->CreateGeometryShader(
      pShaderBuffer->GetBits(), pShaderBuffer->GetSize(), nullptr, &pShader);
  if (FAILED(hr) || !pShader) return GEOMETRY_SHADER_HANDLE_INVALID;

  s1::win::com::com_ptr<ID3D11ShaderReflection> pInfo;
  hr = D3DReflect(pShaderBuffer->GetBits(), pShaderBuffer->GetSize(),
                  IID_PPV_ARGS(&pInfo));
  if (FAILED(hr) || !pInfo) return GEOMETRY_SHADER_HANDLE_INVALID;

  // Insert the shader into the dictionary of shaders
  GeometryShaderIndex_t i = m_GeometryShaderDict.AddToTail();
  m_GeometryShaderDict[i].m_pShader = std::move(pShader);
  m_GeometryShaderDict[i].m_pInfo = std::move(pInfo);
  return (GeometryShaderHandle_t)i;
}

void CShaderDeviceDx11::DestroyGeometryShader(GeometryShaderHandle_t hShader) {
  if (hShader == GEOMETRY_SHADER_HANDLE_INVALID) return;

  g_pShaderAPIDx11->Unbind(hShader);

  auto i = (GeometryShaderIndex_t)hShader;
  SafeRelease(m_GeometryShaderDict[i].m_pShader);
  SafeRelease(m_GeometryShaderDict[i].m_pInfo);
  m_GeometryShaderDict.Remove(i);
}

// Create, destroy pixel shader
PixelShaderHandle_t CShaderDeviceDx11::CreatePixelShader(
    IShaderBuffer *pShaderBuffer) {
  // Create the pixel shader
  s1::win::com::com_ptr<ID3D11PixelShader> pShader;
  HRESULT hr = m_d3d11_device->CreatePixelShader(
      pShaderBuffer->GetBits(), pShaderBuffer->GetSize(), nullptr, &pShader);
  if (FAILED(hr) || !pShader) return PIXEL_SHADER_HANDLE_INVALID;

  s1::win::com::com_ptr<ID3D11ShaderReflection> pInfo;
  hr = D3DReflect(pShaderBuffer->GetBits(), pShaderBuffer->GetSize(),
                  IID_PPV_ARGS(&pInfo));
  if (FAILED(hr) || !pInfo) return PIXEL_SHADER_HANDLE_INVALID;

  // Insert the shader into the dictionary of shaders
  PixelShaderIndex_t i = m_PixelShaderDict.AddToTail();
  m_PixelShaderDict[i].m_pShader = std::move(pShader);
  m_PixelShaderDict[i].m_pInfo = std::move(pInfo);
  return (PixelShaderHandle_t)i;
}

void CShaderDeviceDx11::DestroyPixelShader(PixelShaderHandle_t hShader) {
  if (hShader == PIXEL_SHADER_HANDLE_INVALID) return;

  g_pShaderAPIDx11->Unbind(hShader);

  auto i = (PixelShaderIndex_t)hShader;
  SafeRelease(m_PixelShaderDict[i].m_pShader);
  SafeRelease(m_PixelShaderDict[i].m_pInfo);
  m_PixelShaderDict.Remove(i);
}

// Create, destroy hull shader
HullShaderHandle_t CShaderDeviceDx11::CreateHullShader(
    IShaderBuffer *pShaderBuffer) {
  // Create the hull shader
  s1::win::com::com_ptr<ID3D11HullShader> pShader;
  HRESULT hr = m_d3d11_device->CreateHullShader(
      pShaderBuffer->GetBits(), pShaderBuffer->GetSize(), nullptr, &pShader);
  if (FAILED(hr) || !pShader) return HULL_SHADER_HANDLE_INVALID;

  s1::win::com::com_ptr<ID3D11ShaderReflection> pInfo;
  hr = D3DReflect(pShaderBuffer->GetBits(), pShaderBuffer->GetSize(),
                  IID_PPV_ARGS(&pInfo));
  if (FAILED(hr) || !pInfo) return HULL_SHADER_HANDLE_INVALID;

  // Insert the shader into the dictionary of shaders
  auto i = m_HullShaderDict.AddToTail();
  m_HullShaderDict[i].m_pShader = std::move(pShader);
  m_HullShaderDict[i].m_pInfo = std::move(pInfo);
  return (HullShaderHandle_t)i;
}

void CShaderDeviceDx11::DestroyHullShader(HullShaderHandle_t hShader) {
  if (hShader == HULL_SHADER_HANDLE_INVALID) return;

  g_pShaderAPIDx11->Unbind(hShader);

  auto i = (HullShaderIndex_t)hShader;
  SafeRelease(m_HullShaderDict[i].m_pShader);
  SafeRelease(m_HullShaderDict[i].m_pInfo);
  m_HullShaderDict.Remove(i);
}

DomainShaderHandle_t CShaderDeviceDx11::CreateDomainShader(
    IShaderBuffer *pShaderBuffer) {
  // Create the domain shader
  s1::win::com::com_ptr<ID3D11DomainShader> pShader;
  HRESULT hr = m_d3d11_device->CreateDomainShader(
      pShaderBuffer->GetBits(), pShaderBuffer->GetSize(), nullptr, &pShader);
  if (FAILED(hr) || !pShader) return DOMAIN_SHADER_HANDLE_INVALID;

  s1::win::com::com_ptr<ID3D11ShaderReflection> pInfo;
  hr = D3DReflect(pShaderBuffer->GetBits(), pShaderBuffer->GetSize(),
                  IID_PPV_ARGS(&pInfo));
  if (FAILED(hr) || !pInfo) return DOMAIN_SHADER_HANDLE_INVALID;

  // Insert the shader into the dictionary of shaders
  DomainShaderIndex_t i = m_DomainShaderDict.AddToTail();
  m_DomainShaderDict[i].m_pShader = std::move(pShader);
  m_DomainShaderDict[i].m_pInfo = std::move(pInfo);
  return (DomainShaderHandle_t)i;
}

void CShaderDeviceDx11::DestroyDomainShader(DomainShaderHandle_t hShader) {
  if (hShader == DOMAIN_SHADER_HANDLE_INVALID) return;

  g_pShaderAPIDx11->Unbind(hShader);

  auto i = (DomainShaderIndex_t)hShader;
  SafeRelease(m_DomainShaderDict[i].m_pShader);
  SafeRelease(m_DomainShaderDict[i].m_pInfo);
  m_DomainShaderDict.Remove(i);
}

ComputeShaderHandle_t CShaderDeviceDx11::CreateComputeShader(
    IShaderBuffer *pShaderBuffer) {
  // Create the compute shader
  s1::win::com::com_ptr<ID3D11ComputeShader> pShader;
  HRESULT hr = m_d3d11_device->CreateComputeShader(
      pShaderBuffer->GetBits(), pShaderBuffer->GetSize(), nullptr, &pShader);
  if (FAILED(hr) || !pShader) return COMPUTE_SHADER_HANDLE_INVALID;

  s1::win::com::com_ptr<ID3D11ShaderReflection> pInfo;
  hr = D3DReflect(pShaderBuffer->GetBits(), pShaderBuffer->GetSize(),
                  IID_PPV_ARGS(&pInfo));
  if (FAILED(hr) || !pInfo) return COMPUTE_SHADER_HANDLE_INVALID;

  // Insert the shader into the dictionary of shaders
  ComputeShaderIndex_t i = m_ComputeShaderDict.AddToTail();
  m_ComputeShaderDict[i].m_pShader = std::move(pShader);
  m_ComputeShaderDict[i].m_pInfo = std::move(pInfo);
  return (ComputeShaderHandle_t)i;
}

void CShaderDeviceDx11::DestroyComputeShader(ComputeShaderHandle_t hShader) {
  if (hShader == COMPUTE_SHADER_HANDLE_INVALID) return;

  g_pShaderAPIDx11->Unbind(hShader);

  auto i = (ComputeShaderIndex_t)hShader;
  SafeRelease(m_ComputeShaderDict[i].m_pShader);
  SafeRelease(m_ComputeShaderDict[i].m_pInfo);
  m_ComputeShaderDict.Remove(i);
}

// Finds or creates an input layout for a given vertex shader + stream format
ID3D11InputLayout *CShaderDeviceDx11::GetInputLayout(
    VertexShaderHandle_t hShader, VertexFormat_t format) {
  if (hShader == VERTEX_SHADER_HANDLE_INVALID) return {};

  // FIXME: VertexFormat_t is not the appropriate way of specifying this
  // because it has no stream information
  InputLayout_t insert;
  insert.m_VertexFormat = format;

  auto i = (VertexShaderIndex_t)hShader;
  InputLayoutDict_t &dict = m_VertexShaderDict[i].m_InputLayouts;
  auto hIndex = dict.Find(insert);
  if (hIndex != dict.InvalidIndex()) return dict[hIndex].m_pInputLayout;

  VertexShader_t &shader = m_VertexShaderDict[i];
  insert.m_pInputLayout =
      std::move(CreateInputLayout(format, 0, m_d3d11_device, shader.m_pInfo,
                                  shader.m_pByteCode, shader.m_nByteCodeLen));
  dict.Insert(insert);
  return insert.m_pInputLayout;
}

// Creates/destroys Mesh
IMesh *CShaderDeviceDx11::CreateStaticMesh(VertexFormat_t vertexFormat,
                                           const char *pBudgetGroup,
                                           IMaterial *pMaterial) {
  LOCK_SHADERAPI();
  return MeshMgr()->CreateStaticMesh(vertexFormat, pBudgetGroup, pMaterial);
}

void CShaderDeviceDx11::DestroyStaticMesh(IMesh *pMesh) {
  LOCK_SHADERAPI();
  MeshMgr()->DestroyStaticMesh(pMesh);
}

// Creates/destroys vertex buffers + index buffers
IVertexBuffer *CShaderDeviceDx11::CreateVertexBuffer(ShaderBufferType_t type,
                                                     VertexFormat_t fmt,
                                                     int nVertexCount,
                                                     const char *pBudgetGroup) {
  LOCK_SHADERAPI();
  return MeshMgr()->CreateVertexBuffer(type, fmt, nVertexCount, pBudgetGroup);
}

void CShaderDeviceDx11::DestroyVertexBuffer(IVertexBuffer *vertex_buffer) {
  LOCK_SHADERAPI();
  MeshMgr()->DestroyVertexBuffer(vertex_buffer);
}

IIndexBuffer *CShaderDeviceDx11::CreateIndexBuffer(ShaderBufferType_t type,
                                                   MaterialIndexFormat_t fmt,
                                                   int nIndexCount,
                                                   const char *pBudgetGroup) {
  LOCK_SHADERAPI();
  return MeshMgr()->CreateIndexBuffer(type, fmt, nIndexCount, pBudgetGroup);
}

void CShaderDeviceDx11::DestroyIndexBuffer(IIndexBuffer *index_buffer) {
  LOCK_SHADERAPI();
  MeshMgr()->DestroyIndexBuffer(index_buffer);
}

IVertexBuffer *CShaderDeviceDx11::GetDynamicVertexBuffer(
    int nStreamID, VertexFormat_t vertexFormat, bool bBuffered) {
  LOCK_SHADERAPI();
  return MeshMgr()->GetDynamicVertexBuffer(nStreamID, vertexFormat, bBuffered);
}

IIndexBuffer *CShaderDeviceDx11::GetDynamicIndexBuffer(
    MaterialIndexFormat_t fmt, bool bBuffered) {
  LOCK_SHADERAPI();
  return MeshMgr()->GetDynamicIndexBuffer(fmt, bBuffered);
}

const char *CShaderDeviceDx11::GetDisplayDeviceName() {
  if (m_display_device_name.IsEmpty()) {
    s1::win::com::com_ptr<IDXGIOutput6> pOutput{
        g_ShaderDeviceMgrDx11.GetAdapterOutput(m_dxgi_adapter_index)};
    if (pOutput) {
      DXGI_OUTPUT_DESC1 desc;
      HRESULT hr{pOutput->GetDesc1(&desc)};
      if (FAILED(hr)) {
        Assert(false);
        V_wcscpy_safe(desc.DeviceName, L"Unknown");
      }

      char deviceName[std::size(desc.DeviceName)];
      Q_UnicodeToUTF8(desc.DeviceName, deviceName, sizeof(deviceName));

      m_display_device_name = deviceName;
    }
  }
  return m_display_device_name.Get();
}

// Swap chain buffer count, same as Direct3D 9 shader API for the same mode.
// DXGI BufferCount counts all buffers of the swap chain, including the one on
// screen, and adds no front buffer on top.  Engine m_nBackBufferCount is
// D3D9 BackBufferCount: 2 for D3DSWAPEFFECT_FLIPEX, which also has no separate
// front buffer, so the values map 1:1.  1 (D3D9 COPY / DISCARD) is raised to
// 2, the flip model minimum.
[[nodiscard]] UINT GetSwapChainBufferCount(const ShaderDeviceInfo_t &mode) {
  return static_cast<UINT>(std::clamp(mode.m_nBackBufferCount, 2,
                                      DXGI_MAX_SWAP_CHAIN_BUFFERS));
}

void CShaderDeviceDx11::GetSwapChainSize(unsigned &width,
                                         unsigned &height) const {
  width = static_cast<unsigned>(std::max(m_mode.m_DisplayMode.m_nWidth, 0));
  height = static_cast<unsigned>(std::max(m_mode.m_DisplayMode.m_nHeight, 0));

  // Exclusive fullscreen buffers must match the display mode DXGI switched
  // to (the closest one to the requested, see ApplyFullscreenState): flip
  // model doesn't scale them.
  if (!m_mode.m_bWindowed && m_is_fullscreen && m_fullscreen_target_width &&
      m_fullscreen_target_height) {
    width = m_fullscreen_target_width;
    height = m_fullscreen_target_height;
  }

  // Windowed swap chain follows window client area.
  if (m_mode.m_bWindowed && m_hWnd) {
    RECT client;
    if (::GetClientRect(static_cast<HWND>(m_hWnd), &client) &&
        client.right > client.left && client.bottom > client.top) {
      width = static_cast<unsigned>(client.right - client.left);
      height = static_cast<unsigned>(client.bottom - client.top);
    }
  }

  width = std::max(width, 1U);
  height = std::max(height, 1U);
}

bool CShaderDeviceDx11::CreateSwapChain(HWND hwnd) {
  Assert(!m_dxgi_swap_chain);

  // Swap chain must be created by the factory which created device adapter.
  win::com::com_ptr<IDXGIDevice> dxgi_device;
  HRESULT hr{m_d3d11_device.QueryInterface(IID_PPV_ARGS(&dxgi_device))};
  if (FAILED(hr)) {
    Warning("Unable to query IDXGIDevice w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

  win::com::com_ptr<IDXGIAdapter> dxgi_adapter;
  hr = dxgi_device->GetAdapter(&dxgi_adapter);
  if (FAILED(hr)) {
    Warning("Unable to get DXGI adapter w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

  win::com::com_ptr<IDXGIFactory2> factory;
  hr = dxgi_adapter->GetParent(IID_PPV_ARGS(&factory));
  if (FAILED(hr)) {
    Warning("Unable to get DXGI factory w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

  unsigned width, height;
  GetSwapChainSize(width, height);

  // Start as SDR, UpdateOutputColorSpace switches to HDR when needed.
  m_swap_chain_format = kSdrSwapChainFormat;
  m_swap_chain_flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
  // Swap chains with a frame latency waitable object can't enter exclusive
  // fullscreen (DXGI ERROR #212).  Windowed / borderless swap chains throttle
  // the CPU with it, exclusive fullscreen ones use the device frame latency.
  // The flag can't change after creation: ReconfigureMode recreates the swap
  // chain when the windowed state changes.
  if (m_mode.m_bWindowed)
    m_swap_chain_flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
  // It is recommended to always use the tearing flag when it is supported.
  if (m_is_tearing_supported)
    m_swap_chain_flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

  DXGI_SWAP_CHAIN_DESC1 desc{};
  desc.Width = width;
  desc.Height = height;
  desc.Format = m_swap_chain_format;
  desc.Stereo = FALSE;
  // DXGI_SWAP_EFFECT_FLIP_* support Count == 1 and Quality == 0 only.  AA is
  // done in the scene target and resolved in Present.
  desc.SampleDesc.Count = 1;
  desc.SampleDesc.Quality = 0;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = GetSwapChainBufferCount(m_mode);
  desc.Scaling = DXGI_SCALING_STRETCH;
  desc.SwapEffect = m_mode.m_bUsingPartialPresentation
                        // Persist back buffer contents after Present1.
                        ? DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
                        // Discard back buffer contents after Present1.
                        : DXGI_SWAP_EFFECT_FLIP_DISCARD;
  desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  desc.Flags = m_swap_chain_flags;

  // Always create windowed, exclusive fullscreen is entered later with
  // SetFullscreenState as recommended for flip model.
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen_desc{};
  fullscreen_desc.RefreshRate.Numerator =
      m_mode.m_DisplayMode.m_nRefreshRateNumerator;
  fullscreen_desc.RefreshRate.Denominator =
      m_mode.m_DisplayMode.m_nRefreshRateDenominator;
  fullscreen_desc.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;
  fullscreen_desc.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
  fullscreen_desc.Windowed = TRUE;

  win::com::com_ptr<IDXGISwapChain1> swap_chain;
  hr = factory->CreateSwapChainForHwnd(m_d3d11_device, hwnd, &desc,
                                       &fullscreen_desc, nullptr, &swap_chain);
  if (FAILED(hr)) {
    Warning("Unable to create DXGI swap chain (%ux%u) w/e %s.\n", width,
            height, win::com::com_error_category().message(hr).c_str());
    return false;
  }

  hr = swap_chain.QueryInterface(IID_PPV_ARGS(&m_dxgi_swap_chain));
  if (FAILED(hr)) {
    Warning("Unable to query IDXGISwapChain4 interface w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

  // Engine handles Alt+Enter itself.
  hr = factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
  Assert(SUCCEEDED(hr));

  m_frame_latency =
      static_cast<UINT>(std::clamp(mat_dx11_max_frame_latency.GetInt(), 1, 3));
  if (!ApplyFrameLatency(m_frame_latency)) {
    Warning("Unable to set maximum frame latency %u.\n", m_frame_latency);
  }

  m_frame_latency_waitable =
      (m_swap_chain_flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
          ? m_dxgi_swap_chain->GetFrameLatencyWaitableObject()
          : nullptr;
  m_swap_chain_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  m_is_fullscreen = false;
  m_is_fullscreen_retry_allowed = true;

  if (!CreateSwapChainViews()) return false;

  if (!m_mode.m_bWindowed && !ApplyFullscreenState() &&
      m_is_fullscreen_retry_allowed) {
    // Not fatal, e.g. window is not in foreground yet.  BeginFrame retries.
    DevMsg("Exclusive fullscreen deferred until window is in foreground.\n");
  }

  // Detects HDR display, may change swap chain format.
  (void)UpdateOutputColorSpace(true);

  return true;
}

void CShaderDeviceDx11::DestroySwapChain() {
  if (m_dxgi_swap_chain) {
    // Swap chain must be windowed before release.
    BOOL is_fullscreen{FALSE};
    if (SUCCEEDED(m_dxgi_swap_chain->GetFullscreenState(&is_fullscreen,
                                                        nullptr)) &&
        is_fullscreen) {
      (void)m_dxgi_swap_chain->SetFullscreenState(FALSE, nullptr);
    }
  }

  SafeRelease(m_swap_chain_rtv);

  if (m_frame_latency_waitable) {
    ::CloseHandle(m_frame_latency_waitable);
    m_frame_latency_waitable = nullptr;
  }

  SafeRelease(m_dxgi_swap_chain);
  m_is_fullscreen = false;
  m_fullscreen_target_width = m_fullscreen_target_height = 0;
  m_swap_chain_format = DXGI_FORMAT_UNKNOWN;

  // D3D11 destroys objects lazily: the old flip model swap chain may still
  // own the window and a new one for it would fail.  Drop every context
  // reference and flush, as DXGI recommends before recreating a swap chain
  // for the same window.  Callers rebind state afterwards (ReconfigureMode:
  // BindSceneRenderTargets + InvalidateDeviceState).
  if (m_d3d11_immediate_context) {
    m_d3d11_immediate_context->ClearState();
    m_d3d11_immediate_context->Flush();
  }
}

bool CShaderDeviceDx11::CreateSwapChainViews() {
  s1::win::com::com_ptr<ID3D11Texture2D> back_buffer;
  HRESULT hr{m_dxgi_swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))};
  if (FAILED(hr)) {
    Warning("Unable to get swap chain back buffer w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }
  SetDebugName(back_buffer, "Swap Chain Back Buffer");

  // Present pass writes display encoded values, so UNORM (not sRGB) view.
  hr = m_d3d11_device->CreateRenderTargetView(back_buffer, nullptr,
                                              &m_swap_chain_rtv);
  if (FAILED(hr)) {
    Warning("Unable to create swap chain render target view w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }
  SetDebugName(m_swap_chain_rtv, "Swap Chain RTV");

  return true;
}

bool CShaderDeviceDx11::ResizeSwapChain(unsigned width, unsigned height,
                                        DXGI_FORMAT format) {
  Assert(m_dxgi_swap_chain);

  // All references to swap chain buffers must be released before resize.
  SafeRelease(m_swap_chain_rtv);
  m_d3d11_immediate_context->OMSetRenderTargets(0, nullptr, nullptr);
  m_d3d11_immediate_context->Flush();

  // 0 buffer count keeps the current one.
  const HRESULT hr{m_dxgi_swap_chain->ResizeBuffers(0, width, height, format,
                                                    m_swap_chain_flags)};
  if (FAILED(hr)) {
    Warning("Unable to resize swap chain to %ux%u (%d) w/e %s.\n", width,
            height, static_cast<int>(format),
            win::com::com_error_category().message(hr).c_str());
    // Try to restore views for the old buffers.
    (void)CreateSwapChainViews();
    BindSceneRenderTargets();
    // Targets were unbound behind the shader API state cache.
    if (g_pShaderAPIDx11) g_pShaderAPIDx11->InvalidateDeviceState();
    if (IsDeviceRemovedError(hr)) HandleDeviceRemoved(hr, false);
    return false;
  }

  m_swap_chain_format = format;

  if (!CreateSwapChainViews()) return false;

  // Views changed, rebind.  Behind the shader API state cache: ResizeSwapChain
  // runs from BeginFrame too (exclusive fullscreen re-entry, HDR format
  // change, buffer size upkeep).
  BindSceneRenderTargets();
  if (g_pShaderAPIDx11) g_pShaderAPIDx11->InvalidateDeviceState();
  return true;
}

void CShaderDeviceDx11::CoverMonitorWithWindow() {
  // The one exception to "the engine owns the window" (shaderdevicebase.h):
  // without exclusive fullscreen nothing changes the display mode, and the
  // engine's fullscreen window has the mode size at the monitor origin.  Make
  // it cover the monitor: the swap chain keeps the mode size buffers and DXGI
  // stretches them (DXGI_SCALING_STRETCH), like a scaled borderless window.
  // The next mode change gives the window back to the engine.
  const HWND hwnd{static_cast<HWND>(m_hWnd)};
  if (!hwnd) return;

  MONITORINFO monitor{};
  monitor.cbSize = sizeof(monitor);
  if (!::GetMonitorInfoW(::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST),
                         &monitor)) {
    return;
  }

  // BeginFrame retries exclusive fullscreen, on the render thread with queued
  // material system: don't wait there for the main thread, which may wait
  // for the render thread.
  const bool is_window_thread{::GetWindowThreadProcessId(hwnd, nullptr) ==
                              ::GetCurrentThreadId()};

  const RECT &area{monitor.rcMonitor};
  ::SetWindowPos(hwnd, nullptr, area.left, area.top, area.right - area.left,
                 area.bottom - area.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER |
                     (is_window_thread ? 0U : SWP_ASYNCWINDOWPOS));
}

void CShaderDeviceDx11::EnsureSwapChainSize() {
  if (!m_dxgi_swap_chain || ::IsIconic(static_cast<HWND>(m_hWnd))) return;

  unsigned width, height;
  GetSwapChainSize(width, height);

  DXGI_SWAP_CHAIN_DESC1 desc;
  if (FAILED(m_dxgi_swap_chain->GetDesc1(&desc)) ||
      (desc.Width == width && desc.Height == height)) {
    return;
  }

  // Failed already for this size: don't retry (and warn) every frame.
  if (width == m_failed_resize_width && height == m_failed_resize_height) return;

  const bool is_resized{ResizeSwapChain(width, height, m_swap_chain_format)};
  m_failed_resize_width = is_resized ? 0 : width;
  m_failed_resize_height = is_resized ? 0 : height;
}

bool CShaderDeviceDx11::ApplyFrameLatency(UINT frame_latency) {
  if (m_swap_chain_flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
    return SUCCEEDED(m_dxgi_swap_chain->SetMaximumFrameLatency(frame_latency));

  // Exclusive fullscreen swap chain: device wide frame latency.
  win::com::com_ptr<IDXGIDevice1> dxgi_device;
  return SUCCEEDED(m_d3d11_device.QueryInterface(IID_PPV_ARGS(&dxgi_device))) &&
         SUCCEEDED(dxgi_device->SetMaximumFrameLatency(frame_latency));
}

bool CShaderDeviceDx11::ApplyFullscreenState() {
  BOOL is_fullscreen{FALSE};
  HRESULT hr{m_dxgi_swap_chain->GetFullscreenState(&is_fullscreen, nullptr)};
  if (FAILED(hr)) return false;

  const bool should_be_fullscreen{!m_mode.m_bWindowed};

  // Failures retrying can't fix: report, BeginFrame stops retrying until the
  // next mode change.
  const auto fail = [this](const char *what, HRESULT error) {
    Warning("Unable to enter exclusive fullscreen %ux%u: %s w/e %s.  Covering "
            "the monitor with the window instead.\n",
            static_cast<unsigned>(m_mode.m_DisplayMode.m_nWidth),
            static_cast<unsigned>(m_mode.m_DisplayMode.m_nHeight), what,
            win::com::com_error_category().message(error).c_str());
    m_is_fullscreen_retry_allowed = false;
    CoverMonitorWithWindow();
    return false;
  };

  if (should_be_fullscreen) {
    if (!is_fullscreen) {
      const HWND hwnd{static_cast<HWND>(m_hWnd)};
      // Exclusive mode can be entered only by the foreground window.
      if (::GetForegroundWindow() != ::GetAncestor(hwnd, GA_ROOT) ||
          ::IsIconic(hwnd)) {
        return false;
      }
    }

    // The output the window is on (exclusive fullscreen goes to it), of the
    // swap chain's own adapter.  When already exclusive, failures below only
    // skip the display mode switch: the buffers still get resized at the end.
    win::com::com_ptr<IDXGIOutput> output;
    win::com::com_ptr<IDXGIOutput1> output1;
    hr = m_dxgi_swap_chain->GetContainingOutput(&output);
    if (SUCCEEDED(hr)) hr = output.QueryInterface(IID_PPV_ARGS(&output1));
    if (FAILED(hr) && !is_fullscreen) return fail("no output", hr);

    // Find exact display mode to switch to.
    DXGI_MODE_DESC1 requested{};
    requested.Width = static_cast<UINT>(m_mode.m_DisplayMode.m_nWidth);
    requested.Height = static_cast<UINT>(m_mode.m_DisplayMode.m_nHeight);
    requested.RefreshRate.Numerator =
        m_mode.m_DisplayMode.m_nRefreshRateNumerator;
    requested.RefreshRate.Denominator =
        m_mode.m_DisplayMode.m_nRefreshRateDenominator;
    requested.Format = kSdrSwapChainFormat;

    DXGI_MODE_DESC1 closest{};
    if (output1) {
      hr = output1->FindClosestMatchingMode1(&requested, &closest,
                                             m_d3d11_device);
    }
    const bool has_mode{output1 && SUCCEEDED(hr)};
    if (!has_mode) {
      if (!is_fullscreen) return fail("no matching display mode", hr);
      Warning("Unable to find display mode %ux%u@%u/%u w/e %s.\n",
              requested.Width, requested.Height,
              requested.RefreshRate.Numerator,
              requested.RefreshRate.Denominator,
              win::com::com_error_category().message(hr).c_str());
    }

    DXGI_MODE_DESC target{};
    target.Width = closest.Width;
    target.Height = closest.Height;
    target.RefreshRate = closest.RefreshRate;
    target.Format = closest.Format;
    target.ScanlineOrdering = closest.ScanlineOrdering;
    target.Scaling = closest.Scaling;

    if (!is_fullscreen) {
      hr = m_dxgi_swap_chain->ResizeTarget(&target);
      if (FAILED(hr)) return fail("ResizeTarget", hr);

      // nullptr: DXGI takes the output containing the window.
      hr = m_dxgi_swap_chain->SetFullscreenState(TRUE, nullptr);
      if (hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE ||
          hr == DXGI_STATUS_MODE_CHANGE_IN_PROGRESS) {
        // Transient: other app owns the output, mode change in flight.
        // BeginFrame retries.
        DevMsg("Exclusive fullscreen not available now w/e %s.\n",
               win::com::com_error_category().message(hr).c_str());
        return false;
      }
      if (FAILED(hr)) return fail("SetFullscreenState", hr);

      m_fullscreen_target_width = target.Width;
      m_fullscreen_target_height = target.Height;
      m_fullscreen_target_refresh = target.RefreshRate;

      // Recommended after mode switch to avoid refresh rate mismatch.
      target.RefreshRate.Numerator = 0;
      target.RefreshRate.Denominator = 0;
      (void)m_dxgi_swap_chain->ResizeTarget(&target);
    } else if (has_mode) {
      // Already exclusive: a new resolution needs a display mode switch, in
      // exclusive fullscreen ResizeTarget changes the display mode.  Same
      // size (e.g. only antialiasing changed) keeps the current mode.
      DXGI_OUTPUT_DESC output_desc;
      if (SUCCEEDED(output->GetDesc(&output_desc))) {
        const RECT &desktop{output_desc.DesktopCoordinates};
        const auto current_width =
            static_cast<UINT>(desktop.right - desktop.left);
        const auto current_height =
            static_cast<UINT>(desktop.bottom - desktop.top);
        // The engine may have switched the desktop to the new mode already
        // (ChangeDisplaySettingsEx before this), but DXGI keeps the target it
        // was given: compare with both.
        if (current_width != target.Width || current_height != target.Height ||
            m_fullscreen_target_width != target.Width ||
            m_fullscreen_target_height != target.Height ||
            m_fullscreen_target_refresh.Numerator !=
                target.RefreshRate.Numerator ||
            m_fullscreen_target_refresh.Denominator !=
                target.RefreshRate.Denominator) {
          hr = m_dxgi_swap_chain->ResizeTarget(&target);
          if (SUCCEEDED(hr)) {
            m_fullscreen_target_width = target.Width;
            m_fullscreen_target_height = target.Height;
            m_fullscreen_target_refresh = target.RefreshRate;
          } else {
            Warning("Unable to switch display mode to %ux%u w/e %s.\n",
                    target.Width, target.Height,
                    win::com::com_error_category().message(hr).c_str());
          }
        }
      }
    }
  } else if (is_fullscreen) {
    hr = m_dxgi_swap_chain->SetFullscreenState(FALSE, nullptr);
    if (FAILED(hr)) {
      Warning("Unable to leave exclusive fullscreen w/e %s.\n",
              win::com::com_error_category().message(hr).c_str());
      return false;
    }
    m_fullscreen_target_width = m_fullscreen_target_height = 0;
  }

  hr = m_dxgi_swap_chain->GetFullscreenState(&is_fullscreen, nullptr);
  m_is_fullscreen = SUCCEEDED(hr) && is_fullscreen;

  // Buffers must be resized after fullscreen state transition.
  unsigned width, height;
  GetSwapChainSize(width, height);
  return ResizeSwapChain(width, height, m_swap_chain_format);
}

DXGI_SAMPLE_DESC CShaderDeviceDx11::ChooseSampleDesc() const {
  DXGI_SAMPLE_DESC samples{1, 0};

  const int requested{std::clamp(m_mode.m_nAASamples, 1,
                                 D3D11_MAX_MULTISAMPLE_SAMPLE_COUNT)};
  for (UINT count{static_cast<UINT>(requested)}; count > 1; --count) {
    UINT color_levels{0}, depth_levels{0};
    if (FAILED(m_d3d11_device->CheckMultisampleQualityLevels(
            kSceneColorFormat, count, &color_levels)) ||
        FAILED(m_d3d11_device->CheckMultisampleQualityLevels(
            kSceneDepthFormat, count, &depth_levels))) {
      continue;
    }

    const UINT levels{std::min(color_levels, depth_levels)};
    if (!levels) continue;

    samples.Count = count;
    samples.Quality =
        static_cast<UINT>(std::clamp(m_mode.m_nAAQuality, 0,
                                     static_cast<int>(levels) - 1));
    break;
  }

  if (samples.Count != static_cast<UINT>(requested)) {
    Warning("%dx MSAA is not supported, using %ux.\n", requested,
            samples.Count);
  }

  return samples;
}

bool CShaderDeviceDx11::CreateSceneTargets(unsigned width, unsigned height) {
  DestroySceneTargets();

  m_scene_samples = ChooseSampleDesc();
  const bool is_multisampled{m_scene_samples.Count > 1};

  // Color.  Typeless so both UNORM and sRGB render target views can be made:
  // D3D9 toggled sRGB write per draw (D3DRS_SRGBWRITEENABLE).
  D3D11_TEXTURE2D_DESC color_desc{};
  color_desc.Width = width;
  color_desc.Height = height;
  color_desc.MipLevels = 1;
  color_desc.ArraySize = 1;
  color_desc.Format = kSceneColorTypelessFormat;
  color_desc.SampleDesc = m_scene_samples;
  color_desc.Usage = D3D11_USAGE_DEFAULT;
  color_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

  HRESULT hr{m_d3d11_device->CreateTexture2D(&color_desc, nullptr,
                                             &m_scene_color)};
  if (FAILED(hr)) {
    Warning("Unable to create %ux%u (%ux MSAA) scene color target w/e %s.\n",
            width, height, m_scene_samples.Count,
            win::com::com_error_category().message(hr).c_str());
    return false;
  }
  SetDebugName(m_scene_color, "Scene Color");

  D3D11_RENDER_TARGET_VIEW_DESC rtv_desc{};
  rtv_desc.ViewDimension = is_multisampled ? D3D11_RTV_DIMENSION_TEXTURE2DMS
                                           : D3D11_RTV_DIMENSION_TEXTURE2D;
  rtv_desc.Format = kSceneColorFormat;
  hr = m_d3d11_device->CreateRenderTargetView(m_scene_color, &rtv_desc,
                                              &m_scene_rtv);
  if (FAILED(hr)) {
    Warning("Unable to create scene color RTV w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }
  SetDebugName(m_scene_rtv, "Scene Color RTV");

  rtv_desc.Format = kSceneColorSrgbFormat;
  hr = m_d3d11_device->CreateRenderTargetView(m_scene_color, &rtv_desc,
                                              &m_scene_rtv_srgb);
  if (FAILED(hr)) {
    Warning("Unable to create scene color sRGB RTV w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }
  SetDebugName(m_scene_rtv_srgb, "Scene Color sRGB RTV");

  // Present source: scene itself, or a single sample resolve target.
  ID3D11Texture2D *present_source{m_scene_color};
  if (is_multisampled) {
    D3D11_TEXTURE2D_DESC resolved_desc{color_desc};
    resolved_desc.SampleDesc = {1, 0};
    resolved_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    hr = m_d3d11_device->CreateTexture2D(&resolved_desc, nullptr,
                                         &m_scene_resolved);
    if (FAILED(hr)) {
      Warning("Unable to create scene resolve target w/e %s.\n",
              win::com::com_error_category().message(hr).c_str());
      return false;
    }
    SetDebugName(m_scene_resolved, "Scene Color Resolved");

    present_source = m_scene_resolved;
  }

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
  srv_desc.Format = kSceneColorFormat;
  srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srv_desc.Texture2D.MostDetailedMip = 0;
  srv_desc.Texture2D.MipLevels = 1;
  hr = m_d3d11_device->CreateShaderResourceView(present_source, &srv_desc,
                                                &m_scene_present_srv);
  if (FAILED(hr)) {
    Warning("Unable to create scene SRV w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }
  SetDebugName(m_scene_present_srv, "Scene Color Present SRV");

  // Depth stencil.  D3D9 always had 24 bit depth + 8 bit stencil.
  D3D11_TEXTURE2D_DESC depth_desc{color_desc};
  depth_desc.Format = kSceneDepthFormat;
  depth_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  hr = m_d3d11_device->CreateTexture2D(&depth_desc, nullptr, &m_scene_depth);
  if (FAILED(hr)) {
    Warning("Unable to create scene depth stencil w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }
  SetDebugName(m_scene_depth, "Scene Depth Stencil");

  D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
  dsv_desc.Format = kSceneDepthFormat;
  dsv_desc.ViewDimension = is_multisampled ? D3D11_DSV_DIMENSION_TEXTURE2DMS
                                           : D3D11_DSV_DIMENSION_TEXTURE2D;
  hr = m_d3d11_device->CreateDepthStencilView(m_scene_depth, &dsv_desc,
                                              &m_scene_dsv);
  if (FAILED(hr)) {
    Warning("Unable to create scene DSV w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }
  SetDebugName(m_scene_dsv, "Scene Depth Stencil DSV");

  m_scene_width = width;
  m_scene_height = height;

  // Start from black, as D3D9 back buffer did.
  constexpr FLOAT black[4]{0.0f, 0.0f, 0.0f, 1.0f};
  m_d3d11_immediate_context->ClearRenderTargetView(m_scene_rtv, black);
  m_d3d11_immediate_context->ClearDepthStencilView(
      m_scene_dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

  DevMsg("Scene targets %ux%u, %ux MSAA (quality %u).\n", width, height,
         m_scene_samples.Count, m_scene_samples.Quality);
  return true;
}

void CShaderDeviceDx11::DestroySceneTargets() {
  if (m_d3d11_immediate_context) {
    m_d3d11_immediate_context->OMSetRenderTargets(0, nullptr, nullptr);
  }

  SafeRelease(m_scene_dsv);
  SafeRelease(m_scene_depth);
  SafeRelease(m_scene_present_srv);
  SafeRelease(m_scene_resolved);
  SafeRelease(m_scene_rtv_srgb);
  SafeRelease(m_scene_rtv);
  SafeRelease(m_scene_color);

  m_scene_width = m_scene_height = 0;
  m_scene_samples = {1, 0};
}

void CShaderDeviceDx11::BindSceneRenderTargets(bool is_srgb_write) {
  if (!m_d3d11_immediate_context || !m_scene_rtv) return;

  ID3D11RenderTargetView *views[]{is_srgb_write ? m_scene_rtv_srgb
                                                : m_scene_rtv};
  m_d3d11_immediate_context->OMSetRenderTargets(std::size(views), views,
                                                m_scene_dsv);
}

win::com::com_ptr<IDXGIOutput6> CShaderDeviceDx11::FindWindowOutput() const {
  if (m_dxgi_adapter_index == UINT_MAX) return {};

  // Fresh factory adapter, outputs of stale ones report outdated HDR state.
  win::com::com_ptr<IDXGIAdapter4> adapter{
      g_ShaderDeviceMgrDx11.GetAdapter(m_dxgi_adapter_index)};
  if (!adapter) return {};

  RECT window_rect{};
  const bool has_window{m_hWnd &&
                        ::GetWindowRect(static_cast<HWND>(m_hWnd), &window_rect)};

  win::com::com_ptr<IDXGIOutput> best_output;
  LONG best_area{-1};

  win::com::com_ptr<IDXGIOutput> output;
  // dimhotepus: Stop on any failure, see GetAdapterOutput.
  for (UINT i{0}; SUCCEEDED(adapter->EnumOutputs(i, &output)); ++i) {
    DXGI_OUTPUT_DESC desc;
    if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;

    LONG area{0};
    if (has_window) {
      const RECT &d{desc.DesktopCoordinates};
      const LONG w{std::max(0L, std::min(window_rect.right, d.right) -
                                    std::max(window_rect.left, d.left))};
      const LONG h{std::max(0L, std::min(window_rect.bottom, d.bottom) -
                                    std::max(window_rect.top, d.top))};
      area = w * h;
    }

    if (area > best_area) {
      best_area = area;
      best_output = output;
    }
  }

  if (!best_output) return {};

  win::com::com_ptr<IDXGIOutput6> output6;
  if (FAILED(best_output.QueryInterface(IID_PPV_ARGS(&output6)))) return {};
  return output6;
}

bool CShaderDeviceDx11::UpdateOutputColorSpace(bool should_force) {
  if (!m_dxgi_swap_chain) return false;

  const HWND hwnd{static_cast<HWND>(m_hWnd)};
  const HMONITOR monitor{::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)};
  const int hdr_output_setting{mat_hdr_output.GetInt()};

  // Stale factory means display configuration changed (HDR toggled, monitor
  // plugged, etc).
  const bool is_factory_stale{!g_ShaderDeviceMgrDx11.m_dxgi_factory ||
                              !g_ShaderDeviceMgrDx11.m_dxgi_factory->IsCurrent()};
  if (is_factory_stale) g_ShaderDeviceMgrDx11.RefreshDxgiFactoryIfStale();

  if (!should_force && !is_factory_stale && monitor == m_output_monitor &&
      hdr_output_setting == m_hdr_output_setting) {
    return true;
  }

  m_output_monitor = monitor;
  m_hdr_output_setting = hdr_output_setting;

  bool is_display_hdr{false};
  float display_peak_nits{0.0f};

  win::com::com_ptr<IDXGIOutput6> output{FindWindowOutput()};
  if (output) {
    DXGI_OUTPUT_DESC1 desc;
    if (SUCCEEDED(output->GetDesc1(&desc))) {
      is_display_hdr =
          desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
      display_peak_nits = desc.MaxLuminance;
    }

    // Exclusive fullscreen should follow window display.
    if (m_mode.m_bWindowed) m_dxgi_output = output;
  }

  m_display_peak_nits = mat_hdr_peak_nits.GetFloat() > 0.0f
                            ? mat_hdr_peak_nits.GetFloat()
                            : (display_peak_nits > 0.0f ? display_peak_nits
                                                        : kDefaultPeakNits);

  const bool should_use_hdr{hdr_output_setting != 0 && is_display_hdr};

  DXGI_FORMAT format{kSdrSwapChainFormat};
  DXGI_COLOR_SPACE_TYPE color_space{DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};
  if (should_use_hdr) {
    // scRGB: linear, Rec.709 primaries, 1.0 = 80 nits.  Composited by DWM in
    // windowed mode and works in exclusive fullscreen too.
    format = kHdrSwapChainFormat;
    color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  }

  unsigned width, height;
  GetSwapChainSize(width, height);

  if (format != m_swap_chain_format &&
      !ResizeSwapChain(width, height, format)) {
    return false;
  }

  UINT support{0};
  if (FAILED(m_dxgi_swap_chain->CheckColorSpaceSupport(color_space,
                                                       &support)) ||
      !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)) {
    if (should_use_hdr) {
      Warning("HDR (scRGB) output is not supported by swap chain, using SDR.\n");

      if (!ResizeSwapChain(width, height, kSdrSwapChainFormat)) return false;
      color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    }
  }

  const HRESULT hr{m_dxgi_swap_chain->SetColorSpace1(color_space)};
  if (FAILED(hr)) {
    Warning("Unable to set swap chain color space %d w/e %s.\n",
            static_cast<int>(color_space),
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

  if (color_space != m_swap_chain_color_space || should_force) {
    Msg("Display output: %s (display %s, peak %.0f nits, paper white %.0f "
        "nits).\n",
        color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ? "HDR scRGB"
                                                               : "SDR",
        is_display_hdr ? "HDR" : "SDR", m_display_peak_nits,
        mat_hdr_paperwhite_nits.GetFloat());
  }

  m_swap_chain_color_space = color_space;
  return true;
}

PresentPassParams CShaderDeviceDx11::GetPresentPassParams() const {
  PresentPassParams params;
  // TODO(dimhotepus): kHdrFromLinearScene when client renders scene-linear
  // HDR into FP16 back buffer (true HDR phase).
  params.mode = IsHdrOutputActive() ? PresentOutputMode::kHdrFromSdrScene
                                    : PresentOutputMode::kSdr;
  params.gamma_ramp = m_gamma_ramp;
  params.paper_white_nits = mat_hdr_paperwhite_nits.GetFloat();
  params.peak_nits = m_display_peak_nits;
  return params;
}

void CShaderDeviceDx11::RegisterDeviceRemovedEvent() {
  Assert(!m_device_removed_event);

  m_device_removed_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!m_device_removed_event) return;

  win::com::com_ptr<ID3D11Device4> device4;
  if (FAILED(m_d3d11_device.QueryInterface(IID_PPV_ARGS(&device4))) ||
      FAILED(device4->RegisterDeviceRemovedEvent(m_device_removed_event,
                                                 &m_device_removed_cookie))) {
    ::CloseHandle(m_device_removed_event);
    m_device_removed_event = nullptr;
    m_device_removed_cookie = 0;
  }
}

void CShaderDeviceDx11::UnregisterDeviceRemovedEvent() {
  if (!m_device_removed_event) return;

  win::com::com_ptr<ID3D11Device4> device4;
  if (m_d3d11_device &&
      SUCCEEDED(m_d3d11_device.QueryInterface(IID_PPV_ARGS(&device4)))) {
    device4->UnregisterDeviceRemoved(m_device_removed_cookie);
  }

  ::CloseHandle(m_device_removed_event);
  m_device_removed_event = nullptr;
  m_device_removed_cookie = 0;
}

void CShaderDeviceDx11::HandleDeviceRemoved(HRESULT hr, bool is_simulated) {
  // Once: any thread can see the removal (Present, Map, CreateBuffer, the
  // removed event), and IsDeactivated stops rendering until recovery.
  if (m_is_device_removed.exchange(true, std::memory_order_acq_rel)) return;

  HRESULT reason{hr};
  if (!is_simulated && m_d3d11_device) {
    const HRESULT device_reason{m_d3d11_device->GetDeviceRemovedReason()};
    if (FAILED(device_reason)) reason = device_reason;
  }
  m_device_removed_reason = reason;
  m_is_device_removal_simulated = is_simulated;

  Warning("GPU device has been removed%s (0x%x): %s\n",
          is_simulated ? " (simulated)" : "", static_cast<unsigned>(reason),
          GetDXGIErrorDescription(reason));

  // Removed again while recovering (the new device failed): don't post, the
  // material system is iterating its thread events.  RecoverFromDeviceRemoved
  // sees it and retries.
  if (m_is_recovering) return;

  // Release / reacquire run the engine and material system callbacks: main
  // thread only, between frames (CMaterialSystem::EndFrame calls
  // HandleThreadEvent with the render thread stopped), like D3D9 device loss.
  if (!ShaderUtil()) {
    Error(
        "Your GPU driver has stopped responding or the GPU was removed "
        "(0x%x).\n\n%s",
        static_cast<unsigned>(reason), GetDXGIErrorDescription(reason));
  }
  ShaderUtil()->OnThreadEvent(SHADER_THREAD_DEVICE_LOST);
}

void CShaderDeviceDx11::HandleThreadEvent(uint32 thread_event) {
  if (thread_event == SHADER_THREAD_DEVICE_LOST) RecoverFromDeviceRemoved();
}

void CShaderDeviceDx11::RecoverFromDeviceRemoved() {
  if (!IsDeactivated() || !m_d3d11_device) return;

  const HRESULT reason{m_device_removed_reason};

  // A driver that keeps failing (or a GPU that is gone for good) would loop.
  // Simulated removals don't count.
  if (!m_is_device_removal_simulated) {
    const double now{Plat_FloatTime()};
    int recent{0};
    for (const double t : m_device_recovery_times) {
      if (t > 0 && now - t < kDeviceRecoveryWindowSeconds) ++recent;
    }
    if (recent >= kMaxDeviceRecoveries) {
      Error(
          "Your GPU driver has stopped responding or the GPU was removed "
          "(0x%x) %d times in %.0f seconds.\n\n%s",
          static_cast<unsigned>(reason), recent + 1,
          kDeviceRecoveryWindowSeconds, GetDXGIErrorDescription(reason));
    }
    m_device_recovery_times[m_next_device_recovery] = now;
    m_next_device_recovery =
        (m_next_device_recovery + 1) % kMaxDeviceRecoveries;
  }

  Msg("Recreating DirectX 11 device after GPU device removal...\n");

  // A mode change queued before the removal is applied after recreation.
  const bool has_pending_mode{m_has_pending_mode};
  const ShaderDeviceInfo_t pending_mode{m_pending_mode};

  // Material system / engine objects (textures, render targets, lightmaps,
  // world meshes) go first.  Already released when the refcount is up (e.g.
  // the app is minimized): the pending ReacquireResources restores them.
  const bool should_release{m_release_resources_refcount == 0};

  m_is_recovering = true;
  if (should_release) ReleaseResources();

  if (!RecreateDevice(m_hWnd, m_nAdapter, m_mode, true)) {
    Error(
        "Unable to recreate the DirectX 11 device after the GPU driver "
        "stopped responding or the GPU was removed (0x%x).\n\n%s",
        static_cast<unsigned>(reason), GetDXGIErrorDescription(reason));
  }

  if (should_release) ReacquireResources();
  m_is_recovering = false;

  if (has_pending_mode) QueueVideoModeChange(pending_mode);

  // The new device was removed too (HandleDeviceRemoved didn't post while
  // recovering): again, within the retry limit.
  if (IsDeactivated()) {
    Warning("GPU device was removed again while recovering.\n");
    RecoverFromDeviceRemoved();
    return;
  }

  Msg("Recreated DirectX 11 device.\n");
}

bool CShaderDeviceDx11::RecreateDevice(void *hwnd, unsigned adapter_no,
                                       const ShaderDeviceInfo_t &mode,
                                       bool is_same_adapter) {
  LOCK_SHADERAPI();

  // Copies: members are reset by DestroyDevice.
  const ShaderDeviceInfo_t new_mode{mode};
  const LUID luid{m_adapter_luid};

  if (g_pShaderAPIDx11) g_pShaderAPIDx11->ReleaseDeviceObjects();
  DestroyDevice(true);

  if (is_same_adapter) adapter_no = g_ShaderDeviceMgrDx11.FindAdapterForRecovery(luid);
  if (adapter_no == UINT_MAX) {
    Warning("No GPU adapter to create the DirectX 11 device on.\n");
    return false;
  }

  if (!InitDevice(hwnd, adapter_no, new_mode)) return false;

  return !g_pShaderAPIDx11 || g_pShaderAPIDx11->RestoreDeviceObjects();
}

void CShaderDeviceDx11::BeginFrame() {
  if (!m_dxgi_swap_chain || m_is_device_removed) return;

  if (m_device_removed_event &&
      ::WaitForSingleObject(m_device_removed_event, 0) == WAIT_OBJECT_0) {
    HandleDeviceRemoved(DXGI_ERROR_DEVICE_REMOVED, false);
    return;
  }

  // Frame latency can change at runtime.
  const UINT frame_latency{
      static_cast<UINT>(std::clamp(mat_dx11_max_frame_latency.GetInt(), 1, 3))};
  if (frame_latency != m_frame_latency) {
    if (ApplyFrameLatency(frame_latency)) m_frame_latency = frame_latency;
  }

  // Throttle CPU to frame latency, reduces input lag.
  if (m_frame_latency_waitable) {
    const DWORD rc{::WaitForSingleObjectEx(m_frame_latency_waitable, 1000, TRUE)};
    if (rc == WAIT_TIMEOUT) DevMsg("Swap chain frame latency wait timed out.\n");
  }

  if (!m_mode.m_bWindowed) {
    // DXGI leaves exclusive fullscreen on Alt+Tab, enter it again on return.
    BOOL is_fullscreen{FALSE};
    if (SUCCEEDED(m_dxgi_swap_chain->GetFullscreenState(&is_fullscreen,
                                                        nullptr))) {
      const bool was_fullscreen{m_is_fullscreen};
      m_is_fullscreen = is_fullscreen != FALSE;
      if (!m_is_fullscreen) {
        m_fullscreen_target_width = m_fullscreen_target_height = 0;

        // Exclusive fullscreen needs the window restored.
        if (m_is_window_minimized_on_focus_loss) {
          RestoreWindowMinimizedOnFocusLoss();
        }

        // Resizes the buffers when it enters exclusive fullscreen again.
        const bool is_applied{m_is_fullscreen_retry_allowed &&
                              ApplyFullscreenState()};

        if (was_fullscreen && !is_applied && !m_is_fullscreen) {
          // DXGI left exclusive fullscreen by itself (Alt+Tab, device
          // removal) inside Present, and we stay windowed for now (not
          // foreground).  Flip model swap chain must resize its buffers after
          // any fullscreen transition, else every Present fails with
          // DXGI_ERROR_INVALID_CALL.  Keep the current size: the window may be
          // minimized, EnsureSwapChainSize adjusts it later.
          SpewModeChange("exclusive fullscreen left by DXGI");

          DXGI_SWAP_CHAIN_DESC1 desc;
          if (SUCCEEDED(m_dxgi_swap_chain->GetDesc1(&desc)) &&
              desc.Width && desc.Height) {
            (void)ResizeSwapChain(desc.Width, desc.Height,
                                  m_swap_chain_format);
          }

          // dimhotepus: Hide the window when another app took the focus, as
          // the D3D9 runtime does.  DXGI leaves it on the desktop at the
          // exclusive mode's size, showing the last frame, until the engine
          // minimizes it in CGame::AppActivate.  That runs from the main loop,
          // so after an Alt+Tab during a map load only when the load ends.
          // Not for our own windows in front (an assert dialog owned by this
          // one would be hidden with it), nor when still in front (device
          // removal), nor for a hidden window (minimizing shows it).  Never
          // waits for the window's thread (this is the render thread in queued
          // mode), see ShowWindowNoWait.  Restored by
          // RestoreWindowMinimizedOnFocusLoss when it is in front again.
          const HWND window{
              ::GetAncestor(static_cast<HWND>(m_hWnd), GA_ROOT)};
          if (window && ::IsWindowVisible(window) && !::IsIconic(window) &&
              IsOtherProcessInForeground()) {
            const DWORD error{
                ShowWindowNoWait(window, WindowShow::kMinimized)};
            if (error == ERROR_SUCCESS) {
              m_is_window_minimized_on_focus_loss = true;
              SpewModeChange("minimizing the window (other app in front)");
            } else {
              Warning("Unable to minimize the window after leaving exclusive "
                      "fullscreen w/e %s.\n",
                      Win32ErrorText(error).c_str());
            }
          }
        }
      }
    }
  }

  // Resizable windows change client size without mode change, and no failed
  // fullscreen transition may leave buffers of an old mode: flip model
  // exclusive fullscreen shows smaller buffers unscaled in the corner.
  EnsureSwapChainSize();

  (void)UpdateOutputColorSpace(false);
}

bool CShaderDeviceDx11::ReconfigureMode(void *hwnd,
                                        const ShaderDeviceInfo_t &mode) {
  LOCK_SHADERAPI();

  if (!m_d3d11_device) return false;

  const ShaderDeviceInfo_t old_mode{m_mode};
  m_mode = mode;
  m_is_fullscreen_retry_allowed = true;
  m_failed_resize_width = m_failed_resize_height = 0;

  // Swap chain is bound to a window.  Windowed and exclusive fullscreen swap
  // chains differ in flags (frame latency waitable object), see
  // CreateSwapChain.
  const bool should_recreate_swap_chain{
      hwnd != m_hWnd || !m_dxgi_swap_chain ||
      old_mode.m_bWindowed != mode.m_bWindowed ||
      old_mode.m_bUsingPartialPresentation != mode.m_bUsingPartialPresentation ||
      GetSwapChainBufferCount(old_mode) != GetSwapChainBufferCount(mode)};
  if (should_recreate_swap_chain) {
    DestroySwapChain();

    // The window hook follows the window.
    if (hwnd != m_hWnd) {
      if (m_hWnd) RemoveWindowHook(m_hWnd);
      if (hwnd) InstallWindowHook(hwnd);
    }

    m_hWnd = hwnd;
    m_ViewHWnd = hwnd;

    if (!CreateSwapChain(static_cast<HWND>(hwnd))) {
      m_mode = old_mode;
      // DestroySwapChain cleared the device context state.
      if (g_pShaderAPIDx11) g_pShaderAPIDx11->InvalidateDeviceState();
      return false;
    }
  } else if (!ApplyFullscreenState() && !m_mode.m_bWindowed &&
             m_is_fullscreen_retry_allowed) {
    // Not foreground, BeginFrame retries.
    DevMsg("Exclusive fullscreen deferred until window is in foreground.\n");
  }

  // ApplyFullscreenState can fail before resizing the buffers.
  EnsureSwapChainSize();

  unsigned scene_width, scene_height;
  GetSwapChainSize(scene_width, scene_height);
  if (mode.m_DisplayMode.m_nWidth > 0 && mode.m_DisplayMode.m_nHeight > 0) {
    scene_width = mode.m_DisplayMode.m_nWidth;
    scene_height = mode.m_DisplayMode.m_nHeight;
  }

  if (scene_width != m_scene_width || scene_height != m_scene_height ||
      ChooseSampleDesc().Count != m_scene_samples.Count ||
      old_mode.m_nAAQuality != mode.m_nAAQuality) {
    if (!CreateSceneTargets(scene_width, scene_height)) return false;
  }

  if (mode.m_nAASamples != old_mode.m_nAASamples ||
      mode.m_bWaitForVSync != old_mode.m_bWaitForVSync) {
    // Nothing else to do, read per Present / scene creation.
  }

  BindSceneRenderTargets();
  g_pShaderAPIDx11->InvalidateDeviceState();

  GetWindowSize(m_nWindowWidth, m_nWindowHeight);

  g_pHardwareConfig->SetupHardwareCaps(
      m_mode, g_ShaderDeviceMgrDx11.GetHardwareCaps(m_dxgi_adapter_index));

  return true;
}

void CShaderDeviceDx11::QueueVideoModeChange(const ShaderDeviceInfo_t &mode) {
  LOCK_SHADERAPI();

  m_pending_mode = mode;
  m_pending_mode.m_nDXLevel = kDxLevel;
  m_has_pending_mode = true;

  if (mode.m_DisplayMode.m_nWidth != 0 && mode.m_DisplayMode.m_nHeight != 0) {
    m_nWindowWidth = mode.m_DisplayMode.m_nWidth;
    m_nWindowHeight = mode.m_DisplayMode.m_nHeight;
  }
}

// dimhotepus: Alt+Tab away and back during a map load: the main thread reads
// no window messages until the load ends, and by then Windows has dropped the
// switch away and back.  The engine gets no WM_ACTIVATEAPP, so its
// CGame::AppActivate never restores the window BeginFrame minimized: it stayed
// minimized in front, and the client kept centering the mouse on it, which
// Windows clamps to the top left corner of the desktop.  The D3D9 runtime
// restores its window itself, so do the same.
void CShaderDeviceDx11::RestoreWindowMinimizedOnFocusLoss() {
  const HWND window{::GetAncestor(static_cast<HWND>(m_hWnd), GA_ROOT)};
  if (window && ::GetForegroundWindow() == window) {
    // Back in front: done either way, a refused restore is not retried (and
    // warned) every frame.
    m_is_window_minimized_on_focus_loss = false;
    if (::IsIconic(window)) {
      const DWORD error{ShowWindowNoWait(window, WindowShow::kRestored)};
      if (error == ERROR_SUCCESS) {
        SpewModeChange("restoring the window (back in front)");
      } else {
        Warning("Unable to restore the window after switching back w/e %s.\n",
                Win32ErrorText(error).c_str());
      }
    }
    // Else restored already (CGame::AppActivate, a click).
  }
  // Else still away, or the queued minimize has not run yet: keep waiting.
}

void CShaderDeviceDx11::SpewModeChange(const char *step) const {
  if (!IsModeChangeSpewEnabled()) return;

  DXGI_SWAP_CHAIN_DESC1 desc{};
  if (m_dxgi_swap_chain) (void)m_dxgi_swap_chain->GetDesc1(&desc);

  BOOL is_fullscreen{FALSE};
  if (m_dxgi_swap_chain)
    (void)m_dxgi_swap_chain->GetFullscreenState(&is_fullscreen, nullptr);

  SpewModeChangeStep("dx11", step, m_hWnd, is_fullscreen != FALSE, desc.Width,
                     desc.Height);
}

void CShaderDeviceDx11::ApplyPendingVideoModeChange() {
  // Like D3D9 (CShaderDeviceDx8::CheckDeviceState / ResizeWindow).  Main
  // thread only: the mode change callbacks size the window and touch VGUI /
  // the HUD.  The material system forces single threaded rendering after a
  // mode change, so a main thread Present follows.
  if (!m_has_pending_mode || IsDeactivated() || !ThreadInMainThread()) return;
  m_has_pending_mode = false;

  const ShaderDeviceInfo_t mode{m_pending_mode};

  // Tools resize their window themselves, the swap chain follows it.
  if (mode.m_bResizing) return;

  DevMsg("Video mode change detected [dx level %d, %d x %d, %s]\n",
         mode.m_nDXLevel, mode.m_DisplayMode.m_nWidth,
         mode.m_DisplayMode.m_nHeight,
         mode.m_bWindowed ? "window" : "fullscreen");

  SpewModeChange("begin");

  // Purge unreferenced materials.
  if (ShaderUtil()) ShaderUtil()->UncacheUnusedMaterials(true);

  // Unified mode change order, see shaderdevicebase.h.
  //
  // 1. Leaving exclusive fullscreen restores the window position, size and
  //    style DXGI saved when entering it, and the desktop display mode.
  //    Leave before the engine sizes the window, or that would undo it.
  if (mode.m_bWindowed && m_dxgi_swap_chain) {
    BOOL is_fullscreen{FALSE};
    if (SUCCEEDED(m_dxgi_swap_chain->GetFullscreenState(&is_fullscreen,
                                                        nullptr)) &&
        is_fullscreen) {
      const HRESULT hr{m_dxgi_swap_chain->SetFullscreenState(FALSE, nullptr)};
      if (SUCCEEDED(hr)) {
        // Buffers are resized for the new mode in ReconfigureMode.
        m_is_fullscreen = false;
        m_fullscreen_target_width = m_fullscreen_target_height = 0;
      } else {
        Warning("Unable to leave exclusive fullscreen w/e %s.\n",
                win::com::com_error_category().message(hr).c_str());
      }
      SpewModeChange("left exclusive fullscreen");
    }
  }

  // 2. The engine sizes and styles the game window for the new mode, resets
  //    the viewport, VGUI and the HUD
  //    (CVideoMode_MaterialSystem::AdjustForModeChange).  Before the swap
  //    chain is reconfigured: a windowed swap chain takes the size of the
  //    window client area, and exclusive fullscreen goes to the monitor the
  //    window is on.
  g_ShaderDeviceMgrDx11.InvokeModeChangeCallbacks();
  SpewModeChange("window adjusted");

  // 3. Exclusive fullscreen, buffers, scene targets.  Back buffer sized
  //    render targets are owned by material system: release them so they are
  //    recreated with the new size.  Other resources survive.
  const bool is_scene_size_changed{
      static_cast<unsigned>(mode.m_DisplayMode.m_nWidth) != m_scene_width ||
      static_cast<unsigned>(mode.m_DisplayMode.m_nHeight) != m_scene_height};

  if (is_scene_size_changed) ReleaseResources();

  if (!ReconfigureMode(m_hWnd, mode)) {
    Warning("Unable to change video mode to %dx%d.\n",
            mode.m_DisplayMode.m_nWidth, mode.m_DisplayMode.m_nHeight);
  }

  if (is_scene_size_changed) ReacquireResources();

  SpewModeChange("done");
}

void CShaderDeviceDx11::ReleaseResources() {
  // Only the initial ReleaseResources actually has effect.
  if (m_release_resources_refcount++ != 0) {
    Warning("ReleaseResources has no effect, now at level %d.\n",
            m_release_resources_refcount);
    return;
  }

  LOCK_SHADERAPI();

  if (ShaderUtil()) ShaderUtil()->ReleaseShaderObjects();
  if (g_pShaderAPI) g_pShaderAPI->ReleaseShaderObjects();
}

void CShaderDeviceDx11::ReacquireResources() {
  // Only the final ReacquireResources actually has effect.
  if (--m_release_resources_refcount != 0) {
    if (m_release_resources_refcount < 0) {
      AssertMsg(false, "ReacquireResources without ReleaseResources.");
      m_release_resources_refcount = 0;
    }
    return;
  }

  LOCK_SHADERAPI();

  if (g_pShaderAPI) g_pShaderAPI->RestoreShaderObjects();
  if (ShaderUtil())
    ShaderUtil()->RestoreShaderObjects(CShaderDeviceMgrBase::ShaderInterfaceFactory);
}

bool CShaderDeviceDx11::DetermineHardwareCaps() {
  HardwareCaps_t &actual_caps = g_pHardwareConfig->ActualCapsForEdit();

  s1::win::com::com_ptr<IDXGIAdapter4> adapter{
      g_ShaderDeviceMgrDx11.GetAdapter(m_dxgi_adapter_index)};
  if (!adapter) return false;

  s1::win::com::com_ptr<IDXGIOutput6> output{
      g_ShaderDeviceMgrDx11.GetAdapterOutput(m_dxgi_adapter_index)};

  if (!g_ShaderDeviceMgrDx11.ComputeCapsFromD3D(&actual_caps, adapter,
                                                output)) {
    return false;
  }

  // dimhotepus: dxsupport.cfg DX levels are for Direct3D 9 parts, ignore
  // them.  Card specific caps overrides still apply.
  g_ShaderDeviceMgrDx11.ReadHardwareCaps(actual_caps, kDxLevel);
  actual_caps.m_nDXSupportLevel = kDxLevel;
  actual_caps.m_nMaxDXSupportLevel = kDxLevel;

  // What's in "-shader" overrides dxsupport.cfg
  const char *override{CommandLine()->ParmValue("-shader")};
  if (override) V_strcpy_safe(actual_caps.m_pShaderDLL, override);

  return true;
}

}  // namespace s1::shaderapidx11
