// Copyright Valve Corporation, All rights reserved.
//
// Shader API on Direct3D 11.  Port of shaderapidx9/shaderapidx8.cpp.
//
// Design:
// * Snapshot (shadow) and dynamic state are kept in Direct3D 9 terms, exactly
//   like the D3D9 shader API, so the higher level code and the shaders see
//   the same behavior.
// * Right before every draw, CommitDrawState() turns that state into D3D11
//   state objects (cached by description, see state_cache_dx11.h), binds
//   shaders, input layout, textures, samplers, render targets and uploads
//   the emulated D3D9 constant registers (constant_buffers_dx11.h).
// * Methods are split over several files:
//     shader_api_dx11.cpp            - lifetime, snapshots, draw, state.
//     shader_api_dx11_transform.cpp  - matrices, lights, fog, constants.
//     shader_api_dx11_texture.cpp    - textures, render targets, copies.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_API_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_API_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>

#include <DirectXMath.h>

#include <atomic>
#include <unordered_map>
#include <unordered_set>

#include "shaderapibase.h"
#include "shader_api_dx11_global.h"
#include "locald3dtypes.h"
#include "hardwareconfig.h"
#include "materialsystem/ishadersystem_declarations.h"
#include "materialsystem/idebugtextureinfo.h"
#include "materialsystem/imaterialsystem.h"
#include "materialsystem/deformations.h"
#include "meshbase.h"
#include "renderparm.h"
#include "tier1/utlstack.h"
#include "tier1/utllinkedlist.h"
#include "tier1/utlvector.h"
#include "mathlib/vmatrix.h"
#include "windows/com_ptr.h"

#include "constant_buffers_dx11.h"
#include "pipeline_state_dx11.h"
#include "dxbc_linker_dx11.h"
#include "input_layout_dx11.h"
#include "mesh_dx11.h"
#include "shader_shadow_dx11.h"
#include "state_cache_dx11.h"
#include "texture_dx11.h"
#include "utility_shaders_dx11.h"

namespace DirectX {
class MatrixStack;
}  // namespace DirectX

class IMaterialInternal;
class CMeshBase;
class CMeshBuilder;

// State that matters to buffered meshes... (for debugging only)
struct BufferedState_t {
  DirectX::XMMATRIX m_Transform[3];
  D3DVIEWPORT9 m_Viewport;
  ShaderAPITextureHandle_t m_BoundTexture[16];
  void *m_VertexShader;
  void *m_PixelShader;
};

namespace s1::shaderapidx11 {

// Must match shaderapidx9/vertexshaderdx8.h.
enum VertexShaderLightTypes_t {
  LIGHT_NONE = -1,
  LIGHT_SPOT = 0,
  LIGHT_POINT = 1,
  LIGHT_DIRECTIONAL = 2,
  LIGHT_STATIC = 3,
  LIGHT_AMBIENTCUBE = 4,
};

struct TextureStageState_t {
  D3DTEXTURETRANSFORMFLAGS m_TextureTransformFlags;
  float m_BumpEnvMat00;
  float m_BumpEnvMat01;
  float m_BumpEnvMat10;
  float m_BumpEnvMat11;
};

struct SamplerState_t {
  ShaderAPITextureHandle_t m_BoundTexture;
  D3DTEXTUREADDRESS m_UTexWrap;
  D3DTEXTUREADDRESS m_VTexWrap;
  D3DTEXTUREADDRESS m_WTexWrap;
  D3DTEXTUREFILTERTYPE m_MagFilter;
  D3DTEXTUREFILTERTYPE m_MinFilter;
  D3DTEXTUREFILTERTYPE m_MipFilter;
  int m_FinestMipmapLevel;
  float m_LodBias;
  int m_nAnisotropicLevel;
  bool m_TextureEnable;
  bool m_SRGBReadEnable;
};

struct VertexTextureState_t {
  ShaderAPITextureHandle_t m_BoundTexture;
  D3DTEXTUREADDRESS m_UTexWrap;
  D3DTEXTUREADDRESS m_VTexWrap;
  D3DTEXTUREFILTERTYPE m_MagFilter;
  D3DTEXTUREFILTERTYPE m_MinFilter;
  D3DTEXTUREFILTERTYPE m_MipFilter;
};

enum TransformType_t {
  TRANSFORM_IS_IDENTITY = 0,
  TRANSFORM_IS_CAMERA_TO_WORLD,
  TRANSFORM_IS_GENERAL,
};

enum TransformDirtyBits_t {
  STATE_CHANGED_VERTEX_SHADER = 0x1,
  STATE_CHANGED_FIXED_FUNCTION = 0x2,
  STATE_CHANGED = 0x3
};

enum {
  // D3D9 render states are recorded for the few code paths ported verbatim
  // which still set them.  Draw state uses the typed fields below.
  MAX_NUM_RENDERSTATES = (D3DRS_BLENDOPALPHA + 1),
};

#define MAX_DEFORMATION_PARAMETERS 16
#define DEFORMATION_STACK_DEPTH 10

struct Deformation_t {
  int m_nDeformationType;
  int m_nNumParameters;
  float m_flDeformationParameters[MAX_DEFORMATION_PARAMETERS];
};

// Dynamic stencil state (IShaderDynamicAPI::SetStencil*).
struct StencilState_t {
  bool m_bEnable;
  D3DSTENCILOP m_FailOp;
  D3DSTENCILOP m_ZFailOp;
  D3DSTENCILOP m_PassOp;
  D3DCMPFUNC m_CompareFunc;
  int m_nReferenceValue;
  uint32 m_nTestMask;
  uint32 m_nWriteMask;
};

struct DynamicState_t {
  // Constant color
  unsigned int m_ConstantColor;

  // Normalize normals?
  bool m_NormalizeNormals;

  // Viewport state (D3D9 style, ~0u width / height when unset)
  D3DVIEWPORT9 m_Viewport;

  // Transform state
  DirectX::XMMATRIX m_Transform[NUM_MATRIX_MODES];
  unsigned char m_TransformType[NUM_MATRIX_MODES];
  unsigned char m_TransformChanged[NUM_MATRIX_MODES];

  // Ambient light color
  D3DCOLOR m_Ambient;
  D3DLIGHT m_Lights[MAX_NUM_LIGHTS];
  LightDesc_t m_LightDescs[MAX_NUM_LIGHTS];
  bool m_LightEnable[MAX_NUM_LIGHTS];
  Vector4D m_AmbientLightCube[6];
  unsigned char m_LightChanged[MAX_NUM_LIGHTS];
  unsigned char m_LightEnableChanged[MAX_NUM_LIGHTS];
  VertexShaderLightTypes_t m_LightType[MAX_NUM_LIGHTS];
  Vector m_vLightingOrigin;
  int m_NumLights;

  // Shade mode
  D3DSHADEMODE m_ShadeMode;

  // Clear color
  D3DCOLOR m_ClearColor;

  // Fog
  D3DCOLOR m_FogColor;
  float m_PixelFogColor[4];
  bool m_bFogGammaCorrectionDisabled;
  bool m_FogEnable;
  MaterialFogMode_t m_SceneFog;
  D3DFOGMODE m_FogMode;
  float m_FogStart;
  float m_FogEnd;
  float m_FogZ;
  float m_FogMaxDensity;

  float m_HeightClipZ;
  MaterialHeightClipMode_t m_HeightClipMode;

  // user clip planes (not supported, MaxUserClipPlanes is 0: fast clip only)
  int m_UserClipPlaneEnabled;
  int m_UserClipPlaneChanged;
  DirectX::XMVECTOR m_UserClipPlaneWorld[MAXUSERCLIPPLANES];
  DirectX::XMVECTOR m_UserClipPlaneProj[MAXUSERCLIPPLANES];
  bool m_UserClipLastUpdatedUsingFixedFunction;

  bool m_FastClipEnabled;
  bool m_bFastClipPlaneChanged;
  DirectX::XMVECTOR m_FastClipPlane;

  // Used when overriding the user clip plane
  bool m_bUserClipTransformOverride;
  DirectX::XMMATRIX m_UserClipTransform;

  // Cull mode
  D3DCULL m_DesiredCullMode;
  D3DCULL m_CullMode;
  bool m_bCullEnabled;

  // Skinning
  D3DVERTEXBLENDFLAGS m_VertexBlend;
  int m_NumBones;

