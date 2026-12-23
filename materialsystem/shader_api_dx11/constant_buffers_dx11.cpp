// Copyright Valve Corporation, All rights reserved.

#include "constant_buffers_dx11.h"

#include <cstring>

#include "shader_device_dx11.h"
#include "com_ptr_release_dx11.h"
#include "tier0/dbg.h"
#include "tier0/icommandline.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

namespace s1::shaderapidx11 {

namespace {

// 4 MiB: ~500 full VS + PS uploads (7.5 KiB) before wrapping, many more
// partial ones.
constexpr UINT kRingSize{4u * 1024u * 1024u};
// Offsets and sizes are in multiples of 16 constants (256 bytes).
constexpr UINT kConstantsAlignment{16};

constexpr UINT AlignConstants(UINT count) {
  return (count + kConstantsAlignment - 1) & ~(kConstantsAlignment - 1);
}

}  // namespace

UINT CConstantBuffersDx11::BlockRegisters(ConstantBlock_t block) {
  switch (block) {
    case kConstantBlockVSFloat:
      return kVSFloatRegisters;
    case kConstantBlockVSIntBool:
      return kVSIntBoolRegisters;
    case kConstantBlockPSFloat:
      return kPSFloatRegisters;
    case kConstantBlockPSIntBool:
      return kPSIntBoolRegisters;
    case kConstantBlockPSAlphaTest:
      return kPSAlphaTestRegisters;
    default:
      return 0;
  }
}

bool CConstantBuffersDx11::Init(ID3D11Device *device) {
  Shutdown();

  D3D11_FEATURE_DATA_D3D11_OPTIONS options = {};
  const bool has_options = SUCCEEDED(device->CheckFeatureSupport(
      D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options)));

  m_bUseOffsets = has_options && options.ConstantBufferOffsetting &&
                  options.MapNoOverwriteOnDynamicConstantBuffer &&
                  !CommandLine()->CheckParm("-dx11_no_cb_offsets");

  if (m_bUseOffsets) {
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = kRingSize;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    const HRESULT hr{device->CreateBuffer(&desc, nullptr, &m_pRing)};
    if (FAILED(hr)) {
      Warning("Unable to create constant ring buffer w/e %s.  Using per block "
              "constant buffers.\n",
              win::com::com_error_category().message(hr).c_str());
      m_bUseOffsets = false;
    } else {
      SetDebugName(m_pRing, "Source D3D9 Constants Ring");
      m_nRingSize = kRingSize;
      // Start wrapped to discard on first use.
      m_nRingOffset = kRingSize;
    }
  }

  if (!m_bUseOffsets) {
    for (unsigned i = 0; i < kConstantBlockCount; ++i) {
      D3D11_BUFFER_DESC desc = {};
      desc.ByteWidth =
          AlignConstants(BlockRegisters(static_cast<ConstantBlock_t>(i))) * 16;
      desc.Usage = D3D11_USAGE_DYNAMIC;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

      const HRESULT hr{device->CreateBuffer(&desc, nullptr, &m_pBlocks[i])};
      if (FAILED(hr)) {
        Warning("Unable to create constant buffer w/e %s.\n",
                win::com::com_error_category().message(hr).c_str());
        Shutdown();
        return false;
      }
      SetDebugName(m_pBlocks[i], "Source D3D9 Constants");
    }
  }

  DevMsg("shaderapidx11: Constant buffer offsetting %s.\n",
         m_bUseOffsets ? "on" : "off");
  return true;
}

void CConstantBuffersDx11::Shutdown() {
  SafeRelease(m_pRing);
  for (auto &b : m_pBlocks) SafeRelease(b);
  m_nRingSize = 0;
  m_nRingOffset = 0;
  m_bWrapped = false;
  memset(m_nFirstConstant, 0, sizeof(m_nFirstConstant));
  memset(m_nConstantCount, 0, sizeof(m_nConstantCount));
  memset(m_nUploaded, 0, sizeof(m_nUploaded));
  memset(m_bHasData, 0, sizeof(m_bHasData));
}

