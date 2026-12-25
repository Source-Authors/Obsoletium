//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Vertex/Pixel Shaders
//
//===========================================================================//
#define DISABLE_PROTECTED_THINGS
#ifdef _WIN32
#elif POSIX
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <cerrno>
#include <sys/ioctl.h>
#include <sys/stat.h>
#define closesocket close
#define WSAGetLastError() errno
#undef SOCKET
typedef int SOCKET;
#define SOCKET_ERROR (-1)
#define SD_SEND 0x01
#define INVALID_SOCKET (~0)
#endif

#include "togl/rendermechanism.h"

#include "tier1/utlsymbol.h"
#include "tier1/utlvector.h"
#include "tier1/utldict.h"
#include "tier1/utllinkedlist.h"
#include "tier1/utlbuffer.h"
#include "tier1/UtlStringMap.h"
#include "tier1/lzmaDecoder.h"
#include "tier1/utlmap.h"
#include "tier1/KeyValues.h"
#include "tier1/convar.h"
#include "tier1/diff.h"
#include "tier1/checksum_crc.h"

#include "tier0/fasttimer.h"
#include "tier0/vprof.h"
#include "tier0/icommandline.h"
#include "tier0/dbg.h"

#include "tier2/tier2.h"

#include "materialsystem/imaterialsystem.h"
#include "materialsystem/imaterialsystemhardwareconfig.h"
#include "materialsystem/IShader.h"
#include "materialsystem/shader_vcs_version.h"

#include "vertexshaderdx8.h"
#include "locald3dtypes.h"
#include "recording.h"
#include "IShaderSystem.h"
#include "shaderdevicedx8.h"
#include "shaderapidx8.h"
#include "shaderapidx8_global.h"
#include "filesystem.h"

#include "datacache/idatacache.h"
#include "filesystem/IQueuedLoader.h"
#include "shaderapi/ishaderutil.h"

#include "Color.h"

#include <atomic>

#ifdef REMOTE_DYNAMIC_SHADER_COMPILE

# if defined (POSIX)

#  include <sys/types.h>
#  include <sys/socket.h>

# else

#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <system_error>

# endif

#endif

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"


// It currently includes windows.h and we don't want that.
#ifdef USE_ACTUAL_DX

#include <d3dcompiler.h>
#include "bzip2/bzlib.h"
#include "windows/com_ptr.h"
#include "windows/com_error_category.h"

#else

int BZ2_bzBuffToBuffDecompress( 
      char*         dest, 
      unsigned int* destLen,
      char*         source, 
      unsigned int  sourceLen,
      int           small, 
      int           verbosity 
   )
{
	return 0;
}

#endif

static ConVar mat_remoteshadercompile( "mat_remoteshadercompile", "127.0.0.1", FCVAR_CHEAT, "Remote shader compiler server IP address" );
// dimhotepus: Allow to select remote shader compiler port.
static ConVar mat_remoteshadercompile_port( "mat_remoteshadercompile_port", "20000", FCVAR_CHEAT, "Remote shader compiler server port", true, 1024, true, 65535 );

//#define PROFILE_SHADER_CREATE

//#define NO_AMBIENT_CUBE
#define MAX_BONES 3

// debugging aid
#define MAX_SHADER_HISTORY	16

#define SHADER_FNAME_EXTENSION	".vcs"

#ifdef DYNAMIC_SHADER_COMPILE
volatile static char s_ShaderCompileString[]="dynamic_shader_compile_is_on";
#endif

#ifdef DYNAMIC_SHADER_COMPILE
static void MatFlushShaders( void );
#endif

// D3D to OpenGL translator
//static D3DToGL_ASM sg_D3DToOpenGLTranslator;	// Remove the _ASM to switch to the new translator
//static D3DToGL sg_NewD3DToOpenGLTranslator;		// Remove the _ASM to switch to the new translator

#ifdef PROFILE_SHADER_CREATE
static FILE *GetDebugFileHandle( void )
{
	static FILE *fp = NULL;
	if( !fp )
	{
		fp = fopen( "shadercreate.txt", "w" );
		Assert( fp );
	}
	return fp;
}
#endif // PROFILE_SHADER_CREATE

#ifdef DX_TO_GL_ABSTRACTION
	// mat_autoload_glshaders instructs the engine to load a cached shader table at startup
	// it will try for glshaders.cfg first, then fall back to glbaseshaders.cfg if not found
ConVar mat_autoload_glshaders( "mat_autoload_glshaders", "1" );

	// mat_autosave_glshaders instructs the engine to save out the shader table at key points
	// to the filename glshaders.cfg
	//
ConVar mat_autosave_glshaders( "mat_autosave_glshaders", "1" );


#endif
//-----------------------------------------------------------------------------
// Explicit instantiation of shader buffer implementation
//-----------------------------------------------------------------------------
template class CShaderBuffer<ID3DBlob>;


//-----------------------------------------------------------------------------
// Used to find unique shaders
//-----------------------------------------------------------------------------
#ifdef MEASURE_DRIVER_ALLOCATIONS
static CUtlMap< CRC32_t, int, int > s_UniqueVS( 0, 0, DefLessFunc( CRC32_t ) );
static CUtlMap< CRC32_t, int, int > s_UniquePS( 0, 0, DefLessFunc( CRC32_t ) );
static CUtlMap< s1::win::com::com_ptr<IDirect3DVertexShader9>, CRC32_t, int > s_VSLookup( (intp)0, (intp)0, DefLessFunc( s1::win::com::com_ptr<IDirect3DVertexShader9> ) );
static CUtlMap< s1::win::com::com_ptr<IDirect3DPixelShader9>, CRC32_t, int > s_PSLookup( (intp)0, (intp)0, DefLessFunc( s1::win::com::com_ptr<IDirect3DPixelShader9> ) );
#endif

static int s_NumPixelShadersCreated = 0;
static int s_NumVertexShadersCreated = 0;

static void RegisterVS( const void* pShaderBits, intp nShaderSize, const s1::win::com::com_ptr<IDirect3DVertexShader9> &pShader )
{
#ifdef MEASURE_DRIVER_ALLOCATIONS
	CRC32_t crc;
	CRC32_Init( &crc );
	CRC32_ProcessBuffer( &crc, pShaderBits, nShaderSize );
	CRC32_Final( &crc );

	s_VSLookup.Insert( pShader, crc );

	auto nIndex = s_UniqueVS.Find( crc );
	if ( nIndex != s_UniqueVS.InvalidIndex() )
	{
		++s_UniqueVS[nIndex];
	}
	else
	{
		int nMemUsed = 23 * 1024;
		s_UniqueVS.Insert( crc, 1 );
		VPROF_INCREMENT_GROUP_COUNTER( "unique vs count", COUNTER_GROUP_NO_RESET, 1 );
		VPROF_INCREMENT_GROUP_COUNTER( "vs driver mem", COUNTER_GROUP_NO_RESET, nMemUsed );
		VPROF_INCREMENT_GROUP_COUNTER( "total driver mem", COUNTER_GROUP_NO_RESET, nMemUsed );
	}
#endif
}

static void RegisterPS( const void* pShaderBits, intp nShaderSize, const s1::win::com::com_ptr<IDirect3DPixelShader9> &pShader )
{
#ifdef MEASURE_DRIVER_ALLOCATIONS
	CRC32_t crc;
	CRC32_Init( &crc );
	CRC32_ProcessBuffer( &crc, pShaderBits, nShaderSize );
	CRC32_Final( &crc );

	s_PSLookup.Insert( pShader, crc );

	auto nIndex = s_UniquePS.Find( crc );
	if ( nIndex != s_UniquePS.InvalidIndex() )
	{
		++s_UniquePS[nIndex];
	}
	else
	{
		int nMemUsed = 400;
		s_UniquePS.Insert( crc, 1 );
		VPROF_INCREMENT_GROUP_COUNTER( "unique ps count", COUNTER_GROUP_NO_RESET, 1 );
		VPROF_INCREMENT_GROUP_COUNTER( "ps driver mem", COUNTER_GROUP_NO_RESET, nMemUsed );
		VPROF_INCREMENT_GROUP_COUNTER( "total driver mem", COUNTER_GROUP_NO_RESET, nMemUsed );
	}
#endif
}

static void UnregisterVS( const s1::win::com::com_ptr<IDirect3DVertexShader9> &pShader )
{
#ifdef MEASURE_DRIVER_ALLOCATIONS
	auto nCRCIndex = s_VSLookup.Find( pShader );
	if ( nCRCIndex == s_VSLookup.InvalidIndex() )
		return;

	CRC32_t crc = s_VSLookup[nCRCIndex];
	s_VSLookup.RemoveAt( nCRCIndex );

	auto nIndex = s_UniqueVS.Find( crc );
	if ( nIndex != s_UniqueVS.InvalidIndex() )
	{
		if ( --s_UniqueVS[nIndex] <= 0 )
		{
			int nMemUsed = 23 * 1024;
			VPROF_INCREMENT_GROUP_COUNTER( "unique vs count", COUNTER_GROUP_NO_RESET, -1 );
			VPROF_INCREMENT_GROUP_COUNTER( "vs driver mem", COUNTER_GROUP_NO_RESET, -nMemUsed );
			VPROF_INCREMENT_GROUP_COUNTER( "total driver mem", COUNTER_GROUP_NO_RESET, -nMemUsed );
			s_UniqueVS.Remove( nIndex );
		}
	}
#endif
}

static void UnregisterPS( const s1::win::com::com_ptr<IDirect3DPixelShader9> &pShader )
{
#ifdef MEASURE_DRIVER_ALLOCATIONS
	auto nCRCIndex = s_PSLookup.Find( pShader );
	if ( nCRCIndex == s_PSLookup.InvalidIndex() )
		return;

	CRC32_t crc = s_PSLookup[nCRCIndex];
	s_PSLookup.RemoveAt( nCRCIndex );

	auto nIndex = s_UniquePS.Find( crc );
	if ( nIndex != s_UniquePS.InvalidIndex() )
	{
		if ( --s_UniquePS[nIndex] <= 0 )
		{
			int nMemUsed = 400;
			VPROF_INCREMENT_GROUP_COUNTER( "unique ps count", COUNTER_GROUP_NO_RESET, -1 );
			VPROF_INCREMENT_GROUP_COUNTER( "ps driver mem", COUNTER_GROUP_NO_RESET, -nMemUsed );
			VPROF_INCREMENT_GROUP_COUNTER( "total driver mem", COUNTER_GROUP_NO_RESET, -nMemUsed );
			s_UniquePS.Remove( nIndex );
		}
	}
#endif
}

//-----------------------------------------------------------------------------
// dimhotepus: D3D9 shader bytecode tokens, to check bytecode the way D3D9 walks
// it before D3D9 gets it.
//-----------------------------------------------------------------------------
constexpr intp kShaderTokenSize = static_cast<intp>( sizeof( DWORD ) );
// D3DSIO_END with no other bits set
constexpr DWORD kShaderEndToken = 0x0000FFFF;
// D3DSI_COMMENTSIZE_MASK / _SHIFT, togl doesn't define them
constexpr DWORD kShaderCommentSizeMask = 0x7FFF0000;
constexpr DWORD kShaderCommentSizeShift = 16;
// shader model 2+ instructions carry their length in D3DSI_INSTLENGTH_MASK
constexpr DWORD kShaderInstLengthMajorVersion = 2;

static_assert( sizeof( DWORD ) == 4, "Shader tokens are 32-bit." );
static_assert( static_cast<DWORD>( D3DSIO_END ) == kShaderEndToken, "D3DSIO_END token changed." );
static_assert( static_cast<DWORD>( D3DSIO_COMMENT ) == 0xFFFE, "D3DSIO_COMMENT opcode changed." );
static_assert( ( kShaderCommentSizeMask >> kShaderCommentSizeShift ) == 0x7FFF, "Comment size is 15 bits." );
static_assert( ( static_cast<DWORD>( D3DSI_INSTLENGTH_MASK ) >> D3DSI_INSTLENGTH_SHIFT ) == 0xF, "Instruction length is 4 bits." );

//-----------------------------------------------------------------------------
// dimhotepus: Tokens which follow this one before the next instruction: the
// comment length, or for shader model 2+ the instruction length. D3D9 walks the
// bytecode the same way. Shared by the bytecode check and the ATI patch, so both
// walk in step.
//-----------------------------------------------------------------------------
[[nodiscard]] static constexpr DWORD ShaderTokenSkipCount( DWORD token )
{
	return ( token & D3DSI_OPCODE_MASK ) == static_cast<DWORD>( D3DSIO_COMMENT )
		? ( token & kShaderCommentSizeMask ) >> kShaderCommentSizeShift
		: ( token & D3DSI_INSTLENGTH_MASK ) >> D3DSI_INSTLENGTH_SHIFT;
}

static_assert( ShaderTokenSkipCount( 0x0002FFFE ) == 2, "comment with 2 tokens" );
static_assert( ShaderTokenSkipCount( 0x0200001F ) == 2, "dcl with 2 parameter tokens" );
static_assert( ShaderTokenSkipCount( kShaderEndToken ) == 0, "D3DSIO_END has no parameters" );

//-----------------------------------------------------------------------------
// dimhotepus: D3D9 CreateVertexShader / CreatePixelShader take no size: they
// walk the tokens until D3DSIO_END, so bytecode from a corrupt .vcs file which
// doesn't end with it, or whose instruction lengths skip it, made them read past
// the buffer.
//-----------------------------------------------------------------------------
[[nodiscard]] static bool IsShaderByteCodeComplete( const DWORD *pByteCode, intp numBytes, const char *pShaderName )
{
	// version token + D3DSIO_END
	constexpr intp kMinByteCodeSize = 2 * kShaderTokenSize;

	// bytecode from .vcs files isn't always DWORD aligned
	const uint8 *const pTokens = reinterpret_cast<const uint8 *>( pByteCode );
	const auto ReadToken = [pTokens]( intp i )
	{
		DWORD token;
		memcpy( &token, pTokens + i * kShaderTokenSize, sizeof( token ) );
		return token;
	};

	if ( numBytes >= kMinByteCodeSize && numBytes % kShaderTokenSize == 0 )
	{
		const intp nTokens = numBytes / kShaderTokenSize;
		if ( ReadToken( nTokens - 1 ) == kShaderEndToken )
		{
			const DWORD nMajorVersion = ( ReadToken( 0 ) >> 8 ) & 0xFF;
			if ( nMajorVersion < kShaderInstLengthMajorVersion )
			{
				// shader model 1 has no instruction lengths to walk
				return true;
			}

			// walk the tokens like D3D9 does, END must be reached in the buffer
			intp i = 1;
			while ( i < nTokens )
			{
				const DWORD token = ReadToken( i );
				if ( token != kShaderEndToken )
				{
					i += static_cast<intp>( ShaderTokenSkipCount( token ) ) + 1;
				}
				else
				{
					return true;
				}
			}
		}
	}

	AssertMsg( false, "Shader '%s' bytecode (%zd bytes) doesn't end with D3DSIO_END or its instructions skip it.\n",
		pShaderName ? pShaderName : "(unnamed)", numBytes );
	Warning( "Shader '%s' bytecode (%zd bytes) doesn't end with D3DSIO_END or its instructions skip it, skipped.\n",
		pShaderName ? pShaderName : "(unnamed)", numBytes );
	return false;
}

//-----------------------------------------------------------------------------
// The lovely low-level dx call to create a vertex shader
//-----------------------------------------------------------------------------
[[nodiscard]] static HardwareShader_t CreateD3DVertexShader( const DWORD *pByteCode, intp numBytes, const char *pShaderName, char *debugLabel = NULL )
{
	MEM_ALLOC_D3D_CREDIT();

	if ( !pByteCode )
	{
		Assert(false);
		return INVALID_HARDWARE_SHADER;
	}

	// dimhotepus: D3D9 reads past bytecode which doesn't reach D3DSIO_END.
	if ( !IsShaderByteCodeComplete( pByteCode, numBytes, pShaderName ) )
	{
		return INVALID_HARDWARE_SHADER;
	}

	// Compute the vertex specification
	s1::win::com::com_ptr<IDirect3DVertexShader9> shader;

#ifdef DX_TO_GL_ABSTRACTION
	HRESULT hr = Dx9Device()->CreateVertexShader( pByteCode, &shader, pShaderName, debugLabel );
#else
	HRESULT hr = Dx9Device()->CreateVertexShader( pByteCode, &shader );
#endif

	// NOTE: This isn't recorded before the CreateVertexShader because
	// we don't know the value of shader until after the CreateVertexShader.
	RECORD_COMMAND( DX8_CREATE_VERTEX_SHADER, 3 );
	// dimhotepus: The created shader, hShader doesn't exist (RECORDING builds
	// didn't compile).
	RECORD_PTR( shader ); // hack hack hack
	RECORD_INT( numBytes );
	RECORD_STRUCT( pByteCode, numBytes );

	if ( SUCCEEDED( hr ) )
	{
		s_NumVertexShadersCreated++;
		RegisterVS( pByteCode, numBytes, shader );

		return shader.Detach();
	}
	
	Assert(false);
	Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreateVertexShader(function = 0x%p) failed w/e %s.\n",
		pByteCode,
		s1::win::com::com_error_category().message(hr).c_str() );

	return INVALID_HARDWARE_SHADER;
}

// dimhotepus: nTokens bounds the walk: corrupt instruction lengths walked and
// patched past the buffer.
static void PatchPixelShaderForAtiMsaaHack( DWORD *pShader, intp nTokens, DWORD dwTexCoordMask )
{
	constexpr DWORD kPs20VersionToken = 0xFFFF0200;
	// dcl has a declaration token and a destination register token
	constexpr intp kDclParamTokens = 2;
	constexpr DWORD kMaxTexCoords = 16;
	static_assert( ( ( kPs20VersionToken >> 8 ) & 0xFF ) >= kShaderInstLengthMajorVersion, "The walk below needs instruction lengths." );
	static_assert( kMaxTexCoords <= 32, "Texture coordinates are a DWORD bit mask." );

	// Should be able to patch only ps2.0 
	if ( pShader[0] != kPs20VersionToken )
		return; 

	// dimhotepus: Walks the tokens like IsShaderByteCodeComplete, which checked
	// that this reaches D3DSIO_END inside the buffer. Only parameter tokens of a
	// dcl with the standard length are patched, so the walk D3D9 does later is
	// unchanged (a patched comment length could make it skip D3DSIO_END).
	intp i = 1;
	while ( i < nTokens )
	{ 
		const DWORD token = pShader[i];
		switch ( token & D3DSI_OPCODE_MASK )
		{ 
		case D3DSIO_END: 
			// End of shader 
			return; 
				
		case D3DSIO_DCL: 
			if ( ShaderTokenSkipCount( token ) == static_cast<DWORD>( kDclParamTokens ) && i + kDclParamTokens < nTokens )
			{
				const DWORD dclToken = pShader[i + 1];
				const DWORD dstToken = pShader[i + 2];
				const bool bIsSampler = ( dclToken & D3DSP_TEXTURETYPE_MASK ) != D3DSTT_UNKNOWN;
				const bool bIsTexCoord = ( ( ( dstToken & D3DSP_REGTYPE_MASK ) >> D3DSP_REGTYPE_SHIFT ) +
					( ( dstToken & D3DSP_REGTYPE_MASK2 ) >> D3DSP_REGTYPE_SHIFT2 ) ) == D3DSPR_TEXTURE;

				if ( !bIsSampler && bIsTexCoord )
				{
					const DWORD dwTexCoord = dstToken & D3DSP_REGNUM_MASK;
					// dimhotepus: Bit test instead of a loop over the 16 mask bits.
					if ( dwTexCoord < kMaxTexCoords && ( dwTexCoordMask & ( 1U << dwTexCoord ) ) )
					{
						// If found -- patch
//						pShader[i + 2] |= D3DSPDM_PARTIALPRECISION;
						pShader[i + 2] |= D3DSPDM_MSAMPCENTROID;
					}
				}
			}
			// Intentionally fall through...
			[[fallthrough]];
				
		default: 
			// Skip comment or instruction
			i += static_cast<intp>( ShaderTokenSkipCount( token ) ) + 1;
		} 
	}
} 