  // Pixel and vertex shader constants...
  Vector4D *m_pVectorVertexShaderConstant;
  BOOL *m_pBooleanVertexShaderConstant;
  IntVector4D *m_pIntegerVertexShaderConstant;
  Vector4D *m_pVectorPixelShaderConstant;
  BOOL *m_pBooleanPixelShaderConstant;
  IntVector4D *m_pIntegerPixelShaderConstant;

  // Texture stage state
  TextureStageState_t m_TextureStage[MAX_TEXTURE_STAGES];
  SamplerState_t m_SamplerState[MAX_SAMPLERS];

  // Vertex texture stage state
  VertexTextureState_t m_VertexTextureState[SHADER_VERTEXTEXTURE_COUNT];

  DWORD m_RenderState[MAX_NUM_RENDERSTATES];

  RECT m_ScissorRect;
  bool m_bScissorEnable;

  bool m_bSRGBWritesEnabled;
  // dimhotepus: The shader's own sRGB write flag (it writes linear values),
  // also on linear render targets, where m_bSRGBWritesEnabled is false.
  bool m_bShaderWritesLinear;
  bool m_bHWMorphingEnabled;

  // Dest alpha writes compress the depth to get better results. This holds
  // the default setting that can be overriden with r_destalpharange
  float m_DestAlphaDepthRange;

  // Depth bias computed by ApplyZBias, in D3D9 units (fraction of depth
  // range, slope scale).
  float m_flDepthBias;
  float m_flSlopeScaleDepthBias;

  bool m_bAlphaToCoverage;

  StencilState_t m_Stencil;

  DynamicState_t() = default;
  DynamicState_t &operator=(DynamicState_t const &) = default;
  DynamicState_t(DynamicState_t const &) = delete;
};

// Snapshot dictionary.  Stands in for the D3D9 CTransitionTable: D3D11 state
// is rebuilt from the current snapshot before every draw so no transition
// lists are needed.
class CSnapshotTableDx11 {
 public:
  struct CurrentState_t {
    bool m_ForceDepthFuncEquals;
    bool m_bOverrideDepthEnable;
    bool m_OverrideZWriteEnable;
    bool m_bOverrideAlphaWriteEnable;
    bool m_bOverriddenAlphaWriteValue;
    bool m_bOverrideColorWriteEnable;
    bool m_bOverriddenColorWriteValue;
    bool m_bLinearColorSpaceFrameBufferEnable;
  };

  CSnapshotTableDx11();

  bool Init();
  void Shutdown();
  void Reset();

  StateSnapshot_t TakeSnapshot();
  void TakeDefaultStateSnapshot();

  void UseSnapshot(StateSnapshot_t snapshotId);
  void UseDefaultState();

  // Overrides flush buffered primitives when they change, like D3D9.
  void ForceDepthFuncEquals(bool bEnable);
  void OverrideDepthEnable(bool bEnable, bool bDepthEnable);
  void OverrideAlphaWriteEnable(bool bOverrideEnable, bool bAlphaWriteEnable);
  void OverrideColorWriteEnable(bool bOverrideEnable, bool bColorWriteEnable);
  void EnableLinearColorSpaceFrameBuffer(bool bEnable);
  // Applies the sRGB write dependent state again (render target sRGB view is
  // chosen at draw).
  void ApplySRGBWriteEnable(const ShadowState_t &state);

  const ShadowState_t &GetSnapshot(StateSnapshot_t snapshotId) const {
    Assert(snapshotId >= 0 && snapshotId < m_Snapshots.Count());
    return m_ShadowStates[m_Snapshots[snapshotId].m_ShadowStateId];
  }
  const ShadowShaderState_t &GetSnapshotShader(StateSnapshot_t snapshotId) const {
    Assert(snapshotId >= 0 && snapshotId < m_Snapshots.Count());
    return m_Snapshots[snapshotId].m_ShaderState;
  }

  const ShadowState_t *CurrentShadowState() const {
    if (m_CurrentShadowId < 0) return nullptr;
    return &m_ShadowStates[m_CurrentShadowId];
  }
  const ShadowShaderState_t *CurrentShadowShaderState() const {
    if (m_CurrentSnapshotId < 0) return nullptr;
    return &m_Snapshots[m_CurrentSnapshotId].m_ShaderState;
  }
  StateSnapshot_t CurrentSnapshot() const { return m_CurrentSnapshotId; }
  CurrentState_t &CurrentState() { return m_CurrentState; }
  const CurrentState_t &CurrentState() const { return m_CurrentState; }

  // Default state snapshot (state when no snapshot is used).
  StateSnapshot_t DefaultSnapshot() const { return m_DefaultSnapshotId; }

 private:
  struct Snapshot_t {
    int m_ShadowStateId;
    ShadowShaderState_t m_ShaderState;
  };

  int FindOrAddShadowState(const ShadowState_t &state);

  CUtlVector<ShadowState_t> m_ShadowStates;
  CUtlVector<Snapshot_t> m_Snapshots;
  // Hash -> index, TakeSnapshot runs for every material pass at load.
  std::unordered_multimap<uint64, int> m_ShadowStateLookup;
  std::unordered_multimap<uint64, int> m_SnapshotLookup;
  int m_CurrentShadowId;
  StateSnapshot_t m_CurrentSnapshotId;
  StateSnapshot_t m_DefaultSnapshotId;
  CurrentState_t m_CurrentState;
};

// Value of a cached device context binding which is unknown (device context
// state was changed outside of the shader API).  Never passed to D3D11.
template <typename T>
inline T *kUnknownBinding() {
  return reinterpret_cast<T *>(~uintptr_t{0});
}

// Shader API on DirectX 11 hardware.
class CShaderAPIDx11 final : public CShaderAPIBase, public IDebugTextureInfo {
  using BaseClass = CShaderAPIBase;

  friend class CSnapshotTableDx11;

 public:
  CShaderAPIDx11();
  ~CShaderAPIDx11();

  CShaderAPIDx11(const CShaderAPIDx11 &) = delete;
  CShaderAPIDx11 &operator=(const CShaderAPIDx11 &) = delete;

  // Methods of IShaderAPI
 public:
  void SetViewports(int nCount, const ShaderViewport_t *pViewports) override;
  int GetViewports(ShaderViewport_t *pViewports, int nMax) const override;
  void ClearBuffers(bool bClearColor, bool bClearDepth, bool bClearStencil,
                    int renderTargetWidth, int renderTargetHeight) override;
  void ClearColor3ub(unsigned char r, unsigned char g,
                     unsigned char b) override;
  void ClearColor4ub(unsigned char r, unsigned char g, unsigned char b,
                     unsigned char a) override;
  void BindVertexShader(VertexShaderHandle_t hVertexShader) override;
  void BindGeometryShader(GeometryShaderHandle_t hGeometryShader) override;
  void BindPixelShader(PixelShaderHandle_t hPixelShader) override;
  void BindHullShader(HullShaderHandle_t) override {}
  void BindDomainShader(DomainShaderHandle_t) override {}
  void BindComputeShader(ComputeShaderHandle_t) override {}
  void SetRasterState(const ShaderRasterState_t &state) override;
  void SetFlexWeights(int nFirstWeight, int nCount,
                      const MorphWeight_t *pWeights) override;

  void BindVertexBuffer(int nStreamID, IVertexBuffer *pVertexBuffer,
                        int nOffsetInBytes, int nFirstVertex, int nVertexCount,
                        VertexFormat_t fmt, int nRepetitions = 1) override;
  void BindIndexBuffer(IIndexBuffer *pIndexBuffer, int nOffsetInBytes) override;
  void Draw(MaterialPrimitiveType_t primitiveType, int nFirstIndex,
            int nIndexCount) override;

  // Methods of IShaderDynamicAPI
 public:
  void GetBackBufferDimensions(int &nWidth, int &nHeight) const override;
  void MarkUnusedVertexFields(unsigned int nFlags, int nTexCoordCount,
                              bool *pUnusedTexCoords) override;

  // Methods of CShaderAPIBase
 public:
  bool OnDeviceInit() override;
  void OnDeviceShutdown() override;
  void ReleaseShaderObjects() override;
  void RestoreShaderObjects() override;

