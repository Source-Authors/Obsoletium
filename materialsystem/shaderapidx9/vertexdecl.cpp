//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//
//===========================================================================//

#undef PROTECTED_THINGS_ENABLE
#define NOMINMAX
#include "vertexdecl.h" // this includes <windows.h> inside the dx headers
#define PROTECTED_THINGS_ENABLE

#include "tier0/dbg.h"
#include "tier0/vprof.h"
#include "tier1/utlrbtree.h"
#include "tier1/strtools.h"

#include "materialsystem/imaterialsystemhardwareconfig.h"
#include "materialsystem/imesh.h"

#include "recording.h"
#include "shaderapidx8_global.h"
#include "shaderdevicedx8.h"

#include "windows/com_error_category.h"

#include <iterator>

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

static D3DDECLTYPE VertexElementToDeclType( VertexElement_t element, VertexCompressionType_t compressionType )
{
	Detect_VertexElement_t_Changes( element );

	if ( compressionType == VERTEX_COMPRESSION_ON )
	{
		// Compressed-vertex element sizes
		switch ( element )
		{
#if		( COMPRESSED_NORMALS_TYPE == COMPRESSED_NORMALS_SEPARATETANGENTS_SHORT2 )
			case VERTEX_ELEMENT_NORMAL:			return D3DDECLTYPE_SHORT2;
			case VERTEX_ELEMENT_USERDATA4:		return D3DDECLTYPE_SHORT2;
#else //( COMPRESSED_NORMALS_TYPE == COMPRESSED_NORMALS_COMBINEDTANGENTS_UBYTE4 ) 
			case VERTEX_ELEMENT_NORMAL:			return D3DDECLTYPE_UBYTE4;
			case VERTEX_ELEMENT_USERDATA4:		return D3DDECLTYPE_UBYTE4;
#endif
			case VERTEX_ELEMENT_BONEWEIGHTS1:	return D3DDECLTYPE_SHORT2;
			case VERTEX_ELEMENT_BONEWEIGHTS2:	return D3DDECLTYPE_SHORT2;
			default:
				break;
		}
	}

	// Uncompressed-vertex element sizes
	switch ( element )
	{
		case VERTEX_ELEMENT_POSITION:		return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_NORMAL:			return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_COLOR:			return D3DDECLTYPE_D3DCOLOR;
		case VERTEX_ELEMENT_SPECULAR:		return D3DDECLTYPE_D3DCOLOR;
		case VERTEX_ELEMENT_TANGENT_S:		return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TANGENT_T:		return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_WRINKLE:
			// Wrinkle is packed into Position.W, it is not specified as a separate vertex element
			Assert( 0 );
			return D3DDECLTYPE_UNUSED;
#if !defined( _X360 )
		case VERTEX_ELEMENT_BONEINDEX:		return D3DDECLTYPE_D3DCOLOR;
#else
		// UBYTE4 comes in as [0,255] in the shader, which is ideal for bone indices
		// (unfortunately, UBYTE4 is not universally supported on PC DX8 GPUs)
		case VERTEX_ELEMENT_BONEINDEX:		return D3DDECLTYPE_UBYTE4;
#endif
		case VERTEX_ELEMENT_BONEWEIGHTS1:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_BONEWEIGHTS2:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_BONEWEIGHTS3:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_BONEWEIGHTS4:	return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_USERDATA1:		return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_USERDATA2:		return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_USERDATA3:		return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_USERDATA4:		return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_TEXCOORD1D_0:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_TEXCOORD1D_1:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_TEXCOORD1D_2:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_TEXCOORD1D_3:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_TEXCOORD1D_4:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_TEXCOORD1D_5:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_TEXCOORD1D_6:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_TEXCOORD1D_7:	return D3DDECLTYPE_FLOAT1;
		case VERTEX_ELEMENT_TEXCOORD2D_0:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_TEXCOORD2D_1:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_TEXCOORD2D_2:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_TEXCOORD2D_3:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_TEXCOORD2D_4:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_TEXCOORD2D_5:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_TEXCOORD2D_6:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_TEXCOORD2D_7:	return D3DDECLTYPE_FLOAT2;
		case VERTEX_ELEMENT_TEXCOORD3D_0:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TEXCOORD3D_1:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TEXCOORD3D_2:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TEXCOORD3D_3:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TEXCOORD3D_4:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TEXCOORD3D_5:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TEXCOORD3D_6:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TEXCOORD3D_7:	return D3DDECLTYPE_FLOAT3;
		case VERTEX_ELEMENT_TEXCOORD4D_0:	return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_TEXCOORD4D_1:	return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_TEXCOORD4D_2:	return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_TEXCOORD4D_3:	return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_TEXCOORD4D_4:	return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_TEXCOORD4D_5:	return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_TEXCOORD4D_6:	return D3DDECLTYPE_FLOAT4;
		case VERTEX_ELEMENT_TEXCOORD4D_7:	return D3DDECLTYPE_FLOAT4;
		default:
			Assert(0);
			return D3DDECLTYPE_UNUSED;
	};
}

