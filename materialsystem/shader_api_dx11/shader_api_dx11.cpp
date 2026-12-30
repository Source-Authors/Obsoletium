// Copyright Valve Corporation, All rights reserved.
//
// CShaderAPIDx11: lifetime, snapshots, draws and Direct3D 11 state.

#include "shader_api_dx11.h"

#include <DirectXMath/MatrixStack/DirectXMatrixStack.h>

#include <type_traits>

#include "com_ptr_release_dx11.h"
#include "dynamic_buffer_dx11.h"
#include "input_layout_dx11.h"
#include "shader_device_dx11.h"
#include "shader_manager_dx11.h"
#include "shader_shadow_dx11.h"

#include "IHardwareConfigInternal.h"
#include "imaterialinternal.h"
#include "materialsystem/imaterialsystem.h"
#include "materialsystem/imorph.h"
#include "materialsystem/itexture.h"
#include "materialsystem/materialsystem_config.h"
#include "shaderapi/ishaderutil.h"
#include "tier0/icommandline.h"
#include "tier0/vprof.h"
#include "tier1/convar.h"
#include "tier1/KeyValues.h"
#include "tier1/strtools.h"
#include "windows/com_error_category.h"

#include <crtmemdebug.h>

#include "../stdshaders/common_hlsl_cpp_consts.h"  // hack hack hack!

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

using namespace DirectX;

namespace {

s1::shaderapidx11::CShaderAPIDx11 s_ShaderAPIDx11;

}  // namespace

namespace s1::shaderapidx11 {

CShaderAPIDx11 *g_pShaderAPIDx11 = &s_ShaderAPIDx11;

}  // namespace s1::shaderapidx11

using s1::shaderapidx11::CShaderAPIDx11;

EXPOSE_SINGLE_INTERFACE_GLOBALVAR(CShaderAPIDx11, IShaderAPI,
                                  SHADERAPI_INTERFACE_VERSION, s_ShaderAPIDx11)

EXPOSE_SINGLE_INTERFACE_GLOBALVAR(CShaderAPIDx11, IDebugTextureInfo,
                                  DEBUG_TEXTURE_INFO_VERSION, s_ShaderAPIDx11)

