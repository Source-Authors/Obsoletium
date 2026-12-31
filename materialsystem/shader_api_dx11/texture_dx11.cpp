// Copyright Valve Corporation, All rights reserved.

#include "texture_dx11.h"

#include <algorithm>
#include <limits>

#include "shader_device_dx11.h"
#include "shaderapi_global.h"
#include "com_ptr_release_dx11.h"

#include "bitmap/imageformat.h"
#include "materialsystem/imaterialsystem.h"
#include "materialsystem/imaterialsystemhardwareconfig.h"
#include "pixelwriter.h"
#include "shaderapi/ishaderutil.h"
#include "tier0/dbg.h"
#include "tier0/memalloc.h"
#include "vtf/vtf.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

namespace s1::shaderapidx11 {

namespace {

ID3D11Device5 *Device() { return g_pShaderDeviceDx11->Device(); }

ID3D11DeviceContext4 *Context() { return g_pShaderDeviceDx11->Context(); }

// Drops the outstanding lock if it is into |res|, see
// TextureResourceDx11_t::Release.
void ForgetLockOf(const TextureResourceDx11_t &res);

// Drops the lock copies of |res| before something else writes it.  A lock
// into |res| would write freed memory on unlock, drop it too (writing a
// locked texture is a caller bug, D3D9 doesn't allow it either).
void DropLockShadows(TextureResourceDx11_t &res) {
  ForgetLockOf(res);
  res.m_LockShadows.clear();
}

bool IsFormatSupported(DXGI_FORMAT format, UINT required) {
  if (format == DXGI_FORMAT_UNKNOWN) return false;

  UINT support = 0;
  if (FAILED(Device()->CheckFormatSupport(format, &support))) return false;
  return (support & required) == required;
}

// Returns the typeless format and the sRGB view format of a color format.
// sRGB is DXGI_FORMAT_UNKNOWN when there is no sRGB variant.
void GetTypelessFormats(DXGI_FORMAT format, DXGI_FORMAT &typeless,
                        DXGI_FORMAT &srgb) {
  switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
      typeless = DXGI_FORMAT_R8G8B8A8_TYPELESS;
      srgb = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
      return;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
      typeless = DXGI_FORMAT_B8G8R8A8_TYPELESS;
      srgb = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
      return;
    case DXGI_FORMAT_B8G8R8X8_UNORM:
      typeless = DXGI_FORMAT_B8G8R8X8_TYPELESS;
      srgb = DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
      return;
    case DXGI_FORMAT_BC1_UNORM:
      typeless = DXGI_FORMAT_BC1_TYPELESS;
      srgb = DXGI_FORMAT_BC1_UNORM_SRGB;
      return;
    case DXGI_FORMAT_BC2_UNORM:
      typeless = DXGI_FORMAT_BC2_TYPELESS;
      srgb = DXGI_FORMAT_BC2_UNORM_SRGB;
      return;
    case DXGI_FORMAT_BC3_UNORM:
      typeless = DXGI_FORMAT_BC3_TYPELESS;
      srgb = DXGI_FORMAT_BC3_UNORM_SRGB;
      return;
    default:
      typeless = format;
      srgb = DXGI_FORMAT_UNKNOWN;
      return;
  }
}

// Formats D3D11 doesn't have and the format they are stored in.
ImageFormat GetStorageFallback(ImageFormat format, bool bIsRenderTarget) {
  switch (format) {
    // Luminance is expanded to RGBA8 (D3D9 L8 / A8L8 replicate luminance,
    // DXGI R8 / R8G8 don't).
    case IMAGE_FORMAT_I8:
    case IMAGE_FORMAT_IA88:
    case IMAGE_FORMAT_P8:
    case IMAGE_FORMAT_ABGR8888:
    case IMAGE_FORMAT_ARGB8888:
      return IMAGE_FORMAT_RGBA8888;

    // No 24-bit formats in D3D11.  BGRX8888 render target support is
    // optional, BGRA8888 is required.
    case IMAGE_FORMAT_RGB888:
    case IMAGE_FORMAT_BGR888:
    case IMAGE_FORMAT_RGB888_BLUESCREEN:
    case IMAGE_FORMAT_BGR888_BLUESCREEN:
      return bIsRenderTarget ? IMAGE_FORMAT_BGRA8888 : IMAGE_FORMAT_BGRX8888;

    case IMAGE_FORMAT_RGB565:
      return IMAGE_FORMAT_BGR565;

    case IMAGE_FORMAT_BGRX5551:
      return IMAGE_FORMAT_BGRA8888;

    case IMAGE_FORMAT_UVLX8888:
      return IMAGE_FORMAT_UVWQ8888;

    // Three-component float textures are not filterable everywhere.
    case IMAGE_FORMAT_RGB323232F:
      return IMAGE_FORMAT_RGBA32323232F;

    case IMAGE_FORMAT_DXT1_ONEBITALPHA:
    case IMAGE_FORMAT_DXT1_RUNTIME:
      return IMAGE_FORMAT_DXT1;
    case IMAGE_FORMAT_DXT5_RUNTIME:
      return IMAGE_FORMAT_DXT5;

    default:
      return format;
  }
}

// D3DCUBEMAP_FACES order is +X -X +Y -Y +Z -Z, the same as D3D11 array
// slices of a cube texture.
UINT SubresourceIndex(const Texture_t &tex, int level, int face) {
  if (tex.m_Flags & Texture_t::IS_VOLUME) face = 0;
  return D3D11CalcSubresource(level, face, tex.m_NumLevels);
}

void MipDimensions(const Texture_t &tex, int level, int &w, int &h, int &d) {
  w = max(1, tex.m_Width >> level);
  h = max(1, tex.m_Height >> level);
  d = max(1, tex.m_Depth >> level);
}

// Row pitch of |width| pixels of |format|.
int RowPitch(ImageFormat format, int width) {
  if (ImageLoader::IsCompressed(format)) {
    const int blocks = (width + 3) / 4;
    // dimhotepus: 8 byte blocks for every DXT1 / BC1 flavor (one bit alpha
    // and runtime ones too, they are BC1 data) and ATI1N (BC4).
    const bool bEightByteBlocks = format == IMAGE_FORMAT_DXT1 ||
                                  format == IMAGE_FORMAT_DXT1_ONEBITALPHA ||
                                  format == IMAGE_FORMAT_DXT1_RUNTIME ||
                                  format == IMAGE_FORMAT_ATI1N;
    return blocks * (bEightByteBlocks ? 8 : 16);
  }
  return width * ImageLoader::SizeInBytes(format);
}

int RowCount(ImageFormat format, int height) {
  return ImageLoader::IsCompressed(format) ? (height + 3) / 4 : height;
}

void SetName(ID3D11DeviceChild *child, const char *pDebugName,
             const char *suffix) {
  if (!child || !pDebugName) return;

  char name[256];
  V_sprintf_safe(name, "%s%s", pDebugName, suffix);
  SetDebugName(child, std::string_view{name});
}

}  // namespace

