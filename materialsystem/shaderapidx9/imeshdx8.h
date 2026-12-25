//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//
//===========================================================================//

#ifndef IMESHDX8_H
#define IMESHDX8_H

#ifdef _WIN32
#pragma once
#endif


#include "locald3dtypes.h"
#include "meshbase.h"
#include "shaderapi/ishaderapi.h"


abstract_class IMeshMgr
{
public:
	// Initialize, shutdown
	virtual void Init() = 0;
	virtual void Shutdown() = 0;

	// Task switch...
	virtual void ReleaseBuffers() = 0;
	virtual void RestoreBuffers() = 0;

	// Releases all dynamic vertex buffers
	virtual void DestroyVertexBuffers() = 0;

	// Flushes the dynamic mesh. Should be called when state changes
	virtual void Flush() = 0;

	// Discards the dynamic vertex and index buffer
	virtual void DiscardVertexBuffers() = 0;

	// Creates, destroys static meshes
	virtual IMesh*	CreateStaticMesh( VertexFormat_t vertexFormat, const char *pTextureBudgetGroup, IMaterial *pMaterial = NULL ) = 0;
	virtual void	DestroyStaticMesh( IMesh* pMesh ) = 0;

	// Gets at the dynamic mesh
	virtual IMesh*	GetDynamicMesh( IMaterial* pMaterial, VertexFormat_t vertexFormat, int nHWSkinBoneCount, bool buffered = true,
		IMesh* pVertexOverride = 0, IMesh* pIndexOverride = 0) = 0;

// ------------ New Vertex/Index Buffer interface ----------------------------
	// Do we need support for bForceTempMesh and bSoftwareVertexShader?
	// I don't think we use bSoftwareVertexShader anymore. .need to look into bForceTempMesh.
	virtual IVertexBuffer *CreateVertexBuffer( ShaderBufferType_t type, VertexFormat_t fmt, int nVertexCount, const char *pBudgetGroup ) = 0;
	virtual IIndexBuffer *CreateIndexBuffer( ShaderBufferType_t indexBufferType, MaterialIndexFormat_t fmt, int nIndexCount, const char *pBudgetGroup ) = 0;
	virtual void DestroyVertexBuffer( IVertexBuffer * ) = 0;
	virtual void DestroyIndexBuffer( IIndexBuffer * ) = 0;
	// Do we need to specify the stream here in the case of locking multiple dynamic VBs on different streams?
	virtual IVertexBuffer *GetDynamicVertexBuffer( int streamID, VertexFormat_t vertexFormat, bool bBuffered = true ) = 0;
	virtual IIndexBuffer *GetDynamicIndexBuffer( MaterialIndexFormat_t fmt, bool bBuffered = true ) = 0;
	virtual void BindVertexBuffer( int streamID, IVertexBuffer *pVertexBuffer, int nOffsetInBytes, int nFirstVertex, int nVertexCount, VertexFormat_t fmt, int nRepetitions = 1 ) = 0;
	virtual void BindIndexBuffer( IIndexBuffer *pIndexBuffer, int nOffsetInBytes ) = 0;
	virtual void Draw( MaterialPrimitiveType_t primitiveType, int nFirstIndex, int nIndexCount ) = 0;
// ------------ End ----------------------------
	virtual VertexFormat_t GetCurrentVertexFormat( void ) const = 0;
	virtual void RenderPassWithVertexAndIndexBuffers( void ) = 0;

	// Computes the vertex format
	virtual VertexFormat_t ComputeVertexFormat( unsigned int flags, 
			int numTexCoords, int* pTexCoordDimensions, int numBoneWeights,
			int userDataSize ) const = 0;

	// Returns the number of buffers...
	virtual int BufferCount() const = 0;

	// dimhotepus: Lists the live static meshes by budget group (the subsystem
	// that created them), to name the owners of buffers BufferCount reports.
	// Debug builds only, a no-op in release.
	virtual void SpewLiveStaticMeshes() const = 0;

	// Use fat vertices (for tools)
	virtual void UseFatVertices( bool bUseFat ) = 0;

	// Returns the number of vertices + indices we can render using the dynamic mesh
	// Passing true in the second parameter will return the max # of vertices + indices
	// we can use before a flush is provoked and may return different values 
	// if called multiple times in succession. 
	// Passing false into the second parameter will return
	// the maximum possible vertices + indices that can be rendered in a single batch
	virtual void GetMaxToRender( IMesh *pMesh, bool bMaxUntilFlush, int *pMaxVerts, int *pMaxIndices ) = 0;

	// Returns the max number of vertices we can render for a given material
	virtual int GetMaxVerticesToRender( IMaterial *pMaterial ) = 0;
	virtual int GetMaxIndicesToRender( ) = 0;
	virtual IMesh *GetFlexMesh() = 0;

	virtual void ComputeVertexDescription( unsigned char* pBuffer, VertexFormat_t vertexFormat, MeshDesc_t& desc ) const = 0;

	virtual IVertexBuffer *GetDynamicVertexBuffer( IMaterial *pMaterial, bool buffered = true ) = 0;
	virtual IIndexBuffer *GetDynamicIndexBuffer( IMaterial *pMaterial, bool buffered = true ) = 0;

	virtual void MarkUnusedVertexFields( unsigned int nFlags, int nTexCoordCount, bool *pUnusedTexCoords ) = 0;
};


//-----------------------------------------------------------------------------
// dimhotepus: Device buffers that must survive a real GPU reset (TDR).
//
// Direct3D 9Ex keeps no copy of D3DPOOL_DEFAULT buffers.  After the adapter
// was reset the old buffers are dead, so static buffers keep their contents in
// system memory and are recreated from it after IDirect3DDevice9Ex::ResetEx.
// Dynamic buffers just drop their D3D buffers, the next lock recreates them.
//-----------------------------------------------------------------------------
abstract_class IDeviceResetBuffer
{
public:
	// Drops the D3D buffer of the old device.  Contents are kept.
	virtual void ReleaseDeviceBuffer() = 0;

	// Recreates the D3D buffer on the reset device and uploads the contents.
	// Returns false when the buffer could not be created.  Adds uploaded bytes.
	virtual bool RestoreDeviceBuffer( IDirect3DDevice9Ex *pD3D, size_t &nUploadedBytes ) = 0;

protected:
	~IDeviceResetBuffer() = default;
};

// Called by the buffers themselves (construction / destruction).
void RegisterDeviceResetBuffer( IDeviceResetBuffer *pBuffer );
void UnregisterDeviceResetBuffer( IDeviceResetBuffer *pBuffer );

// Called by the device around ResetEx after a real GPU reset.  The material
// system must be single threaded (resources released) during both calls.
void ReleaseDeviceResetBuffers();
void RestoreDeviceResetBuffers( IDirect3DDevice9Ex *pD3D, int &nRestored, int &nFailed, size_t &nUploadedBytes );

#endif // IMESHDX8_H
