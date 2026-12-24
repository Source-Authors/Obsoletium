//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose:
//
//=============================================================================

#ifndef WMI_H
#define WMI_H
#ifdef _WIN32
#pragma once
#endif


// dimhotepus: Identifies the GPU of a Direct3D 9 adapter.  Direct3D 9 numbers
// adapters per output (monitor) and DXGI per GPU, so a Direct3D 9 adapter
// number can't be used as a DXGI one.
struct VidMemAdapterId_t
{
	// IDirect3D9Ex::GetAdapterLUID parts (LUID::LowPart, LUID::HighPart).
	unsigned long m_nLuidLowPart;
	long m_nLuidHighPart;
	// D3DADAPTER_IDENTIFIER9 ids, 0 vendor when unknown.
	unsigned m_nVendorId;
	unsigned m_nDeviceId;
	unsigned m_nSubSysId;
};

// dimhotepus: Dedicated video memory of the DXGI adapter of a Direct3D 9 one,
// 0 when it can't be found.
[[nodiscard]] size_t GetVidMemBytes( const VidMemAdapterId_t &adapter );


#endif // WMI_H
