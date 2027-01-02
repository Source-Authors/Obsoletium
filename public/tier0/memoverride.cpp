//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Insert this file into all projects using the memory system
// It will cause that project to use the shader memory allocator
//
// $NoKeywords: $
//=============================================================================//

// dimhotepus: For PLATFORM_HAS_ASAN: it was checked before any header defined it,
// so the overrides stayed on in ASAN builds.
#include "tier0/compiler.h"

// dimhotepus: ASAN doesn't support default alloc functions replacement.
#if !defined(PLATFORM_HAS_ASAN) && !defined(STEAM) && !defined(NO_MALLOC_OVERRIDE)

#if defined( _WIN32 )
#include "winlite.h"

#include <sdkddkver.h>
#endif

#ifdef _WIN32
// ARG: crtdbg is necessary for certain definitions below,
// but it also redefines malloc as a macro in release.
// To disable this, we gotta define _DEBUG before including it.. BLEAH!
#define _DEBUG 1
#include <crtdbg.h>
#ifdef NDEBUG
#undef _DEBUG
#endif
// Turn this back off in release mode.
#ifdef NDEBUG
#undef _DEBUG
#endif
#endif

#include "tier0/dbg.h"
#include "tier0/memalloc.h"
#include "tier0/threadtools.h"
#include "tier0/scoped_breakpad_handler.h"

// dimhotepus: Exclude in Multihreaded DLL mode as ucrt is shared and Google Breakpad already set handlers.
#if !defined( _MT ) || !defined( _DLL )
#if defined(_WIN32)
#include "windows/scoped_invalid_parameter_handler.h"
#include "windows/scoped_purecall_handler.h"
#endif
#endif

#include <cstring>
#include <cstdio>
#include <memory>

#include "memdbgoff.h"


// dimhotepus: Empty __cdecl on POSIX comes from tier0/win_compat.h (via
// platform.h); redefining a reserved name here is not needed.

#if defined( _WIN32 )
// dimhotepus: Use static buffer to prevent heap leaks.
const char *MakeModuleFileName(_Out_z_cap_(MAX_PATH) char (&moduleName)[MAX_PATH])
{
	moduleName[0] = '\0';
	if ( g_pMemAlloc && g_pMemAlloc->IsDebugHeap() )
	{
		MEMORY_BASIC_INFORMATION mbi;
		static int dummy;
		if ( VirtualQuery( &dummy, &mbi, sizeof(mbi) ) )
		{
			// dimhotepus: Correctly handle insufficient buffer errors.
			SetLastError(ERROR_SUCCESS);
			GetModuleFileName( static_cast<HMODULE>(mbi.AllocationBase), moduleName, std::size(moduleName) );
			if ( GetLastError() != ERROR_SUCCESS )
				Error( "Unable to get module 0x%p path, %zu buffer size is not enough.\n",
					mbi.AllocationBase, std::size(moduleName) );

			char *pDot = strrchr( moduleName, '.' );
			if ( pDot )
			{
				char *pSlash = strrchr( moduleName, '\\' );
				if ( pSlash )
				{
					// dimhotepus: Cut the extension before the move: after it the name is
					// somewhere else, so ".dll" stayed.
					*pDot = '\0';
					memmove( moduleName, pSlash + 1, moduleName + std::size(moduleName) - pSlash - 1 );
				}
			}

			return moduleName;
		}
	}
	return nullptr;
}

namespace {
// helper class to detect when static construction has been done by the
// CRT
class CStaticConstructionCheck {
 public:
  std::atomic_bool m_bConstructed = true;
};

static CStaticConstructionCheck s_CheckStaticsConstructed;

}  // namespace

const char *GetModuleFileName()
{
#if !defined(_MSC_VER) || ( _MSC_VER >= 1900 ) //  VC 2015 and above, with the UCRT, will crash if you use a static before it is constructed
	if ( !s_CheckStaticsConstructed.m_bConstructed )
		return nullptr;
#endif

	// dimhotepus: Ask once, also when there is no owner (release heap): without it
	// every unattributed allocation asked again.  The static initializer also keeps
	// other threads from seeing a half written name.
	static char owner[MAX_PATH];
	static const char *const pszOwner{ MakeModuleFileName(owner) };
	return pszOwner;
}


static void *AllocUnattributed( size_t nSize )
{
	const char *pszOwner = GetModuleFileName();

	if ( !pszOwner )
		return g_pMemAlloc->Alloc(nSize);
	else
		return g_pMemAlloc->Alloc(nSize, pszOwner, 0);
}

static void *ReallocUnattributed( void *pMem, size_t nSize )
{
	const char *pszOwner = GetModuleFileName();

	if ( !pszOwner )
		return g_pMemAlloc->Realloc(pMem, nSize);
	else
		return g_pMemAlloc->Realloc(pMem, nSize, pszOwner, 0);
}

#else
#define MakeModuleFileName() nullptr
inline void *AllocUnattributed( size_t nSize )
{
	return g_pMemAlloc->Alloc(nSize);
}

inline void *ReallocUnattributed( void *pMem, size_t nSize )
{
	return g_pMemAlloc->Realloc(pMem, nSize);
}
#endif

//-----------------------------------------------------------------------------
// Standard functions in the CRT that we're going to override to call our allocator
//-----------------------------------------------------------------------------
#if defined(_WIN32) && !defined(_STATIC_LINKED)
// this magic only works under win32
// under linux this malloc() overrides the libc malloc() and so we
// end up in a recursion (as g_pMemAlloc->Alloc() calls malloc)
#if _MSC_VER >= 1900
#define SUPPRESS_INVALID_PARAMETER_NO_INFO
#define FREE_CALL 
#else
#define FREE_CALL
#endif

