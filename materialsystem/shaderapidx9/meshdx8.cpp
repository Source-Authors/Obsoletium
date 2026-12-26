//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//===========================================================================//

#define DISABLE_PROTECTED_THINGS
#include "locald3dtypes.h"
#include "imeshdx8.h"
#include "shaderapidx8_global.h"
#include "materialsystem/IShader.h"
#include "tier0/vprof.h"
#include "studio.h"
#include "tier1/fmtstr.h"

#include "tier0/platform.h"
#include "tier0/systeminformation.h"

#include <unordered_set>

// fixme - stick this in a header file.
#if !defined(NDEBUG)
// define this if you want to range check all indices when drawing
#define CHECK_INDICES
#endif
#ifdef CHECK_INDICES
#define CHECK_INDICES_MAX_NUM_STREAMS 2
#endif

#include "shaderapidx8.h"
#include "shaderapi/ishaderapi.h"
#include "shaderapi/ishaderutil.h"
#include "shaderdevicedx8.h"

#include "dynamicib.h"
#include "dynamicvb.h"

#include "imaterialinternal.h"
#include "imaterialsysteminternal.h"
#include "materialsystem/imaterialsystemhardwareconfig.h"
#include "materialsystem/ivballoctracker.h"
#include "materialsystem/materialsystem_config.h"

#include "tier1/strtools.h"
#include "tier1/utlvector.h"
#include "tier1/utlsymbol.h"
#include "tier1/convar.h"

#include <atomic>
#include <limits>
#include <type_traits>

#include "tristriputils.h"

#include <DirectXMath.h>

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

//-----------------------------------------------------------------------------
// Uncomment this to test buffered state
//-----------------------------------------------------------------------------
//#define DEBUG_BUFFERED_MESHES 1

#define MAX_DX8_STREAMS 16

#define VERTEX_FORMAT_INVALID	0xFFFFFFFFFFFFFFFFull


//#define DRAW_SELECTION 1
#ifdef DRAW_SELECTION
static bool g_bDrawSelection = true;	// only used in DRAW_SELECTION 
#endif
static unsigned short g_nScratchIndexBuffer[6]; // large enough for a fast quad; used when device is not active
#ifndef NDEBUG
std::atomic_int CVertexBuffer::s_BufferCount = 0;
std::atomic_int CIndexBuffer::s_BufferCount = 0;
#endif

//-----------------------------------------------------------------------------
// Important enumerations
//-----------------------------------------------------------------------------
enum
{
	VERTEX_BUFFER_SIZE = 32768,
	MAX_QUAD_INDICES = 16384,
};


//-----------------------------------------------------------------------------
//
// Code related to vertex buffers start here
//
//-----------------------------------------------------------------------------
class CVertexBufferDx8 final : public CVertexBufferBase, public IDeviceResetBuffer
{
	typedef CVertexBufferBase BaseClass;

	// Methods of IVertexBuffer
public:
	int VertexCount() const override;
	VertexFormat_t GetVertexFormat() const override;
	bool IsDynamic() const override;
	void BeginCastBuffer( VertexFormat_t format ) override;
	void EndCastBuffer( ) override;
	int GetRoomRemaining() const override;
	bool Lock( int nVertexCount, bool bAppend, VertexDesc_t &desc ) override;
	void Unlock( int nVertexCount, VertexDesc_t &desc ) override;

public:
	// constructor
	CVertexBufferDx8( ShaderBufferType_t type,
		VertexFormat_t fmt,
		int nVertexCount,
		const char *pBudgetGroupName );
	~CVertexBufferDx8();

	// Allocates, deallocates the index buffer
	bool Allocate( IDirect3DDevice9Ex *pD3D );
	void Free();

	// Returns the vertex size
	int VertexSize() const;

	// Only used by dynamic buffers, indicates the next lock should perform a discard.
	void Flush();

	// Returns the D3D buffer
	[[nodiscard]] IDirect3DVertexBuffer9* GetDx9Buffer();

	// Used to measure how much static buffer memory is touched each frame 
	void HandlePerFrameTextureStats( int nFrame );

	// dimhotepus: IDeviceResetBuffer, recreated after a GPU reset (TDR).
	void ReleaseDeviceBuffer() override;
	bool RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes ) override;

protected:
	// dimhotepus: Static buffers: copies [nOffset, nOffset + nBytes) of the shadow to the D3D buffer.
	[[nodiscard]] bool UploadShadow( int nOffset, int nBytes );
	// dimhotepus: Allocates the D3D buffer, for static ones keeps the append
	// offset and uploads the whole shadow.
	[[nodiscard]] bool AllocateDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes );
	// dimhotepus: Static buffers: creates the D3D buffer if needed and uploads the
	// whole shadow (m_bShadowUploadPending).  Under m_ResetMutex.
	void UploadPendingShadow();

	s1::win::com::com_ptr<IDirect3DVertexBuffer9> m_pVertexBuffer;
	VertexFormat_t m_VertexFormat;
	int m_nVertexCount;
	int m_nBufferSize;
	int m_nFirstUnwrittenOffset;	// Used only for dynamic buffers, indicates where it's safe to write (nooverwrite)

	// dimhotepus: Static buffers keep their contents in system memory: locks
	// write there, unlock uploads.  A real GPU reset (TDR) recreates the D3D
	// buffer from it.  Null for dynamic buffers.
	byte *m_pShadow;
	int m_nShadowLockOffset;
	// dimhotepus: Guards the D3D buffer and the lock state against the GPU reset
	// on the render thread.  Never held between Lock and Unlock.
	CThreadFastMutex m_ResetMutex;

	// Is it locked?
	// dimhotepus: Not bit fields.  m_bIsLocked / m_bFlush are written under
	// m_ResetMutex by the locking thread and the render thread (GPU reset)
	// while m_bIsDynamic is read unlocked everywhere: writing a bit field
	// rewrites the bits next to it, a data race (ARM included).
	bool m_bIsLocked;
	bool m_bIsDynamic;
	bool m_bFlush;				// Used only for dynamic buffers, indicates to discard the next time
	// dimhotepus: Static buffers: the D3D buffer misses shadow contents (filled
	// while the device was unusable, failed upload).  GetDx9Buffer (binding, on
	// the device thread) or the GPU reset restore uploads the whole shadow.
	// Under m_ResetMutex.
	bool m_bShadowUploadPending;

#ifdef VPROF_ENABLED
	int m_nVProfFrame;
	uintp	*m_pFrameCounter;
	uintp	*m_pGlobalCounter;
#endif

#ifndef NDEBUG
	static int s_nBufferCount;
#endif
};


//-----------------------------------------------------------------------------
//
// Code related to index buffers start here
//
//-----------------------------------------------------------------------------
class CIndexBufferDx8 final : public CIndexBufferBase, public IDeviceResetBuffer
{
	typedef CIndexBufferBase BaseClass;

	// Methods of IIndexBuffer
public:
	int IndexCount() const override;
	MaterialIndexFormat_t IndexFormat() const override;
	int GetRoomRemaining() const override;
	bool Lock( int nIndexCount, bool bAppend, IndexDesc_t &desc ) override;
	void Unlock( int nIndexCount, IndexDesc_t &desc ) override;
	void BeginCastBuffer( MaterialIndexFormat_t format ) override;
	void EndCastBuffer( ) override;
	bool IsDynamic() const override;
	void ModifyBegin( bool bReadOnly, int nFirstIndex, int nIndexCount, IndexDesc_t& desc ) override { Assert(0); }
	void ModifyEnd( IndexDesc_t& desc ) override { Assert(0); }

public:
	// constructor
	CIndexBufferDx8( ShaderBufferType_t bufferType,
		MaterialIndexFormat_t fmt,
		int nIndexCount,
		const char *pBudgetGroupName );
	~CIndexBufferDx8();

	// Allocates, deallocates the index buffer
	bool Allocate( IDirect3DDevice9Ex *pD3D );
	void Free();

	// Returns the index size
	int IndexSize() const;

	// Only used by dynamic buffers, indicates the next lock should perform a discard.
	void Flush();

	// Returns the D3D buffer
	[[nodiscard]] IDirect3DIndexBuffer9* GetDx9Buffer();

	// Used to measure how much static buffer memory is touched each frame 
	void HandlePerFrameTextureStats( int nFrame );

#ifdef CHECK_INDICES
	unsigned short GetShadowIndex( int i ) const;
#endif

	// dimhotepus: IDeviceResetBuffer, recreated after a GPU reset (TDR).
	void ReleaseDeviceBuffer() override;
	bool RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes ) override;

private:
	// dimhotepus: Static buffers: copies [nOffset, nOffset + nBytes) of the shadow to the D3D buffer.
	[[nodiscard]] bool UploadShadow( int nOffset, int nBytes );
	// dimhotepus: Allocates the D3D buffer, for static ones keeps the append
	// offset and uploads the whole shadow.
	[[nodiscard]] bool AllocateDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes );
	// dimhotepus: Static buffers: creates the D3D buffer if needed and uploads the
	// whole shadow (m_bShadowUploadPending).  Under m_ResetMutex.
	void UploadPendingShadow();

	s1::win::com::com_ptr<IDirect3DIndexBuffer9> m_pIndexBuffer;
	MaterialIndexFormat_t m_IndexFormat;
	int m_nIndexCount;
	int m_nBufferSize;
	int m_nFirstUnwrittenOffset;	// Used only for dynamic buffers, indicates where it's safe to write (nooverwrite)

	// dimhotepus: Static buffers keep their contents in system memory: locks
	// write there, unlock uploads.  A real GPU reset (TDR) recreates the D3D
	// buffer from it.  Null for dynamic buffers.
	byte *m_pShadow;
	int m_nShadowLockOffset;
	// dimhotepus: Guards the D3D buffer and the lock state against the GPU reset
	// on the render thread.  Never held between Lock and Unlock.
	CThreadFastMutex m_ResetMutex;

	// Is it locked?
	// dimhotepus: Not bit fields.  m_bIsLocked / m_bFlush are written under
	// m_ResetMutex by the locking thread and the render thread (GPU reset)
	// while m_bIsDynamic is read unlocked everywhere: writing a bit field
	// rewrites the bits next to it, a data race (ARM included).
	bool m_bIsLocked;
	bool m_bIsDynamic;
	bool m_bFlush;				// Used only for dynamic buffers, indicates to discard the next time
	// dimhotepus: Static buffers: the D3D buffer misses shadow contents (filled
	// while the device was unusable, failed upload).  GetDx9Buffer (binding, on
	// the device thread) or the GPU reset restore uploads the whole shadow.
	// Under m_ResetMutex.
	bool m_bShadowUploadPending;

#ifdef CHECK_INDICES
	unsigned char *m_pShadowIndices;
	void *m_pLockIndexBuffer;
	int m_nLockIndexBufferSize;
	int m_nLockIndexOffset;
#endif

#ifdef VPROF_ENABLED
	int m_nVProfFrame;
#endif

#ifndef NDEBUG
	static int s_nBufferCount;
#endif
};


//-----------------------------------------------------------------------------
//
// Backward compat mesh code; will go away soon
//
//-----------------------------------------------------------------------------
abstract_class CBaseMeshDX8 : public CMeshBase
{
public:
	// constructor, destructor
	CBaseMeshDX8();
	virtual ~CBaseMeshDX8();

	// FIXME: Make this work! Unsupported methods of IIndexBuffer + IVertexBuffer
	virtual bool Lock( int nMaxIndexCount, bool bAppend, IndexDesc_t& desc ) { Assert(0); return false; }
	virtual void Unlock( int nWrittenIndexCount, IndexDesc_t& desc ) { Assert(0); }
	virtual void ModifyBegin( bool bReadOnly, int nFirstIndex, int nIndexCount, IndexDesc_t& desc ) { Assert(0); }
	virtual void ModifyEnd( IndexDesc_t& desc ) { Assert(0); }
	virtual void Spew( int nIndexCount, const IndexDesc_t & desc ) { Assert(0); }
	virtual void ValidateData( int nIndexCount, const IndexDesc_t &desc ) { Assert(0); }
	virtual bool Lock( int nVertexCount, bool bAppend, VertexDesc_t &desc ) { Assert(0); return false; }
	virtual void Unlock( int nVertexCount, VertexDesc_t &desc ) { Assert(0); }
	virtual void Spew( int nVertexCount, const VertexDesc_t &desc ) { Assert(0); }
	virtual void ValidateData( int nVertexCount, const VertexDesc_t & desc ) { Assert(0); }

	// Locks mesh for modifying
	void ModifyBeginEx( bool bReadOnly, int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc );
	void ModifyBegin( int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc );
	void ModifyEnd( MeshDesc_t& desc );

	// Sets/gets the vertex format
	virtual void SetVertexFormat( VertexFormat_t format );
	virtual VertexFormat_t GetVertexFormat() const;

	// Sets/gets the morph format
	virtual void SetMorphFormat( MorphFormat_t format );
	virtual MorphFormat_t GetMorphFormat() const;
	// Am I using morph data?
	virtual bool IsUsingMorphData() const;
	bool IsUsingVertexID() const 
	{ 
		return ShaderAPI()->GetBoundMaterial()->IsUsingVertexID();
	}

	// Sets the material
	virtual void SetMaterial( IMaterial* pMaterial );

	// returns the # of vertices (static meshes only)
	int VertexCount() const { return 0; }

	void SetColorMesh( IMesh *pColorMesh, int nVertexOffsetInBytes )
	{
		Assert( 0 );
	}

	void SetFlexMesh( IMesh *pMesh, int nVertexOffsetInBytes )
	{
		Assert( pMesh == NULL && nVertexOffsetInBytes == 0 );
	}

	void DisableFlexMesh( )
	{
		Assert( 0 );
	}

	void MarkAsDrawn() {}

	bool HasColorMesh( ) const { return false; }
	bool HasFlexMesh( ) const { return false; }
	
	// Draws the mesh
	void DrawMesh( );

	// Begins a pass
	void BeginPass( );

	// Spews the mesh data
	virtual void Spew( int nVertexCount, int nIndexCount, const MeshDesc_t & desc );

	// Call this in debug mode to make sure our data is good.
	virtual void ValidateData( int nVertexCount, int nIndexCount, const MeshDesc_t & desc );

	virtual void HandleLateCreation( IDirect3DDevice9Ex *pD3D ) = 0;

	void Draw( CPrimList *pLists, int nLists );

	// Copy verts and/or indices to a mesh builder. This only works for temp meshes!
	virtual void CopyToMeshBuilder( 
		int iStartVert,		// Which vertices to copy.
		int nVerts, 
		int iStartIndex,	// Which indices to copy.
		int nIndices, 
		int indexOffset,	// This is added to each index.
		CMeshBuilder &builder );

	// returns the primitive type
	virtual MaterialPrimitiveType_t GetPrimitiveType() const = 0;

	// Returns the number of indices in a mesh..
	virtual int IndexCount( ) const = 0;

	// FIXME: Make this work!
	virtual MaterialIndexFormat_t IndexFormat() const { return MATERIAL_INDEX_FORMAT_16BIT; }

	// NOTE: For dynamic index buffers only!
	// Casts the memory of the dynamic index buffer to the appropriate type
	virtual void BeginCastBuffer( MaterialIndexFormat_t format ) { Assert(0); }
	virtual void BeginCastBuffer( VertexFormat_t format ) { Assert(0); }
	virtual void EndCastBuffer( ) { Assert(0); }
	virtual int GetRoomRemaining() const { Assert(0); return 0; }

	// returns a static vertex buffer...
	virtual CVertexBuffer *GetVertexBuffer() { return 0; }
	virtual CIndexBuffer *GetIndexBuffer() { return 0; }

	// Do I need to reset the vertex format?
	virtual bool NeedsVertexFormatReset( VertexFormat_t fmt ) const;

	// Do I have enough room?
	[[nodiscard]] virtual bool HasEnoughRoom( int nVertexCount, int nIndexCount ) const;

	// Operation to do pre-lock
	virtual void PreLock() {}

	virtual unsigned ComputeMemoryUsed();

	bool m_bMeshLocked;

protected:
	bool DebugTrace() const;
	
	// The vertex format we're using...
	VertexFormat_t m_VertexFormat;
	
	// The morph format we're using
	MorphFormat_t m_MorphFormat;

#ifdef DBGFLAG_ASSERT
	IMaterialInternal* m_pMaterial;
	bool m_IsDrawing;
#endif
};

//-----------------------------------------------------------------------------
// Implementation of the mesh
//-----------------------------------------------------------------------------
class CMeshDX8 : public CBaseMeshDX8
{
public:
	// constructor
	CMeshDX8( const char *pTextureGroupName );
	virtual ~CMeshDX8();

	// Locks/unlocks the mesh
	void LockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc );
	void UnlockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc );

	// Locks mesh for modifying
	void ModifyBeginEx( bool bReadOnly, int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc );
	void ModifyBegin( int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc );
	void ModifyEnd( MeshDesc_t& desc );

	// returns the # of vertices (static meshes only)
	int VertexCount() const;

	// returns the # of indices 
	virtual int IndexCount( ) const;

	// Sets up the vertex and index buffers
	void UseIndexBuffer( CIndexBuffer* pBuffer );
	void UseVertexBuffer( CVertexBuffer* pBuffer );

	// returns a static vertex buffer...
	CVertexBuffer *GetVertexBuffer() { return m_pVertexBuffer; }
	CIndexBuffer *GetIndexBuffer() { return m_pIndexBuffer; }

	void SetColorMesh( IMesh *pColorMesh, int nVertexOffsetInBytes );
	void SetFlexMesh( IMesh *pMesh, int nVertexOffsetInBytes );
	void DisableFlexMesh();

	void HandleLateCreation( IDirect3DDevice9Ex *pD3D ) override;

	bool HasColorMesh( ) const;
	bool HasFlexMesh( ) const;

	// Draws the mesh
	void Draw( int nFirstIndex, int nIndexCount );
	void Draw( CPrimList *pLists, int nLists );
	void DrawInternal( CPrimList *pLists, int nLists );

	// Draws a single pass
	void RenderPass();

	// Sets the primitive type
	void SetPrimitiveType( MaterialPrimitiveType_t type );
	MaterialPrimitiveType_t GetPrimitiveType() const;

	bool IsDynamic() const { return false; }

protected:
	// Sets the render state.
	[[nodiscard]] bool SetRenderState( int nVertexOffsetInBytes, int nFirstVertexIdx, VertexFormat_t vertexFormat = VERTEX_FORMAT_INVALID );
	// dimhotepus: Name of a buffer a draw of this mesh binds but it lacks, null
	// when it has all of them.
	[[nodiscard]] const char *FindMissingDrawBuffer() const;

	// Is the vertex format valid?
	bool IsValidVertexFormat( VertexFormat_t vertexFormat = VERTEX_FORMAT_INVALID );

	// Locks/ unlocks the vertex buffer
	bool Lock( int nVertexCount, bool bAppend, VertexDesc_t &desc );
	void Unlock( int nVertexCount, VertexDesc_t &desc );

	// Locks/unlocks the index buffer
	// Pass in nFirstIndex=-1 to lock wherever the index buffer is. Pass in a value 
	// >= 0 to specify where to lock.
	int  Lock( bool bReadOnly, int nFirstIndex, int nIndexCount, IndexDesc_t &pIndices );
	void Unlock( int nIndexCount, IndexDesc_t &desc );

	// computes how many primitives we've got
	[[nodiscard]] int NumPrimitives( int nVertexCount, int nIndexCount ) const;

	// Debugging output...
	void SpewMaterialVerts( );

	// Stream source setting methods
	void SetVertexIDStreamState( );
	void SetColorStreamState( );
	void SetVertexStreamState( int nVertOffsetInBytes );
	void SetIndexStreamState( int firstVertexIdx );

	void CheckIndices( CPrimList *pPrim, int numPrimitives );

	// The vertex and index buffers
	CVertexBuffer* m_pVertexBuffer;
	CIndexBuffer* m_pIndexBuffer;

	// The current color mesh (to be bound to stream 1)
	// The vertex offset allows use of a global, shared color mesh VB
	CMeshDX8 *	m_pColorMesh;
	int			m_nColorMeshVertOffsetInBytes;

	CVertexBuffer *m_pFlexVertexBuffer;

	bool   m_bHasFlexVerts;
	int	   m_nFlexVertOffsetInBytes;
	int m_flexVertCount;

	// Primitive type
	MaterialPrimitiveType_t m_Type;

	// Primitive mode
	D3DPRIMITIVETYPE m_Mode;

	// Number of primitives
	unsigned int m_NumIndices;
	unsigned short m_NumVertices;

	// Is it locked?
	bool m_IsVBLocked;
	bool m_IsIBLocked;

	// Used in rendering sub-parts of the mesh
	static CPrimList *s_pPrims;
	static int s_nPrims;
	static unsigned int s_FirstVertex; // Gets reset during CMeshDX8::DrawInternal
	static unsigned int s_NumVertices;
	int	m_FirstIndex;

#ifdef RECORDING
	int	m_LockVertexBufferSize;
	void *m_LockVertexBuffer;
#endif

#if defined( RECORDING ) || defined( CHECK_INDICES )
	void *m_LockIndexBuffer;
	int	m_LockIndexBufferSize;
#endif
	const char *m_pTextureGroupName;

	friend class CMeshMgr; // MESHFIXME
};


//-----------------------------------------------------------------------------
// A little extra stuff for the dynamic version
//-----------------------------------------------------------------------------
class CDynamicMeshDX8 final : public CMeshDX8
{
public:
	// constructor, destructor
	CDynamicMeshDX8();
	~CDynamicMeshDX8();

	// Initializes the dynamic mesh
	void Init( int nBufferId );

	// Sets the vertex format
	virtual void SetVertexFormat( VertexFormat_t format );

	// Resets the state in case of a task switch
	void Reset();

	// Do I have enough room in the buffer?
	[[nodiscard]] bool HasEnoughRoom( int nVertexCount, int nIndexCount ) const;

	// returns the # of indices
	int IndexCount( ) const;

	// Locks the mesh
	void LockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc );

	// Unlocks the mesh
	void UnlockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc );

	// Override vertex + index buffer
	void OverrideVertexBuffer( CVertexBuffer *pStaticVertexBuffer );
	void OverrideIndexBuffer( CIndexBuffer *pStaticIndexBuffer );

	// Do I need to reset the vertex format?
	bool NeedsVertexFormatReset(VertexFormat_t fmt) const;

	// Draws it						   
	void Draw( int nFirstIndex, int nIndexCount );
	void MarkAsDrawn() { m_HasDrawn = true; }
	// Simply draws what's been buffered up immediately, without state change 
	void DrawSinglePassImmediately();

	// Operation to do pre-lock
	void PreLock();

	bool IsDynamic() const { return true; }

private:
	// Resets buffering state
	void ResetVertexAndIndexCounts();

	// Buffer Id
	int m_nBufferId;

	// total queued vertices
	int m_TotalVertices;
	int	m_TotalIndices;

	// the first vertex and index since the last draw
	int m_nFirstVertex;
	int m_FirstIndex;

	// Have we drawn since the last lock?
	bool m_HasDrawn;

	// Any overrides?
	bool m_VertexOverride;
	bool m_IndexOverride;
};


//-----------------------------------------------------------------------------
// A mesh that stores temporary vertex data in the correct format (for modification)
//-----------------------------------------------------------------------------
class CTempMeshDX8 final : public CBaseMeshDX8
{
public:
	// constructor, destructor
	CTempMeshDX8( bool isDynamic );
	~CTempMeshDX8();

	// Sets the material
	virtual void SetVertexFormat( VertexFormat_t format );

	// Locks/unlocks the mesh
	void LockMesh( int nVertexCount, int nIndexCount, MeshDesc_t &desc );
	void UnlockMesh( int nVertexCount, int nIndexCount, MeshDesc_t &desc );

	// Locks mesh for modifying
	virtual void ModifyBeginEx( bool bReadOnly, int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc );
	virtual void ModifyBegin( int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc );
	virtual void ModifyEnd( MeshDesc_t& desc );

	// Number of indices + vertices
	int VertexCount() const;
	virtual int IndexCount() const;
	virtual bool IsDynamic() const;

	// Sets the primitive type
	void SetPrimitiveType( MaterialPrimitiveType_t type );
	MaterialPrimitiveType_t GetPrimitiveType() const;

	// Begins a pass
	void BeginPass( );

	// Draws a single pass
	void RenderPass();

	void HandleLateCreation( IDirect3DDevice9Ex *pD3D ) override
	{ 
		AssertMsg( false, "TBD - CTempMeshDX8::HandleLateCreation()" ); 
	}

	// Draws the entire beast
	void Draw( int nFirstIndex, int nIndexCount );

	virtual void CopyToMeshBuilder( 
		int iStartVert,		// Which vertices to copy.
		int nVerts, 
		int iStartIndex,	// Which indices to copy.
		int nIndices, 
		int indexOffset,	// This is added to each index.
		CMeshBuilder &builder );
private:
	// Selection mode 
	void TestSelection( );
	void XM_CALLCONV ClipTriangle( DirectX::XMFLOAT3* (&ppVert)[3], float zNear, DirectX::FXMMATRIX proj );

	CDynamicMeshDX8 *GetDynamicMesh();

	CUtlVector< unsigned char, CUtlMemoryAligned< unsigned char, 32 > > m_VertexData;
	CUtlVector< unsigned short > m_IndexData;

	unsigned short m_VertexSize;
	MaterialPrimitiveType_t m_Type;
	int m_LockedVerts;
	int m_LockedIndices;
	bool m_IsDynamic;

	// Used in rendering sub-parts of the mesh
	static unsigned int s_NumIndices;
	static unsigned int s_FirstIndex;

#ifdef DBGFLAG_ASSERT
	bool m_Locked;
	bool m_InPass;
#endif
};

//-----------------------------------------------------------------------------
// This is a version that buffers up vertex data so we can blast through it later
//-----------------------------------------------------------------------------
class CBufferedMeshDX8 final : public CBaseMeshDX8
{
public:
	// constructor, destructor
	CBufferedMeshDX8();
	~CBufferedMeshDX8();

	// checks to see if it was rendered..
	void ResetRendered();
	bool WasNotRendered() const;

	// Sets the mesh we're really going to draw into
	void SetMesh( CBaseMeshDX8* pMesh );
	const CBaseMeshDX8* GetMesh() const { return m_pMesh; }

	// Spews the mesh data
	virtual void Spew( int nVertexCount, int nIndexCount, const MeshDesc_t &spewDesc );

	// Sets the vertex format
	virtual void SetVertexFormat( VertexFormat_t format );
	virtual VertexFormat_t GetVertexFormat() const;

	// Sets the morph format
	virtual void SetMorphFormat( MorphFormat_t format );

	// Sets the material
	void SetMaterial( IMaterial *pMaterial );

	// returns the number of indices (should never be called!)
	virtual int IndexCount() const { Assert(0); return 0; }
	virtual MaterialIndexFormat_t IndexFormat() const { Assert(0); return MATERIAL_INDEX_FORMAT_16BIT; }
	virtual bool IsDynamic() const { Assert(0); return true; }
	virtual void BeginCastBuffer( MaterialIndexFormat_t ) { Assert(0); }
	virtual void EndCastBuffer( ) { Assert(0); }
	virtual int GetRoomRemaining() const { Assert(0); return 0; }

	// Locks the mesh
	void LockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc );
	void UnlockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc );

	// Sets the primitive type
	void SetPrimitiveType( MaterialPrimitiveType_t type );
	MaterialPrimitiveType_t GetPrimitiveType( ) const;

	void ValidateData( int nVertexCount, int nIndexCount, const MeshDesc_t & spewDesc );

	void HandleLateCreation( IDirect3DDevice9Ex *pD3D ) override
	{ 
		if ( m_pMesh ) 
		{
			m_pMesh->HandleLateCreation( pD3D ); 
		}
	}

	// Draws it
	void Draw( int nFirstIndex, int nIndexCount );

	// Renders a pass
	void RenderPass();

	// Flushes queued data
	void Flush( );

	void SetFlexMesh( IMesh *pMesh, int nVertexOffsetInBytes );

private:
	// The actual mesh we need to render....
	CBaseMeshDX8* m_pMesh;
	
	// The index of the last vertex (for tristrip fixup)
	unsigned short m_LastIndex;

	// Extra padding indices for tristrips
	unsigned short m_ExtraIndices;

	// Am I currently flushing?
	bool m_IsFlushing;

	// has the dynamic mesh been rendered?
	bool m_WasRendered;

	// Do I need to flush?
	bool m_FlushNeeded;

#ifdef DEBUG_BUFFERED_MESHES
	// for debugging only
	bool m_BufferedStateSet;
	BufferedState_t m_BufferedState;
#endif
};


//-----------------------------------------------------------------------------
// Implementation of the mesh manager
//-----------------------------------------------------------------------------
class CMeshMgr : public IMeshMgr
{
public:
	// constructor, destructor
	CMeshMgr();
	virtual ~CMeshMgr();

	// Initialize, shutdown
	void Init();
	void Shutdown();

	// Task switch...
	void ReleaseBuffers();
	void RestoreBuffers();

	// Releases all dynamic vertex buffers
	void DestroyVertexBuffers();

	// Flushes the dynamic mesh
	void Flush();

	// Flushes the vertex buffers
	void DiscardVertexBuffers();

	// Creates, destroys static meshes
	IMesh *CreateStaticMesh( VertexFormat_t vertexFormat, const char *pTextureBudgetGroup, IMaterial *pMaterial = NULL );
	void DestroyStaticMesh( IMesh *pMesh );

	// Gets at the dynamic mesh	(spoofs it though)
	IMesh *GetDynamicMesh( IMaterial *pMaterial, VertexFormat_t vertexFormat, int nHWSkinBoneCount, bool buffered,
		IMesh *pVertexOverride, IMesh *pIndexOverride );

// -----------------------------------------------------------
// ------------ New Vertex/Index Buffer interface ----------------------------
	// Do we need support for bForceTempMesh and bSoftwareVertexShader?
	// I don't think we use bSoftwareVertexShader anymore. .need to look into bForceTempMesh.
	IVertexBuffer *CreateVertexBuffer( ShaderBufferType_t type, VertexFormat_t fmt, int nVertexCount, const char *pBudgetGroup );
	IIndexBuffer *CreateIndexBuffer( ShaderBufferType_t bufferType, MaterialIndexFormat_t fmt, int nIndexCount, const char *pBudgetGroup );
	void DestroyVertexBuffer( IVertexBuffer * );
	void DestroyIndexBuffer( IIndexBuffer * );
	// Do we need to specify the stream here in the case of locking multiple dynamic VBs on different streams?
	IVertexBuffer *GetDynamicVertexBuffer( int streamID, VertexFormat_t vertexFormat, bool bBuffered = true );
	IIndexBuffer *GetDynamicIndexBuffer( MaterialIndexFormat_t fmt, bool bBuffered = true );
	void BindVertexBuffer( int streamID, IVertexBuffer *pVertexBuffer, int nOffsetInBytes, int nFirstVertex, int nVertexCount, VertexFormat_t fmt, int nRepetitions = 1 );
	void BindIndexBuffer( IIndexBuffer *pIndexBuffer, int nOffsetInBytes );
	void Draw( MaterialPrimitiveType_t primitiveType, int nFirstIndex, int nIndexCount );
// ------------ End ----------------------------
	void RenderPassWithVertexAndIndexBuffers( void );