void TextureResourceDx11_t::Release() {
  // A lock into a released resource would write freed lock copy memory on
  // unlock.
  ForgetLockOf(*this);
  SafeRelease(m_pSRV[0]);
  SafeRelease(m_pSRV[1]);
  for (auto &rtvs : m_RTVs) {
    for (auto &rtv : rtvs) SafeRelease(rtv);
    rtvs.Purge();
  }
  SafeRelease(m_pDSV);
  SafeRelease(m_pReadOnlyDSV);
  SafeRelease(m_pResource);
  // Free the memory, not only the elements.
  std::vector<TextureLockShadowDx11_t>().swap(m_LockShadows);
  m_bMayHaveContents = false;
}

// dimhotepus: The new flag must fit m_Flags.
static_assert(Texture_t::IS_MULTISAMPLE_DIRTY <=
                  std::numeric_limits<decltype(Texture_t::m_Flags)>::max(),
              "Texture flags must fit m_Flags.");

void Texture_t::MultisampleTarget_t::Release() {
  SafeRelease(m_pDSV);
  SafeRelease(m_pSRV);
  SafeRelease(m_pRTV[0]);
  SafeRelease(m_pRTV[1]);
  SafeRelease(m_pTexture);
  m_Samples = {1, 0};
  m_Format = DXGI_FORMAT_UNKNOWN;
}

Texture_t::Texture_t()
    : m_UTexWrap{D3DTADDRESS_CLAMP},
      m_VTexWrap{D3DTADDRESS_CLAMP},
      m_WTexWrap{D3DTADDRESS_CLAMP},
      m_MagFilter{D3DTEXF_LINEAR},
      m_MinFilter{D3DTEXF_LINEAR},
      m_MipFilter{D3DTEXF_NONE},
      m_FinestMipmapLevel{0},
      m_LodBias{0.0f},
      m_NumLevels{1},
      m_SwitchNeeded{0},
      m_NumCopies{1},
      m_CurrentCopy{0},
      m_CreationFlags{0},
      m_pTextureGroupCounterGlobal{nullptr},
      m_pTextureGroupCounterFrame{nullptr},
      m_SizeBytes{0},
      m_SizeTexels{0},
      m_LastBoundFrame{-1},
      m_nTimesBoundMax{0},
      m_nTimesBoundThisFrame{0},
      m_Width{0},
      m_Height{0},
      m_Depth{1},
      m_Flags{0},
      m_Count{1},
      m_CountIndex{0},
      m_ImageFormat{IMAGE_FORMAT_RGBA8888},
      m_StorageFormat{IMAGE_FORMAT_RGBA8888},
      m_DxgiFormat{DXGI_FORMAT_UNKNOWN},
      m_nSampleCount{1} {}

ID3D11RenderTargetView *Texture_t::GetRTV(bool bSRGB, int nMip,
                                          int nFace) const {
  if (m_Copies.Count() == 0) return nullptr;

  const auto &rtvs = Current().m_RTVs[bSRGB ? 1 : 0];
  const int index = nMip * Faces() + nFace;
  if (index < 0 || index >= rtvs.Count()) return nullptr;
  return rtvs[index].GetInterfacePtr();
}

ImageFormat FindNearestSupportedFormat(ImageFormat format,
                                       bool bIsVertexTexture,
                                       bool bIsRenderTarget,
                                       bool bFilterableRequired) {
  if (format == IMAGE_FORMAT_UNKNOWN) return format;

  // Depth formats are handled by CreateD3DDepthTexture.
  switch (format) {
    case IMAGE_FORMAT_NV_DST16:
    case IMAGE_FORMAT_NV_DST24:
    case IMAGE_FORMAT_NV_INTZ:
    case IMAGE_FORMAT_NV_RAWZ:
    case IMAGE_FORMAT_ATI_DST16:
    case IMAGE_FORMAT_ATI_DST24:
    case IMAGE_FORMAT_NV_NULL:
      return format;
    default:
      break;
  }

  ImageFormat storage = GetStorageFallback(format, bIsRenderTarget);

  UINT required = D3D11_FORMAT_SUPPORT_TEXTURE2D;
  if (bIsVertexTexture) {
    required |= D3D11_FORMAT_SUPPORT_SHADER_LOAD;
  } else {
    required |= D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
  }
  if (bIsRenderTarget) required |= D3D11_FORMAT_SUPPORT_RENDER_TARGET;

  if (IsFormatSupported(ImageLoader::ImageFormatToDxgiFormat(storage),
                        required))
    return storage;

  // Last resorts.
  const ImageFormat fallback = ImageLoader::IsTransparent(storage) ||
                                       storage == IMAGE_FORMAT_BGR565
                                   ? IMAGE_FORMAT_BGRA8888
                                   : IMAGE_FORMAT_BGRA8888;
  switch (storage) {
    case IMAGE_FORMAT_RGBA16161616F:
    case IMAGE_FORMAT_RGBA16161616:
    case IMAGE_FORMAT_R32F:
    case IMAGE_FORMAT_RGBA32323232F:
      if (IsFormatSupported(DXGI_FORMAT_R16G16B16A16_FLOAT, required))
        return IMAGE_FORMAT_RGBA16161616F;
      return IMAGE_FORMAT_RGBA32323232F;
    default:
      break;
  }

  (void)bFilterableRequired;
  return fallback;
}