extern "C"
{

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
ALLOC_CALL void *malloc
(
	_In_ size_t size
)
{
	return AllocUnattributed( size );
}

FREE_CALL void free
(
	_Pre_maybenull_ _Post_invalid_ void *pMem
)
{
	g_pMemAlloc->Free(pMem);
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nSize)
ALLOC_CALL void *realloc
(
	_Pre_maybenull_ _Post_invalid_ void *pMem,
	_In_ size_t nSize
)
{
	return ReallocUnattributed( pMem, nSize );
}

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nCount * nElementSize)
ALLOC_CALL void *calloc
(
	 _In_ size_t nCount,
	 _In_ size_t nElementSize
)
{
	void *pMem = AllocUnattributed( nElementSize * nCount );
	if ( pMem )
	{
		memset( pMem, 0, nElementSize * nCount );
	}
	return pMem;
}

} // end extern "C"

//-----------------------------------------------------------------------------
// Non-standard MSVC functions that we're going to override to call our allocator
//-----------------------------------------------------------------------------
extern "C"
{

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nSize)
ALLOC_CALL void *_malloc_base
(
	_In_ size_t nSize
)
{
	return AllocUnattributed( nSize );
}

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nCount * nSize)
ALLOC_CALL void *_calloc_base
(
	_In_ size_t nCount,
	_In_ size_t nSize
)
{
	void *pMem = AllocUnattributed( nSize*nCount );
	if ( pMem )
	{
		memset( pMem, 0, nSize*nCount );
	}
	return pMem;
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nSize)
ALLOC_CALL void *_realloc_base //-V524
(
	_Pre_maybenull_ _Post_invalid_ void *pMem,
	_In_ size_t nSize
)
{
	return ReallocUnattributed( pMem, nSize );
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nCount * nSize)
ALLOC_CALL void *_recalloc_base
(
	_Pre_maybenull_ _Post_invalid_ void *pMem,
	_In_ size_t nCount,
	_In_ size_t nSize
)
{
	void *pMemOut = ReallocUnattributed( pMem, nCount * nSize );
	if ( !pMem )
	{
		memset( pMemOut, 0, nCount * nSize );
	}
	return pMemOut;
}

void _free_base(
	_Pre_maybenull_ _Post_invalid_ void *pMem
)
{
	g_pMemAlloc->Free(pMem);
}

// crt
void * __cdecl _malloc_crt(size_t size) //-V524
{
	return AllocUnattributed( size );
}

void * __cdecl _calloc_crt(size_t count, size_t size)
{
	return _calloc_base( count, size );
}

void * __cdecl _realloc_crt(void *ptr, size_t size)
{
	return _realloc_base( ptr, size );
}

void * __cdecl _recalloc_crt(void *ptr, size_t count, size_t size)
{
	return _recalloc_base( ptr, count, size );
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(count * size)
ALLOC_CALL void * __cdecl _recalloc(
	_Pre_maybenull_ _Post_invalid_ void * memblock,
	_In_ size_t count,
	_In_ size_t size )
{
	return _recalloc_base( memblock, count, size );
}

_Check_return_
size_t _msize_base
(
	_Pre_notnull_ void *pMem
)
// dimhotepus: Since Windows 11 21H1 (22000) _msize_base has noexcept.
#if defined(WDK_NTDDI_VERSION) && (WDK_NTDDI_VERSION >= NTDDI_WIN11_ZN)
noexcept
#endif
{
	return g_pMemAlloc->GetSize(pMem);
}

_Check_return_
size_t _msize(
	_Pre_notnull_ void *pMem
)
{
	return _msize_base(pMem);
}

size_t msize( void *pMem ) //-V524
{
	return _msize_base(pMem);
}

void *__cdecl _heap_alloc( size_t nSize ) //-V524
{
	return AllocUnattributed( nSize );
}

void *__cdecl _nh_malloc( size_t nSize, int )
{
	return AllocUnattributed( nSize );
}

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
void *__cdecl _expand
(
	_Pre_notnull_ void *,
	[[maybe_unused]] _In_ size_t size
)
{
	Assert( 0 );
	return nullptr;
}

size_t __cdecl _get_sbh_threshold()
{
	return 0;
}

int __cdecl _set_sbh_threshold( size_t )
{
	return 0;
}

_Check_return_ int _heapchk()
{
	return g_pMemAlloc->heapchk();
}

_Check_return_ int _heapmin()
{
	return 1;
}

int __cdecl _heapadd( void *, size_t )
{
	return 0;
}

int __cdecl _heapset( unsigned int )
{
	return 0;
}

size_t __cdecl _heapused( size_t *, size_t * )
{
	return 0;
}

#ifdef _WIN32
int __cdecl _heapwalk( _Inout_ _HEAPINFO * )
{
	return 0;
}
#endif

} // end extern "C"


//-----------------------------------------------------------------------------
// Debugging functions that we're going to override to call our allocator
// NOTE: These have to be here for release + debug builds in case we
// link to a debug static lib!!!
//-----------------------------------------------------------------------------

