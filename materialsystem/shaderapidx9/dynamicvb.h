//========= Copyright Valve Corporation, All rights reserved. ============//
//
// D. Sim Dietrich Jr.
// sim.dietrich@nvidia.com

#ifndef DYNAMICVB_H
#define DYNAMICVB_H

#ifdef _WIN32
#pragma once
#endif

#include "locald3dtypes.h"
#include "recording.h"
#include "shaderapidx8_global.h"
#include "shaderapidx8.h"
#include "imeshdx8.h"
#include "materialsystem/ivballoctracker.h"
#include "gpubufferallocator.h"

#include "tier1/memstack.h"
#include "tier1/utllinkedlist.h"
#include "tier0/dbg.h"

#include "windows/com_error_category.h"

// Helper function to unbind an vertex buffer
void Unbind( IDirect3DVertexBuffer9 *pVertexBuffer );


// dimhotepus: Dynamic meshes write vertex numbers counted from the start of
// the dynamic buffer into 16-bit indices and draw with base vertex 0
// (CDynamicMeshDX8::Draw).  The buffer holds more than 65535 small vertices
// (DYNAMIC_VERTEX_BUFFER_MEMORY / 24 bytes = 131072), and a lock ending past
// vertex 65535 wrapped them (CheckIndices "invalid index", 65536 below its
// range): those draws read the wrong vertices.  At most 65535 vertices, so
// the last index is 65534: the same limit as D3D11, where 0xFFFF cuts strips.
constexpr int kMaxDynamicIndexedVertices = 65535;
static_assert( kMaxDynamicIndexedVertices - 1 < 0xFFFF,
	"The last index of a dynamic draw must fit 16 bits and not be 0xFFFF." );

// dimhotepus: Static buffers keep their contents in system memory (m_pShadow):
// locks write there and unlock uploads the written range.  This replaces the
// late creation system memory buffer for them and lets a real GPU reset (TDR)
// recreate them, see IDeviceResetBuffer.
class CVertexBuffer final : public IDeviceResetBuffer
{
public:
	CVertexBuffer( IDirect3DDevice9Ex * pD3D, VertexFormat_t fmt, DWORD theFVF, int vertexSize,
					int theVertexCount, const char *pTextureBudgetName, bool bSoftwareVertexProcessing, bool dynamic = false );
	~CVertexBuffer();

	// dimhotepus: IDeviceResetBuffer, recreated after a GPU reset (TDR).
	void ReleaseDeviceBuffer() override;
	bool RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes ) override;
	
	IDirect3DVertexBuffer* GetInterface() const 
	{ 
		// If this buffer still exists, then Late Creation didn't happen. Best case: we'll render the wrong image. Worst case: Crash.
		Assert( !m_pSysmemBuffer );
		return m_pVB; 
	}
	
	// Use at beginning of frame to force a flush of VB contents on first draw
	void FlushAtFrameStart() { m_bFlush = true; }
	
	// lock, unlock
	unsigned char* Lock( int numVerts, int& baseVertexIndex );	
	unsigned char* Modify( bool bReadOnly, int firstVertex, int numVerts );	
	void Unlock( int numVerts );

	void HandleLateCreation( IDirect3DDevice9Ex *pD3D );

	// Vertex size
	int VertexSize() const { return m_VertexSize; }

	// Vertex count
	int VertexCount() const { return m_VertexCount; }

	static int BufferCount()
	{
#ifndef NDEBUG
		return s_BufferCount.load(std::memory_order_relaxed);
#else
		return 0;
#endif
	}

	// UID
	unsigned int UID() const 
	{ 
#ifdef RECORDING
		return m_UID; 
#else
		return 0;
#endif
	}

	void HandlePerFrameTextureStats( int frame )
	{
#ifdef VPROF_ENABLED
		if ( m_Frame != frame && !m_bDynamic )
		{
			m_Frame = frame;
			m_pFrameCounter += m_nBufferSize;
		}
#endif
	}
	
	// Do we have enough room without discarding?
	bool HasEnoughRoom( int numVertices ) const;

	// Is this dynamic?
	bool IsDynamic() const { return m_bDynamic; }
	bool IsExternal() const { return m_bExternalMemory; }

	// Block until this part of the vertex buffer is free
	void BlockUntilUnused( int nBufferSize );

	// used to alter the characteristics after creation
	// allows one dynamic vb to be shared for multiple formats
	void ChangeConfiguration( int vertexSize, int totalSize ) 
	{
		Assert( m_bDynamic && !m_bLocked && vertexSize );
		m_VertexSize = vertexSize;
		m_VertexCount = m_nBufferSize / vertexSize;
	}

	// Compute the next offset for the next lock
	int NextLockOffset( ) const;

	// Returns the allocated size
	int AllocationSize() const;

	// Returns the number of vertices we have enough room for
	int NumVerticesUntilFlush() const
	{
		const int nNextOffset = NextLockOffset();
		const int nVertices = ( m_nBufferSize - nNextOffset ) / m_VertexSize;
		if ( !m_bDynamic )
			return nVertices;

		// dimhotepus: And the 16-bit index limit, see HasEnoughRoom.
		const int nIndexable = kMaxDynamicIndexedVertices - nNextOffset / m_VertexSize;
		return nIndexable < nVertices ? ( nIndexable > 0 ? nIndexable : 0 ) : nVertices;
	}

