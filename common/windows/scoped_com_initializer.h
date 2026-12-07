// Copyright Valve Corporation, All rights reserved.

#ifndef SE_COMMON_WINDOWS_SCOPED_COM_INITIALIZER_H_
#define SE_COMMON_WINDOWS_SCOPED_COM_INITIALIZER_H_

#include <sal.h>
#include <objbase.h>

#include "com_error_category.h"
#include "tier0/commonmacros.h"

using HRESULT = _Return_type_success_( return >= 0 ) long;

extern "C"
{
__declspec( dllimport ) _Check_return_ HRESULT __stdcall CoInitializeEx(
_In_opt_ void *pvReserved, _In_ unsigned long dwCoInit );
__declspec( dllimport ) void __stdcall CoUninitialize();

} // extern "C"

namespace s1::win
{

/**
 * @brief Initializes COM for this scope and uninitializes it on successful
 * setup.  Construct and destroy this object on the same thread.
 */
class ScopedComInitializer
{
public:
	explicit ScopedComInitializer( COINIT com_type ) noexcept
		:
		hr_{ CoInitializeEx( nullptr, to_underlying( com_type ) ) },
		// dimhotepus: S_FALSE (COM already initialized on this thread) is a
		// success that still needs a matching CoUninitialize.  It was reported
		// as an error and the uninitialize skipped (leaked COM init count).
		error_code_{
			hr_ >= 0 ? 0 : static_cast< int >( hr_ ),
			s1::win::com::com_error_category()
		}
	{
	}

	ScopedComInitializer( const ScopedComInitializer & ) = delete;
	ScopedComInitializer( ScopedComInitializer && ) = delete;
	ScopedComInitializer &operator=( const ScopedComInitializer & ) = delete;
	ScopedComInitializer &operator=( ScopedComInitializer && ) = delete;

	[[nodiscard]] std::error_code error_code() const noexcept
	{
		return error_code_;
	}

	~ScopedComInitializer() noexcept
	{
		if ( hr_ >= 0 )
			CoUninitialize();
	}

private:
	const HRESULT hr_;
	const std::error_code error_code_;
};

} // namespace s1::win

#endif // !SE_COMMON_WINDOWS_SCOPED_COM_INITIALIZER_H_
