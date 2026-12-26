//========= Copyright Valve Corporation, All rights reserved. ============//
//
// $Revision: $
// $NoKeywords: $
//===========================================================================//

#ifndef UTLOBJECTREFERENCE_H
#define UTLOBJECTREFERENCE_H

#include "utlintrusivelist.h"
#include "mathlib/mathlib.h"

#include <type_traits>


// Purpose: class for keeping track of all the references that exist to an object.  When the object
// being referenced is freed, all of the references pointing at it will become null.
//
// To Use:
//   Add a DECLARE_REFERENCED_CLASS to the class that you want to use CutlReferences with.
//   Replace pointers to that class with CUtlReferences.
//   Check these references for null in appropriate places.
//
//  NOTE : You can still happily use pointers instead of references where you want to - these
//  pointers will not magically become null like references would, but if you know no one is going
//  to delete the underlying object during a partcular section of code, it doesn't
//  matter. Basically, CUtlReferences don't rely on every use of an object using one.




template<class T> class CUtlReference
{
public:
	FORCEINLINE CUtlReference()
	{
		m_pNext = m_pPrev = NULL;
		m_pObject = NULL;
	}
  
	FORCEINLINE CUtlReference(T *pObj)
	{
		m_pNext = m_pPrev = NULL;
		AddRef( pObj );
	}

	FORCEINLINE ~CUtlReference()
	{
		KillRef();
	}
  
	FORCEINLINE void Set(T *pObj)
	{
		if ( m_pObject != pObj )
		{
			KillRef();
			AddRef( pObj );
		}
	}
  
	FORCEINLINE T * operator()() const
	{
		return m_pObject;
	}

	FORCEINLINE operator T*()
	{
		return m_pObject;
	}

	FORCEINLINE operator const T*() const
	{
		return m_pObject;
	}

	FORCEINLINE T* operator->()
	{ 
		return m_pObject; 
	}

	FORCEINLINE const T* operator->() const
	{ 
		return m_pObject; 
	}

	FORCEINLINE CUtlReference &operator=( const CUtlReference& otherRef )
	{
		Set( otherRef.m_pObject );
		return *this;
	}

	FORCEINLINE CUtlReference &operator=( T *pObj )
	{
		Set( pObj );
		return *this;
	}


	// dimhotepus: == and != with a reference or a pointer, so neither side
	// goes through a conversion.  C++20 also tries a == b as b == a and
	// a != b as !(a == b); then "ref != NULL" tied between converting NULL
	// to a temporary CUtlReference (which links into the object) and the
	// reference to a pointer (C2666).  A != next to each == keeps C++20
	// from rewriting them: C++17 and C++20 pick the same operator.
	// The templates take T *, const T * or a pointer to a derived class as
	// it is (a const T * parameter would convert T * and tie again); the
	// const T * overloads take NULL, 0 and nullptr, which templates cannot.
	[[nodiscard]] FORCEINLINE bool operator==( const CUtlReference& o ) const
	{
		return ( o.m_pObject == m_pObject );
	}

	[[nodiscard]] FORCEINLINE bool operator!=( const CUtlReference& o ) const
	{
		return ( o.m_pObject != m_pObject );
	}

	template <typename U, std::enable_if_t<std::is_convertible_v<U *, const T *>, int> = 0>
	[[nodiscard]] FORCEINLINE bool operator==( U *pObj ) const
	{
		return ( m_pObject == pObj );
	}

	template <typename U, std::enable_if_t<std::is_convertible_v<U *, const T *>, int> = 0>
	[[nodiscard]] FORCEINLINE bool operator!=( U *pObj ) const
	{
		return ( m_pObject != pObj );
	}

	[[nodiscard]] FORCEINLINE bool operator==( const T *pObj ) const
	{
		return ( m_pObject == pObj );
	}

	[[nodiscard]] FORCEINLINE bool operator!=( const T *pObj ) const
	{
		return ( m_pObject != pObj );
	}

	template <typename U, std::enable_if_t<std::is_convertible_v<U *, const T *>, int> = 0>
	[[nodiscard]] friend FORCEINLINE bool operator==( U *pObj, const CUtlReference& ref )
	{
		return ( pObj == ref.m_pObject );
	}

	template <typename U, std::enable_if_t<std::is_convertible_v<U *, const T *>, int> = 0>
	[[nodiscard]] friend FORCEINLINE bool operator!=( U *pObj, const CUtlReference& ref )
	{
		return ( pObj != ref.m_pObject );
	}

	[[nodiscard]] friend FORCEINLINE bool operator==( const T *pObj, const CUtlReference& ref )
	{
		return ( pObj == ref.m_pObject );
	}

	[[nodiscard]] friend FORCEINLINE bool operator!=( const T *pObj, const CUtlReference& ref )
	{
		return ( pObj != ref.m_pObject );
	}

public:
	CUtlReference *m_pNext;
	CUtlReference *m_pPrev;

	T *m_pObject;

	FORCEINLINE void AddRef( T *pObj )
	{
		m_pObject = pObj;
		if ( pObj )
		{
			pObj->m_References.AddToHead( this );
		}
	}

	FORCEINLINE void KillRef()
	{
		if ( m_pObject )
		{
			m_pObject->m_References.RemoveNode( this );
			m_pObject = NULL;
		}
	}

};

template<class T> class CUtlReferenceList : public CUtlIntrusiveDList< CUtlReference<T> >
{
public:
	~CUtlReferenceList( )
	{
		CUtlReference<T> *i = CUtlIntrusiveDList<CUtlReference<T> >::m_pHead;
		while( i )
		{
			CUtlReference<T> *n = i->m_pNext;
			i->m_pNext = NULL;
			i->m_pPrev = NULL;
			i->m_pObject = NULL;
			i = n;
		}
		CUtlIntrusiveDList<CUtlReference<T> >::m_pHead = NULL;
	}
};


//-----------------------------------------------------------------------------
// Put this macro in classes that are referenced by CUtlReference
//-----------------------------------------------------------------------------
#define DECLARE_REFERENCED_CLASS( _className )				\
	private:												\
		CUtlReferenceList< _className > m_References;		\
		template<class T> friend class CUtlReference;


#endif





