//========= Copyright Valve Corporation, All rights reserved. ============//
//
// D. Sim Dietrich Jr.
// sim.dietrich@nvidia.com

#ifndef DYNAMICIB_H
#define DYNAMICIB_H

#ifdef _WIN32
#pragma once
#endif

#include "locald3dtypes.h"
#include "imeshdx8.h"
#include "recording.h"
#include "shaderapidx8_global.h"
#include "shaderapidx8.h"
#include "shaderapi/ishaderutil.h"
#include "materialsystem/ivballoctracker.h"
#include "gpubufferallocator.h"

#include "tier1/memstack.h"
#include "tier1/strtools.h"
#include "tier1/utlqueue.h"
#include "tier0/memdbgon.h"

#include "windows/com_error_category.h"

// Helper function to unbind an index buffer
void Unbind( IDirect3DIndexBuffer9 *pIndexBuffer );

#define SPEW_INDEX_BUFFER_STALLS //uncomment to allow buffer stall spewing.

// dimhotepus: Static buffers keep their contents in system memory (m_pShadow):
// locks write there and unlock uploads the written range.  This replaces the
// late creation system memory buffer for them and lets a real GPU reset (TDR)
// recreate them, see IDeviceResetBuffer.
class CIndexBuffer final : public IDeviceResetBuffer
{
public:
	CIndexBuffer( IDirect3DDevice9Ex *pD3D, int count, bool bSoftwareVertexProcessing, bool dynamic = false );

	// dimhotepus: IDeviceResetBuffer, recreated after a GPU reset (TDR).
	void ReleaseDeviceBuffer() override;
	bool RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes ) override;

	int AddRef() { return ++m_nReferenceCount; }
	int Release() 
	{
		int retVal = --m_nReferenceCount;
		if ( retVal == 0 )
			delete this;
		return retVal;
	}

	IDirect3DIndexBuffer* GetInterface() const 
	{ 
		// If this buffer still exists, then Late Creation didn't happen.
		// Best case: we'll render the wrong image.  Worst case: Crash.
		Assert( !m_pSysmemBuffer );
		return m_pIB; 
	}
	
	// Use at beginning of frame to force a flush of VB contents on first draw
	void FlushAtFrameStart() { m_bFlush = true; }
	
	// lock, unlock
	unsigned short *Lock( bool bReadOnly, int numIndices, int &startIndex, int startPosition = -1 );	
	void Unlock( int numIndices );
	void HandleLateCreation( IDirect3DDevice9Ex *pD3D );

	// Index position
	int IndexPosition() const { return m_Position; }
	
	// Index size
	int IndexSize() const { return sizeof(unsigned short); }

	// Index count
	int IndexCount() const { return m_IndexCount; }

	// Do we have enough room without discarding?
	bool HasEnoughRoom( int numIndices ) const;

	bool IsDynamic() const { return m_bDynamic; }
	bool IsExternal() const { return m_bExternalMemory; }

	// Block until there's a free portion of the buffer of this size, m_Position will be updated to point at where this section starts
	void BlockUntilUnused( int nAllocationSize );

#ifdef CHECK_INDICES
	void UpdateShadowIndices( unsigned short *pData )
	{
		Assert( m_LockedStartIndex + m_LockedNumIndices <= m_NumIndices );
		memcpy( m_pShadowIndices + m_LockedStartIndex, pData, m_LockedNumIndices * IndexSize() );
	}

	unsigned short GetShadowIndex( int i )
	{
		Assert( (unsigned)i < m_NumIndices );
		return m_pShadowIndices[i];
	}
#endif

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
			VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_frame_" TEXTURE_GROUP_STATIC_INDEX_BUFFER, 
				COUNTER_GROUP_TEXTURE_PER_FRAME, IndexCount() * IndexSize() );
		}
#endif
	}
	
	static int BufferCount()
	{
#ifndef NDEBUG
		return s_BufferCount.load(std::memory_order_relaxed);
#else
		return 0;
#endif
	}

	inline int AllocationSize() const;

	inline int AllocationCount() const;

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
		m_pIB->UnlockActualSize( unlockBytes );