	VertexFormat_t GetCurrentVertexFormat( void ) const { return m_CurrentVertexFormat; }

	// Gets at the *actual* dynamic mesh
	IMesh*	GetActualDynamicMesh( VertexFormat_t vertexFormat );
	IMesh	*GetFlexMesh();

	// Computes vertex format from a list of ingredients
	VertexFormat_t ComputeVertexFormat( unsigned int flags, 
				int numTexCoords, int *pTexCoordDimensions, int numBoneWeights,
				int userDataSize ) const;

	// Use fat vertices (for tools)
	virtual void UseFatVertices( bool bUseFat );

	// Returns the number of vertices we can render using the dynamic mesh
	virtual void GetMaxToRender( IMesh *pMesh, bool bMaxUntilFlush, int *pMaxVerts, int *pMaxIndices );
	virtual int GetMaxVerticesToRender( IMaterial *pMaterial );
	virtual int GetMaxIndicesToRender( );

	// Returns a vertex buffer appropriate for the flags
	CVertexBuffer *FindOrCreateVertexBuffer( int nDynamicBufferId, VertexFormat_t fmt );
	CIndexBuffer *GetDynamicIndexBuffer();

	// Is the mesh dynamic?
	bool IsDynamicMesh( IMesh *pMesh ) const;
	bool IsBufferedDynamicMesh( IMesh *pMesh ) const;

	// Is the vertex buffer dynamic?
	[[nodiscard]] bool IsDynamicVertexBuffer( IVertexBuffer *pVertexBuffer ) const;

	// Is the index buffer dynamic?
	[[nodiscard]] bool IsDynamicIndexBuffer( IIndexBuffer *pIndexBuffer ) const;

	// Returns the vertex size 
	int VertexFormatSize( VertexFormat_t vertexFormat ) const
	{
		return CVertexBufferBase::VertexFormatSize( vertexFormat );
	}

	// Computes the vertex buffer pointers 
	void ComputeVertexDescription( unsigned char *pBuffer, 
		VertexFormat_t vertexFormat, MeshDesc_t &desc ) const;

	// Returns the number of buffers...
	int BufferCount() const
	{
#ifndef NDEBUG
		return CVertexBuffer::BufferCount() + CIndexBuffer::BufferCount();
#else
		return 0;
#endif
	}

	void SpewLiveStaticMeshes() const override;

	CVertexBuffer *GetVertexIDBuffer();

	IVertexBuffer *GetDynamicVertexBuffer( IMaterial *pMaterial, bool buffered = true );
	IIndexBuffer *GetDynamicIndexBuffer( IMaterial *pMaterial, bool buffered = true );
	virtual void MarkUnusedVertexFields( unsigned int nFlags, int nTexCoordCount, bool *pUnusedTexCoords );

	// dimhotepus: int -> unsigned.
	unsigned UnusedVertexFields() const { return m_nUnusedVertexFields; }
	// dimhotepus: int -> unsigned.
	unsigned UnusedTextureCoords() const { return m_nUnusedTextureCoords; }

	IDirect3DVertexBuffer9 *GetZeroVertexBuffer() const { return m_pZeroVertexBuffer; }

private:
	void SetVertexIDStreamState( );
	void SetColorStreamState( );
	void SetVertexStreamState( int nVertOffsetInBytes, int nVertexStride );
	void SetIndexStreamState( int firstVertexIdx );
	[[nodiscard]] bool SetRenderState( int nVertexOffsetInBytes, int nFirstVertexIdx, VertexFormat_t vertexFormat, int nVertexStride );

	struct VertexBufferLookup_t
	{
		CVertexBuffer*	m_pBuffer;
		int				m_VertexSize;
	};

	void CopyStaticMeshIndexBufferToTempMeshIndexBuffer( CTempMeshDX8 *pDstIndexMesh, CMeshDX8 *pSrcIndexMesh );

	// Cleans up the class
	void CleanUp();

	// Creates, destroys the dynamic index
	void CreateDynamicIndexBuffer();
	void DestroyDynamicIndexBuffer();

	// Creates, destroys the vertexID buffer
	void CreateVertexIDBuffer();
	void DestroyVertexIDBuffer();
	void CreateZeroVertexBuffer();
	void DestroyZeroVertexBuffer();

	// Fills a vertexID buffer
	void FillVertexIDBuffer( CVertexBuffer *pVertexIDBuffer, int nCount );

	// The dynamic index buffer
	CIndexBuffer *m_pDynamicIndexBuffer;

	// A static vertexID buffer
	CVertexBuffer *m_pVertexIDBuffer;

	// The dynamic vertex buffers
	CUtlVector< VertexBufferLookup_t >	m_DynamicVertexBuffers;

	// The buffered mesh
	CBufferedMeshDX8 m_BufferedMesh;

	// The current dynamic mesh
	CDynamicMeshDX8 m_DynamicMesh;
	CDynamicMeshDX8 m_DynamicFlexMesh;

	// The current dynamic vertex buffer
	CVertexBufferDx8 m_DynamicVertexBuffer;

	// The current dynamic index buffer
	CIndexBufferDx8 m_DynamicIndexBuffer;

	// The dynamic mesh temp version (for shaders that modify vertex data)
	CTempMeshDX8 m_DynamicTempMesh;

	// Am I buffering or not?
	bool m_BufferedMode;

	// Using fat vertices?
	bool m_bUseFatVertices;

	CVertexBufferDx8 *m_pCurrentVertexBuffer;
	VertexFormat_t m_CurrentVertexFormat;
	int m_pVertexBufferOffset[MAX_DX8_STREAMS];
	int m_pCurrentVertexStride[MAX_DX8_STREAMS];
	int m_pFirstVertex[MAX_DX8_STREAMS];
	int m_pVertexCount[MAX_DX8_STREAMS];
	CIndexBufferBase *m_pCurrentIndexBuffer;
	int m_nIndexBufferOffset;
	MaterialPrimitiveType_t m_PrimitiveType;
	int m_nFirstIndex;
	int m_nNumIndices;

	unsigned int m_nUnusedVertexFields;
	unsigned int m_nUnusedTextureCoords;

	// 4096 byte static VB containing all-zeros
	s1::win::com::com_ptr<IDirect3DVertexBuffer9> m_pZeroVertexBuffer;

#ifndef NDEBUG
	// dimhotepus: Live static meshes, to name the owners of buffers left at
	// ReleaseResources.  In queued mode CreateStaticMesh runs on the main
	// thread and DestroyStaticMesh (a queued call) on the render thread, and
	// LOCK_SHADERAPI is a no-op.  A fast mutex: a few pointer operations, rare
	// contention.
	mutable CThreadFastMutex m_StaticMeshesMutex;
	std::unordered_set<const CMeshDX8 *> m_StaticMeshes;
#endif
};

//-----------------------------------------------------------------------------
// Singleton...
//-----------------------------------------------------------------------------
static CMeshMgr g_MeshMgr;
IMeshMgr* MeshMgr()
{
	return &g_MeshMgr;
}

//-----------------------------------------------------------------------------
// Tracks stream state and queued data
//-----------------------------------------------------------------------------
static CIndexBuffer *g_pLastIndex = NULL;
static IDirect3DIndexBuffer9 *g_pLastIndexBuffer = NULL;
static CVertexBuffer *g_pLastVertex = NULL;
static IDirect3DVertexBuffer9 *g_pLastVertexBuffer = NULL;
static int g_nLastVertOffsetInBytes = 0;
static int g_nLastVertStride = 0;
static int g_LastVertexIdx = -1;
static CMeshDX8 *g_pLastColorMesh = NULL;
static int g_nLastColorMeshVertOffsetInBytes = 0;
static bool g_bUsingVertexID = false;
static bool g_bFlexMeshStreamSet = false;
static VertexFormat_t g_LastVertexFormat = 0;

static inline void D3DSetStreamSource( unsigned int streamNumber, IDirect3DVertexBuffer9 *pStreamData,
								unsigned int nVertexOffsetInBytes, unsigned int stride )
{
	const HRESULT hr = Dx9Device()->SetStreamSource( streamNumber, pStreamData, nVertexOffsetInBytes, stride );
	if (FAILED(hr))
	{
		Warning( __FUNCTION__ ": IDirect3D9DeviceEx::SetStreamSource(stream_number = %u, stream_data = 0x%p, offset = 0x%x, stride = %u) failed w/e %s.\n",
			streamNumber, pStreamData, nVertexOffsetInBytes, stride,
			s1::win::com::com_error_category().message(hr).c_str() );
	}
}


//-----------------------------------------------------------------------------
// Tracks stream state and queued data
//-----------------------------------------------------------------------------
void Unbind( IDirect3DIndexBuffer9 *pIndexBuffer )
{
}

void Unbind( IDirect3DVertexBuffer9 *pVertexBuffer )
{
}

#ifndef NDEBUG
//-----------------------------------------------------------------------------
// Helpers to count texture coordinates
//-----------------------------------------------------------------------------
static int NumTextureCoordinates( VertexFormat_t vertexFormat )
{
	int nTexCoordCount = 0;
	for ( int i = 0; i < VERTEX_MAX_TEXTURE_COORDINATES; ++i )
	{
		if ( TexCoordSize( i, vertexFormat ) == 0 )
			continue;
		++nTexCoordCount;
	}
	return nTexCoordCount;
}
#endif

//-----------------------------------------------------------------------------
// Makes sure that the render state is always set next time
//-----------------------------------------------------------------------------
static void ResetMeshRenderState()
{
	SafeRelease( &g_pLastIndex );
	g_pLastIndexBuffer = 0;
	g_pLastVertex = 0;
	// dimhotepus: The IVertexBuffer path (SetVertexStreamState) compares these.
	// ResetEx unbinds every stream, and a recreated buffer may get the address of
	// the freed one: left set, binding the new buffer was skipped.
	g_pLastVertexBuffer = 0;
	g_nLastVertStride = 0;
	g_nLastVertOffsetInBytes = 0;
	g_pLastColorMesh = 0;
	g_nLastColorMeshVertOffsetInBytes = 0;
	g_LastVertexIdx = -1;
	g_bUsingVertexID = false;
	g_bFlexMeshStreamSet = false;
	g_LastVertexFormat = 0;
}


//-----------------------------------------------------------------------------
// dimhotepus: Buffers recreated after a real GPU reset (TDR), see IDeviceResetBuffer.
//-----------------------------------------------------------------------------
namespace
{

struct DeviceResetBufferRegistry
{
	CThreadMutex m_Mutex;
	std::unordered_set<IDeviceResetBuffer *> m_Buffers;
};

DeviceResetBufferRegistry &GetDeviceResetBufferRegistry()
{
	// Never destroyed: static meshes may die after static destructors ran.
	static DeviceResetBufferRegistry *s_pRegistry = new DeviceResetBufferRegistry;
	return *s_pRegistry;
}

}  // namespace

void RegisterDeviceResetBuffer( IDeviceResetBuffer *pBuffer )
{
	auto &registry = GetDeviceResetBufferRegistry();
	AUTO_LOCK( registry.m_Mutex );
	registry.m_Buffers.insert( pBuffer );
}

void UnregisterDeviceResetBuffer( IDeviceResetBuffer *pBuffer )
{
	auto &registry = GetDeviceResetBufferRegistry();
	AUTO_LOCK( registry.m_Mutex );
	registry.m_Buffers.erase( pBuffer );
}

void ReleaseDeviceResetBuffers()
{
	// The device keeps references to bound streams / indices: unbind them, so
	// releasing our references really frees the buffers before ResetEx.
	if ( IDirect3DDevice9Ex *pD3D = Dx9Device() )
	{
		D3DCAPS9 caps;
		BitwiseClear( caps );
		const DWORD nMaxStreams = SUCCEEDED( pD3D->GetDeviceCaps( &caps ) ) && caps.MaxStreams
			? caps.MaxStreams
			: 1;

		pD3D->SetIndices( nullptr );
		for ( DWORD i = 0; i < nMaxStreams; ++i )
		{
			pD3D->SetStreamSource( i, nullptr, 0, 0 );
		}
	}

	{
		auto &registry = GetDeviceResetBufferRegistry();
		AUTO_LOCK( registry.m_Mutex );

		for ( IDeviceResetBuffer *pBuffer : registry.m_Buffers )
		{
			pBuffer->ReleaseDeviceBuffer();
		}
	}

	// Cached stream / index bindings point to released buffers.  Outside the
	// registry lock: it may drop the last reference to an index buffer.
	ResetMeshRenderState();
}

void RestoreDeviceResetBuffers( IDirect3DDevice9Ex *pD3D, int &nRestored, int &nFailed, size_t &nUploadedBytes )
{
	nRestored = 0;
	nFailed = 0;
	nUploadedBytes = 0;

	{
		auto &registry = GetDeviceResetBufferRegistry();
		AUTO_LOCK( registry.m_Mutex );

		for ( IDeviceResetBuffer *pBuffer : registry.m_Buffers )
		{
			if ( pBuffer->RestoreDeviceBuffer( pD3D, nUploadedBytes ) )
			{
				++nRestored;
			}
			else
			{
				++nFailed;
			}
		}
	}

	// Cached stream / index bindings point to released buffers.  Outside the
	// registry lock: it may drop the last reference to an index buffer.
	ResetMeshRenderState();
}


//-----------------------------------------------------------------------------
//
// Index Buffer implementations begin here
//
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// Globals
//-----------------------------------------------------------------------------
#ifndef NDEBUG
int CIndexBufferDx8::s_nBufferCount = 0;
#endif


//-----------------------------------------------------------------------------
// Constructor, destructor
//-----------------------------------------------------------------------------
CIndexBufferDx8::CIndexBufferDx8( ShaderBufferType_t bufferType,
	MaterialIndexFormat_t fmt,
	int nIndexCount,
	const char *pBudgetGroupName ) : BaseClass( pBudgetGroupName )
{
	Assert( nIndexCount != 0 );

	// NOTE: MATERIAL_INDEX_FORMAT_UNKNOWN can't be dealt with under dx9
	// because format is bound at buffer creation time. What we'll do 
	// is just arbitrarily choose to use a 16-bit index buffer of the same size	
	if ( fmt == MATERIAL_INDEX_FORMAT_UNKNOWN )
	{
		fmt = MATERIAL_INDEX_FORMAT_16BIT;
		nIndexCount /= 2;
	}

	m_IndexFormat = fmt;
	m_nBufferSize = nIndexCount * IndexSize();
	m_nIndexCount = nIndexCount;
	m_nFirstUnwrittenOffset = 0;
	m_bIsLocked = false;
	m_bIsDynamic = IsDynamicBufferType( bufferType );
	m_bFlush = false;

#ifdef CHECK_INDICES
	m_pShadowIndices = NULL;
	m_pLockIndexBuffer = NULL;
	m_nLockIndexBufferSize = 0;
	m_nLockIndexOffset = 0;
#endif

#ifdef VPROF_ENABLED
	m_nVProfFrame = -1;
#endif

	// dimhotepus: Static buffer contents for GPU reset (TDR) recovery.
	m_pShadow = nullptr;
	m_nShadowLockOffset = 0;
	m_bShadowUploadPending = false;
	if ( !m_bIsDynamic && m_nBufferSize > 0 )
	{
		m_pShadow = ( byte * )MemAlloc_AllocAligned( m_nBufferSize, 16 );
		memset( m_pShadow, 0, m_nBufferSize );
	}
	RegisterDeviceResetBuffer( this );
}

CIndexBufferDx8::~CIndexBufferDx8()
{
	// dimhotepus: A GPU reset must not reach a destroyed buffer.
	UnregisterDeviceResetBuffer( this );

	Free();

	// dimhotepus: Static buffer shadow for GPU reset (TDR) recovery.
	if ( m_pShadow )
	{
		MemAlloc_FreeAligned( m_pShadow );
		m_pShadow = nullptr;
	}
}


//-----------------------------------------------------------------------------
// Returns the index size
//-----------------------------------------------------------------------------
inline int CIndexBufferDx8::IndexSize() const
{
	Assert( m_IndexFormat != MATERIAL_INDEX_FORMAT_UNKNOWN );
	return ( m_IndexFormat == MATERIAL_INDEX_FORMAT_16BIT ) ? 2 : 4;
}


//-----------------------------------------------------------------------------
// Creates, destroys the index buffer
//-----------------------------------------------------------------------------
bool CIndexBufferDx8::Allocate( IDirect3DDevice9Ex *pD3D )
{
#ifdef OSX
	Debugger();
#endif
	Assert( !m_pIndexBuffer );
	m_nFirstUnwrittenOffset = 0;

	// FIXME: This doesn't really work for dynamic buffers; dynamic buffers
	// can't have mixed-type indices in them. Bleah.
	const D3DFORMAT format = ( m_IndexFormat == MATERIAL_INDEX_FORMAT_32BIT ) ? 
		D3DFMT_INDEX32 : D3DFMT_INDEX16;

	DWORD usage = D3DUSAGE_WRITEONLY;
	if ( m_bIsDynamic )
	{
		usage |= D3DUSAGE_DYNAMIC;
	}

	constexpr D3DPOOL pool = D3DPOOL_DEFAULT;

	HRESULT hr = pD3D->CreateIndexBuffer(
		m_nBufferSize,
		usage,
		format,
		pool,
		&m_pIndexBuffer,
		nullptr );
	if ( FAILED( hr ) )
	{
		Assert(false);
		Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreateIndexBuffer(length = %u, usage = 0x%x, format = 0x%x, pool = 0x%x) failed w/e %s. Retrying...\n",
			m_nBufferSize,
			usage,
			format,
			pool,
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
				m_nBufferSize,
				usage,
				format,
				pool,
				&m_pIndexBuffer,
				nullptr);
			if ( FAILED( hr ) )
			{
				Warning( "IDirect3DDevice9Ex::CreateIndexBuffer(length = %u, usage = 0x%x, format = 0x%x, pool = 0x%x) failed w/e %s. Skipping.\n",
					m_nBufferSize,
					usage,
					format,
					pool,
					s1::win::com::com_error_category().message(hr).c_str() );
			}
		}
	}

	if ( FAILED(hr) )
	{
		return false;
	}

	if ( !m_bIsDynamic )
	{
		VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_global_" TEXTURE_GROUP_STATIC_INDEX_BUFFER, 
			COUNTER_GROUP_TEXTURE_GLOBAL, m_nBufferSize );
	}
	else
	{
		VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_global_" TEXTURE_GROUP_DYNAMIC_INDEX_BUFFER, 
			COUNTER_GROUP_TEXTURE_GLOBAL, m_nBufferSize );
	}

#ifdef CHECK_INDICES
	Assert ( !m_pShadowIndices );
	m_pShadowIndices = new unsigned char[ m_nBufferSize ];
	memset( m_pShadowIndices, 0xFF, m_nBufferSize );
#endif // CHECK_INDICES

#ifndef NDEBUG
	++s_nBufferCount;
#endif

	return true;
}

void CIndexBufferDx8::Free()
{
// FIXME:	Unlock(0);
	if ( m_pIndexBuffer )
	{
#ifndef NDEBUG
		--s_nBufferCount;
#endif

		m_pIndexBuffer.Release();

		if ( !m_bIsDynamic )
		{
			VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_global_" TEXTURE_GROUP_STATIC_INDEX_BUFFER, 
				COUNTER_GROUP_TEXTURE_GLOBAL, - m_nBufferSize );
		}
		else
		{
			VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_global_" TEXTURE_GROUP_DYNAMIC_INDEX_BUFFER, 
				COUNTER_GROUP_TEXTURE_GLOBAL, - m_nBufferSize );
		}
	}

#ifdef CHECK_INDICES
	if ( m_pShadowIndices )
	{
		delete[] m_pShadowIndices;
		m_pShadowIndices = NULL;
	}
#endif // CHECK_INDICES
}


//-----------------------------------------------------------------------------
// Index buffer information
//-----------------------------------------------------------------------------
int CIndexBufferDx8::IndexCount( ) const
{
	Assert( !m_bIsDynamic );
	return m_nIndexCount;
}

MaterialIndexFormat_t CIndexBufferDx8::IndexFormat() const
{
	Assert( !m_bIsDynamic );
	return m_IndexFormat;
}


//-----------------------------------------------------------------------------
// Returns true if the buffer is dynamic
//-----------------------------------------------------------------------------
bool CIndexBufferDx8::IsDynamic() const
{
	return m_bIsDynamic;
}


//-----------------------------------------------------------------------------
// Only used by dynamic buffers, indicates the next lock should perform a discard.
//-----------------------------------------------------------------------------
void CIndexBufferDx8::Flush()
{
	// dimhotepus: The GPU reset writes m_bFlush on the render thread.
	AUTO_LOCK( m_ResetMutex );

	// This strange-looking line makes a flush only occur if the buffer is dynamic.
	m_bFlush = m_bIsDynamic;
}


//-----------------------------------------------------------------------------
// Returns the D3D buffer
//-----------------------------------------------------------------------------
IDirect3DIndexBuffer9* CIndexBufferDx8::GetDx9Buffer()
{
	// dimhotepus: Another thread may allocate it in Lock right now.  Only the
	// device thread frees it (GPU reset), so the pointer stays valid for it.
	AUTO_LOCK( m_ResetMutex );

	// dimhotepus: Static buffer filled while the device was unusable (or whose
	// upload failed): upload it now, binding it on the device thread.  Not from
	// another thread (queued material system delegates bound buffer draws to
	// the main thread), nor during a lock in progress: the next bind does it.
	if ( m_bShadowUploadPending && !m_bIsLocked && g_pShaderUtil->IsRenderThreadSafe() &&
		 !g_pShaderDeviceDx8->IsDeviceUnusable() )
	{
		UploadPendingShadow();
	}
	return m_pIndexBuffer;
}

void CIndexBufferDx8::UploadPendingShadow()
{
	Assert( m_pShadow );

	// One attempt: a failure (warned, asserts on creation) is not retried at
	// every bind of every frame.  The GPU reset restore uploads it again.
	m_bShadowUploadPending = false;

	if ( m_pIndexBuffer )
	{
		static_cast<void>( UploadShadow( 0, m_nBufferSize ) );
		return;
	}

	size_t nUploadedBytes = 0;
	static_cast<void>( AllocateDeviceBuffer( Dx9Device(), nUploadedBytes ) );
}


//-----------------------------------------------------------------------------
// dimhotepus: Static buffer shadow and GPU reset (TDR) support
//-----------------------------------------------------------------------------
bool CIndexBufferDx8::UploadShadow( int nOffset, int nBytes )
{
	Assert( m_pShadow && nOffset >= 0 && nOffset + nBytes <= m_nBufferSize );
	if ( nOffset < 0 || nOffset >= m_nBufferSize )
		return false;
	nBytes = min( nBytes, m_nBufferSize - nOffset );
	if ( !m_pIndexBuffer || nBytes <= 0 )
		return false;

	void *pWritePtr = nullptr;
	const HRESULT hr = m_pIndexBuffer->Lock( nOffset, nBytes, &pWritePtr, D3DLOCK_NOSYSLOCK );
	if ( FAILED( hr ) || !pWritePtr )
	{
		Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
			nOffset,
			nBytes,
			D3DLOCK_NOSYSLOCK,
			s1::win::com::com_error_category().message(hr).c_str() );
		return false;
	}

	memcpy( pWritePtr, m_pShadow + nOffset, nBytes );

	const HRESULT hr2 = m_pIndexBuffer->Unlock();
	if ( FAILED( hr2 ) )
	{
		Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::Unlock() failed w/e %s.\n",
			s1::win::com::com_error_category().message(hr2).c_str() );
		return false;
	}
	return true;
}

bool CIndexBufferDx8::AllocateDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes )
{
	Assert( !m_pIndexBuffer );

	// Allocate resets the append offset, static contents stay where they are.
	const int nFirstUnwrittenOffset = m_nFirstUnwrittenOffset;
	if ( !Allocate( pD3D ) )
	{
		if ( m_pShadow )
		{
			m_nFirstUnwrittenOffset = nFirstUnwrittenOffset;
		}
		return false;
	}

	if ( m_pShadow )
	{
		m_nFirstUnwrittenOffset = nFirstUnwrittenOffset;

#ifdef CHECK_INDICES
		if ( m_pShadowIndices )
		{
			memcpy( m_pShadowIndices, m_pShadow, m_nBufferSize );
		}
#endif

		if ( UploadShadow( 0, m_nBufferSize ) )
		{
			nUploadedBytes += static_cast<size_t>( m_nBufferSize );
			m_bShadowUploadPending = false;
		}
	}
	return true;
}

void CIndexBufferDx8::ReleaseDeviceBuffer()
{
	AUTO_LOCK( m_ResetMutex );

	// A dynamic buffer locked by another thread is being written right now.  The
	// next reset attempt frees it (ResetEx fails until then).
	if ( !m_pShadow && m_bIsLocked )
		return;

	// Static buffers keep the append offset, the shadow keeps the contents.
	// Dynamic ones are allocated by the next lock (offset 0, discard).
	const int nFirstUnwrittenOffset = m_nFirstUnwrittenOffset;
	Free();
	m_nFirstUnwrittenOffset = m_pShadow ? nFirstUnwrittenOffset : 0;
	m_bFlush = false;
	// dimhotepus: The contents went with the D3D buffer: the restore uploads the
	// shadow, or, when it fails, the next bind tries once more (GetDx9Buffer).
	m_bShadowUploadPending = m_pShadow != nullptr;
}

bool CIndexBufferDx8::RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes )
{
	AUTO_LOCK( m_ResetMutex );

	// Dynamic buffers are allocated by the next lock.
	if ( !m_pShadow )
		return true;

	// Created on the old device after the release: dead.
	ReleaseDeviceBuffer();

	return AllocateDeviceBuffer( pD3D, nUploadedBytes );
}


//-----------------------------------------------------------------------------
// Returns a shadowed index, for validation
//-----------------------------------------------------------------------------
#ifdef CHECK_INDICES
unsigned short CIndexBufferDx8::GetShadowIndex( int i ) const
{
	Assert( i >= 0 && i < m_nIndexCount );
	Assert( m_IndexFormat == MATERIAL_INDEX_FORMAT_16BIT );
	// dimhotepus: Static buffers keep their indices in the shadow, which exists
	// without a D3D buffer too (no validation copy then).
	const unsigned char *const pIndices = m_pShadow ? m_pShadow : m_pShadowIndices;
	Assert( pIndices );

	unsigned short index = 0;
	static_assert( sizeof( index ) == 2, "Validation reads 16 bit indices (format asserted above)." );
	if ( pIndices )
	{
		memcpy( &index, pIndices + i * IndexSize(), sizeof( index ) );
	}
	return index;
}
#endif // CHECK_INDICES


//-----------------------------------------------------------------------------
// Used to measure how much static buffer memory is touched each frame 
//-----------------------------------------------------------------------------
void CIndexBufferDx8::HandlePerFrameTextureStats( int nFrame )
{
#ifdef VPROF_ENABLED
	if ( m_nVProfFrame != nFrame && !m_bIsDynamic )
	{
		m_nVProfFrame = nFrame;
		VPROF_INCREMENT_GROUP_COUNTER( "TexGroup_frame_" TEXTURE_GROUP_STATIC_INDEX_BUFFER, 
			COUNTER_GROUP_TEXTURE_PER_FRAME, m_nBufferSize );
	}
#endif
}


//-----------------------------------------------------------------------------
// Casts a dynamic buffer to be a particular index type
//-----------------------------------------------------------------------------
void CIndexBufferDx8::BeginCastBuffer( MaterialIndexFormat_t format )
{
	// NOTE: This should have no effect under Dx9, since we can't recast index buffers.
	Assert( format != MATERIAL_INDEX_FORMAT_UNKNOWN );
	Assert( m_bIsDynamic && ( m_IndexFormat == format ) );
}

void CIndexBufferDx8::EndCastBuffer( )
{
	// NOTE: This should have no effect under Dx9, since we can't recast index buffers.
}

int CIndexBufferDx8::GetRoomRemaining() const
{ 
	return ( m_nBufferSize - m_nFirstUnwrittenOffset ) / IndexSize();
}


//-----------------------------------------------------------------------------
// Locks/unlocks the index buffer
//-----------------------------------------------------------------------------
bool CIndexBufferDx8::Lock( int nMaxIndexCount, bool bAppend, IndexDesc_t &desc )
{
	Assert( !m_bIsLocked && ( nMaxIndexCount != 0 ) && ( nMaxIndexCount <= m_nIndexCount ) );
	Assert( m_IndexFormat != MATERIAL_INDEX_FORMAT_UNKNOWN );

	// FIXME: Why do we need to sync matrices now?
	ShaderUtil()->SyncMatrices();
	g_ShaderMutex.Lock();
	// dimhotepus: No GPU reset of this buffer while locking it.
	m_ResetMutex.Lock();

	VPROF( "CIndexBufferX8::Lock" );

	void *pLockedData = NULL;
	HRESULT hr;
	int nMemoryRequired;
	bool bHasEnoughMemory;
	UINT nLockFlags;

	// This can happen if the buffer was locked but a type wasn't bound
	if ( m_IndexFormat == MATERIAL_INDEX_FORMAT_UNKNOWN )
		goto indexBufferLockFailed;

	// Just give the app crap buffers to fill up while we're suppressed...
	// dimhotepus: Dynamic buffers only.  Static ones always fill their shadow,
	// the D3D buffer gets it when the device is usable (see GetDx9Buffer):
	// dropped, buffers locked while occluded / during a GPU reset stayed empty.
	if ( ( m_bIsDynamic && g_pShaderDeviceDx8->IsDeactivated() ) || ( nMaxIndexCount == 0 ) )
		goto indexBufferLockFailed;

	// Did we ask for something too large?
	if ( nMaxIndexCount > m_nIndexCount )
	{
		Warning( "Too many indices for index buffer. . tell a programmer (%d>%d)\n", nMaxIndexCount, m_nIndexCount );
		goto indexBufferLockFailed;
	}

	// We might not have a buffer owing to alt-tab type stuff
	// dimhotepus: Not for a static buffer on an unusable device: it fills the
	// shadow, GetDx9Buffer creates the D3D buffer later.
	if ( !m_pIndexBuffer && !( m_pShadow && g_pShaderDeviceDx8->IsDeviceUnusable() ) )
	{
		// dimhotepus: Static buffers get their shadow back (GPU reset, failed restore).
		// A static one whose creation fails keeps writing the shadow: the next
		// bind (GetDx9Buffer) or the GPU reset restore creates it, the data
		// is not lost.
		size_t nUploadedBytes = 0;
		if ( !AllocateDeviceBuffer( Dx9Device(), nUploadedBytes ) && !m_pShadow )
			goto indexBufferLockFailed;
	}

	// Check to see if we have enough memory 
	nMemoryRequired = nMaxIndexCount * IndexSize();
	bHasEnoughMemory = ( m_nFirstUnwrittenOffset + nMemoryRequired <= m_nBufferSize );

	nLockFlags = D3DLOCK_NOSYSLOCK;
	if ( bAppend )
	{
		// Can't have the first lock after a flush be an appending lock
		Assert( !m_bFlush );

		// If we're appending and we don't have enough room, then puke!
		if ( !bHasEnoughMemory || m_bFlush )
			goto indexBufferLockFailed;
		nLockFlags |= ( m_nFirstUnwrittenOffset == 0 ) ? D3DLOCK_DISCARD : D3DLOCK_NOOVERWRITE;
	}
	else
	{
		// If we're not appending, no overwrite unless we don't have enough room
		// If we're a static buffer, always discard if we're not appending
		if ( !m_bFlush && bHasEnoughMemory && m_bIsDynamic )
		{
			nLockFlags |= ( m_nFirstUnwrittenOffset == 0 ) ? D3DLOCK_DISCARD : D3DLOCK_NOOVERWRITE;
		}
		else
		{
			if ( m_bIsDynamic )
			{
				nLockFlags |= D3DLOCK_DISCARD;
			}
			m_nFirstUnwrittenOffset = 0;
			m_bFlush = false;
		}
	}

	if ( m_pShadow )
	{
		// dimhotepus: Static buffer: write into the shadow, unlock uploads it.
		pLockedData = m_pShadow + m_nFirstUnwrittenOffset;
		m_nShadowLockOffset = m_nFirstUnwrittenOffset;
	}
	else
	{
		hr = m_pIndexBuffer->Lock(
			m_nFirstUnwrittenOffset,
			nMemoryRequired,
			&pLockedData,
			nLockFlags );
		if (FAILED(hr))
		{
			Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
				m_nFirstUnwrittenOffset,
				nMemoryRequired,
				nLockFlags,
				s1::win::com::com_error_category().message(hr).c_str() );
			goto indexBufferLockFailed;
		}
	}

	desc.m_pIndices = (unsigned short*)( pLockedData );
	desc.m_nIndexSize = size_cast<unsigned char>( IndexSize() >> 1 );
	if ( g_pHardwareConfig->SupportsStreamOffset() )
	{
		desc.m_nFirstIndex = 0;
		desc.m_nOffset = m_nFirstUnwrittenOffset;
	}
	else
	{
		desc.m_nFirstIndex = m_nFirstUnwrittenOffset / IndexSize();
		Assert( (int)( desc.m_nFirstIndex * IndexSize() ) == m_nFirstUnwrittenOffset );
		desc.m_nOffset = 0;
	}
	m_bIsLocked = true;

