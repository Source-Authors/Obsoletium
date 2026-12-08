//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//
// A growable memory class.
//===========================================================================//

#ifndef UTLMEMORY_H
#define UTLMEMORY_H

#include <type_traits>
#include <cstring>

#include "tier0/dbg.h"
#include "tier0/platform.h"
#include "tier0/memalloc.h"

#include "mathlib/mathlib.h"

#include "tier0/memdbgon.h"


//-----------------------------------------------------------------------------


#ifdef UTLMEMORY_TRACK
#define UTLMEMORY_TRACK_ALLOC()		MemAlloc_RegisterAllocation( "Sum of all UtlMemory", 0, m_nAllocationCount * sizeof(T), m_nAllocationCount * sizeof(T), 0 )
#define UTLMEMORY_TRACK_FREE()		if ( !m_pMemory ) ; else MemAlloc_RegisterDeallocation( "Sum of all UtlMemory", 0, m_nAllocationCount * sizeof(T), m_nAllocationCount * sizeof(T), 0 )
#else
#define UTLMEMORY_TRACK_ALLOC()		((void)0)
#define UTLMEMORY_TRACK_FREE()		((void)0)
#endif


//-----------------------------------------------------------------------------
// The CUtlMemory class:
// A growable memory class which doubles in size by default.
//-----------------------------------------------------------------------------
template< class T, class I = intp >
class CUtlMemory
{
public:
	// constructor, destructor
	CUtlMemory( intp nGrowSize = 0, intp nInitSize = 0 );
	// dimhotepus: Sizes became intp, so the classic "CUtlMemory( 0, n )" was ambiguous
	// with the external-memory constructor (literal 0 converts to intp and to a
	// pointer equally well). Exact-int overload; other integer types are
	// unaffected (constrained, not a plain int overload).
	template <typename TIntSize, std::enable_if_t<std::is_same_v<TIntSize, int>, int> = 0>
	CUtlMemory( TIntSize nGrowSize, intp nInitSize = 0 ) : CUtlMemory( static_cast<intp>( nGrowSize ), nInitSize ) {}
	CUtlMemory( T* pMemory, intp numElements );
	CUtlMemory( const T* pMemory, intp numElements );
	~CUtlMemory();

	// Set the size by which the memory grows
	void Init( intp nGrowSize = 0, intp nInitSize = 0 );

	class Iterator_t
	{
	public:
		constexpr Iterator_t( I i ) : index( i ) {}
		I index;

		[[nodiscard]] constexpr bool operator==( const Iterator_t it ) const	{ return index == it.index; }
		[[nodiscard]] constexpr bool operator!=( const Iterator_t it ) const	{ return index != it.index; }
	};
	[[nodiscard]] Iterator_t First() const							{ return Iterator_t( IsIdxValid( 0 ) ? 0 : InvalidIndex() ); }
	[[nodiscard]] Iterator_t Next( const Iterator_t &it ) const		{ return Iterator_t( IsIdxValid( it.index + 1 ) ? it.index + 1 : InvalidIndex() ); }
	[[nodiscard]] I GetIndex( const Iterator_t &it ) const			{ return it.index; }
	[[nodiscard]] bool IsIdxAfter( I i, const Iterator_t &it ) const	{ return i > it.index; }
	[[nodiscard]] bool IsValidIterator( const Iterator_t &it ) const	{ return IsIdxValid( it.index ); }
	[[nodiscard]] constexpr Iterator_t InvalidIterator() const		{ return Iterator_t( InvalidIndex() ); }

	// element access
	[[nodiscard]] T& operator[]( I i );
	[[nodiscard]] const T& operator[]( I i ) const;
	[[nodiscard]] T& Element( I i );
	[[nodiscard]] const T& Element( I i ) const;

	// Can we use this index?
	[[nodiscard]] bool IsIdxValid( I i ) const;

	// Specify the invalid ('null') index that we'll only return on failure
	static constexpr I INVALID_INDEX = static_cast<I>(-1); // For use with COMPILE_TIME_ASSERT
	[[nodiscard]] static constexpr I InvalidIndex() { return INVALID_INDEX; }

	// Gets the base address (can change when adding elements!)
	[[nodiscard]] T* Base();
	[[nodiscard]] const T* Base() const;
	
	// STL compatible member functions. These allow easier use of std::sort
	// and they are forward compatible with the C++ 11 range-based for loops.
	[[nodiscard]] T* begin()					{ return Base(); }
	[[nodiscard]] const T* begin() const		{ return Base(); }
	[[nodiscard]] T* end()						{ return Base() + Count(); }
	[[nodiscard]] const T* end() const			{ return Base() + Count(); }

	// Attaches the buffer to external memory....
	void SetExternalBuffer( T* pMemory, intp numElements );
	void SetExternalBuffer( const T* pMemory, intp numElements );
	// Takes ownership of the passed memory, including freeing it when this buffer is destroyed.
	void AssumeMemory( T *pMemory, intp nSize );

	// Fast swap
	void Swap( CUtlMemory< T, I > &mem );

	// Switches the buffer from an external memory buffer to a reallocatable buffer
	// Will copy the current contents of the external buffer to the reallocatable buffer
	void ConvertToGrowableMemory( intp nGrowSize );