extern "C"
{
	
void *malloc_db( size_t nSize, const char *pFileName, int nLine ) //-V524
{
	return g_pMemAlloc->Alloc(nSize, pFileName, nLine);
}

void free_db( void *pMem, const char *pFileName, int nLine )
{
	g_pMemAlloc->Free(pMem, pFileName, nLine);
}

void *realloc_db( void *pMem, size_t nSize, const char *pFileName, int nLine )
{
	return g_pMemAlloc->Realloc(pMem, nSize, pFileName, nLine);
}
	
} // end extern "C"

//-----------------------------------------------------------------------------
// These methods are standard MSVC heap initialization + shutdown methods
//-----------------------------------------------------------------------------
extern "C"
{
	int __cdecl _heap_init()
	{
		return g_pMemAlloc != nullptr;
	}

	void __cdecl _heap_term()
	{
	}
}
#endif


//-----------------------------------------------------------------------------
// Prevents us from using an inappropriate new or delete method,
// ensures they are here even when linking against debug or release static libs
//-----------------------------------------------------------------------------
#ifndef NO_MEMOVERRIDE_NEW_DELETE
#ifdef OSX
void *__cdecl operator new( size_t nSize ) throw (std::bad_alloc)
#else
#ifdef _WIN32
[[nodiscard]] _Ret_notnull_ _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void *__cdecl operator new( size_t nSize )
#endif
{
	return AllocUnattributed( nSize );
}

#ifdef _WIN32
[[nodiscard]] _Ret_maybenull_ _Success_(return != NULL)
_Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void *__cdecl operator new( size_t nSize, ::std::nothrow_t const & ) noexcept //-V835
{
	return AllocUnattributed( nSize );
}

#ifdef OSX
void *__cdecl operator new[]( size_t nSize ) throw (std::bad_alloc)
#else
#ifdef _WIN32
[[nodiscard]] _Ret_notnull_ _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void *__cdecl operator new[]( size_t nSize )
#endif
{
	return AllocUnattributed( nSize );
}

#ifdef _WIN32
[[nodiscard]] _Ret_maybenull_ _Success_( return != NULL ) _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void *__cdecl operator new[]( size_t nSize, std::nothrow_t const& ) noexcept //-V835
{
	return AllocUnattributed( nSize );
}

#ifdef __cpp_aligned_new

#ifdef _WIN32
[[nodiscard]] _Ret_notnull_ _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void* __cdecl operator new( std::size_t nSize, std::align_val_t align )
{
	return MemAlloc_AllocAligned( nSize, static_cast<size_t>(align) );
}

#ifdef _WIN32
[[nodiscard]] _Ret_maybenull_ _Success_( return != NULL ) _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void* __cdecl operator new( std::size_t nSize, std::align_val_t align, std::nothrow_t const& ) noexcept //-V835
{
	return MemAlloc_AllocAligned( nSize, static_cast<size_t>(align) );
}

#ifdef _WIN32
[[nodiscard]] _Ret_notnull_ _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void* __cdecl operator new[]( std::size_t nSize, std::align_val_t align )
{
	return MemAlloc_AllocAligned( nSize, static_cast<size_t>(align) );
}

#ifdef _WIN32
[[nodiscard]] _Ret_maybenull_ _Success_( return != NULL ) _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void* __cdecl operator new[]( std::size_t nSize, std::align_val_t align, std::nothrow_t const& ) noexcept //-V835
{
	return MemAlloc_AllocAligned( nSize, static_cast<size_t>(align) );
}

// dimhotepus: Always MemAlloc_FreeAligned, also for 16 bytes.  The aligned new
// above returns a pointer shifted inside the block (MemAlloc_AllocAligned) for
// every alignment, a plain Free of it corrupts the heap.
void __cdecl operator delete( void* pMem, std::align_val_t ) noexcept
{
	MemAlloc_FreeAligned( pMem );
}

void __cdecl operator delete( void* pMem, std::align_val_t, std::nothrow_t const& ) noexcept //-V835
{
	MemAlloc_FreeAligned( pMem );
}

void __cdecl operator delete( void *ptr, [[maybe_unused]] size_t size, std::align_val_t ) noexcept
{
	MemAlloc_FreeAligned(ptr);
}

void __cdecl operator delete[]( void* ptr, std::align_val_t ) noexcept
{
	MemAlloc_FreeAligned(ptr);
}

void __cdecl operator delete[]( void* ptr, std::align_val_t, std::nothrow_t const& ) noexcept //-V835
{
	MemAlloc_FreeAligned(ptr);
}

void __cdecl operator delete[]( void *ptr, [[maybe_unused]] size_t size, std::align_val_t ) noexcept
{
	MemAlloc_FreeAligned(ptr);
}

#endif

#ifdef _WIN32
[[nodiscard]] _Check_return_ _Ret_notnull_ _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void *__cdecl operator new
(
	IN_P size_t nSize,
	IN_P int ,
	IN_Z const char *pFileName,
	IN_P int nLine
)
{
	return g_pMemAlloc->Alloc(nSize, pFileName, nLine);
}

#ifdef _WIN32
[[nodiscard]] _Check_return_ _Ret_notnull_ _Post_writable_byte_size_( nSize ) __declspec( allocator )
#endif
void *__cdecl operator new[]
(
	IN_P size_t nSize,
	IN_P int,
	IN_Z const char *pFileName,
	IN_P int nLine
)
{
	return g_pMemAlloc->Alloc(nSize, pFileName, nLine);
}

void __cdecl operator delete( void *pMem ) noexcept
{
	g_pMemAlloc->Free( pMem );
}