DXGI_FORMAT GetDepthViewFormat(DXGI_FORMAT typeless) {
  switch (typeless) {
    case DXGI_FORMAT_R16_TYPELESS:
      return DXGI_FORMAT_D16_UNORM;
    case DXGI_FORMAT_R32_TYPELESS:
      return DXGI_FORMAT_D32_FLOAT;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
      return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    default:
      return DXGI_FORMAT_D24_UNORM_S8_UINT;
  }
}

DXGI_FORMAT GetDepthShaderResourceFormat(DXGI_FORMAT typeless) {
  switch (typeless) {
    case DXGI_FORMAT_R16_TYPELESS:
      return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R32_TYPELESS:
      return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
      return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R24G8_TYPELESS:
    default:
      return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
  }
}

bool CreateD3DTexture(Texture_t &tex, int nCopy, ImageFormat dstFormat,
                      int numLevels, int creationFlags,
                      const char *pDebugName) {
  const bool bIsCubeMap = (creationFlags & TEXTURE_CREATE_CUBEMAP) != 0;
  const bool bIsRenderTarget =
      (creationFlags & TEXTURE_CREATE_RENDERTARGET) != 0;
  const bool bAutoMipMap = (creationFlags & TEXTURE_CREATE_AUTOMIPMAP) != 0;
  const bool bVertexTexture =
      (creationFlags & TEXTURE_CREATE_VERTEXTEXTURE) != 0;
  const bool bAllowNonFilterable =
      (creationFlags & TEXTURE_CREATE_UNFILTERABLE_OK) != 0;
  const bool bVolume = tex.m_Depth > 1;

  // Null color render target (shadow depth rendering): no D3D11 resource,
  // depth-only rendering doesn't need a dummy color buffer.
  if (dstFormat == IMAGE_FORMAT_NV_NULL) {
    tex.m_StorageFormat = IMAGE_FORMAT_NV_NULL;
    tex.m_DxgiFormat = DXGI_FORMAT_UNKNOWN;
    return true;
  }

  const ImageFormat storage = FindNearestSupportedFormat(
      dstFormat, bVertexTexture, bIsRenderTarget, !bAllowNonFilterable);
  const DXGI_FORMAT format = ImageLoader::ImageFormatToDxgiFormat(storage);
  if (format == DXGI_FORMAT_UNKNOWN) {
    Warning(__FUNCTION__ ": No DXGI format for image format %s (0x%x).\n",
            ImageLoader::GetName(dstFormat), dstFormat);
    return false;
  }

  tex.m_StorageFormat = storage;
  tex.m_DxgiFormat = format;

  DXGI_FORMAT typeless, srgb;
  GetTypelessFormats(format, typeless, srgb);

  // sRGB views of render targets are fine, but some formats don't support
  // render target typeless creation; check the sRGB variant can be used.
  UINT srgb_required = D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
  if (bIsRenderTarget) srgb_required |= D3D11_FORMAT_SUPPORT_RENDER_TARGET;
  if (srgb != DXGI_FORMAT_UNKNOWN && !IsFormatSupported(srgb, srgb_required)) {
    srgb = DXGI_FORMAT_UNKNOWN;
    typeless = format;
  }

  if (numLevels <= 0) {
    numLevels =
        ImageLoader::GetNumMipMapLevels(tex.m_Width, tex.m_Height, tex.m_Depth);
  }
  // Render targets have one level.  D3D9 auto mipmap textures report one
  // level too (IDirect3DBaseTexture9::GetLevelCount), so the D3D9 shader API
  // never sampled their generated mips (mip filter NONE): same here.
  if (bIsRenderTarget || bAutoMipMap) numLevels = 1;

  UINT bind = D3D11_BIND_SHADER_RESOURCE;
  UINT misc = 0;
  if (bIsRenderTarget) bind |= D3D11_BIND_RENDER_TARGET;

  TextureResourceDx11_t &res = tex.m_Copies[nCopy];
  res.Release();

  HRESULT hr;
  if (bVolume) {
    D3D11_TEXTURE3D_DESC desc = {};
    desc.Width = tex.m_Width;
    desc.Height = tex.m_Height;
    desc.Depth = tex.m_Depth;
    desc.MipLevels = numLevels;
    desc.Format = typeless;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = bind;
    desc.MiscFlags = misc;

    s1::win::com::com_ptr<ID3D11Texture3D> texture;
    hr = Device()->CreateTexture3D(&desc, nullptr, &texture);
    if (SUCCEEDED(hr)) {
      res.m_pResource.Attach(texture.GetInterfacePtr(), true);
      tex.m_Flags |= Texture_t::IS_VOLUME;
    }
  } else {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = tex.m_Width;
    desc.Height = tex.m_Height;
    desc.MipLevels = numLevels;
    desc.ArraySize = bIsCubeMap ? 6 : 1;
    desc.Format = typeless;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = bind;
    desc.MiscFlags = misc | (bIsCubeMap ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0);

    s1::win::com::com_ptr<ID3D11Texture2D> texture;
    hr = Device()->CreateTexture2D(&desc, nullptr, &texture);
    if (SUCCEEDED(hr)) {
      res.m_pResource.Attach(texture.GetInterfacePtr(), true);
      if (bIsCubeMap) tex.m_Flags |= Texture_t::IS_CUBEMAP;
      // Render targets are drawn to and cleared.
      res.m_bMayHaveContents = bIsRenderTarget;
    }
  }

  if (FAILED(hr)) {
    Warning(__FUNCTION__
            ": Unable to create %s texture %s (%dx%dx%d, %d levels, format "
            "0x%x) w/e %s.\n",
            bVolume ? "volume" : (bIsCubeMap ? "cube" : "2D"),
            pDebugName ? pDebugName : "<unnamed>", tex.m_Width, tex.m_Height,
            tex.m_Depth, numLevels, format,
            s1::win::com::com_error_category().message(hr).c_str());
    return false;
  }

  tex.m_NumLevels = static_cast<unsigned char>(numLevels);
  SetName(res.m_pResource, pDebugName, "");

  // Shader resource views: linear and sRGB.
  for (int is_srgb = 0; is_srgb < 2; ++is_srgb) {
    const DXGI_FORMAT view_format =
        is_srgb && srgb != DXGI_FORMAT_UNKNOWN ? srgb : format;
    if (is_srgb && srgb == DXGI_FORMAT_UNKNOWN) {
      res.m_pSRV[1] = res.m_pSRV[0];
      break;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = view_format;
    if (bVolume) {
      srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
      srv.Texture3D.MipLevels = numLevels;
    } else if (bIsCubeMap) {
      srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
      srv.TextureCube.MipLevels = numLevels;
    } else {
      srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv.Texture2D.MipLevels = numLevels;
    }

    hr = Device()->CreateShaderResourceView(res.m_pResource, &srv,
                                            &res.m_pSRV[is_srgb]);
    if (FAILED(hr)) {
      Warning(__FUNCTION__
              ": Unable to create shader resource view for %s w/e %s.\n",
              pDebugName ? pDebugName : "<unnamed>",
              s1::win::com::com_error_category().message(hr).c_str());
      res.Release();
      return false;
    }
    SetName(res.m_pSRV[is_srgb], pDebugName, is_srgb ? " SRV sRGB" : " SRV");
  }

  // Render target views per mip and face.
  if (bind & D3D11_BIND_RENDER_TARGET) {
    const int faces = bIsCubeMap ? 6 : 1;
    const int rt_levels = numLevels;
    for (int is_srgb = 0; is_srgb < 2; ++is_srgb) {
      const DXGI_FORMAT view_format =
          is_srgb && srgb != DXGI_FORMAT_UNKNOWN ? srgb : format;
      auto &rtvs = res.m_RTVs[is_srgb];
      rtvs.SetCount(rt_levels * faces);

      for (int mip = 0; mip < rt_levels; ++mip) {
        for (int face = 0; face < faces; ++face) {
          D3D11_RENDER_TARGET_VIEW_DESC rtv = {};
          rtv.Format = view_format;
          if (bVolume) {
            rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE3D;
            rtv.Texture3D.MipSlice = mip;
            rtv.Texture3D.FirstWSlice = 0;
            rtv.Texture3D.WSize = static_cast<UINT>(-1);
          } else if (bIsCubeMap) {
            rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            rtv.Texture2DArray.MipSlice = mip;
            rtv.Texture2DArray.FirstArraySlice = face;
            rtv.Texture2DArray.ArraySize = 1;
          } else {
            rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rtv.Texture2D.MipSlice = mip;
          }

          auto &view = rtvs[mip * faces + face];
          hr = Device()->CreateRenderTargetView(res.m_pResource, &rtv, &view);
          if (FAILED(hr)) {
            Warning(__FUNCTION__
                    ": Unable to create render target view for %s w/e %s.\n",
                    pDebugName ? pDebugName : "<unnamed>",
                    s1::win::com::com_error_category().message(hr).c_str());
          } else {
            SetName(view, pDebugName, is_srgb ? " RTV sRGB" : " RTV");
          }
        }
      }
    }
  }

  return true;
}

bool CreateD3DDepthTexture(Texture_t &tex, ImageFormat renderFormat,
                           bool bTexture, UINT nSampleCount, UINT nQuality,
                           const char *pDebugName) {
  // 16 bit shadow depth formats keep 16 bits, everything else (24 bit shadow
  // depth, or the color format of the render target a depth buffer is made
  // for) is D24S8 like the D3D9 shader API.
  const DXGI_FORMAT typeless = renderFormat == IMAGE_FORMAT_NV_DST16 ||
                                       renderFormat == IMAGE_FORMAT_ATI_DST16
                                   ? DXGI_FORMAT_R16_TYPELESS
                                   : DXGI_FORMAT_R24G8_TYPELESS;

  tex.m_DxgiFormat = typeless;
  tex.m_StorageFormat = renderFormat;
  tex.m_nSampleCount = nSampleCount;
  tex.m_NumLevels = 1;

  TextureResourceDx11_t &res = tex.m_Copies[0];
  res.Release();

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = tex.m_Width;
  desc.Height = tex.m_Height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = typeless;
  desc.SampleDesc.Count = nSampleCount;
  desc.SampleDesc.Quality = nQuality;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  if (bTexture) desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;

  s1::win::com::com_ptr<ID3D11Texture2D> texture;
  HRESULT hr{Device()->CreateTexture2D(&desc, nullptr, &texture)};
  if (FAILED(hr)) {
    Warning(__FUNCTION__
            ": Unable to create depth texture %s (%dx%d, format 0x%x) w/e "
            "%s.\n",
            pDebugName ? pDebugName : "<unnamed>", tex.m_Width, tex.m_Height,
            typeless, s1::win::com::com_error_category().message(hr).c_str());
    return false;
  }

  res.m_pResource.Attach(texture.GetInterfacePtr(), true);
  SetName(res.m_pResource, pDebugName, "");

  const bool is_ms = nSampleCount > 1;

  D3D11_DEPTH_STENCIL_VIEW_DESC dsv = {};
  dsv.Format = GetDepthViewFormat(typeless);
  dsv.ViewDimension =
      is_ms ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
  hr = Device()->CreateDepthStencilView(res.m_pResource, &dsv, &res.m_pDSV);
  if (FAILED(hr)) {
    Warning(__FUNCTION__ ": Unable to create depth stencil view w/e %s.\n",
            s1::win::com::com_error_category().message(hr).c_str());
    res.Release();
    return false;
  }
  SetName(res.m_pDSV, pDebugName, " DSV");

  if (bTexture) {
    // Read only view to sample depth while depth testing against it.
    dsv.Flags = D3D11_DSV_READ_ONLY_DEPTH |
                (typeless == DXGI_FORMAT_R24G8_TYPELESS
                     ? D3D11_DSV_READ_ONLY_STENCIL
                     : 0);
    if (FAILED(Device()->CreateDepthStencilView(res.m_pResource, &dsv,
                                                &res.m_pReadOnlyDSV))) {
      SafeRelease(res.m_pReadOnlyDSV);
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = GetDepthShaderResourceFormat(typeless);
    srv.ViewDimension =
        is_ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    hr = Device()->CreateShaderResourceView(res.m_pResource, &srv,
                                            &res.m_pSRV[0]);
    if (FAILED(hr)) {
      Warning(__FUNCTION__
              ": Unable to create depth shader resource view w/e %s.\n",
              s1::win::com::com_error_category().message(hr).c_str());
    } else {
      res.m_pSRV[1] = res.m_pSRV[0];
      SetName(res.m_pSRV[0], pDebugName, " SRV");
    }
  }

  return true;
}

namespace {

// Float formats: the weighted resolve keeps their bright samples from
// outweighing the edge, see CUtilityShadersDx11::ResolveWeighted.
[[nodiscard]] constexpr bool IsFloatFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R16_FLOAT:
      return true;
    default:
      return false;
  }
}

static_assert(IsFloatFormat(DXGI_FORMAT_R16G16B16A16_FLOAT) &&
                  !IsFloatFormat(DXGI_FORMAT_B8G8R8A8_UNORM),
              "Float HDR's FP16 scene gets the weighted resolve, 8-bit "
              "targets the hardware one.");

}  // namespace