	// Size
	[[nodiscard]] intp NumAllocated() const;
	[[nodiscard]] intp Count() const;

	// Grows the memory, so that at least allocated + num elements are allocated
	void Grow( intp num = 1 );

	// Makes sure we've got at least this much memory
	void EnsureCapacity( intp num );

	// Memory deallocation
	void Purge();

	// Purge all but the given number of elements
	void Purge( intp numElements );

	// is the memory externally allocated?
	[[nodiscard]] bool IsExternallyAllocated() const;

	// is the memory read only?
	[[nodiscard]] bool IsReadOnly() const;

	// Set the size by which the memory grows
	void SetGrowSize( intp size );

protected:
	void ValidateGrowSize()
	{
	}

	enum
	{
		EXTERNAL_BUFFER_MARKER = -1,
		EXTERNAL_CONST_BUFFER_MARKER = -2,
	};

	T* m_pMemory;
	intp m_nAllocationCount;
	intp m_nGrowSize;
};


//-----------------------------------------------------------------------------
// The CUtlMemory class:
// A growable memory class which doubles in size by default.
//-----------------------------------------------------------------------------
template< class T, size_t SIZE, class I = intp >
class CUtlMemoryFixedGrowable : public CUtlMemory< T, I >
{
	using BaseClass = CUtlMemory<T, I>;

public:
	CUtlMemoryFixedGrowable( intp nGrowSize = 0, [[maybe_unused]] intp nInitSize = SIZE ) : BaseClass( reinterpret_cast<T*>( m_pFixedMemory ), SIZE )  //-V730 Buffer passed as pointer and not used in base ctor.
	{
		Assert( nInitSize == 0 || nInitSize == SIZE );
		m_nMallocGrowSize = nGrowSize;
	}

	// dimhotepus: Ensure Swap is not used as it causes issues.
	// The inherited CUtlMemory::Swap would exchange pointers to each other's
	// inline buffers, leaving both objects pointing at the wrong storage.
	void Swap( CUtlMemoryFixedGrowable & ) = delete;

	void Grow( intp nCount = 1 )
	{
		if ( this->IsExternallyAllocated() )
		{
			this->ConvertToGrowableMemory( m_nMallocGrowSize );
		}
		BaseClass::Grow( nCount );
	}

	void EnsureCapacity( intp num )
	{
		if ( CUtlMemory<T>::m_nAllocationCount >= num )
			return;

		if ( this->IsExternallyAllocated() )
		{
			// Can't grow a buffer whose memory was externally allocated 
			this->ConvertToGrowableMemory( m_nMallocGrowSize );
		}

		BaseClass::EnsureCapacity( num );
	}

private:
	intp m_nMallocGrowSize;
	// dimhotepus: Use raw storage so containers construct elements itself.
	// Raw storage: containers construct/destruct elements themselves. A T[SIZE]
	// array would default-construct SIZE objects up front and destroy them again
	// in our destructor, on top of whatever the container did.
	alignas( T ) unsigned char m_pFixedMemory[ SIZE * sizeof( T ) ];
};

//-----------------------------------------------------------------------------
// The CUtlMemoryFixed class:
// A fixed memory class
//-----------------------------------------------------------------------------
template< typename T, size_t SIZE, unsigned nAlignment = 0 >
class CUtlMemoryFixed
{
public:
	// constructor, destructor
	CUtlMemoryFixed( [[maybe_unused]] intp nGrowSize = 0, [[maybe_unused]] intp nInitSize = 0 )	{ Assert( nInitSize == 0 || nInitSize == SIZE ); 	} //-V730
	CUtlMemoryFixed( T* pMemory, intp numElements ) = delete;

	// Can we use this index?
	// Use unsigned math to improve performance
	[[nodiscard]] bool IsIdxValid( intp i ) const							{ return (size_t)i < SIZE; }

	// Specify the invalid ('null') index that we'll only return on failure
	static constexpr intp INVALID_INDEX = -1; // For use with COMPILE_TIME_ASSERT
	[[nodiscard]] static constexpr intp InvalidIndex() { return INVALID_INDEX; }

	// Gets the base address
	[[nodiscard]] T* Base()									{ if constexpr ( nAlignment == 0 ) return (T*)(&m_Memory[0]); else return (T*)AlignValue( &m_Memory[0], nAlignment ); } //-V106
	[[nodiscard]] const T* Base() const						{ if constexpr ( nAlignment == 0 ) return (T*)(&m_Memory[0]); else return (T*)AlignValue( &m_Memory[0], nAlignment ); } //-V106

	// element access
	// Use unsigned math and inlined checks to improve performance.
	[[nodiscard]] T& operator[]( intp i )								{ Assert( (size_t)i < SIZE ); return Base()[i];	}
	[[nodiscard]] const T& operator[]( intp i ) const					{ Assert( (size_t)i < SIZE ); return Base()[i];	}
	[[nodiscard]] T& Element( intp i )									{ Assert( (size_t)i < SIZE ); return Base()[i];	}
	[[nodiscard]] const T& Element( intp i ) const						{ Assert( (size_t)i < SIZE ); return Base()[i];	}