namespace s1::shaderapidx11 {

static ConVar mat_alphacoverage("mat_alphacoverage", "1");

//-----------------------------------------------------------------------------
// Snapshot table
//-----------------------------------------------------------------------------
CSnapshotTableDx11::CSnapshotTableDx11()
    : m_CurrentShadowId{-1},
      m_CurrentSnapshotId{-1},
      m_DefaultSnapshotId{-1},
      m_CurrentState{} {}

bool CSnapshotTableDx11::Init() {
  Reset();
  m_CurrentState = {};
  return true;
}

void CSnapshotTableDx11::Shutdown() {
  Reset();
  m_CurrentState = {};
}

// Like CTransitionTable::Reset, keeps the dynamic overrides.
void CSnapshotTableDx11::Reset() {
  m_ShadowStates.Purge();
  m_Snapshots.Purge();
  m_ShadowStateLookup.clear();
  m_SnapshotLookup.clear();
  m_CurrentShadowId = -1;
  m_CurrentSnapshotId = -1;
  m_DefaultSnapshotId = -1;
}

namespace {

// FNV-1a.  States are PODs filled from zeroed memory by CShaderShadowDX11,
// so they are compared as bytes like the D3D9 transition table does.
uint64 HashBytes(const void *data, size_t size, uint64 h = 14695981039346656037ULL) {
  const auto *p = static_cast<const unsigned char *>(data);
  for (size_t i = 0; i < size; ++i) {
    h ^= p[i];
    h *= 1099511628211ULL;
  }
  return h;
}

}  // namespace

int CSnapshotTableDx11::FindOrAddShadowState(const ShadowState_t &state) {
  const uint64 hash = HashBytes(&state, sizeof(state));

  auto range = m_ShadowStateLookup.equal_range(hash);
  for (auto it = range.first; it != range.second; ++it) {
    if (!memcmp(&m_ShadowStates[it->second], &state, sizeof(state)))
      return it->second;
  }

  const int id = m_ShadowStates.AddToTail(state);
  m_ShadowStateLookup.emplace(hash, id);
  return id;
}

StateSnapshot_t CSnapshotTableDx11::TakeSnapshot() {
  g_pShaderShadowDx11->ComputeAggregateShadowState();

  const ShadowState_t &shadow = g_pShaderShadowDx11->GetShadowState();
  const ShadowShaderState_t &shader = g_pShaderShadowDx11->GetShadowShaderState();

  const int shadow_id = FindOrAddShadowState(shadow);

  const uint64 hash =
      HashBytes(&shader, sizeof(shader), static_cast<uint64>(shadow_id) + 1);

  auto range = m_SnapshotLookup.equal_range(hash);
  for (auto it = range.first; it != range.second; ++it) {
    const Snapshot_t &s = m_Snapshots[it->second];
    if (s.m_ShadowStateId == shadow_id &&
        !memcmp(&s.m_ShaderState, &shader, sizeof(shader)))
      return it->second;
  }

  Snapshot_t snapshot;
  snapshot.m_ShadowStateId = shadow_id;
  snapshot.m_ShaderState = shader;
  const StateSnapshot_t id = m_Snapshots.AddToTail(snapshot);
  m_SnapshotLookup.emplace(hash, static_cast<int>(id));
  return id;
}

void CSnapshotTableDx11::TakeDefaultStateSnapshot() {
  if (m_DefaultSnapshotId == -1) {
    m_DefaultSnapshotId = TakeSnapshot();
  }
}

void CSnapshotTableDx11::UseSnapshot(StateSnapshot_t snapshotId) {
  Assert(snapshotId >= 0 && snapshotId < m_Snapshots.Count());
  if (snapshotId < 0 || snapshotId >= m_Snapshots.Count()) return;

  const int shadow_id = m_Snapshots[snapshotId].m_ShadowStateId;
  m_CurrentSnapshotId = snapshotId;

  if (m_CurrentShadowId != shadow_id) {
    m_CurrentShadowId = shadow_id;
    g_pShaderAPIDx11->ApplyShadowState(m_ShadowStates[shadow_id]);
  }

  // Dynamic shader indices / overrides are resolved at draw.
}

void CSnapshotTableDx11::UseDefaultState() {
  if (m_DefaultSnapshotId < 0) {
    m_CurrentShadowId = -1;
    m_CurrentSnapshotId = -1;
    return;
  }

  // Force application of the shadow dependent dynamic state.
  m_CurrentShadowId = -1;
  UseSnapshot(m_DefaultSnapshotId);
}

void CSnapshotTableDx11::ForceDepthFuncEquals(bool bEnable) {
  if (bEnable == m_CurrentState.m_ForceDepthFuncEquals) return;

  // Can be called from within the rendering code.
  if (!g_pShaderAPIDx11->IsRenderingMesh()) {
    g_pShaderAPIDx11->FlushBufferedPrimitives();
  }
  m_CurrentState.m_ForceDepthFuncEquals = bEnable;
}

void CSnapshotTableDx11::OverrideDepthEnable(bool bEnable, bool bDepthEnable) {
  if (bEnable == m_CurrentState.m_bOverrideDepthEnable &&
      (!bEnable || bDepthEnable == m_CurrentState.m_OverrideZWriteEnable))
    return;

  g_pShaderAPIDx11->FlushBufferedPrimitives();
  m_CurrentState.m_bOverrideDepthEnable = bEnable;
  m_CurrentState.m_OverrideZWriteEnable = bDepthEnable;
}

void CSnapshotTableDx11::OverrideAlphaWriteEnable(bool bOverrideEnable,
                                                  bool bAlphaWriteEnable) {
  if (bOverrideEnable == m_CurrentState.m_bOverrideAlphaWriteEnable &&
      (!bOverrideEnable ||
       bAlphaWriteEnable == m_CurrentState.m_bOverriddenAlphaWriteValue))
    return;

  g_pShaderAPIDx11->FlushBufferedPrimitives();
  m_CurrentState.m_bOverrideAlphaWriteEnable = bOverrideEnable;
  m_CurrentState.m_bOverriddenAlphaWriteValue = bAlphaWriteEnable;
}

void CSnapshotTableDx11::OverrideColorWriteEnable(bool bOverrideEnable,
                                                  bool bColorWriteEnable) {
  if (bOverrideEnable == m_CurrentState.m_bOverrideColorWriteEnable &&
      (!bOverrideEnable ||
       bColorWriteEnable == m_CurrentState.m_bOverriddenColorWriteValue))
    return;

  g_pShaderAPIDx11->FlushBufferedPrimitives();
  m_CurrentState.m_bOverrideColorWriteEnable = bOverrideEnable;
  m_CurrentState.m_bOverriddenColorWriteValue = bColorWriteEnable;
}

void CSnapshotTableDx11::EnableLinearColorSpaceFrameBuffer(bool bEnable) {
  if (bEnable == m_CurrentState.m_bLinearColorSpaceFrameBufferEnable) return;

  g_pShaderAPIDx11->FlushBufferedPrimitives();
  m_CurrentState.m_bLinearColorSpaceFrameBufferEnable = bEnable;

  if (const ShadowState_t *state = CurrentShadowState()) {
    ApplySRGBWriteEnable(*state);
  }
}

void CSnapshotTableDx11::ApplySRGBWriteEnable(const ShadowState_t &state) {
  if (m_CurrentState.m_bLinearColorSpaceFrameBufferEnable) {
    // Render target is linear.
    g_pShaderAPIDx11->EnabledSRGBWrite(false, state.m_SRGBWriteEnable);
    // dimhotepus: The fog mode (fog to black / grey / white / the fog color)
    // per shadow state on linear targets too.  It was applied on gamma targets
    // only, so in float HDR the pixel fog color stayed as last set: black after
    // a map load, the fog color for additive (fog to black) passes.  D3D9
    // applies it in a transition of its own.
    g_pShaderAPIDx11->ApplyFogMode(state.m_FogMode, state.m_SRGBWriteEnable,
                                   state.m_bDisableFogGammaCorrection);
    return;
  }

  // Render target is gamma.
  g_pShaderAPIDx11->EnabledSRGBWrite(state.m_SRGBWriteEnable,
                                     state.m_SRGBWriteEnable);
  // D3D10+ hardware: fog color is specified in linear space.
  g_pShaderAPIDx11->ApplyFogMode(state.m_FogMode, state.m_SRGBWriteEnable,
                                 state.m_bDisableFogGammaCorrection);
}

//-----------------------------------------------------------------------------
// Constructor, destructor
//-----------------------------------------------------------------------------
CShaderAPIDx11::CShaderAPIDx11()
    : m_nCurrentSnapshot{-1},
      m_hFullScreenTexture{INVALID_SHADERAPI_TEXTURE_HANDLE},
      m_hLinearToGammaTableTexture{INVALID_SHADERAPI_TEXTURE_HANDLE},
      m_hLinearToGammaTableIdentityTexture{INVALID_SHADERAPI_TEXTURE_HANDLE},
      m_maxBoneLoaded{0},
      m_MatrixMode{D3DTS_VIEW},
      m_CurrStack{-1},
      m_pRenderMesh{nullptr},
      m_nDynamicVBSize{DYNAMIC_VERTEX_BUFFER_MEMORY},
      m_pMaterial{nullptr},
      m_fShadowSlopeScaleDepthBias{16.0f},
      m_fShadowDepthBias{0.00008f},
      m_bReadPixelsEnabled{true},
      m_UsingTextureRenderTarget{false},
      m_ViewportMaxWidth{0},
      m_ViewportMaxHeight{0},
      m_CachedAmbientLightCube{STATE_CHANGED},
      m_CurrentFrame{0},
      m_ModifyTextureHandle{INVALID_SHADERAPI_TEXTURE_HANDLE},
      m_ModifyTextureLockedLevel{-1},
      m_ModifyTextureLockedFace{0},
      m_Textures{32},
      m_flFogMaxDensity{1.0f},
      m_bOverrideMaterialIgnoreZ{false},
      m_bIgnoreZValue{false},
      m_bResettingRenderState{false},
      m_bBuffer2FramesAhead{false},
      m_bResetRenderStateNeeded{false},
      m_InSelectionMode{false},
      m_pSelectionBufferEnd{nullptr},
      m_pSelectionBuffer{nullptr},
      m_pCurrSelectionRecord{nullptr},
      m_SelectionMinZ{FLT_MAX},
      m_SelectionMaxZ{FLT_MIN},
      m_NumHits{0},
      m_SceneFogMode{MATERIAL_FOG_NONE},
      m_ToneMappingScale{1.0f, 1.0f, 1.0f, 1.0f},
      m_pFlashlightDepthTexture{nullptr},
      m_bEnableDebugTextureList{false},
      m_bDebugGetAllTextures{false},
      m_bDebugTexturesRendering{false},
      m_pDebugTextureList{nullptr},
      m_nTextureMemoryUsedLastFrame{0},
      m_nTextureMemoryUsedTotal{0},
      m_nTextureMemoryUsedPicMip1{0},
      m_nTextureMemoryUsedPicMip2{0},
      m_nDebugDataExportFrame{0},
      m_bGPUOwned{false},
      m_hBoundVertexShader{VERTEX_SHADER_HANDLE_INVALID},
      m_hBoundPixelShader{PIXEL_SHADER_HANDLE_INVALID},
      m_VertexFormat{0},
      m_nInputLayoutFlags{0},
      m_hDepthTarget{SHADER_RENDERTARGET_DEPTHBUFFER},
      m_bUsingBackBuffer{true},
      m_bUsingDefaultDepth{true},
      m_pZeroVertexBuffer{nullptr},
      m_pIndexBuffer{nullptr},
      m_IndexFormat{DXGI_FORMAT_R16_UINT} {
  memset(m_pMatrixStack, 0, sizeof(m_pMatrixStack));
  // DynamicState_t is a POD apart from its deleted copy constructor.
  memset(static_cast<void *>(&m_DynamicState), 0, sizeof(m_DynamicState));
  m_SceneFogColor[0] = m_SceneFogColor[1] = m_SceneFogColor[2] = 0;
  memset(IntRenderingParameters, 0, sizeof(IntRenderingParameters));
  memset(FloatRenderingParameters, 0, sizeof(FloatRenderingParameters));
  memset(VectorRenderingParameters, 0, sizeof(VectorRenderingParameters));
  m_pDeformationStackPtr = m_DeformationStack + DEFORMATION_STACK_DEPTH;
  m_nDeformationOverflowCount = 0;
  m_VertexShaderFogParams[0] = m_VertexShaderFogParams[1] = 0.0f;

  memset(m_VSFloatConstants, 0, sizeof(m_VSFloatConstants));
  memset(m_PSFloatConstants, 0, sizeof(m_PSFloatConstants));
  memset(m_VSIntConstants, 0, sizeof(m_VSIntConstants));
  memset(m_VSBoolConstants, 0, sizeof(m_VSBoolConstants));
  memset(m_PSIntConstants, 0, sizeof(m_PSIntConstants));
  memset(m_PSBoolConstants, 0, sizeof(m_PSBoolConstants));
  m_DynamicState.m_pVectorVertexShaderConstant = m_VSFloatConstants;
  m_DynamicState.m_pVectorPixelShaderConstant = m_PSFloatConstants;
  m_DynamicState.m_pIntegerVertexShaderConstant = m_VSIntConstants;
  m_DynamicState.m_pBooleanVertexShaderConstant = m_VSBoolConstants;
  m_DynamicState.m_pIntegerPixelShaderConstant = m_PSIntConstants;
  m_DynamicState.m_pBooleanPixelShaderConstant = m_PSBoolConstants;
  MarkAllConstantsDirty();
  m_AlphaTestParams[0] = -1.0f;
  m_AlphaTestParams[1] = m_AlphaTestParams[2] = m_AlphaTestParams[3] = -1.0f;

  for (auto &h : m_hRenderTargets) h = SHADER_RENDERTARGET_NONE;
  m_hRenderTargets[0] = SHADER_RENDERTARGET_BACKBUFFER;

  memset(m_Streams, 0, sizeof(m_Streams));
  memset(&m_Bound, 0, sizeof(m_Bound));

  ClearStdTextureHandles();
}

CShaderAPIDx11::~CShaderAPIDx11() {
  if (m_pDebugTextureList) {
    m_pDebugTextureList->deleteThis();
    m_pDebugTextureList = nullptr;
  }
}

bool CShaderAPIDx11::IsDeactivated() const {
  return !g_pShaderDeviceDx11 || !g_pShaderDeviceDx11->Device() ||
         g_pShaderDeviceDx11->IsDeactivated();
}

//-----------------------------------------------------------------------------
// Device lifetime
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::OnDeviceInit() {
  ID3D11Device5 *device = g_pShaderDeviceDx11->Device();
  ID3D11DeviceContext4 *context =
      g_pShaderDeviceDx11->Context();
  if (!device || !context) return false;

  m_StateCache.Init(device);
  m_bValidateState = CommandLine()->HasParm("-dx11_state_validate");
  if (m_bValidateState) {
    Msg("DirectX 11 state validation is on (-dx11_state_validate): every draw "
        "builds its state descriptions to check the cached state objects.\n");
  }
  m_ReportedStateMismatches.clear();
  if (!m_ConstantBuffers.Init(device)) return false;
  if (!m_UtilityShaders.Init(device)) return false;

  {
    D3D11_QUERY_DESC desc{};
    desc.Query = D3D11_QUERY_EVENT;
    if (FAILED(device->CreateQuery(&desc, &m_pSyncQuery))) {
      SafeRelease(m_pSyncQuery);
    }
  }

  // Optional, for PIX / RenderDoc markers.
  if (FAILED(context->QueryInterface(IID_PPV_ARGS(&m_pAnnotation)))) {
    SafeRelease(m_pAnnotation);
  }

  CreateMatrixStacks();

  g_pShaderShadowDx11->Init();

  MeshMgr()->Init();
  const bool bToolsMode = CommandLine()->HasParm("-tools");
  MeshMgr()->UseFatVertices(bToolsMode);

  // Hardware caps are available now.
  m_SnapshotTable.Init();

  InitRenderState();

  // Default render target: the scene target.
  SetRenderTarget();

  ClearBuffers(true, true, true, -1, -1);

  return true;
}

void CShaderAPIDx11::OnDeviceShutdown() {
  if (!IsDeactivated()) {
    FlushBufferedPrimitives();
  }

  // Deallocate all textures
  DeleteAllTextures();

  // Release render targets
  ReleasePooledDepthBuffers();
  SafeRelease(m_pBackBufferCopySRV);
  SafeRelease(m_pBackBufferCopy);

  // Free objects that are used for rendering
  for (auto &q : m_OcclusionQueries) SafeRelease(q);
  m_OcclusionQueries.Purge();
  SafeRelease(m_pSyncQuery);
  SafeRelease(m_pAnnotation);

  m_SnapshotTable.Shutdown();
  MeshMgr()->Shutdown();

  m_UtilityShaders.Shutdown();
  m_ConstantBuffers.Shutdown();
  m_StateCache.Shutdown();

  FreeMatrixStacks();

  ResetDeviceContextState();
}

void CShaderAPIDx11::ReleaseShaderObjects() {
  // Standard texture handles stay: textures are released by the material
  // system, like in the D3D9 shader API.
  ReleasePooledDepthBuffers();
  SafeRelease(m_pBackBufferCopySRV);
  SafeRelease(m_pBackBufferCopy);

  // dimhotepus: The material system released its textures before this.  D3D11
  // destroys released objects only when the immediate context lets go of them
  // (views still bound, commands not submitted).  With no frame in between
  // (EnableHDR during a map load) their memory stayed in use while every
  // texture was created again: slow loads and driver stalls on GPUs with
  // little memory.  Unbind everything and submit now.
  auto *const context =
      IsDeactivated() ? nullptr : g_pShaderDeviceDx11->Context();
  if (context) {
    context->ClearState();
    context->Flush();
  }

  m_bShaderObjectsReleased.store(true, std::memory_order_release);

  // dimhotepus: Rebinds the constant buffers ClearState unbound (needs the
  // context); the next draw binds everything else again.
  if (context) {
    InvalidateDeviceState();
  } else {
    ResetDeviceContextState();
  }
}

void CShaderAPIDx11::ReleaseDeviceObjects() {
  LOCK_SHADERAPI();

  // Dynamic meshes and buffered primitives belong to the old device.  The
  // device is removed: nothing to draw them with.
  MeshMgr()->ReleaseBuffers();
  CBufferDx11Base::ReleaseAllDeviceBuffers();
  // Desired streams point to released buffers: the next mesh binds its own.
  for (auto &stream : m_Streams) stream = {};
  m_pIndexBuffer = nullptr;

  // The material system deleted its textures in ReleaseShaderObjects.  Any
  // left belong to someone else: their D3D resources go, the handles stay.
  int textures{0};
  for (ShaderAPITextureHandle_t h = m_Textures.Head();
       h != m_Textures.InvalidIndex(); h = m_Textures.Next(h)) {
    if (TextureIsAllocated(h)) ++textures;
  }
  if (textures) {
    Warning("shaderapidx11: %d texture(s) outside the material system lost "
            "their contents with the device.\n",
            textures);
  }
  ReleaseAllTextures();
  // dimhotepus: Releasing the textures dropped their multisampled copies.
  Assert(m_hMultisampleRenderTarget0 == INVALID_SHADERAPI_TEXTURE_HANDLE &&
         m_nUnresolvedMultisampleTextures == 0);

  ReleasePooledDepthBuffers();
  SafeRelease(m_pBackBufferCopySRV);
  SafeRelease(m_pBackBufferCopy);

  // Freed by the occlusion query manager in ReleaseShaderObjects already.
  Assert(m_OcclusionQueries.Count() == 0);
  for (auto &q : m_OcclusionQueries) SafeRelease(q);
  m_OcclusionQueries.Purge();
  // dimhotepus: A query begun before the device went away never ends.
  m_nOpenOcclusionQueries = 0;
  SafeRelease(m_pSyncQuery);
  SafeRelease(m_pAnnotation);

  m_UtilityShaders.Shutdown();
  m_ConstantBuffers.Shutdown();
  // Bumps the generation: state memos and per texture samplers are dropped.
  m_StateCache.Shutdown();

  g_pShaderManagerDx11->ReleaseDeviceObjects();

  ResetDeviceContextState();
}

bool CShaderAPIDx11::RestoreDeviceObjects() {
  LOCK_SHADERAPI();

  ID3D11Device5 *device = g_pShaderDeviceDx11->Device();
  ID3D11DeviceContext4 *context = g_pShaderDeviceDx11->Context();
  if (!device || !context) return false;

  m_StateCache.Init(device);
  if (!m_ConstantBuffers.Init(device)) return false;
  if (!m_UtilityShaders.Init(device)) return false;

  {
    D3D11_QUERY_DESC desc{};
    desc.Query = D3D11_QUERY_EVENT;
    if (FAILED(device->CreateQuery(&desc, &m_pSyncQuery))) {
      SafeRelease(m_pSyncQuery);
    }
  }

  if (FAILED(context->QueryInterface(IID_PPV_ARGS(&m_pAnnotation)))) {
    SafeRelease(m_pAnnotation);
  }

  // Shaders from disk again, under the same handles.
  int shaders{0};
  const int failed_shaders{g_pShaderManagerDx11->RestoreDeviceObjects(shaders)};
  if (failed_shaders) {
    Warning("shaderapidx11: %d shader combo(s) could not be restored.\n",
            failed_shaders);
  }

  int buffers{0};
  size_t buffer_bytes{0};
  CBufferDx11Base::RestoreAllDeviceBuffers(buffers, buffer_bytes);
  MeshMgr()->RestoreBuffers();

  DevMsg("shaderapidx11: Restored %d static shader combo(s), %d static "
         "buffer(s) (%.1f MiB).\n",
         shaders, buffers, buffer_bytes / (1024.0 * 1024.0));

  InvalidateDeviceState();
  SetRenderTarget();
  ResetViewportToBackBuffer();
  ClearBuffers(true, true, true, -1, -1);
  return true;
}

void CShaderAPIDx11::RestoreShaderObjects() {
  // dimhotepus: Textures can be downloaded again: the material system restores
  // them right after this (CShaderDeviceDx11::ReacquireResources).
  m_bShaderObjectsReleased.store(false, std::memory_order_release);

  // Scene targets may have changed size.
  SetRenderTarget();

  // dimhotepus: The viewport set for the old size is stale after a mode
  // change: a smaller one drew the frames until the engine set its viewport
  // into a corner.  D3D9 resets render state on its resize path
  // (ReacquireResourcesInternal( true, ... ) -> ResetRenderState sets the
  // viewport to the window client rectangle): use the new back buffer.
  ResetViewportToBackBuffer();

  InvalidateDeviceState();
}

void CShaderAPIDx11::ResetViewportToBackBuffer() {
  // An explicit size, not the "full target" marker (-1): GetViewports returns
  // it to shaders (CBaseVSShader::LoadViewportTransformScaledIntoVertexShaderConstant
  // divides it by the back buffer size) and to PickMatrix.  D3D9 never
  // returns the marker either.
  int width = 0, height = 0;
  GetBackBufferDimensions(width, height);

  D3DVIEWPORT9 &viewport = m_DynamicState.m_Viewport;
  viewport.X = viewport.Y = 0;
  if (width > 0 && height > 0) {
    viewport.Width = static_cast<DWORD>(width);
    viewport.Height = static_cast<DWORD>(height);
  } else {
    // No back buffer yet: full target, whatever it is at draw time.
    viewport.Width = viewport.Height = 0xFFFFFFFF;
  }
  viewport.MinZ = 0.0f;
  viewport.MaxZ = 1.0f;
}

void CShaderAPIDx11::HandleDeviceLost() {
  // D3D11 devices are not lost.  Device removal is handled by the device.
}

void CShaderAPIDx11::QueueResetRenderState() { m_bResetRenderStateNeeded = true; }

void CShaderAPIDx11::InitRenderState() {
  // Set the default shadow state
  g_pShaderShadowDx11->SetDefaultState();

  // Grab a snapshot of this state; we'll be using it to set the board
  // state to something well defined.
  m_SnapshotTable.TakeDefaultStateSnapshot();

  // dimhotepus: Also while deactivated: then it queues itself for the next
  // BeginFrame.  Skipped and never queued, the render state wasn't reset after
  // ClearSnapshots while deactivated.
  ResetRenderState();
}

void CShaderAPIDx11::InitVertexAndPixelShaders() {
  memset(m_VSFloatConstants, 0, sizeof(m_VSFloatConstants));
  memset(m_PSFloatConstants, 0, sizeof(m_PSFloatConstants));
  memset(m_VSIntConstants, 0, sizeof(m_VSIntConstants));
  memset(m_VSBoolConstants, 0, sizeof(m_VSBoolConstants));
  memset(m_PSIntConstants, 0, sizeof(m_PSIntConstants));
  memset(m_PSBoolConstants, 0, sizeof(m_PSBoolConstants));
  MarkAllConstantsDirty();

  SetStandardVertexShaderConstants(OVERBRIGHT);

  g_pShaderManagerDx11->SetVertexShaderIndex(0);
  g_pShaderManagerDx11->SetPixelShaderIndex(0);
}

// Resets the device context state the shader API caches.
void CShaderAPIDx11::ResetDeviceContextState() {
  // Unknown device context state: every cached pointer / value is set to a
  // value no real one has, so the next draw binds everything again.  Never
  // pass these sentinels to D3D11, see kUnknownBinding.
  memset(&m_Bound, 0xFF, sizeof(m_Bound));
  m_Bound.m_Topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  m_Bound.m_nStencilRef = ~0u;
  m_Bound.m_bViewportValid = false;
  m_Bound.m_bScissorValid = false;
  MarkAllConstantsDirty();
  m_AlphaTestParams[0] = -1.0f;
}

void CShaderAPIDx11::InvalidateDeviceState() {
  ResetDeviceContextState();

  if (!IsDeactivated()) {
    auto context = g_pShaderDeviceDx11->Context();
    m_ConstantBuffers.Rebind(context);
  }
}

void CShaderAPIDx11::ResetRenderState(bool bFullReset) {
  LOCK_SHADERAPI();

  if (!CanDownloadTextures()) {
    QueueResetRenderState();
    return;
  }

  m_bResettingRenderState = true;

  ResetDeviceContextState();

  // We're not in any snapshot, so the snapshot is invalid.
  m_nCurrentSnapshot = -1;

  m_CachedPolyOffsetProjectionMatrix = XMMatrixIdentity();
  m_CachedFastClipProjectionMatrix = XMMatrixIdentity();
  m_CachedFastClipPolyOffsetProjectionMatrix = XMMatrixIdentity();
  m_UsingTextureRenderTarget = false;

  m_SceneFogColor[0] = 0;
  m_SceneFogColor[1] = 0;
  m_SceneFogColor[2] = 0;
  m_SceneFogMode = MATERIAL_FOG_NONE;

  // This is state that isn't part of the snapshot per-se, because we
  // don't need it when it's actually time to render. This just helps us
  // clear buffers correctly.
  m_DynamicState.m_ClearColor = D3DCOLOR_XRGB(0, 0, 0);

  if (bFullReset) {
    InitVertexAndPixelShaders();
  } else {
    memset(m_VSFloatConstants, 0, sizeof(m_VSFloatConstants));
    memset(m_PSFloatConstants, 0, sizeof(m_PSFloatConstants));
    memset(m_VSIntConstants, 0, sizeof(m_VSIntConstants));
    memset(m_VSBoolConstants, 0, sizeof(m_VSBoolConstants));
    MarkAllConstantsDirty();

    SetStandardVertexShaderConstants(OVERBRIGHT);
  }

  // Set the dest alpha depth range.
  m_DynamicState.m_DestAlphaDepthRange =
      (g_pHardwareConfig->GetHDRType() == HDR_TYPE_FLOAT) ? 8192.0f : 192.0f;

  // Set the modulation color
  m_CachedAmbientLightCube = STATE_CHANGED;
  m_DynamicState.m_ConstantColor = 0xFFFFFFFF;
  Color4ub(255, 255, 255, 255);

  // Ambient light color
  m_DynamicState.m_Ambient = 0;
  SetRenderState(D3DRS_AMBIENT, m_DynamicState.m_Ambient);

  // Fog
  m_VertexShaderFogParams[0] = m_VertexShaderFogParams[1] = 0.0f;
  // Don't let z be zero, as some pixel shaders will divide by this.
  m_WorldSpaceCameraPositon.Init(0, 0, 0.01f, 0);
  m_DynamicState.m_FogColor = 0xFFFFFFFF;
  m_DynamicState.m_PixelFogColor[0] = m_DynamicState.m_PixelFogColor[1] =
      m_DynamicState.m_PixelFogColor[2] = m_DynamicState.m_PixelFogColor[3] =
          0.0f;
  m_DynamicState.m_bFogGammaCorrectionDisabled = false;
  m_DynamicState.m_FogEnable = false;
  m_DynamicState.m_SceneFog = MATERIAL_FOG_NONE;
  m_DynamicState.m_FogMode = D3DFOG_NONE;
  m_DynamicState.m_FogStart = -1;
  m_DynamicState.m_FogEnd = -1;
  m_DynamicState.m_FogMaxDensity = -1.0f;
  m_DynamicState.m_FogZ = 0.0f;

  FogStart(0);
  FogEnd(0);
  FogMaxDensity(1.0f);

  m_DynamicState.m_bSRGBWritesEnabled = false;
  m_DynamicState.m_bShaderWritesLinear = false;

  // Set the cull mode
  m_DynamicState.m_bCullEnabled = true;
  m_DynamicState.m_CullMode = D3DCULL_CCW;
  m_DynamicState.m_DesiredCullMode = D3DCULL_CCW;
  SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);

  // No shade mode yet
  m_DynamicState.m_ShadeMode = (D3DSHADEMODE)-1;
  ShadeMode(SHADER_SMOOTH);

  m_DynamicState.m_bHWMorphingEnabled = false;

  // Skinning...
  m_DynamicState.m_NumBones = 0;
  m_DynamicState.m_VertexBlend = (D3DVERTEXBLENDFLAGS)-1;
  m_DynamicState.m_NormalizeNormals = false;

  // Depth bias
  m_DynamicState.m_flDepthBias = 0.0f;
  m_DynamicState.m_flSlopeScaleDepthBias = 0.0f;

  m_DynamicState.m_bAlphaToCoverage = false;

  // Stencil (D3D9 defaults).
  m_DynamicState.m_Stencil.m_bEnable = false;
  m_DynamicState.m_Stencil.m_FailOp = D3DSTENCILOP_KEEP;
  m_DynamicState.m_Stencil.m_ZFailOp = D3DSTENCILOP_KEEP;
  m_DynamicState.m_Stencil.m_PassOp = D3DSTENCILOP_KEEP;
  m_DynamicState.m_Stencil.m_CompareFunc = D3DCMP_ALWAYS;
  m_DynamicState.m_Stencil.m_nReferenceValue = 0;
  m_DynamicState.m_Stencil.m_nTestMask = 0xFFFFFFFF;
  m_DynamicState.m_Stencil.m_nWriteMask = 0xFFFFFFFF;

  if (bFullReset) {
    SetAnisotropicLevel(1);
  }

  int i;
  for (i = 0; i < MAX_TEXTURE_STAGES; ++i) {
    TextureStageState_t &stage = m_DynamicState.m_TextureStage[i];
    stage.m_TextureTransformFlags = D3DTTFF_DISABLE;
    stage.m_BumpEnvMat00 = 1.0f;
    stage.m_BumpEnvMat01 = 0.0f;
    stage.m_BumpEnvMat10 = 0.0f;
    stage.m_BumpEnvMat11 = 1.0f;
  }