#ifdef CHECK_INDICES
	m_nLockIndexBufferSize = nMemoryRequired;
	m_pLockIndexBuffer = desc.m_pIndices;
	m_nLockIndexOffset = m_nFirstUnwrittenOffset;
#endif // CHECK_INDICES

	// dimhotepus: Pairs the m_ResetMutex lock at the top of Lock.
	m_ResetMutex.Unlock();
	return true;

indexBufferLockFailed:
	// dimhotepus: Pairs the m_ResetMutex lock at the top of Lock.
	m_ResetMutex.Unlock();
	g_ShaderMutex.Unlock();

	// Set up a bogus index descriptor
	desc.m_pIndices = g_nScratchIndexBuffer;
	desc.m_nIndexSize = 0;
	desc.m_nFirstIndex = 0;
	desc.m_nOffset = 0;
	return false;
}

void CIndexBufferDx8::Unlock( int nWrittenIndexCount, IndexDesc_t &desc )
{
	Assert( nWrittenIndexCount <= m_nIndexCount );

	// NOTE: This can happen if another application finishes
	// initializing during the construction of a mesh
	if ( !m_bIsLocked )
		return;

	// dimhotepus: No GPU reset of this buffer while unlocking it.
	m_ResetMutex.Lock();

#ifdef CHECK_INDICES
	// dimhotepus: No validation copy without a D3D buffer (static buffer locked
	// while the device was unusable), allocation makes it from the shadow.
	if ( m_pShadowIndices )
	{
		memcpy( m_pShadowIndices + m_nLockIndexOffset, m_pLockIndexBuffer, nWrittenIndexCount * IndexSize() );
	}
#endif // CHECK_INDICES

	if ( m_pShadow )
	{
		// dimhotepus: Static buffer: upload what was written into the shadow.
		// Not uploaded (device unusable, no D3D buffer yet, failed): the whole
		// shadow goes up when bound next (GetDx9Buffer) or by the GPU reset.
		const int nWrittenBytes = nWrittenIndexCount * IndexSize();
		if ( nWrittenBytes > 0 &&
			 ( g_pShaderDeviceDx8->IsDeviceUnusable() ||
			   !UploadShadow( m_nShadowLockOffset, nWrittenBytes ) ) )
		{
			m_bShadowUploadPending = true;
		}
	}
	else if ( m_pIndexBuffer )
	{
		const HRESULT hr = m_pIndexBuffer->Unlock();
		if (FAILED(hr))
		{
			Assert(false);
			Warning( __FUNCTION__ ": IDirect3DIndexBuffer9::Unlock() failed w/e %s.\n",
				s1::win::com::com_error_category().message(hr).c_str() );
		}
	}

	m_nFirstUnwrittenOffset += nWrittenIndexCount * IndexSize();
	m_bIsLocked = false;
	// dimhotepus: Pairs the m_ResetMutex lock at the top of Unlock.
	m_ResetMutex.Unlock();
	g_ShaderMutex.Unlock();
}


//-----------------------------------------------------------------------------
//
// Vertex Buffer implementations begin here
//
//-----------------------------------------------------------------------------


//-----------------------------------------------------------------------------
// globals
//-----------------------------------------------------------------------------
#ifndef NDEBUG
int CVertexBufferDx8::s_nBufferCount = 0;
#endif


//-----------------------------------------------------------------------------
// constructor
//-----------------------------------------------------------------------------
CVertexBufferDx8::CVertexBufferDx8(	ShaderBufferType_t type,
	VertexFormat_t fmt,
	int nVertexCount,
	const char *pBudgetGroupName ) : BaseClass( pBudgetGroupName )
{
//	Debugger();
	Assert( nVertexCount != 0 );

	m_VertexFormat = fmt;
	m_nVertexCount = ( fmt == VERTEX_FORMAT_UNKNOWN ) ? 0 : nVertexCount;
	m_nBufferSize = ( fmt == VERTEX_FORMAT_UNKNOWN ) ? nVertexCount : nVertexCount * VertexSize();
	m_nFirstUnwrittenOffset = 0;
	m_bIsLocked = false;
	m_bIsDynamic = ( type == SHADER_BUFFER_TYPE_DYNAMIC ) || ( type == SHADER_BUFFER_TYPE_DYNAMIC_TEMP );
	m_bFlush = false;

#ifdef VPROF_ENABLED
	if ( !m_bIsDynamic )
	{
		char name[256];
		V_strcpy_safe( name, "TexGroup_global_" );
		V_strcat_safe( name, pBudgetGroupName, sizeof(name) );
		m_pGlobalCounter = g_VProfCurrentProfile.FindOrCreateCounter( name, COUNTER_GROUP_TEXTURE_GLOBAL );

		V_strcpy_safe( name, "TexGroup_frame_" );
		V_strcat_safe( name, pBudgetGroupName, sizeof(name) );
		m_pFrameCounter = g_VProfCurrentProfile.FindOrCreateCounter( name, COUNTER_GROUP_TEXTURE_PER_FRAME );
	}
	else
	{
		m_pGlobalCounter = g_VProfCurrentProfile.FindOrCreateCounter( "TexGroup_global_" TEXTURE_GROUP_DYNAMIC_VERTEX_BUFFER, COUNTER_GROUP_TEXTURE_GLOBAL );
		m_pFrameCounter = NULL;
	}
	m_nVProfFrame = -1;
#endif

	// dimhotepus: Static buffer contents for GPU reset (TDR) recovery.
	m_pShadow = nullptr;
	m_nShadowLockOffset = 0;
	m_bShadowUploadPending = false;
	if ( !m_bIsDynamic && m_nBufferSize > 0 )
	{
		m_pShadow = ( byte * )MemAlloc_AllocAligned( m_nBufferSize, 16 );
		memset( m_pShadow, 0, m_nBufferSize );
	}
	RegisterDeviceResetBuffer( this );
}

CVertexBufferDx8::~CVertexBufferDx8()
{
	// dimhotepus: A GPU reset must not reach a destroyed buffer.
	UnregisterDeviceResetBuffer( this );

	Free();

	// dimhotepus: Static buffer shadow for GPU reset (TDR) recovery.
	if ( m_pShadow )
	{
		MemAlloc_FreeAligned( m_pShadow );
		m_pShadow = nullptr;
	}
}


//-----------------------------------------------------------------------------
// Returns the vertex size
//-----------------------------------------------------------------------------
inline int CVertexBufferDx8::VertexSize() const
{
	Assert( m_VertexFormat != VERTEX_FORMAT_UNKNOWN );
	return VertexFormatSize( m_VertexFormat );
}

//-----------------------------------------------------------------------------
// Creates, destroys the vertex buffer
//-----------------------------------------------------------------------------
bool CVertexBufferDx8::Allocate( IDirect3DDevice9Ex *pD3D )
{
	Assert( !m_pVertexBuffer );
	m_nFirstUnwrittenOffset = 0;

#if defined(IS_WINDOWS_PC) && defined(SHADERAPIDX9)
	D3DPOOL pool = D3DPOOL_DEFAULT;
#else
	D3DPOOL pool = D3DPOOL_MANAGED;
#endif

	DWORD usage = D3DUSAGE_WRITEONLY;
	if ( m_bIsDynamic )
	{
		usage |= D3DUSAGE_DYNAMIC;
		pool = D3DPOOL_DEFAULT;
		// Dynamic meshes should never be compressed (slows down writing to them)
		Assert( CompressionType( GetVertexFormat() ) == VERTEX_COMPRESSION_NONE );
	}

	HRESULT hr = pD3D->CreateVertexBuffer( 
		m_nBufferSize,
		usage,
		0,
		pool,
		&m_pVertexBuffer,
		nullptr );
	if ( FAILED( hr ) )
	{
		Assert(false);
		Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreateVertexBuffer(length = %u, usage = 0x%x, format = 0x%x, pool = 0x%x) failed w/e %s. Retrying...\n",
			m_nBufferSize,
			usage,
			0,
			pool,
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
				usage,
				0,
				pool,
				&m_pVertexBuffer,
				nullptr );
			if ( FAILED( hr ) )
			{
				Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreateVertexBuffer(length = %u, usage = 0x%x, format = 0x%x, pool = 0x%x) failed w/e %s. Skipping.\n",
					m_nBufferSize,
					usage,
					0,
					pool,
					s1::win::com::com_error_category().message(hr).c_str() );
				return false;
			}
		}
	}

	// dimhotepus: Any other creation failure left no buffer, do not track / lock it.
	if ( !m_pVertexBuffer )
	{
		return false;
	}

	// Track VB allocations
	g_VBAllocTracker->CountVB( m_pVertexBuffer, m_bIsDynamic, m_nBufferSize, VertexSize(), GetVertexFormat() );

#ifdef VPROF_ENABLED
	if ( !m_bIsDynamic )
	{
		Assert( m_pGlobalCounter );
		*m_pGlobalCounter += m_nBufferSize;
	}
#endif

#ifndef NDEBUG
	++s_nBufferCount;
#endif

	return true;
}

void CVertexBufferDx8::Free()
{
	// FIXME:	Unlock(0);
	if ( m_pVertexBuffer )
	{
#ifndef NDEBUG
		--s_nBufferCount;
#endif

		// Track VB allocations
		g_VBAllocTracker->UnCountVB( m_pVertexBuffer );

#ifdef VPROF_ENABLED
		if ( !m_bIsDynamic )
		{
			Assert( m_pGlobalCounter );
			*m_pGlobalCounter -= m_nBufferSize;
		}
#endif

		m_pVertexBuffer.Release();
	}
}


//-----------------------------------------------------------------------------
// Vertex buffer information
//-----------------------------------------------------------------------------
int CVertexBufferDx8::VertexCount() const
{
	Assert( !m_bIsDynamic );
	return m_nVertexCount;
}

VertexFormat_t CVertexBufferDx8::GetVertexFormat() const
{
	Assert( !m_bIsDynamic );
	return m_VertexFormat;
}


//-----------------------------------------------------------------------------
// Returns true if the buffer is dynamic
//-----------------------------------------------------------------------------
bool CVertexBufferDx8::IsDynamic() const
{
	return m_bIsDynamic;
}


//-----------------------------------------------------------------------------
// Only used by dynamic buffers, indicates the next lock should perform a discard.
//-----------------------------------------------------------------------------
void CVertexBufferDx8::Flush()
{
	// dimhotepus: The GPU reset writes m_bFlush on the render thread.
	AUTO_LOCK( m_ResetMutex );

	// This strange-looking line makes a flush only occur if the buffer is dynamic.
	m_bFlush = m_bIsDynamic;
}


//-----------------------------------------------------------------------------
// Returns the D3D buffer
//-----------------------------------------------------------------------------
IDirect3DVertexBuffer9* CVertexBufferDx8::GetDx9Buffer()
{
	// dimhotepus: Another thread may allocate it in Lock right now.  Only the
	// device thread frees it (GPU reset), so the pointer stays valid for it.
	AUTO_LOCK( m_ResetMutex );

	// dimhotepus: Static buffer filled while the device was unusable (or whose
	// upload failed): upload it now, binding it on the device thread.  Not from
	// another thread (queued material system delegates bound buffer draws to
	// the main thread), nor during a lock in progress: the next bind does it.
	if ( m_bShadowUploadPending && !m_bIsLocked && g_pShaderUtil->IsRenderThreadSafe() &&
		 !g_pShaderDeviceDx8->IsDeviceUnusable() )
	{
		UploadPendingShadow();
	}
	return m_pVertexBuffer;
}

void CVertexBufferDx8::UploadPendingShadow()
{
	Assert( m_pShadow );

	// One attempt: a failure (warned, asserts on creation) is not retried at
	// every bind of every frame.  The GPU reset restore uploads it again.
	m_bShadowUploadPending = false;

	if ( m_pVertexBuffer )
	{
		static_cast<void>( UploadShadow( 0, m_nBufferSize ) );
		return;
	}

	size_t nUploadedBytes = 0;
	static_cast<void>( AllocateDeviceBuffer( Dx9Device(), nUploadedBytes ) );
}


//-----------------------------------------------------------------------------
// dimhotepus: Static buffer shadow and GPU reset (TDR) support
//-----------------------------------------------------------------------------
bool CVertexBufferDx8::UploadShadow( int nOffset, int nBytes )
{
	Assert( m_pShadow && nOffset >= 0 && nOffset + nBytes <= m_nBufferSize );
	if ( nOffset < 0 || nOffset >= m_nBufferSize )
		return false;
	nBytes = min( nBytes, m_nBufferSize - nOffset );
	if ( !m_pVertexBuffer || nBytes <= 0 )
		return false;

	void *pWritePtr = nullptr;
	const HRESULT hr = m_pVertexBuffer->Lock( nOffset, nBytes, &pWritePtr, D3DLOCK_NOSYSLOCK );
	if ( FAILED( hr ) || !pWritePtr )
	{
		Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
			nOffset,
			nBytes,
			D3DLOCK_NOSYSLOCK,
			s1::win::com::com_error_category().message(hr).c_str() );
		return false;
	}

	memcpy( pWritePtr, m_pShadow + nOffset, nBytes );

	const HRESULT hr2 = m_pVertexBuffer->Unlock();
	if ( FAILED( hr2 ) )
	{
		Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Unlock() failed w/e %s.\n",
			s1::win::com::com_error_category().message(hr2).c_str() );
		return false;
	}
	return true;
}

bool CVertexBufferDx8::AllocateDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes )
{
	Assert( !m_pVertexBuffer );

	// Allocate resets the append offset, static contents stay where they are.
	const int nFirstUnwrittenOffset = m_nFirstUnwrittenOffset;
	if ( !Allocate( pD3D ) )
	{
		if ( m_pShadow )
		{
			m_nFirstUnwrittenOffset = nFirstUnwrittenOffset;
		}
		return false;
	}

	if ( m_pShadow )
	{
		m_nFirstUnwrittenOffset = nFirstUnwrittenOffset;

		if ( UploadShadow( 0, m_nBufferSize ) )
		{
			nUploadedBytes += static_cast<size_t>( m_nBufferSize );
			m_bShadowUploadPending = false;
		}
	}
	return true;
}

void CVertexBufferDx8::ReleaseDeviceBuffer()
{
	AUTO_LOCK( m_ResetMutex );

	// A dynamic buffer locked by another thread is being written right now.  The
	// next reset attempt frees it (ResetEx fails until then).
	if ( !m_pShadow && m_bIsLocked )
		return;

	// Static buffers keep the append offset, the shadow keeps the contents.
	// Dynamic ones are allocated by the next lock (offset 0, discard).
	const int nFirstUnwrittenOffset = m_nFirstUnwrittenOffset;
	Free();
	m_nFirstUnwrittenOffset = m_pShadow ? nFirstUnwrittenOffset : 0;
	m_bFlush = false;
	// dimhotepus: The contents went with the D3D buffer: the restore uploads the
	// shadow, or, when it fails, the next bind tries once more (GetDx9Buffer).
	m_bShadowUploadPending = m_pShadow != nullptr;
}

bool CVertexBufferDx8::RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes )
{
	AUTO_LOCK( m_ResetMutex );

	// Dynamic buffers are allocated by the next lock.
	if ( !m_pShadow )
		return true;

	// Created on the old device after the release: dead.
	ReleaseDeviceBuffer();

	return AllocateDeviceBuffer( pD3D, nUploadedBytes );
}


//-----------------------------------------------------------------------------
// Casts a dynamic buffer to be a particular vertex type
//-----------------------------------------------------------------------------
void CVertexBufferDx8::BeginCastBuffer( VertexFormat_t format )
{
	// dimhotepus: Fix vertex format check.
	Assert( format != VERTEX_FORMAT_UNKNOWN );
	Assert( m_bIsDynamic && ( m_VertexFormat == 0 || m_VertexFormat == format ) );
	if ( !m_bIsDynamic )
		return;

	m_VertexFormat = format;
	int nVertexSize = VertexSize();
	m_nVertexCount = m_nBufferSize / nVertexSize;

	// snap current position up to the next position based on expected size
	// so append can safely guarantee nooverwrite regardless of a format growth or shrinkage 
	if ( !g_pHardwareConfig->SupportsStreamOffset() )
	{
		m_nFirstUnwrittenOffset = ( m_nFirstUnwrittenOffset + nVertexSize - 1 ) / nVertexSize;
		m_nFirstUnwrittenOffset *= nVertexSize;
		if ( m_nFirstUnwrittenOffset > m_nBufferSize )
		{
			m_nFirstUnwrittenOffset = m_nBufferSize;
		}
	}
}

void CVertexBufferDx8::EndCastBuffer( )
{
	Assert( m_bIsDynamic && m_VertexFormat != 0 );
	if ( !m_bIsDynamic )
		return;
	m_VertexFormat = 0;
	m_nVertexCount = 0;
}


//-----------------------------------------------------------------------------
// Returns the number of vertices we can still write into the buffer
//-----------------------------------------------------------------------------
int CVertexBufferDx8::GetRoomRemaining() const
{ 
	return ( m_nBufferSize - m_nFirstUnwrittenOffset ) / VertexSize();
}


//-----------------------------------------------------------------------------
// Locks/unlocks the vertex buffer mesh
//-----------------------------------------------------------------------------
bool CVertexBufferDx8::Lock( int nMaxVertexCount, bool bAppend, VertexDesc_t &desc )
{
	Assert( !m_bIsLocked && ( nMaxVertexCount != 0 ) && ( nMaxVertexCount <= m_nVertexCount ) );
	Assert( m_VertexFormat != VERTEX_FORMAT_UNKNOWN );

	// FIXME: Why do we need to sync matrices now?
	ShaderUtil()->SyncMatrices();
	g_ShaderMutex.Lock();
	// dimhotepus: No GPU reset of this buffer while locking it.
	m_ResetMutex.Lock();

	VPROF( "CVertexBufferDx8::Lock" );		

	void *pLockedData = NULL;
	HRESULT hr;
	int nMemoryRequired;
	bool bHasEnoughMemory;
	UINT nLockFlags;

	// This can happen if the buffer was locked but a type wasn't bound
	if ( m_VertexFormat == VERTEX_FORMAT_UNKNOWN )
		goto vertexBufferLockFailed;

	// Just give the app crap buffers to fill up while we're suppressed...
	// dimhotepus: Dynamic buffers only.  Static ones always fill their shadow,
	// the D3D buffer gets it when the device is usable (see GetDx9Buffer):
	// dropped, buffers locked while occluded / during a GPU reset stayed empty.
	if ( ( m_bIsDynamic && g_pShaderDeviceDx8->IsDeactivated() ) || ( nMaxVertexCount == 0 ) )
		goto vertexBufferLockFailed;

	// Did we ask for something too large?
	if ( nMaxVertexCount > m_nVertexCount )
	{
		Warning( "Too many vertices for vertex buffer. . tell a programmer (%d>%d)\n", nMaxVertexCount, m_nVertexCount );
		goto vertexBufferLockFailed;
	}

	// We might not have a buffer owing to alt-tab type stuff
	// dimhotepus: Not for a static buffer on an unusable device: it fills the
	// shadow, GetDx9Buffer creates the D3D buffer later.
	if ( !m_pVertexBuffer && !( m_pShadow && g_pShaderDeviceDx8->IsDeviceUnusable() ) )
	{
		// dimhotepus: Static buffers get their shadow back (GPU reset, failed restore).
		// A static one whose creation fails keeps writing the shadow: the next
		// bind (GetDx9Buffer) or the GPU reset restore creates it, the data
		// is not lost.
		size_t nUploadedBytes = 0;
		if ( !AllocateDeviceBuffer( Dx9Device(), nUploadedBytes ) && !m_pShadow )
			goto vertexBufferLockFailed;
	}

	// Check to see if we have enough memory 
	nMemoryRequired = nMaxVertexCount * VertexSize();
	bHasEnoughMemory = ( m_nFirstUnwrittenOffset + nMemoryRequired <= m_nBufferSize );

	nLockFlags = D3DLOCK_NOSYSLOCK;
	if ( bAppend )
	{
		// Can't have the first lock after a flush be an appending lock
		Assert( !m_bFlush );

		// If we're appending and we don't have enough room, then puke!
		if ( !bHasEnoughMemory || m_bFlush )
			goto vertexBufferLockFailed;
		nLockFlags |= ( m_nFirstUnwrittenOffset == 0 ) ? D3DLOCK_DISCARD : D3DLOCK_NOOVERWRITE;
	}
	else
	{
		// If we're not appending, no overwrite unless we don't have enough room
		// If we're a static buffer, always discard if we're not appending
		if ( !m_bFlush && bHasEnoughMemory && m_bIsDynamic )
		{
			nLockFlags |= ( m_nFirstUnwrittenOffset == 0 ) ? D3DLOCK_DISCARD : D3DLOCK_NOOVERWRITE;
		}
		else
		{
			if ( m_bIsDynamic )
			{
				nLockFlags |= D3DLOCK_DISCARD;
			}
			m_nFirstUnwrittenOffset = 0;
			m_bFlush = false;
		}
	}

	if ( m_pShadow )
	{
		// dimhotepus: Static buffer: write into the shadow, unlock uploads it.
		pLockedData = m_pShadow + m_nFirstUnwrittenOffset;
		m_nShadowLockOffset = m_nFirstUnwrittenOffset;
	}
	else
	{
		hr = m_pVertexBuffer->Lock( m_nFirstUnwrittenOffset, nMemoryRequired, &pLockedData, nLockFlags );
		if (FAILED(hr))
		{
			Assert(false);
			Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Lock(offset = 0x%x, size = 0x%x, flags = 0x%x) failed w/e %s.\n",
				m_nFirstUnwrittenOffset,
				nMemoryRequired,
				nLockFlags,
				s1::win::com::com_error_category().message(hr).c_str() );
			goto vertexBufferLockFailed;
		}
	}

	ComputeVertexDescription( (unsigned char*)pLockedData, m_VertexFormat, desc );
	if ( g_pHardwareConfig->SupportsStreamOffset() )
	{
		desc.m_nFirstVertex = 0;
		desc.m_nOffset = m_nFirstUnwrittenOffset;
	}
	else
	{
		desc.m_nFirstVertex = m_nFirstUnwrittenOffset / VertexSize();
		desc.m_nOffset = 0;
		Assert( m_nFirstUnwrittenOffset == VertexSize() * desc.m_nFirstVertex );
	}
	m_bIsLocked = true;
	// dimhotepus: Pairs the m_ResetMutex lock at the top of Lock.
	m_ResetMutex.Unlock();
	return true;

vertexBufferLockFailed:
	// dimhotepus: Pairs the m_ResetMutex lock at the top of Lock.
	m_ResetMutex.Unlock();
	// dimhotepus: Unlock does not unlock the mutex of a failed lock (it returns
	// early when not locked), so unlock it here like the index buffer does.
	// Deactivated devices (Alt+Tab, GPU reset) fail every lock.
	g_ShaderMutex.Unlock();

	ComputeVertexDescription( 0, 0, desc );
	desc.m_nFirstVertex = 0;
	desc.m_nOffset = 0; 
	return false;
}


void CVertexBufferDx8::Unlock( int nWrittenVertexCount, VertexDesc_t &desc )
{
	Assert( nWrittenVertexCount <= m_nVertexCount );

	// NOTE: This can happen if another application finishes
	// initializing during the construction of a mesh
	if ( !m_bIsLocked )
		return;

	// dimhotepus: No GPU reset of this buffer while unlocking it.
	m_ResetMutex.Lock();

	if ( m_pShadow )
	{
		// dimhotepus: Static buffer: upload what was written into the shadow.
		// Not uploaded (device unusable, no D3D buffer yet, failed): the whole
		// shadow goes up when bound next (GetDx9Buffer) or by the GPU reset.
		const int nWrittenBytes = nWrittenVertexCount * VertexSize();
		if ( nWrittenBytes > 0 &&
			 ( g_pShaderDeviceDx8->IsDeviceUnusable() ||
			   !UploadShadow( m_nShadowLockOffset, nWrittenBytes ) ) )
		{
			m_bShadowUploadPending = true;
		}
	}
	else if ( m_pVertexBuffer )
	{
		const HRESULT hr = m_pVertexBuffer->Unlock();
		if (FAILED(hr))
		{
			Assert(false);
			Warning( __FUNCTION__ ": IDirect3DVertexBuffer9::Unlock() failed w/e %s.\n",
				s1::win::com::com_error_category().message(hr).c_str() );
		}
	}

	m_nFirstUnwrittenOffset += nWrittenVertexCount * VertexSize();
	m_bIsLocked = false;
	// dimhotepus: Pairs the m_ResetMutex lock at the top of Unlock.
	m_ResetMutex.Unlock();
	g_ShaderMutex.Unlock();
}


//-----------------------------------------------------------------------------
// Used to measure how much static buffer memory is touched each frame 
//-----------------------------------------------------------------------------
void CVertexBufferDx8::HandlePerFrameTextureStats( int nFrame )
{
#ifdef VPROF_ENABLED
	if ( m_nVProfFrame != nFrame && !m_bIsDynamic )
	{
		m_nVProfFrame = nFrame;
		m_pFrameCounter += m_nBufferSize;
	}
#endif
}


//-----------------------------------------------------------------------------
// Helpers with meshdescs...
//-----------------------------------------------------------------------------
// FIXME: add compression-agnostic read-accessors (which decompress and return by value, checking desc.m_CompressionType)
inline DirectX::XMFLOAT3 &Position( MeshDesc_t const &desc, int vert )
{
	return *(DirectX::XMFLOAT3*)((unsigned char*)desc.m_pPosition + vert * desc.m_VertexSize_Position );
}

inline float Wrinkle( MeshDesc_t const &desc, int vert )
{
	return *(float*)((unsigned char*)desc.m_pWrinkle + vert * desc.m_VertexSize_Wrinkle );
}

inline DirectX::XMFLOAT3 &BoneWeight( MeshDesc_t const &desc, int vert )
{
	Assert( desc.m_CompressionType == VERTEX_COMPRESSION_NONE );
	return *(DirectX::XMFLOAT3*)((unsigned char*)desc.m_pBoneWeight + vert * desc.m_VertexSize_BoneWeight );
}

inline unsigned char *BoneIndex( MeshDesc_t const &desc, int vert )
{
	return desc.m_pBoneMatrixIndex + vert * desc.m_VertexSize_BoneMatrixIndex;
}

inline DirectX::XMFLOAT3 &Normal( MeshDesc_t const &desc, int vert )
{
	Assert( desc.m_CompressionType == VERTEX_COMPRESSION_NONE );
	return *(DirectX::XMFLOAT3*)((unsigned char*)desc.m_pNormal + vert * desc.m_VertexSize_Normal );
}

inline unsigned char *Color( MeshDesc_t const &desc, int vert )
{
	return desc.m_pColor + vert * desc.m_VertexSize_Color;
}

inline DirectX::XMFLOAT2 &TexCoord( MeshDesc_t const &desc, int vert, int stage )
{
	return *(DirectX::XMFLOAT2*)((unsigned char*)desc.m_pTexCoord[stage] + vert * desc.m_VertexSize_TexCoord[stage] );
}

inline DirectX::XMFLOAT3 &TangentS( MeshDesc_t const &desc, int vert )
{
	return *(DirectX::XMFLOAT3*)((unsigned char*)desc.m_pTangentS + vert * desc.m_VertexSize_TangentS );
}

inline DirectX::XMFLOAT3 &TangentT( MeshDesc_t const &desc, int vert )
{
	return *(DirectX::XMFLOAT3*)((unsigned char*)desc.m_pTangentT + vert * desc.m_VertexSize_TangentT );
}


//-----------------------------------------------------------------------------
//
// Base mesh
//
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// constructor, destructor
//-----------------------------------------------------------------------------

CBaseMeshDX8::CBaseMeshDX8() : m_VertexFormat(0), m_MorphFormat(0)
{
	m_bMeshLocked = false;
#ifdef DBGFLAG_ASSERT
	m_IsDrawing = false;
	m_pMaterial = 0;
#endif
}

CBaseMeshDX8::~CBaseMeshDX8()
{			   
}


//-----------------------------------------------------------------------------
// For debugging...
//-----------------------------------------------------------------------------
bool CBaseMeshDX8::DebugTrace() const
{
#ifndef NDEBUG
	if (m_pMaterial)
		return m_pMaterial->PerformDebugTrace();
#endif

	return false;
}

void CBaseMeshDX8::SetMaterial( IMaterial *pMaterial )
{
#ifdef DBGFLAG_ASSERT
	m_pMaterial = static_cast<IMaterialInternal *>(pMaterial);
#endif
}