void __cdecl operator delete( void *block, ::std::nothrow_t const & ) noexcept //-V835
{
	g_pMemAlloc->Free( block );
}

#ifdef OSX
void operator delete( void *pMem, std::size_t )
#else
void operator delete( void *pMem, std::size_t ) noexcept
#endif
{
	g_pMemAlloc->Free( pMem );
}

void __cdecl operator delete[]( void *pMem ) noexcept
{
	g_pMemAlloc->Free( pMem );
}

#endif


//-----------------------------------------------------------------------------
// Override some debugging allocation methods in MSVC
// NOTE: These have to be here for release + debug builds in case we
// link to a debug static lib!!!
//-----------------------------------------------------------------------------
#ifndef _STATIC_LINKED
#ifdef _WIN32

// This here just hides the internal file names, etc of allocations
// made in the c runtime library
constexpr char CRT_INTERNAL_FILE_NAME[]{"C-runtime internal"};

namespace {

class CAttibCRT {
 public:
  CAttibCRT(int nBlockUse) : m_nBlockUse(nBlockUse) {
    if (m_nBlockUse == _CRT_BLOCK) {
      g_pMemAlloc->PushAllocDbgInfo(CRT_INTERNAL_FILE_NAME, 0);
    }
  }

  ~CAttibCRT() {
    if (m_nBlockUse == _CRT_BLOCK) {
      g_pMemAlloc->PopAllocDbgInfo();
    }
  }

 private:
  int m_nBlockUse;
};

}  // namespace

#define AttribIfCrt() CAttibCRT _attrib(nBlockUse)
#elif defined(POSIX)
#define AttribIfCrt()
// dimhotepus: Comes from the Windows CRT headers only.
#define _CRTALLOCATOR
#endif // _WIN32


extern "C"
{

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nSize)
_CRTALLOCATOR void *__cdecl _malloc_dbg
(
	_In_ size_t nSize,
	_In_ int nBlockUse,
	_In_opt_z_ const char *pFileName,
	_In_ int nLine
)
{
	AttribIfCrt();
	return g_pMemAlloc->Alloc(nSize, pFileName, nLine);
}

#if defined( _X360 )
void *__cdecl _calloc_dbg_impl( size_t nNum, size_t nSize, int nBlockUse, 
								const char * szFileName, int nLine, int * errno_tmp )
{
	return _calloc_dbg( nNum, nSize, nBlockUse, szFileName, nLine );
}
#endif

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nNum * nSize)
_CRTALLOCATOR void *__cdecl _calloc_dbg
(
	_In_ size_t nNum,
	_In_ size_t nSize,
	_In_ int nBlockUse,
	_In_opt_z_ const char *pFileName,
	_In_ int nLine
)
{
	AttribIfCrt();
	void *pMem = g_pMemAlloc->Alloc(nSize * nNum, pFileName, nLine);
	if ( pMem )
	{
		memset( pMem, 0, nSize * nNum );
	}
	return pMem;
}