//-----------------------------------------------------------------------------
// Most elements ComputeVertexSpec writes, D3DDECL_END not counted
//-----------------------------------------------------------------------------
// dimhotepus: Bounds the declaration arrays at compile time.
constexpr unsigned kMaxVertexDeclElements{
	1 +	// position
	1 +	// bone weights
	1 +	// bone index
	1 +	// normal
	1 +	// color
	1 +	// specular
	VERTEX_MAX_TEXTURE_COORDINATES +
	1 +	// tangent S
	1 +	// tangent T
	1 +	// user data
	1 +	// static lighting color, stream 1
	2 +	// flex position and normal deltas, stream 2
	1 };	// morph vertex index, stream 3
static_assert( kMaxVertexDeclElements <= MAXD3DDECLLENGTH,
	"D3D9 takes at most MAXD3DDECLLENGTH elements before D3DDECL_END." );

constexpr D3DVERTEXELEMENT9 kDeclEnd = D3DDECL_END();

//-----------------------------------------------------------------------------
// Converts format to a vertex decl, false (pDecl then unusable) for a format no
// declaration fits
//-----------------------------------------------------------------------------
template<unsigned declSize>
[[nodiscard]] bool ComputeVertexSpec( VertexFormat_t fmt, D3DVERTEXELEMENT9 (&pDecl)[declSize], bool bStaticLit, bool bUsingFlex, bool bUsingMorph )
{
	// dimhotepus: Every element and D3DDECL_END fit, whatever the format.
	static_assert( declSize > kMaxVertexDeclElements,
		"Vertex declaration array too small for every element and D3DDECL_END." );

	unsigned i = 0;
	WORD offset = 0;

	const VertexCompressionType_t compressionType = CompressionType( fmt );

	if ( fmt & VERTEX_POSITION )
	{
		pDecl[i].Stream = 0;
		pDecl[i].Offset = offset;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_POSITION;
		pDecl[i].UsageIndex = 0;
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_POSITION, compressionType ) );
		offset += GetVertexElementSize( VERTEX_ELEMENT_POSITION, compressionType );
		++i;
	}

	const int numBones = NumBoneWeights(fmt);
	if ( numBones > 0 )
	{
		pDecl[i].Stream = 0;
		pDecl[i].Offset = offset;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_BLENDWEIGHT;
		pDecl[i].UsageIndex = 0;

		// Always exactly two weights
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_BONEWEIGHTS2, compressionType ) );
		offset += GetVertexElementSize( VERTEX_ELEMENT_BONEWEIGHTS2, compressionType );
		++i;
	}

	if ( fmt & VERTEX_BONE_INDEX )
	{
		// this isn't FVF!!!!!
		pDecl[i].Stream = 0;
		pDecl[i].Offset = offset;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_BLENDINDICES;
		pDecl[i].UsageIndex = 0;
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_BONEINDEX, compressionType ) );
		offset += GetVertexElementSize( VERTEX_ELEMENT_BONEINDEX, compressionType );
		++i;
	}

	WORD normalOffset = USHRT_MAX;
	if ( fmt & VERTEX_NORMAL )
	{
		pDecl[i].Stream = 0;
		pDecl[i].Offset = offset;
		normalOffset = offset;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_NORMAL;
		pDecl[i].UsageIndex = 0;
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_NORMAL, compressionType ) );
		offset += GetVertexElementSize( VERTEX_ELEMENT_NORMAL, compressionType );
		++i;
	}

	if ( fmt & VERTEX_COLOR )
	{
		pDecl[i].Stream = 0;
		pDecl[i].Offset = offset;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_COLOR;
		pDecl[i].UsageIndex = 0;
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_COLOR, compressionType ) );
		offset += GetVertexElementSize( VERTEX_ELEMENT_COLOR, compressionType );
		++i;
	}

	if ( fmt & VERTEX_SPECULAR )
	{
		Assert( !bStaticLit );
		pDecl[i].Stream = 0;
		pDecl[i].Offset = offset;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_COLOR;
		pDecl[i].UsageIndex = 1; // SPECULAR goes in the second COLOR slot
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_SPECULAR, compressionType ) );
		offset += GetVertexElementSize( VERTEX_ELEMENT_SPECULAR, compressionType );
		++i;
	}

	constexpr VertexElement_t kTexCoordDimensions[]{	VERTEX_ELEMENT_TEXCOORD1D_0,
													VERTEX_ELEMENT_TEXCOORD2D_0,
													VERTEX_ELEMENT_TEXCOORD3D_0,
													VERTEX_ELEMENT_TEXCOORD4D_0 };
	constexpr int kMaxTexCoordSize{ static_cast<int>( std::size( kTexCoordDimensions ) ) };
	// dimhotepus: The element is the first one of its size plus the coordinate
	// index, so each size has VERTEX_MAX_TEXTURE_COORDINATES consecutive ones.
	static_assert( VERTEX_ELEMENT_TEXCOORD2D_0 - VERTEX_ELEMENT_TEXCOORD1D_0 == VERTEX_MAX_TEXTURE_COORDINATES &&
		VERTEX_ELEMENT_TEXCOORD3D_0 - VERTEX_ELEMENT_TEXCOORD2D_0 == VERTEX_MAX_TEXTURE_COORDINATES &&
		VERTEX_ELEMENT_TEXCOORD4D_0 - VERTEX_ELEMENT_TEXCOORD3D_0 == VERTEX_MAX_TEXTURE_COORDINATES &&
		VERTEX_ELEMENT_TEXCOORD4D_7 - VERTEX_ELEMENT_TEXCOORD4D_0 + 1 == VERTEX_MAX_TEXTURE_COORDINATES,
		"Texture coordinate elements are not VERTEX_MAX_TEXTURE_COORDINATES consecutive ones per size." );
	for ( BYTE j = 0; j < VERTEX_MAX_TEXTURE_COORDINATES; ++j )
	{
		const int nCoordSize = TexCoordSize( j, fmt );
		if ( nCoordSize <= 0 )
			continue;

		// dimhotepus: The format has 3 bits per size (up to 7), the table 1D-4D:
		// never index past it.  Fail the whole declaration for such a broken
		// format, skipping the coordinate would shift the offsets of the elements
		// after it and draw garbage without a word in release.
		if ( nCoordSize <= kMaxTexCoordSize )
		{
			pDecl[i].Stream = 0;
			pDecl[i].Offset = offset;
			pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
			pDecl[i].Usage = D3DDECLUSAGE_TEXCOORD;
			pDecl[i].UsageIndex = j;
			const VertexElement_t texCoordElement = static_cast<VertexElement_t>( kTexCoordDimensions[ nCoordSize - 1 ] + j );
			pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( texCoordElement, compressionType ) );
			offset += GetVertexElementSize( texCoordElement, compressionType );
			++i;
		}
		else
		{
			AssertMsg( false, "Texture coordinate %u size %d is over %d.",
				static_cast<unsigned>( j ), nCoordSize, kMaxTexCoordSize );
			return false;
		}
	}

	if ( fmt & VERTEX_TANGENT_S )
	{
		pDecl[i].Stream = 0;
		pDecl[i].Offset = offset;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_TANGENT;
		pDecl[i].UsageIndex = 0;
		// NOTE: this is currently *not* compressed
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_TANGENT_S, compressionType ) );
		offset += GetVertexElementSize( VERTEX_ELEMENT_TANGENT_S, compressionType );
		++i;
	}

	if ( fmt & VERTEX_TANGENT_T )
	{
		pDecl[i].Stream = 0;
		pDecl[i].Offset = offset;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage =   D3DDECLUSAGE_BINORMAL;
		pDecl[i].UsageIndex = 0;
		// NOTE: this is currently *not* compressed
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_TANGENT_T, compressionType ) );
		offset += GetVertexElementSize( VERTEX_ELEMENT_TANGENT_T, compressionType );
		++i;
	}

	constexpr int kMaxUserDataSize{ VERTEX_ELEMENT_USERDATA4 - VERTEX_ELEMENT_USERDATA1 + 1 };
	const int userDataSize = UserDataSize(fmt);
	if ( userDataSize > 0 && userDataSize <= kMaxUserDataSize )
	{
		Assert( userDataSize == 4 ); // This is actually only ever used for tangents
		pDecl[i].Stream = 0;
		if ( ( compressionType == VERTEX_COMPRESSION_ON ) &&
			 ( COMPRESSED_NORMALS_TYPE == COMPRESSED_NORMALS_COMBINEDTANGENTS_UBYTE4 ) )
		{
			// FIXME: Normals and tangents are packed together into a single UBYTE4 element,
			//        so just point this back at the same data while we're testing UBYTE4 out.
			pDecl[i].Offset = normalOffset;
		}
		else
		{
			pDecl[i].Offset = offset;
		}
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_TANGENT;
		pDecl[i].UsageIndex = 0;
		// dimhotepus: The element is USERDATA1 plus the size - 1.
		static_assert( kMaxUserDataSize == 4, "User data elements 1-4 are not consecutive." );
		const VertexElement_t userDataElement = static_cast<VertexElement_t>( VERTEX_ELEMENT_USERDATA1 + ( userDataSize - 1 ) );
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( userDataElement, compressionType ) );
		offset += GetVertexElementSize( userDataElement, compressionType );
		++i;
	}
	else if ( userDataSize > kMaxUserDataSize )
	{
		// dimhotepus: Sizes 1-4 have an element; the format has 3 bits (up to 7)
		// and a larger size became a texture coordinate element.  Fail the whole
		// declaration, as for an oversized texture coordinate.
		AssertMsg( false, "User data size %d is over %d.", userDataSize, kMaxUserDataSize );
		return false;
	}

	if ( bStaticLit )
	{
		// force stream 1 to have specular color in it, which is used for baked static lighting
		pDecl[i].Stream = 1;
		pDecl[i].Offset = 0;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_COLOR;
		pDecl[i].UsageIndex = 1; // SPECULAR goes into the second COLOR slot
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_SPECULAR, compressionType ) );
		++i;
	}

	if ( HardwareConfig()->SupportsVertexAndPixelShaders() )
	{
		// FIXME: There needs to be a better way of doing this
		// In 2.0b, assume position is 4d, storing wrinkle in pos.w.
		const bool bUseWrinkle = HardwareConfig()->SupportsPixelShaders_2_b();

		// Force stream 2 to have flex deltas in it
		pDecl[i].Stream = 2;
		pDecl[i].Offset = 0;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_POSITION;
		pDecl[i].UsageIndex = 1;
		// FIXME: unify this with VertexElementToDeclType():
		pDecl[i].Type = static_cast<BYTE>( bUseWrinkle ? D3DDECLTYPE_FLOAT4 : D3DDECLTYPE_FLOAT3 );
		++i;

		WORD normalOffset2 = GetVertexElementSize( VERTEX_ELEMENT_POSITION, compressionType );
		if ( bUseWrinkle )
		{
			normalOffset2 += GetVertexElementSize( VERTEX_ELEMENT_WRINKLE, compressionType );
		}

		// Normal deltas
		pDecl[i].Stream = 2;
		pDecl[i].Offset = normalOffset2;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_NORMAL;
		pDecl[i].UsageIndex = 1;
		// NOTE: this is currently *not* compressed
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_NORMAL, VERTEX_COMPRESSION_NONE ) );
		++i;
	}

	if ( bUsingMorph )
	{
		// force stream 3 to have vertex index in it, which is used for doing vertex texture reads
		pDecl[i].Stream = 3;
		pDecl[i].Offset = 0;
		pDecl[i].Method = D3DDECLMETHOD_DEFAULT;
		pDecl[i].Usage = D3DDECLUSAGE_POSITION;
		pDecl[i].UsageIndex = 2;
		pDecl[i].Type = static_cast<BYTE>( VertexElementToDeclType( VERTEX_ELEMENT_USERDATA1, compressionType ) );
		++i;
	}

	Assert( i <= kMaxVertexDeclElements );
	pDecl[i] = kDeclEnd;
	return true;
}