#else
		const HRESULT hr = m_pIB->Unlock();
		if (FAILED(hr))
		{
			Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::Unlock() failed w/e %s.\n",
				s1::win::com::com_error_category().message(hr).c_str() );
		}
#endif
	}

	enum LOCK_FLAGS
	{
		LOCKFLAGS_FLUSH  = D3DLOCK_NOSYSLOCK | D3DLOCK_DISCARD,
		LOCKFLAGS_APPEND = D3DLOCK_NOSYSLOCK | D3DLOCK_NOOVERWRITE
	};

	s1::win::com::com_ptr<IDirect3DIndexBuffer9> m_pIB;

	int			m_IndexCount;
	int			m_Position;
	byte		*m_pSysmemBuffer;
	int			m_nSysmemBufferStartBytes;

	// dimhotepus: Static buffers only.  Contents in system memory, the range
	// not uploaded to m_pIB yet and the range of the current lock.
	byte		*m_pShadow;
	int			m_nShadowDirtyStart;
	int			m_nShadowDirtyEnd;
	int			m_nShadowLockStart;
	int			m_nShadowLockEnd;
	bool		m_bShadowLockReadOnly;
	// dimhotepus: Guards the shadow state above and the D3D buffer of a static
	// buffer: locks run on any thread, draws (late creation) and GPU reset on
	// the render thread.  Never held between Lock and Unlock.
	CThreadFastMutex	m_ShadowMutex;

	unsigned char	m_bFlush : 1;
	unsigned char	m_bDynamic : 1;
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
#endif

	CInterlockedInt	m_nReferenceCount;

#ifndef NDEBUG
	static std::atomic_int		s_BufferCount;
#endif

#ifdef RECORDING
	unsigned int	m_UID;
#endif

protected:
#ifdef CHECK_INDICES
	unsigned short *m_pShadowIndices;
	unsigned int m_NumIndices;
#endif
	
	unsigned int m_LockedStartIndex;
	unsigned int m_LockedNumIndices;

private:
	// Must use reference counting functions above
	~CIndexBuffer();
};

// constructor, destructor

inline CIndexBuffer::CIndexBuffer( IDirect3DDevice9Ex *pD3D, int count, 
	bool bSoftwareVertexProcessing, bool dynamic ) :
		m_Position(0), 
		m_bFlush(true), 
		m_bDynamic(dynamic),
		m_bExternalMemory(false),
		m_bSoftwareVertexProcessing( bSoftwareVertexProcessing ),
		m_bLateCreateShouldDiscard( false ),
		m_bLocked(false)
#ifdef VPROF_ENABLED
		, m_Frame( -1 )
#endif
		, m_nReferenceCount( 0 ) 
{
	m_nSysmemBufferStartBytes = 0;
	m_LockedStartIndex = 0;
	m_LockedNumIndices = 0;

	m_pShadow = nullptr;
	m_nShadowDirtyStart = 0;
	m_nShadowDirtyEnd = 0;
	m_nShadowLockStart = 0;
	m_nShadowLockEnd = 0;
	m_bShadowLockReadOnly = false;

	// For write-combining, ensure we always have locked memory aligned to 4-byte boundaries
	count = AlignValue( count, 2 );
	m_IndexCount = count; 

	MEM_ALLOC_CREDIT_( m_bDynamic ? ( "D3D: " TEXTURE_GROUP_DYNAMIC_INDEX_BUFFER ) : ( "D3D: " TEXTURE_GROUP_STATIC_INDEX_BUFFER ) );

#ifdef CHECK_INDICES
	m_pShadowIndices = NULL;
#endif

#ifdef RECORDING
	// assign a UID
	static unsigned int uid = 0;
	m_UID = uid++;
#endif

#ifndef NDEBUG
	s_BufferCount.fetch_add(1, std::memory_order_relaxed);
#endif

#ifdef CHECK_INDICES
	m_pShadowIndices = new unsigned short[ m_IndexCount ];
	m_NumIndices = m_IndexCount;
#endif

	const bool bLateCreation = g_pShaderUtil->GetThreadMode() != MATERIAL_SINGLE_THREADED || !ThreadInMainThread();
	if ( !m_bDynamic )
	{
		// dimhotepus: Static buffer: contents live in the shadow, the D3D buffer
		// is created now or on the first draw (late creation) and on GPU reset.
		m_pShadow = ( byte * )MemAlloc_AllocAligned( count * IndexSize(), 16 );
		memset( m_pShadow, 0, count * IndexSize() );
		m_pSysmemBuffer = NULL;

		// dimhotepus: Not on an unusable device (GPU reset, lost): the first draw
		// after recovery (late creation) or the reset restore creates it.
		if ( !bLateCreation && !g_pShaderDeviceDx8->IsDeviceUnusable() )
		{
			Create( pD3D );
		}

		RegisterDeviceResetBuffer( this );
	}
	else if ( bLateCreation )
	{
		// dimhotepus: Make aligned to pair vertex one.
		m_pSysmemBuffer = ( byte * )MemAlloc_AllocAligned( count * IndexSize(), 16 );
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
		VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_global_" TEXTURE_GROUP_STATIC_INDEX_BUFFER, 
			COUNTER_GROUP_TEXTURE_GLOBAL, IndexCount() * IndexSize() );
	}