static ConVar mat_force_ps_patch( "mat_force_ps_patch", "0" );
static ConVar mat_disable_ps_patch( "mat_disable_ps_patch", "0", FCVAR_ALLOWED_IN_COMPETITIVE );

//-----------------------------------------------------------------------------
// The lovely low-level dx call to create a pixel shader
//-----------------------------------------------------------------------------
[[nodiscard]] static HardwareShader_t CreateD3DPixelShader( DWORD *pByteCode, unsigned int nCentroidMask, intp numBytes, const char* pShaderName, char *debugLabel = NULL )
{
	MEM_ALLOC_D3D_CREDIT();
	
	if ( !pByteCode )
		return INVALID_HARDWARE_SHADER;

	// dimhotepus: D3D9 reads past bytecode which doesn't reach D3DSIO_END. Checked
	// before the ATI patch walks it too.
	if ( !IsShaderByteCodeComplete( pByteCode, numBytes, pShaderName ) )
		return INVALID_HARDWARE_SHADER;

	if ( IsPC() && nCentroidMask && 
		( HardwareConfig()->NeedsATICentroidHack()  ||
		  mat_force_ps_patch.GetInt() ) )
	{
		if ( !mat_disable_ps_patch.GetInt() )
		{
			// dimhotepus: Bounded by the token count.
			PatchPixelShaderForAtiMsaaHack( pByteCode, numBytes / static_cast<intp>( sizeof( DWORD ) ), nCentroidMask );
		}
	}

	s1::win::com::com_ptr<IDirect3DPixelShader> shader;

#if defined( DX_TO_GL_ABSTRACTION ) 
#if defined( OSX ) 
	const HRESULT hr = Dx9Device()->CreatePixelShader( pByteCode, &shader, pShaderName, debugLabel );
#else
	const HRESULT hr = Dx9Device()->CreatePixelShader( pByteCode, &shader, pShaderName, debugLabel, &nCentroidMask );
#endif
#else
	const HRESULT hr = Dx9Device()->CreatePixelShader( pByteCode, &shader );
#endif
	
	// NOTE: We have to do this after creating the pixel shader since we don't know
	// lookup.m_PixelShader yet!!!!!!!
	RECORD_COMMAND( DX8_CREATE_PIXEL_SHADER, 3 );
	RECORD_PTR( shader );  // hack hack hack
	RECORD_INT( numBytes );
	RECORD_STRUCT( pByteCode, numBytes );
	
	if ( SUCCEEDED( hr ) )
	{
		s_NumPixelShadersCreated++;
		RegisterPS( pByteCode, numBytes, shader );

		return shader.Detach();
	}
	
	Assert(false);
	Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreatePixelShader(function = 0x%p) failed w/e %s.\n",
		pByteCode,
		s1::win::com::com_error_category().message(hr).c_str() );

	return INVALID_HARDWARE_SHADER;
}

template<class T> intp BinarySearchCombos( uint32 nStaticComboID, intp nCombos, T const *pRecords )
{
	// Use binary search - data is sorted
	intp nLowerIdx = 1;
	intp nUpperIdx = nCombos;
	for (;;)
	{
		if ( nUpperIdx < nLowerIdx )
			return -1;

		intp nMiddleIndex = ( nLowerIdx + nUpperIdx ) / 2;
		uint32 nProbe = pRecords[nMiddleIndex-1].m_nStaticComboID;
		if ( nStaticComboID < nProbe )
		{
			nUpperIdx = nMiddleIndex - 1;
		}
		else
		{
			if ( nStaticComboID > nProbe )
				nLowerIdx = nMiddleIndex + 1;
			else
				return nMiddleIndex - 1;
		}
	}
}

inline intp FindShaderStaticCombo( uint32 nStaticComboID, const ShaderHeader_t& header, StaticComboRecord_t *pRecords )
{
	if ( header.m_nVersion < 5 )
		return -1;

	return BinarySearchCombos( nStaticComboID, header.m_nNumStaticCombos, pRecords );
}

// cache redundant i/o fetched components of the vcs files
struct ShaderFileCache_t
{
	CUtlSymbol			m_Name;
	CUtlSymbol			m_Filename;
	ShaderHeader_t		m_Header;
	bool				m_bVertexShader;

	// valid for diff version only - contains the microcode used as the reference for diff algorithm
	CUtlBuffer			m_ReferenceCombo;

	// valid for ver5 only - contains the directory
	CUtlVector< StaticComboRecord_t >	m_StaticComboRecords;
	CUtlVector< StaticComboAliasRecord_t > m_StaticComboDupRecords;

	ShaderFileCache_t()
	{
		// invalid until version established
		m_Header.m_nVersion = 0;
		m_bVertexShader = false;
	}

	[[nodiscard]] bool IsValid() const
	{
		return m_Header.m_nVersion != 0;
	}

	[[nodiscard]] bool IsOldVersion() const
	{
		return m_Header.m_nVersion < 5;
	}

	[[nodiscard]] int IsVersion6() const
	{
		return ( m_Header.m_nVersion == 6 );
	}

	// dimhotepus: Drops what was read, so the next static combo reads the file
	// again instead of using a partly read entry.
	void Invalidate()
	{
		V_memset( &m_Header, 0, sizeof( m_Header ) );
		m_ReferenceCombo.Purge();
		m_StaticComboRecords.Purge();
		m_StaticComboDupRecords.Purge();
	}

	[[nodiscard]] intp FindCombo( uint32 nStaticComboID )
	{
		intp nSearchAliases = BinarySearchCombos( nStaticComboID, m_StaticComboDupRecords.Count(), m_StaticComboDupRecords.Base() );
		if ( nSearchAliases != -1 )
			nStaticComboID = m_StaticComboDupRecords[nSearchAliases].m_nSourceStaticCombo;
		return FindShaderStaticCombo( nStaticComboID, m_Header, m_StaticComboRecords.Base() );
	}

	bool operator==( const ShaderFileCache_t& a ) const
	{
		return m_Name == a.m_Name && m_bVertexShader == a.m_bVertexShader;
	}
};


//-----------------------------------------------------------------------------
// Vertex + pixel shader manager
//-----------------------------------------------------------------------------
class CShaderManager final : public IShaderManager
{
public:
	CShaderManager();
	~CShaderManager();

	// Methods of IShaderManager
	void				Init() override;
	void				Shutdown() override;
	IShaderBuffer		*CompileShader( const char *pProgram, size_t nBufLen, const char *pShaderVersion ) override;
	VertexShaderHandle_t CreateVertexShader( IShaderBuffer* pShaderBuffer ) override;
	void				DestroyVertexShader( VertexShaderHandle_t hShader ) override;
	PixelShaderHandle_t CreatePixelShader( IShaderBuffer* pShaderBuffer ) override;
	void				DestroyPixelShader( PixelShaderHandle_t hShader ) override;
	VertexShader_t		CreateVertexShader( const char *pVertexShaderFile, int nStaticVshIndex = 0, char *debugLabel = NULL ) override;
	PixelShader_t		CreatePixelShader( const char *pPixelShaderFile, int nStaticPshIndex = 0, char *debugLabel = NULL ) override;
	void				SetVertexShader( VertexShader_t shader ) override;
	void				SetPixelShader( PixelShader_t shader ) override;
	void				BindVertexShader( VertexShaderHandle_t shader ) override;
	void				BindPixelShader( PixelShaderHandle_t shader ) override;
	void				*GetCurrentVertexShader() override;
	void				*GetCurrentPixelShader() override;
	void				ResetShaderState() override;
	void				ClearVertexAndPixelShaderRefCounts() override;
	void				PurgeUnusedVertexAndPixelShaders() override;

#if defined( DX_TO_GL_ABSTRACTION )
	void		DoStartupShaderPreloading() override;
#endif

	void				SpewVertexAndPixelShaders();
	void				FlushShaders();

	// dimhotepus: nComboBufferSize bounds the reads, the combo data was parsed
	// unbounded.
	[[nodiscard]] bool	CreateDynamicCombos_Ver4( void *pContext, uint8 *pComboBuffer, intp nComboBufferSize );
	[[nodiscard]] bool	CreateDynamicCombos_Ver5( void *pContext, uint8 *pComboBuffer, intp nComboBufferSize, char *debugLabel = NULL );

	static void			QueuedLoaderCallback( void *pContext, void *pContext2, const void *pData, int nSize, LoaderError_t loaderError );

private:
	typedef CUtlFixedLinkedList< IDirect3DVertexShader9* >::IndexType_t VertexShaderIndex_t;
	typedef CUtlFixedLinkedList< IDirect3DPixelShader9* >::IndexType_t PixelShaderIndex_t;
	
	struct ShaderStaticCombos_t
	{
		int					m_nCount;

		// Can't use CUtlVector here since you CUtlLinkedList<CUtlVector<>> doesn't work.
		HardwareShader_t	*m_pHardwareShaders;
		struct ShaderCreationData_t
		{
			CUtlVector<uint8> 	ByteCode;
			uint32 				iCentroidMask;
		};

		ShaderCreationData_t *m_pCreationData;
	};
	
	struct ShaderLookup_t
	{
		CUtlSymbol				m_Name;
		int						m_nStaticIndex;
		ShaderStaticCombos_t	m_ShaderStaticCombos;
		DWORD					m_Flags;
		int						m_nRefCount;
		size_t					m_hShaderFileCache;

		// for queued loading, bias an aligned optimal buffer forward to correct location
		int						m_nDataOffset;

		// diff version, valid during load only
		ShaderDictionaryEntry_t	*m_pComboDictionary;

		ShaderLookup_t()
		{
			m_nStaticIndex = 0;
			m_ShaderStaticCombos.m_nCount = 0;
			m_ShaderStaticCombos.m_pHardwareShaders = 0;
			m_ShaderStaticCombos.m_pCreationData = 0;
			m_Flags = 0;
			m_nRefCount = 0;
			m_hShaderFileCache = 0;
			m_nDataOffset = 0;
			m_pComboDictionary = NULL;
		}
		void IncRefCount()
		{
			m_nRefCount++;
		}
		bool operator==( const ShaderLookup_t& a ) const
		{
			return m_Name == a.m_Name && m_nStaticIndex == a.m_nStaticIndex;
		}
	};

#ifdef DYNAMIC_SHADER_COMPILE
	struct Combo_t
	{
		CUtlSymbol m_ComboName;
		int m_nMin;
		int m_nMax;
	};

	struct ShaderCombos_t
	{
		CUtlVector<Combo_t> m_StaticCombos;
		CUtlVector<Combo_t> m_DynamicCombos;
		int GetNumDynamicCombos( void ) const
		{
			int combos = 1;
			for( auto &combo : m_DynamicCombos )
			{
				combos *= ( combo.m_nMax - combo.m_nMin + 1 );
			}
			return combos;
		}

		int GetNumStaticCombos( void ) const
		{
			int combos = 1;
			for( auto &combo : m_StaticCombos )
			{
				combos *= ( combo.m_nMax - combo.m_nMin + 1 );
			}
			return combos;
		}
	};
#endif

private:
	void					CreateStaticShaders();
	void					DestroyStaticShaders();

#if defined ( DYNAMIC_SHADER_COMPILE ) && defined( REMOTE_DYNAMIC_SHADER_COMPILE )
	void					InitRemoteShaderCompile();
	void					DeinitRemoteShaderCompile();
#endif

	// The low-level dx call to set the vertex shader state
	void					SetVertexShaderState( HardwareShader_t shader, DataCacheHandle_t hCachedShader = DC_INVALID_HANDLE );

	// The low-level dx call to set the pixel shader state
	void					SetPixelShaderState( HardwareShader_t shader, DataCacheHandle_t hCachedShader = DC_INVALID_HANDLE );

	// Destroys all shaders
	void					DestroyAllShaders();

	// Destroy a particular vertex shader
	void					DestroyVertexShader( VertexShader_t shader );
	// Destroy a particular pixel shader
	void					DestroyPixelShader( PixelShader_t shader );

	[[nodiscard]] bool		LoadAndCreateShaders( ShaderLookup_t &lookup, bool bVertexShader, char *debugLabel = NULL );
	[[nodiscard]] FileHandle_t	OpenFileAndLoadHeader( const char *pFileName, ShaderHeader_t *pHeader );

#ifdef DYNAMIC_SHADER_COMPILE
	bool					LoadAndCreateShaders_Dynamic( ShaderLookup_t &lookup, bool bVertexShader );
	const ShaderCombos_t	*FindOrCreateShaderCombos( const char *pShaderName );
	HardwareShader_t		CompileShader( const char *pShaderName, int nStaticIndex, int nDynamicIndex, bool bVertexShader );
#endif

	void					DisassembleShader( ShaderLookup_t *pLookup, int dynamicCombo, uint8 *pByteCode, size_t size );
	void					WriteTranslatedFile( ShaderLookup_t *pLookup, int dynamicCombo, char *pFileContents, char *pFileExtension );

	// DX_TO_GL_ABSTRACTION only, no-op otherwise
	
	void					SaveShaderCache( char *cacheName );	// query GLM pair cache for all active shader pairs and write them to disk in named file
	bool					LoadShaderCache( char *cacheName );	// read named file, establish compiled shader sets for each vertex+static and pixel+static, then link pairs as listed in table
																// return true on success, false if file not found

	// old void					WarmShaderCache();

	CUtlFixedLinkedList< ShaderLookup_t > m_VertexShaderDict;
	CUtlFixedLinkedList< ShaderLookup_t > m_PixelShaderDict;

	CUtlSymbolTable m_ShaderSymbolTable;

#ifdef DYNAMIC_SHADER_COMPILE	
	CUtlStringMap<ShaderCombos_t>	 m_ShaderNameToCombos;
#endif
	
	// The current vertex and pixel shader
	HardwareShader_t	m_HardwareVertexShader;
	HardwareShader_t	m_HardwarePixelShader;

	CUtlFixedLinkedList< s1::win::com::com_ptr<IDirect3DVertexShader9> > m_RawVertexShaderDict;
	CUtlFixedLinkedList< s1::win::com::com_ptr<IDirect3DPixelShader9> > m_RawPixelShaderDict;

	CUtlFixedLinkedList< ShaderFileCache_t > m_ShaderFileCache;

	// false, creates during init.
	// true, creates on access, helps reduce d3d memory for tools, but causes i/o hitches.
	bool m_bCreateShadersOnDemand;

#if !defined(NDEBUG)
	// for debugging (can't resolve UtlSym)
	// need some history because 360 d3d has rips related to sequencing
	char	vshDebugName[MAX_SHADER_HISTORY][64];
	int		vshDebugIndex;
	char	pshDebugName[MAX_SHADER_HISTORY][64];
	int		pshDebugIndex;
#endif

#if defined ( DYNAMIC_SHADER_COMPILE ) && defined( REMOTE_DYNAMIC_SHADER_COMPILE )
	SOCKET m_RemoteShaderCompileSocket;
#endif

};


//-----------------------------------------------------------------------------
// Singleton accessor
//-----------------------------------------------------------------------------
static CShaderManager s_ShaderManager;
IShaderManager *g_pShaderManager = &s_ShaderManager;

//-----------------------------------------------------------------------------
// Constructor, destructor
//-----------------------------------------------------------------------------
CShaderManager::CShaderManager() : 
	m_VertexShaderDict( 32 ),
	m_PixelShaderDict( 32 ),
	m_ShaderSymbolTable( 0, 32, true /* caseInsensitive */ ),
	m_ShaderFileCache( 32 )
{
	m_HardwareVertexShader = nullptr;
	m_HardwarePixelShader = nullptr;

	m_bCreateShadersOnDemand = false;

#ifdef DYNAMIC_SHADER_COMPILE
#ifdef REMOTE_DYNAMIC_SHADER_COMPILE
	m_RemoteShaderCompileSocket = INVALID_SOCKET;
#endif
#endif

#ifndef NDEBUG
	memset( &vshDebugName, 0, sizeof(vshDebugName) );
	vshDebugIndex = 0;
	memset( &pshDebugName, 0, sizeof(pshDebugName) );
	pshDebugIndex = 0;
#endif
}

CShaderManager::~CShaderManager()
{
#if defined ( DYNAMIC_SHADER_COMPILE ) && defined( REMOTE_DYNAMIC_SHADER_COMPILE )
	DeinitRemoteShaderCompile();
#endif
}

#define REMOTE_SHADER_COMPILE_PORT "20000"

#if defined ( DYNAMIC_SHADER_COMPILE ) && defined( REMOTE_DYNAMIC_SHADER_COMPILE )
void CShaderManager::InitRemoteShaderCompile()
{
	DeinitRemoteShaderCompile();
	
	addrinfo hints = {};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;

	// Resolve the server address and port
	addrinfo *result = nullptr;
	int rc = getaddrinfo( mat_remoteshadercompile.GetString(),
		mat_remoteshadercompile_port.GetString(), &hints, &result );
	if ( rc != 0 )
	{
		DWarning( "remote shader compiler", 0,
			"getaddrinfo %s:%s failed: %s.\n",
			mat_remoteshadercompile.GetString(),
			mat_remoteshadercompile_port.GetString(),
			std::system_category().message(::WSAGetLastError()).c_str() );
		Assert( 0 );
	}

	// Attempt to connect to an address until one succeeds
	for( addrinfo *ptr = result; ptr; ptr = ptr->ai_next )
	{
		// Create a SOCKET for connecting to remote shader compilation server
		m_RemoteShaderCompileSocket = socket( ptr->ai_family, ptr->ai_socktype, ptr->ai_protocol );
		if ( m_RemoteShaderCompileSocket == INVALID_SOCKET )
		{
			DWarning( "remote shader compiler", 0,
				"socket(%d, %d, %d) failed: %s.\n",
				ptr->ai_family,
				ptr->ai_socktype,
				ptr->ai_protocol,
				std::system_category().message(::WSAGetLastError()).c_str() );
			freeaddrinfo( result );
			Assert( 0 );
			continue;
		}

		// Connect to server.
		rc = connect( m_RemoteShaderCompileSocket, ptr->ai_addr, (int)ptr->ai_addrlen);
		if ( rc == SOCKET_ERROR )
		{
			closesocket( m_RemoteShaderCompileSocket );
			m_RemoteShaderCompileSocket = INVALID_SOCKET;
			continue;
		}
		break;
	}
	
	freeaddrinfo( result );

	if ( m_RemoteShaderCompileSocket == INVALID_SOCKET )
	{
		DWarning( "remote shader compiler", 0,
			"Unable to connect to remote shader compilation server %s:%s!\n",
			mat_remoteshadercompile.GetString(),
			mat_remoteshadercompile_port.GetString() );
		Assert ( 0 );
	}
}

void CShaderManager::DeinitRemoteShaderCompile()
{
	if ( m_RemoteShaderCompileSocket != INVALID_SOCKET )
	{
		if ( shutdown( m_RemoteShaderCompileSocket, SD_SEND ) == SOCKET_ERROR )
		{
			DWarning( "remote shader compiler", 0,
				"shutdown(%s:%s, SD_SEND) failed: %s.\n",
				mat_remoteshadercompile.GetString(),
				mat_remoteshadercompile_port.GetString(),
				std::system_category().message(::WSAGetLastError()).c_str() );
		}

		if ( closesocket( m_RemoteShaderCompileSocket ) == SOCKET_ERROR )
		{
			DWarning( "remote shader compiler", 0,
				"closesocket(%s:%s) failed: %s.\n",
				mat_remoteshadercompile.GetString(),
				mat_remoteshadercompile_port.GetString(),
				std::system_category().message(::WSAGetLastError()).c_str() );
		}

		m_RemoteShaderCompileSocket = INVALID_SOCKET;
	}
}
#endif // defined ( DYNAMIC_SHADER_COMPILE ) && defined( REMOTE_DYNAMIC_SHADER_COMPILE )