//-----------------------------------------------------------------------------
// Sets, gets the vertex format
//-----------------------------------------------------------------------------
void CBaseMeshDX8::SetVertexFormat( VertexFormat_t format )
{
	m_VertexFormat = format;
}

VertexFormat_t CBaseMeshDX8::GetVertexFormat() const
{
	return m_VertexFormat;
}


//-----------------------------------------------------------------------------
// Sets/gets the morph format
//-----------------------------------------------------------------------------
void CBaseMeshDX8::SetMorphFormat( MorphFormat_t format )
{
	m_MorphFormat = format;
}

MorphFormat_t CBaseMeshDX8::GetMorphFormat() const
{
	return m_MorphFormat;
}


//-----------------------------------------------------------------------------
// Am I using morph data?
//-----------------------------------------------------------------------------
bool CBaseMeshDX8::IsUsingMorphData() const
{
	LOCK_SHADERAPI();
	// We're not using a morph unless the bound morph is a superset of what the rendermesh needs
	MorphFormat_t morphFormat = GetMorphFormat();
	if ( !morphFormat )
		return false;

	return ( ( morphFormat & ShaderUtil()->GetBoundMorphFormat() ) == morphFormat );
}

//-----------------------------------------------------------------------------
// Do I need to reset the vertex format?
//-----------------------------------------------------------------------------
bool CBaseMeshDX8::NeedsVertexFormatReset( VertexFormat_t fmt ) const
{
	return m_VertexFormat != fmt;
}


//-----------------------------------------------------------------------------
// Do I have enough room?
//-----------------------------------------------------------------------------
bool CBaseMeshDX8::HasEnoughRoom( int nVertexCount, int nIndexCount ) const
{
	// by default, we do
	return true;
}

//-----------------------------------------------------------------------------
// Estimate the memory used
//-----------------------------------------------------------------------------
unsigned CBaseMeshDX8::ComputeMemoryUsed()
{
	unsigned size = 0;

	if ( GetVertexBuffer() )
	{
		size += GetVertexBuffer()->VertexCount() * GetVertexBuffer()->VertexSize();
	}

	if ( GetIndexBuffer() )
	{
		size += GetIndexBuffer()->IndexCount() * GetIndexBuffer()->IndexSize();
	}

	return size;
}


//-----------------------------------------------------------------------------
// Locks mesh for modifying
//-----------------------------------------------------------------------------
void CBaseMeshDX8::ModifyBeginEx( bool bReadOnly, int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc )
{
	LOCK_SHADERAPI();
	// for the time being, disallow for most cases
	Assert(0);
}

void CBaseMeshDX8::ModifyBegin( int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc )
{
	LOCK_SHADERAPI();
	// for the time being, disallow for most cases
	Assert(0);
}

void CBaseMeshDX8::ModifyEnd( MeshDesc_t& desc )
{
	LOCK_SHADERAPI();
	// for the time being, disallow for most cases
	Assert(0);
}


//-----------------------------------------------------------------------------
// Begins a pass
//-----------------------------------------------------------------------------
void CBaseMeshDX8::BeginPass( )
{
	LOCK_SHADERAPI();
}


//-----------------------------------------------------------------------------
// Sets the render state and gets the drawing going
//-----------------------------------------------------------------------------
inline void CBaseMeshDX8::DrawMesh( )
{
#ifdef DBGFLAG_ASSERT
	// Make sure we're not drawing...
	Assert( !m_IsDrawing );
	m_IsDrawing = true;
#endif

	// This is going to cause RenderPass to get called a bunch
	ShaderAPI()->DrawMesh( this );

#ifdef DBGFLAG_ASSERT
	m_IsDrawing = false;
#endif
}


//-----------------------------------------------------------------------------
// Spews the mesh data
//-----------------------------------------------------------------------------
void CBaseMeshDX8::Spew( int nVertexCount, int nIndexCount, const MeshDesc_t &spewDesc )
{
	LOCK_SHADERAPI();
	// This has regressed.
	int i;


	// FIXME: just fall back to the base class (CVertexBufferBase) version of this function!


#ifndef NDEBUG
	if( m_pMaterial )
	{
		Plat_DebugString( ( const char * )m_pMaterial->GetName() );
		Plat_DebugString( "\n" );
	}
#endif  // !NDEBUG
	
	// This is needed so buffering can just use this
	VertexFormat_t fmt = m_VertexFormat;

	// Set up the vertex descriptor
	MeshDesc_t desc = spewDesc;

	char tempbuf[256];
	V_sprintf_safe( tempbuf,"\nVerts: (Vertex Format %llx)\n", fmt);
	Plat_DebugString(tempbuf);

	CVertexBufferBase::PrintVertexFormat( fmt );

	int numBoneWeights = NumBoneWeights( fmt );
	for ( i = 0; i < nVertexCount; ++i )
	{
		tempbuf[0] = '\0';
		V_sprintfcat_safe( tempbuf, "[%4d] ", i + desc.m_nFirstVertex );
		if( fmt & VERTEX_POSITION )
		{
			const auto& pos = Position( desc, i );
			V_sprintfcat_safe( tempbuf, "P %8.2f %8.2f %8.2f ",
				pos.x, pos.y, pos.z );
		}

		if ( fmt & VERTEX_WRINKLE )
		{
			float flWrinkle = Wrinkle( desc, i );
			V_sprintfcat_safe( tempbuf, "Wr %8.2f ",flWrinkle );
		}

		if (numBoneWeights > 0)
		{
			V_sprintfcat_safe( tempbuf, "BW ");
			const float* pWeight = &BoneWeight( desc, i ).x;
			for (int j = 0; j < numBoneWeights; ++j)
			{
				V_sprintfcat_safe( tempbuf, "%1.2f ", pWeight[j]);
			}
		}
		if ( fmt & VERTEX_BONE_INDEX )
		{
			unsigned char *pIndex = BoneIndex( desc, i );
			V_sprintfcat_safe( tempbuf, "BI %hhu %hhu %hhu %hhu ", pIndex[0], pIndex[1], pIndex[2], pIndex[3] );
			Assert( pIndex[0] < 16 );
			Assert( pIndex[1] < 16 );
			Assert( pIndex[2] < 16 );
			Assert( pIndex[3] < 16 );
		}

		if ( fmt & VERTEX_NORMAL )
		{
			const auto& normal = Normal( desc, i );
			V_sprintfcat_safe( tempbuf, "N %1.2f %1.2f %1.2f ",
				normal.x,	normal.y,	normal.z);
		}
		
		if (fmt & VERTEX_COLOR)
		{
			unsigned char* pColor = Color( desc, i );
			V_sprintfcat_safe( tempbuf, "C b %3d g %3d r %3d a %3d ",
				pColor[0], pColor[1], pColor[2], pColor[3]);
		}

		for (int j = 0; j < VERTEX_MAX_TEXTURE_COORDINATES; ++j)
		{
			if( TexCoordSize( j, fmt ) > 0)
			{
				const auto& texcoord = TexCoord( desc, i, j );
				V_sprintfcat_safe( tempbuf, "T%d %.2f %.2f ", j, texcoord.x, texcoord.y );
			}
		}

		if (fmt & VERTEX_TANGENT_S)
		{
			const auto& tangentS = TangentS( desc, i );
			V_sprintfcat_safe( tempbuf, "S %1.2f %1.2f %1.2f ",
				tangentS.x, tangentS.y, tangentS.z);
		}

		if (fmt & VERTEX_TANGENT_T)
		{
			const auto& tangentT = TangentT( desc, i );
			V_sprintfcat_safe( tempbuf, "T %1.2f %1.2f %1.2f ",
				tangentT.x, tangentT.y, tangentT.z);
		}

		V_sprintfcat_safe( tempbuf, "\n" );
		Plat_DebugString( tempbuf );
	}

	V_sprintf_safe( tempbuf,"\nIndices: %d\n", nIndexCount );
	Plat_DebugString(tempbuf);
	for ( i = 0; i < nIndexCount; ++i )
	{
		V_sprintfcat_safe( tempbuf, "%hu ", desc.m_pIndices[i] );
		if ((i & 0x0F) == 0x0F)
		{
			V_sprintfcat_safe( tempbuf, "\n" );
			Plat_DebugString(tempbuf);
			tempbuf[0] = '\0';
		}
	}
	V_sprintfcat_safe( tempbuf, "\n" );
	Plat_DebugString( tempbuf );
}

void CBaseMeshDX8::ValidateData( int nVertexCount, int nIndexCount, const MeshDesc_t &spewDesc )
{
	LOCK_SHADERAPI();
#ifdef VALIDATE_DEBUG
	int i;


	// FIXME: just fall back to the base class (CVertexBufferBase) version of this function!


	// This is needed so buffering can just use this
	VertexFormat_t fmt = m_pMaterial->GetVertexUsage();

	// Set up the vertex descriptor
	MeshDesc_t desc = spewDesc;

	int numBoneWeights = NumBoneWeights( fmt );
	for ( i = 0; i < nVertexCount; ++i )
	{
		if( fmt & VERTEX_POSITION )
		{
			const auto& pos = Position( desc, i );
			Assert( IsFinite( pos.x ) && IsFinite( pos.y ) && IsFinite( pos.z ) );
		}
		if( fmt & VERTEX_WRINKLE )
		{
			float flWrinkle = Wrinkle( desc, i );
			Assert( IsFinite( flWrinkle ) );
		}
		if (numBoneWeights > 0)
		{
			const float* pWeight = &BoneWeight( desc, i ).x;
			for (int j = 0; j < numBoneWeights; ++j)
			{
				Assert( pWeight[j] >= 0.0f && pWeight[j] <= 1.0f );
			}
		}
		if( fmt & VERTEX_BONE_INDEX )
		{
			unsigned char *pIndex = BoneIndex( desc, i );
			Assert( pIndex[0] >= 0 && pIndex[0] < 16 );
			Assert( pIndex[1] >= 0 && pIndex[1] < 16 );
			Assert( pIndex[2] >= 0 && pIndex[2] < 16 );
			Assert( pIndex[3] >= 0 && pIndex[3] < 16 );
		}
		if( fmt & VERTEX_NORMAL )
		{
			const auto& normal = Normal( desc, i );
			Assert( normal.x >= -1.05f && normal.x <= 1.05f );
			Assert( normal.y >= -1.05f && normal.y <= 1.05f );
			Assert( normal.z >= -1.05f && normal.z <= 1.05f );
		}
		
		if (fmt & VERTEX_COLOR)
		{
			int* pColor = (int*)Color( desc, i );
			Assert( *pColor != FLOAT32_NAN_BITS );
		}

		for (int j = 0; j < VERTEX_MAX_TEXTURE_COORDINATES; ++j)
		{
			if( TexCoordSize( j, fmt ) > 0)
			{
				const auto& texcoord = TexCoord( desc, i, j );
				Assert( IsFinite( texcoord.x ) && IsFinite( texcoord.y ) );
			}
		}

		if (fmt & VERTEX_TANGENT_S)
		{
			const auto& tangentS = TangentS( desc, i );
			Assert( IsFinite( tangentS.x ) && IsFinite( tangentS.y ) && IsFinite( tangentS.z ) );
		}

		if (fmt & VERTEX_TANGENT_T)
		{
			const auto& tangentT = TangentT( desc, i );
			Assert( IsFinite( tangentT.x ) && IsFinite( tangentT.y ) && IsFinite( tangentT.z ) );
		}
	}
#endif  // !NDEBUG
}

void CBaseMeshDX8::Draw( CPrimList *pLists, int nLists )
{
	LOCK_SHADERAPI();
	AssertMsg( false, "CBaseMeshDX8::Draw(CPrimList, int): should never get here." );
}


// Copy verts and/or indices to a mesh builder. This only works for temp meshes!
void CBaseMeshDX8::CopyToMeshBuilder( 
	int iStartVert,		// Which vertices to copy.
	int nVerts, 
	int iStartIndex,	// Which indices to copy.
	int nIndices, 
	int indexOffset,	// This is added to each index.
	CMeshBuilder &builder )
{
	LOCK_SHADERAPI();
	Assert( false );
	Warning( "CopyToMeshBuilder called on something other than a temp mesh.\n" );
}


//-----------------------------------------------------------------------------
//
// static mesh
//
//-----------------------------------------------------------------------------

CPrimList *CMeshDX8::s_pPrims;
int CMeshDX8::s_nPrims;
unsigned int CMeshDX8::s_FirstVertex;
unsigned int CMeshDX8::s_NumVertices;


//-----------------------------------------------------------------------------
// Computes the mode
//-----------------------------------------------------------------------------
inline D3DPRIMITIVETYPE ComputeMode( MaterialPrimitiveType_t type )
{
	switch(type)
	{
	case MATERIAL_POINTS:
		return D3DPT_POINTLIST;
		
	case MATERIAL_LINES:
		return D3DPT_LINELIST;

	case MATERIAL_TRIANGLES:
		return D3DPT_TRIANGLELIST;

	case MATERIAL_TRIANGLE_STRIP:
		return D3DPT_TRIANGLESTRIP;

	// Here, we expect to have the type set later. only works for static meshes
	case MATERIAL_HETEROGENOUS:
		return (D3DPRIMITIVETYPE)-1;

	default:
		Assert(0);
		return (D3DPRIMITIVETYPE)-1;
	}
}

//-----------------------------------------------------------------------------
// constructor
//-----------------------------------------------------------------------------
CMeshDX8::CMeshDX8( const char *pTextureGroupName )
	: m_pVertexBuffer(0),
	m_pIndexBuffer(0),
	m_pColorMesh( 0 ),
	m_nColorMeshVertOffsetInBytes( 0 ),
	m_Type(MATERIAL_TRIANGLES),
	m_NumIndices(0), 
	m_NumVertices(0),
	m_IsVBLocked(false),
	m_IsIBLocked(false),
	m_FirstIndex(-1)
{
	m_pTextureGroupName = pTextureGroupName;
	m_Mode = ComputeMode(m_Type);

	m_bHasFlexVerts = false;
	m_pFlexVertexBuffer = NULL;
	m_nFlexVertOffsetInBytes = 0;
	m_flexVertCount = 0;

#if defined( RECORDING ) || defined( CHECK_INDICES )
	m_LockIndexBuffer = nullptr;
	m_LockIndexBufferSize = 0;
#endif
}

CMeshDX8::~CMeshDX8()
{
	// Don't release the vertex buffer 
	if (!g_MeshMgr.IsDynamicMesh(this))
	{
		delete m_pVertexBuffer;
		if (m_pIndexBuffer)
		{
			SafeRelease( &m_pIndexBuffer );
		}
	}
}

void CMeshDX8::SetFlexMesh( IMesh *pMesh, int nVertexOffsetInBytes )
{
	if ( !ShaderUtil()->OnSetFlexMesh( this, pMesh, nVertexOffsetInBytes ) )
		return;

	LOCK_SHADERAPI();
	m_nFlexVertOffsetInBytes = nVertexOffsetInBytes;	// Offset into dynamic mesh (in bytes)

	if ( pMesh )
	{		
		m_flexVertCount = pMesh->VertexCount();
		pMesh->MarkAsDrawn();

		CBaseMeshDX8 *pBaseMesh = static_cast<CBaseMeshDX8 *>(pMesh);
		m_pFlexVertexBuffer = pBaseMesh->GetVertexBuffer();

		m_bHasFlexVerts = true;
	}
	else
	{
		m_flexVertCount = 0;
		m_pFlexVertexBuffer = NULL;
		m_bHasFlexVerts = false;
	}
}

void CMeshDX8::DisableFlexMesh( )
{
	CMeshDX8::SetFlexMesh( NULL, 0 );
}

bool CMeshDX8::HasFlexMesh( ) const
{
	LOCK_SHADERAPI();
	return m_bHasFlexVerts;
}

void CMeshDX8::SetColorMesh( IMesh *pColorMesh, int nVertexOffsetInBytes )
{
	if ( !ShaderUtil()->OnSetColorMesh( this, pColorMesh, nVertexOffsetInBytes ) )
		return;
		
	LOCK_SHADERAPI();
	m_pColorMesh = ( CMeshDX8 * )pColorMesh; // dangerous conversion! garymcthack
	m_nColorMeshVertOffsetInBytes = nVertexOffsetInBytes;
	Assert( m_pColorMesh || ( nVertexOffsetInBytes == 0 ) );

#ifndef NDEBUG
	if ( pColorMesh )
	{
		int nVertexCount = VertexCount();
 		int numVertsColorMesh = m_pColorMesh->VertexCount();
		Assert( numVertsColorMesh >= nVertexCount );
	}
#endif
}


void CMeshDX8::HandleLateCreation( IDirect3DDevice9Ex *pD3D )
{
	if ( m_pVertexBuffer )
	{
		m_pVertexBuffer->HandleLateCreation(pD3D);
	}
	if ( m_pIndexBuffer )
	{
		m_pIndexBuffer->HandleLateCreation(pD3D);
	}
	if ( m_pFlexVertexBuffer )
	{
		m_pFlexVertexBuffer->HandleLateCreation(pD3D);
	}

	if ( m_pColorMesh )
	{
		m_pColorMesh->HandleLateCreation(pD3D);
	}
}


bool CMeshDX8::HasColorMesh( ) const
{
	LOCK_SHADERAPI();
	return (m_pColorMesh != NULL);
}


//-----------------------------------------------------------------------------
// Locks/ unlocks the vertex buffer
//-----------------------------------------------------------------------------
bool CMeshDX8::Lock( int nVertexCount, bool bAppend, VertexDesc_t &desc )
{
	Assert( !m_IsVBLocked );

	// Just give the app crap buffers to fill up while we're suppressed...
	// dimhotepus: Dynamic meshes only.  Static ones always lock their buffer's
	// CPU shadow, the D3D buffer gets it once the device is usable (now, the
	// first draw by late creation, or the GPU reset restore).  Meshes loaded
	// while occluded (Alt+Tab) or during a GPU reset got no buffer at all:
	// garbage CompressedUserData asserts on the shared dummy, invisible models,
	// null vertex buffer dereference when used as a vertex override.
	if ( ( nVertexCount == 0 ) || ( IsDynamic() && g_pShaderDeviceDx8->IsDeactivated() ) )
	{
		// Set up the vertex descriptor
		CVertexBufferBase::ComputeVertexDescription( 0, 0, desc );
		desc.m_nFirstVertex = 0;
		return false;
	}

	// Static vertex buffer case
	if (!m_pVertexBuffer)
	{
		int size = g_MeshMgr.VertexFormatSize( m_VertexFormat );
		m_pVertexBuffer = new CVertexBuffer( Dx9Device(), m_VertexFormat, 0, size, nVertexCount, m_pTextureGroupName, ShaderAPI()->UsingSoftwareVertexProcessing() );
	}

	// Lock it baby
	int nMaxVerts, nMaxIndices;
	g_MeshMgr.GetMaxToRender( this, false, &nMaxVerts, &nMaxIndices );
	if ( !g_pHardwareConfig->SupportsStreamOffset() )
	{
		// Without stream offset, we can't use VBs greater than 65535 verts (due to our using 16-bit indices)
		Assert( nVertexCount <= nMaxVerts );
	}

	unsigned char *pVertexMemory = m_pVertexBuffer->Lock( nVertexCount, desc.m_nFirstVertex );
	if ( !pVertexMemory )
	{
		if ( nVertexCount > nMaxVerts )
		{
			Assert( 0 );
			Error( "Too many verts for a dynamic vertex buffer (%d>%d) Tell a programmer to up VERTEX_BUFFER_SIZE.\n", 
				nVertexCount, nMaxVerts );
		}
		else
		{
			Assert( 0 );
			Error( "failed to lock vertex buffer in CMeshDX8::LockVertexBuffer: nVertexCount=%d, nFirstVertex=%d\n", nVertexCount, desc.m_nFirstVertex );
		}
	}

	// Set up the vertex descriptor
	CVertexBufferBase::ComputeVertexDescription( pVertexMemory, m_VertexFormat, desc );
	m_IsVBLocked = true;

#ifdef RECORDING
	m_LockVertexBufferSize = nVertexCount * desc.m_ActualVertexSize;
	m_LockVertexBuffer = pVertexMemory;
#endif

	return true;
}

void CMeshDX8::Unlock( int nVertexCount, VertexDesc_t& desc )
{
	// NOTE: This can happen if another application finishes
	// initializing during the construction of a mesh
	if (!m_IsVBLocked)
		return;

	// This is recorded for debugging. . not sent to dx.
	RECORD_COMMAND( DX8_SET_VERTEX_BUFFER_FORMAT, 2 );
	RECORD_INT( m_pVertexBuffer->UID() );
	RECORD_INT( m_VertexFormat );
	
	RECORD_COMMAND( DX8_VERTEX_DATA, 3 );
	RECORD_INT( m_pVertexBuffer->UID() );
	RECORD_INT( m_LockVertexBufferSize );
	RECORD_STRUCT( m_LockVertexBuffer, m_LockVertexBufferSize );

	Assert(m_pVertexBuffer);
	m_pVertexBuffer->Unlock(nVertexCount);
	m_IsVBLocked = false;
}

//-----------------------------------------------------------------------------
// Locks/unlocks the index buffer
//-----------------------------------------------------------------------------
int CMeshDX8::Lock( bool bReadOnly, int nFirstIndex, int nIndexCount, IndexDesc_t &desc )
{
	Assert( !m_IsIBLocked );

	// Just give the app crap buffers to fill up while we're suppressed...
	// dimhotepus: Dynamic meshes only, see the vertex Lock.
	if ( ( nIndexCount == 0 ) || ( IsDynamic() && g_pShaderDeviceDx8->IsDeactivated() ) )
	{
		// Set up a bogus index descriptor
		desc.m_pIndices = g_nScratchIndexBuffer;
		desc.m_nIndexSize = 0;
		return 0;
	}

	// Static vertex buffer case
	if (!m_pIndexBuffer)
	{
		SafeAssign( &m_pIndexBuffer, new CIndexBuffer( Dx9Device(), nIndexCount, ShaderAPI()->UsingSoftwareVertexProcessing() ) );
	}

	int startIndex;
	desc.m_pIndices = m_pIndexBuffer->Lock( bReadOnly, nIndexCount, startIndex, nFirstIndex );
	if( !desc.m_pIndices )
	{
		desc.m_pIndices = g_nScratchIndexBuffer;
		desc.m_nIndexSize = 0;

		Assert( 0 );
		Error( "failed to lock index buffer in CMeshDX8::LockIndexBuffer\n" );
	}
	
	desc.m_nIndexSize = 1;
	m_IsIBLocked = true;

#if defined( RECORDING ) || defined( CHECK_INDICES )
	m_LockIndexBufferSize = nIndexCount * 2;
	m_LockIndexBuffer = desc.m_pIndices;
#endif

	return startIndex;
}


void CMeshDX8::Unlock( int nIndexCount, IndexDesc_t &desc )
{
	// NOTE: This can happen if another application finishes
	// initializing during the construction of a mesh
	if (!m_IsIBLocked)
		return;

	RECORD_COMMAND( DX8_INDEX_DATA, 3 );
	RECORD_INT( m_pIndexBuffer->UID() );
	RECORD_INT( m_LockIndexBufferSize );
	RECORD_STRUCT( m_LockIndexBuffer, m_LockIndexBufferSize );

	Assert(m_pIndexBuffer);

#ifdef CHECK_INDICES
	m_pIndexBuffer->UpdateShadowIndices( ( unsigned short * )m_LockIndexBuffer );
#endif // CHECK_INDICES
	
	// Unlock, and indicate how many vertices we actually used
	m_pIndexBuffer->Unlock(nIndexCount);
	m_IsIBLocked = false;
}


//-----------------------------------------------------------------------------
// Locks/unlocks the entire mesh
//-----------------------------------------------------------------------------
void CMeshDX8::LockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc )
{
	ShaderUtil()->SyncMatrices();

	g_ShaderMutex.Lock();
	VPROF( "CMeshDX8::LockMesh" );		
	Lock( nVertexCount, false, *static_cast<VertexDesc_t*>( &desc ) );
	if ( m_Type != MATERIAL_POINTS )
	{
		Lock( false, -1, nIndexCount, *static_cast<IndexDesc_t*>( &desc ) );
	}
	else
	{
		desc.m_pIndices = g_nScratchIndexBuffer;
		desc.m_nIndexSize = 0;
	}

	CBaseMeshDX8::m_bMeshLocked = true;
}


void CMeshDX8::UnlockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc )
{
	VPROF( "CMeshDX8::UnlockMesh" );

	Assert( CBaseMeshDX8::m_bMeshLocked );

	Unlock( nVertexCount, *static_cast<VertexDesc_t*>( &desc ) );
	if ( m_Type != MATERIAL_POINTS )
	{
		Unlock( nIndexCount, *static_cast<IndexDesc_t*>( &desc ) );
	}
																	    
	// The actual # we wrote
	m_NumVertices = size_cast<unsigned short>( nVertexCount );
	m_NumIndices = nIndexCount;

	CBaseMeshDX8::m_bMeshLocked = false;
	g_ShaderMutex.Unlock();
}

 
//-----------------------------------------------------------------------------
// Locks mesh for modifying
//-----------------------------------------------------------------------------
void CMeshDX8::ModifyBeginEx( bool bReadOnly, int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc )
{
	VPROF( "CMeshDX8::ModifyBegin" );

	// Just give the app crap buffers to fill up while we're suppressed...
	// dimhotepus: Dynamic meshes only, static ones modify the shadow (see Lock).
	// No vertex buffer (never filled, 0 vertex lock): nothing to modify, it was
	// dereferenced.
	if ( !m_pVertexBuffer || ( IsDynamic() && g_pShaderDeviceDx8->IsDeactivated() ) )
	{
		// Set up a bogus descriptor
		g_MeshMgr.ComputeVertexDescription( 0, 0, desc );
		desc.m_pIndices = g_nScratchIndexBuffer;
		desc.m_nIndexSize = 0;
		return;
	}

	// Lock it baby
	unsigned char* pVertexMemory = m_pVertexBuffer->Modify( bReadOnly, nFirstVertex, nVertexCount );
	if ( pVertexMemory )
	{
		m_IsVBLocked = true;
		g_MeshMgr.ComputeVertexDescription( pVertexMemory, m_VertexFormat, desc );

#ifdef RECORDING
		m_LockVertexBufferSize = nVertexCount * desc.m_ActualVertexSize;
		m_LockVertexBuffer = pVertexMemory;
#endif
	}

	desc.m_nFirstVertex = nFirstVertex;

	Lock( bReadOnly, nFirstIndex, nIndexCount, *static_cast<IndexDesc_t*>( &desc ) );
}

void CMeshDX8::ModifyBegin( int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc )
{
	ModifyBeginEx( false, nFirstVertex, nVertexCount, nFirstIndex, nIndexCount, desc );
}

void CMeshDX8::ModifyEnd( MeshDesc_t& desc )
{
	VPROF( "CMeshDX8::ModifyEnd" );
	Unlock( 0, *static_cast<IndexDesc_t*>( &desc ) );
	Unlock( 0, *static_cast<VertexDesc_t*>( &desc ) );
}


//-----------------------------------------------------------------------------
// returns the # of vertices (static meshes only)
//-----------------------------------------------------------------------------
int CMeshDX8::VertexCount() const
{
	return m_pVertexBuffer ? m_pVertexBuffer->VertexCount() : 0;
}


//-----------------------------------------------------------------------------
// returns the # of indices 
//-----------------------------------------------------------------------------
int CMeshDX8::IndexCount( ) const
{
	return m_pIndexBuffer ? m_pIndexBuffer->IndexCount() : 0;
}


//-----------------------------------------------------------------------------
// Sets up the vertex and index buffers
//-----------------------------------------------------------------------------
void CMeshDX8::UseIndexBuffer( CIndexBuffer* pBuffer )
{
	SafeAssign( &m_pIndexBuffer, pBuffer );
}

void CMeshDX8::UseVertexBuffer( CVertexBuffer* pBuffer )
{
	m_pVertexBuffer = pBuffer;
}


//-----------------------------------------------------------------------------
// Sets the primitive type
//-----------------------------------------------------------------------------
void CMeshDX8::SetPrimitiveType( MaterialPrimitiveType_t type )
{
	Assert( type != MATERIAL_INSTANCED_QUADS );
	if ( !ShaderUtil()->OnSetPrimitiveType( this, type ) )
	{
		return;
	}

	LOCK_SHADERAPI();
	m_Type = type;
	m_Mode = ComputeMode( type );
}

MaterialPrimitiveType_t CMeshDX8::GetPrimitiveType( ) const
{
	return m_Type;
}


//-----------------------------------------------------------------------------
// Computes the number of primitives we're gonna draw
//-----------------------------------------------------------------------------
int CMeshDX8::NumPrimitives( int nVertexCount, int nIndexCount ) const
{
	switch(m_Mode)
	{
	case D3DPT_POINTLIST:
		return nVertexCount;
		
	case D3DPT_LINELIST:
		return nIndexCount / 2;

	case D3DPT_TRIANGLELIST:
		return nIndexCount / 3;

	case D3DPT_TRIANGLESTRIP:
		return nIndexCount - 2;

	default:
		// invalid, baby!
		Assert(0);
	}

	return 0;
}


//-----------------------------------------------------------------------------
// Checks if it's a valid format
//-----------------------------------------------------------------------------
#ifndef NDEBUG
static void OutputVertexFormat( VertexFormat_t format )
{
	// FIXME: this is a duplicate of the function in meshdx8.cpp
	VertexCompressionType_t compressionType = CompressionType( format );

	if ( format & VERTEX_POSITION )
	{
		Warning( "VERTEX_POSITION|" );
	}
	if ( format & VERTEX_NORMAL )
	{
		if ( compressionType == VERTEX_COMPRESSION_ON )
			Warning( "VERTEX_NORMAL[COMPRESSED]|" );
		else
			Warning( "VERTEX_NORMAL|" );
	}
	if ( format & VERTEX_COLOR )
	{
		Warning( "VERTEX_COLOR|" );
	}
	if ( format & VERTEX_SPECULAR )
	{
		Warning( "VERTEX_SPECULAR|" );
	}
	if ( format & VERTEX_TANGENT_S )
	{
		Warning( "VERTEX_TANGENT_S|" );
	}
	if ( format & VERTEX_TANGENT_T )
	{
		Warning( "VERTEX_TANGENT_T|" );
	}
	if ( format & VERTEX_BONE_INDEX )
	{
		Warning( "VERTEX_BONE_INDEX|" );
	}
	if ( format & VERTEX_FORMAT_VERTEX_SHADER )
	{
		Warning( "VERTEX_FORMAT_VERTEX_SHADER|" );
	}
	Warning( "\nBone weights: %d (%s)\n", NumBoneWeights( format ),
		( CompressionType( format ) == VERTEX_COMPRESSION_ON ? "compressed" : "uncompressed" ) );
	Warning( "user data size: %d (%s)\n", UserDataSize( format ),
		( CompressionType( format ) == VERTEX_COMPRESSION_ON ? "compressed" : "uncompressed" ) );
	Warning( "num tex coords: %d\n", NumTextureCoordinates( format ) );
	// NOTE: This doesn't print texcoord sizes.
}
#endif

