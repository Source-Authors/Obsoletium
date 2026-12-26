//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Defines a symbol table
//
// $Header: $
// $NoKeywords: $
//===========================================================================//

#ifndef UTLSYMBOL_H
#define UTLSYMBOL_H

#include <type_traits>

#include "tier0/threadtools.h"
#include "utlrbtree.h"
#include "utlvector.h"


//-----------------------------------------------------------------------------
// forward declarations
//-----------------------------------------------------------------------------
class CUtlSymbolTable;
class CUtlSymbolTableMT;


//-----------------------------------------------------------------------------
// This is a symbol, which is a easier way of dealing with strings.
//-----------------------------------------------------------------------------
using UtlSymId_t = unsigned short;

constexpr inline UtlSymId_t UTL_INVAL_SYMBOL{(UtlSymId_t)~0};

class CUtlSymbol
{
public:
	// constructor, destructor
	constexpr CUtlSymbol() : m_Id(UTL_INVAL_SYMBOL) {}
	constexpr CUtlSymbol( UtlSymId_t id ) : m_Id(id) {}
	CUtlSymbol( const char* pStr );
	CUtlSymbol( CUtlSymbol const& sym )  = default;
	
	// operator=
	CUtlSymbol& operator=( CUtlSymbol const& src ) = default;
	
	// operator==
	[[nodiscard]] constexpr bool operator==( CUtlSymbol const& src ) const { return m_Id == src.m_Id; }
	[[nodiscard]] bool operator==( const char *pStr ) const;
	// dimhotepus: Compare with nullptr.
	[[nodiscard]] constexpr bool operator==( std::nullptr_t ) const { return m_Id == UTL_INVAL_SYMBOL; }
	// dimhotepus: Exact match for "sym == UTL_INVAL_SYMBOL". In C++20 the
	// rewritten operator==( CUtlSymbol ) (via implicit ctor) and the built-in
	// comparison (via conversion operator) were ambiguous (UtlStringMap.h).
	// Constrained to exactly UtlSymId_t so "sym == 0" keeps resolving as before.
	// No operator!=: C++20 rewrites != and the reversed order ("id == sym")
	// from this operator== only when no matching operator!= is declared
	// (P2468R2), else "UTL_INVAL_SYMBOL == sym" is ambiguous again.  C++17
	// compares "sym != id" and "id == sym" as built-in (conversion operator).
	template <typename T, std::enable_if_t<std::is_same_v<T, UtlSymId_t>, int> = 0>
	[[nodiscard]] constexpr bool operator==( T id ) const { return m_Id == id; }
	
	// Is valid?
	[[nodiscard]] constexpr bool IsValid() const { return m_Id != UTL_INVAL_SYMBOL; }
	
	// Gets at the symbol
	// dimhotepus: const on a by-value conversion result is ignored (-Wignored-qualifiers).
	[[nodiscard]] constexpr operator UtlSymId_t() const { return m_Id; }
	
	// Gets the string associated with the symbol
	[[nodiscard]] const char* String( ) const;

	// Modules can choose to disable the static symbol table so to prevent accidental use of them.
	static void DisableStaticSymbolTable();
		
protected:
	UtlSymId_t   m_Id;
		
	// Initializes the symbol table
	static void Initialize();
	
	// returns the current symbol table
	static CUtlSymbolTableMT* CurrTable();
		
	// The standard global symbol table
	static CUtlSymbolTableMT* s_pSymbolTable; 

	static bool s_bAllowStaticSymbolTable;

	friend class CCleanupUtlSymbolTable;
};

// dimhotepus: Comparisons with a symbol id resolve in both operand orders, in
// C++17 and C++20 (see CUtlSymbol::operator==( T id )).
static_assert( CUtlSymbol{ UtlSymId_t{ 1 } } == UtlSymId_t{ 1 } &&
	UtlSymId_t{ 1 } == CUtlSymbol{ UtlSymId_t{ 1 } },
	"Symbol equals its id in both orders." );