//-----------------------------------------------------------------------------
// Initialization, shutdown
//-----------------------------------------------------------------------------
void CShaderManager::Init()
{
	// only used by PC to help tools reduce d3d footprint
	m_bCreateShadersOnDemand = ShaderUtil()->InEditorMode() || CommandLine()->HasParm( "-shadersondemand" );

#ifdef DYNAMIC_SHADER_COMPILE
#ifdef REMOTE_DYNAMIC_SHADER_COMPILE
	InitRemoteShaderCompile();
#endif
#endif // DYNAMIC_SHADER_COMPILE

	CreateStaticShaders();
}

void CShaderManager::Shutdown()
{
#ifdef DYNAMIC_SHADER_COMPILE
#ifdef REMOTE_DYNAMIC_SHADER_COMPILE
	// dimhotepus: Correctly shutdown.
	DeinitRemoteShaderCompile();
#endif
#endif

#ifdef DX_TO_GL_ABSTRACTION
	if (mat_autosave_glshaders.GetInt())
	{
		SaveShaderCache("glshaders.cfg");
	}
#endif

	DestroyAllShaders();
	DestroyStaticShaders();
}


//-----------------------------------------------------------------------------
// Compiles shaders
//-----------------------------------------------------------------------------
IShaderBuffer *CShaderManager::CompileShader( const char *pProgram, size_t nBufLen, const char *pShaderVersion )
{
	UINT nCompileFlags = D3DCOMPILE_AVOID_FLOW_CONTROL;

#ifndef NDEBUG
	nCompileFlags |= D3DCOMPILE_DEBUG;
#endif

	s1::win::com::com_ptr<ID3DBlob> pCompiledShader, pErrorMessages;
	HRESULT hr = D3DCompile( pProgram, nBufLen,
		nullptr, nullptr, nullptr, "main", pShaderVersion, nCompileFlags, 0,
		&pCompiledShader, &pErrorMessages );

	if ( FAILED( hr ) )
	{
		if ( pErrorMessages )
		{
			const char *pErrorMessage = (const char *)pErrorMessages->GetBufferPointer();
			Warning( "Shader compilation failed! Reported the following errors:\n%s\n", pErrorMessage );
		}
		return NULL;
	}

	// NOTE: This uses small block heap allocator; so I'm not going
	// to bother creating a memory pool.
	return new CShaderBuffer( std::move(pCompiledShader) );
}


VertexShaderHandle_t CShaderManager::CreateVertexShader( IShaderBuffer* pShaderBuffer )
{
	// dimhotepus: Use CreateD3DVertexShader instead of DirectX API call.
	HardwareShader_t shader = CreateD3DVertexShader( (const DWORD*)pShaderBuffer->GetBits(), pShaderBuffer->GetSize(), nullptr, nullptr );

	// Create the vertex shader
	s1::win::com::com_ptr<IDirect3DVertexShader9> pVertexShader;
	pVertexShader.Attach(static_cast<IDirect3DVertexShader9*>(shader));

	// Insert the shader into the dictionary of shaders
	VertexShaderIndex_t i = m_RawVertexShaderDict.AddToTail( std::move(pVertexShader) );
	return (VertexShaderHandle_t)i;
}

void CShaderManager::DestroyVertexShader( VertexShaderHandle_t hShader )
{
	if ( hShader == VERTEX_SHADER_HANDLE_INVALID )
		return;

	VertexShaderIndex_t i = (VertexShaderIndex_t)hShader;
	s1::win::com::com_ptr<IDirect3DVertexShader9> &pVertexShader = m_RawVertexShaderDict[ i ];

	UnregisterVS( pVertexShader );

	m_RawVertexShaderDict.Remove( i );
}

PixelShaderHandle_t CShaderManager::CreatePixelShader( IShaderBuffer* pShaderBuffer )
{
  // dimhotepus: Use CreateD3DPixelShader instead of DirectX API call.
	HardwareShader_t shader = CreateD3DPixelShader( static_cast<DWORD *>(const_cast<void*>(pShaderBuffer->GetBits())), 0, pShaderBuffer->GetSize(), nullptr, nullptr );

	// Create the vertex shader
	s1::win::com::com_ptr<IDirect3DPixelShader9> pPixelShader;
	pPixelShader.Attach(static_cast<IDirect3DPixelShader9*>(shader));

	// Insert the shader into the dictionary of shaders
	PixelShaderIndex_t i = m_RawPixelShaderDict.AddToTail( std::move(pPixelShader) );
	return (PixelShaderHandle_t)i;
}

void CShaderManager::DestroyPixelShader( PixelShaderHandle_t hShader )
{
	if ( hShader == PIXEL_SHADER_HANDLE_INVALID )
		return;

	PixelShaderIndex_t i = (PixelShaderIndex_t)hShader;
	s1::win::com::com_ptr<IDirect3DPixelShader9> &pPixelShader = m_RawPixelShaderDict[ i ];

	UnregisterPS( pPixelShader );

	m_RawPixelShaderDict.Remove( i );
}


//-----------------------------------------------------------------------------
// Globals
//-----------------------------------------------------------------------------
HardwareShader_t s_pIllegalMaterialPS = INVALID_HARDWARE_SHADER;

//-----------------------------------------------------------------------------
// Static methods
//-----------------------------------------------------------------------------
void CShaderManager::CreateStaticShaders()
{
	MEM_ALLOC_D3D_CREDIT();

	if ( !HardwareConfig()->SupportsVertexAndPixelShaders() )
	{
		return;
	}

	if ( IsPC() )
	{
		// GR - hack for illegal materials
		const DWORD psIllegalMaterial[] =
		{
			#ifdef DX_TO_GL_ABSTRACTION
				// Use a PS 2.0 binary shader on DX_TO_GL_ABSTRACTION
				0xffff0200, 0x05000051, 0xa00f0000, 0x3f800000,
				0x00000000, 0x3f800000, 0x3f800000, 0x02000001,
				0x800f0000, 0xa0e40000, 0x02000001, 0x800f0800,
				0x80e40000, 0x0000ffff
			#else
				0xffff0101, 0x00000051, 0xa00f0000, 0x00000000, 0x3f800000, 0x00000000, 
				0x3f800000, 0x00000001, 0x800f0000, 0xa0e40000, 0x0000ffff
			#endif
		};
		// create default shader
#if !defined(DX_TO_GL_ABSTRACTION)
		const HRESULT hr = Dx9Device()->CreatePixelShader( psIllegalMaterial, ( IDirect3DPixelShader9 ** )&s_pIllegalMaterialPS );
#else
		const HRESULT hr = Dx9Device()->CreatePixelShader( psIllegalMaterial, ( IDirect3DPixelShader9 ** )&s_pIllegalMaterialPS, NULL );
#endif
		if ( FAILED( hr ))
		{
			Assert(false);
			Warning( __FUNCTION__ ": IDirect3DDevice9Ex::CreatePixelShader(function = 0x%p) failed w/e %s.\n",
				psIllegalMaterial,
				s1::win::com::com_error_category().message(hr).c_str() );
		}
	}
}

void CShaderManager::DestroyStaticShaders()
{
	// GR - invalid material hack
	// destroy internal shader
	if ( s_pIllegalMaterialPS != INVALID_HARDWARE_SHADER )
	{
		( ( IDirect3DPixelShader9 * )s_pIllegalMaterialPS )->Release();
		s_pIllegalMaterialPS = INVALID_HARDWARE_SHADER;
	}
}

#ifdef DYNAMIC_SHADER_COMPILE
static const char *GetShaderSourcePath( void )
{
	static char shaderDir[MAX_PATH];
	// GR - just in case init this...
	static bool bHaveShaderDir = false;
	if( !bHaveShaderDir )
	{
		bHaveShaderDir = true;
#		if ( defined( DYNAMIC_SHADER_COMPILE_CUSTOM_PATH ) )
		{
			V_strcpy_safe( shaderDir, DYNAMIC_SHADER_COMPILE_CUSTOM_PATH );
		}
#		else
		{
			V_strcpy_safe( shaderDir, __FILE__ );
			V_StripFilename( shaderDir );
			V_StripLastDir( shaderDir );
			V_strcat_safe( shaderDir, "stdshaders" );
		}
#		endif
	}
	return shaderDir;
}
#endif

#ifdef DYNAMIC_SHADER_COMPILE
const CShaderManager::ShaderCombos_t *CShaderManager::FindOrCreateShaderCombos( const char *pShaderName )
{
	if( m_ShaderNameToCombos.Defined( pShaderName ) )
	{
		return &m_ShaderNameToCombos[pShaderName];
	}

	ShaderCombos_t &combos = m_ShaderNameToCombos[pShaderName];

	char filename[MAX_PATH];
	// try the vsh dir first.
	Q_strncpy( filename, GetShaderSourcePath(), MAX_PATH );
	Q_strncat( filename, "\\", MAX_PATH, COPY_ALL_CHARACTERS );
	Q_strncat( filename, pShaderName, MAX_PATH, COPY_ALL_CHARACTERS );
	Q_strncat( filename, ".vsh", MAX_PATH, COPY_ALL_CHARACTERS );
	CUtlInplaceBuffer bffr( 0, 0, CUtlInplaceBuffer::TEXT_BUFFER );
	
	bool bOpenResult = g_pFullFileSystem->ReadFile( filename, NULL, bffr );
	
	if ( bOpenResult )
	{
		NULL;
	}
	else
	{
		// try the fxc dir.
		Q_strncpy( filename, GetShaderSourcePath(), MAX_PATH );
		Q_strncat( filename, "\\", MAX_PATH, COPY_ALL_CHARACTERS );
		Q_strncat( filename, pShaderName, MAX_PATH, COPY_ALL_CHARACTERS );
		Q_strncat( filename, ".fxc", MAX_PATH, COPY_ALL_CHARACTERS );
		bOpenResult = g_pFullFileSystem->ReadFile( filename, NULL, bffr );

		if ( !bOpenResult )
		{
			// Maybe this is a specific version [20 & 20b] -> [2x]
			if ( Q_strlen( pShaderName ) >= 3 )
			{
				char *pszEndFilename = filename + strlen( filename );
				if ( V_strieq( pszEndFilename - 6, "30.fxc" ) )
				{
					// Total hack. Who knows what builds that 30 shader?
					strcpy( pszEndFilename - 6, "20b.fxc" );
					bOpenResult = g_pFullFileSystem->ReadFile( filename, NULL, bffr );
					if ( !bOpenResult )
					{
						strcpy( pszEndFilename - 6, "2x.fxc" );
						bOpenResult = g_pFullFileSystem->ReadFile( filename, NULL, bffr );
					}
					if ( !bOpenResult )
					{
						strcpy( pszEndFilename - 6, "20.fxc" );
						bOpenResult = g_pFullFileSystem->ReadFile( filename, NULL, bffr );
					}
				}
				else
				{
					if ( V_strieq( pszEndFilename - 6, "20.fxc" ) )
					{
						pszEndFilename[ -5 ] = 'x';
					}
					else if ( V_strieq( pszEndFilename - 7, "20b.fxc" ) )
					{
						strcpy( pszEndFilename - 7, "2x.fxc" );
						--pszEndFilename;
					}
					else if ( V_strieq( pszEndFilename - 6, "11.fxc" ) )
					{
						strcpy( pszEndFilename - 6, "xx.fxc" );
					}

					bOpenResult = g_pFullFileSystem->ReadFile( filename, NULL, bffr );
					if ( !bOpenResult )
					{
						if ( V_strieq( pszEndFilename - 6, "2x.fxc" ) )
						{
							pszEndFilename[ -6 ] = 'x';
							bOpenResult = g_pFullFileSystem->ReadFile( filename, NULL, bffr );
						}
					}
				}
			}
		}

		if ( !bOpenResult )
		{
			Assert( 0 );
			return NULL;
		}
	}

	while( char *line = bffr.InplaceGetLinePtr() )
	{
		// dear god perl is better at this kind of shit!
		int begin = 0;
		int end = 0;

		// check if the line starts with '//'
		if( line[0] != '/' || line[1] != '/' )
		{
			continue;
		}

		// Check if line intended for platform lines
		if ( Q_stristr( line, "[360]" ) || Q_stristr( line, "[XBOX]" ) )
				continue;

		// Skip any lines intended for other shader version
		if ( Q_stristr( pShaderName, "_ps20" ) && !Q_stristr( pShaderName, "_ps20b" ) &&
			 Q_stristr( line, "[ps" ) && !Q_stristr( line, "[ps20]" ) )
			 continue;
		if ( Q_stristr( pShaderName, "_ps20b" ) &&
			 Q_stristr( line, "[ps" ) && !Q_stristr( line, "[ps20b]" ) )
			 continue;
		if ( Q_stristr( pShaderName, "_ps30" ) &&
			Q_stristr( line, "[ps" ) &&	 !Q_stristr( line, "[ps30]" ) )
			continue;
		// dimhotepus: Shader model 4, 4.1, 5 support.
		if ( Q_stristr( pShaderName, "_ps40" ) &&
			Q_stristr( line, "[ps" ) &&	 !Q_stristr( line, "[ps40]" ) )
			continue;
		if ( Q_stristr( pShaderName, "_ps41" ) &&
			Q_stristr( line, "[ps" ) &&	 !Q_stristr( line, "[ps41]" ) )
			continue;
		if ( Q_stristr( pShaderName, "_ps50" ) &&
			Q_stristr( line, "[ps" ) &&	 !Q_stristr( line, "[ps50]" ) )
			continue;
		if ( Q_stristr( pShaderName, "_vs20" ) &&
			Q_stristr( line, "[vs" ) &&	 !Q_stristr( line, "[vs20]" ) )
			continue;
		if ( Q_stristr( pShaderName, "_vs30" ) &&
			Q_stristr( line, "[vs" ) &&	 !Q_stristr( line, "[vs30]" ) )
			continue;
		// dimhotepus: Shader model 4, 4.1, 5 support.
		if ( Q_stristr( pShaderName, "_vs40" ) &&
			Q_stristr( line, "[vs" ) &&	 !Q_stristr( line, "[vs40]" ) )
			continue;
		if ( Q_stristr( pShaderName, "_vs41" ) &&
			Q_stristr( line, "[vs" ) &&	 !Q_stristr( line, "[vs41]" ) )
			continue;
		if ( Q_stristr( pShaderName, "_vs50" ) &&
			Q_stristr( line, "[vs" ) &&	 !Q_stristr( line, "[vs50]" ) )
			continue;

		char *pScan = &line[2];
		while( *pScan == ' ' || *pScan == '\t' )
		{
			pScan++;
		}

		bool bDynamic;
		if( Q_strncmp( pScan, "DYNAMIC", 7 ) == 0 )
		{
			bDynamic = true;
			pScan += 7;
		}
		else if( Q_strncmp( pScan, "STATIC", 6 ) == 0 )
		{
			bDynamic = false;
			pScan += 6;
		}
		else
		{
			continue;
		}

		// skip whitespace
		while( *pScan == ' ' || *pScan == '\t' )
		{
			pScan++;
		}

		// check for colon
		if( *pScan != ':' )
		{
			continue;
		}
		pScan++;

		// skip whitespace
		while( *pScan == ' ' || *pScan == '\t' )
		{
			pScan++;
		}

		// check for quote
		if( *pScan != '\"' )
		{
			continue;
		}
		pScan++;

		char *pBeginningOfName = pScan;
		while( 1 )
		{
			if( *pScan == '\0' )
			{
				break;
			}
			if( *pScan == '\"' )
			{
				break;
			}
			pScan++;
		}

		if( *pScan == '\0' )
		{
			continue;
		}

		// must have hit a quote. .done with string.
		// slam a NULL at the end quote of the string so that we have the string at pBeginningOfName.
		*pScan = '\0';
		pScan++;

		// skip whitespace
		while( *pScan == ' ' || *pScan == '\t' )
		{
			pScan++;
		}

		// check for quote
		if( *pScan != '\"' )
		{
			continue;
		}
		pScan++;

		// make sure that we have a number after the quote.
		// dimhotepus: isdigit -> V_isdigit.
		if( !V_isdigit( *pScan ) )
		{
			continue;
		}

		// dimhotepus: isdigit -> V_isdigit.
		while( V_isdigit( *pScan ) )
		{
			begin = begin * 10 + ( *pScan - '0' );
			pScan++;
		}

		if( pScan[0] != '.' || pScan[1] != '.' )
		{
			continue;
		}
		pScan += 2;

		// make sure that we have a number
		// dimhotepus: isdigit -> V_isdigit.
		if( !V_isdigit( *pScan ) )
		{
			continue;
		}
		
		// dimhotepus: isdigit -> V_isdigit.
		while( V_isdigit( *pScan ) )
		{
			end = end * 10 + ( *pScan - '0' );
			pScan++;
		}

		if( pScan[0] != '\"' )
		{
			continue;
		}

		// sweet freaking jesus. .done parsing the line.
//		char buf[1024];
//		V_sprintf_safe( buf, "\"%s\" \"%s\" %d %d\n", bDynamic ? "DYNAMIC" : "STATIC", pBeginningOfName, begin, end );
//		Plat_DebugString( buf );

		Combo_t *pCombo = NULL;
		if( bDynamic )
		{
			pCombo = &combos.m_DynamicCombos[combos.m_DynamicCombos.AddToTail()];
		}
		else
		{
			pCombo = &combos.m_StaticCombos[combos.m_StaticCombos.AddToTail()];
		}

		pCombo->m_ComboName = m_ShaderSymbolTable.AddString( pBeginningOfName );
		pCombo->m_nMin = begin;
		pCombo->m_nMax = end;
	}
	
	return &combos;
}
#endif // DYNAMIC_SHADER_COMPILE

#ifdef DYNAMIC_SHADER_COMPILE
#ifndef DX_TO_GL_ABSTRACTION
//-----------------------------------------------------------------------------
// Used to deal with include files
//-----------------------------------------------------------------------------
class CDxInclude : public ID3DInclude
{
public:
	CDxInclude( const char *pMainFileName );

	STDMETHOD(Open)(THIS_ D3D_INCLUDE_TYPE IncludeType, LPCSTR pFileName, LPCVOID pParentData, LPCVOID* ppData, UINT* pBytes) override;

	STDMETHOD(Close)(THIS_ LPCVOID pData) override;

private:
	char m_pBasePath[MAX_PATH];
};

CDxInclude::CDxInclude( const char *pMainFileName )
{
	V_ExtractFilePath( pMainFileName, m_pBasePath );
}


HRESULT CDxInclude::Open( D3D_INCLUDE_TYPE IncludeType, LPCSTR pFileName, LPCVOID pParentData, LPCVOID * ppData, UINT * pBytes )
{
	char pTemp[MAX_PATH];
	if ( !Q_IsAbsolutePath( pFileName ) && ( IncludeType == D3D_INCLUDE_LOCAL ) )
	{
		V_ComposeFileName( m_pBasePath, pFileName, pTemp );
		pFileName = pTemp;
	}

	CUtlBuffer buf( (intp)0, (intp)0, CUtlBuffer::TEXT_BUFFER );
	if ( !g_pFullFileSystem->ReadFile( pFileName, NULL, buf ) )
		return E_FAIL;

	*pBytes = buf.TellMaxPut();
	void *pMem = malloc( *pBytes );
	memcpy( pMem, buf.Base(), *pBytes );
	*ppData = pMem;

	return S_OK;
}

HRESULT CDxInclude::Close( LPCVOID pData )
{
	void *pMem = const_cast<void*>( pData );
	free( pMem );
	return S_OK;
}
#endif // not DX_TO_GL_ABSTRACTION

