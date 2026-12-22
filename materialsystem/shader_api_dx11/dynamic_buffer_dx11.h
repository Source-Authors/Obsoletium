// Copyright Valve Corporation, All rights reserved.
//
// D3D11 vertex / index buffers used by the mesh code.  Port of
// shaderapidx9/dynamicvb.h + dynamicib.h with the same interface:
//
// * Dynamic buffers are D3D11_USAGE_DYNAMIC and are locked with
//   D3D11_MAP_WRITE_NO_OVERWRITE (append) or D3D11_MAP_WRITE_DISCARD (wrap /
//   flush), exactly like D3DLOCK_NOOVERWRITE / D3DLOCK_DISCARD.
// * Static buffers are D3D11_USAGE_DEFAULT.  A lock returns CPU memory which
//   is uploaded with UpdateSubresource on unlock.  D3D9 keeps the previous
//   contents of a static buffer when it is locked again, so a lock over data
//   that was already written reads it back first (static buffers are
//   normally written once, so that is rare).
// * Off the render thread (queued material system) data goes to system
//   memory and is uploaded in HandleLateCreation, like D3D9.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_DYNAMIC_BUFFER_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_DYNAMIC_BUFFER_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>
#include <atomic>

#include "windows/com_ptr.h"
#include "materialsystem/imaterialsystem.h"
#include "materialsystem/imesh.h"

// Index range checks in debug builds (shadow copy of index data).
#if !defined(NDEBUG) && !defined(CHECK_INDICES)
#define CHECK_INDICES
#endif

namespace s1::shaderapidx11 {

// Common part of vertex and index buffers.
class CBufferDx11Base {
 public:
  // bCreateNow = false creates the D3D buffer on first lock.
  CBufferDx11Base(D3D11_BIND_FLAG bind, int nBufferSize, bool bDynamic,
                  const char *pDebugName, bool bCreateNow = true);
  ~CBufferDx11Base();

  ID3D11Buffer *GetInterface() const {
    // If this buffer still has system memory data, late creation didn't
    // happen.  Best case we render the wrong image.
    Assert(!m_pSysmemBuffer);
    return m_pBuffer.GetInterfacePtr();
  }

  bool IsDynamic() const { return m_bDynamic; }
  bool IsExternal() const { return false; }
  int BufferSize() const { return m_nBufferSize; }

  // Use at beginning of frame to force a flush of VB contents on first draw.
  void FlushAtFrameStart() { m_bFlush = true; }

  // Uploads data written while off the render thread.
  void HandleLateCreation();

  bool IsLocked() const { return m_bLocked; }


  // Locks [nOffset, nOffset + nSize) for writing (or reading).  bDiscard is
  // used for dynamic buffers only.
  unsigned char *LockBytes(int nOffset, int nSize, bool bDiscard,
                           bool bReadOnly, bool bReadback);
  // Ends a lock.  nWrittenSize bytes from the lock start are uploaded for
  // static buffers.
  void UnlockBytes(int nWrittenSize);

 protected:
  bool Create();

  s1::win::com::com_ptr<ID3D11Buffer> m_pBuffer;
  D3D11_BIND_FLAG m_BindFlag;
  int m_nBufferSize;

  // System memory data written off the render thread.
  unsigned char *m_pSysmemBuffer;
  int m_nSysmemBufferStartBytes;
  int m_nSysmemBufferEndBytes;

  // Static buffer lock.
  unsigned char *m_pLockMemory;
  int m_nLockMemorySize;
  int m_nLockOffset;
  int m_nLockSize;
  // Highest written byte of a static buffer.
  int m_nWrittenBytes;

  const char *m_pDebugName;

  bool m_bDynamic : 1;
  bool m_bLocked : 1;
  bool m_bMapped : 1;
  bool m_bFlush : 1;
  bool m_bLockReadOnly : 1;
  bool m_bLateCreateShouldDiscard : 1;
};

class CVertexBuffer final : public CBufferDx11Base {
 public:
  CVertexBuffer(VertexFormat_t fmt, int vertexSize, int vertexCount,
                const char *pTextureBudgetName, bool dynamic = false);
  ~CVertexBuffer();