//-----------------------------------------------------------------------------
// Gets the declspec associated with a vertex format
//-----------------------------------------------------------------------------
struct VertexDeclLookup_t
{
	enum LookupFlags_t
	{
		STATIC_LIT = 0x1,
		USING_MORPH = 0x2,
		USING_FLEX = 0x4,
	};

	VertexFormat_t				m_VertexFormat;
	int							m_nFlags;
	s1::win::com::com_ptr<IDirect3DVertexDeclaration9> m_pDecl;
	// dimhotepus: Result of the last CreateVertexDeclaration, decides whether a
	// failed one is retried, see FindOrCreateVertexDecl.
	HRESULT						m_hrCreate{ S_OK };

	bool operator==( const VertexDeclLookup_t &src ) const
	{
		return ( m_VertexFormat == src.m_VertexFormat ) && ( m_nFlags == src.m_nFlags );
	}
};


//-----------------------------------------------------------------------------
// Dictionary of vertex decls
// FIXME: stick this in the class?
// dimhotepus: Flushed by ReleaseAllVertexDecl at device shutdown.
//-----------------------------------------------------------------------------
static bool VertexDeclLessFunc( const VertexDeclLookup_t &src1, const VertexDeclLookup_t &src2 )
{
	if ( src1.m_nFlags == src2.m_nFlags )
		return src1.m_VertexFormat < src2.m_VertexFormat;

	return ( src1.m_nFlags < src2.m_nFlags );
}

