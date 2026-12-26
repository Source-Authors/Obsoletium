//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//=============================================================================//

#ifndef PHANDLE_H
#define PHANDLE_H

#ifdef _WIN32
#pragma once
#endif

#include "vgui/VGUI.h"

#include <type_traits>

namespace vgui
{

class Panel;

//-----------------------------------------------------------------------------
// Purpose: Safe pointer class for handling Panel or derived panel classes
//-----------------------------------------------------------------------------
class PHandle
{
public:
	PHandle() : m_iPanelID(INVALID_PANEL) {} //m_iSerialNumber(0), m_pListEntry(0) {}

	Panel *Get() const;
	Panel *Set( Panel *pPanel );
	Panel *Set( HPanel hPanel );

	operator Panel *() const				{ return Get(); }
	Panel * operator ->()					{ return Get(); }
	Panel * operator = (Panel *pPanel)		{ return Set(pPanel); }

	// dimhotepus: == and != with a handle or a panel pointer, so neither side
	// goes through a conversion.  C++20 also tries a == b as b == a and
	// a != b as !(a == b); then "handle == handle" and "handle != NULL" tied
	// with the built-in comparisons of Panel * and of bool (C2666).  A !=
	// next to each == keeps C++20 from rewriting them: C++17 and C++20 pick
	// the same operator.  The templates take Panel * or a pointer to a
	// derived panel as it is; the const Panel * overloads take NULL, 0 and
	// nullptr, which templates cannot.
	[[nodiscard]] bool operator == ( const PHandle &other ) const	{ return Get() == other.Get(); }
	[[nodiscard]] bool operator != ( const PHandle &other ) const	{ return Get() != other.Get(); }

	template <typename T, std::enable_if_t<std::is_convertible_v<T *, const Panel *>, int> = 0>
	[[nodiscard]] bool operator == ( T *pPanel ) const		{ return Get() == pPanel; }
	template <typename T, std::enable_if_t<std::is_convertible_v<T *, const Panel *>, int> = 0>
	[[nodiscard]] bool operator != ( T *pPanel ) const		{ return Get() != pPanel; }

	[[nodiscard]] bool operator == ( const Panel *pPanel ) const	{ return Get() == pPanel; }
	[[nodiscard]] bool operator != ( const Panel *pPanel ) const	{ return Get() != pPanel; }

	template <typename T, std::enable_if_t<std::is_convertible_v<T *, const Panel *>, int> = 0>
	[[nodiscard]] friend bool operator == ( T *pPanel, const PHandle &handle )		{ return pPanel == handle.Get(); }
	template <typename T, std::enable_if_t<std::is_convertible_v<T *, const Panel *>, int> = 0>
	[[nodiscard]] friend bool operator != ( T *pPanel, const PHandle &handle )		{ return pPanel != handle.Get(); }

	[[nodiscard]] friend bool operator == ( const Panel *pPanel, const PHandle &handle )	{ return pPanel == handle.Get(); }
	[[nodiscard]] friend bool operator != ( const Panel *pPanel, const PHandle &handle )	{ return pPanel != handle.Get(); }

	// dimhotepus: explicit, or "handle != NULL" ties with the built-in
	// bool != int.  if ( handle ) and !handle still use it; bool b = handle
	// converts through Panel *.  MSVC still lists bool != int for
	// "handle != 0" (C2666): write handle.Get() != nullptr there.
	explicit operator bool () const			{ return Get() != 0; }

private:
	HPanel m_iPanelID;
};

//-----------------------------------------------------------------------------
// Purpose: Safe pointer class to just convert between VPANEL's and PHandle
//-----------------------------------------------------------------------------
class VPanelHandle
{
public:
	VPanelHandle() : m_iPanelID(INVALID_PANEL) {}

	// dimhotepus: Add const.
	VPANEL Get() const;
	VPANEL Set( VPANEL pPanel );

	// dimhotepus: Add const.
	operator VPANEL () const				{ return Get(); }
	VPANEL operator = (VPANEL pPanel)		{ return Set(pPanel); }

	// dimhotepus: Add const.
	bool operator == (VPANEL pPanel) const	{ return (Get() == pPanel); }
	operator bool () const					{ return Get() != 0; }

private:
	HPanel m_iPanelID;
};

//-----------------------------------------------------------------------------
// Purpose: DHANDLE is a templated version of PHandle
//-----------------------------------------------------------------------------
template< class PanelType >
class DHANDLE : public PHandle
{
public:
	PanelType *Get()					{ return (PanelType *)PHandle::Get(); }
	PanelType *Set( PanelType *pPanel )	{ return (PanelType *)PHandle::Set(pPanel); }
	PanelType *Set( HPanel hPanel )		{ return (PanelType *)PHandle::Set(hPanel); }

	operator PanelType *()						{ return (PanelType *)PHandle::Get(); }
	PanelType * operator ->()					{ return (PanelType *)PHandle::Get(); }
	PanelType * operator = (PanelType *pPanel)	{ return (PanelType *)PHandle::Set(pPanel); }
	// dimhotepus: No own operator == (Panel *): it hid PHandle's == and !=,
	// which compare with a handle, a panel pointer and NULL.  explicit like
	// PHandle's, but not const: next to the non-const operator PanelType *,
	// a const one makes MSVC reject if ( handle ) and !handle (C2451).
	explicit operator bool ()					{ return PHandle::Get() != NULL; }
};

};

#endif // PHANDLE_H
