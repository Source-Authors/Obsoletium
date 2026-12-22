// Copyright Valve Corporation, All rights reserved.

#include "dynamic_buffer_dx11.h"

#include "locald3dtypes.h"
#include "shaderapi_global.h"

#include "shader_device_dx11.h"
#include "com_ptr_release_dx11.h"

#include "shaderapi/ishaderutil.h"
#include "tier0/dbg.h"
#include "tier0/memalloc.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

namespace s1::shaderapidx11 {

#ifndef NDEBUG
std::atomic_int CVertexBuffer::s_BufferCount = 0;
std::atomic_int CIndexBuffer::s_BufferCount = 0;
#endif

namespace {

ID3D11Device5 *Device() {
  return g_pShaderDeviceDx11->D3D11Device().GetInterfacePtr();
}

ID3D11DeviceContext4 *Context() {
  return g_pShaderDeviceDx11->D3D11DeviceContext().GetInterfacePtr();
}

}  // namespace

CBufferDx11Base::CBufferDx11Base(D3D11_BIND_FLAG bind, int nBufferSize,
                                 bool bDynamic, const char *pDebugName,
                                 bool bCreateNow)
    : m_BindFlag{bind},
      m_nBufferSize{nBufferSize},
      m_pSysmemBuffer{nullptr},
      m_nSysmemBufferStartBytes{0},
      m_nSysmemBufferEndBytes{0},
      m_pLockMemory{nullptr},
      m_nLockMemorySize{0},
      m_nLockOffset{0},
      m_nLockSize{0},
      m_nWrittenBytes{0},
      m_pDebugName{pDebugName},
      m_bDynamic{bDynamic},
      m_bLocked{false},
      m_bMapped{false},
      m_bFlush{true},
      m_bLockReadOnly{false},
      m_bLateCreateShouldDiscard{false} {
  if (!bCreateNow) return;

  if (!g_pShaderUtil->IsRenderThreadSafe()) {
    m_pSysmemBuffer =
        static_cast<unsigned char *>(MemAlloc_AllocAligned(m_nBufferSize, 16));
  } else {
    Create();
  }
}

CBufferDx11Base::~CBufferDx11Base() {
  if (m_bMapped) {
    Context()->Unmap(m_pBuffer, 0);
    m_bMapped = false;
  }

  if (m_pLockMemory) {
    MemAlloc_FreeAligned(m_pLockMemory);
    m_pLockMemory = nullptr;
  }

  if (m_pSysmemBuffer) {
    MemAlloc_FreeAligned(m_pSysmemBuffer);
    m_pSysmemBuffer = nullptr;
  }

  SafeRelease(m_pBuffer);
}

bool CBufferDx11Base::Create() {
  D3D11_BUFFER_DESC desc = {};
  desc.ByteWidth = static_cast<UINT>(m_nBufferSize);
  desc.BindFlags = m_BindFlag;
  if (m_bDynamic) {
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  } else {
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = 0;
  }

  const HRESULT hr{Device()->CreateBuffer(&desc, nullptr, &m_pBuffer)};
  if (FAILED(hr)) {
    Warning(__FUNCTION__
            ": ID3D11Device::CreateBuffer(size = %d, bind = 0x%x, dynamic = "
            "%s) failed w/e %s.\n",
            m_nBufferSize, (unsigned)m_BindFlag, m_bDynamic ? "yes" : "no",
            s1::win::com::com_error_category().message(hr).c_str());
    return false;
  }

  if (m_pDebugName) SetDebugName(m_pBuffer, m_pDebugName);
  return true;
}

unsigned char *CBufferDx11Base::LockBytes(int nOffset, int nSize,
                                          bool bDiscard, bool bReadOnly,
                                          bool bReadback) {
  Assert(!m_bLocked);
  Assert(nOffset >= 0 && nOffset + nSize <= m_nBufferSize);

  m_nLockOffset = nOffset;
  m_nLockSize = nSize;
  m_bLockReadOnly = bReadOnly;

  // The caller isn't on the thread that owns the device: write to system
  // memory and upload it in HandleLateCreation.
  if (!m_pSysmemBuffer && !g_pShaderUtil->IsRenderThreadSafe()) {
    m_pSysmemBuffer =
        static_cast<unsigned char *>(MemAlloc_AllocAligned(m_nBufferSize, 16));
    m_nSysmemBufferStartBytes = nOffset;
    m_nSysmemBufferEndBytes = nOffset;
  }

  if (m_pSysmemBuffer) {
    if (m_bDynamic && bDiscard) m_bLateCreateShouldDiscard = true;
    // Never moving backwards in a buffer, see dynamicvb.h.
    Assert(nOffset >= m_nSysmemBufferStartBytes || !m_bDynamic);
    if (nOffset < m_nSysmemBufferStartBytes)
      m_nSysmemBufferStartBytes = nOffset;
    m_bLocked = true;
    return m_pSysmemBuffer + nOffset;
  }

  if (!m_pBuffer && !Create()) return nullptr;

  if (m_bDynamic) {
    D3D11_MAPPED_SUBRESOURCE mapped;
    const HRESULT hr{Context()->Map(
        m_pBuffer, 0,
        bDiscard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0,
        &mapped)};
    if (FAILED(hr)) {
      Warning(__FUNCTION__
              ": ID3D11DeviceContext::Map(offset = 0x%x, size = 0x%x, "
              "discard = %s) failed w/e %s.\n",
              nOffset, nSize, bDiscard ? "yes" : "no",
              s1::win::com::com_error_category().message(hr).c_str());
      return nullptr;
    }

    m_bMapped = true;
    m_bLocked = true;
    return static_cast<unsigned char *>(mapped.pData) + nOffset;
  }

  // Static buffer: CPU memory, uploaded on unlock.
  if (m_nLockMemorySize < nSize) {
    if (m_pLockMemory) MemAlloc_FreeAligned(m_pLockMemory);
    m_pLockMemory =
        static_cast<unsigned char *>(MemAlloc_AllocAligned(nSize, 16));
    m_nLockMemorySize = nSize;
  }

  // D3D9 keeps the previous contents of a static buffer, read them back if
  // this lock covers data that was written already.
  if (bReadback && nOffset < m_nWrittenBytes && nSize > 0) {
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = static_cast<UINT>(nSize);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    s1::win::com::com_ptr<ID3D11Buffer> staging;
    HRESULT hr{Device()->CreateBuffer(&desc, nullptr, &staging)};
    if (SUCCEEDED(hr)) {
      D3D11_BOX box = {static_cast<UINT>(nOffset), 0, 0,
                       static_cast<UINT>(nOffset + nSize), 1, 1};
      Context()->CopySubresourceRegion(staging, 0, 0, 0, 0, m_pBuffer, 0,
                                       &box);

      D3D11_MAPPED_SUBRESOURCE mapped;
      hr = Context()->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
      if (SUCCEEDED(hr)) {
        memcpy(m_pLockMemory, mapped.pData, nSize);
        Context()->Unmap(staging, 0);
      }
    }

    if (FAILED(hr)) {
      Warning(__FUNCTION__ ": Unable to read back static buffer w/e %s.\n",
              s1::win::com::com_error_category().message(hr).c_str());
      memset(m_pLockMemory, 0, nSize);
    }
  }

  m_bLocked = true;
  return m_pLockMemory;
}

void CBufferDx11Base::UnlockBytes(int nWrittenSize) {
  if (!m_bLocked) return;
  m_bLocked = false;

  if (m_pSysmemBuffer) {
    if (!m_bLockReadOnly) {
      m_nSysmemBufferEndBytes =
          max(m_nSysmemBufferEndBytes, m_nLockOffset + nWrittenSize);
    }
    return;
  }

  if (m_bMapped) {
    Context()->Unmap(m_pBuffer, 0);
    m_bMapped = false;
    return;
  }

  if (m_bLockReadOnly || nWrittenSize <= 0 || !m_pBuffer) return;

  nWrittenSize = min(nWrittenSize, m_nLockSize);
  D3D11_BOX box = {static_cast<UINT>(m_nLockOffset), 0, 0,
                   static_cast<UINT>(m_nLockOffset + nWrittenSize), 1, 1};
  Context()->UpdateSubresource(m_pBuffer, 0, &box, m_pLockMemory, 0, 0);
  m_nWrittenBytes = max(m_nWrittenBytes, m_nLockOffset + nWrittenSize);
}

void CBufferDx11Base::HandleLateCreation() {
  if (!m_pSysmemBuffer) return;

  if (!m_pBuffer && !Create()) return;

  const int nStart = m_nSysmemBufferStartBytes;
  const int nBytes = m_nSysmemBufferEndBytes - nStart;

  if (nBytes > 0) {
    if (m_bDynamic) {
      D3D11_MAPPED_SUBRESOURCE mapped;
      const HRESULT hr{Context()->Map(m_pBuffer, 0,
                                      m_bLateCreateShouldDiscard
                                          ? D3D11_MAP_WRITE_DISCARD
                                          : D3D11_MAP_WRITE_NO_OVERWRITE,
                                      0, &mapped)};
      if (FAILED(hr)) {
        Warning(__FUNCTION__ ": ID3D11DeviceContext::Map failed w/e %s.\n",
                s1::win::com::com_error_category().message(hr).c_str());
        AssertMsg(false, "Failed to map buffer.");
        // Retry later.
        return;
      }

      memcpy(static_cast<unsigned char *>(mapped.pData) + nStart,
             m_pSysmemBuffer + nStart, nBytes);
      Context()->Unmap(m_pBuffer, 0);
    } else {
      D3D11_BOX box = {static_cast<UINT>(nStart), 0, 0,
                       static_cast<UINT>(nStart + nBytes), 1, 1};
      Context()->UpdateSubresource(m_pBuffer, 0, &box,
                                   m_pSysmemBuffer + nStart, 0, 0);
      m_nWrittenBytes = max(m_nWrittenBytes, nStart + nBytes);
    }
  }

  m_bLateCreateShouldDiscard = false;
  MemAlloc_FreeAligned(m_pSysmemBuffer);
  m_pSysmemBuffer = nullptr;
  m_nSysmemBufferStartBytes = 0;
  m_nSysmemBufferEndBytes = 0;
}

//-----------------------------------------------------------------------------
// Vertex buffer
//-----------------------------------------------------------------------------
CVertexBuffer::CVertexBuffer(VertexFormat_t fmt, int vertexSize,
                             int vertexCount, const char *pTextureBudgetName,
                             bool dynamic)
    : CBufferDx11Base(D3D11_BIND_VERTEX_BUFFER, vertexSize * vertexCount,
                      dynamic, dynamic ? "Dynamic VB" : "Static VB"),
      m_VertexBufferFormat{fmt},
      m_Position{0},
      m_VertexCount{vertexCount},
      m_VertexSize{vertexSize} {
  (void)pTextureBudgetName;
#ifndef NDEBUG
  s_BufferCount.fetch_add(1, std::memory_order_relaxed);
#endif
}

CVertexBuffer::~CVertexBuffer() {
  Unlock(0);
#ifndef NDEBUG
  s_BufferCount.fetch_sub(1, std::memory_order_relaxed);
#endif
}

unsigned char *CVertexBuffer::Lock(int numVerts, int &baseVertexIndex) {
  baseVertexIndex = 0;

  // Ensure there is enough space in the VB for this data.
  if (numVerts > m_VertexCount) {
    Assert(0);
    return nullptr;
  }

  bool bDiscard = false;
  if (m_bDynamic) {
    // If either the user forced us to flush, or there is not enough space
    // for the vertex data, then flush the buffer contents.
    if (!m_Position || m_bFlush || !HasEnoughRoom(numVerts)) {
      m_bFlush = false;
      m_Position = 0;
      bDiscard = true;
    }
  } else {
    // Since we are a static VB, always lock the beginning of the buffer.
    m_Position = 0;
  }

  const int nLockOffset = NextLockOffset();
  unsigned char *pLockedData = LockBytes(nLockOffset, numVerts * m_VertexSize,
                                         bDiscard, false, !m_bDynamic);
  Assert(pLockedData || numVerts == 0);

  baseVertexIndex = nLockOffset / m_VertexSize;
  return pLockedData;
}

unsigned char *CVertexBuffer::Modify(bool bReadOnly, int firstVertex,
                                     int numVerts) {
  if (numVerts == 0) return nullptr;

  Assert(!m_bDynamic);
  if (firstVertex + numVerts > m_VertexCount) {
    Assert(0);
    return nullptr;
  }

  m_Position = firstVertex * m_VertexSize;
  return LockBytes(m_Position, numVerts * m_VertexSize, false, bReadOnly,
                   true);
}

void CVertexBuffer::Unlock(int numVerts) {
  if (!m_bLocked) return;

  const int nLockOffset = NextLockOffset();
  const int nBufferSize = numVerts * m_VertexSize;
  // A static VB uploads what was locked when the caller doesn't say how much
  // was written (Modify).
  UnlockBytes(m_bDynamic ? nBufferSize : max(nBufferSize, m_nLockSize));

  m_Position = nLockOffset + nBufferSize;
}

//-----------------------------------------------------------------------------
// Index buffer
//-----------------------------------------------------------------------------
CIndexBuffer::CIndexBuffer(int count, bool dynamic)
    // For write-combining, ensure we always have locked memory aligned to
    // 4-byte boundaries.
    : CBufferDx11Base(D3D11_BIND_INDEX_BUFFER,
                      AlignValue(count, 2) * (int)sizeof(unsigned short),
                      dynamic, dynamic ? "Dynamic IB" : "Static IB"),
      m_IndexCount{AlignValue(count, 2)},
      m_Position{0},
      m_LockedStartIndex{0},
      m_LockedNumIndices{0},
      m_nReferenceCount{0} {
#ifdef CHECK_INDICES
  m_pShadowIndices = new unsigned short[m_IndexCount];
  memset(m_pShadowIndices, 0xFF, m_IndexCount * IndexSize());
#endif
#ifndef NDEBUG
  s_BufferCount.fetch_add(1, std::memory_order_relaxed);
#endif
}

CIndexBuffer::~CIndexBuffer() {
  Unlock(0);
#ifdef CHECK_INDICES
  delete[] m_pShadowIndices;
#endif
#ifndef NDEBUG
  s_BufferCount.fetch_sub(1, std::memory_order_relaxed);
#endif
}

unsigned short *CIndexBuffer::Lock(bool bReadOnly, int numIndices,
                                   int &startIndex, int startPosition) {
  Assert(!m_bLocked);

  if (m_bDynamic) numIndices = AlignValue(numIndices, 2);

  if (numIndices > m_IndexCount) {
    Error("Too many indices for index buffer. . tell a programmer (%d>%d)\n",
          numIndices, m_IndexCount);
  }

  bool bDiscard = false;
  if (m_bDynamic) {
    if (!m_Position || m_bFlush || !HasEnoughRoom(numIndices)) {
      m_bFlush = false;
      m_Position = 0;
      bDiscard = true;
    }
  }

  int position = m_Position;
  if (startPosition >= 0) position = startPosition;

  m_LockedStartIndex = position;
  m_LockedNumIndices = numIndices;

  unsigned short *pLockedData = reinterpret_cast<unsigned short *>(
      LockBytes(position * IndexSize(), numIndices * IndexSize(), bDiscard,
                bReadOnly, !m_bDynamic));
  Assert(pLockedData || numIndices == 0);

  startIndex = position;
  return pLockedData;
}

void CIndexBuffer::Unlock(int numIndices) {
  if (!m_bLocked) return;

  Assert((m_Position + numIndices) <= m_IndexCount);

  // Static buffers write what was locked (D3D9 callers typically pass 0).
  const int nWritten =
      m_bDynamic ? numIndices : max(numIndices, m_LockedNumIndices);
  UnlockBytes(nWritten * IndexSize());

  m_Position += numIndices;
  m_LockedStartIndex = 0;
  m_LockedNumIndices = 0;
}

}  // namespace s1::shaderapidx11
