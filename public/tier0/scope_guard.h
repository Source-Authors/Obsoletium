// Copyright Valve Corporation, All rights reserved.
//
// Scope exit guards: RunCodeAtScopeExit / RunLambdaAtScopeExit (+ Opt variants).
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_SCOPE_GUARD_H_
#define SE_PUBLIC_TIER0_SCOPE_GUARD_H_

#include "basetypes.h"  // UNIQUE_ID

#include <utility>      // std::move

// dimhotepus: TF2 backport.
// misyl: Shamelessly nicked from Source 2 =)
//
//--------------------------------------------------------------------------------------------------
// RunCodeAtScopeExit
//
// Example:
//	int *x = new int;
//	RunCodeAtScopeExit( delete x )
//--------------------------------------------------------------------------------------------------
template <typename LambdaType>
class CScopeGuardLambdaImpl
{
public:
	explicit CScopeGuardLambdaImpl( LambdaType&& lambda ) : m_lambda( std::move( lambda ) ) { }
	explicit CScopeGuardLambdaImpl( const LambdaType& lambda ) : m_lambda( lambda ) { }
	~CScopeGuardLambdaImpl() { m_lambda(); }

	// dimhotepus: A copy would run the lambda twice.  C++17 guaranteed copy
	// elision means MakeScopeGuardLambda doesn't need these.
	CScopeGuardLambdaImpl( const CScopeGuardLambdaImpl& ) = delete;
	CScopeGuardLambdaImpl& operator=( const CScopeGuardLambdaImpl& ) = delete;
private:
	LambdaType m_lambda;
};

//--------------------------------------------------------------------------------------------------
// RunCodeAtScopeExitOpt
//
// Example:
//	if ( flag ) Lock();
//	RunCodeAtScopeExitOpt( flag, Unlock() )
//--------------------------------------------------------------------------------------------------
template <typename LambdaType>
class CScopeGuardLambdaImplOpt
{
public:
	CScopeGuardLambdaImplOpt( bool do_invoke, LambdaType&& lambda )
		: m_lambda( std::move( lambda ) ), m_do_invoke( do_invoke ) { }
	CScopeGuardLambdaImplOpt( bool do_invoke, const LambdaType& lambda )
		: m_lambda( lambda ), m_do_invoke( do_invoke ) { }
	~CScopeGuardLambdaImplOpt() { if ( m_do_invoke ) { m_lambda(); } }

	// dimhotepus: A copy would run the lambda twice.  C++17 guaranteed copy
	// elision means MakeScopeGuardLambda doesn't need these.
	CScopeGuardLambdaImplOpt( const CScopeGuardLambdaImplOpt& ) = delete;
	CScopeGuardLambdaImplOpt& operator=( const CScopeGuardLambdaImplOpt& ) = delete;
private:
	LambdaType m_lambda;
	const bool m_do_invoke;
};

//--------------------------------------------------------------------------------------------------
template <typename LambdaType>
[[nodiscard]] CScopeGuardLambdaImpl< std::decay_t<LambdaType> > MakeScopeGuardLambda( LambdaType &&lambda )
{
	return CScopeGuardLambdaImpl< std::decay_t<LambdaType> >( std::forward<LambdaType>( lambda ) );
}

template <typename LambdaType>
[[nodiscard]] CScopeGuardLambdaImplOpt< std::decay_t<LambdaType> > MakeScopeGuardLambdaOpt( bool do_invoke, LambdaType &&lambda )
{
	return CScopeGuardLambdaImplOpt< std::decay_t<LambdaType> >( do_invoke, std::forward<LambdaType>( lambda ) );
}

//--------------------------------------------------------------------------------------------------
#define RunLambdaAtScopeExit2( VarName, ... )		[[maybe_unused]] const auto VarName( MakeScopeGuardLambda( __VA_ARGS__ ) )
#define RunLambdaAtScopeExit( ... )					RunLambdaAtScopeExit2( UNIQUE_ID, __VA_ARGS__ )
#define RunCodeAtScopeExit( ... )					RunLambdaAtScopeExit( [&]() { __VA_ARGS__ ; } )

#define RunLambdaAtScopeExit2Opt( VarName, do_invoke, ... )		[[maybe_unused]] const auto VarName( MakeScopeGuardLambdaOpt( do_invoke, __VA_ARGS__ ) )
#define RunLambdaAtScopeExitOpt( do_invoke, ... )		RunLambdaAtScopeExit2Opt( UNIQUE_ID, do_invoke, __VA_ARGS__ )
#define RunCodeAtScopeExitOpt( do_invoke, ... )			RunLambdaAtScopeExitOpt( do_invoke, [&]() { __VA_ARGS__ ; } )

#endif  // !SE_PUBLIC_TIER0_SCOPE_GUARD_H_