	// Attaches the buffer to external memory....
	void SetExternalBuffer( [[maybe_unused]] T* pMemory, [[maybe_unused]] intp numElements )	{ Assert( 0 ); }

	// Size
	[[nodiscard]] intp NumAllocated() const								{ return SIZE; }
	[[nodiscard]] intp Count() const									{ return SIZE; }

	// Grows the memory, so that at least allocated + num elements are allocated
	void Grow( [[maybe_unused]] intp num = 1 )								{ Assert( 0 ); }

	// Makes sure we've got at least this much memory
	void EnsureCapacity( [[maybe_unused]] intp num )							{ Assert( static_cast<size_t>(num) <= SIZE ); }

	// Memory deallocation
	void Purge()											{}

	// Purge all but the given number of elements (NOT IMPLEMENTED IN CUtlMemoryFixed)
	void Purge( [[maybe_unused]] intp numElements )							{ Assert( 0 ); }

	// is the memory externally allocated?
	[[nodiscard]] bool IsExternallyAllocated() const						{ return false; }

	// Set the size by which the memory grows
	void SetGrowSize( [[maybe_unused]] intp size )							{}

	class Iterator_t
	{
	public:
		constexpr Iterator_t( intp i ) : index( i ) {}
		intp index;
		[[nodiscard]] constexpr bool operator==( const Iterator_t it ) const	{ return index == it.index; }
		[[nodiscard]] constexpr bool operator!=( const Iterator_t it ) const	{ return index != it.index; }
	};
	[[nodiscard]] Iterator_t First() const							{ return Iterator_t( IsIdxValid( 0 ) ? 0 : InvalidIndex() ); }
	[[nodiscard]] Iterator_t Next( const Iterator_t &it ) const		{ return Iterator_t( IsIdxValid( it.index + 1 ) ? it.index + 1 : InvalidIndex() ); }
	[[nodiscard]] intp GetIndex( const Iterator_t &it ) const			{ return it.index; }
	[[nodiscard]] bool IsIdxAfter( intp i, const Iterator_t &it ) const { return i > it.index; }
	[[nodiscard]] bool IsValidIterator( const Iterator_t &it ) const	{ return IsIdxValid( it.index ); }
	[[nodiscard]] constexpr Iterator_t InvalidIterator() const		{ return Iterator_t( InvalidIndex() ); }

private:
	// dimhotepus: Use raw storage so containers construct elements itself.
	alignas( T ) char m_Memory[ SIZE*sizeof(T) + nAlignment ]; //-V104
};

#if defined(POSIX)
// From Chris Green: Memory is a little fuzzy but I believe this class did
//	something fishy with respect to msize and alignment that was OK under our
//	allocator, the glibc allocator, etc but not the valgrind one (which has no
//	padding because it detects all forms of head/tail overwrite, including
//	writing 1 byte past a 1 byte allocation).
#define REMEMBER_ALLOC_SIZE_FOR_VALGRIND 1
#endif

//-----------------------------------------------------------------------------
// The CUtlMemoryConservative class:
// A dynamic memory class that tries to minimize overhead (itself small, no custom grow factor)
//-----------------------------------------------------------------------------
template< typename T >
class CUtlMemoryConservative
{

public:
	// constructor, destructor
	CUtlMemoryConservative( [[maybe_unused]] intp nGrowSize = 0, [[maybe_unused]] intp nInitSize = 0 ) : m_pMemory( NULL )
	{
		m_nCurAllocSize = 0;
	}
	CUtlMemoryConservative( T* pMemory, intp numElements ) = delete;
	~CUtlMemoryConservative()								{ free( m_pMemory ); }

	// Can we use this index?
	[[nodiscard]] bool IsIdxValid( intp i ) const			{ return ( IsDebug() ) ? ( i >= 0 && i < NumAllocated() ) : ( i >= 0 ); }
	[[nodiscard]] static intp InvalidIndex()				{ return -1; }

	// Gets the base address
	[[nodiscard]] T* Base()									{ return m_pMemory; }
	[[nodiscard]] const T* Base() const						{ return m_pMemory; }

	// element access
	[[nodiscard]] T& operator[]( intp i )					{ Assert( IsIdxValid(i) ); return Base()[i];	}
	[[nodiscard]] const T& operator[]( intp i ) const		{ Assert( IsIdxValid(i) ); return Base()[i];	}
	[[nodiscard]] T& Element( intp i )						{ Assert( IsIdxValid(i) ); return Base()[i];	}
	[[nodiscard]] const T& Element( intp i ) const			{ Assert( IsIdxValid(i) ); return Base()[i];	}

	// Attaches the buffer to external memory....
	void SetExternalBuffer( [[maybe_unused]] T* pMemory, [[maybe_unused]] intp numElements )	{ Assert( 0 ); }

	// Size
	FORCEINLINE void RememberAllocSize( size_t sz )
	{
		m_nCurAllocSize = sz;
	}

	[[nodiscard]] size_t AllocSize( ) const
	{
		return m_nCurAllocSize;
	}

	[[nodiscard]] intp NumAllocated() const
	{
		return AllocSize() / sizeof( T );
	}
	[[nodiscard]] intp Count() const
	{
		return NumAllocated();
	}

