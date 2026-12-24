//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: This method queries the DXGI interfaces to determine the amount of
// video memory. On a discrete video card, this is often close to the amount of
// dedicated video memory.
//
//=============================================================================

#include "resource.h"

// Avoid conflicts with MSVC headers and memdbgon.h
#undef PROTECTED_THINGS_ENABLE
#include "tier0/dbg.h"

#include <dxgi.h>

#include <optional>
#include <type_traits>

#include "windows/com_error_category.h"
#include "windows/com_ptr.h"

#include "wmi.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "comsuppw.lib")

namespace
{

// dimhotepus: VidMemAdapterId_t keeps the LUID parts in plain types (no
// Windows headers in wmi.h), they must match the LUID DXGI reports.
static_assert( std::is_same_v<decltype( DXGI_ADAPTER_DESC1::AdapterLuid ), LUID> );
static_assert( std::is_same_v<decltype( LUID::LowPart ), decltype( VidMemAdapterId_t::m_nLuidLowPart )> );
static_assert( std::is_same_v<decltype( LUID::HighPart ), decltype( VidMemAdapterId_t::m_nLuidHighPart )> );
static_assert( std::is_same_v<decltype( DXGI_ADAPTER_DESC1::VendorId ), unsigned> );
static_assert( std::is_same_v<decltype( DXGI_ADAPTER_DESC1::DeviceId ), unsigned> );
static_assert( std::is_same_v<decltype( DXGI_ADAPTER_DESC1::SubSysId ), unsigned> );

// dimhotepus: Is the DXGI adapter LUID the one of the Direct3D 9 adapter?
[[nodiscard]] constexpr bool IsSameLuid( const LUID &luid, const VidMemAdapterId_t &adapter ) noexcept
{
	return luid.LowPart == adapter.m_nLuidLowPart && luid.HighPart == adapter.m_nLuidHighPart;
}

static_assert( IsSameLuid( LUID{ 1, 2 }, VidMemAdapterId_t{ 1, 2, 0, 0, 0 } ) );
static_assert( !IsSameLuid( LUID{ 1, 2 }, VidMemAdapterId_t{ 1, 3, 0, 0, 0 } ) );
static_assert( !IsSameLuid( LUID{ 2, 2 }, VidMemAdapterId_t{ 1, 2, 0, 0, 0 } ) );

// dimhotepus: Is the DXGI adapter the GPU Direct3D 9 reports by ids?  Unknown
// (0) vendor matches nothing.
[[nodiscard]] constexpr bool IsSameGpu( unsigned nVendorId, unsigned nDeviceId, const VidMemAdapterId_t &adapter ) noexcept
{
	return adapter.m_nVendorId != 0 && nVendorId == adapter.m_nVendorId && nDeviceId == adapter.m_nDeviceId;
}

static_assert( IsSameGpu( 0x10de, 0x2684, VidMemAdapterId_t{ 0, 0, 0x10de, 0x2684, 0 } ) );
static_assert( !IsSameGpu( 0x10de, 0x2685, VidMemAdapterId_t{ 0, 0, 0x10de, 0x2684, 0 } ) );
static_assert( !IsSameGpu( 0x8086, 0x2684, VidMemAdapterId_t{ 0, 0, 0x10de, 0x2684, 0 } ) );
static_assert( !IsSameGpu( 0, 0, VidMemAdapterId_t{ 0, 0, 0, 0, 0 } ) );

// dimhotepus: Finds the DXGI adapter of the Direct3D 9 one.  The adapter with
// the same LUID and ids wins.  Else (hybrid laptops: Direct3D 9 can report the
// discrete GPU while the LUID is the one of the integrated GPU driving the
// display) the adapter with the same ids, the same subsystem id first.  Else
// the adapter with the same LUID.
[[nodiscard]] std::optional<size_t> FindDedicatedVideoMemory( IDXGIFactory1 *pFactory, const VidMemAdapterId_t &adapter )
{
	std::optional<size_t> sameLuidBytes, sameGpuBytes, sameGpuAndSubSysBytes;

	for ( UINT nDxgiAdapter = 0; ; ++nDxgiAdapter )
	{
		s1::win::com::com_ptr<IDXGIAdapter1> pAdapter;
		const HRESULT hr = pFactory->EnumAdapters1( nDxgiAdapter, &pAdapter );
		if ( SUCCEEDED( hr ) )
		{
			DXGI_ADAPTER_DESC1 desc;
			const HRESULT hrDesc = pAdapter->GetDesc1( &desc );
			if ( SUCCEEDED( hrDesc ) )
			{
				const bool bSameLuid = IsSameLuid( desc.AdapterLuid, adapter );
				const bool bSameGpu = IsSameGpu( desc.VendorId, desc.DeviceId, adapter );

				if ( bSameLuid && bSameGpu )
				{
					return desc.DedicatedVideoMemory;
				}

				if ( bSameGpu )
				{
					if ( !sameGpuAndSubSysBytes && desc.SubSysId == adapter.m_nSubSysId )
					{
						sameGpuAndSubSysBytes = desc.DedicatedVideoMemory;
					}

					if ( !sameGpuBytes )
					{
						sameGpuBytes = desc.DedicatedVideoMemory;
					}
				}
				else if ( bSameLuid )
				{
					sameLuidBytes = desc.DedicatedVideoMemory;
				}

				continue;
			}

			Warning( "Unable to get GPU VRAM size. IDXGIAdapter1::GetDesc1(adapter = %u) failed w/e %s.\n",
				nDxgiAdapter, s1::win::com::com_error_category().message( hrDesc ).c_str() );
			continue;
		}

		// DXGI_ERROR_NOT_FOUND ends the list.
		if ( hr != DXGI_ERROR_NOT_FOUND )
		{
			Warning( "Unable to get GPU VRAM size. IDXGIFactory1::EnumAdapters1(adapter = %u) failed w/e %s.\n",
				nDxgiAdapter, s1::win::com::com_error_category().message( hr ).c_str() );
		}

		break;
	}

	if ( sameGpuAndSubSysBytes )
	{
		return sameGpuAndSubSysBytes;
	}

	if ( sameGpuBytes )
	{
		return sameGpuBytes;
	}

	return sameLuidBytes;
}

}  // namespace

size_t GetVidMemBytes( const VidMemAdapterId_t &adapter )
{
	// dimhotepus: No static cache: it ignored the adapter of later calls and kept
	// 0 forever after a failure.  No COM initialization: DXGI doesn't need it, and
	// it failed (0 VRAM) on threads which already use the other COM apartment.
	s1::win::com::com_ptr<IDXGIFactory1> pDXGIFactory;
	const HRESULT hr = CreateDXGIFactory1( IID_PPV_ARGS( &pDXGIFactory ) );
	if ( SUCCEEDED( hr ) )
	{
		const std::optional<size_t> nBytes = FindDedicatedVideoMemory( pDXGIFactory, adapter );
		if ( nBytes )
		{
			return *nBytes;
		}

		Warning( "Unable to get GPU VRAM size. No DXGI adapter matches LUID 0x%08lx:%08lx, vendor 0x%04x, device 0x%04x.\n",
			static_cast<unsigned long>( adapter.m_nLuidHighPart ),
			adapter.m_nLuidLowPart,
			adapter.m_nVendorId,
			adapter.m_nDeviceId );
		return 0;
	}

	Warning( "Unable to get GPU VRAM size. CreateDXGIFactory1 failed w/e %s.\n",
		s1::win::com::com_error_category().message( hr ).c_str() );
	return 0;
}
