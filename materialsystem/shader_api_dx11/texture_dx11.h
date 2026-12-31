// Copyright Valve Corporation, All rights reserved.
//
// Textures on Direct3D 11.  Port of the D3D9 Texture_t (shaderapidx8.cpp) and
// texture upload code (texturedx8.cpp).
//
// * Every ImageFormat is stored in a format D3D11 can sample (and render to
//   for render targets), see FindNearestSupportedFormat.  Formats without a
//   DXGI equivalent are converted on upload (24-bit color to BGRX / RGBA,
//   I8 / IA88 to RGBA8, see the phase 0 decision).
// * Textures with an sRGB DXGI variant are created TYPELESS with a linear and
//   an sRGB shader resource view: sRGB reads are a per-sampler snapshot state
//   in Source, like D3DSAMP_SRGBTEXTURE.
// * Render targets have linear + sRGB render target views per mip / face.
// * Depth textures are typeless with a depth stencil view and a shader
//   resource view.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_TEXTURE_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_TEXTURE_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>

#include <vector>

#include "locald3dtypes.h"
#include "pipeline_state_dx11.h"
#include "bitmap/imageformat.h"
#include "shaderapi/ishaderapi.h"
#include "tier1/utlsymbol.h"
#include "tier1/utlvector.h"
#include "windows/com_ptr.h"

class IVTFTexture;
class CPixelWriter;

namespace s1::shaderapidx11 {

// System memory copy of one subresource that TexLock writes into, like the
// system memory copy of a D3D9 managed texture: D3D9 locks keep the texture
// contents, and callers rely on it (lightmap pages are locked whole, then
// only one surface is written).
struct TextureLockShadowDx11_t {
  UINT m_nSubresource{0};
  // Row pitch and row count (block rows for compressed formats) of the
  // whole subresource.
  int m_nPitch{0};
  int m_nRows{0};
  // The read back failed (device removed, out of memory): the copy is not
  // the texture contents, drop it on unlock.
  bool m_bDiscardOnUnlock{false};
  std::vector<unsigned char> m_Bits;
};

// One D3D11 texture with its views.
struct TextureResourceDx11_t {
  s1::win::com::com_ptr<ID3D11Resource> m_pResource;
  // Linear and sRGB shader resource views (the same when there is no sRGB
  // variant of the format).
  s1::win::com::com_ptr<ID3D11ShaderResourceView> m_pSRV[2];
  // Render target views [srgb][mip * faces + face], render targets only.
  CUtlVector<s1::win::com::com_ptr<ID3D11RenderTargetView>> m_RTVs[2];
  // Depth stencil view, depth textures only.
  s1::win::com::com_ptr<ID3D11DepthStencilView> m_pDSV;
  // Read only depth stencil view, depth textures only.
  s1::win::com::com_ptr<ID3D11DepthStencilView> m_pReadOnlyDSV;
  // Lock copies of subresources TexLock wrote, see TextureLockShadowDx11_t.
  std::vector<TextureLockShadowDx11_t> m_LockShadows;
  // Something may have written the resource since it was created: the
  // first lock has to read it back.  New resources are zeroed.
  bool m_bMayHaveContents{false};

  void Release();
  bool IsValid() const { return m_pResource.GetInterfacePtr() != nullptr; }
};

// A texture handle's data.
struct Texture_t {
  enum Flags_t {
    IS_ALLOCATED = 0x0001,
    IS_DEPTH_STENCIL = 0x0002,
    // Depth stencil texture, not surface.
    IS_DEPTH_STENCIL_TEXTURE = 0x0004,
    IS_RENDERABLE = (IS_DEPTH_STENCIL | IS_ALLOCATED),
    IS_LOCKABLE = 0x0008,
    IS_RENDER_TARGET = 0x0100,
    IS_CUBEMAP = 0x0200,
    IS_VOLUME = 0x0400,
    IS_VERTEX_TEXTURE = 0x0800,
    // dimhotepus: m_Multisample has drawing the texture lacks.
    IS_MULTISAMPLE_DIRTY = 0x1000,
  };

  Texture_t();