	FORCEINLINE void ReAlloc( size_t sz )
	{
		m_pMemory = static_cast<T*>( realloc( m_pMemory, sz ) );
		RememberAllocSize( sz );
	}
	// Grows the memory, so that at least allocated + num elements are allocated
	void Grow( intp num = 1 )
	{
		intp nCurN = NumAllocated();
		ReAlloc( ( nCurN + num ) * sizeof( T ) );
	}

	// Makes sure we've got at least this much memory
	void EnsureCapacity( intp num )
	{
		size_t nSize = sizeof( T ) * MAX( num, Count() );
		ReAlloc( nSize );
	}

	// Memory deallocation
	void Purge()
	{
		free( m_pMemory ); 
		RememberAllocSize( 0 );
		m_pMemory = NULL; 
	}

	// Purge all but the given number of elements
	void Purge( intp numElements )							{ ReAlloc( numElements * sizeof(T) ); }

	// is the memory externally allocated?
	[[nodiscard]] bool IsExternallyAllocated() const						{ return false; }

	// Set the size by which the memory grows
	void SetGrowSize( [[maybe_unused]] intp size )							{}

	class Iterator_t
	{
	public:
		constexpr Iterator_t( intp i, intp _limit ) : index( i ), limit( _limit ) {}
		intp index;
		intp limit;
		[[nodiscard]] constexpr bool operator==( const Iterator_t it ) const	{ return index == it.index; }
		[[nodiscard]] constexpr bool operator!=( const Iterator_t it ) const	{ return index != it.index; }
	};
	[[nodiscard]] Iterator_t First() const							{ intp limit = NumAllocated(); return Iterator_t( limit ? 0 : InvalidIndex(), limit ); }
	[[nodiscard]] Iterator_t Next( const Iterator_t &it ) const		{ return Iterator_t( ( it.index + 1 < it.limit ) ? it.index + 1 : InvalidIndex(), it.limit ); }
	[[nodiscard]] intp GetIndex( const Iterator_t &it ) const			{ return it.index; }
	[[nodiscard]] bool IsIdxAfter( intp i, const Iterator_t &it ) const { return i > it.index; }
	[[nodiscard]] bool IsValidIterator( const Iterator_t &it ) const	{ return IsIdxValid( it.index ) && ( it.index < it.limit ); }
	[[nodiscard]] constexpr Iterator_t InvalidIterator() const		{ return Iterator_t( InvalidIndex(), 0 ); }

private:
	T *m_pMemory;
	size_t m_nCurAllocSize;
};


//-----------------------------------------------------------------------------
// constructor, destructor
//-----------------------------------------------------------------------------

template< class T, class I >
CUtlMemory<T,I>::CUtlMemory( intp nGrowSize, intp nInitAllocationCount ) : m_pMemory(nullptr), 
	m_nAllocationCount( nInitAllocationCount ), m_nGrowSize( nGrowSize )
{
	ValidateGrowSize();
	Assert( nGrowSize >= 0 );
	if (m_nAllocationCount)
	{
		UTLMEMORY_TRACK_ALLOC();
		MEM_ALLOC_CREDIT_CLASS();
		m_pMemory = static_cast<T*>( malloc( m_nAllocationCount * sizeof(T) ) );
	}
}

template< class T, class I >
CUtlMemory<T,I>::CUtlMemory( T* pMemory, intp numElements ) : m_pMemory(pMemory),
	m_nAllocationCount( numElements )
{
	// Special marker indicating externally supplied modifyable memory
	m_nGrowSize = EXTERNAL_BUFFER_MARKER;
}

template< class T, class I >
CUtlMemory<T,I>::CUtlMemory( const T* pMemory, intp numElements ) : m_pMemory( (T*)pMemory ),
	m_nAllocationCount( numElements )
{
	// Special marker indicating externally supplied modifyable memory
	m_nGrowSize = EXTERNAL_CONST_BUFFER_MARKER;
}

template< class T, class I >
CUtlMemory<T,I>::~CUtlMemory()
{
	Purge();
}

template< class T, class I >
void CUtlMemory<T,I>::Init( intp nGrowSize /*= 0*/, intp nInitSize /*= 0*/ )
{
	Purge();

	m_nGrowSize = nGrowSize;
	m_nAllocationCount = nInitSize;
	ValidateGrowSize();
	Assert( nGrowSize >= 0 );
	if (m_nAllocationCount)
	{
		UTLMEMORY_TRACK_ALLOC();
		MEM_ALLOC_CREDIT_CLASS();
		m_pMemory = static_cast<T*>( malloc( m_nAllocationCount * sizeof(T) ) );
	}
}

//-----------------------------------------------------------------------------
// Fast swap
//-----------------------------------------------------------------------------
template< class T, class I >
void CUtlMemory<T,I>::Swap( CUtlMemory<T,I> &mem )
{
	V_swap( m_nGrowSize, mem.m_nGrowSize );
	V_swap( m_pMemory, mem.m_pMemory );
	V_swap( m_nAllocationCount, mem.m_nAllocationCount );
}