private:
	void Create( IDirect3DDevice9Ex *pD3D );

	// dimhotepus: Static buffer contents, see m_pShadow.
	void MarkShadowDirty( int nStartBytes, int nEndBytes );
	bool UploadShadowDirty();
	bool HasShadowDirty() const { return m_nShadowDirtyEnd > m_nShadowDirtyStart; }

	inline void ReallyUnlock( [[maybe_unused]] int unlockBytes )
	{
#if DX_TO_GL_ABSTRACTION
		// Knowing how much data was actually written is critical for performance under OpenGL.
		m_pVB->UnlockActualSize( unlockBytes );
#else
		const HRESULT hr = m_pVB->Unlock();
		if (FAILED(hr))
		{
			Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Unlock() failed w/e %s.\n",
				s1::win::com::com_error_category().message(hr).c_str() );
		}
#endif
	}

	enum LOCK_FLAGS
	{
		LOCKFLAGS_FLUSH  = D3DLOCK_NOSYSLOCK | D3DLOCK_DISCARD,
		LOCKFLAGS_APPEND = D3DLOCK_NOSYSLOCK | D3DLOCK_NOOVERWRITE
	};

	s1::win::com::com_ptr<IDirect3DVertexBuffer9> m_pVB;

	VertexFormat_t	m_VertexBufferFormat;		// yes, Vertex, only used for allocation tracking
	int				m_nBufferSize;
	int				m_Position;
	int				m_VertexCount;
	int				m_VertexSize;
	DWORD			m_TheFVF;
	byte			*m_pSysmemBuffer;
	int				m_nSysmemBufferStartBytes;

	// dimhotepus: Static buffers only.  Contents in system memory, the range
	// not uploaded to m_pVB yet and the range of the current lock.
	byte			*m_pShadow;
	int				m_nShadowDirtyStart;
	int				m_nShadowDirtyEnd;
	int				m_nShadowLockStart;
	int				m_nShadowLockEnd;
	bool			m_bShadowLockReadOnly;
	// dimhotepus: Guards the shadow state above and the D3D buffer of a static
	// buffer: locks run on any thread, draws (late creation) and GPU reset on
	// the render thread.  Never held between Lock and Unlock.
	CThreadFastMutex	m_ShadowMutex;

	uint			m_nLockCount;
	unsigned char	m_bDynamic : 1;
	unsigned char	m_bFlush : 1;
	unsigned char	m_bExternalMemory : 1;
	unsigned char	m_bSoftwareVertexProcessing : 1;
	unsigned char	m_bLateCreateShouldDiscard : 1;
	// dimhotepus: Not a bit field.  A static buffer is locked on any thread
	// (under m_ShadowMutex) while the render thread reads the bits above
	// unlocked (IsDynamic, ...): writing a bit field rewrites the bits next to
	// it, a data race (ARM included).
	bool			m_bLocked;

#ifdef VPROF_ENABLED
	int				m_Frame;
	uintp				*m_pFrameCounter;
	uintp				*m_pGlobalCounter;
#endif

#ifndef NDEBUG
	static std::atomic_int		s_BufferCount;
#endif

#ifdef RECORDING
	unsigned int	m_UID;
#endif
};

// constructor, destructor