bool CreateMultisampleTarget(Texture_t &tex, const DXGI_SAMPLE_DESC &samples,
                             const char *&pReason, HRESULT &hr) {
  tex.m_Multisample.Release();
  pReason = nullptr;
  hr = S_OK;

  if (samples.Count < 2) {
    pReason = "the scene is not multisampled";
    return false;
  }

  ID3D11RenderTargetView *const views[2]{tex.GetRTV(false), tex.GetRTV(true)};
  D3D11_RESOURCE_DIMENSION dimension{D3D11_RESOURCE_DIMENSION_UNKNOWN};
  if (tex.m_Copies.Count() != 1 || tex.m_NumLevels != 1 ||
      (tex.m_Flags & (Texture_t::IS_CUBEMAP | Texture_t::IS_VOLUME)) ||
      !tex.Current().m_pResource || !views[0] || !views[1]) {
    pReason = "it is not a 2D render target of one level";
    return false;
  }
  tex.Current().m_pResource->GetType(&dimension);
  if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    pReason = "it is not a 2D render target of one level";
    return false;
  }

  // The texture's formats: typeless resource, typed views.
  D3D11_TEXTURE2D_DESC desc;
  static_cast<ID3D11Texture2D *>(tex.Current().m_pResource.GetInterfacePtr())
      ->GetDesc(&desc);
  D3D11_RENDER_TARGET_VIEW_DESC view_desc[2];
  views[0]->GetDesc(&view_desc[0]);
  views[1]->GetDesc(&view_desc[1]);
  const DXGI_FORMAT format{view_desc[0].Format};

  UINT levels{0};
  if (FAILED(Device()->CheckMultisampleQualityLevels(format, samples.Count,
                                                     &levels)) ||
      samples.Quality >= levels) {
    pReason = "its format can't have the samples of the scene";
    return false;
  }
  if (!IsFormatSupported(format, D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE)) {
    pReason = "its format can't be resolved";
    return false;
  }
  const bool weighted{IsFloatFormat(format) &&
                      IsFormatSupported(format,
                                        D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD)};

  Texture_t::MultisampleTarget_t &ms = tex.m_Multisample;

  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.SampleDesc = samples;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags =
      D3D11_BIND_RENDER_TARGET | (weighted ? D3D11_BIND_SHADER_RESOURCE : 0);
  desc.CPUAccessFlags = 0;
  desc.MiscFlags = 0;
  hr = Device()->CreateTexture2D(&desc, nullptr, &ms.m_pTexture);
  if (FAILED(hr)) {
    ms.Release();
    pReason = "ID3D11Device::CreateTexture2D failed";
    return false;
  }
  SetName(ms.m_pTexture, tex.m_DebugName.String(), " MSAA");

  for (int is_srgb = 0; is_srgb < 2; ++is_srgb) {
    if (is_srgb && views[1] == views[0]) {
      ms.m_pRTV[1] = ms.m_pRTV[0];
      break;
    }

    D3D11_RENDER_TARGET_VIEW_DESC rtv{};
    rtv.Format = view_desc[is_srgb].Format;
    rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
    hr = Device()->CreateRenderTargetView(ms.m_pTexture, &rtv,
                                          &ms.m_pRTV[is_srgb]);
    if (FAILED(hr)) {
      ms.Release();
      pReason = "ID3D11Device::CreateRenderTargetView failed";
      return false;
    }
    SetName(ms.m_pRTV[is_srgb], tex.m_DebugName.String(),
            is_srgb ? " MSAA RTV sRGB" : " MSAA RTV");
  }

  if (weighted) {
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = format;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
    // Without the view the hardware resolve does it.
    if (SUCCEEDED(Device()->CreateShaderResourceView(ms.m_pTexture, &srv,
                                                     &ms.m_pSRV))) {
      SetName(ms.m_pSRV, tex.m_DebugName.String(), " MSAA SRV");
    } else {
      SafeRelease(ms.m_pSRV);
    }
  }

  ms.m_Samples = samples;
  ms.m_Format = format;
  hr = S_OK;
  return true;
}