  // Device recreation (device removed, adapter change), between
  // ReleaseResources and ReacquireResources: the material system released
  // its textures and meshes already.  Release drops every D3D object of the
  // shader API, Restore creates them on the new device.  Snapshots, shader
  // handles, matrices and dynamic state are kept.
  void ReleaseDeviceObjects();
  [[nodiscard]] bool RestoreDeviceObjects();
  void BeginPIXEvent(unsigned long color, const char *szName) override;
  void EndPIXEvent() override;
  void AdvancePIXFrame() override;

  // Methods of IDebugTextureInfo
 public:
  bool IsDebugTextureListFresh(int numFramesAllowed = 1) override;
  void EnableDebugTextureList(bool bEnable) override;
  void EnableGetAllTextures(bool bEnable) override;
  KeyValues *GetDebugTextureList() override;
  int GetTextureMemoryUsed(TextureMemoryType eTextureMemory) override;
  bool SetDebugTextureRendering(bool bEnable) override;

 public:
  // Used by the mesh code.
  void DrawMesh(CMeshBase *pMesh);
  void DrawWithVertexAndIndexBuffers();
  void ModifyVertexData();
  void GetBufferedState(BufferedState_t &state);
  D3DCULL GetCullMode() const;
  bool IsInSelectionMode() const;
  void RegisterSelectionHit(float minz, float maxz);
  IMaterialInternal *GetBoundMaterial();
  int GetCurrentFrameCounter() const { return m_CurrentFrame; }
  void SetupSelectionModeVisualizationState();
  bool UsingSoftwareVertexProcessing() const;
  bool IsRenderingMesh() const { return m_pRenderMesh != nullptr; }

  // D3D9 style low level draw interface used by the mesh code.
  void SetStreamSource(int nStream, ID3D11Buffer *pBuffer, UINT nOffset,
                       UINT nStride);
  void SetIndexBuffer(ID3D11Buffer *pBuffer, DXGI_FORMAT format);
  void SetZeroVertexBuffer(ID3D11Buffer *pBuffer);
  void DrawPrimitive(D3DPRIMITIVETYPE mode, int nStartVertex,
                     int nPrimitiveCount);
  void DrawIndexedPrimitive(D3DPRIMITIVETYPE mode, int nBaseVertexIndex,
                            int nMinIndex, int nNumVertices, int nStartIndex,
                            int nPrimitiveCount);
  void UnbindVertexBuffer(ID3D11Buffer *pBuffer);
  void UnbindIndexBuffer(ID3D11Buffer *pBuffer);

  // Shader handle destruction.
  void Unbind(VertexShaderHandle_t hShader);
  void Unbind(GeometryShaderHandle_t hShader);
  void Unbind(PixelShaderHandle_t hShader);
  void Unbind(HullShaderHandle_t hShader);
  void Unbind(DomainShaderHandle_t hShader);
  void Unbind(ComputeShaderHandle_t hShader);

  // Device context state was changed outside of the shader API (present
  // pass, device reset).
  void InvalidateDeviceState();

  // Fog methods...
  void FogMode(MaterialFogMode_t fogMode);

  // Methods called by the shadow state / per pass.
  void ApplyZBias(const ShadowState_t &shaderState);
  void ApplyCullEnable(bool bEnable);
  void SetVertexBlendState(int numBones);
  void ApplyFogMode(ShaderFogMode_t fogMode, bool bSRGBWritesEnabled,
                    bool bDisableGammaCorrection);
  // dimhotepus: bShaderWritesLinear: the shader's own sRGB write flag, see
  // DynamicState_t::m_bShaderWritesLinear.
  void EnabledSRGBWrite(bool bEnabled, bool bShaderWritesLinear);
  void ApplyAlphaToCoverage(bool bEnable);

  int GetActualTextureStageCount() const;
  int GetActualSamplerCount() const;

  void PrintfVA(char *fmt, va_list vargs) override;
  void Printf(PRINTF_FORMAT_STRING const char *fmt, ...) override;
  float Knob(char *knobname, float *setvalue = nullptr) override;

  // Gets the current color mesh vertex format etc. for the input layout.
  Texture_t &GetTexture(ShaderAPITextureHandle_t hTexture) {
    return m_Textures[hTexture];
  }
  void AssertValidTextureHandle([[maybe_unused]] ShaderAPITextureHandle_t h) {
    Assert(TextureIsAllocated(h));
  }
  SamplerState_t &SamplerState(int nSampler) {
    return m_DynamicState.m_SamplerState[nSampler];
  }
  const SamplerState_t &SamplerState(int nSampler) const {
    return m_DynamicState.m_SamplerState[nSampler];
  }
  TextureStageState_t &TextureStage(int stage) {
    return m_DynamicState.m_TextureStage[stage];
  }
  bool TextureIsAllocated(ShaderAPITextureHandle_t hTexture) {
    return m_Textures.IsValidIndex(hTexture) &&
           (GetTexture(hTexture).m_Flags & Texture_t::IS_ALLOCATED);
  }