  D3DTEXTUREADDRESS m_UTexWrap;
  D3DTEXTUREADDRESS m_VTexWrap;
  D3DTEXTUREADDRESS m_WTexWrap;
  D3DTEXTUREFILTERTYPE m_MagFilter;
  D3DTEXTUREFILTERTYPE m_MinFilter;
  D3DTEXTUREFILTERTYPE m_MipFilter;
  int m_FinestMipmapLevel;
  float m_LodBias;

  // Sampler of the last draw with this texture (key of its inputs and the
  // state cache generation it came from), see CShaderAPIDx11::CommitTextures.
  StateKey m_SamplerKey;
  ID3D11SamplerState *m_pSampler{nullptr};
  unsigned m_nSamplerGeneration{0};

  unsigned char m_NumLevels;
  // Do we need to advance the current copy?
  unsigned char m_SwitchNeeded;
  // Copies are used to optimize procedural textures.
  unsigned char m_NumCopies;
  // The current copy we're using.
  unsigned char m_CurrentCopy;

  int m_CreationFlags;

  CUtlSymbol m_DebugName;
  CUtlSymbol m_TextureGroupName;
  // Global counter for this texture's group.
  uintp *m_pTextureGroupCounterGlobal;
  // Per-frame global counter for this texture's group.
  uintp *m_pTextureGroupCounterFrame;

  intp m_SizeBytes;
  intp m_SizeTexels;
  int m_LastBoundFrame;
  int m_nTimesBoundMax;
  int m_nTimesBoundThisFrame;

  short m_Width;
  short m_Height;
  short m_Depth;
  unsigned short m_Flags;

  short m_Count;
  short m_CountIndex;

  // Image format asked for, and image format the D3D texture is in.
  ImageFormat m_ImageFormat;
  ImageFormat m_StorageFormat;
  DXGI_FORMAT m_DxgiFormat;
  // Render target MSAA (only the backbuffer-sized depth pool uses it).
  UINT m_nSampleCount;

  // m_NumCopies resources.
  CUtlVector<TextureResourceDx11_t> m_Copies;

  // dimhotepus: Render target with TEXTURE_CREATE_MULTISAMPLE (or _VIEW) when
  // the scene is multisampled: drawn into this multisampled copy (scene sample
  // count) instead of the texture, which gets resolved from it when read.
  // See CShaderAPIDx11::UpdateMultisampleTarget.  A depth buffer
  // (IS_DEPTH_STENCIL): its multisampled counterpart such a copy draws with,
  // m_pDSV only, see CShaderAPIDx11::GetMultisampleDepthBuffer.
  struct MultisampleTarget_t {
    s1::win::com::com_ptr<ID3D11Texture2D> m_pTexture;
    // Linear and sRGB render target views (the same without an sRGB variant).
    s1::win::com::com_ptr<ID3D11RenderTargetView> m_pRTV[2];
    // Texture2DMS view the weighted resolve of float formats reads, nullptr
    // when ResolveSubresource resolves it.
    s1::win::com::com_ptr<ID3D11ShaderResourceView> m_pSRV;
    // Depth stencil view of a depth buffer's counterpart.
    s1::win::com::com_ptr<ID3D11DepthStencilView> m_pDSV;
    DXGI_SAMPLE_DESC m_Samples{1, 0};
    // Typed format of the linear views, ResolveSubresource resolves in it.
    DXGI_FORMAT m_Format{DXGI_FORMAT_UNKNOWN};

    void Release();
    bool IsValid() const { return m_pTexture.GetInterfacePtr() != nullptr; }
  };
  MultisampleTarget_t m_Multisample;
  // Sample count the multisampled copy could not be made for: not tried
  // again until the scene's count changes.
  UINT m_nMultisampleFailedCount{0};

  TextureResourceDx11_t &Current() { return m_Copies[m_CurrentCopy]; }
  const TextureResourceDx11_t &Current() const {
    return m_Copies[m_CurrentCopy];
  }

  ID3D11ShaderResourceView *GetSRV(bool bSRGB) const {
    if (m_Copies.Count() == 0) return nullptr;
    return Current().m_pSRV[bSRGB ? 1 : 0].GetInterfacePtr();
  }

