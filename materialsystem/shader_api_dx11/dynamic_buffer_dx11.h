// Copyright Valve Corporation, All rights reserved.
//
// D3D11 vertex / index buffers used by the mesh code.  Port of
// shaderapidx9/dynamicvb.h + dynamicib.h with the same interface:
//
// * Dynamic buffers are D3D11_USAGE_DYNAMIC and are locked with
//   D3D11_MAP_WRITE_NO_OVERWRITE (append) or D3D11_MAP_WRITE_DISCARD (wrap /
//   flush), exactly like D3DLOCK_NOOVERWRITE / D3DLOCK_DISCARD.
// * Static buffers are D3D11_USAGE_DEFAULT.  They keep a system memory copy
//   (D3DPOOL_MANAGED style): a lock returns it, unlock uploads the locked
//   range with UpdateSubresource.  The copy keeps the previous contents of a
//   static buffer when it is locked again, like D3D9, and restores the
//   buffer after the device is recreated (device removed, adapter change).
// * Dynamic buffers are recreated empty after device recreation, like D3D9
//   default pool buffers after a reset.  While the device is removed their
//   locks return scratch memory: writes are dropped.
// * Off the render thread (queued material system) data goes to system
//   memory and is uploaded in HandleLateCreation, like D3D9.

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_DYNAMIC_BUFFER_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_DYNAMIC_BUFFER_DX11_H_

#define NOMINMAX
#include <d3d11_4.h>
#include <atomic>
#include <cstddef>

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
  // used for dynamic buffers only.  bReadback is unused: static buffers keep
  // a system memory copy with the previous contents.
  unsigned char *LockBytes(int nOffset, int nSize, bool bDiscard,
                           bool bReadOnly, bool bReadback);
  // Ends a lock.  nWrittenSize bytes from the lock start are uploaded for
  // static buffers.
  void UnlockBytes(int nWrittenSize);

  // Device recreation.  Release drops the D3D buffers of every live buffer,
  // Restore recreates static buffers from their system memory copies (dynamic
  // ones are created again on their next lock).  Render thread, no buffer
  // locked.  |count| / |bytes| are the restored static buffers.
  static void ReleaseAllDeviceBuffers();
  static void RestoreAllDeviceBuffers(int &count, size_t &bytes);

 protected:
  bool Create();
  // Static buffers: uploads [nOffset, nOffset + nSize) of the system memory
  // copy when the D3D buffer exists (or can be created).
  void UploadStaticRange(int nOffset, int nSize);

  s1::win::com::com_ptr<ID3D11Buffer> m_pBuffer;
  D3D11_BIND_FLAG m_BindFlag;
  int m_nBufferSize;

  // System memory data written off the render thread.
  unsigned char *m_pSysmemBuffer;
  int m_nSysmemBufferStartBytes;
  int m_nSysmemBufferEndBytes;

  // Static buffers: system memory copy of the whole buffer, locks return it.
  unsigned char *m_pShadow;
  // Dynamic buffers: lock target while the device is removed (writes are
  // dropped).
  unsigned char *m_pLockMemory;
  int m_nLockMemorySize;
  int m_nLockOffset;
  int m_nLockSize;
  // Highest written byte of a static buffer.
  int m_nWrittenBytes;

  const char *m_pDebugName;

  // Live buffers, for device recreation.
  CBufferDx11Base *m_pPrevBuffer;
  CBufferDx11Base *m_pNextBuffer;

  bool m_bDynamic : 1;
  bool m_bLocked : 1;
  bool m_bMapped : 1;
  bool m_bFlush : 1;
  bool m_bLockReadOnly : 1;
  bool m_bLateCreateShouldDiscard : 1;
  // Lock went to m_pLockMemory (device removed), nothing to unmap / upload.
  bool m_bLockScratch : 1;

 private:
  void Link();
  void Unlink();
};

// dimhotepus: Dynamic meshes write vertex numbers counted from the start of
// the dynamic buffer into 16-bit indices and draw with base vertex 0
// (CDynamicMeshDx11::Draw).  The buffer holds more than 65535 small vertices
// (DYNAMIC_VERTEX_BUFFER_MEMORY / 24 bytes = 131072), and a lock ending past
// vertex 65535 wrapped them (CheckIndices "invalid index", 65536 below its
// range): those draws read the wrong vertices.  At most 65535 vertices, so
// the last index is 65534 (0xFFFF cuts strips in D3D11).
constexpr int kMaxDynamicIndexedVertices = 65535;
static_assert(kMaxDynamicIndexedVertices - 1 < 0xFFFF,
              "The last index of a dynamic draw must fit 16 bits and not be "
              "0xFFFF (strip cut).");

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
    const int nNextOffset = NextLockOffset();
    if (nNextOffset + numVertices * m_VertexSize > m_nBufferSize) return false;

    // dimhotepus: Dynamic: the lock's indices must fit 16 bits too, see
    // kMaxDynamicIndexedVertices.  Lock discards (starts at 0) when not.
    return !m_bDynamic ||
           nNextOffset / m_VertexSize + numVertices <= kMaxDynamicIndexedVertices;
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
    const int nNextOffset = NextLockOffset();
    const int nVertices = (m_nBufferSize - nNextOffset) / m_VertexSize;
    if (!m_bDynamic) return nVertices;

    // dimhotepus: And the 16-bit index limit, see HasEnoughRoom.
    const int nIndexable =
        kMaxDynamicIndexedVertices - nNextOffset / m_VertexSize;
    return nIndexable < nVertices ? (nIndexable > 0 ? nIndexable : 0)
                                  : nVertices;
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
