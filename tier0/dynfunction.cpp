// Copyright Valve Corporation, All rights reserved.
//
// Shared library loading and symbol lookup.

#include "stdafx.h"
#include "tier0/dynfunction.h"

#include "tier0/threadtools.h"

#if defined(WIN32)
#include "winlite.h"

using LibraryHandle = HMODULE;
	// dimhotepus: File-local macros carry the S1_ prefix so they cannot clash
	// with system / SDK / other projects' names.
	#define S1_LoadLibraryHandle(libname) LoadLibrary(libname)
	#define S1_CloseLibraryHandle(handle) FreeLibrary(handle)
	#define S1_LookupInLibraryHandle(handle, fn) GetProcAddress(handle, fn)
#elif defined(POSIX)
	#include <dlfcn.h>
	using LibraryHandle = void *;
	#define S1_LoadLibraryHandle(libname) dlopen(libname, RTLD_NOW)
	#define S1_CloseLibraryHandle(handle) dlclose(handle)
	#define S1_LookupInLibraryHandle(handle, fn) dlsym(handle, fn)
#else
	#error "Please define your platform."
#endif

#if 1
static inline void S1_dbgdynfn(const char *, ...) {}
#else
#define S1_dbgdynfn Msg
#endif

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

class CSharedLibraryCache
{
public:
	static CSharedLibraryCache &GetCache()
	{
		static CSharedLibraryCache Singleton;
		return Singleton;
	}

	struct CSharedLibraryItem
	{
		CSharedLibraryItem(LibraryHandle handle, const char *name)
		{
			m_handle = handle;
			m_name = new char[strlen(name) + 1];
			strcpy(m_name, name);
			m_next = nullptr;
		}

		~CSharedLibraryItem()
		{
			S1_dbgdynfn("CDynamicFunction: Closing library '%s' (%p)\n", m_name, static_cast<void *>(m_handle));
			S1_CloseLibraryHandle(m_handle);
			delete[] m_name;
			// dimhotepus: Don't delete m_next here - let the cache handle it
		}

		char *m_name;
		CSharedLibraryItem *m_next;
		LibraryHandle m_handle;
	};

	CSharedLibraryCache()  = default;
	~CSharedLibraryCache() { CloseAllLibraries(); }

	[[nodiscard]] LibraryHandle GetHandle( const char *name )
	{
		AUTO_LOCK( m_mutex );

		CSharedLibraryItem *item = GetCacheItem(name);
		if (item == nullptr)
		{
			LibraryHandle lib = S1_LoadLibraryHandle(name);
			S1_dbgdynfn("CDynamicFunction: Loading library '%s' (%p)\n", name, static_cast<void *>(lib));
			if (lib == nullptr)
				return nullptr;

			item = new CSharedLibraryItem(lib, name);
			item->m_next = m_pList;
			m_pList = item;
		}
		return item->m_handle;
	}

	void CloseLibrary(const char *name)
	{
		AUTO_LOCK( m_mutex );

		CSharedLibraryItem *item = GetCacheItem(name);
		if (item)
		{
			Assert(item == m_pList);
			m_pList = item->m_next;
			item->m_next = nullptr;
			delete item;
		}
	}

	void CloseAllLibraries()
	{
		AUTO_LOCK( m_mutex );

		// dimhotepus: Ensure no stack overflow on recursive deletion.
		CSharedLibraryItem *item = m_pList;
		while ( item )
		{
			// Break the chain
			CSharedLibraryItem *next = std::exchange( item->m_next, nullptr );
			delete item;
			item = next;
		}
		m_pList = nullptr;
	}

private:
	// dimhotepus: Cache should be thread-safe.  tier0's recursive
	// CThreadMutex instead of std::mutex: one lock primitive across tier0.
	mutable CThreadMutex m_mutex;

	[[nodiscard]] CSharedLibraryItem *GetCacheItem(const char *name)
	{
		CSharedLibraryItem *prev = nullptr;
		CSharedLibraryItem *item = m_pList;
		while (item)
		{
			if (strcmp(item->m_name, name) == 0)
			{
				// move this item to the front of the list, since there will
				//  probably be a big pile of these lookups in a row
				//  and then none ever again.
				if (prev != nullptr)
				{
					prev->m_next = item->m_next;
					item->m_next = m_pList;
					m_pList = item;
				}
				return item;
			}

			prev = item;
			item = item->m_next;
		}
		return nullptr;  // not found.
	}

	CSharedLibraryItem *m_pList{nullptr};
};

void *VoidFnPtrLookup_Tier0(const char *libname, const char *fn, void *fallback)
{
	LibraryHandle lib = CSharedLibraryCache::GetCache().GetHandle(libname);
	void *retval = nullptr;
	if (lib != nullptr)
	{
		retval = reinterpret_cast<void *>(S1_LookupInLibraryHandle(lib, fn));
		S1_dbgdynfn("CDynamicFunction: Lookup of '%s' in '%s': %p\n", fn, libname, retval);
	}

	if (retval == nullptr)
		retval = fallback;
	return retval;
}