static CUtlRBTree<VertexDeclLookup_t, int> s_VertexDeclDict( 0, 256, VertexDeclLessFunc );

//-----------------------------------------------------------------------------
// Creates the declaration of a dictionary entry, null on failure
//-----------------------------------------------------------------------------
[[nodiscard]] static HRESULT CreateVertexDecl( IDirect3DDevice9Ex *pD3D, VertexDeclLookup_t &entry )
{
	const bool bStaticLit = ( entry.m_nFlags & VertexDeclLookup_t::STATIC_LIT ) != 0;
	const bool bUsingFlex = ( entry.m_nFlags & VertexDeclLookup_t::USING_FLEX ) != 0;
	const bool bUsingMorph = ( entry.m_nFlags & VertexDeclLookup_t::USING_MORPH ) != 0;

	// dimhotepus: Zeroed, the recording takes the whole array.
	D3DVERTEXELEMENT9 decl[kMaxVertexDeclElements + 1]{};
	if ( ComputeVertexSpec( entry.m_VertexFormat, decl, bStaticLit, bUsingFlex, bUsingMorph ) )
	{
		Assert( pD3D );
		const HRESULT hr = pD3D->CreateVertexDeclaration( decl, &entry.m_pDecl );
		if ( FAILED( hr ) )
		{
			// dimhotepus: Callers take null for a failure.  Not Release(): it throws
			// on a null pointer, which a failed call normally leaves.
			s1::win::com::SafeRelease( entry.m_pDecl );
		}

		// NOTE: can't record until we have m_pDecl!
		RECORD_COMMAND( DX8_CREATE_VERTEX_DECLARATION, 2 );
		RECORD_PTR( entry.m_pDecl );
		RECORD_STRUCT( decl, sizeof( decl ) );

		return hr;
	}

	// dimhotepus: No declaration fits the format: invalid as the device would
	// say, so it is cached and not retried.
	return D3DERR_INVALIDCALL;
}

