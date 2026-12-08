//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Defines a symbol table
//
// $Header: $
// $NoKeywords: $
//=============================================================================//

#include <cstring>
#include "tier1/utlsymbol.h"

#include "tier1/KeyValues.h"
#include "tier0/threadtools.h"
#include "tier1/stringpool.h"
#include "tier1/utlhashtable.h"
#include "tier1/utlstring.h"

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

#define DEFINE_INVALID_STRING_INDEX                                  \
  constexpr CUtlSymbolTable::CStringPoolIndex INVALID_STRING_INDEX(  \
    CUtlSymbolTable::kInvalidOffset, CUtlSymbolTable::kInvalidPool)

constexpr inline intp MIN_STRING_POOL_SIZE{2048};

//-----------------------------------------------------------------------------
// globals
//-----------------------------------------------------------------------------

CUtlSymbolTableMT* CUtlSymbol::s_pSymbolTable = nullptr; 
bool CUtlSymbol::s_bAllowStaticSymbolTable = true;


//-----------------------------------------------------------------------------
// symbol methods
//-----------------------------------------------------------------------------

void CUtlSymbol::Initialize()
{
	// If this assert fails, then the module that this call is in has chosen to disallow
	// use of the static symbol table. Usually, it's to prevent confusion because it's easy
	// to accidentally use the global symbol table when you really want to use a specific one.
	Assert( s_bAllowStaticSymbolTable );

	// necessary to allow us to create global symbols
	static bool symbolsInitialized = false;
	if (!symbolsInitialized)
	{
		s_pSymbolTable = new CUtlSymbolTableMT;
		symbolsInitialized = true;
	}
}

//-----------------------------------------------------------------------------
// Purpose: Singleton to delete table on exit from module
//-----------------------------------------------------------------------------
class CCleanupUtlSymbolTable
{
public:
	~CCleanupUtlSymbolTable()
	{
		delete CUtlSymbol::s_pSymbolTable;
		CUtlSymbol::s_pSymbolTable = nullptr;
	}
};

static CCleanupUtlSymbolTable g_CleanupSymbolTable;

CUtlSymbolTableMT* CUtlSymbol::CurrTable()
{
	Initialize();
	return s_pSymbolTable; 
}


//-----------------------------------------------------------------------------
// string->symbol->string
//-----------------------------------------------------------------------------

CUtlSymbol::CUtlSymbol( const char* pStr )
{
	m_Id = CurrTable()->AddString( pStr );
}

const char* CUtlSymbol::String( ) const
{
	return CurrTable()->String(m_Id);
}

void CUtlSymbol::DisableStaticSymbolTable()
{
	s_bAllowStaticSymbolTable = false;
}

//-----------------------------------------------------------------------------
// checks if the symbol matches a string
//-----------------------------------------------------------------------------

bool CUtlSymbol::operator==( const char* pStr ) const
{
	if (m_Id == UTL_INVAL_SYMBOL) 
		return false;
	return V_streq( String(), pStr );
}



//-----------------------------------------------------------------------------
// symbol table stuff
//-----------------------------------------------------------------------------

inline const char* CUtlSymbolTable::StringFromIndex( const CStringPoolIndex &index ) const
{
	Assert( index.m_iPool < m_StringPools.Count() );

	const auto &pool = m_StringPools[index.m_iPool];
	Assert( index.m_iOffset < pool->m_TotalLen );

	return &pool->m_Data[index.m_iOffset];
}


bool CUtlSymbolTable::CLess::operator()( const CStringPoolIndex &i1, const CStringPoolIndex &i2 ) const
{
	DEFINE_INVALID_STRING_INDEX;

	// Need to do pointer math because CUtlSymbolTable is used in CUtlVectors, and hence
	// can be arbitrarily moved in memory on a realloc. Yes, this is portable. In reality,
	// right now at least, because m_LessFunc is the first member of CUtlRBTree, and m_Lookup
	// is the first member of CUtlSymbolTable, this == pTable
	const CUtlSymbolTable *pTable = (const CUtlSymbolTable *)( (const byte *)GET_OUTER( CUtlSymbolTable::CTree, m_LessFunc ) - offsetof(CUtlSymbolTable, m_Lookup ) );
	const char* str1 = (i1 == INVALID_STRING_INDEX) ? static_cast< const CUtlSymbolTable::CStringPoolIndexSearch& >( i1 ).m_pUserSearchString :
													  pTable->StringFromIndex( i1 );
	const char* str2 = (i2 == INVALID_STRING_INDEX) ? static_cast< const CUtlSymbolTable::CStringPoolIndexSearch& >( i2 ).m_pUserSearchString :
													  pTable->StringFromIndex( i2 );

	if ( !str1 && str2 )
		return false;
	if ( !str2 && str1 )
		return true;
	if ( !str1 && !str2 )
		return false;
	if ( !pTable->m_bInsensitive )
		return V_strcmp( str1, str2 ) < 0;
	else
		return V_stricmp( str1, str2 ) < 0;
}