#endif
}


void CIndexBuffer::Create( IDirect3DDevice9Ex *pD3D )
{
	D3DINDEXBUFFER_DESC desc;
	BitwiseClear( desc );

	desc.Format = D3DFMT_INDEX16;
	desc.Type = D3DRTYPE_INDEXBUFFER;
	desc.Usage = D3DUSAGE_WRITEONLY;

	if ( m_bDynamic )
	{
		desc.Usage |= D3DUSAGE_DYNAMIC;
	}
	if ( m_bSoftwareVertexProcessing )
	{
		desc.Usage |= D3DUSAGE_SOFTWAREPROCESSING;
	}
	
	desc.Pool = D3DPOOL_DEFAULT;
	desc.Size = sizeof(unsigned short) * m_IndexCount;

	RECORD_COMMAND( DX8_CREATE_INDEX_BUFFER, 6 );
	RECORD_INT( m_UID );
	RECORD_INT( m_IndexCount * IndexSize() );
	RECORD_INT( desc.Usage );
	RECORD_INT( desc.Format );
	RECORD_INT( desc.Pool );
	RECORD_INT( m_bDynamic );

	HRESULT hr = pD3D->CreateIndexBuffer(
		m_IndexCount * IndexSize(),
		desc.Usage,
		desc.Format,
		desc.Pool, 
		&m_pIB, 
		nullptr );
	if ( FAILED( hr ) )
	{
		Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreateIndexBuffer(length = %u, usage = 0x%x, format = 0x%x, pool = 0x%x) failed w/e %s. Retrying...\n",
			m_IndexCount * IndexSize(),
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

			hr = pD3D->CreateIndexBuffer(
				m_IndexCount * IndexSize(),
				desc.Usage,
				desc.Format,
				desc.Pool,
				&m_pIB,
				nullptr );
			if ( FAILED( hr ) )
			{
				Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreateIndexBuffer(length = %u, usage = 0x%x, format = 0x%x, pool = 0x%x) failed w/e %s. Skipping.\n",
					m_IndexCount * IndexSize(),
					desc.Usage,
					desc.Format,
					desc.Pool,
					s1::win::com::com_error_category().message(hr).c_str() );
			}
		}
	}
	
	Assert( m_pIB );

#ifdef MEASURE_DRIVER_ALLOCATIONS
	int nMemUsed = 1024;
	VPROF_INCREMENT_GROUP_COUNTER( "ib count", COUNTER_GROUP_NO_RESET, 1 );
	VPROF_INCREMENT_GROUP_COUNTER( "ib driver mem", COUNTER_GROUP_NO_RESET, nMemUsed );
	VPROF_INCREMENT_GROUP_COUNTER( "total driver mem", COUNTER_GROUP_NO_RESET, nMemUsed );
#endif