bool CreateMultisampleDepthTarget(Texture_t &tex,
                                  const DXGI_SAMPLE_DESC &samples,
                                  const char *&pReason, HRESULT &hr) {
  tex.m_Multisample.Release();
  pReason = nullptr;
  hr = S_OK;

  if (samples.Count < 2) {
    pReason = "the render target is not multisampled";
    return false;
  }
  if (!(tex.m_Flags & Texture_t::IS_DEPTH_STENCIL) ||
      tex.m_Copies.Count() != 1 || !tex.Current().m_pResource) {
    pReason = "it is a depth texture, sampled after drawing";
    return false;
  }

  D3D11_RESOURCE_DIMENSION dimension{D3D11_RESOURCE_DIMENSION_UNKNOWN};
  tex.Current().m_pResource->GetType(&dimension);
  if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    pReason = "it is not a 2D depth buffer";
    return false;
  }

  // Its typeless format's depth format: only drawn with, never sampled.
  D3D11_TEXTURE2D_DESC desc;
  static_cast<ID3D11Texture2D *>(tex.Current().m_pResource.GetInterfacePtr())
      ->GetDesc(&desc);
  const DXGI_FORMAT format{GetDepthViewFormat(desc.Format)};

  UINT levels{0};
  if (FAILED(Device()->CheckMultisampleQualityLevels(format, samples.Count,
                                                     &levels)) ||
      samples.Quality >= levels) {
    pReason = "its format can't have the samples of the render target";
    return false;
  }

  Texture_t::MultisampleTarget_t &ms = tex.m_Multisample;

  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc = samples;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  desc.CPUAccessFlags = 0;
  desc.MiscFlags = 0;
  hr = Device()->CreateTexture2D(&desc, nullptr, &ms.m_pTexture);
  if (FAILED(hr)) {
    ms.Release();
    pReason = "ID3D11Device::CreateTexture2D failed";
    return false;
  }
  SetName(ms.m_pTexture, tex.m_DebugName.String(), " MSAA");

  D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
  dsv.Format = format;
  dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
  hr = Device()->CreateDepthStencilView(ms.m_pTexture, &dsv, &ms.m_pDSV);
  if (FAILED(hr)) {
    ms.Release();
    pReason = "ID3D11Device::CreateDepthStencilView failed";
    return false;
  }
  SetName(ms.m_pDSV, tex.m_DebugName.String(), " MSAA DSV");

  ms.m_Samples = samples;
  ms.m_Format = format;
  hr = S_OK;
  return true;
}