//-----------------------------------------------------------------------------
// Switches the buffer from an external memory buffer to a reallocatable buffer
//-----------------------------------------------------------------------------
template< class T, class I >
void CUtlMemory<T,I>::ConvertToGrowableMemory( intp nGrowSize )
{
	if ( !IsExternallyAllocated() )
		return;

	m_nGrowSize = nGrowSize;
	// dimhotepus: > 0, signed count may be negative for compiler, memcpy size then "exceeds maximum
	// object size" (GCC -O2 -Wstringop-overflow).
	if (m_nAllocationCount > 0)
	{
		UTLMEMORY_TRACK_ALLOC();
		MEM_ALLOC_CREDIT_CLASS();

		const size_t nNumBytes = static_cast<size_t>( m_nAllocationCount ) * sizeof(T);
		T *pMemory = static_cast<T*>( malloc( nNumBytes ) );
		memcpy( pMemory, m_pMemory, nNumBytes ); 
		m_pMemory = pMemory;
	}
	else
	{
		m_pMemory = nullptr;
	}
}


//-----------------------------------------------------------------------------
// Attaches the buffer to external memory....
//-----------------------------------------------------------------------------
template< class T, class I >
void CUtlMemory<T,I>::SetExternalBuffer( T* pMemory, intp numElements )
{
	// Blow away any existing allocated memory
	Purge();

	m_pMemory = pMemory;
	m_nAllocationCount = numElements;

	// Indicate that we don't own the memory
	m_nGrowSize = EXTERNAL_BUFFER_MARKER;
}

template< class T, class I >
void CUtlMemory<T,I>::SetExternalBuffer( const T* pMemory, intp numElements )
{
	// Blow away any existing allocated memory
	Purge();

	m_pMemory = const_cast<T*>( pMemory );
	m_nAllocationCount = numElements;

	// Indicate that we don't own the memory
	m_nGrowSize = EXTERNAL_CONST_BUFFER_MARKER;
}

template< class T, class I >
void CUtlMemory<T,I>::AssumeMemory( T* pMemory, intp numElements )
{
	// Blow away any existing allocated memory
	Purge();

	// Simply take the pointer but don't mark us as external
	m_pMemory = pMemory;
	m_nAllocationCount = numElements;
}


//-----------------------------------------------------------------------------
// element access
//-----------------------------------------------------------------------------
template< class T, class I >
inline T& CUtlMemory<T,I>::operator[]( I i )
{
	// Avoid function calls in the asserts to improve debug build performance
	Assert( m_nGrowSize != EXTERNAL_CONST_BUFFER_MARKER ); //Assert( !IsReadOnly() );
	Assert( static_cast<uintp>( i ) < static_cast<uintp>( m_nAllocationCount ) );
	return m_pMemory[static_cast<uintp>( i )];
}

template< class T, class I >
inline const T& CUtlMemory<T,I>::operator[]( I i ) const
{
	// Avoid function calls in the asserts to improve debug build performance
	Assert( static_cast<uintp>( i ) < static_cast<uintp>( m_nAllocationCount ) );
	return m_pMemory[static_cast<uintp>( i )];
}

template< class T, class I >
inline T& CUtlMemory<T,I>::Element( I i )
{
	// Avoid function calls in the asserts to improve debug build performance
	Assert( m_nGrowSize != EXTERNAL_CONST_BUFFER_MARKER ); //Assert( !IsReadOnly() );
	Assert( static_cast<uintp>( i ) < static_cast<uintp>( m_nAllocationCount ) );
	return m_pMemory[static_cast<uintp>( i )];
}

template< class T, class I >
inline const T& CUtlMemory<T,I>::Element( I i ) const
{
	// Avoid function calls in the asserts to improve debug build performance
	Assert( static_cast<uintp>( i ) < static_cast<uintp>( m_nAllocationCount ) );
	return m_pMemory[static_cast<uintp>( i )];
}


//-----------------------------------------------------------------------------
// is the memory externally allocated?
//-----------------------------------------------------------------------------
template< class T, class I >
bool CUtlMemory<T,I>::IsExternallyAllocated() const
{
	return (m_nGrowSize < 0);
}


//-----------------------------------------------------------------------------
// is the memory read only?
//-----------------------------------------------------------------------------
template< class T, class I >
bool CUtlMemory<T,I>::IsReadOnly() const
{
	return (m_nGrowSize == EXTERNAL_CONST_BUFFER_MARKER);
}


template< class T, class I >
void CUtlMemory<T,I>::SetGrowSize( intp nSize )
{
	Assert( !IsExternallyAllocated() );
	Assert( nSize >= 0 );
	m_nGrowSize = nSize;
	ValidateGrowSize();
}


//-----------------------------------------------------------------------------
// Gets the base address (can change when adding elements!)
//-----------------------------------------------------------------------------
template< class T, class I >
inline T* CUtlMemory<T,I>::Base()
{
	Assert( !IsReadOnly() );
	return m_pMemory;
}

template< class T, class I >
inline const T *CUtlMemory<T,I>::Base() const
{
	return m_pMemory;
}


//-----------------------------------------------------------------------------
// Size
//-----------------------------------------------------------------------------
template< class T, class I >
inline intp CUtlMemory<T,I>::NumAllocated() const
{
	return m_nAllocationCount;
}

template< class T, class I >
inline intp CUtlMemory<T,I>::Count() const
{
	return m_nAllocationCount;
}