 public:
  // Methods of IShaderAPI / IShaderDynamicAPI, grouped like shaderapidx8.cpp.
  IDirect3DBaseTexture *GetD3DTexture(ShaderAPITextureHandle_t) override {
    Assert(0);
    return nullptr;
  }
  void QueueResetRenderState() override;
  bool DoRenderTargetsNeedSeparateDepthBuffer() const override;
  void ClearSnapshots() override;
  bool SetMode(void *hwnd, unsigned nAdapter,
               const ShaderDeviceInfo_t &info) override;
  void ChangeVideoMode(const ShaderDeviceInfo_t &info) override;
  void DXSupportLevelChanged() override;
  void EnableUserClipTransformOverride(bool bEnable) override;
  void UserClipTransform(const VMatrix &worldToProjection) override;
  void SetDefaultState() override;
  StateSnapshot_t TakeSnapshot() override;
  bool IsTranslucent(StateSnapshot_t id) const override;
  bool IsAlphaTested(StateSnapshot_t id) const override;
  bool UsesVertexAndPixelShaders(StateSnapshot_t id) const override;
  bool IsDepthWriteEnabled(StateSnapshot_t id) const override;
  VertexFormat_t ComputeVertexFormat(int numSnapshots,
                                     StateSnapshot_t *pIds) const override;
  VertexFormat_t ComputeVertexUsage(int numSnapshots,
                                    StateSnapshot_t *pIds) const override;
  MorphFormat_t ComputeMorphFormat(int numSnapshots,
                                   StateSnapshot_t *pIds) const override;
  void BeginPass(StateSnapshot_t snapshot) override;
  void UseSnapshot(StateSnapshot_t snapshot);
  CMeshBuilder *GetVertexModifyBuilder() override;
  void Color3f(float r, float g, float b) override;
  void Color3fv(float const *pColor) override;
  void Color4f(float r, float g, float b, float a) override;
  void Color4fv(float const *pColor) override;
  void Color3ub(unsigned char r, unsigned char g, unsigned char b) override;
  void Color3ubv(unsigned char const *rgb) override;
  void Color4ub(unsigned char r, unsigned char g, unsigned char b,
                unsigned char a) override;
  void Color4ubv(unsigned char const *rgba) override;
  void SetLight(int lightNum, const LightDesc_t &desc) override;
  void SetAmbientLight(float r, float g, float b) override;
  void SetAmbientLightCube(Vector4D cube[6]) override;
  void SetLightingOrigin(Vector vLightingOrigin) override;
  int GetMaxLights() const override;
  const LightDesc_t &GetLight(int lightNum) const override;
  void SetVertexShaderStateAmbientLightCube() override;
  void SetPixelShaderStateAmbientLightCube(int pshReg,
                                           bool bForceToBlack = false) override;
  void GetDX9LightState(LightState_t *state) const override;
  float GetAmbientLightCubeLuminance() override;
  void SetSkinningMatrices() override;
  void CopyRenderTargetToTexture(ShaderAPITextureHandle_t texID) override;
  void CopyRenderTargetToTextureEx(ShaderAPITextureHandle_t texID,
                                   int nRenderTargetID, Rect_t *pSrcRect,
                                   Rect_t *pDstRect) override;
  void CopyTextureToRenderTargetEx(int nRenderTargetID,
                                   ShaderAPITextureHandle_t textureHandle,
                                   Rect_t *pSrcRect = nullptr,
                                   Rect_t *pDstRect = nullptr) override;
  void SetNumBoneWeights(int numBones) override;
  void EnableHWMorphing(bool bEnable) override;
  void FlushBufferedPrimitives() override;
  IMesh *GetDynamicMesh(IMaterial *pMaterial, int nHWSkinBoneCount,
                        bool buffered, IMesh *pVertexOverride,
                        IMesh *pIndexOverride) override;
  IMesh *GetDynamicMeshEx(IMaterial *pMaterial, VertexFormat_t fmt,
                          int nHWSkinBoneCount, bool buffered,
                          IMesh *pVertexOverride,
                          IMesh *pIndexOverride) override;
  IMesh *GetFlexMesh() override;
  void RenderPass(int nPass, int nPassCount) override;
  void MatrixMode(MaterialMatrixMode_t matrixMode) override;
  void PushMatrix() override;
  void PopMatrix() override;
  void LoadMatrix(float *m) override;
  void LoadBoneMatrix(int boneIndex, const float *m) override;
  void MultMatrix(float *m) override;
  void MultMatrixLocal(float *m) override;
  void GetMatrix(MaterialMatrixMode_t matrixMode, float *dst) override;
  void LoadIdentity() override;
  void LoadCameraToWorld() override;
  void Ortho(double left, double top, double right, double bottom,
             double zNear, double zFar) override;
  void PerspectiveX(double fovx, double aspect, double zNear,
                    double zFar) override;
  void PerspectiveOffCenterX(double fovx, double aspect, double zNear,
                             double zFar, double bottom, double top,
                             double left, double right) override;
  void PickMatrix(int x, int y, int width, int height) override;
  void Rotate(float angle, float x, float y, float z) override;
  void Translate(float x, float y, float z) override;
  void Scale(float x, float y, float z) override;
  void ScaleXY(float x, float y) override;
  void FogStart(float fStart) override;
  void FogEnd(float fEnd) override;
  void SetFogZ(float fogZ) override;
  void FogMaxDensity(float flMaxDensity) override;
  void GetFogDistances(float *fStart, float *fEnd, float *fFogZ) override;
  void SceneFogColor3ub(unsigned char r, unsigned char g,
                        unsigned char b) override;
  void SceneFogMode(MaterialFogMode_t fogMode) override;
  void GetSceneFogColor(unsigned char *rgb) override;
  void GetSceneFogColor(unsigned char *r, unsigned char *g, unsigned char *b);
  MaterialFogMode_t GetSceneFogMode() override;
  MaterialFogMode_t GetPixelFogMode();
  int GetPixelFogCombo() override;
  int GetPixelFogCombo1(bool bSupportsRadial) override;
  bool ShouldUsePixelFogForMode(MaterialFogMode_t fogMode);
  void SetHeightClipZ(float z) override;
  void SetHeightClipMode(enum MaterialHeightClipMode_t heightClipMode) override;
  void SetClipPlane(int index, const float *pPlane) override;
  void EnableClipPlane(int index, bool bEnable) override;
  void SetFastClipPlane(const float *pPlane) override;
  void EnableFastClip(bool bEnable) override;
  int GetCurrentDynamicVBSize() override;
  void DestroyVertexBuffers(bool bExitingLevel = false) override;
  void SetVertexShaderIndex(int vshIndex = -1) override;
  void SetPixelShaderIndex(int pshIndex = 0) override;
  void SetVertexShaderConstant(int var, float const *pVec, int numConst = 1,
                               bool bForce = false) override;
  void SetPixelShaderConstant(int var, float const *pVec, int numConst = 1,
                              bool bForce = false) override;
  void SetBooleanVertexShaderConstant(int var, BOOL const *pVec,
                                      int numBools = 1,
                                      bool bForce = false) override;
  void SetIntegerVertexShaderConstant(int var, int const *pVec,
                                      int numIntVecs = 1,
                                      bool bForce = false) override;
  void SetBooleanPixelShaderConstant(int var, BOOL const *pVec,
                                     int numBools = 1,
                                     bool bForce = false) override;
  void SetIntegerPixelShaderConstant(int var, int const *pVec,
                                     int numIntVecs = 1,
                                     bool bForce = false) override;
  bool ShouldWriteDepthToDestAlpha() const override;
  void InvalidateDelayedShaderConstants() override;
  float GammaToLinear_HardwareSpecific(float fGamma) const override;
  float LinearToGamma_HardwareSpecific(float fLinear) const override;
  void SetLinearToGammaConversionTextures(
      ShaderAPITextureHandle_t hSRGBWriteEnabledTexture,
      ShaderAPITextureHandle_t hIdentityTexture) override;
  void CullMode(MaterialCullMode_t cullMode) override;
  void ForceDepthFuncEquals(bool bEnable) override;
  void OverrideDepthEnable(bool bEnable, bool bDepthEnable) override;
  void OverrideAlphaWriteEnable(bool bOverrideEnable,
                                bool bAlphaWriteEnable) override;
  void OverrideColorWriteEnable(bool bOverrideEnable,
                                bool bColorWriteEnable) override;
  void ShadeMode(ShaderShadeMode_t mode) override;
  void Bind(IMaterial *pMaterial) override;
  ImageFormat GetNearestSupportedFormat(
      ImageFormat fmt, bool bFilteringRequired = true) const override;
  ImageFormat GetNearestRenderTargetFormat(ImageFormat fmt) const override;
  void BindTexture(Sampler_t stage,
                   ShaderAPITextureHandle_t textureHandle) override;
  void SetRenderTarget(
      ShaderAPITextureHandle_t colorTextureHandle = SHADER_RENDERTARGET_BACKBUFFER,
      ShaderAPITextureHandle_t depthTextureHandle =
          SHADER_RENDERTARGET_DEPTHBUFFER) override;
  void SetRenderTargetEx(
      int nRenderTargetID,
      ShaderAPITextureHandle_t colorTextureHandle = SHADER_RENDERTARGET_BACKBUFFER,
      ShaderAPITextureHandle_t depthTextureHandle =
          SHADER_RENDERTARGET_DEPTHBUFFER) override;
  void ModifyTexture(ShaderAPITextureHandle_t textureHandle) override;
  void TexImage2D(int level, int cubeFace, ImageFormat dstFormat, int zOffset,
                  int width, int height, ImageFormat srcFormat,
                  bool bSrcIsTiled, void *imageData) override;
  void TexSubImage2D(int level, int cubeFace, int xOffset, int yOffset,
                     int zOffset, int width, int height, ImageFormat srcFormat,
                     int srcStride, bool bSrcIsTiled, void *imageData) override;
  void TexImageFromVTF(IVTFTexture *pVTF, int iVTFFrame) override;
  bool TexLock(int level, int cubeFaceID, int xOffset, int yOffset, int width,
               int height, CPixelWriter &writer) override;
  void TexUnlock() override;
  void TexMinFilter(ShaderTexFilterMode_t texFilterMode) override;
  void TexMagFilter(ShaderTexFilterMode_t texFilterMode) override;
  void TexWrap(ShaderTexCoordComponent_t coord,
               ShaderTexWrapMode_t wrapMode) override;
  void TexSetPriority(int priority) override;
  void TexLodClamp(int finest) override;
  void TexLodBias(float bias) override;
  ShaderAPITextureHandle_t CreateTexture(
      int width, int height, int depth, ImageFormat dstImageFormat,
      int numMipLevels, int numCopies, int flags, const char *pDebugName,
      const char *pTextureGroupName) override;
  void CreateTextures(ShaderAPITextureHandle_t *pHandles, int count, int width,
                      int height, int depth, ImageFormat dstImageFormat,
                      int numMipLevels, int numCopies, int flags,
                      const char *pDebugName,
                      const char *pTextureGroupName) override;
  ShaderAPITextureHandle_t CreateDepthTexture(ImageFormat renderFormat,
                                              int width, int height,
                                              const char *pDebugName,
                                              bool bTexture) override;
  void DeleteTexture(ShaderAPITextureHandle_t textureHandle) override;
  bool IsTexture(ShaderAPITextureHandle_t textureHandle) override;
  bool IsTextureResident(ShaderAPITextureHandle_t textureHandle) override;
  void ClearBuffersObeyStencil(bool bClearColor, bool bClearDepth) override;
  void ClearBuffersObeyStencilEx(bool bClearColor, bool bClearAlpha,
                                 bool bClearDepth) override;
  void PerformFullScreenStencilOperation() override;
  void ReadPixels(int x, int y, int width, int height, unsigned char *data,
                  ImageFormat dstFormat) override;
  void ReadPixels(Rect_t *pSrcRect, Rect_t *pDstRect, unsigned char *data,
                  ImageFormat dstFormat, int nDstStride) override;
  int SelectionMode(bool selectionMode) override;
  void SelectionBuffer(unsigned int *pBuffer, int size) override;
  void ClearSelectionNames() override;
  void LoadSelectionName(int name) override;
  void PushSelectionName(int name) override;
  void PopSelectionName() override;
  void FlushHardware() override;
  void ResetRenderState(bool bFullReset = true) override;
  [[nodiscard]] bool CanDownloadTextures() const override;
  void BeginFrame() override;
  void EndFrame() override;
  double CurrentTime() const override;
  void GetWorldSpaceCameraPosition(float *pPos) const override;
  void ForceHardwareSync() override;
  int GetCurrentNumBones() const override;
  bool IsHWMorphingEnabled() const override;
  int GetCurrentLightCombo() const override;
  MaterialFogMode_t GetCurrentFogType() const override;
  void RecordString(const char *pStr);
  void EvictManagedResources() override;
  void SetTextureTransformDimension(TextureStage_t textureStage, int dimension,
                                    bool projected) override;
  void DisableTextureTransform(TextureStage_t textureStage) override;
  void SetBumpEnvMatrix(TextureStage_t textureStage, float m00, float m01,
                        float m10, float m11) override;
  void GetLightmapDimensions(int *w, int *h) override;
  void SyncToken(const char *pToken) override;
  void SetStandardVertexShaderConstants(float fOverbright) override;
  void SetScissorRect(const int nLeft, const int nTop, const int nRight,
                      const int nBottom, const bool bEnableScissor) override;
  bool SupportsCSAAMode(int nNumSamples, int nQualityLevel) override;
  bool SupportsMSAAMode(int nMSAAMode) override;
  void SetAnisotropicLevel(int nAnisotropyLevel) override;
  void CommitPixelShaderLighting(int pshReg) override;
  ShaderAPIOcclusionQuery_t CreateOcclusionQueryObject() override;
  void DestroyOcclusionQueryObject(ShaderAPIOcclusionQuery_t handle) override;
  void BeginOcclusionQueryDrawing(ShaderAPIOcclusionQuery_t handle) override;
  void EndOcclusionQueryDrawing(ShaderAPIOcclusionQuery_t handle) override;
  int OcclusionQuery_GetNumPixelsRendered(ShaderAPIOcclusionQuery_t handle,
                                          bool bFlush) override;
  void AcquireThreadOwnership() override;
  void ReleaseThreadOwnership() override;
  bool SupportsBorderColor() const;
  bool SupportsFetch4() const;
  void EnableBuffer2FramesAhead(bool bEnable) override;
  void SetDepthFeatheringPixelShaderConstant(int iConstant,
                                             float fDepthBlendScale) override;
  void SetPixelShaderFogParams(int reg) override;
  void SetPixelShaderFogParams(int reg, ShaderFogMode_t fogMode);
  bool InFlashlightMode() const override;
  bool InEditorMode() const override;
  MorphFormat_t GetBoundMorphFormat() override;
  void GetStandardTextureDimensions(int *pWidth, int *pHeight,
                                    StandardTextureId_t id) override;
  void BindStandardTexture(Sampler_t stage, StandardTextureId_t id) override;
  void BindStandardVertexTexture(VertexTextureSampler_t stage,
                                 StandardTextureId_t id) override;
  void SetFlashlightState(const FlashlightState_t &state,
                          const VMatrix &worldToTexture) override;
  void SetFlashlightStateEx(const FlashlightState_t &state,
                            const VMatrix &worldToTexture,
                            ITexture *pFlashlightDepthTexture) override;
  const FlashlightState_t &GetFlashlightState(
      VMatrix &worldToTexture) const override;
  const FlashlightState_t &GetFlashlightStateEx(
      VMatrix &worldToTexture,
      ITexture **pFlashlightDepthTexture) const override;
  void ClearVertexAndPixelShaderRefCounts() override;
  void PurgeUnusedVertexAndPixelShaders() override;
  void BindVertexTexture(VertexTextureSampler_t nStage,
                         ShaderAPITextureHandle_t hTexture) override;
  ITexture *GetRenderTargetEx(int nRenderTargetID) override;
  void SetToneMappingScaleLinear(const Vector &scale) override;
  const Vector &GetToneMappingScaleLinear() const override;
  float GetLightMapScaleFactor() const override;
  void HandleDeviceLost() override;
  void EnableLinearColorSpaceFrameBuffer(bool bEnable) override;
  void SetFullScreenTextureHandle(ShaderAPITextureHandle_t h) override;
  void SetFloatRenderingParameter(int parm_number, float value) override;
  void SetIntRenderingParameter(int parm_number, int value) override;
  void SetVectorRenderingParameter(int parm_number,
                                   Vector const &value) override;
  float GetFloatRenderingParameter(int parm_number) const override;
  int GetIntRenderingParameter(int parm_number) const override;
  Vector GetVectorRenderingParameter(int parm_number) const override;
  void SetStencilEnable(bool onoff) override;
  void SetStencilFailOperation(StencilOperation_t op) override;
  void SetStencilZFailOperation(StencilOperation_t op) override;
  void SetStencilPassOperation(StencilOperation_t op) override;
  void SetStencilCompareFunction(StencilComparisonFunction_t cmpfn) override;
  void SetStencilReferenceValue(int ref) override;
  void SetStencilTestMask(uint32 msk) override;
  void SetStencilWriteMask(uint32 msk) override;
  void ClearStencilBufferRectangle(int xmin, int ymin, int xmax, int ymax,
                                   int value) override;
  void GetDXLevelDefaults(uint &max_dxlevel, uint &recommended_dxlevel) override;
  void GetMaxToRender(IMesh *pMesh, bool bMaxUntilFlush, int *pMaxVerts,
                      int *pMaxIndices) override;
  int GetMaxVerticesToRender(IMaterial *pMaterial) override;
  int GetMaxIndicesToRender() override;
  int CompareSnapshots(StateSnapshot_t snapshot0,
                       StateSnapshot_t snapshot1) override;
  void DisableAllLocalLights() override;
  void SetPIXMarker(unsigned long color, const char *szName) override;
  void ComputeVertexDescription(unsigned char *pBuffer,
                                VertexFormat_t vertexFormat,
                                MeshDesc_t &desc) const override {
    return MeshMgr()->ComputeVertexDescription(pBuffer, vertexFormat, desc);
  }
  bool SupportsShadowDepthTextures() override;
  bool SupportsFetch4() override;
  void SetShadowDepthBiasFactors(float fShadowSlopeScaleDepthBias,
                                 float fShadowDepthBias) override;
  void SetDisallowAccess(bool b) override { g_bShaderAccessDisallowed = b; }
  void EnableShaderShaderMutex(bool b) override {
    Assert(g_ShaderMutex.GetOwnerId() == 0);
    g_bUseShaderMutex = b;
  }
  void ShaderLock() override { g_ShaderMutex.Lock(); }
  void ShaderUnlock() override { g_ShaderMutex.Unlock(); }
  ImageFormat GetNullTextureFormat() override;
  void PushDeformation(DeformationBase_t const *Deformation) override;
  void PopDeformation() override;
  intp GetNumActiveDeformations() const override;
  void ExecuteCommandBuffer(uint8 *pBuf) override;
  void SetStandardTextureHandle(StandardTextureId_t nId,
                                ShaderAPITextureHandle_t) override;
  void SetPSNearAndFarZ(int pshReg) override;
  void CopyRenderTargetToScratchTexture(ShaderAPITextureHandle_t srcRt,
                                        ShaderAPITextureHandle_t dstTex,
                                        Rect_t *pSrcRect = nullptr,
                                        Rect_t *pDstRect = nullptr) override;
  void LockRect(void **pOutBits, int *pOutPitch,
                ShaderAPITextureHandle_t texHandle, int mipmap, int x, int y,
                int w, int h, bool bWrite, bool bRead) override;
  void UnlockRect(ShaderAPITextureHandle_t texHandle, int mipmap) override;
  void CopyTextureToTexture(ShaderAPITextureHandle_t srcTex,
                            ShaderAPITextureHandle_t dstTex) override;
  int GetPackedDeformationInformation(int nMaskOfUnderstoodDeformations,
                                      float *pConstantValuesOut,
                                      int nBufferSize, int nMaximumDeformations,
                                      int *pNumDefsOut) const override;
  bool OwnGPUResources(bool bEnable) override;
  void EnableAlphaToCoverage() override;
  void DisableAlphaToCoverage() override;
  ImageFormat GetShadowDepthTextureFormat() override;

