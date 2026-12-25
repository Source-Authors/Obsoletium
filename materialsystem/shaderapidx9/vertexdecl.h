//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//
//=============================================================================//

#ifndef VERTEXDECL_H
#define VERTEXDECL_H

#ifdef _WIN32
#pragma once
#endif

#include "locald3dtypes.h"
#include "materialsystem/imaterial.h"

#include "windows/com_ptr.h"

// Gets the declspec associated with a vertex format, null if it can't be
// created.
[[nodiscard]] s1::win::com::com_ptr<IDirect3DVertexDeclaration9> FindOrCreateVertexDecl(
	IDirect3DDevice9Ex *pD3D,
	VertexFormat_t fmt,
	bool bStaticLit,
	bool bUsingFlex,
	bool bUsingMorph );

// Clears out all declspecs
void ReleaseAllVertexDecl( );


#endif // VERTEXDECL_H 