  ID3D11RenderTargetView *GetRTV(bool bSRGB, int nMip = 0,
                                 int nFace = 0) const;

  ID3D11DepthStencilView *GetDSV() const {
    if (m_Copies.Count() == 0) return nullptr;
    return Current().m_pDSV.GetInterfacePtr();
  }

  intp GetMemUsage() const { return m_SizeBytes; }
  int GetWidth() const { return m_Width; }
  int GetHeight() const { return m_Height; }
  int GetDepth() const { return m_Depth; }
  int GetLodClamp() const { return m_FinestMipmapLevel; }
  ImageFormat GetImageFormat() const { return m_ImageFormat; }
  short GetCount() const { return m_Count; }
  int Faces() const { return (m_Flags & IS_CUBEMAP) ? 6 : 1; }
  // D3D10_SB_RESOURCE_DIMENSION of the shader resource views, see
  // dxbc::kResourceDimension*.
  unsigned char ResourceDimension() const {
    if (m_Flags & IS_VOLUME) return 5;
    if (m_Flags & IS_CUBEMAP) return 6;
    return 3;
  }
};

// Format helpers.
ImageFormat FindNearestSupportedFormat(ImageFormat format, bool bIsVertexTexture,
                                       bool bIsRenderTarget,
                                       bool bFilterableRequired);
// Depth stencil view / shader resource view formats of a typeless depth
// format.
DXGI_FORMAT GetDepthViewFormat(DXGI_FORMAT typeless);
DXGI_FORMAT GetDepthShaderResourceFormat(DXGI_FORMAT typeless);

// Creates the D3D resources of a texture.  |tex| has its size, levels and
// flags set.
bool CreateD3DTexture(Texture_t &tex, int nCopy, ImageFormat dstFormat,
                      int numLevels, int creationFlags,
                      const char *pDebugName);
bool CreateD3DDepthTexture(Texture_t &tex, ImageFormat renderFormat,
                           bool bTexture, UINT nSampleCount, UINT nQuality,
                           const char *pDebugName);
// dimhotepus: Creates tex.m_Multisample with |samples| for the render target
// |tex| (2D, one level).  On failure returns false with the reason in
// |pReason| and the HRESULT in |hr| (S_OK when none).
[[nodiscard]] bool CreateMultisampleTarget(Texture_t &tex,
                                           const DXGI_SAMPLE_DESC &samples,
                                           const char *&pReason, HRESULT &hr);
// dimhotepus: Creates tex.m_Multisample (m_pTexture, m_pDSV) with |samples|
// for the depth buffer |tex| (IS_DEPTH_STENCIL, not a depth texture: those
// are sampled), at its size and depth format.  Failure as above.
[[nodiscard]] bool CreateMultisampleDepthTarget(Texture_t &tex,
                                                const DXGI_SAMPLE_DESC &samples,
                                                const char *&pReason,
                                                HRESULT &hr);

// Texture image upload.  |face| is a cube face or a z slice of a volume
// texture.
void LoadTextureImage(Texture_t &tex, int nCopy, int level, int face, int zOffset,
                      int xOffset, int yOffset, int width, int height,
                      ImageFormat srcFormat, const void *pSrcData,
                      int srcStride);
void LoadTextureFromVTF(Texture_t &tex, int nCopy, IVTFTexture *pVTF,
                        int iVTFFrame);

// Locks part of a texture for writing with a pixel writer.  The pixel writer
// gets the current texture contents (a lock copy, read back from the GPU on
// the first lock), the locked rectangle is uploaded on unlock.
bool LockTexture(Texture_t &tex, int nCopy, int level, int face, int xOffset,
                 int yOffset, int width, int height, CPixelWriter &writer);
void UnlockTexture(Texture_t &tex, int nCopy, int level, int face);
// Drops the lock copies of every copy of |tex|.  Call it after anything but
// TexLock writes the texture, the next lock reads it back again.
void InvalidateLockShadows(Texture_t &tex);

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_TEXTURE_DX11_H_