  for (i = 0; i < MAX_SAMPLERS; ++i) {
    SamplerState_t &sampler = m_DynamicState.m_SamplerState[i];
    sampler.m_BoundTexture = INVALID_SHADERAPI_TEXTURE_HANDLE;
    sampler.m_UTexWrap = D3DTADDRESS_WRAP;
    sampler.m_VTexWrap = D3DTADDRESS_WRAP;
    sampler.m_WTexWrap = D3DTADDRESS_WRAP;
    sampler.m_MagFilter = D3DTEXF_POINT;
    sampler.m_MinFilter = D3DTEXF_POINT;
    sampler.m_MipFilter = D3DTEXF_NONE;
    sampler.m_FinestMipmapLevel = 0;
    sampler.m_LodBias = 0.0f;
    sampler.m_TextureEnable = false;
    sampler.m_SRGBReadEnable = false;
  }

  for (i = 0; i < SHADER_VERTEXTEXTURE_COUNT; i++) {
    VertexTextureState_t &state = m_DynamicState.m_VertexTextureState[i];
    state.m_BoundTexture = INVALID_SHADERAPI_TEXTURE_HANDLE;
    state.m_UTexWrap = D3DTADDRESS_CLAMP;
    state.m_VTexWrap = D3DTADDRESS_CLAMP;
    state.m_MinFilter = D3DTEXF_POINT;
    state.m_MagFilter = D3DTEXF_POINT;
    state.m_MipFilter = D3DTEXF_POINT;
  }

  m_DynamicState.m_NumLights = 0;
  for (i = 0; i < MAX_NUM_LIGHTS; ++i) {
    m_DynamicState.m_LightEnable[i] = false;
    m_DynamicState.m_LightChanged[i] = STATE_CHANGED;
    m_DynamicState.m_LightEnableChanged[i] = STATE_CHANGED;
  }

  for (i = 0; i < NUM_MATRIX_MODES; ++i) {
    // By setting this to *not* be identity, we force an update...
    m_DynamicState.m_TransformType[i] = TRANSFORM_IS_GENERAL;
    m_DynamicState.m_TransformChanged[i] = STATE_CHANGED;
  }

  // Set the default shadow state, and the shadow state dependent dynamic
  // state with it.
  m_SnapshotTable.UseDefaultState();

  // Set the default dynamic state
  SetDefaultState();

  if (bFullReset) {
    // Load the identity matrices
    for (i = 0; i < NUM_MODEL_TRANSFORMS; ++i) {
      SetIdentityMatrix(m_boneMatrix[i]);
    }

    MatrixMode(MATERIAL_VIEW);
    LoadIdentity();

    MatrixMode(MATERIAL_PROJECTION);
    LoadIdentity();
  }

  // Viewport defaults to the window size
  ResetViewportToBackBuffer();

  // Be sure scissoring is off
  m_DynamicState.m_bScissorEnable = false;
  m_DynamicState.m_ScissorRect.left = -1;
  m_DynamicState.m_ScissorRect.top = -1;
  m_DynamicState.m_ScissorRect.right = -1;
  m_DynamicState.m_ScissorRect.bottom = -1;

  EnableFastClip(false);
  float fFakePlane[4];
  unsigned int iFakePlaneVal = 0xFFFFFFFF;
  fFakePlane[0] = fFakePlane[1] = fFakePlane[2] = fFakePlane[3] =
      *((float *)&iFakePlaneVal);
  // doing this to better wire up plane change detection
  SetFastClipPlane(fFakePlane);

  // No user clip planes in D3D11 (MaxUserClipPlanes is 0), fast clip is used.
  m_DynamicState.m_UserClipPlaneEnabled = 0;
  m_DynamicState.m_UserClipPlaneChanged = 0;
  m_DynamicState.m_UserClipLastUpdatedUsingFixedFunction = false;

  m_DynamicState.m_FastClipEnabled = false;
  m_DynamicState.m_bFastClipPlaneChanged = true;

  // User clip override
  m_DynamicState.m_bUserClipTransformOverride = false;
  m_DynamicState.m_UserClipTransform = XMMatrixIdentity();

  // Viewport defaults to the back buffer size
  {
    int w = 0, h = 0;
    GetBackBufferDimensions(w, h);
    ShaderViewport_t viewport;
    viewport.Init(0, 0, w, h);
    SetViewports(1, &viewport);
  }

  // No render mesh
  m_pRenderMesh = nullptr;

  // Make sure the vertex and index buffers are in a known state.
  m_VertexFormat = 0;
  m_nInputLayoutFlags = 0;
  m_hBoundVertexShader = VERTEX_SHADER_HANDLE_INVALID;
  m_hBoundPixelShader = PIXEL_SHADER_HANDLE_INVALID;

  // Default render target.
  SetRenderTarget();

  m_bResettingRenderState = false;
}

void CShaderAPIDx11::SetRenderState(D3DRENDERSTATETYPE state, DWORD val,
                                    bool bFlushBufferedPrimitivesIfChanged) {
  if (state < 0 || to_underlying( state ) >= to_underlying( MAX_NUM_RENDERSTATES )) return;

  if (m_DynamicState.m_RenderState[state] != val) {
    if (bFlushBufferedPrimitivesIfChanged && !IsDeactivated()) {
      FlushBufferedPrimitives();
    }
    m_DynamicState.m_RenderState[state] = val;
  }
}

void CShaderAPIDx11::ApplyShadowState(const ShadowState_t &state) {
  ApplyZBias(state);
  ApplyCullEnable(state.m_CullEnable);
  ApplyAlphaToCoverage(state.m_EnableAlphaToCoverage);
  SetVertexBlendState(state.m_VertexBlendEnable ? -1 : 0);
  m_SnapshotTable.ApplySRGBWriteEnable(state);
}

void CShaderAPIDx11::UseSnapshot(StateSnapshot_t snapshot) {
  m_SnapshotTable.UseSnapshot(snapshot);
}

//-----------------------------------------------------------------------------
// Mode
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::SetMode(void *hwnd, unsigned nAdapter,
                             const ShaderDeviceInfo_t &info) {
  return g_pShaderDeviceMgr->SetMode(hwnd, nAdapter, info) != nullptr;
}

void CShaderAPIDx11::ChangeVideoMode(const ShaderDeviceInfo_t &info) {
  g_pShaderDeviceDx11->QueueVideoModeChange(info);
}

void CShaderAPIDx11::GetBackBufferDimensions(int &nWidth, int &nHeight) const {
  g_pShaderDeviceDx11->GetBackBufferDimensions(nWidth, nHeight);
}

void CShaderAPIDx11::GetDXLevelDefaults(uint &max_dxlevel,
                                        uint &recommended_dxlevel) {
  max_dxlevel = g_pHardwareConfig->ActualCaps().m_nMaxDXSupportLevel;
  recommended_dxlevel = g_pHardwareConfig->ActualCaps().m_nDXSupportLevel;
}

bool CShaderAPIDx11::OwnGPUResources(bool bEnable) {
  if (m_bGPUOwned == bEnable) return false;

  m_bGPUOwned = bEnable;
  return true;
}

//-----------------------------------------------------------------------------
// Hardware sync
//-----------------------------------------------------------------------------
void CShaderAPIDx11::FlushHardware() {
  LOCK_SHADERAPI();

  FlushBufferedPrimitives();

  DiscardVertexBuffers();

  ForceHardwareSync();
}

