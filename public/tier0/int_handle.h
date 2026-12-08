// Copyright Valve Corporation, All rights reserved.
//
// Type-safe 16 / 32-bit integer handles (CIntHandle16 / CIntHandle32) and the
// DECLARE_HANDLE_16BIT / DECLARE_HANDLE_32BIT / DECLARE_POINTER_HANDLE /
// FORWARD_DECLARE_HANDLE macros.  Needs uint16 / uint32 from basetypes.h.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_INT_HANDLE_H_
#define SE_PUBLIC_TIER0_INT_HANDLE_H_

#include "basetypes.h"  // vec_t, uint16 / uint32 (included first is fine: guarded)

//-----------------------------------------------------------------------------
// Declares a type-safe handle type; you can't assign one handle to the next
//-----------------------------------------------------------------------------

// Typesafe 16-bit and 32-bit handles.
template< class HandleType >
class CBaseIntHandle
{
public:

	[[nodiscard]] inline bool			operator==( const CBaseIntHandle &other ) const	{ return m_Handle == other.m_Handle; }
	[[nodiscard]] inline bool			operator!=( const CBaseIntHandle &other ) const	{ return m_Handle != other.m_Handle; }

	// Only the code that doles out these handles should use these functions.
	// Everyone else should treat them as a transparent type.
	[[nodiscard]] inline HandleType	GetHandleValue() const				{ return m_Handle; }
	inline void			SetHandleValue( HandleType val )	{ m_Handle = val; }

	using HANDLE_TYPE = HandleType;

protected:

	HandleType	m_Handle;
};

template< class DummyType >
class CIntHandle16 : public CBaseIntHandle< uint16 >
{
public:
	inline CIntHandle16() = default;

	[[nodiscard]] static inline	CIntHandle16<DummyType> MakeHandle( HANDLE_TYPE val )
	{
		return CIntHandle16<DummyType>( val );
	}

protected:
	// dimhotepus: Mark explicit.
	explicit inline CIntHandle16( HANDLE_TYPE val )
	{
		m_Handle = val;
	}
};


template< class DummyType >
class CIntHandle32 : public CBaseIntHandle< uint32 >
{
public:
	inline			CIntHandle32() = default;

	[[nodiscard]] static inline	CIntHandle32<DummyType> MakeHandle( HANDLE_TYPE val )
	{
		return CIntHandle32<DummyType>( val );
	}

protected:
	// dimhotepus: Mark explicit.
	explicit inline CIntHandle32( HANDLE_TYPE val )
	{
		m_Handle = val;
	}
};


// NOTE: This macro is the same as windows uses; so don't change the guts of it
#define DECLARE_HANDLE_16BIT(name)	using name = CIntHandle16< struct name##__handle * >;
#define DECLARE_HANDLE_32BIT(name)	using name = CIntHandle32< struct name##__handle * >;

#define DECLARE_POINTER_HANDLE(name) struct name##__ { int unused; }; using name = struct name##__ *
#define FORWARD_DECLARE_HANDLE(name) using name = struct name##__ *

#endif  // !SE_PUBLIC_TIER0_INT_HANDLE_H_