inline CVertexBuffer::CVertexBuffer(IDirect3DDevice9Ex * pD3D, VertexFormat_t fmt, DWORD theFVF, 
	int vertexSize, int vertexCount, const char *pTextureBudgetName,
	bool bSoftwareVertexProcessing, bool dynamic ) :
		m_VertexBufferFormat( fmt ),
		m_nBufferSize(vertexSize * vertexCount),
		m_Position(0),
		m_VertexCount(vertexCount),
		m_VertexSize(vertexSize), 
		m_TheFVF( theFVF ),
		m_bDynamic(dynamic),
		m_bFlush(true),
		m_bExternalMemory( false ),
		m_bSoftwareVertexProcessing( bSoftwareVertexProcessing ),
		m_bLateCreateShouldDiscard( false ),
		m_bLocked(false)
#ifdef VPROF_ENABLED
		, m_Frame( -1 )
		, m_pFrameCounter( nullptr )
#endif
{
	MEM_ALLOC_CREDIT_( pTextureBudgetName );
	
	m_nSysmemBufferStartBytes = 0;
	m_nLockCount = 0;

	m_pShadow = nullptr;
	m_nShadowDirtyStart = 0;
	m_nShadowDirtyEnd = 0;
	m_nShadowLockStart = 0;
	m_nShadowLockEnd = 0;
	m_bShadowLockReadOnly = false;

#ifdef RECORDING
	// assign a UID
	static unsigned int uid = 0;
	m_UID = uid++;
#endif

#ifndef NDEBUG
	s_BufferCount.fetch_add(1, std::memory_order_relaxed);
#endif

#ifdef VPROF_ENABLED
	if ( !m_bDynamic )
	{
		char name[256];
		V_strcpy_safe( name, "TexGroup_global_" );
		V_strcat_safe( name, pTextureBudgetName, sizeof(name) );
		m_pGlobalCounter = g_VProfCurrentProfile.FindOrCreateCounter( name, COUNTER_GROUP_TEXTURE_GLOBAL );

		V_strcpy_safe( name, "TexGroup_frame_" );
		V_strcat_safe( name, pTextureBudgetName, sizeof(name) );
		m_pFrameCounter = g_VProfCurrentProfile.FindOrCreateCounter( name, COUNTER_GROUP_TEXTURE_PER_FRAME );
	}
	else
	{
		m_pGlobalCounter = g_VProfCurrentProfile.FindOrCreateCounter( "TexGroup_global_" TEXTURE_GROUP_DYNAMIC_VERTEX_BUFFER, COUNTER_GROUP_TEXTURE_GLOBAL );
	}
#endif

	if ( !m_bDynamic )
	{
		// dimhotepus: Static buffer: contents live in the shadow, the D3D buffer
		// is created now or on the first draw (late creation) and on GPU reset.
		m_pShadow = ( byte * )MemAlloc_AllocAligned( m_nBufferSize, 16 );
		memset( m_pShadow, 0, m_nBufferSize );
		m_pSysmemBuffer = NULL;

		// dimhotepus: Not on an unusable device (GPU reset, lost): the first draw
		// after recovery (late creation) or the reset restore creates it.
		if ( g_pShaderUtil->IsRenderThreadSafe() && !g_pShaderDeviceDx8->IsDeviceUnusable() )
		{
			Create( pD3D );
		}

		RegisterDeviceResetBuffer( this );
	}
	else if ( !g_pShaderUtil->IsRenderThreadSafe() )
	{
		m_pSysmemBuffer = ( byte * )MemAlloc_AllocAligned( m_nBufferSize, 16 );
		m_nSysmemBufferStartBytes = 0;
	}
	else
	{
		m_pSysmemBuffer = NULL;
		Create( pD3D );
	}

#ifdef VPROF_ENABLED
	if ( !m_bDynamic )
	{
		Assert( m_pGlobalCounter );
		*m_pGlobalCounter += m_nBufferSize;
	}
#endif
}