#if !defined(NDEBUG)
	if ( m_pIB && !m_pSysmemBuffer )
	{
		D3DINDEXBUFFER_DESC actual_desc;
		hr = m_pIB->GetDesc( &actual_desc );
		if ( SUCCEEDED( hr ) )
		{
			Assert( memcmp( &actual_desc, &desc, sizeof( desc ) ) == 0 );
		}
		else
		{
			Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::GetDesc() failed w/e %s.\n",
				s1::win::com::com_error_category().message(hr).c_str() );
		}
	}
#endif
}


inline CIndexBuffer::~CIndexBuffer()
{
	// dimhotepus: No GPU reset restore of a dying buffer.
	if ( m_pShadow )
	{
		UnregisterDeviceResetBuffer( this );
	}

#ifndef NDEBUG
	if ( !m_bExternalMemory )
	{
		s_BufferCount.fetch_sub(1, std::memory_order_relaxed);
	}
#endif

	Unlock(0);

#ifdef CHECK_INDICES
	if ( m_pShadowIndices )
	{
		delete [] m_pShadowIndices;
		m_pShadowIndices = NULL;
	}
#endif

	if ( m_pSysmemBuffer )
	{
		// dimhotepus: Make aligned to pair vertex one.
		MemAlloc_FreeAligned( m_pSysmemBuffer );
		m_pSysmemBuffer = NULL;
	}

	// dimhotepus: Static buffer shadow for GPU reset (TDR) recovery.
	if ( m_pShadow )
	{
		MemAlloc_FreeAligned( m_pShadow );
		m_pShadow = nullptr;
	}

#ifdef MEASURE_DRIVER_ALLOCATIONS
	if ( !m_bExternalMemory )
	{
		int nMemUsed = 1024;
		VPROF_INCREMENT_GROUP_COUNTER( "ib count", COUNTER_GROUP_NO_RESET, -1 );
		VPROF_INCREMENT_GROUP_COUNTER( "ib driver mem", COUNTER_GROUP_NO_RESET, -nMemUsed );
		VPROF_INCREMENT_GROUP_COUNTER( "total driver mem", COUNTER_GROUP_NO_RESET, -nMemUsed );
	}
#endif

	if ( m_pIB )
	{
		RECORD_COMMAND( DX8_DESTROY_INDEX_BUFFER, 1 );
		RECORD_INT( m_UID );

		m_pIB.Release();
	}

#ifdef VPROF_ENABLED
	if ( !m_bExternalMemory )
	{
		if ( !m_bDynamic )
		{
			VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_global_" TEXTURE_GROUP_STATIC_INDEX_BUFFER,
				COUNTER_GROUP_TEXTURE_GLOBAL, - IndexCount() * IndexSize() );
		}
		else if ( IsX360() )
		{
			VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_global_" TEXTURE_GROUP_DYNAMIC_INDEX_BUFFER,
				COUNTER_GROUP_TEXTURE_GLOBAL, - IndexCount() * IndexSize() );
		}
	}
#endif
}

//-----------------------------------------------------------------------------
// Do we have enough room without discarding?
//-----------------------------------------------------------------------------
inline bool CIndexBuffer::HasEnoughRoom( int numIndices ) const
{
	return ( numIndices + m_Position ) <= m_IndexCount;
}

//-----------------------------------------------------------------------------
// Block until this part of the index buffer is free
//-----------------------------------------------------------------------------
inline void CIndexBuffer::BlockUntilUnused( int nAllocationSize )
{
	Assert( nAllocationSize <= m_IndexCount );
}