void CShaderAPIDx11::ForceHardwareSync() {
  LOCK_SHADERAPI();
  VPROF("CShaderAPIDx11::ForceHardwareSync");

  if (IsDeactivated() || !m_pSyncQuery) return;

  auto context = g_pShaderDeviceDx11->Context();
  context->End(m_pSyncQuery);

  // Spin until the GPU is done with everything submitted so far.
  BOOL done = FALSE;
  HRESULT hr;
  while ((hr = context->GetData(m_pSyncQuery, &done, sizeof(done), 0)) ==
             S_FALSE &&
         !done) {
    ThreadPause();
  }

  if (FAILED(hr)) {
    // A hung / reset GPU shows up here first when the engine syncs each
    // frame: start the recovery right away instead of warning.
    if (IsDeviceRemovedError(hr)) {
      g_pShaderDeviceDx11->NotifyDeviceRemoved(hr);
      return;
    }

    Warning(__FUNCTION__ ": ID3D11DeviceContext::GetData failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
  }
}

void CShaderAPIDx11::EvictManagedResources() {
  // D3D11 manages residency itself.
  if (!IsDeactivated()) {
    auto context = g_pShaderDeviceDx11->Context();
    context->Flush();
  }
}

void CShaderAPIDx11::AcquireThreadOwnership() {}
void CShaderAPIDx11::ReleaseThreadOwnership() {}

//-----------------------------------------------------------------------------
// Caps queries
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::SupportsMSAAMode(int nMSAAMode) {
  if (IsDeactivated()) return false;

  UINT levels = 0;
  return SUCCEEDED(g_pShaderDeviceDx11->Device()
                       ->CheckMultisampleQualityLevels(
                           CShaderDeviceDx11::SceneColorFormat(),
                           static_cast<UINT>(nMSAAMode), &levels)) &&
         levels > 0;
}

bool CShaderAPIDx11::SupportsCSAAMode(int, int) {
  // CSAA is NVidia D3D9 only.
  return false;
}

bool CShaderAPIDx11::SupportsShadowDepthTextures() {
  return g_pHardwareConfig->Caps().m_bSupportsShadowDepthTextures;
}

bool CShaderAPIDx11::SupportsFetch4() { return false; }
bool CShaderAPIDx11::SupportsFetch4() const { return false; }
bool CShaderAPIDx11::SupportsBorderColor() const { return true; }

// Called while applying snapshots like in D3D9 (a render state there): no
// flush, the state is read at draw.
void CShaderAPIDx11::EnableAlphaToCoverage() {
  m_DynamicState.m_bAlphaToCoverage = true;
}

void CShaderAPIDx11::DisableAlphaToCoverage() {
  m_DynamicState.m_bAlphaToCoverage = false;
}

int CShaderAPIDx11::GetCurrentLightCombo() const {
  // DX8 only, stdshader_dx11 uses GetDX9LightState.
  Assert(0);
  return 0;
}

void CShaderAPIDx11::RecordString(const char *) {}

void CShaderAPIDx11::GetBufferedState(BufferedState_t &state) {
  memcpy(&state.m_Transform[0], &GetTransform(MATERIAL_MODEL),
         sizeof(state.m_Transform[0]));
  memcpy(&state.m_Transform[1], &GetTransform(MATERIAL_VIEW),
         sizeof(state.m_Transform[1]));
  memcpy(&state.m_Transform[2], &GetTransform(MATERIAL_PROJECTION),
         sizeof(state.m_Transform[2]));
  memcpy(&state.m_Viewport, &m_DynamicState.m_Viewport,
         sizeof(state.m_Viewport));
  state.m_PixelShader = m_Bound.m_pPixelShader;
  state.m_VertexShader = m_Bound.m_pVertexShader;
  for (int i = 0; i < g_pHardwareConfig->GetSamplerCount(); ++i) {
    state.m_BoundTexture[i] = m_DynamicState.m_SamplerState[i].m_BoundTexture;
  }
}

//-----------------------------------------------------------------------------
// PIX
//-----------------------------------------------------------------------------
void CShaderAPIDx11::BeginPIXEvent(unsigned long, const char *szName) {
  if (!m_pAnnotation || !m_pAnnotation->GetStatus()) return;

  wchar_t name[256];
  Q_UTF8ToUnicode(szName ? szName : "", name, sizeof(name));
  m_pAnnotation->BeginEvent(name);
}

void CShaderAPIDx11::EndPIXEvent() {
  if (!m_pAnnotation || !m_pAnnotation->GetStatus()) return;

  m_pAnnotation->EndEvent();
}

void CShaderAPIDx11::AdvancePIXFrame() {}

void CShaderAPIDx11::SetPIXMarker(unsigned long, const char *szName) {
  if (!m_pAnnotation || !m_pAnnotation->GetStatus()) return;

  wchar_t name[256];
  Q_UTF8ToUnicode(szName ? szName : "", name, sizeof(name));
  m_pAnnotation->SetMarker(name);
}

//-----------------------------------------------------------------------------
// Shader binding by handle (IShaderDevice created shaders)
//-----------------------------------------------------------------------------
void CShaderAPIDx11::BindVertexShader(VertexShaderHandle_t hVertexShader) {
  m_hBoundVertexShader = hVertexShader;
}

void CShaderAPIDx11::BindGeometryShader(GeometryShaderHandle_t hGeometryShader) {
  Assert(hGeometryShader == GEOMETRY_SHADER_HANDLE_INVALID);
  (void)hGeometryShader;
}

void CShaderAPIDx11::BindPixelShader(PixelShaderHandle_t hPixelShader) {
  m_hBoundPixelShader = hPixelShader;
}

// Unbinds resources because they are about to be deleted
void CShaderAPIDx11::Unbind(VertexShaderHandle_t hShader) {
  if (m_hBoundVertexShader == hShader)
    m_hBoundVertexShader = VERTEX_SHADER_HANDLE_INVALID;

  ID3D11VertexShader *pShader = g_pShaderDeviceDx11->GetVertexShader(hShader);
  if (pShader && m_Bound.m_pVertexShader == pShader && !IsDeactivated()) {
    g_pShaderDeviceDx11->Context()->VSSetShader(nullptr, nullptr, 0);
    m_Bound.m_pVertexShader = nullptr;
  }
}

void CShaderAPIDx11::Unbind(GeometryShaderHandle_t) {}

void CShaderAPIDx11::Unbind(PixelShaderHandle_t hShader) {
  if (m_hBoundPixelShader == hShader)
    m_hBoundPixelShader = PIXEL_SHADER_HANDLE_INVALID;

  ID3D11PixelShader *pShader = g_pShaderDeviceDx11->GetPixelShader(hShader);
  if (pShader && m_Bound.m_pPixelShader == pShader && !IsDeactivated()) {
    g_pShaderDeviceDx11->Context()->PSSetShader(nullptr, nullptr, 0);
    m_Bound.m_pPixelShader = nullptr;
  }
}

void CShaderAPIDx11::Unbind(HullShaderHandle_t) {}
void CShaderAPIDx11::Unbind(DomainShaderHandle_t) {}
void CShaderAPIDx11::Unbind(ComputeShaderHandle_t) {}

//-----------------------------------------------------------------------------
// Vertex / index streams (mesh code)
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetStreamSource(int nStream, ID3D11Buffer *pBuffer,
                                     UINT nOffset, UINT nStride) {
  Assert(nStream >= 0 && nStream < static_cast<int>(ARRAYSIZE(m_Streams)));
  if (nStream < 0 || nStream >= static_cast<int>(ARRAYSIZE(m_Streams))) return;

  StreamState_t &s = m_Streams[nStream];
  s.m_pBuffer = pBuffer;
  s.m_nOffset = nOffset;
  s.m_nStride = nStride;
}

void CShaderAPIDx11::SetIndexBuffer(ID3D11Buffer *pBuffer, DXGI_FORMAT format) {
  m_pIndexBuffer = pBuffer;
  m_IndexFormat = format;
}

void CShaderAPIDx11::SetZeroVertexBuffer(ID3D11Buffer *pBuffer) {
  m_pZeroVertexBuffer = pBuffer;
  m_Streams[kInputSlotZero].m_pBuffer = pBuffer;
  m_Streams[kInputSlotZero].m_nOffset = 0;
  m_Streams[kInputSlotZero].m_nStride = 0;

  if (!pBuffer && !IsDeactivated()) {
    // Buffer is about to be released.
    ID3D11Buffer *null_buffer = nullptr;
    const UINT zero = 0;
    g_pShaderDeviceDx11->Context()->IASetVertexBuffers(
        kInputSlotZero, 1, &null_buffer, &zero, &zero);
    m_Bound.m_Streams[kInputSlotZero] = {};
  }
}

void CShaderAPIDx11::UnbindVertexBuffer(ID3D11Buffer *pBuffer) {
  if (!pBuffer) return;

  for (UINT i = 0; i < ARRAYSIZE(m_Streams); ++i) {
    if (m_Streams[i].m_pBuffer == pBuffer) m_Streams[i] = {};

    if (m_Bound.m_Streams[i].m_pBuffer == pBuffer) {
      if (!IsDeactivated()) {
        ID3D11Buffer *null_buffer = nullptr;
        const UINT zero = 0;
        g_pShaderDeviceDx11->Context()->IASetVertexBuffers(
            i, 1, &null_buffer, &zero, &zero);
      }
      m_Bound.m_Streams[i] = {};
    }
  }
}

void CShaderAPIDx11::UnbindIndexBuffer(ID3D11Buffer *pBuffer) {
  if (!pBuffer) return;

  if (m_pIndexBuffer == pBuffer) m_pIndexBuffer = nullptr;

  if (m_Bound.m_pIndexBuffer == pBuffer) {
    if (!IsDeactivated()) {
      g_pShaderDeviceDx11->Context()->IASetIndexBuffer(
          nullptr, DXGI_FORMAT_R16_UINT, 0);
    }
    m_Bound.m_pIndexBuffer = nullptr;
  }
}

// IShaderAPI new style buffers are not used by the material system with the
// D3D9 style meshes, same as the D3D9 shader API.
void CShaderAPIDx11::BindVertexBuffer(int, IVertexBuffer *, int, int, int,
                                      VertexFormat_t, int) {}
void CShaderAPIDx11::BindIndexBuffer(IIndexBuffer *, int) {}
void CShaderAPIDx11::Draw(MaterialPrimitiveType_t, int, int) {}

//-----------------------------------------------------------------------------
// Per draw / per pass state
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetVertexDecl(VertexFormat_t vertexFormat,
                                   bool bHasColorMesh, bool bUsingFlex,
                                   bool bUsingMorph) {
  m_VertexFormat = vertexFormat;
  m_nInputLayoutFlags = (bHasColorMesh ? kInputLayoutStaticLit : 0u) |
                        (bUsingFlex ? kInputLayoutUsingFlex : 0u) |
                        (bUsingMorph ? kInputLayoutUsingMorph : 0u);
}

void CShaderAPIDx11::CommitStateChanges() {
  VPROF("CShaderAPIDx11::CommitStateChanges");
  CommitFastClipPlane();

  // D3D11 has vertex shaders only.
  CommitVertexShaderTransforms();

  if (m_pMaterial && m_pMaterial->IsVertexLit()) {
    CommitVertexShaderLighting();
  }
}

void CShaderAPIDx11::CommitPerPassStateChanges(StateSnapshot_t) {
  CommitPerPassVertexShaderTransforms();
  CommitPerPassFogMode(true);
}

//-----------------------------------------------------------------------------
// Draws
//-----------------------------------------------------------------------------
void CShaderAPIDx11::DrawPrimitive(D3DPRIMITIVETYPE mode, int nStartVertex,
                                   int nPrimitiveCount) {
  if (nPrimitiveCount <= 0) return;
  if (!CommitDrawState(mode)) return;

  g_pShaderDeviceDx11->Context()->Draw(
      VertexCountForPrimitives(mode, nPrimitiveCount), nStartVertex);
}

void CShaderAPIDx11::DrawIndexedPrimitive(D3DPRIMITIVETYPE mode,
                                          int nBaseVertexIndex, int,
                                          int, int nStartIndex,
                                          int nPrimitiveCount) {
  if (nPrimitiveCount <= 0) return;
  if (!m_pIndexBuffer) {
    AssertMsg(false, "DrawIndexedPrimitive without index buffer.");
    return;
  }
  if (!CommitDrawState(mode)) return;

  g_pShaderDeviceDx11->Context()->DrawIndexed(
      VertexCountForPrimitives(mode, nPrimitiveCount), nStartIndex,
      nBaseVertexIndex);
}

bool CShaderAPIDx11::CommitDrawState(D3DPRIMITIVETYPE mode) {
  VPROF("CShaderAPIDx11::CommitDrawState");

  if (IsDeactivated()) return false;

  const ShadowState_t *shadow = m_SnapshotTable.CurrentShadowState();
  const ShadowShaderState_t *shader = m_SnapshotTable.CurrentShadowShaderState();
  if (!shadow || !shader) return false;

  // dimhotepus: Textures drawn through a multisampled copy are resolved before
  // they are sampled.  First: a resolve draw resets the device context state
  // the commits below set.
  if (m_nUnresolvedMultisampleTextures > 0)
    ResolveSampledMultisampleTextures(*shadow);

  CommitShaders(*shadow, *shader);
  if (!m_Bound.m_pVertexShader) {
    // Skipped combo or no shader: D3D9 would draw garbage or nothing.
    return false;
  }

  CommitPipelineState(*shadow);
  CommitRenderTargets(*shadow);
  CommitViewportsAndScissor();
  CommitTextures(*shadow);
  CommitConstants(*shadow);
  CommitVertexStreams();

  const D3D11_PRIMITIVE_TOPOLOGY topology = ToD3D11(mode);
  if (m_Bound.m_Topology != topology) {
    g_pShaderDeviceDx11->Context()->IASetPrimitiveTopology(topology);
    m_Bound.m_Topology = topology;
  }

  return true;
}

void CShaderAPIDx11::CommitShaders(const ShadowState_t &,
                                   const ShadowShaderState_t &shader) {
  ID3D11VertexShader *vs = nullptr;
  ID3D11PixelShader *ps = nullptr;
  ID3D11InputLayout *layout = nullptr;
  // Output signature of a stdshader vertex shader, to link the pixel shader.
  OutputSignatureIndex_t vs_outputs = kInvalidOutputSignature;

  const dxbc::ShaderBindings *vs_bindings = nullptr;
  const dxbc::ShaderBindings *ps_bindings = nullptr;

  if (m_hBoundVertexShader != VERTEX_SHADER_HANDLE_INVALID) {
    vs = g_pShaderDeviceDx11->GetVertexShader(m_hBoundVertexShader);
    if (vs) {
      layout =
          g_pShaderDeviceDx11->GetInputLayout(m_hBoundVertexShader, m_VertexFormat);
    }
  } else if (shader.m_VertexShader != INVALID_SHADER) {
    const int index = max(0, g_pShaderManagerDx11->GetVertexShaderIndex());
    InputSignatureIndex_t signature = kInvalidInputSignature;
    vs = g_pShaderManagerDx11->GetVertexShader(shader.m_VertexShader, index,
                                               &signature, &vs_outputs);
    if (vs) {
      layout = g_pShaderManagerDx11->GetInputLayout(signature, m_VertexFormat,
                                                    m_nInputLayoutFlags);
      vs_bindings =
          g_pShaderManagerDx11->GetVertexShaderBindings(shader.m_VertexShader, index);
    }
  }

  if (m_hBoundPixelShader != PIXEL_SHADER_HANDLE_INVALID) {
    ps = g_pShaderDeviceDx11->GetPixelShader(m_hBoundPixelShader);
  } else if (shader.m_PixelShader != INVALID_SHADER) {
    const int index = max(0, g_pShaderManagerDx11->GetPixelShaderIndex());
    ps = g_pShaderManagerDx11->GetPixelShader(shader.m_PixelShader, index,
                                              vs ? vs_outputs
                                                 : kInvalidOutputSignature);
    if (ps) {
      ps_bindings =
          g_pShaderManagerDx11->GetPixelShaderBindings(shader.m_PixelShader, index);
    }
  }

  // Bindings of the shaders drawn with, see CommitTextures / CommitConstants.
  static_assert(static_cast<size_t>(MAX_SAMPLERS) <= dxbc::kMaxBindingResources);
  m_bVSBindingsKnown = vs_bindings != nullptr;
  m_VSBindings = vs_bindings ? *vs_bindings : dxbc::ShaderBindings{};
  m_bPSBindingsKnown = ps_bindings != nullptr;
  m_PSBindings = ps_bindings ? *ps_bindings : dxbc::ShaderBindings{};

  if (vs && !layout) {
    // Input layout creation failed (logged when created): skip the draw,
    // D3D11 can't draw a vertex shader with inputs without a layout.
    vs = nullptr;
  }

  auto context = g_pShaderDeviceDx11->Context();
  if (m_Bound.m_pVertexShader != vs) {
    context->VSSetShader(vs, nullptr, 0);
    m_Bound.m_pVertexShader = vs;
  }
  if (m_Bound.m_pPixelShader != ps) {
    context->PSSetShader(ps, nullptr, 0);
    m_Bound.m_pPixelShader = ps;
  }
  if (m_Bound.m_pInputLayout != layout) {
    context->IASetInputLayout(layout);
    m_Bound.m_pInputLayout = layout;
  }
}

void CShaderAPIDx11::SyncStateMemos() {
  const unsigned generation = m_StateCache.Generation();
  if (m_nStateMemoGeneration == generation) return;

  m_BlendMemo.Clear();
  m_DepthStencilMemo.Clear();
  m_RasterizerMemo.Clear();
  m_VertexSamplerMemo.Clear();
  m_pDefaultComparisonSampler = nullptr;
  m_nStateMemoGeneration = generation;
}

template <typename S, typename D>
void CShaderAPIDx11::ValidateState(S *state, const D &desc, const char *what,
                                   const StateKey &key) {
  // The cache returns one object per description: another object means the
  // key misses an input of the description.
  S *expected = nullptr;
  if constexpr (std::is_same_v<D, D3D11_BLEND_DESC>) {
    expected = m_StateCache.GetBlendState(desc);
  } else if constexpr (std::is_same_v<D, D3D11_DEPTH_STENCIL_DESC>) {
    expected = m_StateCache.GetDepthStencilState(desc);
  } else if constexpr (std::is_same_v<D, D3D11_RASTERIZER_DESC>) {
    expected = m_StateCache.GetRasterizerState(desc);
  } else {
    expected = m_StateCache.GetSamplerState(desc);
  }
  if (expected != state) ReportStateMismatch(what, key, state, expected);
}

void CShaderAPIDx11::ReportStateMismatch(const char *what, const StateKey &key,
                                         const void *cached,
                                         const void *expected) {
  const uint64 id = key.a ^ (key.b * 0x9E3779B97F4A7C15ULL) ^
                    (static_cast<uint64>(static_cast<unsigned char>(what[0]))
                     << 56);
  if (m_ReportedStateMismatches.size() < 64 &&
      m_ReportedStateMismatches.insert(id).second) {
    Warning("-dx11_state_validate: cached %s state %p for key %016llx:%016llx "
            "differs from the description built now (%p).\n",
            what, cached, static_cast<unsigned long long>(key.a),
            static_cast<unsigned long long>(key.b), expected);
  }
}

bool CShaderAPIDx11::IsRenderTarget0Multisampled() {
  // dimhotepus: A texture drawn through its multisampled copy.
  if (m_hMultisampleRenderTarget0 != INVALID_SHADERAPI_TEXTURE_HANDLE)
    return true;

  // The back buffer and the default depth buffer have the scene's samples,
  // texture render targets one (GetRenderTargetInfo).
  if (m_hRenderTargets[0] == SHADER_RENDERTARGET_NONE &&
      m_hDepthTarget == SHADER_RENDERTARGET_DEPTHBUFFER) {
    return g_pShaderDeviceDx11->SceneSampleCount() > 1;
  }
  RenderTargetInfo_t rt;
  return GetRenderTargetInfo(0, rt) && rt.m_nSamples > 1;
}

bool CShaderAPIDx11::IsAlphaToCoverageOn() {
  return m_DynamicState.m_bAlphaToCoverage &&
         g_pShaderDeviceDx11->IsAAEnabled() && IsRenderTarget0Multisampled();
}

void CShaderAPIDx11::CommitPipelineState(const ShadowState_t &shadow) {
  const CSnapshotTableDx11::CurrentState_t &overrides =
      m_SnapshotTable.CurrentState();
  auto context = g_pShaderDeviceDx11->Context();
  const bool msaa = g_pShaderDeviceDx11->IsAAEnabled();

  SyncStateMemos();
  ++m_StateStats.m_nDraws;
  const unsigned last_hits = m_BlendMemo.m_nLastHits +
                             m_DepthStencilMemo.m_nLastHits +
                             m_RasterizerMemo.m_nLastHits;

  // Blend.
  {
    BlendInputs in;
    in.m_bEnable = shadow.m_AlphaBlendEnable;
    SetBlendFactors(in, shadow.m_SrcBlend, shadow.m_DestBlend);
    in.m_Op = shadow.m_BlendOp;
    in.m_bSeparateAlpha = shadow.m_SeparateAlphaBlendEnable;
    in.m_SrcAlpha = shadow.m_SrcBlendAlpha;
    in.m_DestAlpha = shadow.m_DestBlendAlpha;
    in.m_OpAlpha = shadow.m_BlendOpAlpha;
    in.m_WriteMask = ColorWriteMask(
        shadow.m_ColorWriteEnable, overrides.m_bOverrideAlphaWriteEnable,
        overrides.m_bOverriddenAlphaWriteValue,
        overrides.m_bOverrideColorWriteEnable,
        overrides.m_bOverriddenColorWriteValue);
    // dimhotepus: Only while the bound target is multisampled.  On a single
    // sampled target A2C drops alpha below 0.5, so $alphatestreference 0.3
    // fences lost wires in water reflections, refractions and RT cameras.
    in.m_bAlphaToCoverage = IsAlphaToCoverageOn();

    const StateKey key = MakeBlendKey(in);
    ID3D11BlendState *state;
    if (!m_BlendMemo.Find(key, state)) {
      state = m_StateCache.GetBlendState(BuildBlendDesc(in));
      m_BlendMemo.Add(key, state);
    } else if (m_bValidateState) {
      ValidateState(state, BuildBlendDesc(in), "blend", key);
    }

    if (m_Bound.m_pBlendState != state) {
      context->OMSetBlendState(state, nullptr, 0xFFFFFFFF);
      m_Bound.m_pBlendState = state;
      ++m_StateStats.m_nBlendBinds;
    }
  }

  // Depth stencil.
  {
    DepthStencilInputs in;
    in.m_bDepthEnable = shadow.m_ZEnable != D3DZB_FALSE;
    in.m_bDepthWrite = shadow.m_ZWriteEnable;
    in.m_DepthFunc = shadow.m_ZFunc;
    if (overrides.m_bOverrideDepthEnable) {
      in.m_bDepthEnable = true;
      in.m_bDepthWrite = overrides.m_OverrideZWriteEnable;
    }
    if (overrides.m_ForceDepthFuncEquals) {
      in.m_DepthFunc = D3DCMP_EQUAL;
    }

    const StencilState_t &stencil = m_DynamicState.m_Stencil;
    in.m_bStencilEnable = stencil.m_bEnable;
    in.m_StencilFailOp = stencil.m_FailOp;
    in.m_StencilDepthFailOp = stencil.m_ZFailOp;
    in.m_StencilPassOp = stencil.m_PassOp;
    in.m_StencilFunc = stencil.m_CompareFunc;
    in.m_nStencilTestMask = stencil.m_nTestMask;
    in.m_nStencilWriteMask = stencil.m_nWriteMask;

    const StateKey key = MakeDepthStencilKey(in);
    ID3D11DepthStencilState *state;
    if (!m_DepthStencilMemo.Find(key, state)) {
      state = m_StateCache.GetDepthStencilState(BuildDepthStencilDesc(in));
      m_DepthStencilMemo.Add(key, state);
    } else if (m_bValidateState) {
      ValidateState(state, BuildDepthStencilDesc(in), "depth stencil", key);
    }

    const UINT ref = static_cast<UINT>(stencil.m_nReferenceValue & 0xFF);
    if (m_Bound.m_pDepthStencilState != state || m_Bound.m_nStencilRef != ref) {
      context->OMSetDepthStencilState(state, ref);
      m_Bound.m_pDepthStencilState = state;
      m_Bound.m_nStencilRef = ref;
      ++m_StateStats.m_nDepthStencilBinds;
    }
  }

  // Rasterizer.
  {
    RasterizerInputs in;
    in.m_FillMode = shadow.m_FillMode;
    in.m_CullMode = m_DynamicState.m_CullMode;
    in.m_flDepthBias = m_DynamicState.m_flDepthBias;
    in.m_flSlopeScaleDepthBias = m_DynamicState.m_flSlopeScaleDepthBias;
    in.m_bScissorEnable = m_DynamicState.m_bScissorEnable;
    in.m_bMultisample = msaa;

    const StateKey key = MakeRasterizerKey(in);
    ID3D11RasterizerState *state;
    if (!m_RasterizerMemo.Find(key, state)) {
      state = m_StateCache.GetRasterizerState(BuildRasterizerDesc(in));
      m_RasterizerMemo.Add(key, state);
    } else if (m_bValidateState) {
      ValidateState(state, BuildRasterizerDesc(in), "rasterizer", key);
    }

    if (m_Bound.m_pRasterizerState != state) {
      context->RSSetState(state);
      m_Bound.m_pRasterizerState = state;
      ++m_StateStats.m_nRasterizerBinds;
    }
  }

  if (m_BlendMemo.m_nLastHits + m_DepthStencilMemo.m_nLastHits +
          m_RasterizerMemo.m_nLastHits ==
      last_hits + 3) {
    ++m_StateStats.m_nPipelineUnchanged;
  }
}

// Direct3D 9 pixel centers are at integer coordinates, Direct3D 10+ ones at
// half integers.  Source compensates for D3D9 (e.g. CMatSystemSurface's
// Ortho( 0.5, 0.5, w + 0.5, h + 0.5 ) for VGUI, full screen quads in
// shaders), so shift D3D9 style draws by half a pixel to rasterize and sample
// exactly as D3D9 does.  Same as other D3D9 on D3D10+ / Vulkan layers.
static ConVar mat_dx11_d3d9_pixel_centers(
    "mat_dx11_d3d9_pixel_centers", "1", FCVAR_NONE,
    "Shift draws half a pixel to match Direct3D 9 pixel centers.");

void CShaderAPIDx11::CommitViewportsAndScissor() {
  auto context = g_pShaderDeviceDx11->Context();

  const float pixel_offset = mat_dx11_d3d9_pixel_centers.GetBool() ? 0.5f : 0.0f;

  RenderTargetInfo_t rt;
  const bool has_rt = GetRenderTargetInfo(0, rt);

  const D3DVIEWPORT9 &vp = m_DynamicState.m_Viewport;

  // D3D9 rejects (D3DERR_INVALIDCALL) an empty viewport or one not inside the
  // render target, and the device keeps the full target viewport
  // SetRenderTarget set.  The desired viewport may be stale for the bound
  // target (set for a bigger one, or for the old size after a mode change):
  // draw like D3D9 does, D3D11 would scale the image into it instead.
  const bool full_target_viewport =
      vp.Width == 0xFFFFFFFF || vp.Height == 0xFFFFFFFF ||
      vp.Width == 0 || vp.Height == 0 ||
      (has_rt && rt.m_nWidth != 0 && rt.m_nHeight != 0 &&
       (static_cast<uint64>(vp.X) + vp.Width > rt.m_nWidth ||
        static_cast<uint64>(vp.Y) + vp.Height > rt.m_nHeight));

  D3D11_VIEWPORT viewport;
  if (full_target_viewport) {
    viewport.TopLeftX = pixel_offset;
    viewport.TopLeftY = pixel_offset;
    viewport.Width = has_rt ? static_cast<float>(rt.m_nWidth) : 0.0f;
    viewport.Height = has_rt ? static_cast<float>(rt.m_nHeight) : 0.0f;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
  } else {
    viewport.TopLeftX = static_cast<float>(vp.X) + pixel_offset;
    viewport.TopLeftY = static_cast<float>(vp.Y) + pixel_offset;
    viewport.Width = static_cast<float>(vp.Width);
    viewport.Height = static_cast<float>(vp.Height);
    viewport.MinDepth = vp.MinZ;
    viewport.MaxDepth = vp.MaxZ;
  }

  if (!m_Bound.m_bViewportValid ||
      memcmp(&m_Bound.m_Viewport, &viewport, sizeof(viewport))) {
    context->RSSetViewports(1, &viewport);
    m_Bound.m_Viewport = viewport;
    m_Bound.m_bViewportValid = true;
  }

  if (m_DynamicState.m_bScissorEnable) {
    D3D11_RECT rect;
    rect.left = m_DynamicState.m_ScissorRect.left;
    rect.top = m_DynamicState.m_ScissorRect.top;
    rect.right = m_DynamicState.m_ScissorRect.right;
    rect.bottom = m_DynamicState.m_ScissorRect.bottom;

    if (!m_Bound.m_bScissorValid ||
        memcmp(&m_Bound.m_ScissorRect, &rect, sizeof(rect))) {
      context->RSSetScissorRects(1, &rect);
      m_Bound.m_ScissorRect = rect;
      m_Bound.m_bScissorValid = true;
    }
  }
}

void CShaderAPIDx11::CommitConstants(const ShadowState_t &shadow) {
  auto context = g_pShaderDeviceDx11->Context();

  // Alpha test, see FinalOutput in common_ps_fxc.h.
  // dimhotepus: Not while alpha goes to coverage. D3D9 vendor A2C (NVIDIA ATOC,
  // AMD A2M) turns the alpha test into coverage, the reference plays no part.
  // Clipping below it as well cut off the lower half of the edge ramp: fences
  // and foliage got harder, thinner edges than with D3D9.
  float alpha_test[4];
  if (shadow.m_AlphaTestEnable && !IsAlphaToCoverageOn()) {
    alpha_test[0] = shadow.m_AlphaRef / 255.0f;
    float less = 0, equal = 0, greater = 0;
    switch (shadow.m_AlphaFunc) {
      case D3DCMP_NEVER:
        break;
      case D3DCMP_LESS:
        less = 1;
        break;
      case D3DCMP_EQUAL:
        equal = 1;
        break;
      case D3DCMP_LESSEQUAL:
        less = equal = 1;
        break;
      case D3DCMP_GREATER:
        greater = 1;
        break;
      case D3DCMP_NOTEQUAL:
        less = greater = 1;
        break;
      case D3DCMP_GREATEREQUAL:
        greater = equal = 1;
        break;
      case D3DCMP_ALWAYS:
      default:
        less = equal = greater = 1;
        break;
    }
    alpha_test[1] = less;
    alpha_test[2] = equal;
    alpha_test[3] = greater;
  } else {
    alpha_test[0] = 0.0f;
    alpha_test[1] = alpha_test[2] = alpha_test[3] = 1.0f;
  }
  if (memcmp(alpha_test, m_AlphaTestParams, sizeof(alpha_test))) {
    memcpy(m_AlphaTestParams, alpha_test, sizeof(alpha_test));
    MarkConstantsDirty(kConstantBlockPSAlphaTest, 0, kPSAlphaTestRegisters);
  }

  // Registers the bound shaders read from each block: their constant buffer
  // declarations, everything when unknown, nothing without a shader.
  const auto needed = [](bool bound, bool known,
                         const dxbc::ShaderBindings &bindings, UINT slot,
                         ConstantBlock_t block) -> UINT {
    if (!bound) return 0;
    const UINT block_registers = CConstantBuffersDx11::BlockRegisters(block);
    return known ? min(bindings.m_ConstantBufferRegisters[slot], block_registers)
                 : block_registers;
  };
  const bool has_vs = m_Bound.m_pVertexShader != nullptr;
  const bool has_ps = m_Bound.m_pPixelShader != nullptr;
  const UINT vs_float = needed(has_vs, m_bVSBindingsKnown, m_VSBindings,
                               kFloatConstantBufferSlot, kConstantBlockVSFloat);
  const UINT vs_int_bool =
      needed(has_vs, m_bVSBindingsKnown, m_VSBindings,
             kIntBoolConstantBufferSlot, kConstantBlockVSIntBool);
  const UINT ps_float = needed(has_ps, m_bPSBindingsKnown, m_PSBindings,
                               kFloatConstantBufferSlot, kConstantBlockPSFloat);
  const UINT ps_int_bool =
      needed(has_ps, m_bPSBindingsKnown, m_PSBindings,
             kIntBoolConstantBufferSlot, kConstantBlockPSIntBool);
  const UINT ps_alpha_test =
      needed(has_ps, m_bPSBindingsKnown, m_PSBindings,
             kAlphaTestConstantBufferSlot, kConstantBlockPSAlphaTest);

  // int4 i0..i15, then bool b0..b15 as uint4.
  const auto pack_int_bool = [](int32 *data, const IntVector4D *ints,
                                const BOOL *bools) {
    memcpy(data, ints, kMaxBoolIntConstants * sizeof(IntVector4D));
    int32 *packed_bools = data + kMaxBoolIntConstants * 4;
    for (int i = 0; i < kMaxBoolIntConstants; ++i) {
      packed_bools[i * 4 + 0] = bools[i] ? 1 : 0;
      packed_bools[i * 4 + 1] = packed_bools[i * 4 + 2] =
          packed_bools[i * 4 + 3] = 0;
    }
  };
  static_assert(sizeof(IntVector4D) == 16);
  static_assert(kVSIntBoolRegisters == 2u * kMaxBoolIntConstants);
  static_assert(kPSIntBoolRegisters == 2u * kMaxBoolIntConstants);

  for (int pass = 0; pass < 2; ++pass) {
    CommitConstantBlock(context, kConstantBlockVSFloat, m_VSFloatConstants,
                        vs_float);

    if (vs_int_bool) {
      alignas(16) int32 data[kVSIntBoolRegisters * 4];
      pack_int_bool(data, m_VSIntConstants, m_VSBoolConstants);
      CommitConstantBlock(context, kConstantBlockVSIntBool, data, vs_int_bool);
    }

    CommitConstantBlock(context, kConstantBlockPSFloat, m_PSFloatConstants,
                        ps_float);

    if (ps_int_bool) {
      alignas(16) int32 data[kPSIntBoolRegisters * 4];
      pack_int_bool(data, m_PSIntConstants, m_PSBoolConstants);
      CommitConstantBlock(context, kConstantBlockPSIntBool, data, ps_int_bool);
    }

    CommitConstantBlock(context, kConstantBlockPSAlphaTest, m_AlphaTestParams,
                        ps_alpha_test);

    // Ring buffer wrapped: blocks uploaded before the wrap point to discarded
    // data.  The wrap forgot what the ring holds, so the second pass uploads
    // them again (once, the ring is empty now).
    if (!m_ConstantBuffers.ConsumeWrapped() || pass == 1) break;
  }
}

void CShaderAPIDx11::MarkConstantsDirty(ConstantBlock_t block, UINT first,
                                        UINT count) {
  if (!count) return;
  DirtyRange_t &dirty = m_ConstantsDirty[block];
  if (dirty.m_nFirst >= dirty.m_nEnd) {
    dirty.m_nFirst = first;
    dirty.m_nEnd = first + count;
  } else {
    dirty.m_nFirst = min(dirty.m_nFirst, first);
    dirty.m_nEnd = max(dirty.m_nEnd, first + count);
  }
}

void CShaderAPIDx11::MarkAllConstantsDirty() {
  for (unsigned i = 0; i < kConstantBlockCount; ++i) {
    const auto block = static_cast<ConstantBlock_t>(i);
    m_ConstantsDirty[block].m_nFirst = 0;
    m_ConstantsDirty[block].m_nEnd = CConstantBuffersDx11::BlockRegisters(block);
  }
}

void CShaderAPIDx11::CommitConstantBlock(ID3D11DeviceContext1 *context,
                                         ConstantBlock_t block,
                                         const void *data, UINT needed) {
  if (!needed) return;

  DirtyRange_t &dirty = m_ConstantsDirty[block];
  // The shader reads a changed register, or registers the bound buffer
  // doesn't hold.
  const bool stale = dirty.m_nFirst < min(dirty.m_nEnd, needed);
  if (!stale && m_ConstantBuffers.UploadedRegisters(block) >= needed) return;

  if (!m_ConstantBuffers.Upload(context, block, data, needed)) return;

  // Changes past the uploaded registers stay dirty for shaders reading more.
  const UINT uploaded = m_ConstantBuffers.UploadedRegisters(block);
  if (dirty.m_nEnd <= uploaded) {
    dirty.m_nFirst = dirty.m_nEnd = 0;
  } else {
    dirty.m_nFirst = max(dirty.m_nFirst, uploaded);
  }
}

void CShaderAPIDx11::CommitVertexStreams() {
  auto context = g_pShaderDeviceDx11->Context();

  // Zero stream for shader inputs the vertex format doesn't have.
  m_Streams[kInputSlotZero].m_pBuffer = m_pZeroVertexBuffer;
  m_Streams[kInputSlotZero].m_nOffset = 0;
  m_Streams[kInputSlotZero].m_nStride = 0;

  for (UINT i = 0; i < ARRAYSIZE(m_Streams); ++i) {
    const StreamState_t &want = m_Streams[i];
    StreamState_t &bound = m_Bound.m_Streams[i];
    if (want.m_pBuffer != bound.m_pBuffer || want.m_nOffset != bound.m_nOffset ||
        want.m_nStride != bound.m_nStride) {
      context->IASetVertexBuffers(i, 1, &want.m_pBuffer, &want.m_nStride,
                                  &want.m_nOffset);
      bound = want;
    }
  }

  if (m_Bound.m_pIndexBuffer != m_pIndexBuffer ||
      m_Bound.m_IndexFormat != m_IndexFormat) {
    context->IASetIndexBuffer(m_pIndexBuffer, m_IndexFormat, 0);
    m_Bound.m_pIndexBuffer = m_pIndexBuffer;
    m_Bound.m_IndexFormat = m_IndexFormat;
  }
}

//-----------------------------------------------------------------------------
// Viewports, scissor
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetViewports(int nCount,
                                  const ShaderViewport_t *pViewports) {
  Assert(nCount == 1 && pViewports[0].m_nVersion == SHADER_VIEWPORT_VERSION);
  if (nCount != 1) return;

  LOCK_SHADERAPI();

  D3DVIEWPORT9 viewport;
  viewport.X = pViewports[0].m_nTopLeftX;
  viewport.Y = pViewports[0].m_nTopLeftY;
  viewport.Width = pViewports[0].m_nWidth;
  viewport.Height = pViewports[0].m_nHeight;
  viewport.MinZ = pViewports[0].m_flMinZ;
  viewport.MaxZ = pViewports[0].m_flMaxZ;

  // Clamp the viewport to the current render target...
  if (!m_UsingTextureRenderTarget) {
    // Clamp to both the back buffer and the window, if it is resizing
    int nMaxWidth = 0, nMaxHeight = 0;
    GetBackBufferDimensions(nMaxWidth, nMaxHeight);

    if ((viewport.Width > (unsigned int)nMaxWidth) && (nMaxWidth > 0)) {
      viewport.Width = nMaxWidth;
    }
    if ((viewport.Height > (unsigned int)nMaxHeight) && (nMaxHeight > 0)) {
      viewport.Height = nMaxHeight;
    }
  } else {
    if (viewport.Width > (unsigned int)m_ViewportMaxWidth) {
      viewport.Width = m_ViewportMaxWidth;
    }
    if (viewport.Height > (unsigned int)m_ViewportMaxHeight) {
      viewport.Height = m_ViewportMaxHeight;
    }
  }

  // FIXME: Once we extract buffered primitives out, we can directly fill in
  // desired state and avoid the memcmp and copy
  if (memcmp(&m_DynamicState.m_Viewport, &viewport, sizeof(D3DVIEWPORT9))) {
    if (!IsDeactivated()) {
      // State changed... need to flush the dynamic buffer
      FlushBufferedPrimitives();
    }

    memcpy(&m_DynamicState.m_Viewport, &viewport, sizeof(D3DVIEWPORT9));
  }
}

int CShaderAPIDx11::GetViewports(ShaderViewport_t *pViewports,
                                 int nMax) const {
  if (!pViewports || nMax == 0) return 1;

  LOCK_SHADERAPI();

  pViewports[0].m_nTopLeftX = m_DynamicState.m_Viewport.X;
  pViewports[0].m_nTopLeftY = m_DynamicState.m_Viewport.Y;
  pViewports[0].m_nWidth = m_DynamicState.m_Viewport.Width;
  pViewports[0].m_nHeight = m_DynamicState.m_Viewport.Height;
  pViewports[0].m_flMinZ = m_DynamicState.m_Viewport.MinZ;
  pViewports[0].m_flMaxZ = m_DynamicState.m_Viewport.MaxZ;
  return 1;
}

void CShaderAPIDx11::SetScissorRect(const int nLeft, const int nTop,
                                    const int nRight, const int nBottom,
                                    const bool bEnableScissor) {
  Assert((nLeft <= nRight) && (nTop <= nBottom));

  RECT newScissorRect;
  newScissorRect.left = nLeft;
  newScissorRect.top = nTop;
  newScissorRect.right = nRight;
  newScissorRect.bottom = nBottom;

  if (!m_bResettingRenderState) {
    const bool bEnableChanged =
        m_DynamicState.m_bScissorEnable != bEnableScissor;
    const bool bRectChanged =
        memcmp(&newScissorRect, &m_DynamicState.m_ScissorRect, sizeof(RECT)) !=
        0;

    if (!bEnableChanged && !bRectChanged) return;
  }

  if (!IsDeactivated()) {
    // Flush buffered primitives before changing the scissor rect.
    FlushBufferedPrimitives();
  }

  m_DynamicState.m_bScissorEnable = bEnableScissor;
  memcpy(&m_DynamicState.m_ScissorRect, &newScissorRect, sizeof(RECT));
}

//-----------------------------------------------------------------------------
// Stencil
//-----------------------------------------------------------------------------
#define SET_STENCIL_STATE(field, value)       \
  do {                                        \
    LOCK_SHADERAPI();                         \
    if (m_DynamicState.m_Stencil.field != (value)) { \
      FlushBufferedPrimitives();              \
      m_DynamicState.m_Stencil.field = (value); \
    }                                         \
  } while (false)

void CShaderAPIDx11::SetStencilEnable(bool onoff) {
  SET_STENCIL_STATE(m_bEnable, onoff);
}

void CShaderAPIDx11::SetStencilFailOperation(StencilOperation_t op) {
  SET_STENCIL_STATE(m_FailOp, static_cast<D3DSTENCILOP>(op));
}

void CShaderAPIDx11::SetStencilZFailOperation(StencilOperation_t op) {
  SET_STENCIL_STATE(m_ZFailOp, static_cast<D3DSTENCILOP>(op));
}

void CShaderAPIDx11::SetStencilPassOperation(StencilOperation_t op) {
  SET_STENCIL_STATE(m_PassOp, static_cast<D3DSTENCILOP>(op));
}

void CShaderAPIDx11::SetStencilCompareFunction(
    StencilComparisonFunction_t cmpfn) {
  SET_STENCIL_STATE(m_CompareFunc, static_cast<D3DCMPFUNC>(cmpfn));
}

void CShaderAPIDx11::SetStencilReferenceValue(int ref) {
  SET_STENCIL_STATE(m_nReferenceValue, ref);
}

void CShaderAPIDx11::SetStencilTestMask(uint32 msk) {
  SET_STENCIL_STATE(m_nTestMask, msk);
}

void CShaderAPIDx11::SetStencilWriteMask(uint32 msk) {
  SET_STENCIL_STATE(m_nWriteMask, msk);
}

#undef SET_STENCIL_STATE

//-----------------------------------------------------------------------------
// Occlusion queries
//-----------------------------------------------------------------------------
ShaderAPIOcclusionQuery_t CShaderAPIDx11::CreateOcclusionQueryObject() {
  if (IsDeactivated()) return INVALID_SHADERAPI_OCCLUSION_QUERY_HANDLE;

  D3D11_QUERY_DESC desc{};
  desc.Query = D3D11_QUERY_OCCLUSION;

  win::com::com_ptr<ID3D11Query> query;
  const HRESULT hr{g_pShaderDeviceDx11->Device()->CreateQuery(&desc, &query)};
  if (FAILED(hr)) {
    Warning(__FUNCTION__ ": ID3D11Device::CreateQuery failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return INVALID_SHADERAPI_OCCLUSION_QUERY_HANDLE;
  }

  m_OcclusionQueries.AddToTail(query);
  return reinterpret_cast<ShaderAPIOcclusionQuery_t>(query.GetInterfacePtr());
}

void CShaderAPIDx11::DestroyOcclusionQueryObject(
    ShaderAPIOcclusionQuery_t handle) {
  auto *query = reinterpret_cast<ID3D11Query *>(handle);
  for (int i = 0; i < m_OcclusionQueries.Count(); ++i) {
    if (m_OcclusionQueries[i].GetInterfacePtr() == query) {
      SafeRelease(m_OcclusionQueries[i]);
      m_OcclusionQueries.FastRemove(i);
      return;
    }
  }
}

void CShaderAPIDx11::BeginOcclusionQueryDrawing(
    ShaderAPIOcclusionQuery_t handle) {
  if (IsDeactivated() || handle == INVALID_SHADERAPI_OCCLUSION_QUERY_HANDLE)
    return;

  FlushBufferedPrimitives();
  g_pShaderDeviceDx11->Context()->Begin(
      reinterpret_cast<ID3D11Query *>(handle));
  // dimhotepus: No resolve draws while it counts.
  ++m_nOpenOcclusionQueries;
}

void CShaderAPIDx11::EndOcclusionQueryDrawing(ShaderAPIOcclusionQuery_t handle) {
  if (handle == INVALID_SHADERAPI_OCCLUSION_QUERY_HANDLE) return;

  if (!IsDeactivated()) {
    FlushBufferedPrimitives();
    g_pShaderDeviceDx11->Context()->End(
        reinterpret_cast<ID3D11Query *>(handle));
  }

  // dimhotepus: After the buffered draws, which are still in it.  Even when
  // the device went away since it began.
  if (m_nOpenOcclusionQueries > 0) --m_nOpenOcclusionQueries;
}

int CShaderAPIDx11::OcclusionQuery_GetNumPixelsRendered(
    ShaderAPIOcclusionQuery_t handle, bool bFlush) {
  LOCK_SHADERAPI();

  if (IsDeactivated() || handle == INVALID_SHADERAPI_OCCLUSION_QUERY_HANDLE)
    return OCCLUSION_QUERY_RESULT_ERROR;

  UINT64 pixels = 0;
  const HRESULT hr{g_pShaderDeviceDx11->Context()->GetData(
      reinterpret_cast<ID3D11Query *>(handle), &pixels, sizeof(pixels),
      bFlush ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH)};
  if (hr == S_FALSE) return OCCLUSION_QUERY_RESULT_PENDING;
  if (FAILED(hr)) return OCCLUSION_QUERY_RESULT_ERROR;

  return static_cast<int>(min(pixels, static_cast<UINT64>(INT_MAX)));
}

void CShaderAPIDx11::ForceDepthFuncEquals( bool bEnable )
{
	LOCK_SHADERAPI();
	if ( !IsDeactivated() )
	{
		m_SnapshotTable.ForceDepthFuncEquals( bEnable );
	}
}

void CShaderAPIDx11::OverrideDepthEnable( bool bEnable, bool bDepthEnable )
{
	LOCK_SHADERAPI();
	if ( !IsDeactivated() )
	{
		m_SnapshotTable.OverrideDepthEnable( bEnable, bDepthEnable );
	}
}

void CShaderAPIDx11::OverrideAlphaWriteEnable( bool bOverrideEnable, bool bAlphaWriteEnable )
{
	LOCK_SHADERAPI();
	if ( !IsDeactivated() )
	{
		m_SnapshotTable.OverrideAlphaWriteEnable( bOverrideEnable, bAlphaWriteEnable );
	}
}

void CShaderAPIDx11::OverrideColorWriteEnable( bool bOverrideEnable, bool bColorWriteEnable )
{
	LOCK_SHADERAPI();
	if ( !IsDeactivated() )
	{
		m_SnapshotTable.OverrideColorWriteEnable( bOverrideEnable, bColorWriteEnable );
	}
}

void CShaderAPIDx11::SetRasterState( const ShaderRasterState_t& state )
{
	// FIXME: Implement!
}

//-----------------------------------------------------------------------------
// Returns the current cull mode of the current material (for selection mode only)
//-----------------------------------------------------------------------------
D3DCULL CShaderAPIDx11::GetCullMode() const
{
	Assert( m_pMaterial );
	if ( m_pMaterial->GetMaterialVarFlag( MATERIAL_VAR_NOCULL ) )
		return D3DCULL_NONE;
	return m_DynamicState.m_DesiredCullMode;
}

int CShaderAPIDx11::CompareSnapshots( StateSnapshot_t snapshot0, StateSnapshot_t snapshot1 )
{
	LOCK_SHADERAPI();
	// dimhotepus: Comment unused shadows.
	//const ShadowState_t &shadow0 = m_SnapshotTable.GetSnapshot(snapshot0);
	//const ShadowState_t &shadow1 = m_SnapshotTable.GetSnapshot(snapshot1);
	const ShadowShaderState_t &shader0 = m_SnapshotTable.GetSnapshotShader(snapshot0);
	const ShadowShaderState_t &shader1 = m_SnapshotTable.GetSnapshotShader(snapshot1);

	intp dVertex = shader0.m_VertexShader - shader1.m_VertexShader;
	if ( dVertex )
		// dimhotepus: Normalize for comparison.
		return dVertex > 0 ? 1 : -1;
	int dVCombo = shader0.m_nStaticVshIndex - shader1.m_nStaticVshIndex;
	if ( dVCombo)
		return dVCombo;

	intp dPixel = shader0.m_PixelShader - shader1.m_PixelShader;
	if ( dPixel )
		// dimhotepus: Normalize for comparison.
		return dPixel > 0 ? 1 : -1;
	int dPCombo = shader0.m_nStaticPshIndex - shader1.m_nStaticPshIndex;
	if ( dPCombo)
		return dPCombo;

	// dimhotepus: Normalize for comparison.
	return (snapshot0 - snapshot1) > 0 ? 1 : -1;
}

//-----------------------------------------------------------------------------
// Gets the vertex format for a particular snapshot id
//-----------------------------------------------------------------------------
VertexFormat_t CShaderAPIDx11::ComputeVertexUsage( int num, StateSnapshot_t* pIds ) const
{
	LOCK_SHADERAPI();
	if (num == 0)
		return 0;

	// We don't have to all sorts of crazy stuff if there's only one snapshot
	if ( num == 1 )
	{
		const ShadowShaderState_t& state = m_SnapshotTable.GetSnapshotShader( pIds[0] );
		return state.m_VertexUsage;
	}

	Assert( pIds );

	// Aggregating vertex formats is a little tricky;
	// For example, what do we do when two passes want user data? 
	// Can we assume they are the same? For now, I'm going to
	// just print a warning in debug.

	VertexCompressionType_t compression = VERTEX_COMPRESSION_INVALID;
	int userDataSize = 0;
	int numBones = 0;
	int texCoordSize[VERTEX_MAX_TEXTURE_COORDINATES] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	int flags = 0;

	for (int i = num; --i >= 0; )
	{
		const ShadowShaderState_t& state = m_SnapshotTable.GetSnapshotShader( pIds[i] );
		VertexFormat_t fmt = state.m_VertexUsage;
		flags |= VertexFlags(fmt);

		VertexCompressionType_t newCompression = CompressionType( fmt );
		if ( ( compression != newCompression ) && ( compression != VERTEX_COMPRESSION_INVALID ) )
		{
			Warning("Encountered a material with two passes that specify different vertex compression types!\n");
			compression = VERTEX_COMPRESSION_NONE; // Be safe, disable compression
		}

		int newNumBones = NumBoneWeights(fmt);
		if ((numBones != newNumBones) && (newNumBones != 0))
		{
			if (numBones != 0)
			{
				Warning("Encountered a material with two passes that use different numbers of bones!\n");
			}
			numBones = newNumBones;
		}

		int newUserSize = UserDataSize(fmt);
		if ((userDataSize != newUserSize) && (newUserSize != 0))
		{
			if (userDataSize != 0)
			{
				Warning("Encountered a material with two passes that use different user data sizes!\n");
			}
			userDataSize = newUserSize;
		}

		for ( int j = 0; j < VERTEX_MAX_TEXTURE_COORDINATES; ++j )
		{
			int newSize = TexCoordSize( (TextureStage_t)j, fmt );
			if ( ( texCoordSize[j] != newSize ) && ( newSize != 0 ) )
			{
				if ( texCoordSize[j] != 0 ) 
				{
					Warning("Encountered a material with two passes that use different texture coord sizes!\n");
				}
				if ( texCoordSize[j] < newSize )
				{
					texCoordSize[j] = newSize;
				}
			}
		}
	}

	return MeshMgr()->ComputeVertexFormat( flags, VERTEX_MAX_TEXTURE_COORDINATES, 
		texCoordSize, numBones, userDataSize );
}

VertexFormat_t CShaderAPIDx11::ComputeVertexFormat( int num, StateSnapshot_t* pIds ) const
{
	LOCK_SHADERAPI();
	VertexFormat_t fmt = ComputeVertexUsage( num, pIds );
	return fmt;
}

//-----------------------------------------------------------------------------
// What fields in the morph do we actually use?
//-----------------------------------------------------------------------------
MorphFormat_t CShaderAPIDx11::ComputeMorphFormat( int numSnapshots, StateSnapshot_t* pIds ) const
{
	LOCK_SHADERAPI();
	MorphFormat_t format = 0;
	for ( int i = 0; i < numSnapshots; ++i )
	{
		MorphFormat_t fmt = m_SnapshotTable.GetSnapshotShader( pIds[i] ).m_MorphUsage;
		format |= VertexFlags(fmt);
	}
	return format;
}

//-----------------------------------------------------------------------------
// Cull mode..
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetCullModeState( bool bEnable, D3DCULL nDesiredCullMode )
{ 
	D3DCULL nCullMode = bEnable ? nDesiredCullMode : D3DCULL_NONE;
	if ( nCullMode != m_DynamicState.m_CullMode )
	{
		SetRenderState( D3DRS_CULLMODE, nCullMode );
		m_DynamicState.m_CullMode = nCullMode;
	}
}

void CShaderAPIDx11::ApplyCullEnable( bool bEnable )
{
	m_DynamicState.m_bCullEnabled = bEnable;
	SetCullModeState( m_DynamicState.m_bCullEnabled, m_DynamicState.m_DesiredCullMode );
}

void CShaderAPIDx11::CullMode( MaterialCullMode_t nCullMode )
{
	LOCK_SHADERAPI();
	D3DCULL nNewCullMode;
	switch( nCullMode )
	{
	case MATERIAL_CULLMODE_CCW:
		// Culls backfacing polys (normal)
		nNewCullMode = D3DCULL_CCW;
		break;

	case MATERIAL_CULLMODE_CW:
		// Culls frontfacing polys
		nNewCullMode = D3DCULL_CW;
		break;

	default:
		Warning( "CullMode: invalid cullMode\n" );
		return;
	}

	if (m_DynamicState.m_DesiredCullMode != nNewCullMode)
	{
		FlushBufferedPrimitives();
		m_DynamicState.m_DesiredCullMode = nNewCullMode;
		SetCullModeState( m_DynamicState.m_bCullEnabled, m_DynamicState.m_DesiredCullMode );
	}
}

//-----------------------------------------------------------------------------
// Vertex blending
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetVertexBlendState( int numBones )
{
	if (numBones < 0)
	{
		numBones = m_DynamicState.m_NumBones;
	}

	// For fixed-function, the number of weights is actually one less than
	// the number of bones
	if (numBones > 0)
		--numBones;

	bool normalizeNormals = true;
	D3DVERTEXBLENDFLAGS vertexBlend;
	switch(numBones)
	{
	case 0:
		vertexBlend = D3DVBF_DISABLE;
		normalizeNormals = false;
		break;

	case 1:
		vertexBlend = D3DVBF_1WEIGHTS;
		break;

	case 2:
		vertexBlend = D3DVBF_2WEIGHTS;
		break;

	case 3:
		vertexBlend = D3DVBF_3WEIGHTS;
		break;

	default:
		vertexBlend = D3DVBF_DISABLE;
		Assert(0);
		break;
	}

	if (m_DynamicState.m_VertexBlend != vertexBlend)
	{
		m_DynamicState.m_VertexBlend  = vertexBlend;
		SetRenderState( D3DRS_VERTEXBLEND, vertexBlend );
	}

	// Activate normalize normals when skinning is on
	if (m_DynamicState.m_NormalizeNormals != normalizeNormals)
	{
		m_DynamicState.m_NormalizeNormals  = normalizeNormals;
		SetRenderState( D3DRS_NORMALIZENORMALS, normalizeNormals );
	}
}

void CShaderAPIDx11::EnabledSRGBWrite( bool bEnabled, bool bShaderWritesLinear )
{
	m_DynamicState.m_bSRGBWritesEnabled = bEnabled;
	m_DynamicState.m_bShaderWritesLinear = bShaderWritesLinear;

	if ( g_pHardwareConfig->SupportsPixelShaders_2_b() )
	{
		UpdatePixelFogColorConstant();

		if ( bEnabled && g_pHardwareConfig->NeedsShaderSRGBConversion() )
			BindTexture( SHADER_SAMPLER15, m_hLinearToGammaTableTexture );
		else
			BindTexture( SHADER_SAMPLER15, m_hLinearToGammaTableIdentityTexture );
	}
}

void CShaderAPIDx11::ApplyAlphaToCoverage( bool bEnable )
{
	if ( mat_alphacoverage.GetBool() )
	{
		if ( bEnable )
			EnableAlphaToCoverage();
		else
			DisableAlphaToCoverage();
	}
	else
	{
		DisableAlphaToCoverage();
	}
}

//-----------------------------------------------------------------------------
// Returns true if the state snapshot is translucent
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::IsTranslucent( StateSnapshot_t id ) const
{
	LOCK_SHADERAPI();
	return m_SnapshotTable.GetSnapshot(id).m_AlphaBlendEnable;
}

//-----------------------------------------------------------------------------
// Returns true if the state snapshot is alpha tested
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::IsAlphaTested( StateSnapshot_t id ) const
{
	LOCK_SHADERAPI();
	return m_SnapshotTable.GetSnapshot(id).m_AlphaTestEnable;
}

//-----------------------------------------------------------------------------
// Gets at the shadow state for a particular state snapshot
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::IsDepthWriteEnabled( StateSnapshot_t id ) const
{
	LOCK_SHADERAPI();
	return m_SnapshotTable.GetSnapshot(id).m_ZWriteEnable;
}

//-----------------------------------------------------------------------------
// Returns true if the state snapshot uses shaders
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::UsesVertexAndPixelShaders( StateSnapshot_t id ) const
{
	LOCK_SHADERAPI();
	return m_SnapshotTable.GetSnapshotShader(id).m_VertexShader != INVALID_SHADER;
}

//-----------------------------------------------------------------------------
// Takes a snapshot
//-----------------------------------------------------------------------------
StateSnapshot_t CShaderAPIDx11::TakeSnapshot( )
{
	LOCK_SHADERAPI();

	return m_SnapshotTable.TakeSnapshot();
}

//-----------------------------------------------------------------------------
// Used to clear the transition table when we know it's become invalid.
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ClearSnapshots()
{
	LOCK_SHADERAPI();
	FlushBufferedPrimitives();
	m_SnapshotTable.Reset();
	InitRenderState();
}

//-----------------------------------------------------------------------------
// Selection mode methods
//-----------------------------------------------------------------------------
int CShaderAPIDx11::SelectionMode( bool selectionMode )
{
	LOCK_SHADERAPI();
	int numHits = m_NumHits;
	if (m_InSelectionMode)
	{
		WriteHitRecord();
	}
	m_InSelectionMode = selectionMode;
	m_pCurrSelectionRecord = m_pSelectionBuffer;
	m_NumHits = 0;
	return numHits;
}

bool CShaderAPIDx11::IsInSelectionMode() const
{
	return m_InSelectionMode;
}

void CShaderAPIDx11::SelectionBuffer( unsigned int* pBuffer, int size )
{
	LOCK_SHADERAPI();
	Assert( !m_InSelectionMode );
	Assert( pBuffer && size );
	m_pSelectionBufferEnd = pBuffer + size;
	m_pSelectionBuffer = pBuffer;
	m_pCurrSelectionRecord = pBuffer;
}

void CShaderAPIDx11::ClearSelectionNames( )
{
	LOCK_SHADERAPI();
	if (m_InSelectionMode)
	{
		WriteHitRecord();
	}
	m_SelectionNames.Clear();
}

void CShaderAPIDx11::LoadSelectionName( int name )
{
	LOCK_SHADERAPI();
	if (m_InSelectionMode)
	{
		WriteHitRecord();
		Assert( m_SelectionNames.Count() > 0 );
		m_SelectionNames.Top() = name;
	}
}

void CShaderAPIDx11::PushSelectionName( int name )
{
	LOCK_SHADERAPI();
	if (m_InSelectionMode)
	{
		WriteHitRecord();
		m_SelectionNames.Push(name);
	}
}

void CShaderAPIDx11::PopSelectionName()
{
	LOCK_SHADERAPI();
	if (m_InSelectionMode)
	{
		WriteHitRecord();
		m_SelectionNames.Pop();
	}
}

void CShaderAPIDx11::WriteHitRecord( )
{
	FlushBufferedPrimitives();

	if (m_SelectionNames.Count() && (m_SelectionMinZ != FLT_MAX))
	{
		Assert( m_pCurrSelectionRecord + m_SelectionNames.Count() + 3 <	m_pSelectionBufferEnd );
		*m_pCurrSelectionRecord++ = m_SelectionNames.Count();
		// NOTE: because of rounding, "(uint32)(float)UINT32_MAX" yields zero(!), hence the use of doubles.
		// [ ALSO: As of Nov 2011, VS2010 exhibits a debug build code-gen bug if we cast the result to int32 instead of uint32 ]
	    *m_pCurrSelectionRecord++ = (uint32)( 0.5 + m_SelectionMinZ*(double)((uint32)~0) );
	    *m_pCurrSelectionRecord++ = (uint32)( 0.5 + m_SelectionMaxZ*(double)((uint32)~0) );
		for (intp i = 0; i < m_SelectionNames.Count(); ++i)
		{
			*m_pCurrSelectionRecord++ = m_SelectionNames[i];
		}

		++m_NumHits;
	}

	m_SelectionMinZ = FLT_MAX;
	m_SelectionMaxZ = FLT_MIN;
}

// We hit somefin in selection mode
void CShaderAPIDx11::RegisterSelectionHit( float minz, float maxz )
{
	if (minz < 0)
		minz = 0;
	if (maxz > 1)
		maxz = 1;
	if (m_SelectionMinZ > minz)
		m_SelectionMinZ = minz;
	if (m_SelectionMaxZ < maxz)
		m_SelectionMaxZ = maxz;
}

void CShaderAPIDx11::SetFlashlightState( const FlashlightState_t &state, const VMatrix &worldToTexture )
{
	LOCK_SHADERAPI();
	SetFlashlightStateEx( state, worldToTexture, NULL );
}

void CShaderAPIDx11::SetFlashlightStateEx( const FlashlightState_t &state, const VMatrix &worldToTexture, ITexture *pFlashlightDepthTexture )
{
	LOCK_SHADERAPI();
	// fixme: do a test here.
	FlushBufferedPrimitives();
	m_FlashlightState = state;
	m_FlashlightWorldToTexture = worldToTexture;
	m_pFlashlightDepthTexture = pFlashlightDepthTexture;

	if ( !g_pHardwareConfig->SupportsPixelShaders_2_b() )
	{
		m_FlashlightState.m_bEnableShadows = false;
		m_pFlashlightDepthTexture = NULL;
	}
}

const FlashlightState_t &CShaderAPIDx11::GetFlashlightState( VMatrix &worldToTexture ) const
{
	worldToTexture = m_FlashlightWorldToTexture;
	return m_FlashlightState;
}

const FlashlightState_t &CShaderAPIDx11::GetFlashlightStateEx( VMatrix &worldToTexture, ITexture **ppFlashlightDepthTexture ) const
{
	worldToTexture = m_FlashlightWorldToTexture;
	*ppFlashlightDepthTexture = m_pFlashlightDepthTexture;
	return m_FlashlightState;
}

//-----------------------------------------------------------------------------
// Use this to get the mesh builder that allows us to modify vertex data
//-----------------------------------------------------------------------------
CMeshBuilder* CShaderAPIDx11::GetVertexModifyBuilder()
{
	return &m_ModifyBuilder;
}

bool CShaderAPIDx11::InFlashlightMode() const
{
	return ShaderUtil()->InFlashlightMode();
}

bool CShaderAPIDx11::InEditorMode() const
{
	return ShaderUtil()->InEditorMode();
}

//-----------------------------------------------------------------------------
// Gets the bound morph's vertex format; returns 0 if no morph is bound
//-----------------------------------------------------------------------------
MorphFormat_t CShaderAPIDx11::GetBoundMorphFormat()
{
	return ShaderUtil()->GetBoundMorphFormat();
}

//-----------------------------------------------------------------------------
// returns the current time in seconds...
//-----------------------------------------------------------------------------
double CShaderAPIDx11::CurrentTime() const
{
	// FIXME: Return game time instead of real time!
	// Or eliminate this altogether and put it into a material var
	// (this is used by vertex modifiers in shader code at the moment)
	return Plat_FloatTime();
}

//-----------------------------------------------------------------------------
// Some methods chaining vertex + pixel shaders through to the shader manager
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetVertexShaderIndex( int vshIndex )
{
	g_pShaderManagerDx11->SetVertexShaderIndex( vshIndex );
}

void CShaderAPIDx11::SetPixelShaderIndex( int pshIndex )
{
	g_pShaderManagerDx11->SetPixelShaderIndex( pshIndex );
}

void CShaderAPIDx11::SyncToken( const char *pToken )
{
	LOCK_SHADERAPI();
}

//-----------------------------------------------------------------------------
// Deals with vertex buffers
//-----------------------------------------------------------------------------
void CShaderAPIDx11::DestroyVertexBuffers( bool bExitingLevel )
{
	LOCK_SHADERAPI();
	MeshMgr()->DestroyVertexBuffers( );
	// After a map is shut down, we switch to using smaller dynamic VBs
	// (VGUI shouldn't need much), so that we have more memory free during map loading
	m_nDynamicVBSize = bExitingLevel ? DYNAMIC_VERTEX_BUFFER_MEMORY_SMALL : DYNAMIC_VERTEX_BUFFER_MEMORY;
}

int CShaderAPIDx11::GetCurrentDynamicVBSize( void )
{
	return m_nDynamicVBSize;
}

void CShaderAPIDx11::SetStandardTextureHandle( StandardTextureId_t nId, ShaderAPITextureHandle_t nHandle )
{
	Assert( nId < ssize( m_StdTextureHandles ) );
	m_StdTextureHandles[nId] = nHandle;
}

void CShaderAPIDx11::ClearStdTextureHandles( void )
{
	for( auto &&h : m_StdTextureHandles )
		h = INVALID_SHADERAPI_TEXTURE_HANDLE;
}

// Get the currently bound material
IMaterialInternal* CShaderAPIDx11::GetBoundMaterial()
{
	return m_pMaterial;
}

//-----------------------------------------------------------------------------
// Gets the lightmap dimensions
//-----------------------------------------------------------------------------
void CShaderAPIDx11::GetLightmapDimensions( int *w, int *h )
{
	ShaderUtil()->GetLightmapDimensions( w, h );
}

void CShaderAPIDx11::GetStandardTextureDimensions( int *pWidth, int *pHeight, StandardTextureId_t id )
{
	ShaderUtil()->GetStandardTextureDimensions( pWidth, pHeight, id );
}

//-----------------------------------------------------------------------------
// Binds a standard texture
//-----------------------------------------------------------------------------
void CShaderAPIDx11::BindStandardTexture( Sampler_t sampler, StandardTextureId_t id )
{
	if ( m_StdTextureHandles[id] != INVALID_SHADERAPI_TEXTURE_HANDLE )
	{
		BindTexture( sampler, m_StdTextureHandles[id] );
	}
	else
	{
		ShaderUtil()->BindStandardTexture( sampler, id );
	}
}

void CShaderAPIDx11::BindStandardVertexTexture( VertexTextureSampler_t sampler, StandardTextureId_t id )
{
	ShaderUtil()->BindStandardVertexTexture( sampler, id );
}

//-----------------------------------------------------------------------------
// Returns the number of vertices we can render using the dynamic mesh
//-----------------------------------------------------------------------------
void CShaderAPIDx11::GetMaxToRender( IMesh *pMesh, bool bMaxUntilFlush, int *pMaxVerts, int *pMaxIndices )
{
	LOCK_SHADERAPI();
	MeshMgr()->GetMaxToRender( pMesh, bMaxUntilFlush, pMaxVerts, pMaxIndices );
}

int CShaderAPIDx11::GetMaxVerticesToRender( IMaterial *pMaterial )
{
	pMaterial = ((IMaterialInternal *)pMaterial)->GetRealTimeVersion(); //always work with the realtime version internally

	LOCK_SHADERAPI();
	return MeshMgr()->GetMaxVerticesToRender( pMaterial );
}

int CShaderAPIDx11::GetMaxIndicesToRender( )
{
	LOCK_SHADERAPI();
	return MeshMgr()->GetMaxIndicesToRender( );
}

void CShaderAPIDx11::MarkUnusedVertexFields( unsigned int nFlags, int nTexCoordCount, bool *pUnusedTexCoords )
{
	LOCK_SHADERAPI();
	MeshMgr()->MarkUnusedVertexFields( nFlags, nTexCoordCount, pUnusedTexCoords );
}

IMesh *CShaderAPIDx11::GetFlexMesh()
{
	LOCK_SHADERAPI();
	return MeshMgr()->GetFlexMesh();
}

//-----------------------------------------------------------------------------
// Gets the dynamic mesh
//-----------------------------------------------------------------------------
IMesh* CShaderAPIDx11::GetDynamicMesh( IMaterial* pMaterial, int nHWSkinBoneCount, bool buffered,
								IMesh* pVertexOverride, IMesh* pIndexOverride )
{
	Assert( (pMaterial == NULL) || ((IMaterialInternal *)pMaterial)->IsRealTimeVersion() );

	LOCK_SHADERAPI();
	return MeshMgr()->GetDynamicMesh( pMaterial, 0, nHWSkinBoneCount, buffered, pVertexOverride, pIndexOverride );
}

IMesh* CShaderAPIDx11::GetDynamicMeshEx( IMaterial* pMaterial, VertexFormat_t vertexFormat, int nHWSkinBoneCount, 
	bool bBuffered, IMesh* pVertexOverride, IMesh* pIndexOverride )
{
	Assert( (pMaterial == NULL) || ((IMaterialInternal *)pMaterial)->IsRealTimeVersion() );

	LOCK_SHADERAPI();
	return MeshMgr()->GetDynamicMesh( pMaterial, vertexFormat, nHWSkinBoneCount, bBuffered, pVertexOverride, pIndexOverride );
}

//-----------------------------------------------------------------------------
// Discards the vertex buffers
//-----------------------------------------------------------------------------
void CShaderAPIDx11::DiscardVertexBuffers()
{
	MeshMgr()->DiscardVertexBuffers();
}

//-----------------------------------------------------------------------------
// modifies the vertex data when necessary
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ModifyVertexData( )
{
	// this should be a dead code path
	Assert( 0 );
#if 0
	// We have to modulate the vertex color by the constant color sometimes
	if (IsModulatingVertexColor())
	{
		m_ModifyBuilder.Reset();

		float factor[4];
		unsigned char* pColor = (unsigned char*)&m_DynamicState.m_ConstantColor;
		factor[0] = pColor[0] / 255.0f;
		factor[1] = pColor[1] / 255.0f;
		factor[2] = pColor[2] / 255.0f;
		factor[3] = pColor[3] / 255.0f;

		for ( int i = 0; i < m_ModifyBuilder.VertexCount(); ++i )
		{
			unsigned int color = m_ModifyBuilder.Color();
			unsigned char* pVertexColor = (unsigned char*)&color;

			pVertexColor[0] = (unsigned char)((float)pVertexColor[0] * factor[0]);
			pVertexColor[1] = (unsigned char)((float)pVertexColor[1] * factor[1]);
			pVertexColor[2] = (unsigned char)((float)pVertexColor[2] * factor[2]);
			pVertexColor[3] = (unsigned char)((float)pVertexColor[3] * factor[3]);
			m_ModifyBuilder.Color4ubv( pVertexColor );

			m_ModifyBuilder.AdvanceVertex();
		}
	}
#endif
}

//-----------------------------------------------------------------------------
// Binds a particular material to render with
//-----------------------------------------------------------------------------
void CShaderAPIDx11::Bind( IMaterial* pMaterial )
{
	LOCK_SHADERAPI();
	IMaterialInternal* pMatInt = static_cast<IMaterialInternal*>( pMaterial );

	bool bMaterialChanged;
	if ( m_pMaterial && pMatInt && m_pMaterial->InMaterialPage() && pMatInt->InMaterialPage() )
	{
		bMaterialChanged = ( m_pMaterial->GetMaterialPage() != pMatInt->GetMaterialPage() );
	}
	else
	{
		bMaterialChanged = ( m_pMaterial != pMatInt ) || ( m_pMaterial && m_pMaterial->InMaterialPage() ) || ( pMatInt && pMatInt->InMaterialPage() );
	}

	if ( bMaterialChanged )
	{
		FlushBufferedPrimitives();
#ifdef RECORDING
		IShader *pShader = pMatInt->GetShader();
		if( pShader && pShader->GetName() )
		{
		}
		else
		{
		}
#endif
		m_pMaterial = pMatInt;

#if ( defined( PIX_INSTRUMENTATION ) || defined( NVPERFHUD ) )
		PIXifyName( s_pPIXMaterialName, sizeof( s_pPIXMaterialName ), m_pMaterial->GetName() );
#endif
	}
}

//-----------------------------------------------------------------------------
// debug logging
//-----------------------------------------------------------------------------
void CShaderAPIDx11::PrintfVA( char *fmt, va_list vargs )
{
#ifdef DX_TO_GL_ABSTRACTION
	#if GLMDEBUG
		GLMPrintfVA( fmt, vargs );
	#endif
#else
	AssertMsg( false, "Not implemented in native mode." );
#endif
}

void CShaderAPIDx11::Printf( PRINTF_FORMAT_STRING const char *fmt, ... )
{
#ifdef DX_TO_GL_ABSTRACTION
	#if GLMDEBUG
		va_list	vargs;

		va_start(vargs, fmt);

		GLMPrintfVA( fmt, vargs );

		va_end( vargs );
	#endif
#else
	AssertMsg( false, "Not implemented in native mode." );
#endif
}

float CShaderAPIDx11::Knob( char *knobname, float *setvalue )
{
#ifdef DX_TO_GL_ABSTRACTION
	#if GLMDEBUG
		return GLMKnob( knobname, setvalue );
	#else
		return 0.0f;
	#endif
#else
	return 0.0f;
#endif
}

void CShaderAPIDx11::ClearVertexAndPixelShaderRefCounts()
{
	LOCK_SHADERAPI();
	g_pShaderManagerDx11->ClearVertexAndPixelShaderRefCounts();
}

void CShaderAPIDx11::PurgeUnusedVertexAndPixelShaders()
{
	LOCK_SHADERAPI();
	g_pShaderManagerDx11->PurgeUnusedVertexAndPixelShaders();
}

bool CShaderAPIDx11::UsingSoftwareVertexProcessing() const
{
	return g_pHardwareConfig->Caps().m_bSoftwareVertexProcessing;
}

ITexture *CShaderAPIDx11::GetRenderTargetEx( int nRenderTargetID )
{
	return ShaderUtil()->GetRenderTargetEx( nRenderTargetID );
}

void CShaderAPIDx11::SetShadowDepthBiasFactors( float fShadowSlopeScaleDepthBias, float fShadowDepthBias )
{
	m_fShadowSlopeScaleDepthBias = fShadowSlopeScaleDepthBias;
	m_fShadowDepthBias = fShadowDepthBias;
}

ImageFormat CShaderAPIDx11::GetShadowDepthTextureFormat( void )
{
	return g_pHardwareConfig->Caps().m_ShadowDepthTextureFormat;
}

ImageFormat CShaderAPIDx11::GetNullTextureFormat( void )
{
	return g_pHardwareConfig->Caps().m_NullTextureFormat;
}

//-----------------------------------------------------------------------------
// Buffering 2 frames ahead
//-----------------------------------------------------------------------------
void CShaderAPIDx11::EnableBuffer2FramesAhead( bool bEnable )
{
}

//-----------------------------------------------------------------------------
// Lets the shader know about the full-screen texture so it can 
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetFullScreenTextureHandle( ShaderAPITextureHandle_t h )
{
	LOCK_SHADERAPI();
	m_hFullScreenTexture = h;
}

//-----------------------------------------------------------------------------
// Lets the shader know about the full-screen texture so it can 
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetLinearToGammaConversionTextures( ShaderAPITextureHandle_t hSRGBWriteEnabledTexture, ShaderAPITextureHandle_t hIdentityTexture )
{
	LOCK_SHADERAPI();

	m_hLinearToGammaTableTexture = hSRGBWriteEnabledTexture;
	m_hLinearToGammaTableIdentityTexture = hIdentityTexture;
}

//-----------------------------------------------------------------------------
// Sets the default render state
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetDefaultState()
{
	LOCK_SHADERAPI();

	// NOTE: This used to be in the material system, but I want to avoid all the per pass/batch
	// virtual function calls.
	int numTextureStages = g_pHardwareConfig->GetTextureStageCount();

	// FIXME: This is a brutal hack. We only need to load these transforms for fixed-function
	// hardware. Cap the max here to 4.
	numTextureStages = min( numTextureStages, 4 );
	int i;
	for( i = 0; i < numTextureStages; i++ )
	{
		CShaderAPIDx11::DisableTextureTransform( (TextureStage_t)i );
		CShaderAPIDx11::MatrixMode( (MaterialMatrixMode_t)(MATERIAL_TEXTURE0 + i) );
		CShaderAPIDx11::LoadIdentity( );
	}
	CShaderAPIDx11::MatrixMode( MATERIAL_MODEL );

	CShaderAPIDx11::Color4ub( 255, 255, 255, 255 );
	CShaderAPIDx11::ShadeMode( SHADER_SMOOTH );
	CShaderAPIDx11::SetVertexShaderIndex( );
	CShaderAPIDx11::SetPixelShaderIndex( );

	MeshMgr()->MarkUnusedVertexFields( 0, 0, NULL );
}

//-----------------------------------------------------------------------------
// Called when the dx support level has changed
//-----------------------------------------------------------------------------
void CShaderAPIDx11::DXSupportLevelChanged()
{
	// dimhotepus: Direct3D 11 runs at one DX level (114), nothing to change.
}

//-----------------------------------------------------------------------------
// FIXME: Remove! Backward compat only
//-----------------------------------------------------------------------------
int CShaderAPIDx11::GetActualTextureStageCount() const
{
	return g_pHardwareConfig->GetActualTextureStageCount();
}

int CShaderAPIDx11::GetActualSamplerCount() const
{
	return g_pHardwareConfig->GetActualSamplerCount();
}

//-----------------------------------------------------------------------------
// Use this to begin and end the frame
//-----------------------------------------------------------------------------
void CShaderAPIDx11::BeginFrame()
{
	LOCK_SHADERAPI();

	// Swap chain upkeep: frame latency wait, exclusive fullscreen re-entry,
	// buffer size, output color space, device removal.  May invalidate the
	// device state, so before the render state reset below.
	if ( g_pShaderDeviceDx11 )
	{
		g_pShaderDeviceDx11->BeginFrame();
	}

	if ( m_bResetRenderStateNeeded )
	{
		// dimhotepus: Clear it first.  ResetRenderState queues itself again while
		// it can't run (deactivated), that was cleared right after.
		m_bResetRenderStateNeeded = false;
		ResetRenderState( false );
	}


	++m_CurrentFrame;
	m_nTextureMemoryUsedLastFrame = 0;
}

void CShaderAPIDx11::EndFrame()
{
	LOCK_SHADERAPI();

	MEMCHECK;

	ExportTextureList();

	ReportStateStats();
}

static ConVar mat_dx11_state_stats(
    "mat_dx11_state_stats", "0", FCVAR_NONE,
    "Print DirectX 11 state statistics every N frames (0 - off): draws, "
    "state key reuse, state binds, state objects.");

void CShaderAPIDx11::ReportStateStats() {
  const int every = mat_dx11_state_stats.GetInt();
  // Counted anyway: restart every frame when off.
  if (every > 0 && ++m_StateStats.m_nFrames < static_cast<unsigned>(every)) {
    return;
  }

  if (every > 0) {
    const auto memo = [](const char *name, const auto &m) {
      Msg("  %-13s key same %6u, key known %6u, new key %4u\n", name,
          m.m_nLastHits, m.m_nMapHits, m.m_nMisses);
    };

    const StateStats_t &st = m_StateStats;
    Msg("DX11 state, %u frame(s): %u draws, %u with unchanged pipeline keys; "
        "binds: blend %u, depth stencil %u, rasterizer %u, sampler calls %u; "
        "%zu state objects.\n",
        st.m_nFrames, st.m_nDraws, st.m_nPipelineUnchanged, st.m_nBlendBinds,
        st.m_nDepthStencilBinds, st.m_nRasterizerBinds, st.m_nSamplerBinds,
        m_StateCache.Count());
    memo("blend", m_BlendMemo);
    memo("depth stencil", m_DepthStencilMemo);
    memo("rasterizer", m_RasterizerMemo);
    memo("vs sampler", m_VertexSamplerMemo);
    Msg("  %-13s key same %6u, new key %4u\n", "ps sampler",
        st.m_nTextureSamplerHits, st.m_nTextureSamplerMisses);
  }

  m_StateStats = StateStats_t{};
  m_BlendMemo.ResetStats();
  m_DepthStencilMemo.ResetStats();
  m_RasterizerMemo.ResetStats();
  m_VertexSamplerMemo.ResetStats();
}

//-----------------------------------------------------------------------------
// Flushes buffered primitives
//-----------------------------------------------------------------------------
void CShaderAPIDx11::FlushBufferedPrimitives( )
{
	if ( ShaderUtil() )
	{
		if ( !ShaderUtil()->OnFlushBufferedPrimitives() )
		{
			return;
		}
	}
	FlushBufferedPrimitivesInternal();
}

void CShaderAPIDx11::FlushBufferedPrimitivesInternal( )
{
	LOCK_SHADERAPI();
	// This shouldn't happen in the inner rendering loop!
	Assert( m_pRenderMesh == 0 );

	// NOTE: We've gotta store off the matrix mode because
	// it'll get reset by the default state application caused by the flush
	int tempStack = m_CurrStack;
	D3DTRANSFORMSTATETYPE tempMatrixMode = m_MatrixMode;

	MeshMgr()->Flush();

	m_CurrStack = tempStack;
	m_MatrixMode = tempMatrixMode;
}

//-----------------------------------------------------------------------------
// Can we download textures?
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::CanDownloadTextures() const
{
	// dimhotepus: Not while the shader objects are released either, as D3D9
	// (IsDeviceUnusable).  Downloads then were thrown away by the restore: a
	// HDR <-> LDR map change (EnableHDR) re-created every texture three times,
	// mod_offline_hdr_switch could not prevent it.
	return !IsDeactivated() &&
		   !m_bShaderObjectsReleased.load( std::memory_order_acquire ) &&
		   g_pShaderDeviceDx11->Device() != nullptr;
}

//-----------------------------------------------------------------------------
// Draws the mesh
//-----------------------------------------------------------------------------
void CShaderAPIDx11::DrawMesh( CMeshBase *pMesh )
{
	VPROF("CShaderAPIDx11::DrawMesh");
	if ( ShaderUtil()->GetConfig().m_bSuppressRendering )
		return;

#if defined( PIX_INSTRUMENTATION ) || defined( NVPERFHUD )
	PIXifyName( s_pPIXMaterialName, sizeof( s_pPIXMaterialName ), m_pMaterial->GetName() );
	BeginPIXEvent( PIX_VALVE_ORANGE, s_pPIXMaterialName );
#endif

	m_pRenderMesh = pMesh;
	VertexFormat_t vertexFormat = m_pRenderMesh->GetVertexFormat();
	SetVertexDecl( vertexFormat, m_pRenderMesh->HasColorMesh(), m_pRenderMesh->HasFlexMesh(), m_pMaterial->IsUsingVertexID() );
	CommitStateChanges();
	Assert( m_pRenderMesh && m_pMaterial );
	m_pMaterial->DrawMesh( CompressionType( vertexFormat ) );
	m_pRenderMesh = NULL;

#if defined( PIX_INSTRUMENTATION ) || defined( NVPERFHUD )
	EndPIXEvent();
#endif
}

void CShaderAPIDx11::DrawWithVertexAndIndexBuffers( void )
{
	VPROF("CShaderAPIDx11::DrawWithVertexAndIndexBuffers");
	if ( ShaderUtil()->GetConfig().m_bSuppressRendering )
		return;

#if defined( PIX_INSTRUMENTATION ) || defined( NVPERFHUD )
	PIXifyName( s_pPIXMaterialName, sizeof( s_pPIXMaterialName ), m_pMaterial->GetName());
	BeginPIXEvent( PIX_VALVE_ORANGE, s_pPIXMaterialName );
#endif

//	m_pRenderMesh = pMesh;
	// FIXME: need to make this deal with multiple streams, etc.
	VertexFormat_t vertexFormat = MeshMgr()->GetCurrentVertexFormat();
	SetVertexDecl( vertexFormat, false /*m_pRenderMesh->HasColorMesh()*/, 
		false /*m_pRenderMesh->HasFlexMesh()*/, false /*m_pRenderMesh->IsUsingMorphData()*/ );
	CommitStateChanges();
	if ( m_pMaterial )
	{
		m_pMaterial->DrawMesh( CompressionType( vertexFormat ) );
	}
	else
	{
		MeshMgr()->RenderPassWithVertexAndIndexBuffers();
	}
//	m_pRenderMesh = NULL;

#if defined( PIX_INSTRUMENTATION ) || defined( NVPERFHUD )
	EndPIXEvent();
#endif
}

//-----------------------------------------------------------------------------
// Begin a render pass
//-----------------------------------------------------------------------------
void CShaderAPIDx11::BeginPass( StateSnapshot_t snapshot )
{
	LOCK_SHADERAPI();
	VPROF("CShaderAPIDx11::BeginPass");
	if (IsDeactivated())
		return;

	m_nCurrentSnapshot = snapshot;
//	Assert( m_pRenderMesh );
	// FIXME: This only does anything with temp meshes, so don't bother yet for the new code.
	if( m_pRenderMesh )
	{
		m_pRenderMesh->BeginPass( );
	}
}

//-----------------------------------------------------------------------------
// Render da polygon!
//-----------------------------------------------------------------------------
void CShaderAPIDx11::RenderPass( int nPass, int nPassCount )
{
	if ( IsDeactivated() )
		return;

	Assert( m_nCurrentSnapshot != -1 );
//	Assert( m_pRenderMesh );  MESHFIXME

	m_SnapshotTable.UseSnapshot( m_nCurrentSnapshot );
	CommitPerPassStateChanges( m_nCurrentSnapshot );

	// Make sure that we bound a texture for every stage that is enabled
	// NOTE: not enabled/finished yet... see comment in CShaderAPIDx11::ApplyTextureEnable
//	int nSampler;
//	for ( nSampler = 0; nSampler < g_pHardwareConfig->GetSamplerCount(); nSampler++ )
//	{
//		if ( SamplerState( nSampler ).m_TextureEnable )
//		{
//		}
//	}
	

#ifdef TEST_CACHE_LOCKS
	g_pDataCache->Flush();
#endif

//	Assert( m_pRenderMesh );  MESHFIXME
	if ( m_pRenderMesh )
	{
		m_pRenderMesh->RenderPass();
	}
	else
	{
		MeshMgr()->RenderPassWithVertexAndIndexBuffers();
	}
	m_nCurrentSnapshot = -1;
}

// Converts the clear color to be appropriate for HDR
D3DCOLOR CShaderAPIDx11::GetActualClearColor( D3DCOLOR clearColor )
{
	bool bConvert = m_SnapshotTable.CurrentState().m_bLinearColorSpaceFrameBufferEnable;
	if ( bConvert )
	{
		// convert clearColor from gamma to linear since our frame buffer is linear.
		// dimhotepus: With the sRGB curve, see the float overload.  Rounded to
		// 8 bits, was truncated.
		const auto ToLinear = [this]( D3DCOLOR color, unsigned shift ) -> D3DCOLOR
		{
			const float flGamma = static_cast<float>( ( color >> shift ) & 0xffU ) * ( 1.0f / 255.0f );
			const float flLinear = GammaToLinear_HardwareSpecific( flGamma );
			return static_cast<D3DCOLOR>( clamp( flLinear * 255.0f + 0.5f, 0.0f, 255.0f ) ) << shift;
		};
		clearColor = ( clearColor & D3DCOLOR_RGBA( 0, 0, 0, 255 ) ) |
			ToLinear( clearColor, 16 ) | ToLinear( clearColor, 8 ) | ToLinear( clearColor, 0 );
	}

	return clearColor;
}

// dimhotepus: The clear color as the floats ClearRenderTargetView takes.  A
// linear (float) render target gets the exact linear value: 8 bits lose most
// dark colors there.  Made linear with the sRGB curve of the hardware, which
// is how the linear frame buffer reaches the screen and how the pixel fog
// color is made linear: the 2.2 curve made dark clear colors differ from
// fogged geometry.
void CShaderAPIDx11::GetActualClearColor( D3DCOLOR clearColor, float (&color)[4] ) const
{
	const bool bConvert = m_SnapshotTable.CurrentState().m_bLinearColorSpaceFrameBufferEnable;

	constexpr unsigned shifts[4]{ 16, 8, 0, 24 };  // r, g, b, a
	for ( int i = 0; i < 4; ++i )
	{
		color[i] = static_cast<float>( ( clearColor >> shifts[i] ) & 0xffU ) * ( 1.0f / 255.0f );
	}

	if ( bConvert )
	{
		for ( int i = 0; i < 3; ++i )
		{
			color[i] = GammaToLinear_HardwareSpecific( color[i] );
		}
	}
}

//-----------------------------------------------------------------------------
// Buffer clear	color
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ClearColor3ub( unsigned char r, unsigned char g, unsigned char b )
{
	LOCK_SHADERAPI();
	float a = 255;//(r * 0.30f + g * 0.59f + b * 0.11f) / MAX_HDR_OVERBRIGHT;

	// GR - need to force alpha to black for HDR
	m_DynamicState.m_ClearColor = D3DCOLOR_ARGB((unsigned char)a,r,g,b);
}

void CShaderAPIDx11::ClearColor4ub( unsigned char r, unsigned char g, unsigned char b, unsigned char a )
{
	LOCK_SHADERAPI();
	m_DynamicState.m_ClearColor = D3DCOLOR_ARGB(a,r,g,b);
}

//-----------------------------------------------------------------------------
// Clear buffers while obeying stencil
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ClearBuffersObeyStencil( bool bClearColor, bool bClearDepth )
{
	//copy the clear color bool into the clear alpha bool
	ClearBuffersObeyStencilEx( bClearColor, bClearColor, bClearDepth );
}

void CShaderAPIDx11::ClearBuffersObeyStencilEx( bool bClearColor, bool bClearAlpha, bool bClearDepth )
{
	LOCK_SHADERAPI();

	if ( !bClearColor && !bClearAlpha && !bClearDepth )
		return;

	FlushBufferedPrimitives();

	// Before clearing can happen, user clip planes must be disabled

	D3DCOLOR clearColor = GetActualClearColor( m_DynamicState.m_ClearColor );

	unsigned char r, g, b, a;
	b = clearColor& 0xFF;
	g = ( clearColor >> 8 ) & 0xFF;
	r = ( clearColor >> 16 ) & 0xFF;
	a = ( clearColor >> 24 ) & 0xFF;

	ShaderUtil()->DrawClearBufferQuad( r, g, b, a, bClearColor, bClearAlpha, bClearDepth );

	// Reset user clip plane state
	FlushBufferedPrimitives();
}

//-------------------------------------------------------------------------
//Perform stencil operations to every pixel on the screen
//-------------------------------------------------------------------------
void CShaderAPIDx11::PerformFullScreenStencilOperation( void )
{
	LOCK_SHADERAPI();

	FlushBufferedPrimitives();

	// We'll be drawing a large quad in altered worldspace, user clip planes must be disabled

	ShaderUtil()->DrawClearBufferQuad( 0, 0, 0, 0, false, false, false );

	// Reset user clip plane state
	FlushBufferedPrimitives();
}
}  // namespace s1::shaderapidx11