//-----------------------------------------------------------------------------
// constructor, destructor
//-----------------------------------------------------------------------------
CUtlSymbolTable::CUtlSymbolTable( intp growSize, intp initSize, bool caseInsensitive )
	: m_Lookup( growSize, initSize ), m_bInsensitive( caseInsensitive ),
	m_StringPools( 8 )
{
}

CUtlSymbolTable::~CUtlSymbolTable()
{
	// Release the stringpool string data
	RemoveAll();
}


CUtlSymbol CUtlSymbolTable::Find( const char* pString ) const
{
	if (!pString)
		return {};

	CStringPoolIndexSearch search{ pString };

	// Passing this special invalid symbol makes the comparison function
	// use the string passed in the context
	UtlSymId_t idx = m_Lookup.Find( search );

	return { idx };
}


intp CUtlSymbolTable::FindPoolWithSpace( intp len )	const
{
	intp i = 0;
	for ( auto *pPool : m_StringPools )
	{
		if ( (pPool->m_TotalLen - pPool->m_SpaceUsed) >= len )
		{
			return i;
		}

		++i;
	}

	return -1;
}


//-----------------------------------------------------------------------------
// Finds and/or creates a symbol based on the string
//-----------------------------------------------------------------------------

CUtlSymbol CUtlSymbolTable::AddString( const char* pString )
{
	if (!pString) 
		return { UTL_INVAL_SYMBOL };

	CUtlSymbol id = Find( pString );
	
	if (id.IsValid())
		return id;

	intp len = V_strlen(pString) + 1;

	// Find a pool with space for this string, or allocate a new one.
	intp iPool = FindPoolWithSpace( len );
	if ( iPool == -1 )
	{
		// Add a new pool.
		intp newPoolSize = max( len, MIN_STRING_POOL_SIZE );
		auto *pPool = (StringPool_t*)malloc( sizeof( StringPool_t ) + newPoolSize - 1 );
		pPool->m_TotalLen = newPoolSize;
		pPool->m_SpaceUsed = 0;
		iPool = m_StringPools.AddToTail( pPool );
	}

	// Copy the string in.
	StringPool_t *pPool = m_StringPools[iPool];
	Assert( pPool->m_SpaceUsed < 0xFFFF );	// This should never happen, because if we had a string > 64k, it
											// would have been given its entire own pool.
	
	intp iStringOffset = pPool->m_SpaceUsed;

	memcpy( &pPool->m_Data[pPool->m_SpaceUsed], pString, len );
	pPool->m_SpaceUsed += len;

	// didn't find, insert the string into the vector.
	CStringPoolIndex index;

	Assert( iPool <= std::numeric_limits<decltype(index.m_iPool)>::max() );
	Assert( iStringOffset <= std::numeric_limits<decltype(index.m_iOffset)>::max() );

	index.m_iPool = static_cast<decltype(index.m_iPool)>( iPool );
	index.m_iOffset = static_cast<decltype(index.m_iOffset)>( iStringOffset );

	UtlSymId_t idx = m_Lookup.Insert( index );
	return { idx };
}


//-----------------------------------------------------------------------------
// Look up the string associated with a particular symbol
//-----------------------------------------------------------------------------

const char* CUtlSymbolTable::String( CUtlSymbol id ) const
{
	if (!id.IsValid()) 
		return "";
	
	Assert( m_Lookup.IsValidIndex((UtlSymId_t)id) );
	return StringFromIndex( m_Lookup[id] );
}


//-----------------------------------------------------------------------------
// Remove all symbols in the table.
//-----------------------------------------------------------------------------

void CUtlSymbolTable::RemoveAll()
{
	m_Lookup.Purge();
	
	for ( auto *pool : m_StringPools )
		free( pool );

	m_StringPools.RemoveAll();
}



class CUtlFilenameSymbolTable::HashTable
	: public CUtlStableHashtable
	<
		CUtlConstString,
		empty_t,
		DefaultHashFunctor<CUtlConstString>,
		DefaultEqualFunctor<CUtlConstString>,
		// dimhotepus: uint32 -> size_t
		size_t
	>
{
};

CUtlFilenameSymbolTable::CUtlFilenameSymbolTable()
{
	m_Strings = new HashTable;
}

CUtlFilenameSymbolTable::~CUtlFilenameSymbolTable()
{
	delete m_Strings;
	// dimhotepus: Fix nasty bug with double destruction.
	m_Strings = nullptr;
}