//-----------------------------------------------------------------------------
// Gets the declspec associated with a vertex format
//-----------------------------------------------------------------------------
[[nodiscard]] s1::win::com::com_ptr<IDirect3DVertexDeclaration9> FindOrCreateVertexDecl(
	IDirect3DDevice9Ex *pD3D,
	VertexFormat_t fmt,
	bool bStaticLit,
	bool bUsingFlex,
	bool bUsingMorph )
{
	MEM_ALLOC_D3D_CREDIT();

	VertexDeclLookup_t lookup;
	lookup.m_VertexFormat = fmt;
	lookup.m_nFlags = 0;
	if ( bStaticLit )
	{
		lookup.m_nFlags |= VertexDeclLookup_t::STATIC_LIT;
	}
	if ( bUsingMorph )
	{
		lookup.m_nFlags |= VertexDeclLookup_t::USING_MORPH;
	}
	if ( bUsingFlex )
	{
		lookup.m_nFlags |= VertexDeclLookup_t::USING_FLEX;
	}

	static_assert( sizeof( fmt ) <= sizeof( unsigned long long ),
		"Vertex format fits the %llx of the messages." );

	const auto i = s_VertexDeclDict.Find( lookup );
	if ( i != s_VertexDeclDict.InvalidIndex() )
	{
		// found
		VertexDeclLookup_t &found = s_VertexDeclDict[i];

		// dimhotepus: Retry a creation that failed for a reason that can pass (out
		// of memory), warned at the first failure.  An invalid declaration stays
		// invalid, retrying it every draw would only cost time.
		if ( !found.m_pDecl && found.m_hrCreate != D3DERR_INVALIDCALL )
		{
			found.m_hrCreate = CreateVertexDecl( pD3D, found );
			if ( SUCCEEDED( found.m_hrCreate ) )
			{
				DevMsg( __FUNCTION__ ": Created vertex declaration (format = 0x%llx, static = %s, flex = %s, morph = %s) after an earlier failure.\n",
					static_cast<unsigned long long>( fmt ),
					bStaticLit ? "true" : "false",
					bUsingFlex ? "true" : "false",
					bUsingMorph ? "true" : "false" );
			}
		}

		return found.m_pDecl;
	}

	lookup.m_hrCreate = CreateVertexDecl( pD3D, lookup );
	if ( FAILED( lookup.m_hrCreate ) )
	{
		Assert(false);
		Warning( __FUNCTION__ ": Vertex declaration (format = 0x%llx, static = %s, flex = %s, morph = %s) creation failed w/e %s%s. You'll probably see messed-up mesh rendering - to diagnose, build shaderapidx9.dll in debug.\n",
			static_cast<unsigned long long>( fmt ),
			bStaticLit ? "true" : "false",
			bUsingFlex ? "true" : "false",
			bUsingMorph ? "true" : "false",
			s1::win::com::com_error_category().message(lookup.m_hrCreate).c_str(),
			lookup.m_hrCreate == D3DERR_INVALIDCALL ? "" : " (retried on the next draw)" );
	}

	s_VertexDeclDict.Insert( lookup );
	return lookup.m_pDecl;
}


//-----------------------------------------------------------------------------
// Clears out all declspecs
//-----------------------------------------------------------------------------
void ReleaseAllVertexDecl()
{
	// dimhotepus: Remove the entries, not only their declarations.  They belong
	// to the device being shut down, and the kept null ones made
	// FindOrCreateVertexDecl return null for every known format on the next
	// device, which then drew nothing.  RemoveAll destroys the entries, so
	// their com_ptrs release the declarations.
	s_VertexDeclDict.RemoveAll();
}