//-----------------------------------------------------------------------------
// Is element index valid?
//-----------------------------------------------------------------------------
template< class T, class I >
inline bool CUtlMemory<T,I>::IsIdxValid( I i ) const
{
	// If we always cast 'i' and 'm_nAllocationCount' to unsigned then we can
	// do our range checking with a single comparison instead of two. This gives
	// a modest speedup in debug builds.
	return static_cast<uintp>( i ) < static_cast<uintp>( m_nAllocationCount );
}

//-----------------------------------------------------------------------------
// Grows the memory
//-----------------------------------------------------------------------------
[[nodiscard]] constexpr inline intp UtlMemory_CalcNewAllocationCount( intp nAllocationCount, intp nGrowSize, intp nNewSize, intp nBytesItem )
{
	if ( nGrowSize )
	{ 
		nAllocationCount = ((1 + ((nNewSize - 1) / nGrowSize)) * nGrowSize);
	}
	else 
	{
		if ( !nAllocationCount )
		{
			// Compute an allocation which is at least as big as a cache line...
			// dimhotepus: Actually cache line size on modern CPUs (2010+) is 64 bytes, but it allocates too much.
			nAllocationCount = (31 + nBytesItem) / nBytesItem;
		}

		while (nAllocationCount < nNewSize)
		{
			nAllocationCount *= 2;
		}
	}

	return nAllocationCount;
}

template< class T, class I >
void CUtlMemory<T,I>::Grow( intp num )
{
	Assert( num > 0 );

	if ( IsExternallyAllocated() )
	{
		// Can't grow a buffer whose memory was externally allocated 
		Assert(0);
		return;
	}

	// Make sure we have at least numallocated + num allocations.
	// Use the grow rules specified for this memory (in m_nGrowSize)
	intp nAllocationRequested = m_nAllocationCount + num;

	UTLMEMORY_TRACK_FREE();

	intp nNewAllocationCount = UtlMemory_CalcNewAllocationCount( m_nAllocationCount, m_nGrowSize, nAllocationRequested, sizeof(T) );

	// if m_nAllocationRequested wraps index type I, recalculate
	if ( nNewAllocationCount < nAllocationRequested )
	{
		if ( nNewAllocationCount == 0 && ( intp )( I )( nNewAllocationCount - 1 ) >= nAllocationRequested )
		{
			--nNewAllocationCount; // deal w/ the common case of m_nAllocationCount == MAX_USHORT + 1
		}
		else
		{
			if ( ( intp )( I )nAllocationRequested != nAllocationRequested )
			{
				// we've been asked to grow memory to a size s.t. the index type can't address the requested amount of memory
				Assert( 0 );
				return;
			}
			while ( ( intp )( I )nNewAllocationCount < nAllocationRequested )
			{
				nNewAllocationCount = ( nNewAllocationCount + nAllocationRequested ) / 2;
			}
		}
	}

	m_nAllocationCount = nNewAllocationCount;

	UTLMEMORY_TRACK_ALLOC();

	if (m_pMemory)
	{
		MEM_ALLOC_CREDIT_CLASS();
		m_pMemory = static_cast<T*>( realloc( m_pMemory, m_nAllocationCount * sizeof(T) ) );
		Assert( m_pMemory );
	}
	else
	{
		MEM_ALLOC_CREDIT_CLASS();
		m_pMemory = static_cast<T*>( malloc( m_nAllocationCount * sizeof(T) ) );
		Assert( m_pMemory );
	}
}


//-----------------------------------------------------------------------------
// Makes sure we've got at least this much memory
//-----------------------------------------------------------------------------
template< class T, class I >
inline void CUtlMemory<T,I>::EnsureCapacity( intp num )
{
	if (m_nAllocationCount >= num)
		return;

	if ( IsExternallyAllocated() )
	{
		// Can't grow a buffer whose memory was externally allocated 
		Assert(0);
		return;
	}

	UTLMEMORY_TRACK_FREE();

	m_nAllocationCount = num;

	UTLMEMORY_TRACK_ALLOC();

	if (m_pMemory)
	{
		MEM_ALLOC_CREDIT_CLASS();
		m_pMemory = static_cast<T*>( realloc( m_pMemory, m_nAllocationCount * sizeof(T) ) );
	}
	else
	{
		MEM_ALLOC_CREDIT_CLASS();
		m_pMemory = static_cast<T*>( malloc( m_nAllocationCount * sizeof(T) ) );
	}
}


//-----------------------------------------------------------------------------
// Memory deallocation
//-----------------------------------------------------------------------------
template< class T, class I >
void CUtlMemory<T,I>::Purge()
{
	if ( !IsExternallyAllocated() )
	{
		if (m_pMemory)
		{
			UTLMEMORY_TRACK_FREE();
			free( m_pMemory );
			m_pMemory = nullptr;
		}
		m_nAllocationCount = 0;
	}
}