  // lock, unlock
  unsigned char *Lock(int numVerts, int &baseVertexIndex);
  unsigned char *Modify(bool bReadOnly, int firstVertex, int numVerts);
  void Unlock(int numVerts);

  int VertexSize() const { return m_VertexSize; }
  int VertexCount() const { return m_VertexCount; }

  static int BufferCount() {
#ifndef NDEBUG
    return s_BufferCount.load(std::memory_order_relaxed);
#else
    return 0;
#endif
  }

  unsigned int UID() const { return 0; }
  void HandlePerFrameTextureStats(int) {}

  // Do we have enough room without discarding?
  bool HasEnoughRoom(int numVertices) const {
    return (NextLockOffset() + (numVertices * m_VertexSize)) <= m_nBufferSize;
  }

  // Allows one dynamic vb to be shared for multiple formats.
  void ChangeConfiguration(int vertexSize, int) {
    Assert(m_bDynamic && !m_bLocked && vertexSize);
    m_VertexSize = vertexSize;
    m_VertexCount = m_nBufferSize / vertexSize;
  }

  // Compute the next offset for the next lock.
  int NextLockOffset() const {
    int nNextOffset = (m_Position + m_VertexSize - 1) / m_VertexSize;
    return nNextOffset * m_VertexSize;
  }

  int AllocationSize() const { return m_VertexCount * m_VertexSize; }

  int NumVerticesUntilFlush() const {
    return (m_nBufferSize - NextLockOffset()) / m_VertexSize;
  }

  VertexFormat_t GetFormat() const { return m_VertexBufferFormat; }

 private:
  VertexFormat_t m_VertexBufferFormat;
  int m_Position;
  int m_VertexCount;
  int m_VertexSize;

#ifndef NDEBUG
  static std::atomic_int s_BufferCount;
#endif
};

class CIndexBuffer final : public CBufferDx11Base {
 public:
  CIndexBuffer(int count, bool dynamic = false);

  int AddRef() { return ++m_nReferenceCount; }
  int Release() {
    const int retVal = --m_nReferenceCount;
    if (retVal == 0) delete this;
    return retVal;
  }

  // lock, unlock
  unsigned short *Lock(bool bReadOnly, int numIndices, int &startIndex,
                       int startPosition = -1);
  void Unlock(int numIndices);

  int IndexPosition() const { return m_Position; }
  int IndexSize() const { return sizeof(unsigned short); }
  int IndexCount() const { return m_IndexCount; }

  bool HasEnoughRoom(int numIndices) const {
    return (numIndices + m_Position) <= m_IndexCount;
  }

  unsigned int UID() const { return 0; }
  void HandlePerFrameTextureStats(int) {}

  static int BufferCount() {
#ifndef NDEBUG
    return s_BufferCount.load(std::memory_order_relaxed);
#else
    return 0;
#endif
  }

  int AllocationSize() const { return m_IndexCount * IndexSize(); }
  int AllocationCount() const { return m_IndexCount; }

#ifdef CHECK_INDICES
  void UpdateShadowIndices(unsigned short *pData) {
    Assert(m_LockedStartIndex + m_LockedNumIndices <= m_IndexCount);
    memcpy(m_pShadowIndices + m_LockedStartIndex, pData,
           m_LockedNumIndices * IndexSize());
  }

  unsigned short GetShadowIndex(int i) const {
    Assert(i >= 0 && i < m_IndexCount);
    return m_pShadowIndices[i];
  }
#endif

 private:
  ~CIndexBuffer();

  int m_IndexCount;
  int m_Position;
  int m_LockedStartIndex;
  int m_LockedNumIndices;
  int m_nReferenceCount;

#ifdef CHECK_INDICES
  unsigned short *m_pShadowIndices;
#endif

#ifndef NDEBUG
  static std::atomic_int s_BufferCount;
#endif
};

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_DYNAMIC_BUFFER_DX11_H_
