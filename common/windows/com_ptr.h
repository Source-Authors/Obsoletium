// Copyright Valve Corporation, All rights reserved.
//
// COM interface smart pointer.

#ifndef SE_COMMON_WINDOWS_COM_PTR_H_
#define SE_COMMON_WINDOWS_COM_PTR_H_

#include <objbase.h>
#include <comip.h>

#include <type_traits>

namespace s1::win::com
{

/**
 * @brief COM interface concept.
 * @tparam TInterface Interface which should be COM one.
 */
template< typename TInterface >
using com_interface_concept =
std::enable_if_t< std::is_abstract_v< TInterface > &&
                  std::is_base_of_v< IUnknown, TInterface > >;

/**
 * @brief COM smart pointer with automatic IID deducing from TInterface.
 */
template< typename TInterface, const IID *TIid = &__uuidof( TInterface ) >
class com_ptr : public _com_ptr_t< _com_IIID< TInterface, TIid > >
{
	using interface_concept = com_interface_concept< TInterface >;
};

/**
 * @brief Releases ptr if it holds an interface, does nothing otherwise.
 * _com_ptr_t::Release() throws _com_error(E_POINTER) on a null pointer.
 * @tparam TInterface COM interface.
 * @tparam TIid Interface id.
 * @param ptr COM smart pointer to release.
 */
template< typename TInterface, const IID *TIid >
inline void SafeRelease( com_ptr< TInterface, TIid > &ptr ) noexcept
{
	if ( ptr.GetInterfacePtr() )
	{
		ptr.Release();
	}
}

} // namespace s1::win::com

#endif // !SE_COMMON_WINDOWS_COM_PTR_H_