static_assert( CUtlSymbol{ UtlSymId_t{ 1 } } != UTL_INVAL_SYMBOL &&
	UTL_INVAL_SYMBOL != CUtlSymbol{ UtlSymId_t{ 1 } },
	"Valid symbol differs from the invalid id in both orders." );
static_assert( CUtlSymbol{} == UTL_INVAL_SYMBOL && UTL_INVAL_SYMBOL == CUtlSymbol{},
	"Default symbol is the invalid id in both orders." );


//-----------------------------------------------------------------------------
// CUtlSymbolTable:
// description:
//    This class defines a symbol table, which allows us to perform mappings
//    of strings to symbols and back. The symbol class itself contains
//    a static version of this class for creating global strings, but this
//    class can also be instanced to create local symbol tables.
//-----------------------------------------------------------------------------

class CUtlSymbolTable
{
public:
	// constructor, destructor
	CUtlSymbolTable( intp growSize = 0, intp initSize = 32, bool caseInsensitive = false );
	~CUtlSymbolTable();
	
	// Finds and/or creates a symbol based on the string
	CUtlSymbol AddString( const char* pString );

	// Finds the symbol for pString
	[[nodiscard]] CUtlSymbol Find( const char *pString ) const;
	
	// Look up the string associated with a particular symbol
	[[nodiscard]] const char *String( CUtlSymbol id ) const;
	
	// Remove all symbols in the table.
	void  RemoveAll();

	[[nodiscard]] unsigned short GetNumStrings() const
	{
		return m_Lookup.Count();
	}

protected:
	static constexpr inline unsigned short kInvalidPool = 0xFFFF;
	static constexpr inline unsigned short kInvalidOffset = 0xFFFF;

	class CStringPoolIndex
	{
	public:
		constexpr inline CStringPoolIndex() : CStringPoolIndex{0, 0} {}

		constexpr inline CStringPoolIndex( unsigned short iPool, unsigned short iOffset )
			: m_iPool{iPool}, m_iOffset{iOffset}
		{
		}

		[[nodiscard]] constexpr inline bool operator==( const CStringPoolIndex &other ) const
		{
			return m_iPool == other.m_iPool && m_iOffset == other.m_iOffset;
		}

		unsigned short m_iPool;		// Index into m_StringPools.
		unsigned short m_iOffset;	// Index into the string pool.
	};

	// Helper to store search string on the stack for safe thread access
	class CStringPoolIndexSearch : public CStringPoolIndex
	{
	public:
		constexpr CStringPoolIndexSearch( const char* pString )
			: CStringPoolIndex( kInvalidPool, kInvalidOffset ),
			m_pUserSearchString{ pString }
		{
		}
		const char* m_pUserSearchString;
	};

	class CLess
	{
	public:
		CLess( [[maybe_unused]] int ignored = 0 ) {} // permits default initialization to NULL in CUtlRBTree
		[[nodiscard]] constexpr bool operator!() const { return false; }
		[[nodiscard]] bool operator()( const CStringPoolIndex &left, const CStringPoolIndex &right ) const;
	};

	// Stores the symbol lookup
	class CTree : public CUtlRBTree<CStringPoolIndex, unsigned short, CLess>
	{
	public:
		CTree( intp growSize, intp initSize )
			: CUtlRBTree<CStringPoolIndex, unsigned short, CLess>( growSize, initSize ) {}
		friend class CUtlSymbolTable::CLess; // Needed to allow CLess to calculate pointer to symbol table
	};

	struct StringPool_t
	{	
		intp m_TotalLen;		// How large is 
		intp m_SpaceUsed;
		char m_Data[1];
	};

	CTree m_Lookup;
	bool m_bInsensitive;