//-----------------------------------------------------------------------------
// lock, unlock
//-----------------------------------------------------------------------------
inline unsigned short* CIndexBuffer::Lock( bool bReadOnly, int numIndices, int& startIndex, int startPosition )
{
	Assert( !m_bLocked );

	unsigned short* pLockedData = NULL;

	// For write-combining, ensure we always have locked memory aligned to 4-byte boundaries
	if( m_bDynamic )
		numIndices = AlignValue( numIndices, 2 );

	// Ensure there is enough space in the IB for this data
	if ( numIndices > m_IndexCount ) 
	{ 
		Error( "Too many indices for index buffer. . tell a programmer (%d>%d)\n", numIndices, m_IndexCount );
	}

	// dimhotepus: Static buffer: lock the shadow, unlock uploads the range.
	// Works from any thread, the upload waits for a render thread.
	if ( m_pShadow )
	{
		AUTO_LOCK( m_ShadowMutex );

		// dimhotepus: Like static vertex buffers, always lock the beginning when no
		// start is given (LockMesh): the append position ran past the end when a
		// static mesh was locked again (rebuilt), CMeshDX8::Lock then called
		// Error().  Unlock adds the written count, as before.
		if ( startPosition < 0 )
		{
			m_Position = 0;
		}
		const int position = ( startPosition >= 0 ) ? startPosition : m_Position;
		if ( position < 0 || position + numIndices > m_IndexCount )
		{
			Assert( 0 );
			Warning( __FUNCTION__ ": Index buffer lock out of range (%d + %d > %d).\n", position, numIndices, m_IndexCount );
			return NULL;
		}

		RECORD_COMMAND( DX8_LOCK_INDEX_BUFFER, 4 );
		RECORD_INT( m_UID );
		RECORD_INT( position * IndexSize() );
		RECORD_INT( numIndices * IndexSize() );
		RECORD_INT( bReadOnly ? ( D3DLOCK_NOSYSLOCK | D3DLOCK_READONLY ) : D3DLOCK_NOSYSLOCK );

		m_LockedStartIndex = position;
		m_LockedNumIndices = numIndices;

		m_nShadowLockStart = position * IndexSize();
		m_nShadowLockEnd = ( position + numIndices ) * IndexSize();
		m_bShadowLockReadOnly = bReadOnly;

		startIndex = position;
		m_bLocked = true;
		return ( unsigned short * )( m_pShadow + m_nShadowLockStart );
	}
	
	if ( !m_pIB && !m_pSysmemBuffer )
		return 0;

	DWORD dwFlags;
	
	if ( m_bDynamic )
	{
		// startPosition now can be != -1, when calling in here with a static (staging) buffer.
		dwFlags = LOCKFLAGS_APPEND;
	
		// If either user forced us to flush,
		// or there is not enough space for the vertex data,
		// then flush the buffer contents
		// xbox must not append at position 0 because nooverwrite cannot be guaranteed
		
		if ( !m_Position || m_bFlush || !HasEnoughRoom(numIndices) )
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
		dwFlags = D3DLOCK_NOSYSLOCK;
	}
	
	if ( bReadOnly )
	{
		dwFlags |= D3DLOCK_READONLY;
	}

	int position = m_Position;
	if( startPosition >= 0 )
	{
		position = startPosition;
	}

	RECORD_COMMAND( DX8_LOCK_INDEX_BUFFER, 4 );
	RECORD_INT( m_UID );
	RECORD_INT( position * IndexSize() );
	RECORD_INT( numIndices * IndexSize() );
	RECORD_INT( dwFlags );

	m_LockedStartIndex = position;
	m_LockedNumIndices = numIndices;

	HRESULT hr = D3D_OK;

	// If the caller isn't in the thread that owns the render lock, need to return a system memory pointer--cannot talk to GL from 
	// the non-current thread. 
	if ( !m_pSysmemBuffer && !g_pShaderUtil->IsRenderThreadSafe() )
	{
		// dimhotepus: Make aligned to pair vertex one.
		m_pSysmemBuffer = ( byte * )MemAlloc_AllocAligned( m_IndexCount * IndexSize(), 16 );
		m_nSysmemBufferStartBytes = position * IndexSize();
	}

	if ( m_pSysmemBuffer != NULL )
	{
		// Ensure that we're never moving backwards in a buffer--this code would need to be rewritten if so. 
		// We theorize this can happen if you hit the end of a buffer and then wrap before drawing--but
		// this would probably break in other places as well.
		Assert( position * IndexSize() >= m_nSysmemBufferStartBytes );
		pLockedData = ( unsigned short * )( m_pSysmemBuffer + ( position * IndexSize() ) );
	}
	else 
	{
		hr = m_pIB->Lock(
			position * IndexSize(),
			numIndices * IndexSize(), 
			reinterpret_cast< void** >( &pLockedData ),
			dwFlags );
		if (FAILED(hr))
		{
			Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
				position * IndexSize(),
				numIndices * IndexSize(),
				dwFlags,
				s1::win::com::com_error_category().message(hr).c_str() );
		}
	}

	Assert( pLockedData != NULL );
	   
	startIndex = position;

	Assert( m_bLocked == false );
	m_bLocked = true;
	return pLockedData;
}