void CVertexBuffer::Create( IDirect3DDevice9Ex *pD3D )
{
	D3DVERTEXBUFFER_DESC desc;
	BitwiseClear( desc );

	desc.Format = D3DFMT_VERTEXDATA;
	desc.Type = D3DRTYPE_VERTEXBUFFER;
	desc.Usage = D3DUSAGE_WRITEONLY;

	if ( m_bDynamic )
	{
		desc.Usage |= D3DUSAGE_DYNAMIC;
		// Dynamic meshes should never be compressed (slows down writing to them)
		Assert( CompressionType( m_TheFVF ) == VERTEX_COMPRESSION_NONE );
	}
	if ( m_bSoftwareVertexProcessing )
	{
		desc.Usage |= D3DUSAGE_SOFTWAREPROCESSING;
	}

#if defined(IS_WINDOWS_PC) && defined(SHADERAPIDX9)
	desc.Pool = D3DPOOL_DEFAULT;
#else
	desc.Pool = m_bDynamic ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED;
#endif

	desc.Size = m_nBufferSize;
	desc.FVF = m_TheFVF;

	RECORD_COMMAND( DX8_CREATE_VERTEX_BUFFER, 6 );
	RECORD_INT( m_UID );
	RECORD_INT( m_nBufferSize );
	RECORD_INT( desc.Usage );
	RECORD_INT( desc.FVF );
	RECORD_INT( desc.Pool );
	RECORD_INT( m_bDynamic );

	HRESULT hr = pD3D->CreateVertexBuffer(
		m_nBufferSize,
		desc.Usage,
		desc.FVF,
		desc.Pool,
		&m_pVB,
		nullptr );
	if ( FAILED( hr ) )
	{
		Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreateVertexBuffer(length = %u, usage = 0x%x, format = 0x%x, pool = 0x%x) failed w/e %s. Retrying...\n",
			m_nBufferSize,
			desc.Usage,
			desc.Format,
			desc.Pool,
			s1::win::com::com_error_category().message(hr).c_str() );
	
		if ( hr == D3DERR_OUTOFVIDEOMEMORY || hr == E_OUTOFMEMORY )
		{
			// Don't have the memory for this.  Try flushing all managed resources out of vid mem and try again.
			// FIXME: need to record this
			hr = pD3D->EvictManagedResources();
			if ( FAILED( hr ) )
			{
				Warning( __FUNCTION__ ": IDirect3DDevice9Ex::EvictManagedResources() failed w/e %s.\n",
					s1::win::com::com_error_category().message(hr).c_str() );
			}

			hr = pD3D->CreateVertexBuffer(
				m_nBufferSize,
				desc.Usage,
				desc.FVF,
				desc.Pool,
				&m_pVB,
				NULL );
			if ( FAILED( hr ) )
			{
				Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreateVertexBuffer(length = %u, usage = 0x%x, format = 0x%x, pool = 0x%x) failed w/e %s. Skipping.\n",
					m_nBufferSize,
					desc.Usage,
					desc.Format,
					desc.Pool,
					s1::win::com::com_error_category().message(hr).c_str() );
			}
		}
	}
	
	Assert( m_pVB );

#ifdef MEASURE_DRIVER_ALLOCATIONS
	int nMemUsed = 1024;
	VPROF_INCREMENT_GROUP_COUNTER( "vb count", COUNTER_GROUP_NO_RESET, 1 );
	VPROF_INCREMENT_GROUP_COUNTER( "vb driver mem", COUNTER_GROUP_NO_RESET, nMemUsed );
	VPROF_INCREMENT_GROUP_COUNTER( "total driver mem", COUNTER_GROUP_NO_RESET, nMemUsed );
#endif

#if !defined(NDEBUG)
	if ( m_pVB && !m_pSysmemBuffer )
	{
		D3DVERTEXBUFFER_DESC actual_desc;
		hr = m_pVB->GetDesc( &actual_desc );
		if ( SUCCEEDED( hr ) )
		{
			Assert( memcmp( &actual_desc, &desc, sizeof( desc ) ) == 0 );
		}
		else
		{
			Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::GetDesc() failed w/e %s.\n",
				s1::win::com::com_error_category().message(hr).c_str() );
		}
	}
#endif

	// Track VB allocations
	g_VBAllocTracker->CountVB( m_pVB, m_bDynamic, m_nBufferSize, m_VertexSize, m_VertexBufferFormat );
}