 private:
  enum {
    INVALID_TRANSITION_OP = 0xFFFF,
  };

  // Device deactivated (removed, or not yet created).
  bool IsDeactivated() const;

  // Applies dynamic state which depends on the shadow state, when the
  // shadow state changes (D3D9 transition table callbacks).
  void ApplyShadowState(const ShadowState_t &state);

  // Internal render state.
  void InitRenderState();
  // Viewport covering the whole back buffer, like D3D9 ResetRenderState.
  void ResetViewportToBackBuffer();
  void InitVertexAndPixelShaders();
  void CreateMatrixStacks();
  void FreeMatrixStacks();
  void ClearStdTextureHandles();
  void SetDefaultMaterial() {}
  void SetCullModeState(bool bEnable, D3DCULL nDesiredCullMode);
  void SetRenderState(D3DRENDERSTATETYPE state, DWORD val,
                      bool bFlushBufferedPrimitivesIfChanged = false);
  void SetRenderStateForce(D3DRENDERSTATETYPE state, DWORD val) {
    m_DynamicState.m_RenderState[state] = val;
  }
  void SetTextureStageState(int, D3DTEXTURESTAGESTATETYPE, DWORD) {}
  void DiscardVertexBuffers();
  D3DCOLOR GetActualClearColor(D3DCOLOR clearColor);
  void GetActualClearColor(D3DCOLOR clearColor, float (&color)[4]) const;
  void FlushBufferedPrimitivesInternal();