inline void CIndexBuffer::Unlock( int numIndices )
{
	Assert( (m_Position + numIndices) <= m_IndexCount );

	if ( !m_bLocked )
		return;

	// dimhotepus: Static buffer: upload the locked range of the shadow.  Not a
	// render thread (or no D3D buffer yet): the next draw does it (late creation).
	if ( m_pShadow )
	{
		AUTO_LOCK( m_ShadowMutex );

		RECORD_COMMAND( DX8_UNLOCK_INDEX_BUFFER, 1 );
		RECORD_INT( m_UID );

		if ( !m_bShadowLockReadOnly )
		{
			MarkShadowDirty( m_nShadowLockStart, m_nShadowLockEnd );
			// dimhotepus: Kept dirty on an unusable device, see HandleLateCreation.
			if ( m_pIB && g_pShaderUtil->IsRenderThreadSafe() &&
				 !g_pShaderDeviceDx8->IsDeviceUnusable() )
			{
				UploadShadowDirty();
			}
		}

		m_Position += numIndices;
		m_bShadowLockReadOnly = false;
		m_bLocked = false;

		m_LockedStartIndex = 0;
		m_LockedNumIndices = 0;
		return;
	}

	// For write-combining, ensure we always have locked memory aligned to 4-byte boundaries
//	if( m_bDynamic )
//		numIndices = AlignValue( numIndices, 2 );

	if ( !IsX360() && !m_pIB && !m_pSysmemBuffer )
		return;

	RECORD_COMMAND( DX8_UNLOCK_INDEX_BUFFER, 1 );
	RECORD_INT( m_UID );

	if ( m_pSysmemBuffer )
	{
	}
	else 
	{
#if DX_TO_GL_ABSTRACTION
		// Knowing how much data was actually written is critical for performance under OpenGL.
		// Important notes: numIndices indicates how much we could move the current position. For dynamic buffer, it should indicate the # of actually written indices, for static buffers it's typically 0.
		// If it's a dynamic buffer (where we actually care about perf), assume the caller isn't lying about numIndices, otherwise just assume they wrote the entire thing.
		// If you modify this code, be sure to test on both AMD and NVidia drivers!
		Assert( numIndices <= (int)m_LockedNumIndices );
		int unlockBytes = ( m_bDynamic ? numIndices : m_LockedNumIndices ) * IndexSize();
#else
		int unlockBytes = 0; 
#endif
		ReallyUnlock( unlockBytes );
	}

	m_Position += numIndices;
	m_bLocked = false;

	m_LockedStartIndex = 0;
	m_LockedNumIndices = 0;
}