	// stores the string data
	CUtlVector<StringPool_t*> m_StringPools;

private:
	intp FindPoolWithSpace( intp len ) const;
	const char* StringFromIndex( const CStringPoolIndex &index ) const;

	friend class CLess;
};

class CUtlSymbolTableMT : private CUtlSymbolTable
{
public:
	CUtlSymbolTableMT( intp growSize = 0, intp initSize = 32, bool caseInsensitive = false )
		: CUtlSymbolTable( growSize, initSize, caseInsensitive )
	{
	}

	CUtlSymbol AddString( const char* pString )
	{
		m_lock.LockForWrite();
		RunCodeAtScopeExit(m_lock.UnlockWrite());

		return CUtlSymbolTable::AddString( pString );
	}

	[[nodiscard]] CUtlSymbol Find( const char *pString ) const
	{
		m_lock.LockForRead();
		RunCodeAtScopeExit(m_lock.UnlockRead());

		return CUtlSymbolTable::Find( pString );
	}

	[[nodiscard]] const char *String( CUtlSymbol id ) const
	{
		m_lock.LockForRead();
		RunCodeAtScopeExit(m_lock.UnlockRead());

		return CUtlSymbolTable::String( id );
	}
	
private:
#if defined(_WIN32)
	mutable CThreadSpinRWLock m_lock;
#else
	mutable CThreadRWLock m_lock;
#endif
};



//-----------------------------------------------------------------------------
// CUtlFilenameSymbolTable:
// description:
//    This class defines a symbol table of individual filenames, stored more
//	  efficiently than a standard symbol table.  Internally filenames are broken
//	  up into file and path entries, and a file handle class allows convenient 
//	  access to these.
//-----------------------------------------------------------------------------

// The handle is a CUtlSymbol for the dirname and the same for the filename, the accessor
//  copies them into a static char buffer for return.
using FileNameHandle_t = void *;
#define FILENAMEHANDLE_INVALID nullptr

// Symbol table for more efficiently storing filenames by breaking paths and filenames apart.
// Refactored from BaseFileSystem.h
class CUtlFilenameSymbolTable
{
	// Internal representation of a FileHandle_t
	// If we get more than 64K filenames, we'll have to revisit...
	// Right now CUtlSymbol is a short, so this packs into an int/void * pointer size...
	struct FileNameHandleInternal_t
	{
		FileNameHandleInternal_t()
		{
			static_assert(sizeof(*this) == sizeof(void*));

			path = 0;
			file = 0;
		}

#ifdef PLATFORM_64BITS
		// Part before the final '/' character
		unsigned path;
		// Part after the final '/', including extension
		unsigned file;
#else
		// Part before the final '/' character
		unsigned short path;
		// Part after the final '/', including extension
		unsigned short file;
#endif
	};

	class HashTable;

public:
	CUtlFilenameSymbolTable();
	~CUtlFilenameSymbolTable();
	// dimhotepus: Forbid as noncopyable.
	CUtlFilenameSymbolTable( const CUtlFilenameSymbolTable & ) = delete;
	CUtlFilenameSymbolTable &operator=( const CUtlFilenameSymbolTable & ) = delete;
	FileNameHandle_t	FindOrAddFileName( const char *pFileName );
	[[nodiscard]] FileNameHandle_t FindFileName( const char *pFileName );
	intp				PathIndex(const FileNameHandle_t &handle) { return (( const FileNameHandleInternal_t * )&handle)->path; }
	bool				String( const FileNameHandle_t& handle, OUT_Z_CAP(buflen) char *buf, intp buflen );
	template<intp bufferSize>
	bool				String( const FileNameHandle_t& handle, OUT_Z_ARRAY char (&buf)[bufferSize] )
	{
		return String( handle, buf, bufferSize );
	}

	void				RemoveAll();

private:
	//CCountedStringPool	m_StringPool;
	HashTable* m_Strings;
	mutable CThreadSpinRWLock m_lock;
};


#endif // UTLSYMBOL_H