  // Matrices.
  int GetMatrixStack(MaterialMatrixMode_t mode) const;
  [[nodiscard]] bool MatrixIsChanging(TransformType_t transform = TRANSFORM_IS_GENERAL);
  void UpdateMatrixTransform(TransformType_t transform = TRANSFORM_IS_GENERAL);
  // dimhotepus: UpdateMatrixTransform without device calls.
  void MarkMatrixTransformChanged(TransformType_t transform);
  const DirectX::XMMATRIX &GetProjectionMatrix();
  const DirectX::XMMATRIX &GetTransform(int i);
  void SetVertexShaderViewProj();
  void SetVertexShaderModelViewProjAndModelView();
  void XM_CALLCONV XMMatrixToVMatrix(DirectX::FXMMATRIX in, VMatrix &out);
  DirectX::XMMATRIX XM_CALLCONV VMatrixToXMMatrix(const VMatrix &in);
  void UpdateFastClipUserClipPlane();
  void MarkAllUserClipPlanesDirty();
  DirectX::XMMATRIX XM_CALLCONV GetUserClipTransform();
  bool VertexShaderTransformChanged(int i);
  void UpdateVertexShaderMatrix(int iMatrix);
  void SetVertexShaderStateSkinningMatrices();
  void CommitVertexShaderTransforms();
  void CommitPerPassVertexShaderTransforms();
  void CommitFastClipPlane();
  void XM_CALLCONV ComputePolyOffsetMatrix(DirectX::FXMMATRIX matProjection,
                                           DirectX::XMMATRIX &matProjectionOffset);
  void CacheWorldSpaceCameraPosition();
  void CachePolyOffsetProjectionMatrix();
  void UpdateVertexShaderFogParams();

  // Lighting.
  bool VertexShaderLightingChanged(int i);
  bool VertexShaderLightingEnableChanged(int i);
  VertexShaderLightTypes_t ComputeLightType(int i) const;
  void SortLights(int *index);
  void CommitVertexShaderLighting();

  // Per draw / per pass commits.
  void CommitStateChanges();
  void CommitPerPassStateChanges(StateSnapshot_t id);
  void CommitPerPassFogMode(bool bUsingVertexAndPixelShaders);
  void UpdatePixelFogColorConstant();
  D3DCOLOR ComputeGammaCorrectedFogColor(unsigned char r, unsigned char g,
                                         unsigned char b,
                                         bool bSRGBWritesEnabled);
  void SetVertexDecl(VertexFormat_t vertexFormat, bool bHasColorMesh,
                     bool bUsingFlex, bool bUsingMorph);

  // Builds D3D11 state from the current snapshot + dynamic state and binds
  // everything needed to draw.  Returns false if the draw must be skipped.
  bool CommitDrawState(D3DPRIMITIVETYPE mode);
  void CommitShaders(const ShadowState_t &shadow,
                     const ShadowShaderState_t &shader);
  void CommitPipelineState(const ShadowState_t &shadow);
  // dimhotepus: Whether render target 0 (its depth target when drawing depth
  // only) is multisampled: alpha to coverage is only on then.
  [[nodiscard]] bool IsRenderTarget0Multisampled();
  // dimhotepus: Whether this draw converts alpha to coverage: the snapshot asks
  // (alpha test, no blending), mat_alphacoverage, MSAA and a multisampled target.
  // The blend state and the alpha test constants both go by it.
  [[nodiscard]] bool IsAlphaToCoverageOn();
  void CommitTextures(const ShadowState_t &shadow);
  // Unbinds every shader resource before outputs change: D3D11 refuses a
  // resource bound as input and output at once (warns and unbinds it).
  void UnbindShaderResources(ID3D11DeviceContext *context);
  // Clears the state memos when the state cache released its objects.
  void SyncStateMemos();
  ID3D11SamplerState *GetTextureSampler(Texture_t &tex, const SamplerInputs &in);
  static void TextureSlots(const dxbc::ShaderBindings *bindings, uint8 *slots,
                           UINT count);
  // -dx11_state_validate: |state| must be the object of |desc|.
  template <typename S, typename D>
  void ValidateState(S *state, const D &desc, const char *what,
                     const StateKey &key);
  void ReportStateMismatch(const char *what, const StateKey &key,
                           const void *cached, const void *expected);
  // mat_dx11_state_stats.
  void ReportStateStats();
  void CommitRenderTargets(const ShadowState_t &shadow);
  void CommitViewportsAndScissor();
  void CommitVertexStreams();
  void CommitConstants(const ShadowState_t &shadow);
  void ResetDeviceContextState();

  // Textures.
  ShaderAPITextureHandle_t CreateTextureHandle();
  void CreateTextureHandles(ShaderAPITextureHandle_t *handles, int count);
  void SetupTextureGroup(ShaderAPITextureHandle_t hTexture,
                         const char *pTextureGroupName);
  void ComputeStatsInfo(ShaderAPITextureHandle_t hTexture, bool isCubeMap,
                        bool isVolumeTexture);
  void AdvanceCurrentCopy(ShaderAPITextureHandle_t hTexture);
  void DeleteD3DTexture(ShaderAPITextureHandle_t hTexture);
  void UnbindTexture(ShaderAPITextureHandle_t hTexture);
  void ReleaseAllTextures();
  void DeleteAllTextures();
  ShaderAPITextureHandle_t GetModifyTextureHandle() const;
  ShaderAPITextureHandle_t GetBoundTextureBindId(Sampler_t sampler) const;
  bool WouldBeOverTextureLimit(ShaderAPITextureHandle_t hTexture);
  void SetTextureState(Sampler_t sampler, ShaderAPITextureHandle_t hTexture,
                       bool force = false);
  bool IsModulatingVertexColor() const;
  void AddBufferToTextureList(const char *pName, int width, int height,
                              ImageFormat format);
  void ExportTextureList();