template< class T, class I >
void CUtlMemory<T,I>::Purge( intp numElements )
{
	Assert( numElements >= 0 );

	if( numElements > m_nAllocationCount )
	{
		// Ensure this isn't a grow request in disguise.
		Assert( numElements <= m_nAllocationCount ); //-V547
		return;
	}

	// If we have zero elements, simply do a purge:
	if( numElements == 0 )
	{
		Purge();
		return;
	}

	if ( IsExternallyAllocated() )
	{
		// Can't shrink a buffer whose memory was externally allocated, fail silently like purge 
		return;
	}

	// If the number of elements is the same as the allocation count, we are done.
	if( numElements == m_nAllocationCount )
	{
		return;
	}


	if( !m_pMemory )
	{
		// Allocation count is non zero, but memory is null.
		Assert( m_pMemory );
		return;
	}

	UTLMEMORY_TRACK_FREE();

	m_nAllocationCount = numElements;
	
	UTLMEMORY_TRACK_ALLOC();

	// Allocation count > 0, shrink it down.
	MEM_ALLOC_CREDIT_CLASS();
	m_pMemory = static_cast<T*>( realloc( m_pMemory, m_nAllocationCount * sizeof(T) ) );
}

//-----------------------------------------------------------------------------
// The CUtlMemory class:
// A growable memory class which doubles in size by default.
//-----------------------------------------------------------------------------
template< class T, unsigned nAlignment >
class CUtlMemoryAligned	: public CUtlMemory<T>
{
public:
	// constructor, destructor
	CUtlMemoryAligned( intp nGrowSize = 0, intp nInitSize = 0 );
	CUtlMemoryAligned( T* pMemory, intp numElements );
	CUtlMemoryAligned( const T* pMemory, intp numElements );
	~CUtlMemoryAligned();

	// Attaches the buffer to external memory....
	void SetExternalBuffer( T* pMemory, intp numElements );
	void SetExternalBuffer( const T* pMemory, intp numElements );

	// Grows the memory, so that at least allocated + num elements are allocated
	void Grow( intp num = 1 );

	// Makes sure we've got at least this much memory
	void EnsureCapacity( intp num );

	// Memory deallocation
	void Purge();

	// Purge all but the given number of elements (NOT IMPLEMENTED IN CUtlMemoryAligned)
	void Purge( [[maybe_unused]] intp numElements )	{ Assert( 0 ); }

private:
	void *Align( const void *pAddr );
};


//-----------------------------------------------------------------------------
// Aligns a pointer
//-----------------------------------------------------------------------------
template< class T, unsigned nAlignment >
void *CUtlMemoryAligned<T, nAlignment>::Align( const void *pAddr )
{
	constexpr size_t nAlignmentMask = nAlignment - 1; //-V101
	return (void*)( ((size_t)pAddr + nAlignmentMask) & (~nAlignmentMask) );
}


//-----------------------------------------------------------------------------
// constructor, destructor
//-----------------------------------------------------------------------------
template< class T, unsigned nAlignment >
CUtlMemoryAligned<T, nAlignment>::CUtlMemoryAligned( intp nGrowSize, intp nInitAllocationCount )
{
	CUtlMemory<T>::m_pMemory = 0; 
	CUtlMemory<T>::m_nAllocationCount = nInitAllocationCount;
	CUtlMemory<T>::m_nGrowSize = nGrowSize;
	this->ValidateGrowSize();

	// Alignment must be a power of two
	COMPILE_TIME_ASSERT( (nAlignment & (nAlignment-1)) == 0 );
	Assert( (nGrowSize >= 0) && (nGrowSize != CUtlMemory<T>::EXTERNAL_BUFFER_MARKER) );
	if ( CUtlMemory<T>::m_nAllocationCount )
	{
		UTLMEMORY_TRACK_ALLOC();
		MEM_ALLOC_CREDIT_CLASS();
		// dimhotepus: Must match MemAlloc_ReallocAligned / MemAlloc_FreeAligned used by Grow / Purge.
		CUtlMemory<T>::m_pMemory = static_cast<T*>( MemAlloc_AllocAligned( nInitAllocationCount * sizeof(T), nAlignment ) ); //-V106
	}
}

template< class T, unsigned nAlignment >
CUtlMemoryAligned<T, nAlignment>::CUtlMemoryAligned( T* pMemory, intp numElements )
{
	// Special marker indicating externally supplied memory
	CUtlMemory<T>::m_nGrowSize = CUtlMemory<T>::EXTERNAL_BUFFER_MARKER;

	CUtlMemory<T>::m_pMemory = static_cast<T*>( Align( pMemory ) );
	CUtlMemory<T>::m_nAllocationCount = ( (intp)(pMemory + numElements) - (intp)CUtlMemory<T>::m_pMemory ) / sizeof(T);
}

template< class T, unsigned nAlignment >
CUtlMemoryAligned<T, nAlignment>::CUtlMemoryAligned( const T* pMemory, intp numElements )
{
	// Special marker indicating externally supplied memory
	CUtlMemory<T>::m_nGrowSize = CUtlMemory<T>::EXTERNAL_CONST_BUFFER_MARKER;

	CUtlMemory<T>::m_pMemory = static_cast<T*>( Align( pMemory ) );
	CUtlMemory<T>::m_nAllocationCount = ( (intp)(pMemory + numElements) - (intp)CUtlMemory<T>::m_pMemory ) / sizeof(T);
}

template< class T, unsigned nAlignment >
CUtlMemoryAligned<T, nAlignment>::~CUtlMemoryAligned()
{
	Purge();
}