static const char *FileNameToShaderProfile( const char *pShaderName, bool bVertexShader )
{
	// Figure out the shader profile
	const char *pShaderProfile = nullptr;
	if( bVertexShader )
	{
		if( Q_stristr( pShaderName, "vs20" ) )
		{
			pShaderProfile = "vs_2_0";
			bVertexShader = true;
		}
		else if( Q_stristr( pShaderName, "vs11" ) )
		{
			pShaderProfile = "vs_1_1";
			bVertexShader = true;
		}
		else if( Q_stristr( pShaderName, "vs14" ) )
		{
			pShaderProfile = "vs_1_1";
			bVertexShader = true;
		}
		else if( Q_stristr( pShaderName, "vs30" ) )
		{
			pShaderProfile = "vs_3_0";
			bVertexShader = true;
		}
		// dimhotepus: Shader Model 4 support.
		else if( Q_stristr( pShaderName, "vs40" ) )
		{
			pShaderProfile = "vs_4_0";
			bVertexShader = true;
		}
		// dimhotepus: Shader Model 4.1 support.
		else if( Q_stristr( pShaderName, "vs41" ) )
		{
			pShaderProfile = "vs_4_1";
			bVertexShader = true;
		}
		// dimhotepus: Shader Model 5.0 support.
		else if( Q_stristr( pShaderName, "vs50" ) )
		{
			pShaderProfile = "vs_5_0";
			bVertexShader = true;
		}
		else
		{
			Error( "Unable to get shader profile for vertex shader %s.\n", pShaderName );
		}
	}
	else
	{
		if( Q_stristr( pShaderName, "ps20b" ) )
		{
			pShaderProfile = "ps_2_b";
		}
		else if( Q_stristr( pShaderName, "ps20" ) )
		{
			pShaderProfile = "ps_2_0";
		}
		else if( Q_stristr( pShaderName, "ps11" ) )
		{
			pShaderProfile = "ps_1_1";
		}
		else if( Q_stristr( pShaderName, "ps14" ) )
		{
			pShaderProfile = "ps_1_4";
		}
		else if( Q_stristr( pShaderName, "ps30" ) )
		{
			pShaderProfile = "ps_3_0";
		}
		// dimhotepus: Shader Model 4 support.
		else if( Q_stristr( pShaderName, "ps40" ) )
		{
			pShaderProfile = "ps_4_0";
		}
		// dimhotepus: Shader Model 4.1 support.
		else if( Q_stristr( pShaderName, "ps41" ) )
		{
			pShaderProfile = "ps_4_1";
		}
		// dimhotepus: Shader Model 5.0 support.
		else if( Q_stristr( pShaderName, "ps50" ) )
		{
			pShaderProfile = "ps_5_0";
		}
		else
		{
			Error( "Unable to get shader profile for pixel shader %s.\n", pShaderName );
		}
	}
	return pShaderProfile;
}
#endif

#ifdef DYNAMIC_SHADER_COMPILE

HardwareShader_t CShaderManager::CompileShader( const char *pShaderName, 
												int nStaticIndex, int nDynamicIndex, bool bVertexShader )
{
	VPROF_BUDGET( "CompileShader", "CompileShader" );

	Assert( m_ShaderNameToCombos.Defined( pShaderName ) );
	if( !m_ShaderNameToCombos.Defined( pShaderName ) )
	{
		return INVALID_HARDWARE_SHADER;
	}

	const ShaderCombos_t &combos = m_ShaderNameToCombos[pShaderName];
#ifndef NDEBUG
	int numStaticCombos = combos.GetNumStaticCombos();
	int numDynamicCombos = combos.GetNumDynamicCombos();
#endif
	Assert( nStaticIndex % numDynamicCombos == 0 );
	Assert( ( nStaticIndex % numDynamicCombos ) >= 0 &&
			( nStaticIndex % numDynamicCombos ) < numStaticCombos );
	Assert( nDynamicIndex >= 0 && nDynamicIndex < numDynamicCombos );

#	ifdef DYNAMIC_SHADER_COMPILE_VERBOSE

	Warning( "Compiling " );
	if ( bVertexShader )
		ConColorMsg( Color( 0, 255, 0, 255 ), "vsh - %s ", pShaderName );
	else
		ConColorMsg( Color( 0, 255, 255, 255 ), "psh - %s ", pShaderName );
	Warning( "\n\tdynamic:" );

#	endif

	CUtlVector<D3D_SHADER_MACRO> macros;
	// plus 1 for null termination, plus 1 for #define SHADER_MODEL_*
	macros.SetCount( combos.m_DynamicCombos.Count() + combos.m_StaticCombos.Count() + 2 );

	int nCombo = nStaticIndex + nDynamicIndex;
	int macroIndex = 0;
	for( auto &combo : combos.m_DynamicCombos )
	{
		const int countForCombo = combo.m_nMax - combo.m_nMin + 1;
		const int val = nCombo % countForCombo + combo.m_nMin;

		nCombo /= countForCombo;
		macros[macroIndex].Name = m_ShaderSymbolTable.String( combo.m_ComboName );

		char buf[16];
		V_to_chars( buf, val );
		CUtlSymbol valSymbol( buf );
		macros[macroIndex].Definition = valSymbol.String();

#	ifdef DYNAMIC_SHADER_COMPILE_VERBOSE
		Warning( " %s=%s", macros[macroIndex].Name, macros[macroIndex].Definition );
#	endif

		macroIndex++;
	}

#	ifdef DYNAMIC_SHADER_COMPILE_VERBOSE
	Warning( "\n\tstatic:" );
#	endif

	for( auto &combo : combos.m_StaticCombos )
	{
		const int countForCombo = combo.m_nMax - combo.m_nMin + 1;
		const int val = nCombo % countForCombo + combo.m_nMin;

		nCombo /= countForCombo;
		macros[macroIndex].Name = m_ShaderSymbolTable.String( combo.m_ComboName );

		char buf[16];
		V_to_chars( buf, val );
		CUtlSymbol valSymbol( buf );
		macros[macroIndex].Definition = valSymbol.String();

#	ifdef DYNAMIC_SHADER_COMPILE_VERBOSE
		Warning( " %s=%s", macros[macroIndex].Name, macros[macroIndex].Definition );
#	endif

		macroIndex++;
	}

#	ifdef DYNAMIC_SHADER_COMPILE_VERBOSE
	Warning( "\n" );
#	endif

	char filename[MAX_PATH];
	V_strcpy_safe( filename, GetShaderSourcePath() );
	V_strcat_safe( filename, "\\" );
	V_strcat_safe( filename, pShaderName );
	V_strcat_safe( filename, ".fxc" );
	
	const char *pShaderProfile = FileNameToShaderProfile( pShaderName, bVertexShader );
	
	// define the shader model (actually profile, but name for backward compat).
	char shaderModelDefineString[1024];
	V_sprintf_safe( shaderModelDefineString, "SHADER_MODEL_%s", pShaderProfile );
	Q_strupr( shaderModelDefineString );

	macros[macroIndex].Name = shaderModelDefineString;
	macros[macroIndex].Definition = "1";

	macroIndex++;

	// NULL terminate.
	macros[macroIndex].Name = NULL;
	macros[macroIndex].Definition = NULL;

	// Instead of erroring out, infinite-loop on shader compilation
	// (i.e. give developers a chance to fix the shader code w/out restarting the game)
#ifdef NDEBUG
	int retriesLeft = 20;
retry_compile:
#endif

	// Try and open the file to see if it exists
	FileHandle_t fp = g_pFullFileSystem->Open( filename, "r" );
	if ( !fp )
	{
		// Maybe this is a specific version [20 & 20b] -> [2x]
		if ( strlen( pShaderName ) >= 3 )
		{
			char *pszEndFilename = filename + strlen( filename );
			if ( V_strieq( pszEndFilename - 6, "30.fxc" ) )
			{
				strcpy( pszEndFilename - 6, "20b.fxc" );
				fp = g_pFullFileSystem->Open( filename, "r" );
				if ( fp == FILESYSTEM_INVALID_HANDLE )
				{
					strcpy( pszEndFilename - 6, "2x.fxc" );
					fp = g_pFullFileSystem->Open( filename, "r" );
				}

				if ( fp == FILESYSTEM_INVALID_HANDLE )
				{
					strcpy( pszEndFilename - 6, "20.fxc" );
					fp = g_pFullFileSystem->Open( filename, "r" );
				}
			}
			else
			{
				if ( V_strieq( pszEndFilename - 6, "20.fxc" ) )
				{
					pszEndFilename[ -5 ] = 'x';
					fp = g_pFullFileSystem->Open( filename, "r" );
				}
				else if ( V_strieq( pszEndFilename - 7, "20b.fxc" ) )
				{
					strcpy( pszEndFilename - 7, "2x.fxc" );
					fp = g_pFullFileSystem->Open( filename, "r" );
				}
				else if ( V_strieq( pszEndFilename - 6, "11.fxc" ) )
				{
					strcpy( pszEndFilename - 6, "xx.fxc" );
					fp = g_pFullFileSystem->Open( filename, "r" );
				}

				if ( fp == FILESYSTEM_INVALID_HANDLE )
				{
					if ( V_strieq( pszEndFilename - 6, "2x.fxc" ) )
					{
						pszEndFilename[ -6 ] = 'x';
						fp = g_pFullFileSystem->Open( filename, "r" );
					}
				}
			}
		}
	}

	if ( fp )
	{
		g_pFullFileSystem->Close( fp );
	}

#ifdef REMOTE_DYNAMIC_SHADER_COMPILE
	// Remotely-compiled shader code
	uint32 *pRemotelyCompiledShader = NULL;
	uint32 nRemotelyCompiledShaderLength = 0;

	if ( m_RemoteShaderCompileSocket == INVALID_SOCKET )
	{
		InitRemoteShaderCompile();
	}

	// In this case, we're going to use a remote service to do our compiling
	if ( m_RemoteShaderCompileSocket != INVALID_SOCKET )
	{
		// Build up command list for remote shader compiler
		char pFixedFilename[MAX_PATH], buf[MAX_PATH];
		V_FixupPathName( pFixedFilename, filename );
		V_FileBase( pFixedFilename, buf ); // Just find base filename
		V_strcat_safe( buf, ".fxc" );
		
		char pSendbuf[40000];
		V_sprintf_safe( pSendbuf, "%s\n", buf );
		V_strcat_safe( pSendbuf, pShaderProfile );
		V_strcat_safe( pSendbuf, "\n" );
		V_sprintf_safe( buf, "%zd\n", macros.Count() );
		V_strcat_safe( pSendbuf, buf );

		for ( auto &m : macros )
		{
			V_sprintf_safe( buf, "%s\n%s\n", m.Name, m.Definition );
			V_strcat_safe( pSendbuf, buf );
		}

		V_strcat_safe( pSendbuf, "" );

		// Send commands to remote shader compiler
		if ( int rc =
				send( m_RemoteShaderCompileSocket, pSendbuf, V_strlen( pSendbuf ), 0 );
			 rc == SOCKET_ERROR )
		{
			Warning( "send(%s) failed: %s\n",
				pSendbuf,
				std::system_category().message(::WSAGetLastError()).c_str() );
			DeinitRemoteShaderCompile();
		}

		if ( m_RemoteShaderCompileSocket != INVALID_SOCKET )
		{
			alignas(uint32) char pRecvbuf[40000];

			// Block here until we get a result back from the server
			int rc = recv( m_RemoteShaderCompileSocket, pRecvbuf, ssize(pRecvbuf), 0 );
			if ( rc == 0 )
			{
				Warning( "Connection closed.\n" );
				DeinitRemoteShaderCompile();
			}
			else if ( rc < 0 )
			{
				Warning( "recv failed: %s\n",
					std::system_category().message(::WSAGetLastError()).c_str() );
				DeinitRemoteShaderCompile();
			}

			if ( m_RemoteShaderCompileSocket != INVALID_SOCKET )
			{
				// Grab the first 32 bits, which tell us what the rest of the data is
				// dimhotepus: Check response size.
				if ( uint32 compile_rc; static_cast<size_t>( rc ) >= sizeof( compile_rc ) )
				{
					memcpy( &compile_rc, pRecvbuf, sizeof( compile_rc ) );

					// If is zero, we have an error, so the rest of the data is a text string from the compiler
					if ( compile_rc == 0u )
					{
						// dimhotepus: Check we received some error string back.
						if ( int error_length = rc - static_cast<int>( sizeof( compile_rc ) ); error_length > 0 )
						{
							// dimhotepus: Ensure error string is C string (has '\0' terminator).
							pRecvbuf[ 
								min( static_cast<int>( sizeof( pRecvbuf ) ),
									 error_length + static_cast<int>( sizeof( compile_rc ) ) ) - 1 ] = '\0';
							Warning( "Remote shader compile error: %s.\n", pRecvbuf + sizeof( compile_rc ) );
						}
						else
						{
							Warning( "Remote shader compile error: expected error string back, got nothing.\n" );
						}
					}
					else // we have an actual binary shader blob coming back
					{
						// dimhotepus: Check size in protocol matches real one.
						if ( compile_rc == rc - static_cast<int>( sizeof( compile_rc ) ) )
						{
							nRemotelyCompiledShaderLength = compile_rc;
							pRemotelyCompiledShader = (uint32 *) ( pRecvbuf + sizeof( compile_rc ) );
						}
						else
						{
							Warning( "Remote shader compile error: expected %u bytes for shader, got %d.\n",
								compile_rc, rc - static_cast<int>( sizeof( compile_rc ) ) );
						}
					}
				}
				else
				{
					Warning( "Remote shader compile error: expected shader compile status (%zu bytes), got %d bytes back.\n", sizeof( compile_rc ), rc );
				}
			}
		}
	} // End using remote compile service
#endif // REMOTE_DYNAMIC_SHADER_COMPILE

#if defined( DYNAMIC_SHADER_COMPILE ) && !defined( REMOTE_DYNAMIC_SHADER_COMPILE )
	bool bShadersNeedFlush = false;
#endif

#if defined( DYNAMIC_SHADER_COMPILE )
	s1::win::com::com_ptr<ID3DBlob> pShader;
	s1::win::com::com_ptr<ID3DBlob> pErrorMessages;

	const bool b30Shader = V_strieq( pShaderProfile, "vs_3_0" ) || V_strieq( pShaderProfile, "ps_3_0" );
	// dimhotepus: Shader model 4, 4.1, 5 support.
	const bool b40Shader = V_strieq( pShaderProfile, "vs_4_0" ) || V_strieq( pShaderProfile, "ps_4_0" );
	const bool b41Shader = V_strieq( pShaderProfile, "vs_4_1" ) || V_strieq( pShaderProfile, "ps_4_1" );
	const bool b50Shader = V_strieq( pShaderProfile, "vs_5_0" ) || V_strieq( pShaderProfile, "ps_5_0" );

	wchar_t wfilename[MAX_PATH];
	V_UTF8ToUnicode( filename, wfilename, sizeof(wfilename) );
	
	HRESULT hr = S_OK;
	if ( b30Shader || b40Shader || b41Shader || b50Shader )
	{
		CDxInclude dxInclude( filename );

		hr = D3DCompileFromFile( wfilename, macros.Base(), &dxInclude,
			"main",	pShaderProfile, 0, 0, &pShader, &pErrorMessages );
	}
	else
	{
		hr = D3DCompileFromFile( wfilename, macros.Base(), NULL,
			"main",	pShaderProfile, 0, 0, &pShader, &pErrorMessages );
	}

#ifdef REMOTE_DYNAMIC_SHADER_COMPILE
	// If we're using the remote compiling service, let's double-check against a local compile
	if ( SUCCEEDED(hr) &&
		 m_RemoteShaderCompileSocket != INVALID_SOCKET &&
		 pRemotelyCompiledShader )
	{
		if ( pShader->GetBufferSize() != nRemotelyCompiledShaderLength ||
				memcmp( pRemotelyCompiledShader, pShader->GetBufferPointer(), pShader->GetBufferSize() ) != 0 )
		{
			Warning( "Remote and local shaders '%S' (profile '%s') don't match!\n",
				wfilename, pShaderProfile );
			return INVALID_HARDWARE_SHADER;
		}
	}
#endif // REMOTE_DYNAMIC_SHADER_COMPILE

	if ( FAILED( hr ) )
	{
		const char *pErrorMessageString = ( const char * )pErrorMessages->GetBufferPointer();

		Plat_DebugString( pErrorMessageString );
		Plat_DebugString( "\n" );

#ifdef NDEBUG
		if ( retriesLeft-- > 0 )
		{
			DevMsg( 0, "Failed dynamic shader '%S' compile. Fix the shader while the debugger is at the breakpoint, then continue\n", wfilename );
			DebuggerBreakIfDebugging();

#if defined( DYNAMIC_SHADER_COMPILE )
			bShadersNeedFlush = true;
#endif

			goto retry_compile;
		}

		Error( "Failed dynamic shader '%S' compile.\n", wfilename );
#else
		Assert( 0 );
#endif  // !NDEBUG

		return INVALID_HARDWARE_SHADER;
	}
	else
#endif // #if defined( DYNAMIC_SHADER_COMPILE ) && !defined( REMOTE_DYNAMIC_SHADER_COMPILE )
		
	{
#if defined( DYNAMIC_SHADER_COMPILE_WRITE_ASSEMBLY )
		// enable to dump the disassembly for shader validation
		char exampleCommandLine[2048];
		V_strcpy_safe( exampleCommandLine, "// Run from stdshaders\n// ..\\..\\dx9sdk\\utilities\\fxc.exe " );
		for( auto &m : macros )
		{
			V_strcat_safe( exampleCommandLine, "/D" );
			V_strcat_safe( exampleCommandLine, m.Name );
			V_strcat_safe( exampleCommandLine, "=" );
			V_strcat_safe( exampleCommandLine, m.Definition );
			V_strcat_safe( exampleCommandLine, " " );
		}

		V_strcat_safe( exampleCommandLine, "/T" );
		V_strcat_safe( exampleCommandLine, pShaderProfile );
		V_strcat_safe( exampleCommandLine, " " );
		V_strcat_safe( exampleCommandLine, filename );
		V_strcat_safe( exampleCommandLine, "\n" );

		s1::win::com::com_ptr<ID3DBlob> d3dblob;

#if defined( REMOTE_DYNAMIC_SHADER_COMPILE )
		hr = D3DDisassemble( pRemotelyCompiledShader, nRemotelyCompiledShaderLength, 0, NULL, &d3dblob );
#elif defined( DYNAMIC_SHADER_COMPILE )
		hr = D3DDisassemble( pShader->GetBufferPointer(), pShader->GetBufferSize(), 0, NULL, &d3dblob );
#endif
		Assert( SUCCEEDED( hr ) );
		CUtlBuffer tempBuffer;
		tempBuffer.SetBufferType( true, false );
		intp exampleCommandLineLength = V_strlen( exampleCommandLine );
		tempBuffer.EnsureCapacity( d3dblob->GetBufferSize() + exampleCommandLineLength );
		memcpy( tempBuffer.Base(), exampleCommandLine, exampleCommandLineLength );
		memcpy( tempBuffer.Base<char>() + exampleCommandLineLength, d3dblob->GetBufferPointer(), d3dblob->GetBufferSize() );
		tempBuffer.SeekPut( CUtlBuffer::SEEK_CURRENT, d3dblob->GetBufferSize() + exampleCommandLineLength );

		char filename_asm[MAX_PATH];
		V_sprintf_safe( filename_asm, "%s_%d_%d.asm", pShaderName, nStaticIndex, nDynamicIndex );
		g_pFullFileSystem->WriteFile( filename_asm, "DEFAULT_WRITE_PATH", tempBuffer );
#endif  // #if defined( DYNAMIC_SHADER_COMPILE_WRITE_ASSEMBLY ) && !defined( REMOTE_DYNAMIC_SHADER_COMPILE )

#if defined( DYNAMIC_SHADER_COMPILE ) && !defined( REMOTE_DYNAMIC_SHADER_COMPILE )
		// We keep up with whether we hit a compile error above.
		// If we did, then we likely need to recompile everything again since we could have changed global code.
		if ( bShadersNeedFlush )
		{
			MatFlushShaders();
		}
#endif

#ifdef REMOTE_DYNAMIC_SHADER_COMPILE
		if ( bVertexShader )
		{
			return CreateD3DVertexShader( ( DWORD * )pRemotelyCompiledShader, nRemotelyCompiledShaderLength, pShaderName );
		}
		else
		{
			return CreateD3DPixelShader( ( DWORD * )pRemotelyCompiledShader, 0, nRemotelyCompiledShaderLength, pShaderName ); // hack hack hack!  need to get centroid info from the source
		}
#else // local compile, not remote
		if ( bVertexShader )
		{
			return CreateD3DVertexShader( ( DWORD * )pShader->GetBufferPointer(), pShader->GetBufferSize(), pShaderName );
		}
		else
		{
			return CreateD3DPixelShader( ( DWORD * )pShader->GetBufferPointer(), 0, pShader->GetBufferSize(), pShaderName ); // hack hack hack!  need to get centroid info from the source
		}
#endif
	}
}
#endif

