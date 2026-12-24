//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Describes the renderer (graphics API) a shader API runs on.
//
// $NoKeywords: $
//===========================================================================//

#ifndef MATERIALSYSTEM_RENDERER_INFO_H
#define MATERIALSYSTEM_RENDERER_INFO_H
#ifdef _WIN32
#pragma once
#endif

#include <cstddef>
#include "tier0/annotations.h"
#include "tier1/strtools.h"

//-----------------------------------------------------------------------------
// dimhotepus: Graphics API a shader API renders with.  Append new values only.
//-----------------------------------------------------------------------------
enum class RendererApi : unsigned char
{
	Unknown = 0,
	OpenGL,
	Direct3D9,
	Direct3D9Ex,
	Direct3D11,
	Direct3D12,
	Vulkan
};

//-----------------------------------------------------------------------------
// dimhotepus: Renderer description, filled by IShaderDeviceMgr::GetRendererInfo.
// m_szName is known as soon as the shader API is loaded ("Direct3D 11.4"),
// m_szDetail only once a device exists ("FL 12_1"), it is empty before.
//-----------------------------------------------------------------------------
struct RendererInfo_t
{
	// Graphics API.
	RendererApi m_eApi{RendererApi::Unknown};
	// API (runtime) version: 9.0, 11.4, 12.0, 1.3, 4.6...  0.0 when unknown.
	unsigned char m_nMajorVersion{0};
	unsigned char m_nMinorVersion{0};
	// Display name, e.g. "Direct3D 9Ex", "Direct3D 11.4", "Vulkan 1.3".
	char m_szName[32]{};
	// Device details, e.g. "FL 12_1".  Empty when none or no device yet.
	char m_szDetail[64]{};
};

//-----------------------------------------------------------------------------
// dimhotepus: "Name" or "Name (Detail)".  Empty when the renderer is unknown.
//-----------------------------------------------------------------------------
template<size_t size>
inline const char *FormatRendererInfo( const RendererInfo_t &info, OUT_Z_ARRAY char (&out)[size] )
{
	if ( info.m_eApi == RendererApi::Unknown || !info.m_szName[0] )
	{
		out[0] = '\0';
	}
	else if ( info.m_szDetail[0] )
	{
		V_snprintf( out, static_cast<int>( size ), "%s (%s)", info.m_szName, info.m_szDetail );
	}
	else
	{
		V_strncpy( out, info.m_szName, static_cast<int>( size ) );
	}

	return out;
}

#endif // MATERIALSYSTEM_RENDERER_INFO_H