//-----------------------------------------------------------------------------
// dimhotepus: Materials whose mesh vertex format mismatch was reported.
// RenderPass skips such a draw every time: report it once per material, not
// on every draw.  Only the render thread draws (LOCK_SHADERAPI).
//-----------------------------------------------------------------------------
[[nodiscard]] static CUtlSymbolTable &VertexFormatMismatchMaterials()
{
	static CUtlSymbolTable s_Materials( 0, 16, true );
	return s_Materials;
}

[[nodiscard]] static const char *VertexFormatMismatchMaterialName( const IMaterialInternal *pMaterial )
{
	return pMaterial ? pMaterial->GetName() : "(no material)";
}

[[nodiscard]] static bool IsVertexFormatMismatchReported( const IMaterialInternal *pMaterial )
{
	return VertexFormatMismatchMaterials().Find( VertexFormatMismatchMaterialName( pMaterial ) ).IsValid();
}

static void ReportVertexFormatMismatch( const IMaterialInternal *pMaterial )
{
	if ( IsVertexFormatMismatchReported( pMaterial ) )
		return;

	const char *const pName = VertexFormatMismatchMaterialName( pMaterial );
	VertexFormatMismatchMaterials().AddString( pName );
	Warning( "Material %s does not support vertex format used by the mesh (maybe missing fields or mismatched vertex compression?), mesh will not be rendered. Grab a programmer! (Reported once per material.)\n",
		pName );
}

bool CMeshDX8::IsValidVertexFormat( VertexFormat_t vertexFormat )
{
	// FIXME: Make this a debug-only check on say 6th July 2007 (after a week or so's testing)
	//        (i.e. avoid the 360 release build perf. hit for when we ship)
	bool bCheckCompression = ( m_VertexFormat & VERTEX_FORMAT_COMPRESSED ) &&
							( ( vertexFormat == VERTEX_FORMAT_INVALID ) || ( ( vertexFormat & VERTEX_FORMAT_COMPRESSED ) == 0 ) );

	if ( bCheckCompression || IsPC() || IsDebug() )
	{
		IMaterialInternal* pMaterial = ShaderAPI()->GetBoundMaterial();
		Assert( pMaterial );

		// the material format should match the vertex usage, unless another format is passed in
		if ( vertexFormat == VERTEX_FORMAT_INVALID )
		{
			vertexFormat = pMaterial->GetVertexUsage() & ~( VERTEX_FORMAT_VERTEX_SHADER | VERTEX_FORMAT_USE_EXACT_FORMAT );

			// Blat out unused fields
			// dimhotepus: Widen before ~.  ~ of the 32-bit mask cleared bits
			// 32-63, the sizes of texcoords 5-7, so a mesh missing them passed.
			vertexFormat &= ~static_cast<VertexFormat_t>( g_MeshMgr.UnusedVertexFields() );
			unsigned nUnusedTextureCoords = g_MeshMgr.UnusedTextureCoords();
			for ( unsigned i = 0; i < VERTEX_MAX_TEXTURE_COORDINATES; ++i )
			{
				if ( nUnusedTextureCoords & ( 1 << i ) )
				{
					vertexFormat &= ~VERTEX_TEXCOORD_MASK( i );
				}
			}
		}
		else
		{
			vertexFormat &= ~( VERTEX_FORMAT_VERTEX_SHADER | VERTEX_FORMAT_USE_EXACT_FORMAT );
		}

		bool bIsValid = (( VERTEX_FORMAT_FIELD_MASK & vertexFormat ) & ( VERTEX_FORMAT_FIELD_MASK & ~m_VertexFormat )) == 0;

		if ( m_VertexFormat & VERTEX_FORMAT_COMPRESSED )
		{
			// We shouldn't get compressed verts if this material doesn't support them!
			if ( ( vertexFormat & VERTEX_FORMAT_COMPRESSED ) == 0 )
			{
				static int numWarnings = 0;
				if ( numWarnings++ == 0 )
				{
					// NOTE: ComputeVertexFormat() will make sure no materials support VERTEX_FORMAT_COMPRESSED
					//       if vertex compression is disabled in the config
					if ( g_pHardwareConfig->SupportsCompressedVertices() == VERTEX_COMPRESSION_NONE )
						Warning( "ERROR: Compressed vertices in use but vertex compression is disabled (or not supported on this hardware)!\n" );
					else
						Warning( "ERROR: Compressed vertices in use but material does not support them!\n" );
				}
				Assert( 0 );
				bIsValid = false;
			}
		}

		bIsValid = bIsValid && UserDataSize( m_VertexFormat ) >= UserDataSize( vertexFormat );

		for ( int i=0; i < VERTEX_MAX_TEXTURE_COORDINATES; i++ )
		{
			if ( TexCoordSize( i, m_VertexFormat ) < TexCoordSize( i, vertexFormat ) )
			{
				bIsValid = false;
			}
		}
		
		// NOTE: It can totally be valid to have more weights than the current number of bones.
		// The -1 here is because if we have N bones, we can have only (N-1) weights,
		// since the Nth is implied (the weights sum to 1).
		int nWeightCount = NumBoneWeights( m_VertexFormat );
		bIsValid = bIsValid && ( nWeightCount >= ( g_pShaderAPI->GetCurrentNumBones() - 1 ) );

#ifndef NDEBUG
		// dimhotepus: Dump the formats only with the first report (RenderPass).
		if ( !bIsValid && !IsVertexFormatMismatchReported( pMaterial ) )
		{
			Warning( "Material Format:" );
			if ( g_pShaderAPI->GetCurrentNumBones() > 0 )
			{
				vertexFormat |= VERTEX_BONE_INDEX;
				vertexFormat &= ~VERTEX_BONE_WEIGHT_MASK;
				vertexFormat |= VERTEX_BONEWEIGHT( 2 );
			}

			OutputVertexFormat( vertexFormat );
			Warning( "Mesh Format:" );
			OutputVertexFormat( m_VertexFormat );
		}
#endif
		return bIsValid;
	}

	return true;
}


//-----------------------------------------------------------------------------
// Stream source setting methods
//-----------------------------------------------------------------------------
void CMeshDX8::SetVertexIDStreamState()
{
	// FIXME: this method duplicates the code in CMeshMgr::SetVertexIDStreamState
	bool bUsingVertexID = IsUsingVertexID();
	if ( bUsingVertexID != g_bUsingVertexID )
	{
		if ( bUsingVertexID )
		{
			// NOTE: Morphing doesn't work with dynamic buffers!!! BLEAH
			// It's because the indices (which are not 0 based for dynamic buffers)
			// are accessing both the vertexID buffer + the regular vertex buffer.
			// This *might* be fixable with baseVertexIndex?

			// NOTE: At the moment, vertex id is only used for hw morphing. I've got it
			// set up so that a shader that supports hw morphing always says it uses vertex id.
			// If we ever use vertex id for something other than hw morphing, we're going
			// to have to revisit how those shaders say they want to use vertex id
			// or  fix this some other way
			Assert( !g_pShaderAPI->IsHWMorphingEnabled() || !m_pVertexBuffer->IsDynamic() );

			CVertexBuffer *pVertexIDBuffer = g_MeshMgr.GetVertexIDBuffer( );
			RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
			RECORD_INT( pVertexIDBuffer->UID() );
			RECORD_INT( 3 );
			RECORD_INT( 0 );
			RECORD_INT( pVertexIDBuffer->VertexSize() );

			D3DSetStreamSource( 3, pVertexIDBuffer->GetInterface(), 0, pVertexIDBuffer->VertexSize() );
			pVertexIDBuffer->HandlePerFrameTextureStats( ShaderAPI()->GetCurrentFrameCounter() );
		}
		else
		{
			RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
			RECORD_INT( -1 );	// vertex buffer id
			RECORD_INT( 3 );	// stream
			RECORD_INT( 0 );	// vertex offset
			RECORD_INT( 0 );	// vertex size

			D3DSetStreamSource( 3, 0, 0, 0 );
		}
		g_bUsingVertexID = bUsingVertexID;
	}
}

void CMeshDX8::SetColorStreamState()
{
	if ( ( m_pColorMesh != g_pLastColorMesh ) || ( m_nColorMeshVertOffsetInBytes != g_nLastColorMeshVertOffsetInBytes ) )
	{
		if ( m_pColorMesh )
		{
			RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
			RECORD_INT( m_pColorMesh->GetVertexBuffer()->UID() );
			RECORD_INT( 1 );
			RECORD_INT( m_nColorMeshVertOffsetInBytes );
			RECORD_INT( m_pColorMesh->GetVertexBuffer()->VertexSize() );

			D3DSetStreamSource( 1, m_pColorMesh->GetVertexBuffer()->GetInterface(), 
								m_nColorMeshVertOffsetInBytes, m_pColorMesh->GetVertexBuffer()->VertexSize() );
			m_pColorMesh->GetVertexBuffer()->HandlePerFrameTextureStats( ShaderAPI()->GetCurrentFrameCounter() );
		}
		else
		{
			RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
			RECORD_INT( -1 );	// vertex buffer id
			RECORD_INT( 1 );	// stream
			RECORD_INT( 0 );	// vertex offset
			RECORD_INT( 0 );	// vertex size

			D3DSetStreamSource( 1, 0, 0, 0 );
		}
		g_pLastColorMesh = m_pColorMesh;
		g_nLastColorMeshVertOffsetInBytes = m_nColorMeshVertOffsetInBytes;
	}
}

void CMeshDX8::SetVertexStreamState( int nVertOffsetInBytes )
{
	// Calls in here assume shader support...
	if ( HardwareConfig()->SupportsVertexAndPixelShaders() )
	{
		if ( HasFlexMesh() )
		{
			// m_pFlexVertexBuffer is the flex buffer down inside the CMeshMgr singleton
			D3DSetStreamSource( 2, m_pFlexVertexBuffer->GetInterface(), m_nFlexVertOffsetInBytes, m_pFlexVertexBuffer->VertexSize() );

			if ( g_pHardwareConfig->Caps().m_SupportsVertexShaders_2_0 )
			{
				float c[4] = { 1.0f, g_pMaterialSystemHardwareConfig->SupportsPixelShaders_2_b() ? 1.0f : 0.0f, 0.0f, 0.0f };
				ShaderAPI()->SetVertexShaderConstant( VERTEX_SHADER_FLEXSCALE, c, 1 );
			}

			g_bFlexMeshStreamSet = true;
		}
		else
		{
			Assert( nVertOffsetInBytes == 0 );
			Assert( m_pVertexBuffer );

			// HACK...point stream 2 at the same VB which is bound to stream 0...
			// NOTE: D3D debug DLLs will RIP if stream 0 has a smaller stride than the largest
			//       offset in the stream 2 vertex decl elements (which are position(12)+wrinkle(4)+normal(12))
			// If this fires, go find the material/shader which is requesting a really 'thin'
			// stream 0 vertex, and fatten it up slightly (e.g. add a D3DCOLOR element)
			int minimumStreamZeroStride = 4 * sizeof( float );
			Assert( m_pVertexBuffer->VertexSize() >= minimumStreamZeroStride );
			if ( m_pVertexBuffer->VertexSize() < minimumStreamZeroStride )
			{
				static bool bWarned = false;
				if( !bWarned )
				{
					Warning( "Shader specifying too-thin vertex format, should be at least %d bytes! (Suppressing furthur warnings)\n", minimumStreamZeroStride );
					bWarned = true;
				}
			}

			// Set a 4kb all-zero static VB into the flex/wrinkle stream with a stride of 1 bytes, so the vertex shader always reads valid floating point values (otherwise it can get NaN's/Inf's, and under OpenGL this is bad on NVidia)
			// togl requires non-zero strides, but on D3D9 we can set a stride of 0 for a little more efficiency.
			D3DSetStreamSource( 2, g_MeshMgr.GetZeroVertexBuffer(), 0, IsOpenGL() ? 4 : 0 );

			if ( g_pHardwareConfig->Caps().m_SupportsVertexShaders_2_0 )
			{
				float c[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				ShaderAPI()->SetVertexShaderConstant( VERTEX_SHADER_FLEXSCALE, c, 1 );
			}

			g_bFlexMeshStreamSet = false;
		}
	}

	// MESHFIXME: Make sure this jives between the mesh/ib/vb version.
	if ( ( g_pLastVertex != m_pVertexBuffer ) || ( g_nLastVertOffsetInBytes != nVertOffsetInBytes ) )
	{
		Assert( m_pVertexBuffer );

		RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
		RECORD_INT( m_pVertexBuffer->UID() );
		RECORD_INT( 0 );
		RECORD_INT( nVertOffsetInBytes );
		RECORD_INT( m_pVertexBuffer->VertexSize() );

		D3DSetStreamSource( 0, m_pVertexBuffer->GetInterface(), nVertOffsetInBytes, m_pVertexBuffer->VertexSize() );
		m_pVertexBuffer->HandlePerFrameTextureStats( ShaderAPI()->GetCurrentFrameCounter() );
				
		g_pLastVertex = m_pVertexBuffer;
		g_nLastVertOffsetInBytes = nVertOffsetInBytes;
	}
}

void CMeshDX8::SetIndexStreamState( int firstVertexIdx )
{
	// dimhotepus: Points / instanced quads may have no index buffer, they draw
	// without indices (see FindMissingDrawBuffer).  Keep the bound one instead
	// of dereferencing null.
	if ( m_pIndexBuffer &&
		 ( ( g_pLastIndexBuffer != NULL ) || (g_pLastIndex != m_pIndexBuffer) || ( firstVertexIdx != g_LastVertexIdx ) ) )
	{
		RECORD_COMMAND( DX8_SET_INDICES, 2 );
		RECORD_INT( m_pIndexBuffer->UID() );
		RECORD_INT( firstVertexIdx );

		Dx9Device()->SetIndices( m_pIndexBuffer->GetInterface() );
		m_pIndexBuffer->HandlePerFrameTextureStats( ShaderAPI()->GetCurrentFrameCounter() );
		m_FirstIndex = firstVertexIdx;

		SafeAssign( &g_pLastIndex, m_pIndexBuffer );
		g_pLastIndexBuffer = NULL;
		g_LastVertexIdx = firstVertexIdx;
	}
}

const char *CMeshDX8::FindMissingDrawBuffer() const
{
	// A buffer without its D3D buffer counts as missing too (creation failed,
	// late creation included): D3D9 got a null stream / index buffer.
	if ( !m_pVertexBuffer || !m_pVertexBuffer->GetInterface() )
		return "vertex buffer";

	// Points / instanced quads draw without indices.
	if ( m_Type != MATERIAL_POINTS && m_Type != MATERIAL_INSTANCED_QUADS &&
		 ( !m_pIndexBuffer || !m_pIndexBuffer->GetInterface() ) )
		return "index buffer";

	if ( m_pColorMesh )
	{
		const CVertexBuffer *const pColorBuffer = m_pColorMesh->GetVertexBuffer();
		if ( !pColorBuffer || !pColorBuffer->GetInterface() )
			return "color mesh vertex buffer";
	}

	if ( HasFlexMesh() && ( !m_pFlexVertexBuffer || !m_pFlexVertexBuffer->GetInterface() ) )
		return "flex vertex buffer";

	return nullptr;
}

bool CMeshDX8::SetRenderState( int nVertexOffsetInBytes, int nFirstVertexIdx, VertexFormat_t vertexFormat )
{
	// Can't set the state if we're deactivated
	if ( g_pShaderDeviceDx8->IsDeactivated() )
	{
		ResetMeshRenderState();
		return false;
	}

	// dimhotepus: Skip a draw missing a buffer it binds (a static mesh never
	// filled, like a 0 vertex lock, used as a vertex override / color mesh):
	// the stream setters below dereferenced null.
	const char *const pszMissing = FindMissingDrawBuffer();
	if ( !pszMissing )
	{
		g_LastVertexFormat = vertexFormat;

		SetVertexIDStreamState();
		SetColorStreamState();
		SetVertexStreamState( nVertexOffsetInBytes );
		SetIndexStreamState( nFirstVertexIdx );

		return true;
	}

	static std::atomic_bool s_bWarned{ false };
	if ( !s_bWarned.exchange( true, std::memory_order_relaxed ) )
	{
		Warning( "Skipping mesh draw without a %s (static mesh never filled, or creation failed?). Further skips are not reported.\n",
			pszMissing );
	}
	return false;
}


//-----------------------------------------------------------------------------
// Draws the static mesh
//-----------------------------------------------------------------------------
void CMeshDX8::Draw( int nFirstIndex, int nIndexCount )
{
	Assert( m_pVertexBuffer );
	if ( !m_pVertexBuffer )
	{
		return;
	}

	if ( !ShaderUtil()->OnDrawMesh( this, nFirstIndex, nIndexCount ) )
	{
		MarkAsDrawn();
		return;
	}

	CPrimList primList;
	if( nFirstIndex == -1 || nIndexCount == 0 )
	{
		primList.m_FirstIndex = 0;
		primList.m_NumIndices = m_NumIndices;
	}
	else
	{
		primList.m_FirstIndex = nFirstIndex;
		primList.m_NumIndices = nIndexCount;
	}
	DrawInternal( &primList, 1 );
}

void CMeshDX8::Draw( CPrimList *pLists, int nLists )
{
	Assert( m_pVertexBuffer );
	if ( !m_pVertexBuffer )
	{
		return;
	}

	if ( !ShaderUtil()->OnDrawMesh( this, pLists, nLists ) )
	{
		MarkAsDrawn();
		return;
	}

	DrawInternal( pLists, nLists );
}


void CMeshDX8::DrawInternal( CPrimList *pLists, int nLists )
{
	HandleLateCreation( Dx9Device() );

	// Make sure there's something to draw..
	int i;
	for ( i=0; i < nLists; i++ )
	{
		if ( pLists[i].m_NumIndices > 0 )
			break;
	}
	if ( i == nLists )
		return;

	// can't do these in selection mode!
	Assert( !ShaderAPI()->IsInSelectionMode() );

	if ( !SetRenderState( 0, 0 ) )
		return;

	s_pPrims = pLists;
	s_nPrims = nLists;

#ifndef NDEBUG
	for ( i = 0; i < nLists; ++i)
	{
		Assert( pLists[i].m_NumIndices > 0 );
	}
#endif

	s_FirstVertex = 0;
	s_NumVertices = m_pVertexBuffer->VertexCount();

	DrawMesh();
}


#ifdef CHECK_INDICES
void CMeshDX8::CheckIndices( CPrimList *pPrim, int numPrimitives )
{
	// dimhotepus: Simplified indices checking
	// g_pLastVertex - this is the current vertex buffer
	// g_pLastColorMesh - this is the current color mesh, if there is one.
	// g_pLastIndex - this is the current index buffer.
	// vertoffset : m_FirstIndex
	const auto mode = m_Mode;
	if (mode == D3DPT_TRIANGLELIST || mode == D3DPT_TRIANGLESTRIP) {
		Assert(pPrim->m_FirstIndex >= 0 &&
			pPrim->m_FirstIndex < g_pLastIndex->IndexCount());

		CVertexBuffer *pMesh = g_pLastVertex;
		Assert(pMesh);

		const int nIndexCount = mode == D3DPT_TRIANGLELIST
			? numPrimitives * 3 : numPrimitives + 2;

		for (int i = 0; i < 2; ++i)
		{
			Assert(s_FirstVertex >= 0 &&
				 (int)(s_FirstVertex + m_FirstIndex) < pMesh->VertexCount());

			for (int j = 0; j < nIndexCount; j++)
			{
				const unsigned index = g_pLastIndex->GetShadowIndex(j + pPrim->m_FirstIndex);

#ifndef NDEBUG
				AssertMsg(index >= s_FirstVertex && index < s_FirstVertex + s_NumVertices,
					"%s has invalid index: %u [%u..%u]\n", __FUNCTION__, index,
					s_FirstVertex, s_FirstVertex + s_NumVertices - 1);
#else
				if (index < s_FirstVertex || index >= s_FirstVertex + s_NumVertices)
				{
					Warning("%s has invalid index: %u [%u..%u]\n", __FUNCTION__, index,
						s_FirstVertex, s_FirstVertex + s_NumVertices - 1);
				}
#endif
			}

			if (!g_pLastColorMesh) return;

			pMesh = g_pLastColorMesh->m_pVertexBuffer;
			if (!pMesh) return;
		}
	}
}
#endif // CHECK_INDICES


//-----------------------------------------------------------------------------
// Actually does the dirty deed of rendering
//-----------------------------------------------------------------------------
void CMeshDX8::RenderPass()
{
	LOCK_SHADERAPI();
	VPROF( "CMeshDX8::RenderPass" );

	HandleLateCreation( Dx9Device() );

	Assert( m_Type != MATERIAL_HETEROGENOUS );

	// make sure the vertex format is a superset of the current material's
	// vertex format...
	if ( !IsValidVertexFormat( g_LastVertexFormat ) )
	{
		// dimhotepus: Once per material; null-safe (the name was read unchecked).
		ReportVertexFormatMismatch( ShaderAPI()->GetBoundMaterial() );
		return;
	}

	for ( int iPrim=0; iPrim < s_nPrims; iPrim++ )
	{
		CPrimList *pPrim = &s_pPrims[iPrim];

		// dimhotepus: <= 0, a negative count went to D3D as a huge UINT.
		if ( pPrim->m_NumIndices <= 0 )
			continue;

		if ( ( m_Type == MATERIAL_POINTS ) || ( m_Type == MATERIAL_INSTANCED_QUADS ) )
		{
			tmZone( TELEMETRY_LEVEL1, TMZF_NONE, "Dx9Device_DrawPrimitive" );

			// (For point/instanced-quad lists, we don't actually fill in indices, but we treat it as
			// though there are indices for the list up until here).
			Dx9Device()->DrawPrimitive( m_Mode, s_FirstVertex, pPrim->m_NumIndices );
		}
		else
		{
			const int numPrimitives = NumPrimitives( s_NumVertices, pPrim->m_NumIndices );

			// dimhotepus: Fewer indices than one primitive (a strip of < 3 gave
			// n - 2 <= 0, passed to D3D as 0 or a huge UINT): skip the draw.
			if ( numPrimitives > 0 )
			{
#ifdef CHECK_INDICES
				CheckIndices( pPrim, numPrimitives );
#endif // CHECK_INDICES
				{
					VPROF( "Dx9Device()->DrawIndexedPrimitive" );
					VPROF_INCREMENT_COUNTER( "DrawIndexedPrimitive", 1 );
					VPROF_INCREMENT_COUNTER( "numPrimitives", numPrimitives );
					VPROF_INCREMENT_GROUP_COUNTER( "render/DrawIndexedPrimitive", COUNTER_GROUP_TELEMETRY, 1 );
					VPROF_INCREMENT_GROUP_COUNTER( "render/numPrimitives", COUNTER_GROUP_TELEMETRY, 1 );

					Dx9Device()->DrawIndexedPrimitive( 
						m_Mode,			// Member of the D3DPRIMITIVETYPE enumerated type, describing the type of primitive to render. D3DPT_POINTLIST is not supported with this method.

						m_FirstIndex,	// Offset from the start of the vertex buffer to the first vertex index. An index of 0 in the index buffer refers to this location in the vertex buffer.

						s_FirstVertex,	// Minimum vertex index for vertices used during this call. This is a zero based index relative to BaseVertexIndex.
										// The first Vertex in the vertexbuffer that we are currently using for the current batch.

						s_NumVertices,	// Number of vertices used during this call. The first vertex is located at index: BaseVertexIndex + MinIndex.

						pPrim->m_FirstIndex, // Index of the first index to use when accesssing the vertex buffer. Beginning at StartIndex to index vertices from the vertex buffer.

						numPrimitives );// Number of primitives to render. The number of vertices used is a function of the primitive count and the primitive type.
				}
			}
			else
			{
				static std::atomic_bool s_bWarned{ false };
				AssertMsg( false, "%s: %d indices make no primitive (mode %d), draw skipped.\n",
					__FUNCTION__, pPrim->m_NumIndices, static_cast<int>( m_Mode ) );
				if ( !s_bWarned.exchange( true ) )
				{
					Warning( "%s: %d indices make no primitive (mode %d), draw skipped.\n",
						__FUNCTION__, pPrim->m_NumIndices, static_cast<int>( m_Mode ) );
				}
			}
		}
	}
}

//-----------------------------------------------------------------------------
//
// Dynamic mesh implementation
//
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// constructor, destructor
//-----------------------------------------------------------------------------
CDynamicMeshDX8::CDynamicMeshDX8() : CMeshDX8( "CDynamicMeshDX8" )
{
	m_nBufferId = 0;
	m_VertexOverride = false;
	m_IndexOverride = false;
	ResetVertexAndIndexCounts();
}

CDynamicMeshDX8::~CDynamicMeshDX8()
{
}


//-----------------------------------------------------------------------------
// Initializes the dynamic mesh
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::Init( int nBufferId )
{
	m_nBufferId = nBufferId;
}


//-----------------------------------------------------------------------------
// Resets buffering state
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::ResetVertexAndIndexCounts()
{
	m_TotalVertices = m_TotalIndices = 0;
	m_FirstIndex = m_nFirstVertex = -1;
	m_HasDrawn = false;
}


//-----------------------------------------------------------------------------
// Resets the state in case of a task switch
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::Reset()
{
	m_VertexFormat = 0;
	m_pVertexBuffer = 0;
	SafeRelease( &m_pIndexBuffer );
	ResetVertexAndIndexCounts();

	// Force the render state to be updated next time
	ResetMeshRenderState();
}


//-----------------------------------------------------------------------------
// Sets the vertex format associated with the dynamic mesh
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::SetVertexFormat( VertexFormat_t format )
{
	if ( g_pShaderDeviceDx8->IsDeactivated())
		return;

	if ( CompressionType( format ) != VERTEX_COMPRESSION_NONE )
	{
		// UNDONE: support compressed dynamic meshes if needed (pro: less VB memory, con: CMeshBuilder gets slower)
		Warning( "ERROR: dynamic meshes cannot use compressed vertices!\n" );
		Assert( 0 );
		format &= ~VERTEX_FORMAT_COMPRESSED;
	}

	if ((format != m_VertexFormat) || m_VertexOverride || m_IndexOverride)
	{
		m_VertexFormat = format;
		UseVertexBuffer( g_MeshMgr.FindOrCreateVertexBuffer( m_nBufferId, format ) );

		if ( m_nBufferId == 0 )
		{
			UseIndexBuffer( g_MeshMgr.GetDynamicIndexBuffer() );
		}

		m_VertexOverride = m_IndexOverride = false;
	}
}

void CDynamicMeshDX8::OverrideVertexBuffer( CVertexBuffer* pVertexBuffer )
{
	UseVertexBuffer( pVertexBuffer );
	m_VertexOverride = true;
}

void CDynamicMeshDX8::OverrideIndexBuffer( CIndexBuffer* pIndexBuffer )
{
	UseIndexBuffer( pIndexBuffer );
	m_IndexOverride = true;
}


//-----------------------------------------------------------------------------
// Do I need to reset the vertex format?
//-----------------------------------------------------------------------------
bool CDynamicMeshDX8::NeedsVertexFormatReset( VertexFormat_t fmt ) const
{
	return m_VertexOverride || m_IndexOverride || (m_VertexFormat != fmt);
}



//-----------------------------------------------------------------------------
// Locks/unlocks the entire mesh
//-----------------------------------------------------------------------------
bool CDynamicMeshDX8::HasEnoughRoom( int nVertexCount, int nIndexCount ) const
{
	if ( g_pShaderDeviceDx8->IsDeactivated() )
		return false;

	Assert( m_pVertexBuffer != NULL );

	// We need space in both the vertex and index buffer
	return m_pVertexBuffer->HasEnoughRoom( nVertexCount ) && 
		m_pIndexBuffer->HasEnoughRoom( nIndexCount );
}


//-----------------------------------------------------------------------------
// returns the number of indices in the mesh
//-----------------------------------------------------------------------------
int CDynamicMeshDX8::IndexCount( ) const
{
	return m_TotalIndices;
}


//-----------------------------------------------------------------------------
// Operation to do pre-lock	(only called for buffered meshes)
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::PreLock()
{
	if (m_HasDrawn)
	{
		// Start again then
		ResetVertexAndIndexCounts();
	}
}


//-----------------------------------------------------------------------------
// Locks/unlocks the entire mesh
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::LockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc )
{
	tmZoneFiltered( TELEMETRY_LEVEL0, 50, TMZF_NONE, "%s %d %d", __FUNCTION__, nVertexCount, nIndexCount );

	ShaderUtil()->SyncMatrices();

	{
		tmZoneFiltered( TELEMETRY_LEVEL0, 50, TMZF_NONE, "g_ShaderMutex.Lock" );
		g_ShaderMutex.Lock();
	}

	// Yes, this may well also be called from BufferedMesh but that's ok
	{
		tmZoneFiltered( TELEMETRY_LEVEL0, 50, TMZF_NONE, "PreLock" );
		PreLock();
	}

	if (m_VertexOverride)
	{
		nVertexCount = 0;
	}

	if (m_IndexOverride)
	{
		nIndexCount = 0;
	}

	{
		tmZoneFiltered( TELEMETRY_LEVEL0, 50, TMZF_NONE, "Lock" );
		Lock( nVertexCount, false, *static_cast<VertexDesc_t*>( &desc ) );
	}

	if (m_nFirstVertex < 0)
	{
		m_nFirstVertex = desc.m_nFirstVertex;
	}

	// When we're using a static index buffer or a flex mesh, the indices assume vertices start at 0
	if ( m_IndexOverride || HasFlexMesh() )
	{
		desc.m_nFirstVertex -= m_nFirstVertex;
	}

	// Don't add indices for points; DrawIndexedPrimitive not supported for them.
	if ( m_Type != MATERIAL_POINTS )
	{
		int nFirstIndex;
		{
			tmZoneFiltered( TELEMETRY_LEVEL0, 50, TMZF_NONE, "Lock nFirstIndex" );
			nFirstIndex = Lock( false, -1, nIndexCount, *static_cast<IndexDesc_t*>( &desc ) );
		}
		// dimhotepus: A lock with no indices gets the scratch buffer and 0, not
		// an index buffer position.  When it started the batch (a buffered mesh
		// locked with no indices, also right after a flush), the whole batch was
		// drawn from index 0.  The batch's indices start at the first lock that
		// really locks some.  Index override locks none and keeps the old value.
		if ( m_FirstIndex < 0 || ( m_TotalIndices == 0 && desc.m_nIndexSize != 0 ) )
		{
			m_FirstIndex = nFirstIndex;
		}
	}
	else
	{
		desc.m_pIndices = g_nScratchIndexBuffer;
		desc.m_nIndexSize = 0;
	}

	CBaseMeshDX8::m_bMeshLocked = true;
}