#ifdef DYNAMIC_SHADER_COMPILE	
bool CShaderManager::LoadAndCreateShaders_Dynamic( ShaderLookup_t &lookup, bool bVertexShader )
{	
	const char *pName = m_ShaderSymbolTable.String( lookup.m_Name );
	const ShaderCombos_t *pCombos = FindOrCreateShaderCombos( pName );
	if ( !pCombos )
	{
		return false;
	}

	int numDynamicCombos = pCombos->GetNumDynamicCombos();
	lookup.m_ShaderStaticCombos.m_pHardwareShaders = new HardwareShader_t[numDynamicCombos];
	lookup.m_ShaderStaticCombos.m_nCount = numDynamicCombos;
	lookup.m_ShaderStaticCombos.m_pCreationData = new ShaderStaticCombos_t::ShaderCreationData_t[numDynamicCombos];

	for( int i = 0; i < numDynamicCombos; i++ )
	{
		lookup.m_ShaderStaticCombos.m_pHardwareShaders[i] = INVALID_HARDWARE_SHADER;
	}
	return true;
}
#endif

// dimhotepus: .vcs layouts are fixed by the shader compiler and copyshaders.pl,
// the loader reads them as is.
static_assert( sizeof( ShaderHeader_t ) == 7 * sizeof( uint32 ), "ShaderHeader_t layout changed." );
static_assert( sizeof( ShaderHeader_t_v4 ) == sizeof( ShaderHeader_t ), "v4 header is read as ShaderHeader_t." );
static_assert( offsetof( ShaderHeader_t, m_nNumStaticCombos ) == offsetof( ShaderHeader_t_v4, m_nDiffReferenceSize ),
	"v4 reference combo size is read through ShaderHeader_t." );
static_assert( sizeof( ShaderDictionaryEntry_t ) == 2 * sizeof( int32 ), "ShaderDictionaryEntry_t layout changed." );
static_assert( sizeof( StaticComboRecord_t ) == 2 * sizeof( uint32 ), "StaticComboRecord_t layout changed." );
static_assert( sizeof( StaticComboAliasRecord_t ) == 2 * sizeof( uint32 ), "StaticComboAliasRecord_t layout changed." );

//-----------------------------------------------------------------------------
// dimhotepus: Reports a corrupt or truncated .vcs file, so problems are seen.
//-----------------------------------------------------------------------------
static void WarnCorruptShaderFile( const char *pFileName, const char *pReason )
{
	AssertMsg( false, "Shader file '%s' is corrupt: %s.\n", pFileName, pReason );
	Warning( "Shader file '%s' is corrupt: %s.\n", pFileName, pReason );
}

//-----------------------------------------------------------------------------
// Open the shader file, optionally gets the header
//-----------------------------------------------------------------------------
FileHandle_t CShaderManager::OpenFileAndLoadHeader( const char *pFileName, ShaderHeader_t *pHeader )
{
	const FileHandle_t fp = g_pFullFileSystem->Open( pFileName, "rb", "GAME" );
	if ( !fp )
	{
		return FILESYSTEM_INVALID_HANDLE;
	}

	if ( pHeader )
	{
		constexpr int kHeaderSize = static_cast<int>( sizeof( ShaderHeader_t ) );

		// read the header 
		// dimhotepus: A short read left a partly garbage header.
		if ( g_pFullFileSystem->Read( pHeader, kHeaderSize, fp ) == kHeaderSize )
		{
			switch ( pHeader->m_nVersion )
			{
				case 4:
					// version with combos done as diffs vs a reference combo
					// vsh/psh or older fxc
					return fp;

				case 5:
				case 6:
					// version with optimal dictionary and compressed combo block
					return fp;

				default:
					Assert( 0 );
					Warning( "Shader %s is the wrong version %d, expecting %d\n", pFileName, pHeader->m_nVersion, SHADER_VCS_VERSION_NUMBER );
					break;
			}
		}
		else
		{
			WarnCorruptShaderFile( pFileName, "header is truncated" );
		}

		// dimhotepus: A failed header must not look valid in the shader file cache:
		// a wrong version stayed there and later lookups used it.
		V_memset( pHeader, 0, sizeof( ShaderHeader_t ) );
		g_pFullFileSystem->Close( fp );
		return FILESYSTEM_INVALID_HANDLE;
	}

	return fp;
}

//---------------------------------------------------------------------------------------------------------
// Writes text files named for looked-up shaders.  Used by GL shader translator to dump code for debugging
//---------------------------------------------------------------------------------------------------------
void CShaderManager::WriteTranslatedFile( ShaderLookup_t *pLookup, int dynamicCombo, char *pFileContents, char *pFileExtension )
{
	const char *pName = m_ShaderSymbolTable.String( pLookup->m_Name );
	intp nNumChars = V_strlen( pFileContents );

	CUtlBuffer tempBuffer;
	tempBuffer.SetBufferType( true, false );
	tempBuffer.EnsureCapacity( nNumChars );
	memcpy( tempBuffer.Base(), pFileContents, nNumChars );
	tempBuffer.SeekPut( CUtlBuffer::SEEK_CURRENT, nNumChars );

	char filename[MAX_PATH];
	V_sprintf_safe( filename, "%s_%d_%d.%s", pName, pLookup->m_nStaticIndex, dynamicCombo, pFileExtension );
	g_pFullFileSystem->WriteFile( filename, "DEFAULT_WRITE_PATH", tempBuffer );
}

//-----------------------------------------------------------------------------
// Disassemble a shader for debugging. Writes .asm files.
//-----------------------------------------------------------------------------
void CShaderManager::DisassembleShader( ShaderLookup_t *pLookup, int dynamicCombo, uint8 *pByteCode, size_t size )
{
#if defined( WRITE_ASSEMBLY )
	const char *pName = m_ShaderSymbolTable.String( pLookup->m_Name );

	s1::win::com::com_ptr<ID3DBlob> d3dblob;
	HRESULT hr = D3DDisassemble( pByteCode, size, 0, NULL, &d3dblob );
	Assert( SUCCEEDED( hr ) );

	CUtlBuffer tempBuffer;
	tempBuffer.SetBufferType( true, false );
	tempBuffer.EnsureCapacity( d3dblob->GetBufferSize() );
	memcpy( tempBuffer.Base(), d3dblob->GetBufferPointer(), d3dblob->GetBufferSize() );
	tempBuffer.SeekPut( CUtlBuffer::SEEK_CURRENT, d3dblob->GetBufferSize() );

	char filename[MAX_PATH];
	V_sprintf_safe( filename, "%s_%d_%d.asm", pName, pLookup->m_nStaticIndex, dynamicCombo );
	g_pFullFileSystem->WriteFile( filename, "DEFAULT_WRITE_PATH", tempBuffer );
#endif
}

//-----------------------------------------------------------------------------
// Create dynamic combos
//-----------------------------------------------------------------------------
bool CShaderManager::CreateDynamicCombos_Ver4( void *pContext, uint8 *pComboBuffer, intp nComboBufferSize )
{
	ShaderLookup_t *const pLookup = static_cast<ShaderLookup_t *>( pContext );

	ShaderFileCache_t *const pFileCache = &m_ShaderFileCache[pLookup->m_hShaderFileCache];
	const ShaderHeader_t *const pHeader = &pFileCache->m_Header;
	const char *const pFileName = m_ShaderSymbolTable.String( pFileCache->m_Filename );

	// dimhotepus: Only needed while the combos are created, freed on every return.
	const std::unique_ptr<ShaderDictionaryEntry_t[]> pComboDictionary( pLookup->m_pComboDictionary );
	pLookup->m_pComboDictionary = NULL;

	// dimhotepus: The combo data must be inside the read buffer.
	if ( pLookup->m_nDataOffset < 0 || pLookup->m_nDataOffset > nComboBufferSize )
	{
		WarnCorruptShaderFile( pFileName, "combo data is outside of the read buffer" );
		return false;
	}

	uint8 *const pComboData = pComboBuffer + pLookup->m_nDataOffset;
	const int64 nComboDataSize = nComboBufferSize - pLookup->m_nDataOffset;

	const uint32 nReferenceComboSizeForDiffs = reinterpret_cast<const ShaderHeader_t_v4 *>( pHeader )->m_nDiffReferenceSize;

	// reference combo is *always* the largest combo, so safe worst case size for uncompression buffer
	const uint8 *const pReferenceShader = nReferenceComboSizeForDiffs ? pFileCache->m_ReferenceCombo.Base<uint8>() : NULL;
	// dimhotepus: Heap, not stack: the size comes from the file (stack overflow).
	const std::unique_ptr<uint8[]> pDiffOutputBuffer( nReferenceComboSizeForDiffs ? new uint8[nReferenceComboSizeForDiffs] : NULL );

	// build this shader's dynamic combos
	bool bOK = true;
	int nStartingOffset = 0;
	for ( int i = 0; i < pHeader->m_nDynamicCombos; i++ )
	{
		const ShaderDictionaryEntry_t &shaderEntry = pComboDictionary[i];

		if ( shaderEntry.m_Offset == -1 )
		{
			// skipped
			continue;
		}

		if ( !nStartingOffset )
		{
			nStartingOffset = shaderEntry.m_Offset;
		}

		if ( shaderEntry.m_Size <= 0 )
		{
			// skipped
			continue;
		}

		// dimhotepus: Offsets better be sequentially ascending and inside the read
		// data: were used unchecked.
		const int64 nByteCodeOffset = static_cast<int64>( shaderEntry.m_Offset ) - nStartingOffset;
		if ( nByteCodeOffset < 0 || nByteCodeOffset > nComboDataSize - shaderEntry.m_Size )
		{
			WarnCorruptShaderFile( pFileName, "dynamic combo is outside of the combo data" );
			bOK = false;
			break;
		}

		// get the right byte code from the monolithic buffer
		uint8 *pByteCode = pComboData + static_cast<intp>( nByteCodeOffset );
		intp nByteCodeSize = shaderEntry.m_Size;

		if ( pReferenceShader )
		{
			// use the differencing algorithm to recover the full shader.
			// dimhotepus: It checks the diff against the reference and output sizes
			// and reports an invalid diff with -1, which was used as the size.
			intp nOriginalSize;
			ApplyDiffs( 
				pReferenceShader, 
				pByteCode,
				nReferenceComboSizeForDiffs,
				nByteCodeSize,
				nOriginalSize,
				pDiffOutputBuffer.get(),
				nReferenceComboSizeForDiffs );
			if ( nOriginalSize < 0 )
			{
				WarnCorruptShaderFile( pFileName, "dynamic combo diff is invalid" );
				bOK = false;
				break;
			}

			pByteCode = pDiffOutputBuffer.get();
			nByteCodeSize = nOriginalSize;
		}

#if defined( WRITE_ASSEMBLY )
		DisassembleShader( pLookup, i, pByteCode, nByteCodeSize );
#endif
		HardwareShader_t hardwareShader = INVALID_HARDWARE_SHADER;

		if ( m_bCreateShadersOnDemand )
		{
			auto &shaderCreationData = pLookup->m_ShaderStaticCombos.m_pCreationData[i];

			// cache the code off for later
			shaderCreationData.ByteCode.SetSize( nByteCodeSize );

			V_memcpy( shaderCreationData.ByteCode.Base(), pByteCode, nByteCodeSize );

			shaderCreationData.iCentroidMask = pFileCache->m_bVertexShader ? 0 : pHeader->m_nCentroidMask;
		}
		else
		{
			const char *const pShaderName = m_ShaderSymbolTable.String( pLookup->m_Name );
			if ( pFileCache->m_bVertexShader )
			{
				hardwareShader = CreateD3DVertexShader( reinterpret_cast< DWORD *>( pByteCode ), nByteCodeSize, pShaderName );
			}
			else
			{
				hardwareShader = CreateD3DPixelShader( reinterpret_cast< DWORD *>( pByteCode ), pHeader->m_nCentroidMask, nByteCodeSize, pShaderName );
			}

			if ( hardwareShader == INVALID_HARDWARE_SHADER )
			{
				Assert( 0 );
				bOK = false;
				break;
			}
		}
		pLookup->m_ShaderStaticCombos.m_pHardwareShaders[i] = hardwareShader;
	}

	return bOK;
}

//-----------------------------------------------------------------------------
// dimhotepus: .vcs v5+ combo blocks: the top 2 bits of a block size are its
// compression. Named instead of magic numbers.
//-----------------------------------------------------------------------------
constexpr uint32 kComboBlockTypeMask = 0xc0000000U;
constexpr uint32 kComboBlockSizeMask = ~kComboBlockTypeMask;
constexpr uint32 kBzip2ComboBlock = 0;
constexpr uint32 kLzmaComboBlock = 0x40000000U;
constexpr uint32 kUncompressedComboBlock = 0x80000000U;
constexpr uint32 kEndOfComboBlocks = std::numeric_limits<uint32>::max();

static_assert( MAX_SHADER_UNPACKED_BLOCK_SIZE <= kComboBlockSizeMask, "Unpacked block size must fit the block size bits." );
static_assert( ( ( kLzmaComboBlock | kUncompressedComboBlock ) & kComboBlockSizeMask ) == 0, "Block types must only use the type bits." );
static_assert( sizeof( lzma_header_t ) == 17, "lzma_header_t layout changed." );

//-----------------------------------------------------------------------------
// dimhotepus: Reads an unaligned uint32 if it fits before pEnd: read past the
// buffer.
//-----------------------------------------------------------------------------
[[nodiscard]] static bool NextULONG( uint8 * &pData, const uint8 *pEnd, uint32 &nValue )
{
	constexpr intp kValueSize = static_cast<intp>( sizeof( uint32 ) );

	if ( pEnd - pData >= kValueSize )
	{
		// handle unaligned read
		memcpy( &nValue, pData, sizeof( nValue ) );
		pData += sizeof( nValue );
		return true;
	}

	return false;
}

//-----------------------------------------------------------------------------
// dimhotepus: Unpacks one combo block into pUnpacked, which holds
// MAX_SHADER_UNPACKED_BLOCK_SIZE bytes, checking every size: uncompressed blocks
// overflowed it, and failures were parsed anyway. The caller checked that
// nPackedSize bytes at pPacked are in the read buffer.
//-----------------------------------------------------------------------------
[[nodiscard]] static bool UnpackComboBlock( uint32 nBlockType, uint8 *pPacked, uint32 nPackedSize,
	uint8 *pUnpacked, uint32 &nUnpackedSize, const char *pFileName )
{
	constexpr uint32 kMaxUnpackedSize = MAX_SHADER_UNPACKED_BLOCK_SIZE;
	constexpr uint32 kLzmaHeaderSize = sizeof( lzma_header_t );
	// dimhotepus: BZ_OK, bzlib.h is only included with USE_ACTUAL_DX.
	constexpr int kBzipOk = 0;

	switch ( nBlockType )
	{
		case kBzip2ComboBlock:
		{
			// uncompress
			unsigned int nOutsize = kMaxUnpackedSize;
			const int nRslt = BZ2_bzBuffToBuffDecompress( 
				reinterpret_cast<char *>( pUnpacked ),
				&nOutsize,
				reinterpret_cast<char *>( pPacked ),
				nPackedSize, 1, 0 );
			if ( nRslt == kBzipOk )
			{
				// how much data there is
				nUnpackedSize = nOutsize;
				return true;
			}

			// errors are negative for bzip.  dimhotepus: Stop, the buffer was parsed
			// anyway.
			AssertMsg( false, "BZIP Error (%d) decompressing shader file '%s'.\n", nRslt, pFileName );
			Warning( "BZIP Error (%d) decompressing shader file '%s'.\n", nRslt, pFileName );
			return false;
		}

		case kUncompressedComboBlock:
		{
			// dimhotepus: Was copied without a size check.
			if ( nPackedSize <= kMaxUnpackedSize )
			{
				// not compressed, as is
				memcpy( pUnpacked, pPacked, nPackedSize );
				nUnpackedSize = nPackedSize;
				return true;
			}

			WarnCorruptShaderFile( pFileName, "uncompressed combo block is too large" );
			return false;
		}

		case kLzmaComboBlock:
		{
			// dimhotepus: Header and sizes checked: a corrupt one read past the block,
			// and a failure (0 bytes) skipped its combos silently.
			if ( nPackedSize >= kLzmaHeaderSize )
			{
				lzma_header_t header;
				// handle unaligned read
				memcpy( &header, pPacked, sizeof( header ) );
				if ( header.id == static_cast<unsigned int>( LZMA_ID ) &&
					header.actualSize <= kMaxUnpackedSize &&
					header.lzmaSize <= nPackedSize - kLzmaHeaderSize )
				{
					// dimhotepus: Add out size to prevent overflows.
					const size_t nOutsize = CLZMA::Uncompress( pPacked, pUnpacked, kMaxUnpackedSize );
					if ( nOutsize && nOutsize <= kMaxUnpackedSize )
					{
						// how much data there is
						nUnpackedSize = static_cast<uint32>( nOutsize );
						return true;
					}

					WarnCorruptShaderFile( pFileName, "LZMA combo block failed to decompress" );
					return false;
				}
			}

			WarnCorruptShaderFile( pFileName, "LZMA combo block header is invalid" );
			return false;
		}

		default:
		{
			// dimhotepus: Detailed assert and error when compression type is unknown.
			AssertMsg( false, "Unrecognized shader %s compression type %u = file corrupt?\n", pFileName, nBlockType );
			// dimhotepus: Error -> Warning.
			Warning( "Unrecognized shader %s compression type %u = file corrupt?\n", pFileName, nBlockType );
			return false;
		}
	}
}