inline CVertexBuffer::~CVertexBuffer()
{
	// dimhotepus: No GPU reset restore of a dying buffer.
	if ( m_pShadow )
	{
		UnregisterDeviceResetBuffer( this );
	}

	// Track VB allocations (even if pooled)
	if ( m_pVB )
	{
		g_VBAllocTracker->UnCountVB( m_pVB );
	}

	if ( !m_bExternalMemory )
	{
#ifdef MEASURE_DRIVER_ALLOCATIONS
		int nMemUsed = 1024;
		VPROF_INCREMENT_GROUP_COUNTER( "vb count", COUNTER_GROUP_NO_RESET, -1 );
		VPROF_INCREMENT_GROUP_COUNTER( "vb driver mem", COUNTER_GROUP_NO_RESET, -nMemUsed );
		VPROF_INCREMENT_GROUP_COUNTER( "total driver mem", COUNTER_GROUP_NO_RESET, -nMemUsed );
#endif

#ifdef VPROF_ENABLED
		if ( !m_bDynamic )
		{
			Assert( m_pGlobalCounter );
			*m_pGlobalCounter -= m_nBufferSize;
		}
#endif

#ifndef NDEBUG
		s_BufferCount.fetch_sub(1, std::memory_order_relaxed);
#endif
	}

	Unlock( 0 );

	if ( m_pSysmemBuffer )
	{
		MemAlloc_FreeAligned( m_pSysmemBuffer );
		m_pSysmemBuffer = NULL;
	}

	// dimhotepus: Static buffer shadow for GPU reset (TDR) recovery.
	if ( m_pShadow )
	{
		MemAlloc_FreeAligned( m_pShadow );
		m_pShadow = nullptr;
	}

	if ( m_pVB )
	{
		RECORD_COMMAND( DX8_DESTROY_VERTEX_BUFFER, 1 );
		RECORD_INT( m_UID );

		m_pVB.Release();
	}
}

//-----------------------------------------------------------------------------
// Compute the next offset for the next lock
//-----------------------------------------------------------------------------
inline int CVertexBuffer::NextLockOffset( ) const
{
	int nNextOffset = ( m_Position + m_VertexSize - 1 ) / m_VertexSize;
	nNextOffset *= m_VertexSize;
	return nNextOffset;
}


//-----------------------------------------------------------------------------
// Do we have enough room without discarding?
//-----------------------------------------------------------------------------
inline bool CVertexBuffer::HasEnoughRoom( int numVertices ) const
{
	const int nNextOffset = NextLockOffset();
	if ( nNextOffset + numVertices * m_VertexSize > m_nBufferSize )
		return false;

	// dimhotepus: Dynamic: the lock's indices must fit 16 bits too, see
	// kMaxDynamicIndexedVertices.  Lock discards (starts at 0) when not.
	return !m_bDynamic ||
		nNextOffset / m_VertexSize + numVertices <= kMaxDynamicIndexedVertices;
}

//-----------------------------------------------------------------------------
// Block until this part of the index buffer is free
//-----------------------------------------------------------------------------
inline void CVertexBuffer::BlockUntilUnused( int nBufferSize )
{
	Assert( nBufferSize <= m_nBufferSize );
}


