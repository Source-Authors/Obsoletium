// Copyright Valve Corporation, All rights reserved.
//
// Placement construction / destruction helpers (Construct, CopyConstruct,
// MoveConstruct, Destruct).
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_CONSTRUCT_H_
#define SE_PUBLIC_TIER0_CONSTRUCT_H_

#include <cstddef>      // size_t
#include <cstring>      // memset
#include <new>          // placement new
#include <type_traits>
#include <utility>      // std::forward, std::move

//-----------------------------------------------------------------------------
// Methods to invoke the constructor, copy constructor, and destructor
//-----------------------------------------------------------------------------
template <class T>
inline T* Construct( T* pMemory )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T); //-V572
}

template <class T, typename ARG1>
inline T* Construct( T* pMemory, ARG1 a1 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1 )); //-V572
}

template <class T, typename ARG1, typename ARG2>
inline T* Construct( T* pMemory, ARG1 a1, ARG2 a2 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1, a2 )); //-V572
}

template <class T, typename ARG1, typename ARG2, typename ARG3>
inline T* Construct( T* pMemory, ARG1 a1, ARG2 a2, ARG3 a3 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1, a2, a3 )); //-V572
}

template <class T, typename ARG1, typename ARG2, typename ARG3, typename ARG4>
inline T* Construct( T* pMemory, ARG1 a1, ARG2 a2, ARG3 a3, ARG4 a4 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1, a2, a3, a4 )); //-V572
}

template <class T, typename ARG1, typename ARG2, typename ARG3, typename ARG4, typename ARG5>
inline T* Construct( T* pMemory, ARG1 a1, ARG2 a2, ARG3 a3, ARG4 a4, ARG5 a5 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1, a2, a3, a4, a5 )); //-V572
}

namespace s1_platform_detail
{
	// Placement-constructs T: uses T(args...) when such a constructor exists
	// (so initializer_list constructors can't hijack copies), otherwise falls
	// back to T{args...} for aggregates.
	template <typename T, typename... Args>
	[[nodiscard]] inline T* ConstructAt( T *pMemory, Args &&... args )
	{
		void *pRaw = const_cast<void *>( static_cast<const volatile void *>( pMemory ) );
		if constexpr ( std::is_constructible_v<T, Args &&...> )
			return ::new ( pRaw ) T( std::forward<Args>( args )... );
		else
			return ::new ( pRaw ) T{ std::forward<Args>( args )... };
	}
}

// dimhotepus: Returns T*.
template <typename T, typename... Args>
inline T* Construct( T *pMemory, Args &&... args )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, std::forward<Args>( args )... );
}

template <class T, class P>
[[deprecated("Use Construct")]] inline void ConstructOneArg( T* pMemory, P const& arg)
{
	::new( pMemory ) T(arg);
}

template <class T, class P1, class P2 >
[[deprecated("Use Construct")]] inline void ConstructTwoArg( T* pMemory, P1 const& arg1, P2 const& arg2)
{
	::new( pMemory ) T(arg1, arg2);
}

template <class T, class P1, class P2, class P3 >
[[deprecated("Use Construct")]] inline void ConstructThreeArg( T* pMemory, P1 const& arg1, P2 const& arg2, P3 const& arg3)
{
	::new( pMemory ) T(arg1, arg2, arg3);
}

// dimhotepus: Copies use T(src), never T{src}: brace-init prefers an
// initializer_list constructor over the copy constructor.
template <class T>
inline T* CopyConstruct( T* pMemory, T const& src )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, src );
}

// dimhotepus: Returns T*.
template <class T>
inline T* CopyConstruct( T* pMemory, T&& src )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, std::move( src ) );
}

// dimhotepus: Returns T*.
template <class T, typename... Args>
inline T* CopyConstruct( T* pMemory, Args&&... src )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, std::forward<Args>( src )... );
}

template <class T>
inline T* MoveConstruct( T* pMemory, T&& src )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, std::move( src ) );
}

template <class T>
inline void Destruct( T* pMemory )
{
	HINT( pMemory != nullptr );

	pMemory->~T();

#ifndef NDEBUG
	memset( reinterpret_cast<void*>( pMemory ), 0xDD, sizeof(T) );
#endif
}

// The above will error when binding to a type of: foo(*)[] -- there is no provision in c++ for knowing how many objects
// to destruct without preserving the count and calling the necessary destructors.
template <class T, size_t N>
inline void Destruct( T (*pMemory)[N] )
{
	// dimhotepus: Destruct in reverse order to construct.
	for ( size_t i = N; i-- > 0; )
	{
		(*pMemory)[i].~T();
	}

#ifndef NDEBUG
	memset( reinterpret_cast<void*>( pMemory ), 0xDD, sizeof(*pMemory) );
#endif
}

#endif  // !SE_PUBLIC_TIER0_CONSTRUCT_H_