//-----------------------------------------------------------------------------
// Unlocks the mesh
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::UnlockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc )
{
	m_TotalVertices += nVertexCount;
	m_TotalIndices += nIndexCount;

	if (DebugTrace())
	{
		Spew( nVertexCount, nIndexCount, desc );
	}

	CMeshDX8::UnlockMesh( nVertexCount, nIndexCount, desc );

	// This is handled in the CMeshDX8::UnlockMesh above.
	//CBaseMeshDX8::m_bMeshLocked = false;
}


//-----------------------------------------------------------------------------
// Draws it
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::Draw( int nFirstIndex, int nIndexCount )
{
	if ( !ShaderUtil()->OnDrawMesh( this, nFirstIndex, nIndexCount ) )
	{
		MarkAsDrawn();
		return;
	}

	VPROF( "CDynamicMeshDX8::Draw" );

	m_HasDrawn = true;

	if (m_IndexOverride || m_VertexOverride || 
		( ( m_TotalVertices > 0 ) && ( m_TotalIndices > 0 || m_Type == MATERIAL_POINTS || m_Type == MATERIAL_INSTANCED_QUADS ) ) )
	{
		Assert( !m_IsDrawing );
		
		HandleLateCreation( Dx9Device() );

		// only have a non-zero first vertex when we are using static indices
		int nFirstVertex = m_VertexOverride ? 0 : m_nFirstVertex;
		int actualFirstVertex = m_IndexOverride ? nFirstVertex : 0;
		int nVertexOffsetInBytes = HasFlexMesh() ? nFirstVertex * g_MeshMgr.VertexFormatSize( GetVertexFormat() ) : 0;
		int baseIndex = m_IndexOverride ? 0 : m_FirstIndex;

		// Overriding with the dynamic index buffer, preserve state!
		if ( m_IndexOverride && m_pIndexBuffer == g_MeshMgr.GetDynamicIndexBuffer() )
		{
			baseIndex = m_FirstIndex;
		}

		VertexFormat_t fmt = m_VertexOverride ? GetVertexFormat() : VERTEX_FORMAT_INVALID;
		if ( !SetRenderState( nVertexOffsetInBytes, actualFirstVertex, fmt ) )
			return;

		// Draws a portion of the mesh
		int numVertices = m_VertexOverride ? m_pVertexBuffer->VertexCount() : m_TotalVertices;
		if ((nFirstIndex != -1) && (nIndexCount != 0))
		{
			nFirstIndex += baseIndex;
		}
		else
		{
			// by default we draw the whole thing
			nFirstIndex = baseIndex;
			if( m_IndexOverride )
			{
				nIndexCount = m_pIndexBuffer->IndexCount();
				Assert( nIndexCount != 0 );
			}
			else
			{
				nIndexCount = m_TotalIndices;
				// Fake out the index count	if we're drawing points/instanced-quads
				if ( ( m_Type == MATERIAL_POINTS ) || ( m_Type == MATERIAL_INSTANCED_QUADS ) )
				{
					nIndexCount = m_TotalVertices;
				}
				Assert( nIndexCount != 0 );
			}
		}

		// Fix up nFirstVertex to indicate the first vertex used in the data
		if ( !HasFlexMesh() )
		{
			actualFirstVertex = nFirstVertex - actualFirstVertex;
		}
		
		s_FirstVertex = actualFirstVertex;
		s_NumVertices = numVertices;
		
		// Build a primlist with 1 element..
		CPrimList prim;
		prim.m_FirstIndex = nFirstIndex;
		prim.m_NumIndices = nIndexCount;
		Assert( nIndexCount != 0 );
		s_pPrims = &prim;
		s_nPrims = 1;

		DrawMesh();

		s_pPrims = nullptr;
	}
}


//-----------------------------------------------------------------------------
// This is useful when we need to dynamically modify data; just set the
// render state and draw the pass immediately
//-----------------------------------------------------------------------------
void CDynamicMeshDX8::DrawSinglePassImmediately()
{
	if ((m_TotalVertices > 0) || (m_TotalIndices > 0))
	{
		Assert( !m_IsDrawing );

		// dimhotepus: Before SetRenderState, like Draw: it skips buffers without
		// their D3D buffer (FindMissingDrawBuffer), late creation makes them.
		HandleLateCreation( Dx9Device() );

		// Set the render state
		if ( SetRenderState( 0, 0 ) )
		{
			s_FirstVertex = m_nFirstVertex;
			s_NumVertices = m_TotalVertices;

			// Make a temporary PrimList to hold the indices.
			CPrimList prim( m_FirstIndex, m_TotalIndices );
			Assert( m_TotalIndices != 0 );
			s_pPrims = &prim;
			s_nPrims = 1;

			// Render it
			RenderPass();

			// dimhotepus: Do not leak stack variable. 
			s_pPrims = nullptr;
		}

		// We're done with our data
		ResetVertexAndIndexCounts();
	}
}

//-----------------------------------------------------------------------------
//
// A mesh that stores temporary vertex data in the correct format (for modification)
//
//-----------------------------------------------------------------------------
// Used in rendering sub-parts of the mesh
unsigned int CTempMeshDX8::s_NumIndices;
unsigned int CTempMeshDX8::s_FirstIndex;

//-----------------------------------------------------------------------------
// constructor, destructor
//-----------------------------------------------------------------------------
CTempMeshDX8::CTempMeshDX8( bool isDynamic )
	: m_VertexSize(0xFFFF),
	m_Type(MATERIAL_POINTS),
	m_LockedVerts(-1),
	m_LockedIndices(-1),
	m_IsDynamic(isDynamic)
{
#ifdef DBGFLAG_ASSERT
	m_Locked = false;
	m_InPass = false;
#endif
}

CTempMeshDX8::~CTempMeshDX8()
{
}

//-----------------------------------------------------------------------------
// Is the temp mesh dynamic?
//-----------------------------------------------------------------------------
bool CTempMeshDX8::IsDynamic() const
{
	return m_IsDynamic;
}


//-----------------------------------------------------------------------------
// Sets the vertex format
//-----------------------------------------------------------------------------
void CTempMeshDX8::SetVertexFormat( VertexFormat_t format )
{
	CBaseMeshDX8::SetVertexFormat(format);
	m_VertexSize = size_cast<unsigned short>( g_MeshMgr.VertexFormatSize( format ) );
}

//-----------------------------------------------------------------------------
// returns the # of vertices (static meshes only)
//-----------------------------------------------------------------------------
int CTempMeshDX8::VertexCount() const
{
	return m_VertexSize ? m_VertexData.Count() / m_VertexSize : 0;
}

//-----------------------------------------------------------------------------
// returns the # of indices 
//-----------------------------------------------------------------------------
int CTempMeshDX8::IndexCount( ) const
{
	return m_IndexData.Count();
}

void CTempMeshDX8::ModifyBeginEx( bool bReadOnly, int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc )
{
	Assert( !m_Locked );

	m_LockedVerts = nVertexCount;
	m_LockedIndices = nIndexCount;

	if( nVertexCount > 0 )
	{
		int vertexByteOffset = m_VertexSize * nFirstVertex;
		
		// Lock it baby
		unsigned char* pVertexMemory = &m_VertexData[vertexByteOffset];
		
		// Compute the vertex index..
		desc.m_nFirstVertex = vertexByteOffset / m_VertexSize;
		
		// Set up the mesh descriptor
		g_MeshMgr.ComputeVertexDescription( pVertexMemory, m_VertexFormat, desc );
	}
	else
	{
		desc.m_nFirstVertex = 0;
		// Set up the mesh descriptor
		g_MeshMgr.ComputeVertexDescription( 0, 0, desc );
	}

	if (m_Type != MATERIAL_POINTS && nIndexCount > 0 )
	{
		desc.m_pIndices = &m_IndexData[nFirstIndex];
		desc.m_nIndexSize = 1;
	}
	else
	{
		desc.m_pIndices = g_nScratchIndexBuffer;
		desc.m_nIndexSize = 0;
	}

#ifdef DBGFLAG_ASSERT
	m_Locked = true;
#endif
}

void CTempMeshDX8::ModifyBegin( int nFirstVertex, int nVertexCount, int nFirstIndex, int nIndexCount, MeshDesc_t& desc )
{
	ModifyBeginEx( false, nFirstVertex, nVertexCount, nFirstIndex, nIndexCount, desc );
}

void CTempMeshDX8::ModifyEnd( MeshDesc_t& desc )
{
#ifdef DBGFLAG_ASSERT
	Assert( m_Locked );
	m_Locked = false;
#endif
}

//-----------------------------------------------------------------------------
// Locks/unlocks the mesh
//-----------------------------------------------------------------------------
void CTempMeshDX8::LockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc )
{
	ShaderUtil()->SyncMatrices();

	g_ShaderMutex.Lock();

	Assert( !m_Locked );

	m_LockedVerts = nVertexCount;
	m_LockedIndices = nIndexCount;

	if( nVertexCount > 0 )
	{
		intp vertexByteOffset = m_VertexData.AddMultipleToTail( m_VertexSize * nVertexCount );
		
		// Lock it baby
		unsigned char* pVertexMemory = &m_VertexData[vertexByteOffset];
		
		// Compute the vertex index..
		desc.m_nFirstVertex = vertexByteOffset / m_VertexSize;
		
		// Set up the mesh descriptor
		g_MeshMgr.ComputeVertexDescription( pVertexMemory, m_VertexFormat, desc );
	}
	else
	{
		desc.m_nFirstVertex = 0;
		// Set up the mesh descriptor
		g_MeshMgr.ComputeVertexDescription( 0, 0, desc );
	}

	if (m_Type != MATERIAL_POINTS && nIndexCount > 0 )
	{
		intp nFirstIndex = m_IndexData.AddMultipleToTail( nIndexCount );
		desc.m_pIndices = &m_IndexData[nFirstIndex];
		desc.m_nIndexSize = 1;
	}
	else
	{
		desc.m_pIndices = g_nScratchIndexBuffer;
		desc.m_nIndexSize = 0;
	}

#ifdef DBGFLAG_ASSERT
	m_Locked = true;
#endif

	CBaseMeshDX8::m_bMeshLocked = true;
}

void CTempMeshDX8::UnlockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc )
{
	Assert( m_Locked );

	// Remove unused vertices and indices
	int verticesToRemove = m_LockedVerts - nVertexCount;
	if( verticesToRemove != 0 )
	{
		m_VertexData.RemoveMultiple( m_VertexData.Count() - verticesToRemove, verticesToRemove );
	}

	int indicesToRemove = m_LockedIndices - nIndexCount;
	if( indicesToRemove != 0 )
	{
		m_IndexData.RemoveMultiple( m_IndexData.Count() - indicesToRemove, indicesToRemove );
	}

#ifdef DBGFLAG_ASSERT
	m_Locked = false;
#endif

	CBaseMeshDX8::m_bMeshLocked = false;

	g_ShaderMutex.Unlock();
}

//-----------------------------------------------------------------------------
// Sets the primitive type
//-----------------------------------------------------------------------------
void CTempMeshDX8::SetPrimitiveType( MaterialPrimitiveType_t type )
{
	Assert( type != MATERIAL_INSTANCED_QUADS );
	m_Type = type;
}

MaterialPrimitiveType_t CTempMeshDX8::GetPrimitiveType( ) const
{
	return m_Type;
}

//-----------------------------------------------------------------------------
// Gets the dynamic mesh
//-----------------------------------------------------------------------------
CDynamicMeshDX8* CTempMeshDX8::GetDynamicMesh( )
{
	return static_cast<CDynamicMeshDX8*>(g_MeshMgr.GetActualDynamicMesh( m_VertexFormat ));
}

//-----------------------------------------------------------------------------
// Draws the entire mesh
//-----------------------------------------------------------------------------
void CTempMeshDX8::Draw( int nFirstIndex, int nIndexCount )
{
	if ( !ShaderUtil()->OnDrawMesh( this, nFirstIndex, nIndexCount ) )
	{
		MarkAsDrawn();
		return;
	}

	if (m_VertexData.Count() > 0)
	{
		if ( !g_pShaderDeviceDx8->IsDeactivated() )
		{
#ifdef DRAW_SELECTION
			if (!g_bDrawSelection && !ShaderAPI()->IsInSelectionMode())
#else
			if (!ShaderAPI()->IsInSelectionMode())
#endif
			{
				s_FirstIndex = nFirstIndex;
				s_NumIndices = nIndexCount;

				DrawMesh( );

				// This assertion fails if a BeginPass() call was not matched by 
				// a RenderPass() call
				Assert(!m_InPass);
			}
			else
			{
				TestSelection();
			}
		}

		// Clear out the data if this temp mesh is a dynamic one...
		if (m_IsDynamic)
		{
			m_VertexData.RemoveAll();
			m_IndexData.RemoveAll();
		}
	}
}

void CTempMeshDX8::CopyToMeshBuilder( 
	int iStartVert,		// Which vertices to copy.
	int nVerts, 
	int iStartIndex,	// Which indices to copy.
	int nIndices, 
	int indexOffset,	// This is added to each index.
	CMeshBuilder &builder )
{
	int startOffset = iStartVert * m_VertexSize;
	int endOffset = (iStartVert + nVerts) * m_VertexSize;
	Assert( startOffset >= 0 && startOffset <= m_VertexData.Count() );
	Assert( endOffset >= 0 && endOffset <= m_VertexData.Count() && endOffset >= startOffset );
	if ( endOffset > startOffset )
	{
		// FIXME: make this a method of CMeshBuilder (so the 'Position' pointer accessor can be removed)
		//        make sure it takes a VertexFormat_t parameter for src/dest match validation
		memcpy( (void*)builder.Position(), &m_VertexData[startOffset], endOffset - startOffset );
		builder.AdvanceVertices( nVerts );
	}

	for ( int i = 0; i < nIndices; ++i )
	{
		builder.Index( m_IndexData[iStartIndex+i] + indexOffset );
		builder.AdvanceIndex();
	}
}

//-----------------------------------------------------------------------------
// Selection mode helper functions
//-----------------------------------------------------------------------------
static DirectX::XMMATRIX XM_CALLCONV ComputeModelToView()
{
	// Get the modelview matrix...
	DirectX::XMMATRIX world, view;
	ShaderAPI()->GetMatrix( MATERIAL_MODEL, (float*)&world );
	ShaderAPI()->GetMatrix( MATERIAL_VIEW, (float*)&view );
	return world * view;
}

static float ComputeCullFactor( )
{
	D3DCULL cullMode = ShaderAPI()->GetCullMode();

	float cullFactor;
	switch(cullMode)
	{
	case D3DCULL_CCW:
		cullFactor = -1.0f;
		break;
		
	case D3DCULL_CW:
		cullFactor = 1.0f;
		break;

	default:
		cullFactor = 0.0f;
		break;
	};

	return cullFactor;
}

//-----------------------------------------------------------------------------
// Clip to viewport
//-----------------------------------------------------------------------------
static int g_NumClipVerts;
static DirectX::XMFLOAT3 g_ClipVerts[16];

static bool XM_CALLCONV PointInsidePlane( DirectX::XMFLOAT3 pVert, int normalInd, float val, bool nearClip )
{
	if ((val > 0) || nearClip)
		return (val - (&pVert.x)[normalInd] >= 0);
	else
		return ((&pVert.x)[normalInd] - val >= 0);
}

static DirectX::XMVECTOR XM_CALLCONV IntersectPlane( DirectX::XMFLOAT3 pStart, DirectX::XMFLOAT3 pEnd,
						    int normalInd, float val )
{
	DirectX::XMVECTOR start{ DirectX::XMLoadFloat3( &pStart ) };
	DirectX::XMVECTOR dir{ DirectX::XMVectorSubtract( DirectX::XMLoadFloat3( &pEnd ), start ) };

	float tvv = DirectX::XMVectorGetByIndex( dir, normalInd );
	Assert( tvv != 0.0f );
	float t = (val - (&pStart.x)[normalInd]) / tvv;

	DirectX::XMVECTOR pOutVert{ DirectX::XMVectorMultiplyAdd( dir, DirectX::XMVectorReplicate( t ), start ) };
	
	// Avoid any precision problems.
	pOutVert = DirectX::XMVectorSetByIndex( pOutVert, val, normalInd );

	return pOutVert;
}

template<size_t vertsSize>
static int ClipTriangleAgainstPlane( DirectX::XMFLOAT3* (&ppVert)[vertsSize], int nVertexCount,
			DirectX::XMFLOAT3** ppOutVert, int normalInd, float val, bool nearClip = false )
{
	Assert( vertsSize >= (size_t)nVertexCount );

	// Ye Olde Sutherland-Hodgman clipping algorithm
	int numOutVerts = 0;
	DirectX::XMFLOAT3* pStart = ppVert[nVertexCount-1];
	bool startInside = PointInsidePlane( *pStart, normalInd, val, nearClip );
	for (int i = 0; i < nVertexCount; ++i)
	{
		DirectX::XMFLOAT3* pEnd = ppVert[i];
		bool endInside = PointInsidePlane( *pEnd, normalInd, val, nearClip );
		if (endInside)
		{
			if (!startInside)
			{
				DirectX::XMStoreFloat3( &g_ClipVerts[g_NumClipVerts], IntersectPlane( *pStart, *pEnd, normalInd, val ) );
				ppOutVert[numOutVerts++] = &g_ClipVerts[g_NumClipVerts++];
			}
			ppOutVert[numOutVerts++] = pEnd;
		}
		else
		{
			if (startInside)
			{
				DirectX::XMStoreFloat3( &g_ClipVerts[g_NumClipVerts], IntersectPlane( *pStart, *pEnd, normalInd, val ) );
				ppOutVert[numOutVerts++] = &g_ClipVerts[g_NumClipVerts++];
			}
		}
		pStart = pEnd;
		startInside = endInside;
	}

	return numOutVerts;
}

void XM_CALLCONV CTempMeshDX8::ClipTriangle( DirectX::XMFLOAT3* (&ppVert)[3], float zNear, DirectX::FXMMATRIX projection )
{
	int i;
	int nVertexCount = 3;
	DirectX::XMFLOAT3* ppClipVert1[10];
	DirectX::XMFLOAT3* ppClipVert2[10];

	g_NumClipVerts = 0;

	// Clip against the near plane in view space to prevent negative w.
	// Clip against each plane
	nVertexCount = ClipTriangleAgainstPlane( ppVert, nVertexCount, ppClipVert1, 2, zNear, true );
	if (nVertexCount < 3)
		return;

	// Sucks that I have to do this, but I have to clip near plane in view space 
	// Clipping in projection space is screwy when w < 0
	// Transform the clipped points into projection space
	Assert( g_NumClipVerts <= 2 );
	for (i = 0; i < nVertexCount; ++i)
	{
		DirectX::XMVECTOR vert1 = DirectX::XMLoadFloat3( ppClipVert1[i] );
		if (ppClipVert1[i] == &g_ClipVerts[0])
		{
			DirectX::XMStoreFloat3( &g_ClipVerts[0], DirectX::XMVector3TransformCoord( vert1, projection ) );
		}
		else if (ppClipVert1[i] == &g_ClipVerts[1])
		{
			DirectX::XMStoreFloat3( &g_ClipVerts[1], DirectX::XMVector3TransformCoord( vert1, projection ) );
		}
		else
		{
			DirectX::XMStoreFloat3( &g_ClipVerts[g_NumClipVerts], DirectX::XMVector3TransformCoord( vert1, projection ) );

			ppClipVert1[i] = &g_ClipVerts[g_NumClipVerts++];
		}
	}

	nVertexCount = ClipTriangleAgainstPlane( ppClipVert1, nVertexCount, ppClipVert2, 2, 1.0f );
	if (nVertexCount < 3)
		return;

	nVertexCount = ClipTriangleAgainstPlane( ppClipVert2, nVertexCount, ppClipVert1, 0, 1.0f );
	if (nVertexCount < 3)
		return;

	nVertexCount = ClipTriangleAgainstPlane( ppClipVert1, nVertexCount, ppClipVert2, 0, -1.0f );
	if (nVertexCount < 3)
		return;

	nVertexCount = ClipTriangleAgainstPlane( ppClipVert2, nVertexCount, ppClipVert1, 1, 1.0f );
	if (nVertexCount < 3)
		return;
	
	nVertexCount = ClipTriangleAgainstPlane( ppClipVert1, nVertexCount, ppClipVert2, 1, -1.0f );
	if (nVertexCount < 3)
		return;

#ifdef DRAW_SELECTION
	if( 1 || g_bDrawSelection )
	{
		srand( *(int*)(&ppClipVert2[0]->x) ); 
		unsigned char r = (unsigned char)(rand() * 191.0f / VALVE_RAND_MAX) + 64;
		unsigned char g = (unsigned char)(rand() * 191.0f / VALVE_RAND_MAX) + 64;
		unsigned char b = (unsigned char)(rand() * 191.0f / VALVE_RAND_MAX) + 64;

		ShaderAPI()->SetupSelectionModeVisualizationState();

		CMeshBuilder* pMeshBuilder = ShaderAPI()->GetVertexModifyBuilder();
		IMesh* pMesh = GetDynamicMesh();
		pMeshBuilder->Begin( pMesh, MATERIAL_POLYGON, nVertexCount );
		
		for ( i = 0; i < nVertexCount; ++i)
		{
			pMeshBuilder->Position3fv( *ppClipVert2[i] );
			pMeshBuilder->Color3ub( r, g, b );
			pMeshBuilder->AdvanceVertex();
		}

		pMeshBuilder->End();
		pMesh->Draw();

		pMeshBuilder->Begin( pMesh, MATERIAL_LINE_LOOP, nVertexCount );
		
		for ( i = 0; i < nVertexCount; ++i)
		{
			pMeshBuilder->Position3fv( *ppClipVert2[i] );
			pMeshBuilder->Color3ub( 255, 255, 255 );
			pMeshBuilder->AdvanceVertex();
		}

		pMeshBuilder->End();
		pMesh->Draw();
	}
#endif

	// Compute closest and furthest verts
	float minz = ppClipVert2[0]->z, maxz = ppClipVert2[0]->z;
	for ( i = 1; i < nVertexCount; ++i )
	{
		float now = ppClipVert2[i]->z;
		if (now < minz)
			minz = now;
		else if (now > maxz)
			maxz = now;
	}

	ShaderAPI()->RegisterSelectionHit( minz, maxz );
}

//-----------------------------------------------------------------------------
// Selection mode 
//-----------------------------------------------------------------------------
void CTempMeshDX8::TestSelection()
{
	// Note that this doesn't take into account any vertex modification
	// done in a vertex shader. Also it doesn't take into account any clipping
	// done in hardware

	// Blow off points and lines; they don't matter
	if ((m_Type != MATERIAL_TRIANGLES) && (m_Type != MATERIAL_TRIANGLE_STRIP))
		return;

	DirectX::XMMATRIX projection;
	DirectX::XMMATRIX modelToView = ComputeModelToView();
	ShaderAPI()->GetMatrix( MATERIAL_PROJECTION, (float*)&projection );
	float zNear = -DirectX::XMVectorGetZ( projection.r[3] ) / DirectX::XMVectorGetZ( projection.r[2] );

	DirectX::XMFLOAT3* pPos[3];
	DirectX::XMVECTOR edge[2];
	DirectX::XMVECTOR normal;

	intp numTriangles;
	if (m_Type == MATERIAL_TRIANGLES)
		numTriangles = m_IndexData.Count() / 3;
	else
		numTriangles = m_IndexData.Count() - 2;

	float cullFactor = ComputeCullFactor();

	// Makes the lovely loop simpler
	if (m_Type == MATERIAL_TRIANGLE_STRIP)
		cullFactor *= -1.0f;

	// We'll need some temporary memory to tell us if we're transformed the vert
	int nVertexCount = m_VertexData.Count() / m_VertexSize;
	static CUtlVector< unsigned char > transformedVert;
	int transformedVertSize = (nVertexCount + 7) >> 3;
	transformedVert.RemoveAll();
	transformedVert.EnsureCapacity( transformedVertSize );
	transformedVert.AddMultipleToTail( transformedVertSize );
	memset( transformedVert.Base(), 0, transformedVertSize );

	intp indexPos;
	for (intp i = 0; i < numTriangles; ++i)
	{
		// Get the three indices
		if (m_Type == MATERIAL_TRIANGLES)
		{
			indexPos = i * 3;
		}
		else
		{
			Assert( m_Type == MATERIAL_TRIANGLE_STRIP );
			cullFactor *= -1.0f;
			indexPos = i;
		}

		// BAH. Gotta clip to the near clip plane in view space to prevent
		// negative w coords; negative coords throw off the projection-space clipper.

		// Get the three positions in view space
		int inFrontIdx = -1;
		for (int j = 0; j < 3; ++j)
		{
			int index = m_IndexData[indexPos];
			DirectX::XMFLOAT3* pPosition = (DirectX::XMFLOAT3*)&m_VertexData[index * m_VertexSize];
			if ((transformedVert[index >> 3] & (1 << (index & 0x7))) == 0)
			{
				DirectX::XMVECTOR position = DirectX::XMVector3TransformCoord( DirectX::XMLoadFloat3(pPosition), modelToView );
				transformedVert[index >> 3] |= (1 << (index & 0x7));
				DirectX::XMStoreFloat3( pPosition, position );
			}

			pPos[j] = pPosition;
			if (pPos[j]->z < 0.0f)
				inFrontIdx = j;
			++indexPos;
		}

		// all points are behind the camera
		if (inFrontIdx < 0)
			continue;

		// backface cull....
		edge[0] = DirectX::XMVectorSubtract( DirectX::XMLoadFloat3( pPos[1] ), DirectX::XMLoadFloat3( pPos[0] ) );
		edge[1] = DirectX::XMVectorSubtract( DirectX::XMLoadFloat3( pPos[2] ), DirectX::XMLoadFloat3( pPos[0] ) );
		normal = DirectX::XMVector3Cross( edge[0], edge[1] );

		float dot = DirectX::XMVectorGetX( DirectX::XMVector3Dot( normal, DirectX::XMLoadFloat3( pPos[inFrontIdx] ) ) );

		if (dot * cullFactor > 0.0f)
			continue;

		// Clip to viewport
		ClipTriangle( pPos, zNear, projection );
	}
}

//-----------------------------------------------------------------------------
// Begins a render pass
//-----------------------------------------------------------------------------
void CTempMeshDX8::BeginPass( )
{
	Assert( !m_InPass );

#ifdef DBGFLAG_ASSERT
	m_InPass = true;
#endif

	CMeshBuilder* pMeshBuilder = ShaderAPI()->GetVertexModifyBuilder();

	CDynamicMeshDX8* pMesh = GetDynamicMesh( );

	int nIndexCount;
	int nFirstIndex;
	if ((s_FirstIndex == UINT_MAX) && (s_NumIndices == 0))
	{
		nIndexCount = m_IndexData.Count();
		nFirstIndex = 0;
	}
	else
	{
		nIndexCount = s_NumIndices;
		nFirstIndex = s_FirstIndex;
	}
	
	int nVertexCount = m_VertexData.Count() / m_VertexSize;
	pMeshBuilder->Begin( pMesh, m_Type, nVertexCount, nIndexCount );

	// Copy in the vertex data...
	// Note that since we pad the vertices, it's faster for us to simply
	// copy the fields we're using...
	Assert( pMeshBuilder->BaseVertexData() );
	memcpy( pMeshBuilder->BaseVertexData(), m_VertexData.Base(), m_VertexData.Count() );
	pMeshBuilder->AdvanceVertices( m_VertexData.Count() / m_VertexSize );

	for ( int i = 0; i < nIndexCount; ++i )
	{
		pMeshBuilder->Index( m_IndexData[nFirstIndex+i] );
		pMeshBuilder->AdvanceIndex();
	}

	// NOTE: The client is expected to modify the data after this call is made
	pMeshBuilder->Reset();
}

//-----------------------------------------------------------------------------
// Draws a single pass
//-----------------------------------------------------------------------------
void CTempMeshDX8::RenderPass()
{
	Assert( m_InPass );

#ifdef DBGFLAG_ASSERT
	m_InPass = false;
#endif

	// Have the shader API modify the vertex data as it needs
	// This vertex data is modified based on state set by the material
	ShaderAPI()->ModifyVertexData( );

	// Done building the mesh
	ShaderAPI()->GetVertexModifyBuilder()->End();

	// Have the dynamic mesh render a single pass...
	GetDynamicMesh()->DrawSinglePassImmediately();
}

//-----------------------------------------------------------------------------
//
// Buffered mesh implementation
//
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// constructor, destructor
//-----------------------------------------------------------------------------

CBufferedMeshDX8::CBufferedMeshDX8() : m_IsFlushing(false), m_WasRendered(true)
{
	m_pMesh = NULL;
	m_LastIndex = USHRT_MAX;
	m_ExtraIndices = USHRT_MAX;
	m_FlushNeeded = false;

#ifdef DEBUG_BUFFERED_STATE
	m_BufferedStateSet = false;
#endif
}

CBufferedMeshDX8::~CBufferedMeshDX8()
{
}


//-----------------------------------------------------------------------------
// Sets the mesh
//-----------------------------------------------------------------------------
void CBufferedMeshDX8::SetMesh( CBaseMeshDX8* pMesh )
{
	if (m_pMesh != pMesh)
	{
		ShaderAPI()->FlushBufferedPrimitives();
		m_pMesh = pMesh;
	}
}


//-----------------------------------------------------------------------------
// Spews the mesh data
//-----------------------------------------------------------------------------
void CBufferedMeshDX8::Spew( int nVertexCount, int nIndexCount, const MeshDesc_t &spewDesc )
{
	if ( m_pMesh )
	{
		m_pMesh->Spew( nVertexCount, nIndexCount, spewDesc );
	}
}


//-----------------------------------------------------------------------------
// Sets the material
//-----------------------------------------------------------------------------
void CBufferedMeshDX8::SetVertexFormat( VertexFormat_t format )
{
	Assert( m_pMesh );
	if (m_pMesh->NeedsVertexFormatReset(format))
	{
		ShaderAPI()->FlushBufferedPrimitives();
		m_pMesh->SetVertexFormat( format );
	}
}

void CBufferedMeshDX8::SetMorphFormat( MorphFormat_t format )
{
	Assert( m_pMesh );
	m_pMesh->SetMorphFormat( format );
}

VertexFormat_t CBufferedMeshDX8::GetVertexFormat( ) const
{
	Assert( m_pMesh );
	return m_pMesh->GetVertexFormat();
}

void CBufferedMeshDX8::SetMaterial( IMaterial* pMaterial )
{
#ifndef NDEBUG
	Assert( m_pMesh );
	m_pMesh->SetMaterial( pMaterial );
#endif
}

void CBufferedMeshDX8::ValidateData( int nVertexCount, int nIndexCount, const MeshDesc_t & spewDesc )
{
#ifndef NDEBUG
	Assert( m_pMesh );
	m_pMesh->ValidateData( nVertexCount, nIndexCount, spewDesc );
#endif
}


