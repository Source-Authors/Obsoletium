//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Triangle strip batching helpers shared by the Direct3D 9 and 11
// buffered meshes.
//
//===========================================================================//

#ifndef SHADERAPI_TRISTRIPUTILS_H
#define SHADERAPI_TRISTRIPUTILS_H

#ifdef _WIN32
#pragma once
#endif

#include "materialsystem/imesh.h"

// dimhotepus: Degenerate link indices a buffered mesh puts before a strip it
// appends to a batch which already has nBatchIndexCount indices: the last index
// of the batch, (again for an odd count,) and a copy of the strip's first index.
// So the strip's first real triangle starts at an even index and keeps its
// winding.  A new (empty) batch or a non-strip needs none.
[[nodiscard]] constexpr int ComputeTriStripLinkIndexCount( MaterialPrimitiveType_t type, int nBatchIndexCount ) noexcept
{
	if ( type != MATERIAL_TRIANGLE_STRIP || nBatchIndexCount <= 0 )
	{
		return 0;
	}

	return ( nBatchIndexCount & 1 ) != 0 ? 3 : 2;
}

// Fewest link indices for a non-empty batch: one copy of the batch's last
// index and the slot for the strip's first index.  The buffered meshes write
// ( count - 1 ) copies of the last index and skip that slot.
constexpr int kMinTriStripLinkIndexCount = 2;
// Most link indices, fits CBufferedMeshDX8 / CBufferedMeshDx11::m_ExtraIndices.
constexpr int kMaxTriStripLinkIndexCount = 3;

static_assert( kMinTriStripLinkIndexCount > 0 && kMinTriStripLinkIndexCount <= kMaxTriStripLinkIndexCount );

namespace tristriputils_detail
{

// Every primitive type and batch size up to nMaxBatchIndexCount: no links for
// a non-strip or an empty batch, else kMin..kMax links after which the
// appended strip starts at an even index.
[[nodiscard]] constexpr bool AreTriStripLinkIndexCountsValid( int nMaxBatchIndexCount ) noexcept
{
	for ( int t = MATERIAL_POINTS; t <= MATERIAL_HETEROGENOUS; ++t )
	{
		const auto type = static_cast<MaterialPrimitiveType_t>( t );

		for ( int n = -2; n <= nMaxBatchIndexCount; ++n )
		{
			const int nLinks = ComputeTriStripLinkIndexCount( type, n );

			if ( type == MATERIAL_TRIANGLE_STRIP && n > 0 )
			{
				if ( nLinks < kMinTriStripLinkIndexCount || nLinks > kMaxTriStripLinkIndexCount ||
					( n + nLinks ) % 2 != 0 )
				{
					return false;
				}
			}
			else if ( nLinks != 0 )
			{
				return false;
			}
		}
	}

	return true;
}

}  // namespace tristriputils_detail

static_assert( tristriputils_detail::AreTriStripLinkIndexCountsValid( 256 ) );

static_assert( ComputeTriStripLinkIndexCount( MATERIAL_TRIANGLES, 5 ) == 0 );
static_assert( ComputeTriStripLinkIndexCount( MATERIAL_TRIANGLE_STRIP, 0 ) == 0 );
static_assert( ComputeTriStripLinkIndexCount( MATERIAL_TRIANGLE_STRIP, 4 ) == 2 );
static_assert( ComputeTriStripLinkIndexCount( MATERIAL_TRIANGLE_STRIP, 5 ) == 3 );

#endif // SHADERAPI_TRISTRIPUTILS_H