bool CShaderManager::CreateDynamicCombos_Ver5( void *pContext, uint8 *pComboBuffer, intp nComboBufferSize, char *debugLabel )
{
	ShaderLookup_t *const pLookup = static_cast<ShaderLookup_t *>( pContext );
	ShaderFileCache_t *const pFileCache = &m_ShaderFileCache[pLookup->m_hShaderFileCache];
	const char *const pFileName = m_ShaderSymbolTable.String( pFileCache->m_Filename );

	// dimhotepus: The combo data must be inside the read buffer.
	if ( pLookup->m_nDataOffset < 0 || pLookup->m_nDataOffset > nComboBufferSize )
	{
		WarnCorruptShaderFile( pFileName, "combo data is outside of the read buffer" );
		return false;
	}

	uint8 *pCompressedShaders = pComboBuffer + pLookup->m_nDataOffset;
	const uint8 *const pCompressedEnd = pComboBuffer + nComboBufferSize;
	// dimhotepus: Read once, not per record. LoadAndCreateShaders rejects
	// negative static indices.
	const uint32 nStaticIndex = static_cast<uint32>( pLookup->m_nStaticIndex );
	const uint32 nDynamicCombos = static_cast<uint32>( pLookup->m_ShaderStaticCombos.m_nCount );

	const std::unique_ptr<uint8[]> pUnpackBuffer = std::make_unique<uint8[]>(MAX_SHADER_UNPACKED_BLOCK_SIZE);

	char *debugLabelPtr = debugLabel;	// can be moved to point at something else if need be
	
	// now, loop through all blocks
	bool bOK = true;
	while ( bOK )
	{
		uint32 nBlockSize;
		// dimhotepus: No end marker read past the buffer.
		if ( !NextULONG( pCompressedShaders, pCompressedEnd, nBlockSize ) )
		{
			WarnCorruptShaderFile( pFileName, "combo block list has no end marker" );
			bOK = false;
			break;
		}

		if ( nBlockSize == kEndOfComboBlocks )
		{
			// any more blocks?
			break;
		}

		// dimhotepus: bzip2 sizes have no type bits, so masking keeps them as is. A
		// block past the read data was read anyway.
		const uint32 nPackedSize = nBlockSize & kComboBlockSizeMask;
		if ( static_cast<uint64>( nPackedSize ) > static_cast<uint64>( pCompressedEnd - pCompressedShaders ) )
		{
			WarnCorruptShaderFile( pFileName, "combo block is past the end of the combo data" );
			bOK = false;
			break;
		}

		uint32 nUnpackedSize = 0;
		bOK = UnpackComboBlock( nBlockSize & kComboBlockTypeMask, pCompressedShaders, nPackedSize,
			pUnpackBuffer.get(), nUnpackedSize, pFileName );
		pCompressedShaders += nPackedSize;
		
		uint8 *pReadPtr = pUnpackBuffer.get();
		const uint8 *const pUnpackEnd = pReadPtr + nUnpackedSize;
		while ( bOK && pReadPtr < pUnpackEnd )
		{
			// dimhotepus: Records and shaders were read past the unpacked block.
			uint32 nCombo_ID, nShaderSize;
			if ( !NextULONG( pReadPtr, pUnpackEnd, nCombo_ID ) ||
				!NextULONG( pReadPtr, pUnpackEnd, nShaderSize ) ||
				nShaderSize > static_cast<uint32>( pUnpackEnd - pReadPtr ) )
			{
				WarnCorruptShaderFile( pFileName, "combo record is truncated" );
				bOK = false;
				break;
			}

			uint32 nIndex = nCombo_ID;
			if ( nIndex >= nStaticIndex )
				nIndex -= nStaticIndex;			// ver5 stores combos as full combo, ver6 as dynamic combo # only
			// dimhotepus: Ids from the file were written out of bounds.
			if ( nIndex >= nDynamicCombos )
			{
				WarnCorruptShaderFile( pFileName, "combo id is out of range" );
				bOK = false;
				break;
			}
			const int iIndex = static_cast<int>( nIndex );
			if ( pLookup->m_ShaderStaticCombos.m_pHardwareShaders[iIndex] != INVALID_HARDWARE_SHADER )
			{
				// dimhotepus: Would leak the shader created for it before.
				WarnCorruptShaderFile( pFileName, "combo id is repeated" );
				bOK = false;
				break;
			}
			
#if defined( WRITE_ASSEMBLY )
			// dimhotepus: nShaderSize: the block size read past the shader.
			DisassembleShader( pLookup, nCombo_ID, pReadPtr, nShaderSize );
#endif
			HardwareShader_t hardwareShader = INVALID_HARDWARE_SHADER;

			if ( m_bCreateShadersOnDemand )
			{
				auto &shaderCreationData = pLookup->m_ShaderStaticCombos.m_pCreationData[iIndex];

				// cache the code off for later
				shaderCreationData.ByteCode.SetSize( nShaderSize );

				V_memcpy( shaderCreationData.ByteCode.Base(), pReadPtr, nShaderSize );

				shaderCreationData.iCentroidMask = pFileCache->m_bVertexShader ? 0 : pFileCache->m_Header.m_nCentroidMask;
			}
			else
			{
				const char *const pShaderName = m_ShaderSymbolTable.String( pLookup->m_Name );

				if ( pFileCache->m_bVertexShader )
				{
#ifdef DX_TO_GL_ABSTRACTION
					// munge the debug label a bit to aid in decoding... catenate the iIndex on the end
					char temp[1024];
					V_sprintf_safe(temp, "%s vs-combo %d", (debugLabel)?debugLabel:"none", iIndex );
					debugLabelPtr = temp;
#endif
					// pass binary code to d3d interface, on GL it will invoke the translator back to asm
					hardwareShader = CreateD3DVertexShader( reinterpret_cast< DWORD *>( pReadPtr ), nShaderSize, pShaderName, debugLabelPtr );
				}
				else
				{
#ifdef DX_TO_GL_ABSTRACTION
					// munge the debug label a bit to aid in decoding... catenate the iIndex on the end
					char temp[1024];
					V_sprintf_safe(temp, "%s ps-combo %d", (debugLabel)?debugLabel:"", iIndex );
					debugLabelPtr = temp;
#endif

					// pass binary code to d3d interface, on GL it will invoke the translator back to asm
					hardwareShader = CreateD3DPixelShader( reinterpret_cast< DWORD *>( pReadPtr ), pFileCache->m_Header.m_nCentroidMask, nShaderSize, pShaderName, debugLabelPtr );
				}
				if ( hardwareShader == INVALID_HARDWARE_SHADER )
				{
					Warning( "failed to create shader\n" );
					Assert( 0 );
					bOK = false;
					break;
				}
			}
			pLookup->m_ShaderStaticCombos.m_pHardwareShaders[iIndex] = hardwareShader;
			pReadPtr += nShaderSize;
		}
	}

	return bOK;
}

//-----------------------------------------------------------------------------
// Static method, called by thread, don't call anything non-threadsafe from handler!!!
//-----------------------------------------------------------------------------
void CShaderManager::QueuedLoaderCallback( void *pContext, void *pContext2, const void *pData, int nSize, LoaderError_t loaderError )
{
	ShaderLookup_t* pLookup = (ShaderLookup_t *)pContext;

	// dimhotepus: nSize bounds the combo data reads.
	bool bOK = ( loaderError == LOADERERROR_NONE );
	if ( bOK )
	{
		if ( pContext2 )
		{
			// presence denotes diff version
			bOK = s_ShaderManager.CreateDynamicCombos_Ver4( pContext, (uint8 *)pData, nSize );
		}
		else
		{
			bOK = s_ShaderManager.CreateDynamicCombos_Ver5( pContext, (uint8 *)pData, nSize );
		}
	}
	if ( !bOK )
	{
		pLookup->m_Flags |= SHADER_FAILED_LOAD;
	}
}

//-----------------------------------------------------------------------------
// dimhotepus: Reads the parts of a .vcs file which all its static combos share:
// the v4 reference combo, the v5+ static combo dictionary and the v6 alias
// records. Counts and sizes from the file are checked against the bytes left in
// it, so a corrupt file can't cause huge allocations or short reads.
//-----------------------------------------------------------------------------
[[nodiscard]] static bool ReadShaderFileInfo( ShaderFileCache_t &fileCache, FileHandle_t hFile, int64 nFileSize, const char *pFileName )
{
	const ShaderHeader_t &header = fileCache.m_Header;

	if ( header.m_nDynamicCombos <= 0 )
	{
		WarnCorruptShaderFile( pFileName, "dynamic combo count is not positive" );
		return false;
	}

	// The file position is right after the header.
	int64 nBytesLeft = nFileSize - static_cast<int64>( sizeof( ShaderHeader_t ) );

	if ( fileCache.IsOldVersion() )
	{
		const int64 nReferenceComboSize = reinterpret_cast<const ShaderHeader_t_v4 &>( header ).m_nDiffReferenceSize;
		// Each static combo later reads m_nDynamicCombos entries of the
		// dictionary which follows the reference combo.
		const int64 nComboDictionarySize = header.m_nDynamicCombos * static_cast<int64>( sizeof( ShaderDictionaryEntry_t ) );
		if ( nReferenceComboSize + nComboDictionarySize > nBytesLeft )
		{
			WarnCorruptShaderFile( pFileName, "reference combo or combo dictionary is truncated" );
			return false;
		}

		if ( nReferenceComboSize )
		{
			// cache the reference combo
			fileCache.m_ReferenceCombo.EnsureCapacity( static_cast<intp>( nReferenceComboSize ) );
			if ( g_pFullFileSystem->Read( fileCache.m_ReferenceCombo.Base(), static_cast<int>( nReferenceComboSize ), hFile ) != nReferenceComboSize )
			{
				WarnCorruptShaderFile( pFileName, "reference combo is truncated" );
				return false;
			}
		}

		return true;
	}

	// cache the dictionary, it ends with a sentinel record
	const int64 nStaticComboRecordsSize = header.m_nNumStaticCombos * static_cast<int64>( sizeof( StaticComboRecord_t ) );
	if ( nStaticComboRecordsSize > nBytesLeft )
	{
		WarnCorruptShaderFile( pFileName, "static combo dictionary is truncated" );
		return false;
	}

	fileCache.m_StaticComboRecords.EnsureCount( header.m_nNumStaticCombos );
	if ( nStaticComboRecordsSize &&
		g_pFullFileSystem->Read( fileCache.m_StaticComboRecords.Base(), static_cast<int>( nStaticComboRecordsSize ), hFile ) != nStaticComboRecordsSize )
	{
		WarnCorruptShaderFile( pFileName, "static combo dictionary is truncated" );
		return false;
	}
	nBytesLeft -= nStaticComboRecordsSize;

	if ( fileCache.IsVersion6() )
	{
		// read static combo alias records
		int32 nNumDups = 0;
		constexpr int kNumDupsSize = static_cast<int>( sizeof( nNumDups ) );
		if ( g_pFullFileSystem->Read( nNumDups, hFile ) != kNumDupsSize ||
			nNumDups < 0 ||
			nNumDups * static_cast<int64>( sizeof( StaticComboAliasRecord_t ) ) > nBytesLeft - kNumDupsSize )
		{
			WarnCorruptShaderFile( pFileName, "static combo alias records are truncated" );
			return false;
		}

		if ( nNumDups )
		{
			const int nDupRecordsSize = nNumDups * static_cast<int>( sizeof( StaticComboAliasRecord_t ) );
			fileCache.m_StaticComboDupRecords.EnsureCount( nNumDups );
			if ( g_pFullFileSystem->Read( fileCache.m_StaticComboDupRecords.Base(), nDupRecordsSize, hFile ) != nDupRecordsSize )
			{
				WarnCorruptShaderFile( pFileName, "static combo alias records are truncated" );
				return false;
			}
		}
	}

	return true;
}

//-----------------------------------------------------------------------------
// Loads all shaders
//-----------------------------------------------------------------------------
bool CShaderManager::LoadAndCreateShaders( ShaderLookup_t &lookup, bool bVertexShader, char *debugLabel )
{
	const char *const pName = m_ShaderSymbolTable.String( lookup.m_Name );

	// dimhotepus: Used as a dictionary / combo id offset unchecked.
	if ( lookup.m_nStaticIndex < 0 )
	{
		lookup.m_Flags |= SHADER_FAILED_LOAD;
		AssertMsg( false, "Shader '%s' static combo index %d is negative.\n", pName, lookup.m_nStaticIndex );
		Warning( "Shader '%s' static combo index %d is negative.\n", pName, lookup.m_nStaticIndex );
		return false;
	}

	// find it in the cache
	// a cache hit prevents costly i/o for static components, i.e. header, ref combo, etc.
	ShaderFileCache_t fileCacheLookup;
	fileCacheLookup.m_Name = lookup.m_Name;
	fileCacheLookup.m_bVertexShader = bVertexShader;
	intp fileCacheIndex = m_ShaderFileCache.Find( fileCacheLookup );
	if ( fileCacheIndex == m_ShaderFileCache.InvalidIndex() )
	{
		// not found, create a new entry
		fileCacheIndex = m_ShaderFileCache.AddToTail();
	}

	lookup.m_hShaderFileCache = fileCacheIndex;

	// fetch from cache
	ShaderFileCache_t &pFileCache = m_ShaderFileCache[fileCacheIndex];
	ShaderHeader_t &pHeader = pFileCache.m_Header;

	// dimhotepus: Header, reference combo and dictionaries are read once per file,
	// and checked when they are.
	const bool bFileCached = pFileCache.IsValid();

	FileHandle_t hFile = FILESYSTEM_INVALID_HANDLE;
	if ( bFileCached )
	{
		const char *shaderFileName = m_ShaderSymbolTable.String( pFileCache.m_Filename );
		// using cached header, just open file, no read of header needed
		hFile = OpenFileAndLoadHeader( shaderFileName, NULL );
		if ( !hFile )
		{
			// shouldn't happen.  dimhotepus: Mark it failed, a later lookup used its
			// empty combo array.
			lookup.m_Flags |= SHADER_FAILED_LOAD;
			AssertMsg( false, "Couldn't load shader '%s'.\n", shaderFileName );
			return false;
		}
	}
	else
	{
		V_memset( &pHeader, 0, sizeof( ShaderHeader_t ) );

		// try the vsh/psh dir first
		char filename[MAX_PATH];
		V_sprintf_safe( filename, "shaders\\%s\\%s" SHADER_FNAME_EXTENSION, bVertexShader ? "vsh" : "psh", pName );
		hFile = OpenFileAndLoadHeader( filename, &pHeader );
		if ( !hFile )
		{
#ifdef DYNAMIC_SHADER_COMPILE
			// Dynamically compile if it's HLSL.
			return LoadAndCreateShaders_Dynamic( lookup, bVertexShader );
#else
			// next, try the fxc dir
			V_sprintf_safe( filename, "shaders\\fxc\\%s" SHADER_FNAME_EXTENSION, pName );
			hFile = OpenFileAndLoadHeader( filename, &pHeader );
			if ( !hFile )
			{
				lookup.m_Flags |= SHADER_FAILED_LOAD;
				Warning( "Couldn't load %s shader %s.\n", bVertexShader ? "vertex" : "pixel", pName );
				return false;
			}
#endif
		}

		lookup.m_Flags = pHeader.m_nFlags;

		pFileCache.m_Name = lookup.m_Name;
		pFileCache.m_Filename = m_ShaderSymbolTable.AddString( filename );
		pFileCache.m_bVertexShader = bVertexShader;
	}

	// dimhotepus: Before the file info is read, so its failures close the file.
	RunCodeAtScopeExit(g_pFullFileSystem->Close( hFile ));

	const char *const pFileName = m_ShaderSymbolTable.String( pFileCache.m_Filename );

	// dimhotepus: Sizes from the file are checked against it. File offsets and
	// read sizes are ints, so larger files read as truncated.
	constexpr unsigned kMaxFileSize = static_cast<unsigned>( std::numeric_limits<int>::max() );
	const unsigned nRealFileSize = g_pFullFileSystem->Size( hFile );
	const int64 nFileSize = nRealFileSize < kMaxFileSize ? nRealFileSize : kMaxFileSize;

	if ( !bFileCached && !ReadShaderFileInfo( pFileCache, hFile, nFileSize, pFileName ) )
	{
		// dimhotepus: Other static combos of this file must not use a partly read
		// entry.
		pFileCache.Invalidate();
		lookup.m_Flags |= SHADER_FAILED_LOAD;
		return false;
	}

	// FIXME: should make lookup and ShaderStaticCombos_t are pool allocated.
	lookup.m_ShaderStaticCombos.m_nCount = pHeader.m_nDynamicCombos;
	lookup.m_ShaderStaticCombos.m_pHardwareShaders = new HardwareShader_t[pHeader.m_nDynamicCombos];
	if ( m_bCreateShadersOnDemand )
	{
		lookup.m_ShaderStaticCombos.m_pCreationData =
			new ShaderStaticCombos_t::ShaderCreationData_t[pHeader.m_nDynamicCombos];
	}
	for ( int i = 0; i < pHeader.m_nDynamicCombos; i++ )
	{
		lookup.m_ShaderStaticCombos.m_pHardwareShaders[i] = INVALID_HARDWARE_SHADER;
	}

	int nStartingOffset = 0;
	int nEndingOffset = 0;
	// dimhotepus: Diff version only, CreateDynamicCombos_Ver4 takes it over. Freed
	// on every return here (leaked when all combos were skipped).
	std::unique_ptr<ShaderDictionaryEntry_t[]> pComboDictionary;

	if ( pFileCache.IsOldVersion() )
	{
		constexpr int64 kDictionaryEntrySize = sizeof( ShaderDictionaryEntry_t );
		const int64 nDictionaryOffset = static_cast<int64>( sizeof( ShaderHeader_t ) ) + ((ShaderHeader_t_v4 &)pHeader).m_nDiffReferenceSize;
		const int64 nComboDictionaryOffset = nDictionaryOffset + lookup.m_nStaticIndex * kDictionaryEntrySize;
		const int64 nComboDictionarySize = pHeader.m_nDynamicCombos * kDictionaryEntrySize;

		// read in shader's dynamic combos directory.  dimhotepus: Must be inside the
		// file and read in full.
		pComboDictionary.reset( new ShaderDictionaryEntry_t[pHeader.m_nDynamicCombos] );
		bool bComboDictionaryRead = false;
		if ( nComboDictionaryOffset + nComboDictionarySize <= nFileSize )
		{
			g_pFullFileSystem->Seek( hFile, static_cast<int>( nComboDictionaryOffset ), FILESYSTEM_SEEK_HEAD );
			bComboDictionaryRead = g_pFullFileSystem->Read( pComboDictionary.get(), static_cast<int>( nComboDictionarySize ), hFile ) == nComboDictionarySize;
		}

		if ( !bComboDictionaryRead )
		{
			lookup.m_Flags |= SHADER_FAILED_LOAD;
			WarnCorruptShaderFile( pFileName, "static combo is outside of the combo dictionary" );
			return false;
		}

		// want single read of all this shader's dynamic combos into a target buffer
		// shaders are written sequentially, determine starting offset and length
		int64 nComboDataEnd = 0;
		for ( int i = 0; i < pHeader.m_nDynamicCombos; i++ )
		{
			const ShaderDictionaryEntry_t &comboEntry = pComboDictionary[i];
			if ( comboEntry.m_Offset == -1 )
			{
				// skipped
				continue;
			}

			// ensure offsets are in fact sequentially ascending.  dimhotepus: Was only
			// asserted.
			if ( comboEntry.m_Offset < nStartingOffset || comboEntry.m_Size < 0 )
			{
				lookup.m_Flags |= SHADER_FAILED_LOAD;
				WarnCorruptShaderFile( pFileName, "dynamic combo offsets or sizes are invalid" );
				return false;
			}

			if ( !nStartingOffset )
			{
				nStartingOffset = comboEntry.m_Offset;
			}

			// dimhotepus: The largest end, not the last one, bounds the read.
			const int64 nComboEnd = static_cast<int64>( comboEntry.m_Offset ) + comboEntry.m_Size;
			if ( nComboEnd > nComboDataEnd )
			{
				nComboDataEnd = nComboEnd;
			}
		}
		if ( !nStartingOffset )
		{
			Warning( "Shader '%s' - All dynamic combos skipped. This is bad!\n", pFileName );
			return false;
		}

		// dimhotepus: The combo data must be inside the file.
		if ( nComboDataEnd > nFileSize )
		{
			lookup.m_Flags |= SHADER_FAILED_LOAD;
			WarnCorruptShaderFile( pFileName, "dynamic combo data is outside of the file" );
			return false;
		}

		nEndingOffset = static_cast<int>( nComboDataEnd );
	}
	else
	{
		const intp nStaticComboIdx = pFileCache.FindCombo( lookup.m_nStaticIndex / pFileCache.m_Header.m_nDynamicCombos );
		if ( nStaticComboIdx == -1 )
		{
			lookup.m_Flags |= SHADER_FAILED_LOAD;
			Warning( "Shader '%s' - Couldn't load combo %d of shader (dyn=%d).\n",
				pFileName, lookup.m_nStaticIndex, pFileCache.m_Header.m_nDynamicCombos );
			return false;
		}

		// dimhotepus: The next record, which can be the sentinel, ends this combo's
		// data: was read past the dictionary, offsets were not checked.
		bool bComboDataValid = false;
		if ( nStaticComboIdx + 1 < pFileCache.m_StaticComboRecords.Count() )
		{
			const uint32 nComboDataStart = pFileCache.m_StaticComboRecords[nStaticComboIdx].m_nFileOffset;
			const uint32 nComboDataEnd = pFileCache.m_StaticComboRecords[nStaticComboIdx+1].m_nFileOffset;
			if ( nComboDataStart < nComboDataEnd && nComboDataEnd <= nFileSize )
			{
				nStartingOffset = static_cast<int>( nComboDataStart );
				nEndingOffset = static_cast<int>( nComboDataEnd );
				bComboDataValid = true;
			}
		}

		if ( !bComboDataValid )
		{
			lookup.m_Flags |= SHADER_FAILED_LOAD;
			WarnCorruptShaderFile( pFileName, "static combo data is outside of the file" );
			return false;
		}
	}

	// align offsets for unbuffered optimal i/o - fastest i/o possible
	unsigned nOffsetAlign, nSizeAlign, nBufferAlign;
	g_pFullFileSystem->GetOptimalIOConstraints( hFile, &nOffsetAlign, &nSizeAlign, &nBufferAlign );
	const unsigned nAlignedOffset = AlignValue( ( nStartingOffset - nOffsetAlign ) + 1, nOffsetAlign );
	const unsigned nAlignedBytesToRead = AlignValue( nEndingOffset - nAlignedOffset, nSizeAlign );

	// used for adjusting provided buffer to actual data
	lookup.m_nDataOffset = nStartingOffset - nAlignedOffset;
	// dimhotepus: Read buffer bytes up to the end of this static combo's data,
	// bounds the parsers.
	const intp nComboBufferSize = static_cast<intp>( lookup.m_nDataOffset ) + ( nEndingOffset - nStartingOffset );

	bool bOK = false;
	{
		// single optimal read of all dynamic combos into monolithic buffer
		uint8 *const pOptimalBuffer = static_cast<uint8 *>(
			g_pFullFileSystem->AllocOptimalReadBuffer( hFile, nAlignedBytesToRead, nAlignedOffset ) );
		// dimhotepus: The buffer may not be allocated.
		RunCodeAtScopeExit( if ( pOptimalBuffer ) g_pFullFileSystem->FreeOptimalReadBuffer( pOptimalBuffer ) );

		// dimhotepus: A short read left garbage to parse.
		int nBytesRead = 0;
		if ( pOptimalBuffer )
		{
			g_pFullFileSystem->Seek( hFile, nAlignedOffset, FILESYSTEM_SEEK_HEAD );
			nBytesRead = g_pFullFileSystem->Read( pOptimalBuffer, nAlignedBytesToRead, hFile );
		}

		if ( nBytesRead >= nComboBufferSize )
		{
			if ( pFileCache.IsOldVersion() )
			{
				// dimhotepus: Frees the dictionary.
				lookup.m_pComboDictionary = pComboDictionary.release();
				bOK = CreateDynamicCombos_Ver4( &lookup, pOptimalBuffer, nComboBufferSize );
			}
			else
			{
				bOK = CreateDynamicCombos_Ver5( &lookup, pOptimalBuffer, nComboBufferSize, debugLabel );
			}
		}
		else
		{
			WarnCorruptShaderFile( pFileName, "combo data is truncated" );
		}
	}

	if ( !bOK )
	{
		lookup.m_Flags |= SHADER_FAILED_LOAD;
	}

	return bOK;
}