//-----------------------------------------------------------------------------
// Purpose: 
// Input  : *pFileName - 
// Output : FileNameHandle_t
//-----------------------------------------------------------------------------
FileNameHandle_t CUtlFilenameSymbolTable::FindOrAddFileName( const char *pFileName )
{
	if ( !pFileName )
	{
		return nullptr;
	}

	// find first
	FileNameHandle_t hFileName = FindFileName( pFileName );
	if ( hFileName )
	{
		return hFileName;
	}

	// Fix slashes+dotslashes and make lower case first..
	char fn[ MAX_PATH ];
	V_strcpy_safe( fn, pFileName );
	V_RemoveDotSlashes( fn );
	// dimhotepus: Do on all platforms.  See https://github.com/ValveSoftware/source-sdk-2013/issues/865
	V_strlower( fn );

	// Split the filename into constituent parts
	char basepath[ MAX_PATH ];
	V_ExtractFilePath( fn, basepath );
	char filename[ MAX_PATH ];
	V_strcpy_safe( filename, fn + V_strlen( basepath ) );

	// not found, lock and look again
	alignas(FileNameHandle_t) FileNameHandleInternal_t handle;
	{
		m_lock.LockForWrite();
		RunCodeAtScopeExit(m_lock.UnlockWrite());
		
		const auto path = m_Strings->Insert( basepath ) + 1;
		const auto file = m_Strings->Insert( filename ) + 1;

		Assert(path <= std::numeric_limits<decltype(handle.path)>::max());
		Assert(file <= std::numeric_limits<decltype(handle.file)>::max());

		handle.path = static_cast<decltype(handle.path)>(path);
		handle.file = static_cast<decltype(handle.file)>(file);
	}

	// dimhotepus: memcpy instead of type punning through pointer cast (strict aliasing, GCC -O2 warning).
	FileNameHandle_t result;
	memcpy( &result, &handle, sizeof(result) );
	return result;
}

FileNameHandle_t CUtlFilenameSymbolTable::FindFileName( const char *pFileName )
{
	if ( !pFileName )
	{
		return nullptr;
	}

	// Fix slashes+dotslashes and make lower case first..
	char fn[ MAX_PATH ];
	V_strcpy_safe( fn, pFileName );
	V_RemoveDotSlashes( fn );
	// dimhotepus: Do on all platforms.  See https://github.com/ValveSoftware/source-sdk-2013/issues/865
	V_strlower( fn );

	// Split the filename into constituent parts
	char basepath[ MAX_PATH ];
	V_ExtractFilePath( fn, basepath );
	char filename[ MAX_PATH ];
	V_strcpy_safe( filename, fn + V_strlen( basepath ) );

	alignas(FileNameHandle_t) FileNameHandleInternal_t handle;

	static_assert( HashTable::InvalidHandle() + 1 == 0 );

	{
		m_lock.LockForRead();
		RunCodeAtScopeExit(m_lock.UnlockRead());

		const auto path = m_Strings->Find(basepath) + 1;
		const auto file = m_Strings->Find(filename) + 1;

		Assert( path <= std::numeric_limits<decltype(handle.path)>::max() );
		Assert( file <= std::numeric_limits<decltype(handle.file)>::max() );

		handle.path = static_cast<decltype(handle.path)>( path );
		handle.file = static_cast<decltype(handle.file)>( file );
	}

	if ( handle.path == 0 || handle.file == 0 )
		return nullptr;

	// dimhotepus: memcpy instead of type punning through pointer cast (strict aliasing, GCC -O2 warning).
	FileNameHandle_t result;
	memcpy( &result, &handle, sizeof(result) );
	return result;
}

//-----------------------------------------------------------------------------
// Purpose: 
// Input  : handle - 
// Output : const char
//-----------------------------------------------------------------------------
bool CUtlFilenameSymbolTable::String( const FileNameHandle_t& handle, OUT_Z_CAP(buflen) char *buf, intp buflen )
{
	// dimhotepus: Write only if have space.
	if (buflen > 0)
		buf[0] = '\0';

	// dimhotepus: memcpy instead of type punning through pointer cast (strict aliasing).
	FileNameHandleInternal_t decoded;
	static_assert(sizeof(decoded) == sizeof(handle));
	memcpy( static_cast<void *>( &decoded ), &handle, sizeof(decoded) );
	const FileNameHandleInternal_t *internal = &decoded;
	if ( !internal->file || !internal->path )
	{
		return false;
	}

	const char *path, *fn;

	{
		m_lock.LockForRead();
		RunCodeAtScopeExit(m_lock.UnlockRead());

		path = (*m_Strings)[ internal->path - 1 ].Get();
		fn = (*m_Strings)[ internal->file - 1].Get();
	}

	if ( !path || !fn )
	{
		return false;
	}

	Q_strncpy( buf, path, buflen );
	Q_strncat( buf, fn, buflen, COPY_ALL_CHARACTERS );

	return true;
}

void CUtlFilenameSymbolTable::RemoveAll()
{
	m_Strings->Purge();
}