//-----------------------------------------------------------------------------
// Attaches the buffer to external memory....
//-----------------------------------------------------------------------------
template< class T, unsigned nAlignment >
void CUtlMemoryAligned<T, nAlignment>::SetExternalBuffer( T* pMemory, intp numElements )
{
	// Blow away any existing allocated memory
	Purge();

	CUtlMemory<T>::m_pMemory = static_cast<T*>( Align( pMemory ) );
	CUtlMemory<T>::m_nAllocationCount = ( (intp)(pMemory + numElements) - (intp)CUtlMemory<T>::m_pMemory ) / sizeof(T);

	// Indicate that we don't own the memory
	CUtlMemory<T>::m_nGrowSize = CUtlMemory<T>::EXTERNAL_BUFFER_MARKER;
}

template< class T, unsigned nAlignment >
void CUtlMemoryAligned<T, nAlignment>::SetExternalBuffer( const T* pMemory, intp numElements )
{
	// Blow away any existing allocated memory
	Purge();

	CUtlMemory<T>::m_pMemory = static_cast<T*>( Align( pMemory ) );
	CUtlMemory<T>::m_nAllocationCount = ( (intp)(pMemory + numElements) - (intp)CUtlMemory<T>::m_pMemory ) / sizeof(T);

	// Indicate that we don't own the memory
	CUtlMemory<T>::m_nGrowSize = CUtlMemory<T>::EXTERNAL_CONST_BUFFER_MARKER;
}


//-----------------------------------------------------------------------------
// Grows the memory
//-----------------------------------------------------------------------------
template< class T, unsigned nAlignment >
void CUtlMemoryAligned<T, nAlignment>::Grow( intp num )
{
	Assert( num > 0 );

	if ( this->IsExternallyAllocated() )
	{
		// Can't grow a buffer whose memory was externally allocated 
		Assert(0);
		return;
	}

	UTLMEMORY_TRACK_FREE();

	// Make sure we have at least numallocated + num allocations.
	// Use the grow rules specified for this memory (in m_nGrowSize)
	intp nAllocationRequested = CUtlMemory<T>::m_nAllocationCount + num;

	CUtlMemory<T>::m_nAllocationCount = UtlMemory_CalcNewAllocationCount( CUtlMemory<T>::m_nAllocationCount, CUtlMemory<T>::m_nGrowSize, nAllocationRequested, sizeof(T) );

	UTLMEMORY_TRACK_ALLOC();

	if ( CUtlMemory<T>::m_pMemory )
	{
		MEM_ALLOC_CREDIT_CLASS();
		CUtlMemory<T>::m_pMemory = static_cast<T*>( MemAlloc_ReallocAligned( CUtlMemory<T>::m_pMemory, CUtlMemory<T>::m_nAllocationCount * sizeof(T), nAlignment ) ); //-V106
		Assert( CUtlMemory<T>::m_pMemory );
	}
	else
	{
		MEM_ALLOC_CREDIT_CLASS();
		CUtlMemory<T>::m_pMemory = static_cast<T*>( MemAlloc_AllocAligned( CUtlMemory<T>::m_nAllocationCount * sizeof(T), nAlignment ) ); //-V106
		Assert( CUtlMemory<T>::m_pMemory );
	}
}


//-----------------------------------------------------------------------------
// Makes sure we've got at least this much memory
//-----------------------------------------------------------------------------
template< class T, unsigned nAlignment >
inline void CUtlMemoryAligned<T, nAlignment>::EnsureCapacity( intp num )
{
	if ( CUtlMemory<T>::m_nAllocationCount >= num )
		return;

	if ( this->IsExternallyAllocated() )
	{
		// Can't grow a buffer whose memory was externally allocated 
		Assert(0);
		return;
	}

	UTLMEMORY_TRACK_FREE();

	CUtlMemory<T>::m_nAllocationCount = num;

	UTLMEMORY_TRACK_ALLOC();

	if ( CUtlMemory<T>::m_pMemory )
	{
		MEM_ALLOC_CREDIT_CLASS();
		CUtlMemory<T>::m_pMemory = static_cast<T*>( MemAlloc_ReallocAligned( CUtlMemory<T>::m_pMemory, CUtlMemory<T>::m_nAllocationCount * sizeof(T), nAlignment ) ); //-V106
	}
	else
	{
		MEM_ALLOC_CREDIT_CLASS();
		CUtlMemory<T>::m_pMemory = static_cast<T*>( MemAlloc_AllocAligned( CUtlMemory<T>::m_nAllocationCount * sizeof(T), nAlignment ) ); //-V106
	}
}


//-----------------------------------------------------------------------------
// Memory deallocation
//-----------------------------------------------------------------------------
template< class T, unsigned nAlignment >
void CUtlMemoryAligned<T, nAlignment>::Purge()
{
	if ( !this->IsExternallyAllocated() )
	{
		if ( CUtlMemory<T>::m_pMemory )
		{
			UTLMEMORY_TRACK_FREE();
			MemAlloc_FreeAligned( CUtlMemory<T>::m_pMemory );
			CUtlMemory<T>::m_pMemory = nullptr;
		}
		CUtlMemory<T>::m_nAllocationCount = 0;
	}
}

#include "tier0/memdbgoff.h"

#endif // UTLMEMORY_H