void *__cdecl _calloc_dbg_impl( size_t nNum, size_t nSize, int nBlockUse, 
	const char * szFileName, int nLine, int *  )
{
	return _calloc_dbg( nNum, nSize, nBlockUse, szFileName, nLine );
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(nNewSize)
_CRTALLOCATOR void *__cdecl _realloc_dbg
(
	_Pre_maybenull_ _Post_invalid_ void *pMem,
	_In_ size_t nNewSize,
	_In_ int nBlockUse,
	_In_opt_z_ const char *pFileName,
	_In_ int nLine
)
{
	AttribIfCrt();
	return g_pMemAlloc->Realloc(pMem, nNewSize, pFileName, nLine);
}

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
_CRTALLOCATOR void *__cdecl _expand_dbg
(
	_Pre_notnull_ void *,
	[[maybe_unused]] _In_ size_t size,
	_In_ int ,
	_In_opt_z_ const char *,
	_In_ int
)
{
	Assert( 0 );
	return nullptr;
}

void __cdecl _free_dbg
(
	_Pre_maybenull_ _Post_invalid_ void *pMem,
	_In_ int nBlockUse
)
{
	AttribIfCrt();
	g_pMemAlloc->Free(pMem);
}

size_t __cdecl _msize_dbg( _Pre_notnull_ void *pMem, _In_ int )
{
#ifdef _WIN32
	return _msize(pMem);
#elif POSIX
	AssertMsg( false, "_msize_dbg unsupported" );
	return 0;
#endif
}


#ifdef _WIN32

#if !defined(NDEBUG) && _MSC_VER >= 1300
// aligned base
ALLOC_CALL void *__cdecl _aligned_malloc_base( size_t size, size_t align )
{
	return MemAlloc_AllocAligned( size, align );
}

inline void *MemAlloc_Unalign( void *pMemBlock )
{
	alignas(unsigned **) auto *pAlloc = static_cast<unsigned *>(pMemBlock);

	// pAlloc points to the pointer to starting of the memory block
	pAlloc = reinterpret_cast<unsigned *>((reinterpret_cast<uintp>(pAlloc) & ~(sizeof( void * ) - 1)) - sizeof( void * ));

	// pAlloc is the pointer to the start of memory block
	return *(reinterpret_cast<unsigned **>(pAlloc)); //-V114
}

ALLOC_CALL void *__cdecl _aligned_realloc_base( void *ptr, size_t size, size_t align )
{
	if ( ptr && !size )
	{
		MemAlloc_FreeAligned( ptr );
		return nullptr;
	}

	void *pNew = MemAlloc_AllocAligned( size, align );
	if ( pNew && ptr )
	{
		void *ptrUnaligned = MemAlloc_Unalign( ptr );
		size_t oldSize = g_pMemAlloc->GetSize( ptrUnaligned );
		size_t oldOffset = reinterpret_cast<uintp>(ptr) - reinterpret_cast<uintp>(ptrUnaligned);
		size_t copySize = oldSize - oldOffset;
		if ( copySize > size )
			copySize = size;
		memcpy( pNew, ptr, copySize );
		MemAlloc_FreeAligned( ptr );
	}
	return pNew;
}

ALLOC_CALL void *__cdecl _aligned_recalloc_base( void *, size_t , size_t  )
{
	Error( "Unsupported function\n" );
}

FREE_CALL void __cdecl _aligned_free_base( void *ptr )
{
	MemAlloc_FreeAligned( ptr );
}

// aligned
_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
ALLOC_CALL void * __cdecl _aligned_malloc
(
	_In_ size_t size,
	_In_ size_t align
)
{
	return _aligned_malloc_base(size, align);
}

_Check_return_ size_t __cdecl _aligned_msize
(
  _Pre_notnull_ void *block,
  _In_ size_t,
  _In_ size_t
) 
{
	// dimhotepus: The block starts before the aligned pointer, GetSize of it reads garbage.
	return MemAlloc_GetSizeAligned(block);
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
ALLOC_CALL void *__cdecl _aligned_realloc
(
	_Pre_maybenull_ _Post_invalid_ void *memblock,
	_In_ size_t size,
	_In_ size_t align
)
{
    return _aligned_realloc_base(memblock, size, align);
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(count * size)
ALLOC_CALL void *__cdecl _aligned_recalloc
(
    _Pre_maybenull_ _Post_invalid_ void *memblock,
	_In_ size_t count,
    _In_ size_t size,
	_In_ size_t align
)
{
    return _aligned_recalloc_base(memblock, count * size, align);
}

FREE_CALL void __cdecl _aligned_free
(
    _Pre_maybenull_ _Post_invalid_ void *memblock
)
{
    _aligned_free_base(memblock);
}

// aligned offset base
ALLOC_CALL void * __cdecl _aligned_offset_malloc_base( size_t , size_t , size_t  )
{
	Assert( IsPC() || 0 );
	return nullptr;
}

ALLOC_CALL void * __cdecl _aligned_offset_realloc_base( void * , size_t , size_t , size_t )
{
	Assert( IsPC() || 0 );
	return nullptr;
}

ALLOC_CALL void * __cdecl _aligned_offset_recalloc_base( void * memblock, size_t size, size_t , size_t )
{
	Assert( IsPC() || 0 );
	void *pMem = ReallocUnattributed( memblock, size );
	if ( !memblock )
	{
		memset( pMem, 0, size );
	}
	return pMem;
}

// aligned offset
_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
ALLOC_CALL void *__cdecl _aligned_offset_malloc
(
	_In_ size_t size,
	_In_ size_t align,
	_In_ size_t offset
)
{
    return _aligned_offset_malloc_base( size, align, offset );
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
ALLOC_CALL void *__cdecl _aligned_offset_realloc
(
	_Pre_maybenull_ _Post_invalid_ void *memblock,
	_In_ size_t size,
	_In_ size_t align,
	_In_ size_t offset
)
{
    return _aligned_offset_realloc_base( memblock, size, align, offset );
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(count * size)
ALLOC_CALL void * __cdecl _aligned_offset_recalloc
(
	_Pre_maybenull_ _Post_invalid_ void * memblock,
	_In_ size_t count,
	_In_ size_t size,
	_In_ size_t align,
	_In_ size_t offset
)
{
    return _aligned_offset_recalloc_base( memblock, count * size, align, offset );
}

#endif // _MSC_VER >= 1400

#endif

} // end extern "C"


//-----------------------------------------------------------------------------
// Override some the _CRT debugging allocation methods in MSVC
//-----------------------------------------------------------------------------
#ifdef _WIN32

extern "C"
{

// 64-bit port.
#define AFNAME(var) __p_##var
#define AFRET(var)  &var
#if defined(_crtDbgFlag)
#undef _crtDbgFlag
#endif
#if defined(_crtBreakAlloc)
#undef _crtBreakAlloc
#endif

int _crtDbgFlag = _CRTDBG_ALLOC_MEM_DF;
int* AFNAME(_crtDbgFlag)(void)
{
	return AFRET(_crtDbgFlag);
}

long _crtBreakAlloc;      /* Break on this allocation */
long* AFNAME(_crtBreakAlloc) (void)
{
	return AFRET(_crtBreakAlloc);
}

//-----------------------------------------------------------------------------
// Methods in dbgrpt.cpp 
//-----------------------------------------------------------------------------
#if _MSC_VER >= 1400

// dimhotepus: Exclude in Multihreaded DLL mode as ucrt is shared and Google Breakpad already set handlers.
#if !defined( _MT ) || !defined( _DLL )

// Configure VS so that it will record crash dumps on pure-call violations
// and invalid parameter handlers.
// If you manage to call a pure-virtual function (easily done if you indirectly
// call a pure-virtual function from the base-class constructor or destructor)
// or if you invoke the invalid parameter handler (printf(nullptr); is one way)
// then no crash dump will be created.
// This crash redirects the handlers for these two events so that crash dumps
// are created.
//
// The ErrorHandlerRegistrar object must be in memoverride.cpp so that it will
// be placed in every DLL and EXE. This is required because each DLL and EXE
// gets its own copy of the C run-time and these overrides are set on a per-CRT
// basis.

#include <cstdlib>

// Disable compiler optimizations. If we don't do this then VC++ generates code
// that confuses the Visual Studio debugger and causes it to display completely
// random call stacks. That makes the minidumps excruciatingly hard to understand.
#pragma optimize("", off)

// Write a minidump file, unless running under the debugger in which case break
// into the debugger.
// The "int dummy" parameter is so that the callers can be unique so that the
// linker won't use its /opt:icf optimization to collapse them together. This
// makes reading the call stack easier.
void __cdecl WriteMiniDumpOrBreak( int , const char *pchName )
{
	if ( Plat_IsInDebugSession() )
	{
		__debugbreak();
		// Continue at your peril...
	}
	else
	{
		if ( !s1::breakpad::ScopedBreakpadHandler::Instance().WriteMinidump() )
		{
			Warning( "Failed to write minidump for %s.\n", pchName );
		}
		// dimhotepus: Gracefully shutdown instead of immediate exit.
		// dimhotepus: 1 -> 3 as by default handlers call abort which exits with code 3.
		std::exit(3);
	}
}

void __cdecl VPureCall()
{
	WriteMiniDumpOrBreak( 0, "PureClass" );
}

// dimhotepus: We are inside extern "C", such functions can't return C++ classes.
extern "C++"
{

// dimhotepus: wchar_t -> mbcs.
static std::unique_ptr<char[]> Wide2Multibyte( const wchar_t* wide )
{
	if ( wide != nullptr )
	{
		const size_t expected_count{ wcstombs( nullptr, wide, 0 ) };
		// dimhotepus: -1 when a character has no multibyte form: new char[-1] threw.
		if ( expected_count != static_cast<size_t>( -1 ) )
		{
			// dimhotepus: The count excludes the terminator, %s read past the buffer.
			const size_t buffer_size{ expected_count + 1 };
			auto mb = std::make_unique<char[]>( buffer_size );
			const size_t actual_count{ wcstombs( mb.get(), wide, buffer_size ) };

			Assert(expected_count == actual_count);
			if (expected_count == actual_count)
			{
				return mb;
			}
		}
	}

	return std::unique_ptr<char[]>{ new char[3]{"NA"} };
}

} // end extern "C++"

void VInvalidParameterHandler( const wchar_t* expression,
   const wchar_t* function, 
   const wchar_t* file, 
   unsigned int line, 
   [[maybe_unused]] uintptr_t pReserved)
{
	const auto mb_expression = Wide2Multibyte( expression );

	const auto mb_function = Wide2Multibyte( function );

	const auto mb_file = Wide2Multibyte( file );

	char buffer[1024];
	snprintf( buffer,
		std::size(buffer),
		"%s(%u)_%s_%s_InvalidParameterHandler",
		mb_file.get(),
		line,
		mb_function.get(),
		mb_expression.get() );

	// dimhotepus: Better prefix for invalid parameter handler.
	WriteMiniDumpOrBreak( 1, buffer );
}

// Restore compiler optimizations.
#pragma optimize("", on)

namespace {

// Helper class for registering error callbacks. See above for details.
// dimhotepus: We still need it even as Google breakpad installs same handlers.
// dimhotepus: Reason is we use static CRT and Google breakpad handlers are invoked only in installed module.
// dimhotepus: So we need to install handlers in every module to work. 
class ErrorHandlerRegistrar {
 public:
  ErrorHandlerRegistrar() noexcept
      : purecall_handler_{VPureCall},
        invalid_parameter_handler_{VInvalidParameterHandler} {}

 private:
  // dimhotepus: Restore old handlers on exit.
  const s1::win::ScopedPurecallHandler purecall_handler_;
  const s1::win::ScopedInvalidParameterHandler invalid_parameter_handler_;
};

static ErrorHandlerRegistrar s_ErrorHandlerRegistration;

}  // namespace

#endif  // !defined( _MT ) || !defined( _DLL )

#if !defined(NDEBUG)
 
// wrapper which passes no debug info; not available in debug
#ifndef	SUPPRESS_INVALID_PARAMETER_NO_INFO
void __cdecl _invalid_parameter_noinfo()
{
    Assert(0);
}
#endif

#endif /* !defined(NDEBUG) */

#if !defined(NDEBUG) || defined( USE_MEM_DEBUG )

int __cdecl __crtMessageWindowW( int , const wchar_t * , const wchar_t * ,
								 const wchar_t * , const wchar_t *  )
{
	Assert(0);
	return 0;
}

int __cdecl _CrtDbgReportV( int , const wchar_t *, int , 
						    const wchar_t *, const wchar_t *, va_list  )
{
	Assert(0);
	return 0;
}

#endif  /* !defined(NDEBUG) || defined( USE_MEM_DEBUG ) */

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(count * size)
extern "C" __declspec(allocator) void * __cdecl _recalloc_dbg
(
	_Pre_maybenull_ _Post_invalid_ void * memblock,
	_In_                           size_t count,
	_In_                           size_t size,
	_In_                           int ,
	_In_opt_z_                     const char * szFileName,
	_In_                           int nLine
)
{
	return _aligned_offset_recalloc_dbg(memblock, count, size, 0, 0, szFileName, nLine);
}

#endif

} // end extern "C"
#endif // _WIN32

// Most files include this file, so when it's used it adds an extra .ValveDbg section,
// to help identify debug binaries.
#ifdef _WIN32
	#ifndef NDEBUG
		#pragma data_seg("ValveDBG") 
		volatile const char* DBG = "*** DEBUG STUB ***";
	#endif
#endif

#endif

// Extras added prevent dbgheap.obj from being included - DAL
#ifdef _WIN32

extern "C"
{
void * __cdecl _heap_alloc_base(size_t)
{
	Assert(0);
	return nullptr;
}

void * __cdecl _heap_alloc_dbg( size_t nSize, int , const char * , int )
{
	return _heap_alloc(nSize);
}

void __cdecl _free_nolock( void * pUserData)
{
	// I don't think the second param is used in memoverride
	_free_dbg(pUserData, 0);
}

void __cdecl _free_dbg_nolock( void * pUserData, int )
{
	_free_dbg(pUserData, 0);
}

// crtdbg.h

_CRT_ALLOC_HOOK __cdecl _CrtGetAllocHook()
{
	Assert(0); 
	return nullptr;
}
_CRT_ALLOC_HOOK __cdecl _CrtSetAllocHook( _In_opt_ _CRT_ALLOC_HOOK  )
{
	DebuggerBreak();
	return nullptr;
}

_CRT_DUMP_CLIENT __cdecl _CrtGetDumpClient()
{
	Assert(0); 
	return nullptr;
}
_CRT_DUMP_CLIENT __cdecl _CrtSetDumpClient( _In_opt_ _CRT_DUMP_CLIENT )
{
	return nullptr;
}

int __cdecl _CrtCheckMemory()
{
	// FIXME: Remove this when we re-implement the heap
	return g_pMemAlloc->CrtCheckMemory( );
}

void __cdecl _CrtDoForAllClientObjects
(
	[[maybe_unused]] _In_ _CrtDoForAllClientObjectsCallback callback,
	[[maybe_unused]] _In_ void* context
)
{
	Assert(0);
}

int _CrtDumpMemoryLeaks()
{
	return 0;
}

int __cdecl _CrtIsMemoryBlock
(
	_In_opt_  const void *,
	_In_      unsigned int ,
	_Out_opt_ long *,
	_Out_opt_ char **,
	_Out_opt_ int *
)
{
	DebuggerBreak();
	return 1;
}

_Check_return_
int __cdecl _CrtIsValidHeapPointer( _In_opt_ const void *pMem )
{
	return g_pMemAlloc->CrtIsValidHeapPointer( pMem );
}

_Check_return_
int __cdecl _CrtIsValidPointer
(
	_In_opt_ const void *pMem,
	_In_ unsigned int size,
	_In_ int access
)
{
	return g_pMemAlloc->CrtIsValidPointer( pMem, size, access );
}

void __cdecl _CrtMemCheckpoint( _Out_ _CrtMemState *pState )
{
	// FIXME: Remove this when we re-implement the heap
	g_pMemAlloc->CrtMemCheckpoint( pState );
}

int __cdecl _CrtMemDifference
(
	_Out_ _CrtMemState *,
	_In_  const _CrtMemState * ,
	_In_  const _CrtMemState *
)
{
	DebuggerBreak();
	return FALSE;
}

void __cdecl _CrtMemDumpAllObjectsSince( _In_opt_ const _CrtMemState * )
{
	DebuggerBreak();
}

void __cdecl _CrtMemDumpStatistics( _In_ const _CrtMemState * )
{
	DebuggerBreak();
}

_Check_return_
int __cdecl _CrtReportBlockType( _In_opt_ const void * )
{
	return 0;
}

long __cdecl _CrtSetBreakAlloc( _In_ long lNewBreakAlloc )
{
	return g_pMemAlloc->CrtSetBreakAlloc( lNewBreakAlloc );
}

int __cdecl _CrtSetDbgFlag( _In_ int nNewFlag )
{
	return g_pMemAlloc->CrtSetDbgFlag( nNewFlag );
}

//-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//
// Debug Reporting
//
//-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+

int __cdecl _CrtDbgReport
(
	_In_       int nRptType,
	_In_opt_z_ const char * szFile,
	_In_       int nLine,
	_In_opt_z_ const char * szModule,
	_In_opt_z_ const char * szFormat,
	...
)
{
	static char output[1024];
	va_list args;
	if ( szFormat )
	{
		va_start( args, szFormat ); //-V2019 //-V2018
		// The vsnprintf function always writes a null terminator, even if it truncates the output.
		vsnprintf( output, sizeof( output ), szFormat, args );
		va_end( args );
	}
	else
	{
		output[0] = 0;
	}

	return g_pMemAlloc->CrtDbgReport( nRptType, szFile, nLine, szModule, output );
}

int __cdecl _CrtDbgReportW
(
	_In_       int level,
	_In_opt_z_ const wchar_t * fileName,
	_In_       int line,
	_In_opt_z_ const wchar_t * moduleName,
	_In_opt_z_ const wchar_t * fmt,
	...
)
{
	wchar_t buffer[1024];

	if ( fmt )
	{
		va_list va;
		va_start( va, fmt );
		vswprintf_s( buffer, fmt, va );
		va_end( va );
	}
	else
	{
		swprintf_s( buffer, L"%s(%d) - %s: N/A trace", fileName, line, moduleName );
	}
	
	// Hammer is MFC app and MFC uses TRACE to write traces which calls us.
	if ( level == _CRT_WARN || level == _CRT_ERROR )
	{
		Warning( "%S\n", buffer );
	}
	else if ( level == _CRT_ASSERT )
	{
		AssertMsg( false, "%S", buffer );
	}

	return 0;
}

int __cdecl _VCrtDbgReportA
(
	_In_       int ,
	_In_opt_   void* ,
	_In_opt_z_ const char * ,
	_In_       int ,
	_In_opt_z_ const char * ,
	_In_opt_z_ const char * ,
	va_list
)
{
	Assert(0);
	return 0;
}

int __cdecl _VCrtDbgReportW
(
	[[maybe_unused]] _In_       int            ReportType,
	[[maybe_unused]] _In_opt_   void*          ReturnAddress,
	[[maybe_unused]] _In_opt_z_ wchar_t const* FileName,
	[[maybe_unused]] _In_       int            LineNumber,
	[[maybe_unused]] _In_opt_z_ wchar_t const* ModuleName,
	[[maybe_unused]] _In_opt_z_ wchar_t const* Format,
	[[maybe_unused]] va_list                   ArgList
)
{
	Assert(0);
	return 0;
}

_HFILE __cdecl _CrtSetReportFile
(
	_In_     int nRptType,
	_In_opt_ _HFILE hFile
)
{
	return static_cast<_HFILE>( g_pMemAlloc->CrtSetReportFile( nRptType, hFile ) );
}

int __cdecl _CrtSetReportMode
(
	_In_ int nReportType,
	_In_ int nReportMode
)
{
	return g_pMemAlloc->CrtSetReportMode( nReportType, nReportMode );
}

long _crtAssertBusy = -1;

_CRT_REPORT_HOOK __cdecl _CrtGetReportHook()
{
	return nullptr;
}

_CRT_REPORT_HOOK __cdecl _CrtSetReportHook
(
	_In_opt_ _CRT_REPORT_HOOK pfnNewHook
)
{
	return reinterpret_cast<_CRT_REPORT_HOOK>( g_pMemAlloc->CrtSetReportHook( reinterpret_cast<void*>(pfnNewHook) ) ); //-V206
}

int __cdecl _CrtSetReportHook2
(
	_In_ int,
	_In_opt_ _CRT_REPORT_HOOK pfnNewHook
)
{
	_CrtSetReportHook( pfnNewHook );
	return 0;
}

int __cdecl _CrtSetReportHookW2
(
	[[maybe_unused]] _In_     int               Mode,
    [[maybe_unused]] _In_opt_ _CRT_REPORT_HOOKW PFnNewHook
)
{
	Assert(0);
	return 0;
}

// Heap debug routines.

void __cdecl _aligned_free_dbg
(
  _Pre_maybenull_ _Post_invalid_ void * block
)
{
    _aligned_free(block);
}

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
__declspec(allocator) void * __cdecl _aligned_malloc_dbg
(
  _In_ size_t size,
  _In_ size_t align,
  _In_opt_z_ const char * ,
  _In_ int
)
{
    return _aligned_malloc(size, align);
}

size_t __cdecl _aligned_msize_dbg
(
  _Pre_notnull_ void* block,
  _In_ size_t align,
  _In_ size_t offset
)
{
    return _aligned_msize(block, align, offset);
}

_Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
__declspec(allocator) void *__cdecl _aligned_offset_malloc_dbg
(
  _In_ size_t size,
  _In_ size_t align,
  _In_ size_t offset,
  _In_opt_z_ const char *,
  _In_ int)
{
    return _aligned_offset_malloc(size, align, offset);
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
__declspec(allocator) void * __cdecl _aligned_offset_realloc_dbg
(
  _Pre_maybenull_ _Post_invalid_ void * memblock,
  _In_ size_t size,
  _In_ size_t align,
  _In_ size_t offset,
  _In_opt_z_ const char * ,
  _In_ int
)
{
    return _aligned_offset_realloc(memblock, size, align, offset);
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(count * size)
__declspec(allocator) void* __cdecl _aligned_offset_recalloc_dbg
(
  _Pre_maybenull_ _Post_invalid_ void* block,
  _In_ size_t count,
  _In_ size_t size,
  _In_ size_t align,
  _In_ size_t offset,
  _In_opt_z_ char const*,
  _In_ int
)
{
    return _aligned_offset_recalloc(block, count, size, align, offset);
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(size)
__declspec(allocator) void * __cdecl _aligned_realloc_dbg
(
  _Pre_maybenull_ _Post_invalid_ void *memblock,
  _In_ size_t size,
  _In_ size_t align,
  _In_opt_z_ const char * ,
  _In_ int
)
{
    return _aligned_realloc(memblock, size, align);
}

_Success_(return != 0) _Check_return_ _Ret_maybenull_ _Post_writable_byte_size_(count * size)
void *__cdecl _aligned_recalloc_dbg
(
  _Pre_maybenull_ _Post_invalid_ void *memblock,
  _In_ size_t count,
  _In_ size_t size,
  _In_ size_t align,
  [[maybe_unused]] _In_opt_z_ const char *f_name,
  [[maybe_unused]] _In_ int line_n
)
{
    return _aligned_recalloc(memblock, count, size, align);
}

} // end extern "C"

#endif // !STEAM && !NO_MALLOC_OVERRIDE

#endif // _WIN32