namespace {

// Uploads one region of one subresource, converting from |srcFormat|.
void UploadRegion(Texture_t &tex, TextureResourceDx11_t &res, int level,
                  int face, int zOffset, int xOffset, int yOffset, int width,
                  int height, ImageFormat srcFormat, const void *pSrcData,
                  int srcStride) {
  if (!res.m_pResource || !pSrcData || width <= 0 || height <= 0) return;

  const ImageFormat dstFormat = tex.m_StorageFormat;
  const bool bVolume = (tex.m_Flags & Texture_t::IS_VOLUME) != 0;

  int mip_w, mip_h, mip_d;
  MipDimensions(tex, level, mip_w, mip_h, mip_d);

  // Compressed regions must be on block boundaries.
  const bool bCompressed = ImageLoader::IsCompressed(dstFormat);

  D3D11_BOX box;
  box.left = xOffset;
  box.top = yOffset;
  box.front = bVolume ? zOffset : 0;
  box.right = xOffset + width;
  box.bottom = yOffset + height;
  box.back = box.front + 1;
  if (bCompressed) {
    // D3D11 wants the box in pixels on 4x4 block boundaries, within the
    // physical (block padded) mip size: a 2x2 or 1x1 mip is one 4x4 block,
    // its box is { 0, 0, 4, 4 }, not { 0, 0, 2, 2 } (UPDATESUBRESOURCE_
    // INVALIDDESTINATIONBOX).
    Assert(box.left % 4 == 0 && box.top % 4 == 0);
    box.right = min(AlignValue(static_cast<UINT>(mip_w), 4U),
                    AlignValue(box.right, 4U));
    box.bottom = min(AlignValue(static_cast<UINT>(mip_h), 4U),
                     AlignValue(box.bottom, 4U));
  }

  const int dst_pitch = RowPitch(dstFormat, width);
  const int dst_rows = RowCount(dstFormat, height);

  const unsigned char *pData = static_cast<const unsigned char *>(pSrcData);
  CUtlMemory<unsigned char> converted;

  const bool bSameFormat =
      srcFormat == dstFormat ||
      (srcFormat == IMAGE_FORMAT_DXT1_ONEBITALPHA &&
       dstFormat == IMAGE_FORMAT_DXT1) ||
      (srcFormat == IMAGE_FORMAT_DXT1_RUNTIME &&
       dstFormat == IMAGE_FORMAT_DXT1) ||
      (srcFormat == IMAGE_FORMAT_DXT5_RUNTIME && dstFormat == IMAGE_FORMAT_DXT5);

  int pitch = srcStride;
  if (bSameFormat) {
    if (pitch == 0) pitch = RowPitch(srcFormat, width);
  } else {
    converted.EnsureCapacity(dst_pitch * dst_rows);
    if (!ShaderUtil()->ConvertImageFormat(
            const_cast<unsigned char *>(pData), srcFormat, converted.Base(),
            dstFormat, width, height, srcStride, dst_pitch)) {
      Warning(__FUNCTION__ ": Unable to convert %s to %s.\n",
              ImageLoader::GetName(srcFormat), ImageLoader::GetName(dstFormat));
      return;
    }
    pData = converted.Base();
    pitch = dst_pitch;
  }

  res.m_bMayHaveContents = true;
  Context()->UpdateSubresource(res.m_pResource,
                               SubresourceIndex(tex, level, bVolume ? 0 : face),
                               &box, pData, pitch,
                               bVolume ? pitch * dst_rows : 0);
}

}  // namespace

void LoadTextureImage(Texture_t &tex, int nCopy, int level, int face,
                      int zOffset, int xOffset, int yOffset, int width,
                      int height, ImageFormat srcFormat, const void *pSrcData,
                      int srcStride) {
  if (nCopy < 0 || nCopy >= tex.m_Copies.Count()) return;
  if (level >= tex.m_NumLevels) return;

  TextureResourceDx11_t &res = tex.m_Copies[nCopy];
  // The lock copies are stale now.
  DropLockShadows(res);
  UploadRegion(tex, res, level, face, zOffset, xOffset, yOffset, width, height,
               srcFormat, pSrcData, srcStride);
}