//-----------------------------------------------------------------------------
// Sets the flex mesh to render with this mesh
//-----------------------------------------------------------------------------
void CBufferedMeshDX8::SetFlexMesh( IMesh *pMesh, int nVertexOffsetInBytes )
{
	// FIXME: Probably are situations where we don't need to flush,
	// but this is going to look different in a very short while, so I'm not going to bother
	ShaderAPI()->FlushBufferedPrimitives();
	m_pMesh->SetFlexMesh( pMesh, nVertexOffsetInBytes );
}


//-----------------------------------------------------------------------------
// checks to see if it was rendered..
//-----------------------------------------------------------------------------
void CBufferedMeshDX8::ResetRendered()
{
	m_WasRendered = false;
}

bool CBufferedMeshDX8::WasNotRendered() const
{
	return !m_WasRendered;
}


//-----------------------------------------------------------------------------
// "Draws" it
//-----------------------------------------------------------------------------
void CBufferedMeshDX8::Draw( int nFirstIndex, int nIndexCount )
{
	if ( !ShaderUtil()->OnDrawMesh( this, nFirstIndex, nIndexCount ) )
	{
		m_WasRendered = true;
		MarkAsDrawn();
		return;
	}
	
	Assert( !m_IsFlushing && !m_WasRendered );

	// Gotta draw all of the buffered mesh
	Assert( (nFirstIndex == -1) && (nIndexCount == 0) );

	// No need to draw it more than once...
	m_WasRendered = true;

	// We've got something to flush
	m_FlushNeeded = true;

	// Less than 0 indices indicates we were using a standard buffer
	if ( m_pMesh->HasFlexMesh() || !ShaderUtil()->GetConfig().bBufferPrimitives )
	{
		ShaderAPI()->FlushBufferedPrimitives();
	}
}


//-----------------------------------------------------------------------------
// Sets the primitive mode
//-----------------------------------------------------------------------------

void CBufferedMeshDX8::SetPrimitiveType( MaterialPrimitiveType_t type )
{
	Assert( type != MATERIAL_INSTANCED_QUADS && type != MATERIAL_HETEROGENOUS );

	if (type != GetPrimitiveType())
	{
		ShaderAPI()->FlushBufferedPrimitives();
		m_pMesh->SetPrimitiveType(type);
	}
}

MaterialPrimitiveType_t CBufferedMeshDX8::GetPrimitiveType( ) const
{
	return m_pMesh->GetPrimitiveType();
}


//-----------------------------------------------------------------------------
// Locks/unlocks the entire mesh
//-----------------------------------------------------------------------------
void CBufferedMeshDX8::LockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc )
{
	ShaderUtil()->SyncMatrices();

	Assert( m_pMesh );
	Assert( m_WasRendered );

	// Do some pre-lock processing
	m_pMesh->PreLock();

	// for tristrips, gotta make degenerate ones...
	const MaterialPrimitiveType_t type = m_pMesh->GetPrimitiveType();
	int nExtraIndices = ComputeTriStripLinkIndexCount( type, m_pMesh->IndexCount() );

	// Flush if we gotta
	if ( !m_pMesh->HasEnoughRoom( nVertexCount, nIndexCount + nExtraIndices ) )
	{
		ShaderAPI()->FlushBufferedPrimitives();

		// dimhotepus: The link indices were computed for the batch the flush just
		// drew.  The strip goes into a new batch now: linking it to the drawn one
		// flipped its winding (odd old count) and referenced a vertex outside the
		// new draw's range (CheckIndices "invalid index").  PreLock starts the new
		// batch (only if the flush drew), recompute for it.
		m_pMesh->PreLock();
		nExtraIndices = ComputeTriStripLinkIndexCount( type, m_pMesh->IndexCount() );
	}

	// The link writes below: the last index, again for 3, then skip the slot
	// UnlockMesh fills with the strip's first index.
	static_assert( kMinTriStripLinkIndexCount == 2 && kMaxTriStripLinkIndexCount == 3 );
	static_assert( kMaxTriStripLinkIndexCount <= (std::numeric_limits<decltype( m_ExtraIndices )>::max)() );
	// m_LastIndex holds an index copied from / to the index buffer, no truncation.
	static_assert( std::is_same_v<decltype( m_LastIndex ), std::remove_pointer_t<decltype( IndexDesc_t::m_pIndices )>> );
	m_ExtraIndices = static_cast<decltype( m_ExtraIndices )>( nExtraIndices );
	nIndexCount += nExtraIndices;

	m_pMesh->LockMesh( nVertexCount, nIndexCount, desc );

//	This is taken care of in the function above.
//	CBaseMeshDX8::m_bMeshLocked = true;

	// Deal with fixing up the tristrip..
	if ( m_ExtraIndices > 0 && desc.m_nIndexSize )
	{
		char buf[32];
		if (DebugTrace())
		{
			if (m_ExtraIndices == 3)
				V_sprintf_safe(buf,"Link Index: %d %d\n", m_LastIndex, m_LastIndex);
			else
				V_sprintf_safe(buf,"Link Index: %d\n", m_LastIndex);
			Plat_DebugString(buf);
		}
		*desc.m_pIndices++ = m_LastIndex;
		if (m_ExtraIndices == 3)
		{
			*desc.m_pIndices++ = m_LastIndex;
		}

		// Leave room for the last padding index
		++desc.m_pIndices;
	}

	m_WasRendered = false;

#ifdef DEBUG_BUFFERED_MESHES
	if (m_BufferedStateSet)
	{
		BufferedState_t compare;
		ShaderAPI()->GetBufferedState( compare );
		Assert( !memcmp( &compare, &m_BufferedState, sizeof(compare) ) );
	}
	else
	{
		ShaderAPI()->GetBufferedState( m_BufferedState );
		m_BufferedStateSet = true;
	}
#endif
}


//-----------------------------------------------------------------------------
// Locks/unlocks the entire mesh
//-----------------------------------------------------------------------------
void CBufferedMeshDX8::UnlockMesh( int nVertexCount, int nIndexCount, MeshDesc_t& desc )
{
	Assert( m_pMesh );

	// Gotta fix up the first index to batch strips reasonably
	if ((m_pMesh->GetPrimitiveType() == MATERIAL_TRIANGLE_STRIP) && desc.m_nIndexSize )
	{
		// dimhotepus: Only when the strip has indices.  With none, m_pIndices[-1]
		// is before the locked range (or the unwritten padding index) and the
		// links would join nothing: drop the reserved link indices, keep the
		// previous strip's last index.
		if ( nIndexCount > 0 )
		{
			if (m_ExtraIndices > 0)
			{
				*(desc.m_pIndices - 1) = *desc.m_pIndices;

				if (DebugTrace())
				{
					char buf[32];
					V_sprintf_safe(buf,"Link Index: %d\n", *desc.m_pIndices);
					Plat_DebugString(buf);
				}
			}

			// Remember the last index for next time
			m_LastIndex = desc.m_pIndices[nIndexCount - 1];

			nIndexCount += m_ExtraIndices;
		}
	}

	m_pMesh->UnlockMesh( nVertexCount, nIndexCount, desc );

//	This is taken care of in the function above.
//	CBaseMeshDX8::m_bMeshLocked = false;
}


//-----------------------------------------------------------------------------
// Renders a pass
//-----------------------------------------------------------------------------

void CBufferedMeshDX8::RenderPass()
{
	// this should never be called!
	Assert(0);
}

//-----------------------------------------------------------------------------
// Flushes queued data
//-----------------------------------------------------------------------------

void CBufferedMeshDX8::Flush( )
{
	// If you are hitting this assert you are causing a flush between a 
	// meshbuilder begin/end and you are more than likely losing rendering data.
	AssertOnce( !CBaseMeshDX8::m_bMeshLocked );

	if ( m_pMesh && !m_IsFlushing && m_FlushNeeded )
	{
		VPROF( "CBufferedMeshDX8::Flush" );

#ifdef DEBUG_BUFFERED_MESHES
		if( m_BufferedStateSet )
		{
			BufferedState_t compare;
			ShaderAPI()->GetBufferedState( compare );
			Assert( !memcmp( &compare, &m_BufferedState, sizeof(compare) ) );
			m_BufferedStateSet = false;
		}
#endif

		m_IsFlushing = true;

		// Actually draws the data using the mesh's material
		static_cast<IMesh*>(m_pMesh)->Draw();

		m_IsFlushing = false;
		m_FlushNeeded = false;

		m_pMesh->SetFlexMesh( NULL, 0 );
	}
}

//-----------------------------------------------------------------------------
//
// Mesh manager implementation
//
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// Constructor, destructor
//-----------------------------------------------------------------------------
CMeshMgr::CMeshMgr() : 
	m_pDynamicIndexBuffer(0), 
	m_pVertexIDBuffer(0),
	m_DynamicVertexBuffer( SHADER_BUFFER_TYPE_DYNAMIC, VERTEX_FORMAT_UNKNOWN, DYNAMIC_VERTEX_BUFFER_MEMORY, "dynamic" ),
	m_DynamicIndexBuffer( SHADER_BUFFER_TYPE_DYNAMIC, MATERIAL_INDEX_FORMAT_16BIT, INDEX_BUFFER_SIZE, "dynamic" ),
	m_DynamicTempMesh(true),
	m_pCurrentVertexBuffer( NULL ),
	m_CurrentVertexFormat( 0 ),
	m_pCurrentIndexBuffer( NULL )
{
	m_BufferedMode = false;
	m_bUseFatVertices = false;
	m_nIndexBufferOffset = 0;
	m_PrimitiveType = MATERIAL_POINTS;
	m_nFirstIndex = -1;
	m_nNumIndices = -1;
	memset( m_pVertexBufferOffset, 0, sizeof(m_pVertexBufferOffset) );
	memset( m_pCurrentVertexStride, 0, sizeof(m_pCurrentVertexStride) );
	memset( m_pFirstVertex, 0, sizeof(m_pFirstVertex) );
	memset( m_pVertexCount, 0, sizeof(m_pVertexCount) );
	m_nUnusedVertexFields = 0;
	m_nUnusedTextureCoords = 0;
}

CMeshMgr::~CMeshMgr()
{
}


//-----------------------------------------------------------------------------
// Initialize, shutdown
//-----------------------------------------------------------------------------
void CMeshMgr::Init()
{
	m_DynamicMesh.Init( 0 );
	m_DynamicFlexMesh.Init( 1 );

	CreateDynamicIndexBuffer();

	// If we're running in vs3.0, allocate a vertexID buffer
	CreateVertexIDBuffer();

	CreateZeroVertexBuffer();

	m_BufferedMode = true;
}

void CMeshMgr::Shutdown()
{
	CleanUp();
}


//-----------------------------------------------------------------------------
// Task switch...
//-----------------------------------------------------------------------------
void CMeshMgr::ReleaseBuffers()
{
	CleanUp();
	m_DynamicMesh.Reset( );
	m_DynamicFlexMesh.Reset( );
}

void CMeshMgr::RestoreBuffers()
{
	Init();
}


//-----------------------------------------------------------------------------
// Cleans up vertex and index buffers
//-----------------------------------------------------------------------------
void CMeshMgr::CleanUp()
{
	DestroyDynamicIndexBuffer();

	DestroyVertexBuffers();

	// If we're running in vs3.0, allocate a vertexID buffer
	DestroyVertexIDBuffer();
	DestroyZeroVertexBuffer();
}

//-----------------------------------------------------------------------------
// Fills a vertexID buffer
//-----------------------------------------------------------------------------
void CMeshMgr::FillVertexIDBuffer( CVertexBuffer *pVertexIDBuffer, int nCount )
{
	// Fill the buffer with the values 0->(nCount-1)
	int nBaseVertexIndex = 0;
	float *pBuffer = (float*)pVertexIDBuffer->Lock( nCount, nBaseVertexIndex );	
	for ( int i = 0; i < nCount; ++i )
	{
		*pBuffer++ = (float)i;
	}
	pVertexIDBuffer->Unlock( nCount );
}

//-----------------------------------------------------------------------------
// Creates, destroys the dynamic index buffer
//-----------------------------------------------------------------------------
void CMeshMgr::CreateDynamicIndexBuffer()
{
	DestroyDynamicIndexBuffer();
	SafeAssign( &m_pDynamicIndexBuffer, new CIndexBuffer( Dx9Device(), INDEX_BUFFER_SIZE, ShaderAPI()->UsingSoftwareVertexProcessing(), true ) );
}

void CMeshMgr::DestroyDynamicIndexBuffer()
{
	SafeRelease( &m_pDynamicIndexBuffer );
}

//-----------------------------------------------------------------------------
// Creates, destroys the vertexID buffer
//-----------------------------------------------------------------------------
void CMeshMgr::CreateVertexIDBuffer()
{
	DestroyVertexIDBuffer();

	// Track mesh allocations
	g_VBAllocTracker->TrackMeshAllocations( "CreateVertexIDBuffer" );
	if ( g_pHardwareConfig->HasFastVertexTextures() )
	{
		m_pVertexIDBuffer = new CVertexBuffer( Dx9Device(), 0, 0, sizeof(float), 
			VERTEX_BUFFER_SIZE, TEXTURE_GROUP_STATIC_VERTEX_BUFFER_OTHER, ShaderAPI()->UsingSoftwareVertexProcessing() );
		FillVertexIDBuffer( m_pVertexIDBuffer, VERTEX_BUFFER_SIZE );
	}
	g_VBAllocTracker->TrackMeshAllocations( NULL );
}

void CMeshMgr::CreateZeroVertexBuffer()
{
	if ( !m_pZeroVertexBuffer )
	{
		// In GL glVertexAttribPointer() doesn't support strides of 0, so we need to allocate a dummy vertex buffer large enough to handle 16-bit indices with a stride of 4 byte per vertex, plus a bit more for safety (in case basevertexindex is > 0).
		// We could also try just disabling any vertex attribs that fetch from stream 2 and need 0's, but AMD reports this could hit a slow path in the driver. Argh.
		const uint nBufSize = IsOpenGL() ? ( 65536 * 2 * 4 ) : 4096;
		HRESULT hr = Dx9Device()->CreateVertexBuffer( nBufSize, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &m_pZeroVertexBuffer, NULL );
		if ( SUCCEEDED( hr ) )
		{
			void *pData = NULL;
			hr = m_pZeroVertexBuffer->Lock( 0, nBufSize, &pData, D3DLOCK_NOSYSLOCK );
			if ( SUCCEEDED( hr ) && pData )
			{
				V_memset( pData, 0, nBufSize );
				hr = m_pZeroVertexBuffer->Unlock();

				Assert(SUCCEEDED(hr));
			}
		}
	}
}

void CMeshMgr::DestroyZeroVertexBuffer()
{
	if ( m_pZeroVertexBuffer )
	{
		m_pZeroVertexBuffer.Release();
	}
}

void CMeshMgr::DestroyVertexIDBuffer()
{
	if ( m_pVertexIDBuffer )
	{
		delete m_pVertexIDBuffer;
		m_pVertexIDBuffer = NULL;
	}
}

CVertexBuffer *CMeshMgr::GetVertexIDBuffer( )
{
	return m_pVertexIDBuffer;
}


//-----------------------------------------------------------------------------
// Unused vertex fields
//-----------------------------------------------------------------------------
void CMeshMgr::MarkUnusedVertexFields( unsigned int nFlags, int nTexCoordCount, bool *pUnusedTexCoords )
{
	m_nUnusedVertexFields = nFlags;
	m_nUnusedTextureCoords = 0;
	for ( int i = 0; i < nTexCoordCount; ++i )
	{
		if ( pUnusedTexCoords[i] )
		{
			m_nUnusedTextureCoords |= ( 1 << i );
		}
	}
}


//-----------------------------------------------------------------------------
// Is the mesh dynamic?
//-----------------------------------------------------------------------------
bool CMeshMgr::IsDynamicMesh( IMesh* pMesh ) const
{
	return ( pMesh == &m_DynamicMesh ) || ( pMesh == &m_DynamicFlexMesh );
}

bool CMeshMgr::IsBufferedDynamicMesh( IMesh* pMesh ) const
{
	return ( pMesh == &m_BufferedMesh );
}

bool CMeshMgr::IsDynamicVertexBuffer( IVertexBuffer *pVertexBuffer ) const
{
	return ( pVertexBuffer == &m_DynamicVertexBuffer );
}

bool CMeshMgr::IsDynamicIndexBuffer( IIndexBuffer *pIndexBuffer ) const
{
	return ( pIndexBuffer == &m_DynamicIndexBuffer );
}

//-----------------------------------------------------------------------------
// Discards the dynamic vertex and index buffer
//-----------------------------------------------------------------------------
void CMeshMgr::DiscardVertexBuffers()
{
	VPROF_BUDGET( "CMeshMgr::DiscardVertexBuffers", VPROF_BUDGETGROUP_SWAP_BUFFERS );
	// This shouldn't be necessary, but it seems to be on GeForce 2
	// It helps when running WC and the engine simultaneously.
	ResetMeshRenderState();

	if ( !g_pShaderDeviceDx8->IsDeactivated() )
	{
		for (intp i = m_DynamicVertexBuffers.Count(); --i >= 0; )
		{
			m_DynamicVertexBuffers[i].m_pBuffer->FlushAtFrameStart();
		}
		m_pDynamicIndexBuffer->FlushAtFrameStart();
	}
}


//-----------------------------------------------------------------------------
// Releases all dynamic vertex buffers
//-----------------------------------------------------------------------------
void CMeshMgr::DestroyVertexBuffers()
{
	// Necessary for cleanup
	RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
	RECORD_INT( -1 );
	RECORD_INT( 0 );
	RECORD_INT( 0 );
	RECORD_INT( 0 );
	D3DSetStreamSource( 0, 0, 0, 0 );

	RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
	RECORD_INT( -1 );
	RECORD_INT( 1 );
	RECORD_INT( 0 );
	RECORD_INT( 0 );
	D3DSetStreamSource( 1, 0, 0, 0 );

	RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
	RECORD_INT( -1 );
	RECORD_INT( 2 );
	RECORD_INT( 0 );
	RECORD_INT( 0 );
	D3DSetStreamSource( 2, 0, 0, 0 );

	RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
	RECORD_INT( -1 );
	RECORD_INT( 3 );
	RECORD_INT( 0 );
	RECORD_INT( 0 );
	D3DSetStreamSource( 3, 0, 0, 0 );

	for (intp i = m_DynamicVertexBuffers.Count(); --i >= 0; )
	{
		delete m_DynamicVertexBuffers[i].m_pBuffer;
	}
	m_DynamicVertexBuffers.RemoveAll();
	m_DynamicMesh.Reset();
	m_DynamicFlexMesh.Reset();
}


//-----------------------------------------------------------------------------
// Flushes the dynamic mesh
//-----------------------------------------------------------------------------
void CMeshMgr::Flush()
{
	m_BufferedMesh.HandleLateCreation( Dx9Device() );
	m_BufferedMesh.Flush();
}


//-----------------------------------------------------------------------------
// Creates, destroys static meshes
//-----------------------------------------------------------------------------
IMesh* CMeshMgr::CreateStaticMesh( VertexFormat_t format, const char *pTextureBudgetGroup, IMaterial * pMaterial )
{
	// FIXME: Use a fixed-size allocator
	CMeshDX8* pNewMesh = new CMeshDX8( pTextureBudgetGroup );
	pNewMesh->SetVertexFormat( format );
	if ( pMaterial != NULL )
	{
		pNewMesh->SetMorphFormat( pMaterial->GetMorphFormat() );
		pNewMesh->SetMaterial( pMaterial );
	}
#ifndef NDEBUG
	{
		AUTO_LOCK( m_StaticMeshesMutex );
		m_StaticMeshes.insert( pNewMesh );
	}
#endif
	return pNewMesh;
}

void CMeshMgr::DestroyStaticMesh( IMesh* pMesh )
{
	// Don't destroy the dynamic mesh!
	Assert( !IsDynamicMesh( pMesh ) );
	CBaseMeshDX8* pMeshImp = static_cast<CBaseMeshDX8*>(pMesh);
#ifndef NDEBUG
	{
		// dimhotepus: Static meshes are CMeshDX8 (CreateStaticMesh).
		static_assert( std::is_base_of_v<CBaseMeshDX8, CMeshDX8>,
			"Static meshes must derive from CBaseMeshDX8." );
		AUTO_LOCK( m_StaticMeshesMutex );
		m_StaticMeshes.erase( static_cast<const CMeshDX8 *>( pMeshImp ) );
	}
#endif
	delete pMeshImp;
}

//-----------------------------------------------------------------------------
// Lists the live static meshes by budget group, debug builds only
//-----------------------------------------------------------------------------
void CMeshMgr::SpewLiveStaticMeshes() const
{
#ifndef NDEBUG
	// dimhotepus: Name the owners of buffers left at ReleaseResources: the
	// budget group is the subsystem that created the mesh ("Model Verts" =
	// studiorender, "World Verts", "Displacement Verts", "Lighting Verts" =
	// static prop color meshes in the engine).  Materials are not touched, they
	// can be gone for exactly these meshes.
	constexpr int kMaxExamples{ 4 };

	struct MeshExample_t
	{
		VertexFormat_t m_Format;
		int m_nVertices;
		int m_nIndices;
	};

	struct GroupStats_t
	{
		const char *m_pName{ nullptr };
		int m_nMeshes{ 0 };
		int m_nVertexBuffers{ 0 };
		int m_nIndexBuffers{ 0 };
		int64 m_nVertices{ 0 };
		int64 m_nIndices{ 0 };
		int m_nExamples{ 0 };
		MeshExample_t m_Examples[kMaxExamples]{};
	};
	static_assert( std::is_trivially_copyable_v<GroupStats_t>,
		"GroupStats_t lives in a CUtlVector, which copies with memcpy." );

	CUtlVector<GroupStats_t> groups;
	std::unordered_set<const CIndexBuffer *> indexBuffers;
	int nStaticVertexBuffers = 0;
	size_t nStaticMeshes = 0;

	{
		AUTO_LOCK( m_StaticMeshesMutex );
		nStaticMeshes = m_StaticMeshes.size();

		for ( const CMeshDX8 *pMesh : m_StaticMeshes )
		{
			const char *pName = pMesh->m_pTextureGroupName ? pMesh->m_pTextureGroupName : "(no group)";

			intp iGroup = 0;
			while ( iGroup < groups.Count() && V_strcmp( groups[iGroup].m_pName, pName ) != 0 )
			{
				++iGroup;
			}
			if ( iGroup == groups.Count() )
			{
				iGroup = groups.AddToTail( GroupStats_t{ pName } );
			}

			GroupStats_t &group = groups[iGroup];
			++group.m_nMeshes;

			const int nVertices = pMesh->m_pVertexBuffer ? pMesh->m_pVertexBuffer->VertexCount() : 0;
			const int nIndices = pMesh->m_pIndexBuffer ? pMesh->m_pIndexBuffer->IndexCount() : 0;

			if ( pMesh->m_pVertexBuffer )
			{
				++group.m_nVertexBuffers;
				group.m_nVertices += nVertices;
				++nStaticVertexBuffers;
			}

			// Index buffers are reference counted and can be shared.
			if ( pMesh->m_pIndexBuffer && indexBuffers.insert( pMesh->m_pIndexBuffer ).second )
			{
				++group.m_nIndexBuffers;
				group.m_nIndices += nIndices;
			}

			if ( group.m_nExamples < kMaxExamples && ( pMesh->m_pVertexBuffer || pMesh->m_pIndexBuffer ) )
			{
				group.m_Examples[group.m_nExamples++] = { pMesh->GetVertexFormat(), nVertices, nIndices };
			}
		}
	}

	const int nVertexBuffers = CVertexBuffer::BufferCount();
	const int nIndexBuffers = CIndexBuffer::BufferCount();

	Warning( __FUNCTION__ ": %d vertex and %d index buffers alive, %zu static meshes:\n",
		nVertexBuffers, nIndexBuffers, nStaticMeshes );

	for ( const GroupStats_t &group : groups )
	{
		Warning( "  '%s': %d meshes, %d vertex buffers (%lld vertices), %d index buffers (%lld indices).\n",
			group.m_pName, group.m_nMeshes,
			group.m_nVertexBuffers, static_cast<long long>( group.m_nVertices ),
			group.m_nIndexBuffers, static_cast<long long>( group.m_nIndices ) );

		for ( int i = 0; i < group.m_nExamples; ++i )
		{
			const MeshExample_t &example = group.m_Examples[i];
			Warning( "    format 0x%llx, %d vertices, %d indices.\n",
				static_cast<unsigned long long>( example.m_Format ), example.m_nVertices, example.m_nIndices );
		}
	}

	Warning( "  Not owned by static meshes: %d vertex buffers, %d index buffers.\n",
		nVertexBuffers - nStaticVertexBuffers,
		nIndexBuffers - static_cast<int>( indexBuffers.size() ) );
#endif
}

//-----------------------------------------------------------------------------
// Gets at the *real* dynamic mesh
//-----------------------------------------------------------------------------
IMesh* CMeshMgr::GetActualDynamicMesh( VertexFormat_t format )
{
	m_DynamicMesh.SetVertexFormat( format );
	return &m_DynamicMesh;
}

//-----------------------------------------------------------------------------
// Copy a static mesh index buffer to a dynamic mesh index buffer
//-----------------------------------------------------------------------------
void CMeshMgr::CopyStaticMeshIndexBufferToTempMeshIndexBuffer( CTempMeshDX8 *pDstIndexMesh,
															   CMeshDX8 *pSrcIndexMesh )
{
	tmZoneFiltered( TELEMETRY_LEVEL0, 50, TMZF_NONE, "%s", __FUNCTION__ );

	Assert( !pSrcIndexMesh->IsDynamic() );
	int nIndexCount = pSrcIndexMesh->IndexCount();
	
	CMeshBuilder dstMeshBuilder;
	dstMeshBuilder.Begin( pDstIndexMesh, pSrcIndexMesh->GetPrimitiveType(), 0, nIndexCount );
	CIndexBuffer *srcIndexBuffer = pSrcIndexMesh->GetIndexBuffer();
	int dummy = 0;
	unsigned short *srcIndexArray = srcIndexBuffer->Lock( false, nIndexCount, dummy, 0 );
	for( int i = 0; i < nIndexCount; i++ )
	{
		dstMeshBuilder.Index( srcIndexArray[i] );
		dstMeshBuilder.AdvanceIndex();
	}
	srcIndexBuffer->Unlock( 0 );
	dstMeshBuilder.End();
}


IMesh *CMeshMgr::GetFlexMesh()
{
	if ( g_pMaterialSystemHardwareConfig->SupportsPixelShaders_2_b() )
	{
		// FIXME: Kinda ugly size.. 28 bytes
		m_DynamicFlexMesh.SetVertexFormat( VERTEX_POSITION | VERTEX_NORMAL | VERTEX_WRINKLE | VERTEX_FORMAT_USE_EXACT_FORMAT );
	}
	else
	{
		// Same size as a pair of float3s (24 bytes)
		m_DynamicFlexMesh.SetVertexFormat( VERTEX_POSITION | VERTEX_NORMAL | VERTEX_FORMAT_USE_EXACT_FORMAT );
	}
	return &m_DynamicFlexMesh;
}

//-----------------------------------------------------------------------------
// Gets at the dynamic mesh
//-----------------------------------------------------------------------------
IMesh* CMeshMgr::GetDynamicMesh( IMaterial* pMaterial, VertexFormat_t vertexFormat, int nHWSkinBoneCount,
	bool buffered, IMesh* pVertexOverride, IMesh* pIndexOverride )
{
	tmZoneFiltered( TELEMETRY_LEVEL0, 50, TMZF_NONE, "%s", __FUNCTION__ );

	// dimhotepus: Material must not be nullptr.
	Assert( (pMaterial != NULL) && ((IMaterialInternal *)pMaterial)->IsRealTimeVersion() );

	// Can't be buffered if we're overriding the buffers
	if ( pVertexOverride || pIndexOverride )
	{
		buffered = false;
	}

	// When going from buffered to unbuffered mode, need to flush..
	if ((m_BufferedMode != buffered) && m_BufferedMode)
	{
		m_BufferedMesh.SetMesh(0);
	}
	m_BufferedMode = buffered;

	IMaterialInternal* pMatInternal = static_cast<IMaterialInternal*>(pMaterial);

	bool needTempMesh = ShaderAPI()->IsInSelectionMode();

#ifdef DRAW_SELECTION
	if( g_bDrawSelection )
	{
		needTempMesh = true;
	}
#endif

	CBaseMeshDX8* pMesh;

	if ( needTempMesh )
	{
		// These haven't been implemented yet for temp meshes!
		// I'm not a hundred percent sure how to implement them; it would
		// involve a lock and a copy at least, which would stall the entire
		// rendering pipeline.
		Assert( !pVertexOverride );
		
		if( pIndexOverride )
		{
			CopyStaticMeshIndexBufferToTempMeshIndexBuffer( &m_DynamicTempMesh,
				( CMeshDX8 * )pIndexOverride );
		}
		pMesh = &m_DynamicTempMesh;
	}
	else
	{
		pMesh = &m_DynamicMesh;
	}

	if ( m_BufferedMode )
	{
		Assert( !m_BufferedMesh.WasNotRendered() );
		m_BufferedMesh.SetMesh( pMesh );
		pMesh = &m_BufferedMesh;
	}

	if( !pVertexOverride )
	{
		// Remove VERTEX_FORMAT_COMPRESSED from the material's format (dynamic meshes don't
		// support compression, and all materials should support uncompressed verts too)
		VertexFormat_t materialFormat = pMatInternal->GetVertexFormat() & ~VERTEX_FORMAT_COMPRESSED;
		VertexFormat_t fmt = ( vertexFormat != 0 ) ? vertexFormat : materialFormat;
		if ( vertexFormat != 0 )
		{
			int nVertexFormatBoneWeights = NumBoneWeights( vertexFormat );
			if ( nHWSkinBoneCount < nVertexFormatBoneWeights )
			{
				nHWSkinBoneCount = nVertexFormatBoneWeights;
			}
		}

		// Force the requested number of bone weights
		fmt &= ~VERTEX_BONE_WEIGHT_MASK;
		if ( nHWSkinBoneCount > 0 )
		{
			fmt |= VERTEX_BONEWEIGHT( 2 );
			fmt |= VERTEX_BONE_INDEX;
		}

		pMesh->SetVertexFormat( fmt );
	}
	else
	{
		CBaseMeshDX8 *pDX8Mesh = static_cast<CBaseMeshDX8*>(pVertexOverride);
		pMesh->SetVertexFormat( pDX8Mesh->GetVertexFormat() );
	}
	pMesh->SetMorphFormat( pMatInternal->GetMorphFormat() );
	pMesh->SetMaterial( pMatInternal );

	// Note this works because we're guaranteed to not be using a buffered mesh
	// when we have overrides on
	// FIXME: Make work for temp meshes
	if ( pMesh == &m_DynamicMesh )
	{
		CBaseMeshDX8* pBaseVertex = static_cast<CBaseMeshDX8*>( pVertexOverride );
		if ( pBaseVertex )
		{
			m_DynamicMesh.OverrideVertexBuffer( pBaseVertex->GetVertexBuffer() );
		}

		CBaseMeshDX8* pBaseIndex = static_cast<CBaseMeshDX8*>( pIndexOverride );
		if ( pBaseIndex )
		{
			m_DynamicMesh.OverrideIndexBuffer( pBaseIndex->GetIndexBuffer() );
		}
	}

	return pMesh;
}