bool CConstantBuffersDx11::Upload(ID3D11DeviceContext1 *context,
                                  ConstantBlock_t block, const void *data,
                                  UINT registers) {
  const UINT block_registers = BlockRegisters(block);
  Assert(registers <= block_registers);
  // Whole multiples of 16 registers: offset binding needs them anyway, and
  // the next shader reading a few registers more doesn't need an upload.
  const UINT count = AlignConstants(max(registers, 1u));
  const UINT copy = min(count, block_registers);

  if (m_bUseOffsets) {
    const UINT bytes = count * 16;

    D3D11_MAP map_type = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (m_nRingOffset + bytes > m_nRingSize) {
      map_type = D3D11_MAP_WRITE_DISCARD;
      m_nRingOffset = 0;
      // All earlier offsets point to discarded data now.
      m_bWrapped = true;
      memset(m_bHasData, 0, sizeof(m_bHasData));
      memset(m_nUploaded, 0, sizeof(m_nUploaded));
    }

    D3D11_MAPPED_SUBRESOURCE mapped;
    const HRESULT hr{context->Map(m_pRing, 0, map_type, 0, &mapped)};
    if (FAILED(hr)) {
      Warning("Constant ring buffer map failed w/e %s.\n",
              win::com::com_error_category().message(hr).c_str());
      return false;
    }

    auto *dst = static_cast<unsigned char *>(mapped.pData) + m_nRingOffset;
    memcpy(dst, data, copy * 16);
    if (copy < count) memset(dst + copy * 16, 0, (count - copy) * 16);

    context->Unmap(m_pRing, 0);

    m_nFirstConstant[block] = m_nRingOffset / 16;
    m_nConstantCount[block] = count;
    m_nRingOffset += bytes;
  } else {
    D3D11_MAPPED_SUBRESOURCE mapped;
    const HRESULT hr{
        context->Map(m_pBlocks[block], 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)};
    if (FAILED(hr)) {
      Warning("Constant buffer map failed w/e %s.\n",
              win::com::com_error_category().message(hr).c_str());
      return false;
    }

    // The rest of the discarded buffer is undefined, the shader doesn't read
    // it.
    memcpy(mapped.pData, data, copy * 16);
    context->Unmap(m_pBlocks[block], 0);
  }

  m_nUploaded[block] = copy;
  m_bHasData[block] = true;
  Bind(context, block);
  return true;
}

void CConstantBuffersDx11::Bind(ID3D11DeviceContext1 *context,
                                ConstantBlock_t block) {
  ID3D11Buffer *buffer =
      m_bUseOffsets ? m_pRing.GetInterfacePtr() : m_pBlocks[block].GetInterfacePtr();
  const UINT first = m_nFirstConstant[block];
  const UINT count = m_nConstantCount[block];

  switch (block) {
    case kConstantBlockVSFloat:
      if (m_bUseOffsets)
        context->VSSetConstantBuffers1(kFloatConstantBufferSlot, 1, &buffer,
                                       &first, &count);
      else
        context->VSSetConstantBuffers(kFloatConstantBufferSlot, 1, &buffer);
      break;
    case kConstantBlockVSIntBool:
      if (m_bUseOffsets)
        context->VSSetConstantBuffers1(kIntBoolConstantBufferSlot, 1, &buffer,
                                       &first, &count);
      else
        context->VSSetConstantBuffers(kIntBoolConstantBufferSlot, 1, &buffer);
      break;
    case kConstantBlockPSFloat:
      if (m_bUseOffsets)
        context->PSSetConstantBuffers1(kFloatConstantBufferSlot, 1, &buffer,
                                       &first, &count);
      else
        context->PSSetConstantBuffers(kFloatConstantBufferSlot, 1, &buffer);
      break;
    case kConstantBlockPSIntBool:
      if (m_bUseOffsets)
        context->PSSetConstantBuffers1(kIntBoolConstantBufferSlot, 1, &buffer,
                                       &first, &count);
      else
        context->PSSetConstantBuffers(kIntBoolConstantBufferSlot, 1, &buffer);
      break;
    case kConstantBlockPSAlphaTest:
      if (m_bUseOffsets)
        context->PSSetConstantBuffers1(kAlphaTestConstantBufferSlot, 1, &buffer,
                                       &first, &count);
      else
        context->PSSetConstantBuffers(kAlphaTestConstantBufferSlot, 1, &buffer);
      break;
    default:
      break;
  }
}

void CConstantBuffersDx11::Rebind(ID3D11DeviceContext1 *context) {
  for (unsigned i = 0; i < kConstantBlockCount; ++i) {
    if (m_bHasData[i]) Bind(context, static_cast<ConstantBlock_t>(i));
  }
}

}  // namespace s1::shaderapidx11