void LoadTextureFromVTF(Texture_t &tex, int nCopy, IVTFTexture *pVTF,
                        int iVTFFrame) {
  if (nCopy < 0 || nCopy >= tex.m_Copies.Count()) return;

  TextureResourceDx11_t &res = tex.m_Copies[nCopy];
  if (!res.m_pResource) return;

  // The lock copies are stale now.
  DropLockShadows(res);

  const bool bVolume = (tex.m_Flags & Texture_t::IS_VOLUME) != 0;
  const bool bCube = (tex.m_Flags & Texture_t::IS_CUBEMAP) != 0;

  const int iMipCount = tex.m_NumLevels;
  if (pVTF->Width() != tex.m_Width || pVTF->Height() != tex.m_Height ||
      pVTF->Depth() != tex.m_Depth || pVTF->MipCount() < iMipCount ||
      (bCube && pVTF->FaceCount() < 6)) {
    Warning("LoadTextureFromVTF: VTF dimensions do not match texture\n");
    return;
  }

  // Honor the mip range the higher level code loaded (bottom of the pyramid
  // can be chopped off).
  int finest = 0, coarsest = 0;
  pVTF->GetMipmapRange(&finest, &coarsest);
  finest = Min(finest, iMipCount - 1);
  coarsest = Min(coarsest, iMipCount - 1);

  const ImageFormat srcFormat = pVTF->Format();
  const int faces = bCube ? 6 : 1;

  for (int iMip = finest; iMip <= coarsest; ++iMip) {
    int w, h, d;
    pVTF->ComputeMipLevelDimensions(iMip, &w, &h, &d);

    for (int iFace = 0; iFace < faces; ++iFace) {
      if (bVolume) {
        for (int iSlice = 0; iSlice < d; ++iSlice) {
          UploadRegion(tex, res, iMip, 0, iSlice, 0, 0, w, h, srcFormat,
                       pVTF->ImageData(iVTFFrame, 0, iMip, 0, 0, iSlice), 0);
        }
      } else {
        UploadRegion(tex, res, iMip, iFace, 0, 0, 0, w, h, srcFormat,
                     pVTF->ImageData(iVTFFrame, iFace, iMip), 0);
      }
    }
  }
}

namespace {

// One outstanding texture lock (TexLock is not reentrant in D3D9 either).
struct TextureLock_t {
  Texture_t *m_pTexture{nullptr};
  const TextureResourceDx11_t *m_pResource{nullptr};
  int m_nCopy{0};
  int m_nLevel{0};
  int m_nFace{0};
  int m_x{0}, m_y{0}, m_w{0}, m_h{0};
  int m_nPitch{0};
  // Locked rectangle in the lock copy, or in m_Memory when there is no lock
  // copy (volume and depth textures).
  const unsigned char *m_pBits{nullptr};
  CUtlMemory<unsigned char> m_Memory;
};

TextureLock_t s_Lock;

void ForgetLockOf(const TextureResourceDx11_t &res) {
  if (s_Lock.m_pTexture && s_Lock.m_pResource == &res) {
    AssertMsg(false, "Releasing a locked texture.");
    s_Lock.m_pTexture = nullptr;
    s_Lock.m_pResource = nullptr;
    s_Lock.m_pBits = nullptr;
  }
}

// Reads subresource |nSubresource| (|mip_w| x |mip_h|) of a 2D / cube texture
// into |shadow|.  Stalls until the GPU is done with the texture, happens once
// per lock copy.
bool ReadBackSubresource(TextureResourceDx11_t &res, UINT nSubresource,
                         ImageFormat format, int mip_w, int mip_h,
                         TextureLockShadowDx11_t &shadow) {
  if (g_pShaderDeviceDx11->IsDeactivated()) return false;

  s1::win::com::com_ptr<ID3D11Texture2D> src;
  if (FAILED(res.m_pResource->QueryInterface(IID_PPV_ARGS(&src)))) return false;

  D3D11_TEXTURE2D_DESC src_desc;
  src->GetDesc(&src_desc);
  if (src_desc.SampleDesc.Count > 1) return false;

  // Block compressed subresources are copied in whole 4x4 blocks, within the
  // physical (block padded) mip size, see UploadRegion.
  const bool bCompressed = ImageLoader::IsCompressed(format);
  const UINT w = bCompressed ? AlignValue(static_cast<UINT>(mip_w), 4U)
                             : static_cast<UINT>(mip_w);
  const UINT h = bCompressed ? AlignValue(static_cast<UINT>(mip_h), 4U)
                             : static_cast<UINT>(mip_h);

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = w;
  desc.Height = h;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = src_desc.Format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

  s1::win::com::com_ptr<ID3D11Texture2D> staging;
  HRESULT hr{Device()->CreateTexture2D(&desc, nullptr, &staging)};
  if (FAILED(hr)) {
    if (IsDeviceRemovedError(hr)) {
      g_pShaderDeviceDx11->NotifyDeviceRemoved(hr);
    } else {
      Warning(__FUNCTION__ ": Unable to create staging texture w/e %s.\n",
              s1::win::com::com_error_category().message(hr).c_str());
    }
    return false;
  }

  const D3D11_BOX box{0, 0, 0, w, h, 1};
  Context()->CopySubresourceRegion(staging, 0, 0, 0, 0, src, nSubresource,
                                   &box);

  D3D11_MAPPED_SUBRESOURCE mapped;
  hr = Context()->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
  if (FAILED(hr)) {
    if (IsDeviceRemovedError(hr)) {
      g_pShaderDeviceDx11->NotifyDeviceRemoved(hr);
    } else {
      Warning(__FUNCTION__ ": Unable to map staging texture w/e %s.\n",
              s1::win::com::com_error_category().message(hr).c_str());
    }
    return false;
  }

  const size_t row_bytes = static_cast<size_t>(shadow.m_nPitch);
  const auto *pSrc = static_cast<const unsigned char *>(mapped.pData);
  for (int row = 0; row < shadow.m_nRows; ++row) {
    memcpy(shadow.m_Bits.data() + row * row_bytes,
           pSrc + static_cast<size_t>(row) * mapped.RowPitch,
           min(row_bytes, static_cast<size_t>(mapped.RowPitch)));
  }
  Context()->Unmap(staging, 0);
  return true;
}

// Lock copy of |nSubresource|, created (and read back) on the first lock.
TextureLockShadowDx11_t &FindOrCreateLockShadow(TextureResourceDx11_t &res,
                                                UINT nSubresource,
                                                ImageFormat format, int mip_w,
                                                int mip_h) {
  for (auto &shadow : res.m_LockShadows) {
    if (shadow.m_nSubresource == nSubresource) return shadow;
  }

  TextureLockShadowDx11_t &shadow = res.m_LockShadows.emplace_back();
  shadow.m_nSubresource = nSubresource;
  shadow.m_nPitch = RowPitch(format, mip_w);
  shadow.m_nRows = RowCount(format, mip_h);
  // Zeroes are what a new D3D11 texture has: no read back for textures
  // nothing wrote yet (lightmap pages are locked right after creation).
  shadow.m_Bits.assign(
      static_cast<size_t>(shadow.m_nPitch) * shadow.m_nRows, 0);
  if (res.m_bMayHaveContents &&
      !ReadBackSubresource(res, nSubresource, format, mip_w, mip_h, shadow)) {
    shadow.m_bDiscardOnUnlock = true;
  }
  return shadow;
}

}  // namespace