  // Render targets.
  // Depth buffer to use with a color render target of a different size than
  // the back buffer when the default depth buffer is asked for.
  ID3D11DepthStencilView *GetPooledDepthBuffer(UINT width, UINT height,
                                               UINT samples);
  void ReleasePooledDepthBuffers();
  // dimhotepus: Releases the multisampled ones of another sample count than
  // the scene's.
  void ReleaseStalePooledDepthBuffers();
  // dimhotepus: Depth buffer for the multisampled copy of render target 0 and
  // m_hDepthTarget, see the definition.
  [[nodiscard]] ID3D11DepthStencilView *GetMultisampleDepthBuffer(
      const DXGI_SAMPLE_DESC &samples, UINT width, UINT height);
  // dimhotepus: Multisampled copies of render target textures
  // (TEXTURE_CREATE_MULTISAMPLE, _VIEW), see Texture_t::m_Multisample.
  // (Re)creates or releases the copy for the scene's samples and
  // mat_antialias_rendertargets.
  void UpdateMultisampleTarget(ShaderAPITextureHandle_t hTexture);
  void ReleaseMultisampleTarget(ShaderAPITextureHandle_t hTexture);
  // Render target 0 is now |hColor|: drawn through its multisampled copy
  // (updated when |bUpdate|) or not.
  void SetRenderTarget0Multisample(ShaderAPITextureHandle_t hColor,
                                   bool bUpdate);
  // Resolves the multisampled copy into the texture: weighted for a finished
  // picture, the hardware resolve while it is render target 0.
  void ResolveMultisampleTarget(ShaderAPITextureHandle_t hTexture);
  // The texture is sampled: resolved first when it lacks drawing and is not
  // render target 0 any more (a texture sampled while its copy is render
  // target 0 has its last copy, as with LDR's copies).
  void PrepareMultisampleTextureForSampling(ShaderAPITextureHandle_t hTexture);
  // The texture is copied or read: resolved first when it lacks drawing.
  void PrepareMultisampleTextureForRead(ShaderAPITextureHandle_t hTexture);
  // The texture is copied into: what it lacks is resolved first unless the
  // copy covers all of it (bWhole).
  void PrepareMultisampleTextureForWrite(ShaderAPITextureHandle_t hTexture,
                                         bool bWhole);
  // Resolves the textures the next draw samples, see CommitDrawState.
  void ResolveSampledMultisampleTextures(const ShadowState_t &shadow);
  // Description of the current render target 0.
  struct RenderTargetInfo_t {
    ID3D11Resource *m_pResource;
    UINT m_nWidth;
    UINT m_nHeight;
    UINT m_nSamples;
    DXGI_FORMAT m_Format;
    bool m_bBackBuffer;
  };
  bool GetRenderTargetInfo(int nRenderTargetID, RenderTargetInfo_t &info);
  // Copies |srcRect| of |src| to |dstRect| of |dst| (StretchRect).
  void StretchRect(ID3D11Resource *pSrc, UINT srcSubresource,
                   ID3D11ShaderResourceView *pSrcSRV, UINT srcWidth,
                   UINT srcHeight, UINT srcSamples, DXGI_FORMAT srcFormat,
                   const RECT &srcRect, ID3D11Resource *pDst,
                   UINT dstSubresource, ID3D11RenderTargetView *pDstRTV,
                   UINT dstWidth, UINT dstHeight, DXGI_FORMAT dstFormat,
                   const RECT &dstRect, bool bLinearFilter);
  // Single sample, shader readable copy of the back buffer scene target.
  ID3D11ShaderResourceView *GetResolvedBackBufferSRV(UINT &width,
                                                      UINT &height);
  bool ReadRenderTargetPixels(const RECT &srcRect, unsigned char *pData,
                              ImageFormat dstFormat, int nDstStride,
                              int dstWidth, int dstHeight);

  // Selection.
  void WriteHitRecord();

  // State.
  CSnapshotTableDx11 m_SnapshotTable;
  StateSnapshot_t m_nCurrentSnapshot;

  ShaderAPITextureHandle_t m_hFullScreenTexture;
  ShaderAPITextureHandle_t m_hLinearToGammaTableTexture;
  ShaderAPITextureHandle_t m_hLinearToGammaTableIdentityTexture;

  // Matrix stacks.
  DirectX::MatrixStack *m_pMatrixStack[NUM_MATRIX_MODES];
  matrix3x4_t m_boneMatrix[NUM_MODEL_TRANSFORMS];
  int m_maxBoneLoaded;
  D3DTRANSFORMSTATETYPE m_MatrixMode;
  int m_CurrStack;

  Vector4D m_WorldSpaceCameraPositon;

  DirectX::XMMATRIX m_CachedPolyOffsetProjectionMatrix;
  DirectX::XMMATRIX m_CachedFastClipProjectionMatrix;
  DirectX::XMMATRIX m_CachedFastClipPolyOffsetProjectionMatrix;

  // State the shader API asks for.  There is no D3D9 style "desired vs
  // current device" split: D3D11 state is rebuilt at draw.
  DynamicState_t m_DynamicState;

  // Render data
  CMeshBase *m_pRenderMesh;
  int m_nDynamicVBSize;
  IMaterialInternal *m_pMaterial;

  // Shadow depth bias
  float m_fShadowSlopeScaleDepthBias;
  float m_fShadowDepthBias;

  bool m_bReadPixelsEnabled;

  // Render-to-texture stuff...
  bool m_UsingTextureRenderTarget;
  int m_ViewportMaxWidth;
  int m_ViewportMaxHeight;

  int m_CachedAmbientLightCube;

  int m_CurrentFrame;

  // The texture handle being modified, locked level and face.
  ShaderAPITextureHandle_t m_ModifyTextureHandle;
  char m_ModifyTextureLockedLevel;
  unsigned char m_ModifyTextureLockedFace;

  // Stores all textures
  CUtlFixedLinkedList<Texture_t> m_Textures;

  // Mesh builder used to modify vertex data
  CMeshBuilder m_ModifyBuilder;

  float m_VertexShaderFogParams[2];
  float m_flFogMaxDensity;

  bool m_bOverrideMaterialIgnoreZ;
  bool m_bIgnoreZValue;
  bool m_bResettingRenderState;
  bool m_bBuffer2FramesAhead;
  bool m_bResetRenderStateNeeded;
  // dimhotepus: Between ReleaseShaderObjects and RestoreShaderObjects
  // (IShaderDevice::ReleaseResources / ReacquireResources): no texture
  // downloads then, as D3D9 while released.  The material system restores
  // every texture with the shader objects anyway.
  std::atomic_bool m_bShaderObjectsReleased{false};
  static_assert(std::atomic_bool::is_always_lock_free,
                "CanDownloadTextures reads it on any thread without locking.");

  // Selection name stack
  CUtlStack<int> m_SelectionNames;
  bool m_InSelectionMode;
  unsigned int *m_pSelectionBufferEnd;
  unsigned int *m_pSelectionBuffer;
  unsigned int *m_pCurrSelectionRecord;
  float m_SelectionMinZ;
  float m_SelectionMaxZ;
  int m_NumHits;

  // fog
  unsigned char m_SceneFogColor[3];
  MaterialFogMode_t m_SceneFogMode;

  // Tone Mapping state ( w is gamma scale )
  Vector4D m_ToneMappingScale;

  Deformation_t m_DeformationStack[DEFORMATION_STACK_DEPTH];
  Deformation_t *m_pDeformationStackPtr;
  // dimhotepus: Pushes past the stack depth, which pushed nothing.  Their pops
  // pop nothing.
  int m_nDeformationOverflowCount;

  // Render parameters
  int IntRenderingParameters[MAX_INT_RENDER_PARMS];
  float FloatRenderingParameters[MAX_FLOAT_RENDER_PARMS];
  Vector VectorRenderingParameters[MAX_VECTOR_RENDER_PARMS];

  ShaderAPITextureHandle_t m_StdTextureHandles[TEXTURE_MAX_STD_TEXTURES];

  FlashlightState_t m_FlashlightState;
  VMatrix m_FlashlightWorldToTexture;
  ITexture *m_pFlashlightDepthTexture;

  // Debug texture list
  bool m_bEnableDebugTextureList;
  bool m_bDebugGetAllTextures;
  bool m_bDebugTexturesRendering;
  KeyValues *m_pDebugTextureList;
  intp m_nTextureMemoryUsedLastFrame, m_nTextureMemoryUsedTotal;
  intp m_nTextureMemoryUsedPicMip1, m_nTextureMemoryUsedPicMip2;
  int m_nDebugDataExportFrame;

  struct DelayedConstants_t {
    int iPixelShaderFogParams;