//-----------------------------------------------------------------------------
// lock, unlock
//-----------------------------------------------------------------------------
inline unsigned char* CVertexBuffer::Lock( int numVerts, int& baseVertexIndex )
{
	m_nLockCount = numVerts;

	unsigned char* pLockedData = 0;
	baseVertexIndex = 0;
	int nBufferSize = numVerts * m_VertexSize;

	// Ensure there is enough space in the VB for this data
	if ( numVerts > m_VertexCount ) 
	{ 
		Assert( 0 );
		return 0; 
	}

	// dimhotepus: Static buffer: always lock the beginning of the shadow, unlock
	// uploads it.  Works from any thread, the upload waits for a render thread.
	if ( m_pShadow )
	{
		AUTO_LOCK( m_ShadowMutex );

		RECORD_COMMAND( DX8_LOCK_VERTEX_BUFFER, 4 );
		RECORD_INT( m_UID );
		RECORD_INT( 0 );
		RECORD_INT( nBufferSize );
		RECORD_INT( D3DLOCK_NOSYSLOCK );

		m_Position = 0;
		m_nShadowLockStart = 0;
		m_nShadowLockEnd = nBufferSize;
		m_bShadowLockReadOnly = false;
		m_bLocked = true;

		baseVertexIndex = 0;
		return m_pShadow;
	}
	
	if ( !m_pVB && !m_pSysmemBuffer )
		return 0;

	DWORD dwFlags;
	if ( m_bDynamic )
	{
		dwFlags = LOCKFLAGS_APPEND;

		// If either the user forced us to flush,
		// or there is not enough space for the vertex data,
		// then flush the buffer contents
		if ( !m_Position || m_bFlush || !HasEnoughRoom(numVerts) )
		{
			if ( m_pSysmemBuffer || !g_pShaderUtil->IsRenderThreadSafe() )
				m_bLateCreateShouldDiscard = true;
			m_bFlush = false;
			m_Position = 0;
			
			dwFlags = LOCKFLAGS_FLUSH;
		}
	}
	else
	{
		// Since we are a static VB, always lock the beginning of the buffer.
		dwFlags = D3DLOCK_NOSYSLOCK;
		m_Position = 0;
	}

	int nLockOffset = NextLockOffset( );
	RECORD_COMMAND( DX8_LOCK_VERTEX_BUFFER, 4 );
	RECORD_INT( m_UID );
	RECORD_INT( nLockOffset );
	RECORD_INT( nBufferSize );
	RECORD_INT( dwFlags );

	// If the caller isn't in the thread that owns the render lock, need to return a system memory pointer--cannot talk to GL from 
	// the non-current thread. 
	if ( !m_pSysmemBuffer && !g_pShaderUtil->IsRenderThreadSafe() )
	{
		m_pSysmemBuffer = ( byte * )MemAlloc_AllocAligned( m_nBufferSize, 16 );
		m_nSysmemBufferStartBytes = nLockOffset;
		Assert( ( m_nSysmemBufferStartBytes % m_VertexSize ) == 0 );
	}

	if ( m_pSysmemBuffer != NULL )
	{
		// Ensure that we're never moving backwards in a buffer--this code would need to be rewritten if so. 
		// We theorize this can happen if you hit the end of a buffer and then wrap before drawing--but
		// this would probably break in other places as well.
		Assert( nLockOffset >= m_nSysmemBufferStartBytes );
		pLockedData = m_pSysmemBuffer + nLockOffset;
	}
	else
	{
		const HRESULT hr = m_pVB->Lock(
			nLockOffset,
			nBufferSize, 
			reinterpret_cast< void** >( &pLockedData ),
			dwFlags );
		if (FAILED(hr))
		{
			Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
				nLockOffset,
				nBufferSize,
				dwFlags,
				s1::win::com::com_error_category().message(hr).c_str() );
		}
	}

	Assert( pLockedData != 0 );
	m_bLocked = true;

	baseVertexIndex = nLockOffset / m_VertexSize;
	return pLockedData;
}

inline unsigned char* CVertexBuffer::Modify( bool bReadOnly, int firstVertex, int numVerts )
{
	unsigned char* pLockedData = 0;
		
	// D3D still returns a pointer when you call lock with 0 verts, so just in
	// case it's actually doing something, don't even try to lock the buffer with 0 verts.
	if ( numVerts == 0 )
		return NULL;

	m_nLockCount = numVerts;

	// dimhotepus: The render thread / D3D buffer asserts moved below, to the D3D
	// path: the static buffer shadow path needs neither.
	Assert( !m_bDynamic );

	if ( firstVertex + numVerts > m_VertexCount ) 
	{ 
		Assert( 0 );
		return NULL;
	}

	// dimhotepus: Static buffer: modify the shadow (read only locks read it, no
	// read back of a write only D3D buffer), unlock uploads the range.
	if ( m_pShadow )
	{
		AUTO_LOCK( m_ShadowMutex );

		RECORD_COMMAND( DX8_LOCK_VERTEX_BUFFER, 4 );
		RECORD_INT( m_UID );
		RECORD_INT( firstVertex * m_VertexSize );
		RECORD_INT( numVerts * m_VertexSize );
		RECORD_INT( bReadOnly ? ( D3DLOCK_NOSYSLOCK | D3DLOCK_READONLY ) : D3DLOCK_NOSYSLOCK );

		m_Position = firstVertex * m_VertexSize;
		m_nShadowLockStart = m_Position;
		m_nShadowLockEnd = m_Position + numVerts * m_VertexSize;
		m_bShadowLockReadOnly = bReadOnly;
		m_bLocked = true;

		return m_pShadow + m_Position;
	}

	// If this hits, m_pSysmemBuffer logic needs to be added to this code.
	Assert( g_pShaderUtil->IsRenderThreadSafe() );
	Assert( !m_pSysmemBuffer );		// if this hits, then we need to add code to handle it

	Assert( m_pVB );

	DWORD dwFlags = D3DLOCK_NOSYSLOCK;
	if ( bReadOnly )
	{
		dwFlags |= D3DLOCK_READONLY;
	}

	RECORD_COMMAND( DX8_LOCK_VERTEX_BUFFER, 4 );
	RECORD_INT( m_UID );
	RECORD_INT( firstVertex * m_VertexSize );
	RECORD_INT( numVerts * m_VertexSize );
	RECORD_INT( dwFlags );

	// mmw: for forcing all dynamic...        LOCKFLAGS_FLUSH );
	const HRESULT hr = m_pVB->Lock(
		firstVertex * m_VertexSize, 
		numVerts * m_VertexSize, 
		reinterpret_cast< void** >( &pLockedData ), 
		dwFlags );
	if (FAILED(hr))
	{
		Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
			firstVertex * m_VertexSize,
			numVerts * m_VertexSize,
			dwFlags,
			s1::win::com::com_error_category().message(hr).c_str() );
	}
	
	m_Position = firstVertex * m_VertexSize;
	Assert( pLockedData != 0 );
	m_bLocked = true;

	return pLockedData;
}