bool LockTexture(Texture_t &tex, int nCopy, int level, int face, int xOffset,
                 int yOffset, int width, int height, CPixelWriter &writer) {
  if (s_Lock.m_pTexture) {
    AssertMsg(false, "Texture is already locked.");
    return false;
  }
  if (nCopy < 0 || nCopy >= tex.m_Copies.Count() ||
      !tex.m_Copies[nCopy].m_pResource)
    return false;
  if (level < 0 || level >= tex.m_NumLevels) return false;
  if (!(tex.m_Flags & Texture_t::IS_VOLUME) &&
      (face < 0 || face >= tex.Faces()))
    return false;

  TextureResourceDx11_t &res = tex.m_Copies[nCopy];
  const ImageFormat format = tex.m_StorageFormat;

  int mip_w, mip_h, mip_d;
  MipDimensions(tex, level, mip_w, mip_h, mip_d);

  // D3D9 fails locks outside of the surface too.
  if (xOffset < 0 || yOffset < 0 || width <= 0 || height <= 0 ||
      xOffset + width > mip_w || yOffset + height > mip_h) {
    AssertMsg(false, "Texture lock rectangle is outside of the texture.");
    return false;
  }
  if (ImageLoader::IsCompressed(format) && ((xOffset % 4) || (yOffset % 4))) {
    AssertMsg(false, "Compressed texture lock is not on a 4x4 block.");
    return false;
  }

  s_Lock.m_pTexture = &tex;
  s_Lock.m_pResource = &res;
  s_Lock.m_nCopy = nCopy;
  s_Lock.m_nLevel = level;
  s_Lock.m_nFace = face;
  s_Lock.m_x = xOffset;
  s_Lock.m_y = yOffset;
  s_Lock.m_w = width;
  s_Lock.m_h = height;

  const bool bShadowed =
      (tex.m_Flags &
       (Texture_t::IS_VOLUME | Texture_t::IS_DEPTH_STENCIL |
        Texture_t::IS_DEPTH_STENCIL_TEXTURE)) == 0;
  if (bShadowed) {
    // D3D9 locks keep the texture contents: write into the lock copy.
    TextureLockShadowDx11_t &shadow = FindOrCreateLockShadow(
        res, SubresourceIndex(tex, level, face), format, mip_w, mip_h);
    unsigned char *pBits = shadow.m_Bits.data() +
                           static_cast<size_t>(RowCount(format, yOffset)) *
                               shadow.m_nPitch +
                           RowPitch(format, xOffset);
    s_Lock.m_nPitch = shadow.m_nPitch;
    s_Lock.m_pBits = pBits;
    writer.SetPixelMemory(format, pBits, shadow.m_nPitch);
    return true;
  }

  // No lock copy for volume slices and depth textures (never locked by the
  // engine): the rectangle starts zeroed.
  const int pitch = RowPitch(format, width);
  const int rows = RowCount(format, height);
  s_Lock.m_nPitch = pitch;
  s_Lock.m_Memory.EnsureCapacity(pitch * rows);
  memset(s_Lock.m_Memory.Base(), 0, pitch * rows);
  s_Lock.m_pBits = s_Lock.m_Memory.Base();

  writer.SetPixelMemory(format, s_Lock.m_Memory.Base(), pitch);
  return true;
}

void UnlockTexture(Texture_t &tex, int nCopy, int level, int face) {
  if (s_Lock.m_pTexture != &tex || s_Lock.m_nCopy != nCopy ||
      s_Lock.m_nLevel != level || s_Lock.m_nFace != face) {
    AssertMsg(false, "Unlocking a texture which is not locked.");
    s_Lock.m_pTexture = nullptr;
    s_Lock.m_pResource = nullptr;
    s_Lock.m_pBits = nullptr;
    return;
  }

  TextureResourceDx11_t &res = tex.m_Copies[nCopy];
  UploadRegion(tex, res, level, face, 0, s_Lock.m_x, s_Lock.m_y, s_Lock.m_w,
               s_Lock.m_h, tex.m_StorageFormat, s_Lock.m_pBits,
               s_Lock.m_nPitch);

  // Render targets are drawn to, a lock copy would go stale: read them back
  // on every lock instead.  Copies whose read back failed are not the
  // texture contents either.
  if (tex.m_Flags & Texture_t::IS_RENDER_TARGET) {
    res.m_LockShadows.clear();
  } else {
    auto &shadows = res.m_LockShadows;
    shadows.erase(std::remove_if(shadows.begin(), shadows.end(),
                                 [](const TextureLockShadowDx11_t &s) {
                                   return s.m_bDiscardOnUnlock;
                                 }),
                  shadows.end());
  }

  s_Lock.m_pTexture = nullptr;
  s_Lock.m_pResource = nullptr;
  s_Lock.m_pBits = nullptr;
}

void InvalidateLockShadows(Texture_t &tex) {
  for (auto &res : tex.m_Copies) {
    DropLockShadows(res);
    // Called before GPU copies into the texture.
    res.m_bMayHaveContents = true;
  }
}

}  // namespace s1::shaderapidx11