//-----------------------------------------------------------------------------
// dimhotepus: Dynamic combo checks of SetVertexShader / SetPixelShader (and the
// GL program cache).
//-----------------------------------------------------------------------------

// -1 (SetVertexShaderIndex default) and other negative indices select combo 0,
// as vertex shaders always did (and DX11 does for both).
[[nodiscard]] static constexpr int ClampDynamicComboIndex( int nIndex ) noexcept
{
	return nIndex >= 0 ? nIndex : 0;
}

[[nodiscard]] static constexpr bool IsDynamicComboIndexValid( int nIndex, int nCount ) noexcept
{
	return nIndex >= 0 && nIndex < nCount;
}

enum class ShaderComboStatus
{
	Valid,
	FailedLoad,			// The shader (file or static combo) failed to load.
	IndexOutOfRange,	// Past the combos: stdshader dll and .vcs don't match.
	Missing,			// Skipped at compile time or failed to create.

	Count
};

[[nodiscard]] static constexpr ShaderComboStatus GetShaderComboStatus( DWORD nFlags, bool bHasCombos, int nIndex, int nCount ) noexcept
{
	if ( ( nFlags & SHADER_FAILED_LOAD ) == 0 )
	{
		return bHasCombos && IsDynamicComboIndexValid( nIndex, nCount )
			? ShaderComboStatus::Valid
			: ShaderComboStatus::IndexOutOfRange;
	}

	return ShaderComboStatus::FailedLoad;
}

#ifdef DYNAMIC_SHADER_COMPILE
// Compiles missing combos on demand, of a failed load too (as before).
constexpr DWORD kShaderFailedLoadMask = 0;
#else
constexpr DWORD kShaderFailedLoadMask = SHADER_FAILED_LOAD;
#endif

static_assert( ClampDynamicComboIndex( -1 ) == 0 && ClampDynamicComboIndex( -7 ) == 0 );
static_assert( ClampDynamicComboIndex( 0 ) == 0 && ClampDynamicComboIndex( 5 ) == 5 );
static_assert( IsDynamicComboIndexValid( 0, 1 ) && IsDynamicComboIndexValid( 3, 4 ) );
static_assert( !IsDynamicComboIndexValid( -1, 4 ) && !IsDynamicComboIndexValid( 4, 4 ) && !IsDynamicComboIndexValid( 0, 0 ) );
static_assert( GetShaderComboStatus( 0, true, 3, 4 ) == ShaderComboStatus::Valid );
static_assert( GetShaderComboStatus( 0, true, 4, 4 ) == ShaderComboStatus::IndexOutOfRange );
static_assert( GetShaderComboStatus( 0, false, 0, 4 ) == ShaderComboStatus::IndexOutOfRange );
static_assert( GetShaderComboStatus( SHADER_FAILED_LOAD, true, 3, 4 ) == ShaderComboStatus::FailedLoad );

// Asserts every time, warns once per shader type and problem.
static void ReportShaderComboProblem( std::atomic_bool (&bWarned)[static_cast<size_t>( ShaderComboStatus::Count )],
	ShaderComboStatus status, const char *pType, const char *pResult, const char *pName, int nStaticIndex, int nIndex, int nCount )
{
	// dimhotepus: As size_t, a value outside the enum can't index bWarned.
	if ( status != ShaderComboStatus::Valid &&
		static_cast<size_t>( status ) < static_cast<size_t>( ShaderComboStatus::Count ) )
	{
		const bool bFirstReport = !bWarned[static_cast<size_t>( status )].exchange( true );

#ifndef DBGFLAG_ASSERT
		// dimhotepus: No asserts, only the first report is shown: don't format
		// the message again on every draw.
		if ( !bFirstReport )
		{
			return;
		}
#endif

		char message[512];
		switch ( status )
		{
		case ShaderComboStatus::FailedLoad:
			V_sprintf_safe( message, "%s shader '%s' (static combo %d) failed to load, %s.\n",
				pType, pName, nStaticIndex, pResult );
			break;

		case ShaderComboStatus::IndexOutOfRange:
			V_sprintf_safe( message, "%s shader '%s' (static combo %d): dynamic combo %d is out of range [0, %d) "
				"(stdshader dll and .vcs files don't match?), %s.\n",
				pType, pName, nStaticIndex, nIndex, nCount, pResult );
			break;

		case ShaderComboStatus::Missing:
		case ShaderComboStatus::Valid:
		case ShaderComboStatus::Count:
		default:
			V_sprintf_safe( message, "%s shader '%s' (static combo %d): dynamic combo %d was skipped at compile time "
				"or failed to create, %s.\n",
				pType, pName, nStaticIndex, nIndex, pResult );
			break;
		}

		AssertMsg( false, "%s", message );
		if ( bFirstReport )
		{
			Warning( "%s", message );
		}
	}
	else
	{
		AssertMsg( false, "%s: unexpected status %d.\n", __FUNCTION__, static_cast<int>( status ) );
	}
}

#ifdef DX_TO_GL_ABSTRACTION
// if shaders are changed in a way that requires the client-side cache to be invalidated,
// increment this string - such changes include combo changes (skips, adding combos)
const char *k_pszShaderCacheRootKey = "glshadercachev002";
#endif

void	CShaderManager::SaveShaderCache( char *cacheName )
{
#ifdef DX_TO_GL_ABSTRACTION	// must ifdef, it uses calls which don't exist in the real DX9 interface

	KeyValuesAD pProgramCache( k_pszShaderCacheRootKey );
	if ( !pProgramCache )
	{
		Warning( "Could not write to program cache file!\n" );
		return;
	}

	int i=0;
	GLMShaderPairInfo info;

	do
	{
		Dx9Device()->QueryShaderPair( i, &info );
		
		if (info.m_status==1)
		{
			// found one
			// extract values of interest which represent a pair of shaders
			
			if (info.m_vsName[0] && info.m_psName[0] && (info.m_vsDynamicIndex > -1) && (info.m_psDynamicIndex > -1) )
			{
				// make up a key - this thing is really a list of tuples, so need not be keyed by anything particular
				KeyValues *pProgramKey = pProgramCache->CreateNewKey();
				Assert( pProgramKey );

				pProgramKey->SetString	( "vs", info.m_vsName );
				pProgramKey->SetString	( "ps", info.m_psName );

				pProgramKey->SetInt		( "vs_static", info.m_vsStaticIndex );
				pProgramKey->SetInt		( "ps_static", info.m_psStaticIndex );

				pProgramKey->SetInt		( "vs_dynamic", info.m_vsDynamicIndex );
				pProgramKey->SetInt		( "ps_dynamic", info.m_psDynamicIndex );
			}
		}
		i++;
	} while( info.m_status >= 0 );
	
	pProgramCache->SaveToFile( g_pFullFileSystem, cacheName, "MOD" );	
	// done! whew
#endif
}

bool	CShaderManager::LoadShaderCache( char *cacheName )
{
#ifdef DX_TO_GL_ABSTRACTION
	KeyValuesAD pProgramCache( "" );
	bool found = pProgramCache->LoadFromFile( g_pFullFileSystem, cacheName, "MOD" );

	if ( !found ) 
	{
		Warning( "Could not load program cache file %s\n", cacheName );
		return false;
	}

	    if ( Q_stricmp( pProgramCache->GetName(), k_pszShaderCacheRootKey ) ) 
	    {
			Warning( "Ignoring out-of-date shader cache (%s) with root key %s\n", cacheName, pProgramCache->GetName() );
	        return false;
	    }
    	
	int nTotalLinkedShaders = 0;
	int nTotalKeyValues = 0;

	// walk the table..
	FOR_EACH_SUBKEY( pProgramCache, pProgramKey )
	{
		nTotalKeyValues++;

		// extract values decribing the specific active pair
		// then see if either stage needs a compilation done
		// then proceed to link
		
		KeyValues *pValue = pProgramKey->GetFirstValue();
		if (!pValue)
			continue;
		const char *pVertexShaderName = pValue->GetString();

		pValue = pValue->GetNextValue();
		if (!pValue)
			continue;
		const char *pPixelShaderName = pValue->GetString();

		pValue = pValue->GetNextValue();
		if (!pValue)
			continue;
		int nVertexShaderStaticIndex = pValue->GetInt();

		pValue = pValue->GetNextValue();
		if (!pValue)
			continue;
		int nPixelShaderStaticIndex = pValue->GetInt();

		pValue = pValue->GetNextValue();
		if (!pValue)
			continue;
		int nVertexShaderDynamicIndex = pValue->GetInt();

		pValue = pValue->GetNextValue();
		if (!pValue)
			continue;
		int nPixelShaderDynamicIndex = pValue->GetInt();

		ShaderLookup_t vshLookup;
		vshLookup.m_Name = m_ShaderSymbolTable.AddString( pVertexShaderName ); // TODO: use String() here and catch this odd case
		vshLookup.m_nStaticIndex = nVertexShaderStaticIndex;
		VertexShader_t vertexShader = m_VertexShaderDict.Find( vshLookup );

		// if the VS was not found - now is the time to build it
		if( vertexShader == m_VertexShaderDict.InvalidIndex())
		{
			char	temp[1024];
				
			V_sprintf_safe( temp, "vs-file %s vs-index %d", pVertexShaderName, nVertexShaderStaticIndex );
			CreateVertexShader( pVertexShaderName, nVertexShaderStaticIndex, temp );
			
			// this one should not fail
			vertexShader = m_VertexShaderDict.Find( vshLookup );
			Assert( vertexShader != m_VertexShaderDict.InvalidIndex());
		}
		
		ShaderLookup_t pshLookup;
		pshLookup.m_Name = m_ShaderSymbolTable.AddString( pPixelShaderName );
		pshLookup.m_nStaticIndex = nPixelShaderStaticIndex;
		PixelShader_t pixelShader = m_PixelShaderDict.Find( pshLookup );

		if( pixelShader == m_PixelShaderDict.InvalidIndex())
		{
			char	temp[1024];
			
			V_sprintf_safe( temp, "ps-file %s ps-index %d", pPixelShaderName, nPixelShaderStaticIndex );
			CreatePixelShader( pPixelShaderName, nPixelShaderStaticIndex, temp );
			
			// this one should not fail
			pixelShader = m_PixelShaderDict.Find( pshLookup );
			Assert( pixelShader != m_PixelShaderDict.InvalidIndex());
		}
		
		// If we found both shaders, do the link!
		if ( ( vertexShader != m_VertexShaderDict.InvalidIndex() ) && ( pixelShader != m_PixelShaderDict.InvalidIndex() ) )
		{
			// double check that the hardware shader arrays are actually instantiated.. bail on the attempt if not (odd...)
			if (m_VertexShaderDict[vertexShader].m_ShaderStaticCombos.m_pHardwareShaders && m_PixelShaderDict[pixelShader].m_ShaderStaticCombos.m_pHardwareShaders)
			{
				// and sanity check the indices..
				// dimhotepus: Upper bound too: the indices come from the cache file
				// (maybe another build of the shaders) and read past m_pHardwareShaders.
				const ShaderStaticCombos_t &vshCombos = m_VertexShaderDict[vertexShader].m_ShaderStaticCombos;
				const ShaderStaticCombos_t &pshCombos = m_PixelShaderDict[pixelShader].m_ShaderStaticCombos;
				if ( IsDynamicComboIndexValid( nVertexShaderDynamicIndex, vshCombos.m_nCount ) &&
					IsDynamicComboIndexValid( nPixelShaderDynamicIndex, pshCombos.m_nCount ) )
				{
					const HardwareShader_t hardwareVertexShader = vshCombos.m_pHardwareShaders[nVertexShaderDynamicIndex];
					const HardwareShader_t hardwarePixelShader = pshCombos.m_pHardwareShaders[nPixelShaderDynamicIndex];

					if ( ( hardwareVertexShader != INVALID_HARDWARE_SHADER ) && ( hardwarePixelShader != INVALID_HARDWARE_SHADER ) )
					{
						if ( S_OK != Dx9Device()->LinkShaderPair( static_cast<IDirect3DVertexShader9 *>( hardwareVertexShader ), static_cast<IDirect3DPixelShader9 *>( hardwarePixelShader ) ) )
						{
							Warning( "Could not link OpenGL shaders: %s (%d, %d) : %s (%d, %d)\n", pVertexShaderName, nVertexShaderStaticIndex, nVertexShaderDynamicIndex, pPixelShaderName, nPixelShaderStaticIndex, nPixelShaderDynamicIndex );
						}
						else
						{
							nTotalLinkedShaders++;
						}
					}
				}
				else
				{
					Warning( "Program cache %s: dynamic combo out of range: %s (%d, %d of %d) : %s (%d, %d of %d)\n",
						cacheName,
						pVertexShaderName, nVertexShaderStaticIndex, nVertexShaderDynamicIndex, vshCombos.m_nCount,
						pPixelShaderName, nPixelShaderStaticIndex, nPixelShaderDynamicIndex, pshCombos.m_nCount );
				}
			}
			else
			{
				Warning( "m_pHardwareShaders was null\n" );
			}
		}
		else
		{
			Warning( "Invalid shader linkage: %s (%d, %d) : %s (%d, %d)\n", pVertexShaderName, nVertexShaderStaticIndex, nVertexShaderDynamicIndex, pPixelShaderName, nPixelShaderStaticIndex, nPixelShaderDynamicIndex );
		}
	}

	Msg( "Loaded program cache file \"%s\", total keyvalues: %i, total successfully linked: %i\n", cacheName, nTotalKeyValues, nTotalLinkedShaders );

	return true;

#else
	return false;	// have to return a value on Windows build to appease compiler
#endif
}


	
//-----------------------------------------------------------------------------
// Creates and destroys vertex shaders
//-----------------------------------------------------------------------------
VertexShader_t CShaderManager::CreateVertexShader( const char *pFileName, int nStaticVshIndex, char *debugLabel )
{
	MEM_ALLOC_CREDIT();

	if ( !pFileName )
	{
		return INVALID_SHADER;
	}

	ShaderLookup_t lookup;
	lookup.m_Name = m_ShaderSymbolTable.AddString( pFileName );
	lookup.m_nStaticIndex = nStaticVshIndex;
	VertexShader_t shader = m_VertexShaderDict.Find( lookup );
	if ( shader == m_VertexShaderDict.InvalidIndex() )
	{
		shader = m_VertexShaderDict.AddToTail( lookup );
		if ( !LoadAndCreateShaders( m_VertexShaderDict[shader], true, debugLabel ) )
		{
			return INVALID_SHADER;
		}
	}
	m_VertexShaderDict[shader].IncRefCount();
	return shader;
}

//-----------------------------------------------------------------------------
// Create pixel shader
//-----------------------------------------------------------------------------
PixelShader_t CShaderManager::CreatePixelShader( const char *pFileName, int nStaticPshIndex, char *debugLabel )
{
	MEM_ALLOC_CREDIT();

	if ( !pFileName )
	{
		return INVALID_SHADER;
	}

	ShaderLookup_t lookup;
	lookup.m_Name = m_ShaderSymbolTable.AddString( pFileName );
	lookup.m_nStaticIndex = nStaticPshIndex;
	PixelShader_t shader = m_PixelShaderDict.Find( lookup );
	if ( shader == m_PixelShaderDict.InvalidIndex() )
	{
		shader = m_PixelShaderDict.AddToTail( lookup );
		if ( !LoadAndCreateShaders( m_PixelShaderDict[shader], false, debugLabel ) )
		{
			return INVALID_SHADER;
		}
	}
	m_PixelShaderDict[shader].IncRefCount();
	return shader;
}

//-----------------------------------------------------------------------------
// Clear the refCounts to zero
//-----------------------------------------------------------------------------
void CShaderManager::ClearVertexAndPixelShaderRefCounts()
{
	for ( VertexShader_t vshIndex = m_VertexShaderDict.Head(); 
		 vshIndex != m_VertexShaderDict.InvalidIndex(); 
		 vshIndex = m_VertexShaderDict.Next( vshIndex ) )
	{
		m_VertexShaderDict[vshIndex].m_nRefCount = 0;
	}

	for ( PixelShader_t pshIndex = m_PixelShaderDict.Head(); 
		 pshIndex != m_PixelShaderDict.InvalidIndex(); 
		 pshIndex = m_PixelShaderDict.Next( pshIndex ) )
	{
		m_PixelShaderDict[pshIndex].m_nRefCount = 0;
	}
}

//-----------------------------------------------------------------------------
// Destroy all shaders that have no reference
//-----------------------------------------------------------------------------
void CShaderManager::PurgeUnusedVertexAndPixelShaders()
{
	#ifdef DX_TO_GL_ABSTRACTION
		if (mat_autosave_glshaders.GetInt())
		{
			SaveShaderCache("glshaders.cfg");
		}
		return;	// don't purge shaders, it's too costly to put them back
	#endif
	
	// iterate vertex shaders
	for ( VertexShader_t vshIndex = m_VertexShaderDict.Head(); vshIndex != m_VertexShaderDict.InvalidIndex(); )
	{
		Assert( m_VertexShaderDict[vshIndex].m_nRefCount >= 0 );

		// Get the next one before we potentially delete the current one.
		VertexShader_t next = m_VertexShaderDict.Next( vshIndex );
		if ( m_VertexShaderDict[vshIndex].m_nRefCount <= 0 )
		{
			DestroyVertexShader( vshIndex );
		}
		vshIndex = next;
	}

	// iterate pixel shaders
	for ( PixelShader_t pshIndex = m_PixelShaderDict.Head(); pshIndex != m_PixelShaderDict.InvalidIndex(); )
	{
		Assert( m_PixelShaderDict[pshIndex].m_nRefCount >= 0 );

		// Get the next one before we potentially delete the current one.
		PixelShader_t next = m_PixelShaderDict.Next( pshIndex );
		if ( m_PixelShaderDict[pshIndex].m_nRefCount <= 0 )
		{
			DestroyPixelShader( pshIndex );
		}
		pshIndex = next;
	}
}