inline void CVertexBuffer::Unlock( int numVerts )
{
	if ( !m_bLocked )
		return;

	// dimhotepus: Static buffer: upload the locked range of the shadow.  Not a
	// render thread (or no D3D buffer yet): the next draw does it (late creation).
	if ( m_pShadow )
	{
		AUTO_LOCK( m_ShadowMutex );

		RECORD_COMMAND( DX8_UNLOCK_VERTEX_BUFFER, 1 );
		RECORD_INT( m_UID );

		if ( !m_bShadowLockReadOnly )
		{
			MarkShadowDirty( m_nShadowLockStart, m_nShadowLockEnd );
			// dimhotepus: Kept dirty on an unusable device, see HandleLateCreation.
			if ( m_pVB && g_pShaderUtil->IsRenderThreadSafe() &&
				 !g_pShaderDeviceDx8->IsDeviceUnusable() )
			{
				UploadShadowDirty();
			}
		}

		m_Position = NextLockOffset() + numVerts * m_VertexSize;
		m_bShadowLockReadOnly = false;
		m_bLocked = false;
		return;
	}

	if ( !m_pVB && !m_pSysmemBuffer )
		return;

	int nLockOffset = NextLockOffset();
	int nBufferSize = numVerts * m_VertexSize;

	RECORD_COMMAND( DX8_UNLOCK_VERTEX_BUFFER, 1 );
	RECORD_INT( m_UID );

	if ( m_pSysmemBuffer != NULL )
	{
	}
	else
	{
#if DX_TO_GL_ABSTRACTION
		Assert( numVerts <= (int)m_nLockCount );
		int unlockBytes = ( m_bDynamic ? nBufferSize : ( m_nLockCount * m_VertexSize ) );
#else
		int unlockBytes = 0;
#endif

		ReallyUnlock( unlockBytes );
	}
	m_Position = nLockOffset + nBufferSize;

	m_bLocked = false;
}


inline void CVertexBuffer::HandleLateCreation( IDirect3DDevice9Ex *pD3D )
{
	// dimhotepus: Static buffer: create the D3D buffer if needed and upload what
	// was written into the shadow off the render thread.
	if ( m_pShadow )
	{
		// dimhotepus: A buffer created now on a lost / resetting device would be
		// freed again before the next ResetEx attempt: the whole shadow would be
		// uploaded every frame for nothing.  The first draw after recovery does
		// it.  Occlusion is fine (D3D9Ex resources stay valid).
		if ( g_pShaderDeviceDx8->IsDeviceUnusable() )
		{
			return;
		}

		AUTO_LOCK( m_ShadowMutex );

		if ( m_pVB && !HasShadowDirty() )
		{
			return;
		}

		if ( !m_pVB )
		{
			bool bPrior = g_VBAllocTracker->TrackMeshAllocations( "HandleLateCreation" );
			Create( pD3D );
			if ( !bPrior )
			{
				g_VBAllocTracker->TrackMeshAllocations( NULL );
			}
		}

		// A lock in progress (other thread) uploads on unlock.
		if ( m_pVB && !m_bLocked )
		{
			UploadShadowDirty();
		}
		return;
	}

	if ( !m_pSysmemBuffer )
	{
		return;
	}

	if( !m_pVB )
	{
		bool bPrior = g_VBAllocTracker->TrackMeshAllocations( "HandleLateCreation" );
		Create( pD3D );
		if ( !bPrior )
		{
			g_VBAllocTracker->TrackMeshAllocations( NULL );
		}
	}

	void* pWritePtr = NULL;
	const int dataToWriteBytes = m_bDynamic ? ( m_Position - m_nSysmemBufferStartBytes ) : ( m_nLockCount * m_VertexSize );
	DWORD dwFlags = D3DLOCK_NOSYSLOCK;
	if ( m_bDynamic )
	{
		dwFlags |= ( m_bLateCreateShouldDiscard ? D3DLOCK_DISCARD : D3DLOCK_NOOVERWRITE );
	}
	
	// Always clear this.
	m_bLateCreateShouldDiscard = false;
	
	// Don't use the Lock function, it does a bunch of stuff we don't want.
	HRESULT hr = m_pVB->Lock(
		m_nSysmemBufferStartBytes,
		dataToWriteBytes,
		&pWritePtr,
		dwFlags);
	if (FAILED(hr))
	{
		Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
			m_nSysmemBufferStartBytes,
			dataToWriteBytes,
			dwFlags,
			s1::win::com::com_error_category().message(hr).c_str() );
		AssertMsg( false, "Failed to lock vertex buffer." );

		// dimhotepus: Exit here to retry later, as pWritePtr is nullptr and we will crash.
		return;
	}

	// If this fails we're about to crash. Consider skipping the update and leaving 
	// m_pSysmemBuffer around to try again later. (For example in case of device loss)
	memcpy( pWritePtr, m_pSysmemBuffer + m_nSysmemBufferStartBytes, dataToWriteBytes );
	ReallyUnlock( dataToWriteBytes );

	MemAlloc_FreeAligned( m_pSysmemBuffer );
	m_pSysmemBuffer = NULL;
}


