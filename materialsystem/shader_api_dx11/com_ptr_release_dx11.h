// Copyright Valve Corporation, All rights reserved.
//
// Null-safe release for s1::win::com::com_ptr.  _com_ptr_t::Release() throws
// _com_error(E_POINTER) when the pointer is null.  Shared with shaderapidx9:
// s1::win::com::SafeRelease (windows/com_ptr.h).

#ifndef SE_MATERIALSYSTEM_SHADERAPIDX11_COM_PTR_RELEASE_DX11_H_
#define SE_MATERIALSYSTEM_SHADERAPIDX11_COM_PTR_RELEASE_DX11_H_

#include "windows/com_ptr.h"

namespace s1::shaderapidx11 {

// Releases |ptr| if it holds an interface, does nothing otherwise.
using win::com::SafeRelease;

}  // namespace s1::shaderapidx11

#endif  // !SE_MATERIALSYSTEM_SHADERAPIDX11_COM_PTR_RELEASE_DX11_H_