void* CShaderManager::GetCurrentVertexShader()
{
	return (void*)m_HardwareVertexShader;
}

void* CShaderManager::GetCurrentPixelShader()
{
	return (void*)m_HardwarePixelShader;
}


//-----------------------------------------------------------------------------
// The low-level dx call to set the vertex shader state
//-----------------------------------------------------------------------------
void CShaderManager::SetVertexShaderState( HardwareShader_t shader, DataCacheHandle_t hCachedShader )
{
	if ( m_HardwareVertexShader != shader )
	{
		RECORD_COMMAND( DX8_SET_VERTEX_SHADER, 1 );
		RECORD_PTR( shader ); // hack hack hack

		Dx9Device()->SetVertexShader( (IDirect3DVertexShader9*)shader );
		m_HardwareVertexShader = shader;
	}
}

void CShaderManager::BindVertexShader( VertexShaderHandle_t hVertexShader )
{
	HardwareShader_t hHardwareShader = m_RawVertexShaderDict[ (VertexShaderIndex_t)hVertexShader] ;
	SetVertexShaderState( hHardwareShader );
}


//-----------------------------------------------------------------------------
// Sets a particular vertex shader as the current shader
//-----------------------------------------------------------------------------
void CShaderManager::SetVertexShader( VertexShader_t shader )
{
	// Determine which vertex shader to use...
	if ( shader == INVALID_SHADER )
	{
		SetVertexShaderState( 0 );
		return;
	}

	// dimhotepus: -1 (SetVertexShaderIndex default: the shader didn't set it)
	// selects combo 0.
	Assert( m_nVertexShaderIndex >= 0 );
	const int vshIndex = ClampDynamicComboIndex( m_nVertexShaderIndex );

	ShaderLookup_t &vshLookup = m_VertexShaderDict[shader];
//	Warning( "vsh: %s static: %d dynamic: %d\n", m_ShaderSymbolTable.String( vshLookup.m_Name ),
//		vshLookup.m_nStaticIndex, m_nVertexShaderIndex );

	// dimhotepus: Bind no shader unless the combo exists.  A shader which failed
	// to load kept the previous draw's shader bound, an index past the combos
	// (stdshader dll not matching its .vcs) read past m_pHardwareShaders and bound
	// garbage, and a combo skipped at compile time was a fatal Error().
	ShaderStaticCombos_t &combos = vshLookup.m_ShaderStaticCombos;
	ShaderComboStatus status = GetShaderComboStatus( vshLookup.m_Flags & kShaderFailedLoadMask, combos.m_pHardwareShaders != nullptr, vshIndex, combos.m_nCount );
	HardwareShader_t dxshader = INVALID_HARDWARE_SHADER;

	if ( status == ShaderComboStatus::Valid )
	{
#ifdef DYNAMIC_SHADER_COMPILE
		HardwareShader_t &compiledShader = combos.m_pHardwareShaders[vshIndex];
		if ( compiledShader == INVALID_HARDWARE_SHADER )
		{
			// compile it since we haven't already!
			compiledShader = CompileShader( m_ShaderSymbolTable.String( vshLookup.m_Name ), vshLookup.m_nStaticIndex, vshIndex, true );
			Assert( compiledShader != INVALID_HARDWARE_SHADER );
		}
		dxshader = compiledShader;
#else
#ifndef NDEBUG
		vshDebugIndex = (vshDebugIndex + 1) % MAX_SHADER_HISTORY;
		V_strcpy_safe( vshDebugName[vshDebugIndex], m_ShaderSymbolTable.String( vshLookup.m_Name ) );
#endif
		dxshader = combos.m_pHardwareShaders[vshIndex];
#endif

		if ( dxshader == INVALID_HARDWARE_SHADER && m_bCreateShadersOnDemand && combos.m_pCreationData )
		{
			const ShaderStaticCombos_t::ShaderCreationData_t &creationData = combos.m_pCreationData[vshIndex];

			dxshader = CreateD3DVertexShader( reinterpret_cast<const DWORD *>( creationData.ByteCode.Base() ), creationData.ByteCode.Count(), m_ShaderSymbolTable.String( vshLookup.m_Name ) );

			// copy the compiled shader handle back to wherever it's supposed to be stored
			combos.m_pHardwareShaders[vshIndex] = dxshader;
		}

		status = dxshader != INVALID_HARDWARE_SHADER ? ShaderComboStatus::Valid : ShaderComboStatus::Missing;
	}

	if ( status == ShaderComboStatus::Valid )
	{
		SetVertexShaderState( dxshader );
	}
	else
	{
		static std::atomic_bool s_bWarned[static_cast<size_t>( ShaderComboStatus::Count )]{};
		ReportShaderComboProblem( s_bWarned, status, "Vertex", "drawing with no vertex shader", m_ShaderSymbolTable.String( vshLookup.m_Name ),
			vshLookup.m_nStaticIndex, vshIndex, combos.m_nCount );

		SetVertexShaderState( INVALID_HARDWARE_SHADER );
	}
}

//-----------------------------------------------------------------------------
// The low-level dx call to set the pixel shader state
//-----------------------------------------------------------------------------
void CShaderManager::SetPixelShaderState( HardwareShader_t shader, DataCacheHandle_t hCachedShader )
{
	if ( m_HardwarePixelShader != shader )
	{		
		Dx9Device()->SetPixelShader( (IDirect3DPixelShader*)shader );		
		m_HardwarePixelShader = shader;
	}
}

void CShaderManager::BindPixelShader( PixelShaderHandle_t hPixelShader )
{
	HardwareShader_t hHardwareShader = m_RawPixelShaderDict[ (PixelShaderIndex_t)hPixelShader ];
	SetPixelShaderState( hHardwareShader );
}


//-----------------------------------------------------------------------------
// Sets a particular pixel shader as the current shader
//-----------------------------------------------------------------------------
void CShaderManager::SetPixelShader( PixelShader_t shader )
{
	if ( shader == INVALID_SHADER )
	{
		SetPixelShaderState( 0 );
		return;
	}

	// dimhotepus: A negative index selects combo 0 as for vertex shaders, it read
	// before m_pHardwareShaders.
	Assert( m_nPixelShaderIndex >= 0 );
	const int pshIndex = ClampDynamicComboIndex( m_nPixelShaderIndex );

	ShaderLookup_t &pshLookup = m_PixelShaderDict[shader];
//	Warning( "psh: %s static: %d dynamic: %d\n", m_ShaderSymbolTable.String( pshLookup.m_Name ),
//		pshLookup.m_nStaticIndex, m_nPixelShaderIndex );

	// dimhotepus: Bind no shader unless the combo exists.  A shader which failed
	// to load kept the previous draw's shader bound, and an index past the combos
	// (stdshader dll not matching its .vcs) read past m_pHardwareShaders and bound
	// garbage.
	ShaderStaticCombos_t &combos = pshLookup.m_ShaderStaticCombos;
	ShaderComboStatus status = GetShaderComboStatus( pshLookup.m_Flags & kShaderFailedLoadMask, combos.m_pHardwareShaders != nullptr, pshIndex, combos.m_nCount );
	HardwareShader_t dxshader = INVALID_HARDWARE_SHADER;

	if ( status == ShaderComboStatus::Valid )
	{
#ifdef DYNAMIC_SHADER_COMPILE
		HardwareShader_t &compiledShader = combos.m_pHardwareShaders[pshIndex];
		if ( compiledShader == INVALID_HARDWARE_SHADER )
		{
			// compile it since we haven't already!
			compiledShader = CompileShader( m_ShaderSymbolTable.String( pshLookup.m_Name ), pshLookup.m_nStaticIndex, pshIndex, false );
//			Assert( compiledShader != INVALID_HARDWARE_SHADER );
		}
		dxshader = compiledShader;
#else
#ifndef NDEBUG
		pshDebugIndex = (pshDebugIndex + 1) % MAX_SHADER_HISTORY;
		V_strcpy_safe( pshDebugName[pshDebugIndex], m_ShaderSymbolTable.String( pshLookup.m_Name ) );
#endif
		dxshader = combos.m_pHardwareShaders[pshIndex];
#endif

		if ( dxshader == INVALID_HARDWARE_SHADER && m_bCreateShadersOnDemand && combos.m_pCreationData )
		{
			ShaderStaticCombos_t::ShaderCreationData_t &creationData = combos.m_pCreationData[pshIndex];

			const char *pShaderName = m_ShaderSymbolTable.String( pshLookup.m_Name );
			dxshader = CreateD3DPixelShader( reinterpret_cast<DWORD *>( creationData.ByteCode.Base() ), creationData.iCentroidMask, creationData.ByteCode.Count(), pShaderName );

			// copy the compiled shader handle back to wherever it's supposed to be stored
			combos.m_pHardwareShaders[pshIndex] = dxshader;
		}

		status = dxshader != INVALID_HARDWARE_SHADER ? ShaderComboStatus::Valid : ShaderComboStatus::Missing;
	}

	if ( status == ShaderComboStatus::Valid )
	{
		SetPixelShaderState( dxshader );
	}
	else
	{
		static std::atomic_bool s_bWarned[static_cast<size_t>( ShaderComboStatus::Count )]{};
		ReportShaderComboProblem( s_bWarned, status, "Pixel", "drawing with no pixel shader", m_ShaderSymbolTable.String( pshLookup.m_Name ),
			pshLookup.m_nStaticIndex, pshIndex, combos.m_nCount );

		SetPixelShaderState( INVALID_HARDWARE_SHADER );
	}
}

//-----------------------------------------------------------------------------
// Resets the shader state
//-----------------------------------------------------------------------------
void CShaderManager::ResetShaderState()
{
	// This will force the calls to SetVertexShader + SetPixelShader to actually set the state
	m_HardwareVertexShader = (HardwareShader_t)-1;
	m_HardwarePixelShader = (HardwareShader_t)-1;

	SetVertexShader( INVALID_SHADER );
	SetPixelShader( INVALID_SHADER );
}

//-----------------------------------------------------------------------------
// Destroy a particular vertex shader
//-----------------------------------------------------------------------------
void CShaderManager::DestroyVertexShader( VertexShader_t vertexShader )
{
	ShaderStaticCombos_t &combos = m_VertexShaderDict[vertexShader].m_ShaderStaticCombos;
	for ( int i = 0; i < combos.m_nCount; i++ )
	{
		if ( combos.m_pHardwareShaders[i] != INVALID_HARDWARE_SHADER )
		{
			s1::win::com::com_ptr<IDirect3DVertexShader9> shader;
			shader.Attach(static_cast<IDirect3DVertexShader9*>(combos.m_pHardwareShaders[i]));

			UnregisterVS( shader );
		}
	}

	delete [] combos.m_pHardwareShaders;
	combos.m_pHardwareShaders = NULL;

	delete [] combos.m_pCreationData;
	combos.m_pCreationData = NULL;

	m_VertexShaderDict.Remove( vertexShader );
}

//-----------------------------------------------------------------------------
// Destroy a particular pixel shader
//-----------------------------------------------------------------------------
void CShaderManager::DestroyPixelShader( PixelShader_t pixelShader )
{
	ShaderStaticCombos_t &combos = m_PixelShaderDict[pixelShader].m_ShaderStaticCombos;
	for ( int i = 0; i < combos.m_nCount; i++ )
	{
		if ( combos.m_pHardwareShaders[i] != INVALID_HARDWARE_SHADER )
		{
			s1::win::com::com_ptr<IDirect3DPixelShader> shader;
			shader.Attach(static_cast<IDirect3DPixelShader*>(combos.m_pHardwareShaders[i]));

			UnregisterPS( shader );
		}
	}

	delete [] combos.m_pHardwareShaders;
	combos.m_pHardwareShaders = NULL;

	delete [] combos.m_pCreationData;
	combos.m_pCreationData = NULL;

	m_PixelShaderDict.Remove( pixelShader );
}


//-----------------------------------------------------------------------------
// Destroys all shaders
//-----------------------------------------------------------------------------
void CShaderManager::DestroyAllShaders( void )
{
	for ( VertexShader_t vshIndex = m_VertexShaderDict.Head(); 
		 vshIndex != m_VertexShaderDict.InvalidIndex(); )
	{
		Assert( m_VertexShaderDict[vshIndex].m_nRefCount >= 0 );
		VertexShader_t next = m_VertexShaderDict.Next( vshIndex );
		DestroyVertexShader( vshIndex );
		vshIndex = next;
	}

	for ( PixelShader_t pshIndex = m_PixelShaderDict.Head(); 
		 pshIndex != m_PixelShaderDict.InvalidIndex(); )
	{
		Assert( m_PixelShaderDict[pshIndex].m_nRefCount >= 0 );
		PixelShader_t next = m_PixelShaderDict.Next( pshIndex );
		DestroyPixelShader( pshIndex );
		pshIndex = next;
	}

	// invalidate the file cache
	m_ShaderFileCache.Purge();
}

//-----------------------------------------------------------------------------
// print all vertex and pixel shaders along with refcounts to the console
//-----------------------------------------------------------------------------
void CShaderManager::SpewVertexAndPixelShaders( void )
{
	// only spew a populated shader file cache
	Msg( "\nShader File Cache:\n" );
	for ( auto cacheIndex = m_ShaderFileCache.Head(); 
		 cacheIndex != m_ShaderFileCache.InvalidIndex();
		 cacheIndex = m_ShaderFileCache.Next( cacheIndex ) )
	{
		ShaderFileCache_t *pCache = &m_ShaderFileCache[cacheIndex];
		if ( !pCache->IsValid() )
		{
			// dimhotepus: Failed to load, its header may be zero: divided by zero.
			continue;
		}

		Msg( "Total Combos:%9d Static:%9d Dynamic:%7d SeekTable:%7d Ver:%d '%s'\n", 
			pCache->m_Header.m_nTotalCombos, 
			pCache->m_Header.m_nTotalCombos/pCache->m_Header.m_nDynamicCombos,
			pCache->m_Header.m_nDynamicCombos,
			pCache->IsOldVersion() ? 0 : pCache->m_Header.m_nNumStaticCombos,
			pCache->m_Header.m_nVersion,
			m_ShaderSymbolTable.String( pCache->m_Filename ) );
	}
	Msg( "\n" );

	// spew vertex shader dictionary
	int totalVertexShaders = 0;
	int totalVertexShaderSets = 0;
	for ( VertexShader_t vshIndex = m_VertexShaderDict.Head();
		 vshIndex != m_VertexShaderDict.InvalidIndex();
		 vshIndex = m_VertexShaderDict.Next( vshIndex ) )
	{
		const ShaderLookup_t &lookup = m_VertexShaderDict[vshIndex];
		const char *pName = m_ShaderSymbolTable.String( lookup.m_Name );
		Msg( "vsh 0x%8.8zx: static combo:%9d dynamic combos:%6d refcount:%4d \"%s\"\n", vshIndex,
			lookup.m_nStaticIndex, lookup.m_ShaderStaticCombos.m_nCount,
			lookup.m_nRefCount, pName );
		totalVertexShaders += lookup.m_ShaderStaticCombos.m_nCount;
		totalVertexShaderSets++;
	}

	// spew pixel shader dictionary
	int totalPixelShaders = 0;
	int totalPixelShaderSets = 0;
	for ( PixelShader_t pshIndex = m_PixelShaderDict.Head();
		 pshIndex != m_PixelShaderDict.InvalidIndex();
		 pshIndex = m_PixelShaderDict.Next( pshIndex ) )
	{
		const ShaderLookup_t &lookup = m_PixelShaderDict[pshIndex];
		const char *pName = m_ShaderSymbolTable.String( lookup.m_Name );
		Msg( "psh 0x%8.8zx: static combo:%9d dynamic combos:%6d refcount:%4d \"%s\"\n", pshIndex,
			lookup.m_nStaticIndex, lookup.m_ShaderStaticCombos.m_nCount,
			lookup.m_nRefCount, pName );
		totalPixelShaders += lookup.m_ShaderStaticCombos.m_nCount;
		totalPixelShaderSets++;
	}

	Msg( "Total unique vertex shaders: %d\n", totalVertexShaders );
	Msg( "Total vertex shader sets: %d\n", totalVertexShaderSets );
	Msg( "Total unique pixel shaders: %d\n", totalPixelShaders );
	Msg( "Total pixel shader sets: %d\n", totalPixelShaderSets );
}

CON_COMMAND( mat_spewvertexandpixelshaders, "Print all vertex and pixel shaders currently loaded to the console" )
{
	( ( CShaderManager * )ShaderManager() )->SpewVertexAndPixelShaders();
}

#ifdef DYNAMIC_SHADER_COMPILE
void CShaderManager::FlushShaders( void )
{
	for( VertexShader_t shader = m_VertexShaderDict.Head(); 
	     shader != m_VertexShaderDict.InvalidIndex(); 
		 shader = m_VertexShaderDict.Next( shader ) )
	{
		ShaderStaticCombos_t &combos = m_VertexShaderDict[shader].m_ShaderStaticCombos;
		for( int i = 0; i < combos.m_nCount; i++ )
		{
			if( combos.m_pHardwareShaders[i] != INVALID_HARDWARE_SHADER )
			{
#ifndef NDEBUG
				ULONG nRetVal=
#endif
					( ( IDirect3DVertexShader9 * )combos.m_pHardwareShaders[i] )->Release();
				Assert( nRetVal == 0 );
			}
			combos.m_pHardwareShaders[i] = INVALID_HARDWARE_SHADER;
		}
	}

	for( PixelShader_t shader = m_PixelShaderDict.Head(); 
	     shader != m_PixelShaderDict.InvalidIndex(); 
		 shader = m_PixelShaderDict.Next( shader ) )
	{
		ShaderStaticCombos_t &combos = m_PixelShaderDict[shader].m_ShaderStaticCombos;
		for( int i = 0; i < combos.m_nCount; i++ )
		{
			if( combos.m_pHardwareShaders[i] != INVALID_HARDWARE_SHADER )
			{
#ifndef NDEBUG
				ULONG nRetVal =
#endif
					( ( IDirect3DPixelShader * )combos.m_pHardwareShaders[i] )->Release();
				Assert( nRetVal == 0 );
			}
			combos.m_pHardwareShaders[i] = INVALID_HARDWARE_SHADER;
		}
	}

	// invalidate the file cache
	m_ShaderFileCache.Purge();
}
#endif

#ifdef DYNAMIC_SHADER_COMPILE
static void MatFlushShaders( void )
{
	( ( CShaderManager * )ShaderManager() )->FlushShaders();
}
#endif

#ifdef DYNAMIC_SHADER_COMPILE
CON_COMMAND( mat_flushshaders, "flush all hardware shaders when using DYNAMIC_SHADER_COMPILE" )
{
	MatFlushShaders();
}
#endif

CON_COMMAND( mat_shadercount, "display count of all shaders and reset that count" )
{
	Warning( "Num Pixel Shaders = %d Vertex Shaders=%d\n", s_NumPixelShadersCreated, s_NumVertexShadersCreated );
	s_NumVertexShadersCreated = 0;
	s_NumPixelShadersCreated = 0;
}

#if defined( DX_TO_GL_ABSTRACTION )
void	CShaderManager::DoStartupShaderPreloading()
{
	if (mat_autoload_glshaders.GetInt())
	{
		double flStartTime = Plat_FloatTime();

		s_NumVertexShadersCreated = s_NumPixelShadersCreated = 0;

		// try base file
#ifdef OSX		
		if ( !LoadShaderCache("glbaseshaders_osx.cfg") )		// factory cache
#else
		if ( !LoadShaderCache("glbaseshaders.cfg") )		// factory cache
#endif
		{
			Warning( "Could not find base GL shader cache file\n" );
		}

		if ( !LoadShaderCache("glshaders.cfg") )			// user mutable cache
		{
			Warning( "Could not find user GL shader cache file\n" );
		}

		double flEndTime = Plat_FloatTime();
		Msg( "Precache: Took %d ms, Vertex %d, Pixel %d\n", ( int )( ( flEndTime - flStartTime ) * 1000.0 ), s_NumVertexShadersCreated, s_NumPixelShadersCreated );
	}
}
#endif