//-----------------------------------------------------------------------------
// Used to construct vertex data
//-----------------------------------------------------------------------------
void CMeshMgr::ComputeVertexDescription( unsigned char* pBuffer, 
	VertexFormat_t vertexFormat, MeshDesc_t& desc ) const
{
	ComputeVertexDesc( pBuffer, vertexFormat, (VertexDesc_t &)desc );
}


//-----------------------------------------------------------------------------
// Computes the vertex format
//-----------------------------------------------------------------------------
VertexFormat_t CMeshMgr::ComputeVertexFormat( unsigned int flags, 
			int nTexCoordArraySize, int* pTexCoordDimensions, int numBoneWeights,
			int userDataSize ) const
{
	// Construct a bitfield that makes sense and is unique from the standard FVF formats
	VertexFormat_t fmt = flags & ~VERTEX_FORMAT_USE_EXACT_FORMAT;

	if ( g_pHardwareConfig->SupportsCompressedVertices() == VERTEX_COMPRESSION_NONE )
	{
		// Vertex compression is disabled - make sure all materials
		// say "No!" to compressed verts ( tested in IsValidVertexFormat() )
		fmt &= ~VERTEX_FORMAT_COMPRESSED;
	}

	// This'll take 3 bits at most
	Assert( numBoneWeights <= 4 );

	if ( numBoneWeights > 0 )
	{
		fmt |= VERTEX_BONEWEIGHT( 2 ); // Always exactly two weights
	}

	// Size is measured in # of floats
	Assert( userDataSize <= 4 );
	fmt |= VERTEX_USERDATA_SIZE(userDataSize);

	// NOTE: If pTexCoordDimensions isn't specified, then nTexCoordArraySize
	// is interpreted as meaning that we have n 2D texcoords in the first N texcoord slots
	nTexCoordArraySize = min( nTexCoordArraySize, (int)VERTEX_MAX_TEXTURE_COORDINATES );
	for ( int i = 0; i < nTexCoordArraySize; ++i )
	{
		if ( pTexCoordDimensions )
		{
			Assert( pTexCoordDimensions[i] >= 0 && pTexCoordDimensions[i] <= 4 );
			fmt |= VERTEX_TEXCOORD_SIZE( (TextureStage_t)i, pTexCoordDimensions[i] );
		}
		else 
		{
			fmt |= VERTEX_TEXCOORD_SIZE( (TextureStage_t)i, 2 );
		}
	}

	return fmt;
}


//-----------------------------------------------------------------------------
// Use fat vertices (for tools)
//-----------------------------------------------------------------------------
void CMeshMgr::UseFatVertices( bool bUseFat )
{
	m_bUseFatVertices = bUseFat;
}


//-----------------------------------------------------------------------------
// Returns the number of vertices we can render using the dynamic mesh
//-----------------------------------------------------------------------------
void CMeshMgr::GetMaxToRender( IMesh *pMesh, bool bMaxUntilFlush, int *pMaxVerts, int *pMaxIndices )
{
	CBaseMeshDX8 *pBaseMesh = static_cast<CBaseMeshDX8*>( pMesh );
	if ( !pBaseMesh )
	{
		*pMaxVerts = 0;
		*pMaxIndices = m_pDynamicIndexBuffer->IndexCount();
		return;
	}

	if ( IsBufferedDynamicMesh( pMesh ) )
	{
		pBaseMesh = (CBaseMeshDX8*)static_cast<CBufferedMeshDX8*>( pBaseMesh )->GetMesh();
		pMesh = pBaseMesh;
	}

	// Static mesh? Max you can use is 65535
	if ( !IsDynamicMesh( pMesh ) )
	{
		*pMaxVerts = 65535;
		*pMaxIndices = 65535;
		return;
	}

	CVertexBuffer *pVertexBuffer = pBaseMesh->GetVertexBuffer();
	CIndexBuffer *pIndexBuffer = pBaseMesh->GetIndexBuffer();

	if ( !pVertexBuffer )
	{
		*pMaxVerts = 0;
		*pMaxIndices = 0;
		return;
	}

	if ( !bMaxUntilFlush )
	{
		*pMaxVerts = ShaderAPI()->GetCurrentDynamicVBSize() / pVertexBuffer->VertexSize();
		if ( *pMaxVerts > 65535 )
		{
			*pMaxVerts = 65535;
		}
		*pMaxIndices = pIndexBuffer ? pIndexBuffer->IndexCount() : 0;
		return;
	}

	*pMaxVerts = pVertexBuffer->NumVerticesUntilFlush();
	*pMaxIndices = pIndexBuffer ? pIndexBuffer->IndexCount() - pIndexBuffer->IndexPosition() : 0;
	if ( *pMaxVerts == 0 )
	{
		*pMaxVerts = ShaderAPI()->GetCurrentDynamicVBSize() / pVertexBuffer->VertexSize();
	}
	if ( *pMaxVerts > 65535 )
	{
		*pMaxVerts = 65535;
	}
	if ( *pMaxIndices == 0 )
	{
		*pMaxIndices = pIndexBuffer ? pIndexBuffer->IndexCount() : 0;
	}
}

int CMeshMgr::GetMaxVerticesToRender( IMaterial *pMaterial )
{
	// dimhotepus: Material must not be nullptr.
	Assert( (pMaterial != NULL) && ((IMaterialInternal *)pMaterial)->IsRealTimeVersion() );

	// Be conservative, assume no compression (in here, we don't know if the caller will used a compressed VB or not)
	// FIXME: allow the caller to specify which compression type should be used to compute size from the vertex format
	//        (this can vary between multiple VBs/Meshes using the same material)
	VertexFormat_t fmt = pMaterial->GetVertexFormat() & ~VERTEX_FORMAT_COMPRESSED;
	int nVertexSize = VertexFormatSize( fmt );
	if ( nVertexSize == 0 )
	{
		// unable to determine vertex format information, possibly due to device loss.
		Warning( "bad vertex size for material %s\n", pMaterial->GetName() );
		return 0;
	}

	int nMaxVerts = ShaderAPI()->GetCurrentDynamicVBSize() / nVertexSize;
	return MIN( nMaxVerts, 65535 );
}

int CMeshMgr::GetMaxIndicesToRender( )
{
	return INDEX_BUFFER_SIZE;
}

//-----------------------------------------------------------------------------
// Returns a vertex buffer appropriate for the flags
//-----------------------------------------------------------------------------
CVertexBuffer *CMeshMgr::FindOrCreateVertexBuffer( int nDynamicBufferId, VertexFormat_t vertexFormat )
{
	int vertexSize = VertexFormatSize( vertexFormat );

	while ( m_DynamicVertexBuffers.Count() <= nDynamicBufferId )
	{
		// Track VB allocations (override any prior allocator string set higher up on the callstack)
		g_VBAllocTracker->TrackMeshAllocations( NULL );
		g_VBAllocTracker->TrackMeshAllocations( "CMeshMgr::FindOrCreateVertexBuffer (dynamic VB)" );

		// create the single 1MB dynamic vb that will be shared amongst all consumers
		// the correct thing is to use the largest expected vertex format size of max elements, but this
		// creates an undesirably large buffer - instead create the buffer we want, and fix consumers that bork
		// NOTE: GetCurrentDynamicVBSize returns a smaller value during level transitions
		int nBufferMemory = ShaderAPI()->GetCurrentDynamicVBSize();
		intp nIndex = m_DynamicVertexBuffers.AddToTail();
		m_DynamicVertexBuffers[nIndex].m_VertexSize = 0;
		m_DynamicVertexBuffers[nIndex].m_pBuffer = new CVertexBuffer( Dx9Device(), 0, 0, 
			nBufferMemory / VERTEX_BUFFER_SIZE, VERTEX_BUFFER_SIZE, TEXTURE_GROUP_STATIC_VERTEX_BUFFER_OTHER, ShaderAPI()->UsingSoftwareVertexProcessing(), true ); 

		g_VBAllocTracker->TrackMeshAllocations( NULL );
	}
	
	if ( m_DynamicVertexBuffers[nDynamicBufferId].m_VertexSize != vertexSize )
	{
		// provide caller with dynamic vb in expected format
		// NOTE: GetCurrentDynamicVBSize returns a smaller value during level transitions
		int nBufferMemory = ShaderAPI()->GetCurrentDynamicVBSize();
		m_DynamicVertexBuffers[nDynamicBufferId].m_VertexSize = vertexSize;
		m_DynamicVertexBuffers[nDynamicBufferId].m_pBuffer->ChangeConfiguration( vertexSize, nBufferMemory );

		// size changed means stream stride needs update
		// mark cached stream state as invalid to reset stream
		if ( nDynamicBufferId == 0 )
		{
			g_pLastVertex = NULL;
		}
	}

	return m_DynamicVertexBuffers[nDynamicBufferId].m_pBuffer;
}

CIndexBuffer *CMeshMgr::GetDynamicIndexBuffer()
{
	return m_pDynamicIndexBuffer;
}

IVertexBuffer *CMeshMgr::GetDynamicVertexBuffer( IMaterial *pMaterial, bool buffered )
{
	Assert( 0 );
	return NULL;
//	return ( IMeshDX8 * )GetDynamicMesh( pMaterial, buffered, NULL, NULL );
}

IIndexBuffer *CMeshMgr::GetDynamicIndexBuffer( IMaterial *pMaterial, bool buffered )
{
	Assert( 0 );
	return NULL;
//	return ( IMeshDX8 * )GetDynamicMesh( pMaterial, buffered, NULL, NULL );
}


//-----------------------------------------------------------------------------
IVertexBuffer *CMeshMgr::CreateVertexBuffer( ShaderBufferType_t type, VertexFormat_t fmt, int nVertexCount, const char *pBudgetGroup )
{
	// FIXME: Use a fixed-size allocator
	CVertexBufferDx8 *pNewVertexBuffer = new CVertexBufferDx8( type, fmt, nVertexCount, pBudgetGroup );
	return pNewVertexBuffer;
}

IIndexBuffer *CMeshMgr::CreateIndexBuffer( ShaderBufferType_t bufferType, MaterialIndexFormat_t fmt, int nIndexCount, const char *pBudgetGroup )
{
	switch( bufferType )
	{
	case SHADER_BUFFER_TYPE_STATIC:
	case SHADER_BUFFER_TYPE_DYNAMIC:
		{
			CIndexBufferDx8 *pIndexBuffer = new CIndexBufferDx8( bufferType, fmt, nIndexCount, pBudgetGroup );
			return pIndexBuffer;
		}
	case SHADER_BUFFER_TYPE_STATIC_TEMP:
	case SHADER_BUFFER_TYPE_DYNAMIC_TEMP:
		Assert( 0 );
		return NULL;
	default:
		Assert( 0 );
		return NULL;
	}
}

void CMeshMgr::DestroyVertexBuffer( IVertexBuffer *pVertexBuffer )
{
	if ( pVertexBuffer && !IsDynamicVertexBuffer( pVertexBuffer ) )
	{
		// dimhotepus: Unbind it.  It stayed bound and Draw used the freed buffer.
		if ( m_pCurrentVertexBuffer && static_cast<IVertexBuffer *>( m_pCurrentVertexBuffer ) == pVertexBuffer )
		{
			m_pCurrentVertexBuffer = nullptr;
			m_pCurrentVertexStride[0] = 0;
		}

		delete pVertexBuffer;
	}
}

void CMeshMgr::DestroyIndexBuffer( IIndexBuffer *pIndexBuffer )
{
	if ( pIndexBuffer && !IsDynamicIndexBuffer( pIndexBuffer ) )
	{
		// dimhotepus: Unbind it.  It stayed bound and Draw used the freed buffer.
		if ( m_pCurrentIndexBuffer && static_cast<IIndexBuffer *>( m_pCurrentIndexBuffer ) == pIndexBuffer )
		{
			m_pCurrentIndexBuffer = nullptr;
		}

		delete pIndexBuffer;
	}
}

// Do we need to specify the stream here in the case of locking multiple dynamic VBs on different streams?
IVertexBuffer *CMeshMgr::GetDynamicVertexBuffer( int streamID, VertexFormat_t vertexFormat, bool bBuffered )
{
	if ( CompressionType( vertexFormat ) != VERTEX_COMPRESSION_NONE )
	{
		// UNDONE: support compressed dynamic meshes if needed (pro: less VB memory, con: time spent compressing)
		DebuggerBreak();
		return NULL;
	}

	// MESHFIXME
#if 0
	if ( ( m_BufferedMode != bBuffered ) && m_BufferedMode )
	{
		m_BufferedIndexBuffer.SetIndexBuffer( NULL );
	}
#endif

	m_BufferedMode = bBuffered;
	Assert( !m_BufferedMode ); // MESHFIXME: don't deal with buffered VBs yet.

	bool needTempMesh = ShaderAPI()->IsInSelectionMode();
	
#ifdef DRAW_SELECTION
	if( g_bDrawSelection )
	{
		needTempMesh = true;
	}
#endif

	Assert( !needTempMesh ); // MESHFIXME: don't support temp meshes here yet.

	CVertexBufferDx8 *pVertexBuffer;

	if ( needTempMesh )
	{
		Assert( 0 ); // MESHFIXME: don't do this yet.
//		pVertexBuffer = &m_DynamicTempVertexBuffer;
		pVertexBuffer = NULL;
	}
	else
	{
		pVertexBuffer = &m_DynamicVertexBuffer;
	}

	if ( m_BufferedMode )
	{
		Assert( 0 ); // don't support this yet.
#if 0
		Assert( !m_BufferedMesh.WasNotRendered() );
		m_BufferedMesh.SetMesh( pMesh );
		pMesh = &m_BufferedMesh;
#endif
	}

	return pVertexBuffer;
}

IIndexBuffer *CMeshMgr::GetDynamicIndexBuffer( MaterialIndexFormat_t fmt, bool bBuffered )
{
	m_BufferedMode = bBuffered;

	Assert( !m_BufferedMode );

#ifdef DBGFLAG_ASSERT
	bool needTempMesh = 
#endif
		ShaderAPI()->IsInSelectionMode();

#ifdef DRAW_SELECTION
	if( g_bDrawSelection )
	{
		needTempMesh = true;
	}
#endif

	Assert( !needTempMesh ); // don't handle this yet. MESHFIXME

	CIndexBufferBase *pIndexBuffer = &m_DynamicIndexBuffer;
	return pIndexBuffer;
}

void CMeshMgr::SetVertexIDStreamState()
{
	// MESHFIXME : This path is only used for the new index/vertex buffer interfaces.
	bool bUsingVertexID = false;//IsUsingVertexID();
//	if ( bUsingVertexID != g_bUsingVertexID )
	{
		if ( bUsingVertexID )
		{
			// NOTE: Morphing doesn't work with dynamic buffers!!! BLEAH
			// It's because the indices (which are not 0 based for dynamic buffers)
			// are accessing both the vertexID buffer + the regular vertex buffer.
			// This *might* be fixable with baseVertexIndex?
			Assert( !m_pCurrentVertexBuffer->IsDynamic() );

			CVertexBuffer *pVertexIDBuffer = g_MeshMgr.GetVertexIDBuffer( );
			RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
			RECORD_INT( pVertexIDBuffer->UID() );
			RECORD_INT( 3 );
			RECORD_INT( 0 );
			RECORD_INT( pVertexIDBuffer->VertexSize() );

			D3DSetStreamSource( 3, pVertexIDBuffer->GetInterface(), 0, pVertexIDBuffer->VertexSize() );
			pVertexIDBuffer->HandlePerFrameTextureStats( ShaderAPI()->GetCurrentFrameCounter() );
		}
		else
		{
			RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
			RECORD_INT( -1 );	// vertex buffer id
			RECORD_INT( 3 );	// stream
			RECORD_INT( 0 );	// vertex offset
			RECORD_INT( 0 );	// vertex size

			D3DSetStreamSource( 3, 0, 0, 0 );
		}
		g_bUsingVertexID = bUsingVertexID;
	}
}

void CMeshMgr::SetColorStreamState()
{
	if ( g_pLastColorMesh )
	{
		RECORD_COMMAND( DX8_SET_STREAM_SOURCE, 4 );
		RECORD_INT( -1 );	// vertex buffer id
		RECORD_INT( 1 );	// stream
		RECORD_INT( 0 );	// vertex offset
		RECORD_INT( 0 );	// vertex size

		D3DSetStreamSource( 1, 0, 0, 0 );
	}
	g_pLastColorMesh = NULL;
	g_nLastColorMeshVertOffsetInBytes = 0;
}

void CMeshMgr::SetVertexStreamState( int nVertOffsetInBytes, int nVertexStride )
{
	// Calls in here assume shader support...
	if ( HardwareConfig()->SupportsVertexAndPixelShaders() )
	{
		// Set a 4kb all-zero static VB into the flex/wrinkle stream with a stride of 0 bytes, so the vertex shader always reads valid floating point values (otherwise it can get NaN's/Inf's, and under OpenGL this is bad on NVidia)
		// togl requires non-zero strides, but on D3D9 we can set a stride of 0 for a little more efficiency.
		D3DSetStreamSource( 2, g_MeshMgr.GetZeroVertexBuffer(), 0, IsOpenGL() ? 4 : 0 );

		// cFlexScale.x masks flex in vertex shader
		if ( g_pHardwareConfig->Caps().m_SupportsVertexShaders_2_0 )
		{
			constexpr float c[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			ShaderAPI()->SetVertexShaderConstant( VERTEX_SHADER_FLEXSCALE, c, 1 );
		}

		g_bFlexMeshStreamSet = false;
	}

	// MESHFIXME : This path is only used for the new index/vertex buffer interfaces.
	if ( g_pLastVertex || ( g_pLastVertexBuffer != m_pCurrentVertexBuffer->GetDx9Buffer() ) || 
		( g_nLastVertOffsetInBytes != nVertOffsetInBytes ) || ( g_nLastVertStride != nVertexStride ))
	{
		Assert( m_pCurrentVertexBuffer && m_pCurrentVertexBuffer->GetDx9Buffer() );

		D3DSetStreamSource( 0, m_pCurrentVertexBuffer->GetDx9Buffer(), nVertOffsetInBytes, nVertexStride );
		m_pCurrentVertexBuffer->HandlePerFrameTextureStats( ShaderAPI()->GetCurrentFrameCounter() );

		g_pLastVertex = NULL;
		g_nLastVertStride = nVertexStride;
		g_pLastVertexBuffer = m_pCurrentVertexBuffer->GetDx9Buffer();
		g_nLastVertOffsetInBytes = nVertOffsetInBytes;
	}
}

bool CMeshMgr::SetRenderState( int nVertexOffsetInBytes, int nFirstVertexIdx, VertexFormat_t vertexFormat, int nVertexStride )
{
	// Can't set the state if we're deactivated
	if ( g_pShaderDeviceDx8->IsDeactivated() )
	{
		ResetMeshRenderState();
		return false;
	}

	// make sure the vertex format is a superset of the current material's
	// vertex format...
	// MESHFIXME : This path is only used for the new index/vertex buffer interfaces.
#if 0
	// FIXME
	if ( !IsValidVertexFormat( vertexFormat ) )
	{
		Warning( "Material %s is being applied to a model, you need $model=1 in the .vmt file!\n",
			ShaderAPI()->GetBoundMaterial()->GetName() );
		return false;
	}
#endif

	// dimhotepus: Bound buffers without their D3D buffers (static ones whose
	// creation failed, see CVertexBufferDx8::Lock): D3D9 got a null stream /
	// index buffer.  Skipped like mesh draws (CMeshDX8::FindMissingDrawBuffer).
	// GetDx9Buffer uploads a pending shadow first, which creates the buffer.
	CIndexBufferDx8 *const pIndexBuffer = assert_cast< CIndexBufferDx8* >( m_pCurrentIndexBuffer );
	if ( m_pCurrentVertexBuffer && m_pCurrentVertexBuffer->GetDx9Buffer() &&
		 pIndexBuffer && pIndexBuffer->GetDx9Buffer() )
	{
		SetVertexIDStreamState();
		SetColorStreamState();
		SetVertexStreamState( nVertexOffsetInBytes, nVertexStride );
		SetIndexStreamState( nFirstVertexIdx );

		return true;
	}

	static std::atomic_bool s_bWarned{ false };
	if ( !s_bWarned.exchange( true, std::memory_order_relaxed ) )
	{
		Warning( "Skipping bound buffer draw without a D3D %s buffer (creation failed?). Further skips are not reported.\n",
			m_pCurrentVertexBuffer && m_pCurrentVertexBuffer->GetDx9Buffer() ? "index" : "vertex" );
	}
	return false;
}

// Indices per primitive of the only type the bound buffer draw supports.
static constexpr int kBoundBufferIndicesPerTriangle = 3;

void CMeshMgr::BindVertexBuffer( int nStreamID, IVertexBuffer *pVertexBuffer, int nOffsetInBytes, int nFirstVertex, int nVertexCount, VertexFormat_t fmt, int nRepetitions )
{
	static_assert( std::extent_v<decltype( m_pVertexBufferOffset )> == MAX_DX8_STREAMS );
	static_assert( std::extent_v<decltype( m_pCurrentVertexStride )> == MAX_DX8_STREAMS );
	static_assert( std::extent_v<decltype( m_pFirstVertex )> == MAX_DX8_STREAMS );
	static_assert( std::extent_v<decltype( m_pVertexCount )> == MAX_DX8_STREAMS );

	// FIXME: Multiple stream support isn't implemented yet
	// dimhotepus: Only stream 0.  Another id replaced the stream 0 buffer with
	// its own (drawn with stream 0's offset / stride), and an id outside
	// [0, MAX_DX8_STREAMS) wrote past the per stream arrays: ignore the bind.
	if ( nStreamID == 0 )
	{
		m_pCurrentVertexBuffer = static_cast< CVertexBufferDx8 * >( pVertexBuffer ); 
		m_CurrentVertexFormat = fmt;
		m_pVertexBufferOffset[nStreamID] = nOffsetInBytes;
		// dimhotepus: nullptr unbinds (crashed here), Draw skips with no buffer.
		m_pCurrentVertexStride[nStreamID] = m_pCurrentVertexBuffer ? m_pCurrentVertexBuffer->VertexSize() : 0;
		m_pFirstVertex[nStreamID] = nFirstVertex;
		m_pVertexCount[nStreamID] = nVertexCount; 
		m_pVertexIDBuffer = NULL;
	}
	else
	{
		static std::atomic_bool s_bWarned{ false };
		AssertMsg( false, "%s: stream %d is not supported (only 0), bind ignored.\n", __FUNCTION__, nStreamID );
		if ( !s_bWarned.exchange( true ) )
		{
			Warning( "%s: stream %d is not supported (only 0), bind ignored.\n", __FUNCTION__, nStreamID );
		}
	}
}

void CMeshMgr::BindIndexBuffer( IIndexBuffer *pIndexBuffer, int nOffsetInBytes )
{
	m_pCurrentIndexBuffer = static_cast< CIndexBufferBase * >( pIndexBuffer );
	m_nIndexBufferOffset = nOffsetInBytes;
}

void CMeshMgr::Draw( MaterialPrimitiveType_t primitiveType, int nFirstIndex, int nIndexCount )
{
	// MESHFIXME : This path is only used for the new index/vertex buffer interfaces.
	// make sure we aren't using a morph stream for this path.
//	Assert( !IsUsingMorphData() );
//	Assert( !m_pColorMesh );

	// dimhotepus: Only what RenderPassWithVertexAndIndexBuffers draws right: a
	// triangle list (indices / 3 primitives) of at least one triangle from bound
	// buffers.  Another type was drawn as a triangle list (broken geometry), no
	// bound buffer crashed in SetRenderState, and a negative first index / vertex
	// or no vertices went to D3D: skip such draws.
	if ( primitiveType == MATERIAL_TRIANGLES &&
		nFirstIndex >= 0 && nIndexCount >= kBoundBufferIndicesPerTriangle &&
		m_pCurrentVertexBuffer && m_pCurrentIndexBuffer &&
		m_pFirstVertex[0] >= 0 && m_pVertexCount[0] > 0 )
	{
		// dimhotepus: Deactivated (lost / resetting device): no draw, as for meshes.
		if ( SetRenderState( m_pVertexBufferOffset[0], /* nFirstVertexIdx */0, m_CurrentVertexFormat, m_pCurrentVertexStride[0] ) )
		{
			m_PrimitiveType = MATERIAL_TRIANGLES;

			m_nFirstIndex = nFirstIndex;
			m_nNumIndices = nIndexCount;

			ShaderAPI()->DrawWithVertexAndIndexBuffers();
		}
	}
	else
	{
		static std::atomic_bool s_bWarned{ false };
		AssertMsg( false, "%s: can't draw primitive type %d, first index %d, %d indices, vertex buffer %p [%d, +%d), index buffer %p: draw skipped.\n",
			__FUNCTION__, static_cast<int>( primitiveType ), nFirstIndex, nIndexCount,
			static_cast<const void *>( m_pCurrentVertexBuffer ), m_pFirstVertex[0], m_pVertexCount[0],
			static_cast<const void *>( m_pCurrentIndexBuffer ) );
		if ( !s_bWarned.exchange( true ) )
		{
			Warning( "%s: can't draw primitive type %d, first index %d, %d indices, vertex buffer %p [%d, +%d), index buffer %p: draw skipped.\n",
				__FUNCTION__, static_cast<int>( primitiveType ), nFirstIndex, nIndexCount,
				static_cast<const void *>( m_pCurrentVertexBuffer ), m_pFirstVertex[0], m_pVertexCount[0],
				static_cast<const void *>( m_pCurrentIndexBuffer ) );
		}
	}
}

void CMeshMgr::RenderPassWithVertexAndIndexBuffers( void )
{
//	LOCK_SHADERAPI(); MESHFIXME
	VPROF( "CShaderAPIDX8::RenderPassWithVertexAndIndexBuffers" );

	Assert( m_PrimitiveType != MATERIAL_HETEROGENOUS );

//	for ( int iPrim=0; iPrim < s_nPrims; iPrim++ )
	{
//		CPrimList *pPrim = &s_pPrims[iPrim];

//		if ( pPrim->m_NumIndices == 0 )
//			continue;

		if ( m_PrimitiveType == MATERIAL_POINTS )
		{
			// (For point lists, we don't actually fill in indices, but we treat it as
			// though there are indices for the list up until here).
			Assert( 0 );
//			Dx9Device()->DrawPrimitive( ComputeMode( m_PrimitiveType ), s_FirstVertex, pPrim->m_NumIndices );
		}
		else
		{
//			int numPrimitives = NumPrimitives( s_NumVertices, pPrim->m_NumIndices );

//			Warning( "CMeshMgr::RenderPassWithVertexAndIndexBuffers: DrawIndexedPrimitive: m_nFirstIndex = %d numPrimitives = %d\n", ( int )( ( CDynamiCIndexBufferDx8 * )m_pCurrentIndexBuffer )->m_FirstIndex, ( int )( m_nNumIndices / 3 ) );
			{
				VPROF( "Dx9Device()->DrawIndexedPrimitive" );
//				VPROF_INCREMENT_COUNTER( "DrawIndexedPrimitive", 1 );
//				VPROF_INCREMENT_COUNTER( "numPrimitives", numPrimitives );

//				Dx9Device()->DrawIndexedPrimitive( 
//					m_Mode,
//					m_FirstIndex,
//					s_FirstVertex, 
//					s_NumVertices,
//					pPrim->m_FirstIndex,
//					numPrimitives );

				Assert( m_nFirstIndex >= 0 );

#ifdef CHECK_INDICES
				// g_pLastVertex - this is the current vertex buffer
				// g_pLastColorMesh - this is the curent color mesh, if there is one.
				// g_pLastIndex - this is the current index buffer.
				// vertoffset : m_FirstIndex
				CIndexBufferDx8 *pIndexBuffer = assert_cast< CIndexBufferDx8 * >( m_pCurrentIndexBuffer );
				if( m_PrimitiveType == MATERIAL_TRIANGLES || m_PrimitiveType == MATERIAL_TRIANGLE_STRIP )
				{
					// FIXME: need to be able to deal with multiple stream here, but don't bother for now.
					const int numVerts = m_pVertexCount[0], indicesUpperBound = m_nNumIndices + m_nFirstIndex;
					const int firstVertex = m_pFirstVertex[0];
					for( int j = m_nFirstIndex; j < indicesUpperBound; j++ )
					{
						int index = pIndexBuffer->GetShadowIndex( j );
						Assert( index >= firstVertex );
						Assert( index < firstVertex + numVerts );
					}
				}
#endif // CHECK_INDICES
				Dx9Device()->DrawIndexedPrimitive( 
					ComputeMode( m_PrimitiveType ),		// Member of the D3DPRIMITIVETYPE enumerated type, describing the type of primitive to render. D3DPT_POINTLIST is not supported with this method.

					/*m_FirstIndex*/ 0,					// Offset from the start of the vertex buffer to the first vertex index. An index of 0 in the index buffer refers to this location in the vertex buffer.

					/*s_FirstVertex*/ m_pFirstVertex[0],// Minimum vertex index for vertices used during this call. This is a zero based index relative to BaseVertexIndex.
														// This is zero for now since we don't do more than one batch yet with the new mesh interface.

					/*s_NumVertices*/ m_pVertexCount[0], 
														// Number of vertices used during this call. The first vertex is located at index: BaseVertexIndex + MinIndex.
														// This is simple the number of verts in the current vertex buffer for now since we don't do more than one batch with the new mesh interface.

					m_nFirstIndex /*pPrim->m_FirstIndex*/,	// Index of the first index to use when accesssing the vertex buffer. Beginning at StartIndex to index vertices from the vertex buffer.

					m_nNumIndices / kBoundBufferIndicesPerTriangle/*numPrimitives*/  // Number of primitives to render. The number of vertices used is a function of the primitive count and the primitive type.
					);

				Assert( CMeshDX8::s_FirstVertex == 0 );
				Assert( CMeshDX8::s_NumVertices == 0 );
			}
		}
	}
}

//-----------------------------------------------------------------------------
void CMeshMgr::SetIndexStreamState( int firstVertexIdx )
{
	CIndexBufferDx8 *pIndexBuffer = assert_cast< CIndexBufferDx8* >( m_pCurrentIndexBuffer );
	IDirect3DIndexBuffer9 *pDx9Buffer = pIndexBuffer ? pIndexBuffer->GetDx9Buffer() : NULL;
	if ( g_pLastIndex || g_pLastIndexBuffer != pDx9Buffer )
	{
		Dx9Device()->SetIndices( pDx9Buffer );
		pIndexBuffer->HandlePerFrameTextureStats( ShaderAPI()->GetCurrentFrameCounter() );

		g_pLastIndexBuffer = pDx9Buffer;
		SafeRelease( &g_pLastIndex );
		g_LastVertexIdx = -1;
	}
}