    void Invalidate() { iPixelShaderFogParams = -1; }
    DelayedConstants_t() { this->Invalidate(); }
  };
  DelayedConstants_t m_DelayedShaderConstants;

  bool m_bGPUOwned;

  // Raw shader binds (BindVertexShader / BindPixelShader), override the
  // snapshot shaders when set.
  VertexShaderHandle_t m_hBoundVertexShader;
  PixelShaderHandle_t m_hBoundPixelShader;

  // Vertex declaration of the current draw.
  VertexFormat_t m_VertexFormat;
  unsigned m_nInputLayoutFlags;

  // What the bound shaders declare (see dxbc::ReadShaderBindings).  Not
  // known for shaders created through IShaderDevice or unreadable bytecode:
  // they are treated as reading every constant register, and their textures
  // are bound without type checks.
  //   * D3D9 samples a texture of another type than the shader declares
  //     (undefined result), D3D11 fails the draw: such textures are not
  //     bound, see CommitTextures.
  //   * Samplers declared for SampleCmp get comparison samplers.
  //   * Constant blocks are uploaded only when read, see CommitConstants.
  dxbc::ShaderBindings m_VSBindings;
  dxbc::ShaderBindings m_PSBindings;
  bool m_bVSBindingsKnown{false};
  bool m_bPSBindingsKnown{false};
  // Bound pixel shader samplers (m_Bound.m_pPSSamplers) that are comparison
  // samplers, one bit per slot.
  uint16 m_PSComparisonSamplers{0};
  // Texture handle / sampler / dimension (or comparison) mismatches already
  // reported.
  std::unordered_set<uint64> m_ReportedDimensionMismatches;

  // Render targets.  Index 0 color may be the back buffer.
  ShaderAPITextureHandle_t m_hRenderTargets[4];
  ShaderAPITextureHandle_t m_hDepthTarget;
  // dimhotepus: Texture render target 0 is drawn through the multisampled copy
  // of, or INVALID.
  ShaderAPITextureHandle_t m_hMultisampleRenderTarget0{
      INVALID_SHADERAPI_TEXTURE_HANDLE};
  // Textures with IS_MULTISAMPLE_DIRTY that are not m_hMultisampleRenderTarget0:
  // zero almost always, so draws check nothing then.
  int m_nUnresolvedMultisampleTextures{0};
  // dimhotepus: Occlusion queries begun and not ended: a resolve draw then
  // would be counted (ResolveMultisampleTarget).
  int m_nOpenOcclusionQueries{0};
  bool m_bUsingBackBuffer;
  bool m_bUsingDefaultDepth;

  struct PooledDepth_t {
    UINT m_nWidth;
    UINT m_nHeight;
    UINT m_nSamples;
    s1::win::com::com_ptr<ID3D11Texture2D> m_pTexture;
    s1::win::com::com_ptr<ID3D11DepthStencilView> m_pDSV;
  };
  CUtlVector<PooledDepth_t> m_PooledDepthBuffers;

  // Back buffer resolved copy for sampling.
  s1::win::com::com_ptr<ID3D11Texture2D> m_pBackBufferCopy;
  s1::win::com::com_ptr<ID3D11ShaderResourceView> m_pBackBufferCopySRV;

  // Vertex streams.
  struct StreamState_t {
    ID3D11Buffer *m_pBuffer;
    UINT m_nOffset;
    UINT m_nStride;
  };
  StreamState_t m_Streams[kInputSlotZero + 1];
  ID3D11Buffer *m_pZeroVertexBuffer;
  ID3D11Buffer *m_pIndexBuffer;
  DXGI_FORMAT m_IndexFormat;

  // Device context bound state, to skip redundant calls.
  struct BoundState_t {
    ID3D11VertexShader *m_pVertexShader;
    ID3D11PixelShader *m_pPixelShader;
    ID3D11InputLayout *m_pInputLayout;
    ID3D11BlendState *m_pBlendState;
    ID3D11DepthStencilState *m_pDepthStencilState;
    UINT m_nStencilRef;
    ID3D11RasterizerState *m_pRasterizerState;
    D3D11_PRIMITIVE_TOPOLOGY m_Topology;
    ID3D11ShaderResourceView *m_pPSResources[MAX_SAMPLERS];
    ID3D11SamplerState *m_pPSSamplers[MAX_SAMPLERS];
    ID3D11ShaderResourceView *m_pVSResources[SHADER_VERTEXTEXTURE_COUNT];
    ID3D11SamplerState *m_pVSSamplers[SHADER_VERTEXTEXTURE_COUNT];
    ID3D11RenderTargetView *m_pRTVs[4];
    ID3D11DepthStencilView *m_pDSV;
    D3D11_VIEWPORT m_Viewport;
    D3D11_RECT m_ScissorRect;
    StreamState_t m_Streams[kInputSlotZero + 1];
    ID3D11Buffer *m_pIndexBuffer;
    DXGI_FORMAT m_IndexFormat;
    bool m_bViewportValid;
    bool m_bScissorValid;
  };
  BoundState_t m_Bound;

  // D3D9 shader constant register files (m_DynamicState points to them).
  static constexpr int kMaxBoolIntConstants{16};
  Vector4D m_VSFloatConstants[kVSFloatRegisters];
  Vector4D m_PSFloatConstants[kPSFloatRegisters];
  IntVector4D m_VSIntConstants[kMaxBoolIntConstants];
  BOOL m_VSBoolConstants[kMaxBoolIntConstants];
  IntVector4D m_PSIntConstants[kMaxBoolIntConstants];
  BOOL m_PSBoolConstants[kMaxBoolIntConstants];
  // Registers changed since the last upload, per block: [first, end).
  struct DirtyRange_t {
    UINT m_nFirst{0};
    UINT m_nEnd{0};
  };
  DirtyRange_t m_ConstantsDirty[kConstantBlockCount];
  void MarkConstantsDirty(ConstantBlock_t block, UINT first, UINT count);
  void MarkAllConstantsDirty();
  // Uploads |block| if the bound shader reads (|needed| registers) data the
  // bound buffer doesn't hold.
  void CommitConstantBlock(ID3D11DeviceContext1 *context, ConstantBlock_t block,
                           const void *data, UINT needed);
  // Alpha test: x = ref, y/z/w = pass if less / equal / greater.
  float m_AlphaTestParams[4];

  CStateCacheDx11 m_StateCache;

  // State objects by compact key (pipeline_state_dx11.h): per draw only the
  // key is built and compared, descriptions only for keys seen first.
  CStateMemo<ID3D11BlendState> m_BlendMemo;
  CStateMemo<ID3D11DepthStencilState> m_DepthStencilMemo;
  CStateMemo<ID3D11RasterizerState> m_RasterizerMemo;
  CStateMemo<ID3D11SamplerState> m_VertexSamplerMemo;
  ID3D11SamplerState *m_pDefaultComparisonSampler{nullptr};
  // m_StateCache generation the memos above were filled from.
  unsigned m_nStateMemoGeneration{0};
  // -dx11_state_validate: build every description too and check the cached
  // object matches it.
  bool m_bValidateState{false};
  std::unordered_set<uint64> m_ReportedStateMismatches;

  struct StateStats_t {
    unsigned m_nDraws;
    // Draws where blend, depth stencil and rasterizer keys were unchanged.
    unsigned m_nPipelineUnchanged;
    unsigned m_nBlendBinds;
    unsigned m_nDepthStencilBinds;
    unsigned m_nRasterizerBinds;
    unsigned m_nSamplerBinds;
    unsigned m_nTextureSamplerHits;
    unsigned m_nTextureSamplerMisses;
    unsigned m_nFrames;
  };
  StateStats_t m_StateStats{};

  CConstantBuffersDx11 m_ConstantBuffers;
  CUtilityShadersDx11 m_UtilityShaders;

  // Occlusion queries.
  CUtlVector<s1::win::com::com_ptr<ID3D11Query>> m_OcclusionQueries;
  // Event query for ForceHardwareSync.
  s1::win::com::com_ptr<ID3D11Query> m_pSyncQuery;

  // PIX
  s1::win::com::com_ptr<ID3DUserDefinedAnnotation> m_pAnnotation;
};

extern CShaderAPIDx11 *g_pShaderAPIDx11;

inline CShaderAPIDx11 *ShaderAPI() { return g_pShaderAPIDx11; }

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_SHADER_API_DX11_H_