//-----------------------------------------------------------------------------
// dimhotepus: Static buffer shadow and GPU reset support
//-----------------------------------------------------------------------------
inline void CVertexBuffer::MarkShadowDirty( int nStartBytes, int nEndBytes )
{
	Assert( m_pShadow && nStartBytes >= 0 && nEndBytes <= m_nBufferSize );
	if ( nEndBytes <= nStartBytes )
		return;

	if ( !HasShadowDirty() )
	{
		m_nShadowDirtyStart = nStartBytes;
		m_nShadowDirtyEnd = nEndBytes;
		return;
	}

	m_nShadowDirtyStart = Min( m_nShadowDirtyStart, nStartBytes );
	m_nShadowDirtyEnd = Max( m_nShadowDirtyEnd, nEndBytes );
}

inline bool CVertexBuffer::UploadShadowDirty()
{
	Assert( m_pShadow && m_pVB );
	if ( !HasShadowDirty() )
		return true;

	const int nOffset = m_nShadowDirtyStart;
	const int nBytes = m_nShadowDirtyEnd - m_nShadowDirtyStart;

	void *pWritePtr = nullptr;
	const HRESULT hr = m_pVB->Lock( nOffset, nBytes, &pWritePtr, D3DLOCK_NOSYSLOCK );
	if ( FAILED( hr ) || !pWritePtr )
	{
		// Keep it dirty, the next draw (late creation) or GPU reset retries.
		Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
			nOffset,
			nBytes,
			D3DLOCK_NOSYSLOCK,
			s1::win::com::com_error_category().message(hr).c_str() );
		return false;
	}

	memcpy( pWritePtr, m_pShadow + nOffset, nBytes );
	ReallyUnlock( nBytes );

	m_nShadowDirtyStart = 0;
	m_nShadowDirtyEnd = 0;
	return true;
}

inline void CVertexBuffer::ReleaseDeviceBuffer()
{
	Assert( m_pShadow );
	AUTO_LOCK( m_ShadowMutex );

	if ( m_pVB )
	{
		g_VBAllocTracker->UnCountVB( m_pVB );
		m_pVB.Release();
	}

	// Everything goes to the new D3D buffer.
	MarkShadowDirty( 0, m_nBufferSize );
}

inline bool CVertexBuffer::RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes )
{
	Assert( m_pShadow );
	AUTO_LOCK( m_ShadowMutex );

	// Created on the old device after the release (late creation of a draw): dead.
	ReleaseDeviceBuffer();

	Create( pD3D );
	if ( !m_pVB )
		return false;

	// A lock in progress (other thread) uploads on unlock.
	if ( !m_bLocked && UploadShadowDirty() )
	{
		nUploadedBytes += static_cast<size_t>( m_nBufferSize );
	}
	return true;
}


// Returns the allocated size
inline int CVertexBuffer::AllocationSize() const
{
	return m_VertexCount * m_VertexSize;
}


#endif  // DYNAMICVB_H