inline void CIndexBuffer::HandleLateCreation( IDirect3DDevice9Ex *pD3D )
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

		if ( m_pIB && !HasShadowDirty() )
		{
			return;
		}

		if ( !m_pIB )
		{
			bool bPrior = g_VBAllocTracker->TrackMeshAllocations( "HandleLateCreation" );
			Create( pD3D );
			if ( !bPrior )
			{
				g_VBAllocTracker->TrackMeshAllocations( NULL );
			}
		}

		// A lock in progress (other thread) uploads on unlock.
		if ( m_pIB && !m_bLocked )
		{
			UploadShadowDirty();
		}
		return;
	}

	if ( !m_pSysmemBuffer )
	{
		return;
	}

	if( !m_pIB )
	{
		bool bPrior = g_VBAllocTracker->TrackMeshAllocations( "HandleLateCreation" );
		Create( pD3D );
		if ( !bPrior )
		{
			g_VBAllocTracker->TrackMeshAllocations( NULL );
		}
	}
	
	void* pWritePtr = NULL;
	const int dataToWriteBytes = ( m_Position * IndexSize() ) - m_nSysmemBufferStartBytes;
	DWORD dwFlags = D3DLOCK_NOSYSLOCK;
	if ( m_bDynamic )
		dwFlags |= ( m_bLateCreateShouldDiscard ? D3DLOCK_DISCARD : D3DLOCK_NOOVERWRITE );
	
	// Always clear this.
	m_bLateCreateShouldDiscard = false;
	
	// Don't use the Lock function, it does a bunch of stuff we don't want.
	HRESULT hr = m_pIB->Lock(
		m_nSysmemBufferStartBytes,
		dataToWriteBytes,
		&pWritePtr,
		dwFlags);
	if (FAILED(hr))
	{
		Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
			m_nSysmemBufferStartBytes,
			dataToWriteBytes,
			dwFlags,
			s1::win::com::com_error_category().message(hr).c_str() );
		AssertMsg( false, "Failed to lock index buffer." );

		// dimhotepus: Exit here to retry later, as pWritePtr is nullptr and we will crash.
		return;
	}

	// If this fails we're about to crash. Consider skipping the update and leaving 
	// m_pSysmemBuffer around to try again later. (For example in case of device loss)
	memcpy( pWritePtr, m_pSysmemBuffer + m_nSysmemBufferStartBytes, dataToWriteBytes );
	ReallyUnlock( dataToWriteBytes );

	// dimhotepus: Make aligned to pair vertex one.
	MemAlloc_FreeAligned( m_pSysmemBuffer );
	m_pSysmemBuffer = NULL;
}


//-----------------------------------------------------------------------------
// dimhotepus: Static buffer shadow and GPU reset support
//-----------------------------------------------------------------------------
inline void CIndexBuffer::MarkShadowDirty( int nStartBytes, int nEndBytes )
{
	Assert( m_pShadow && nStartBytes >= 0 && nEndBytes <= m_IndexCount * IndexSize() );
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

inline bool CIndexBuffer::UploadShadowDirty()
{
	Assert( m_pShadow && m_pIB );
	if ( !HasShadowDirty() )
		return true;

	const int nOffset = m_nShadowDirtyStart;
	const int nBytes = m_nShadowDirtyEnd - m_nShadowDirtyStart;

	void *pWritePtr = nullptr;
	const HRESULT hr = m_pIB->Lock( nOffset, nBytes, &pWritePtr, D3DLOCK_NOSYSLOCK );
	if ( FAILED( hr ) || !pWritePtr )
	{
		// Keep it dirty, the next draw (late creation) or GPU reset retries.
		Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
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

inline void CIndexBuffer::ReleaseDeviceBuffer()
{
	Assert( m_pShadow );
	AUTO_LOCK( m_ShadowMutex );

	// _com_ptr_t::Release throws on a null pointer.
	if ( m_pIB )
	{
		m_pIB.Release();
	}

	// Everything goes to the new D3D buffer.
	MarkShadowDirty( 0, m_IndexCount * IndexSize() );
}

inline bool CIndexBuffer::RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes )
{
	Assert( m_pShadow );
	AUTO_LOCK( m_ShadowMutex );

	// Created on the old device after the release (late creation of a draw): dead.
	ReleaseDeviceBuffer();

	Create( pD3D );
	if ( !m_pIB )
		return false;

	// A lock in progress (other thread) uploads on unlock.
	if ( !m_bLocked && UploadShadowDirty() )
	{
		nUploadedBytes += static_cast<size_t>( m_IndexCount * IndexSize() );
	}
	return true;
}


// Returns the allocated size
inline int CIndexBuffer::AllocationSize() const
{
	return m_IndexCount * IndexSize();
}

inline int CIndexBuffer::AllocationCount() const
{
	return m_IndexCount;
}

#include "tier0/memdbgoff.h"

#endif  // DYNAMICIB_H

