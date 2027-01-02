// Copyright Valve Corporation, All rights reserved.

#include "stdafx.h"


// dimhotepus: tier1/strtools.h dropped: nothing from it is used here and
// tier0 must not depend on tier1 (tier1 links against tier0).
#include "tier0/dynfunction.h"
#ifdef _WIN32
	#include "winlite.h"
	#include <process.h>

	#include "scoped_dll.h"

#elif defined(POSIX)

#if !defined(OSX)
	// dimhotepus: <fcntl.h> / <unistd.h>, the <sys/...> spellings are
	// non-standard (musl warns, other libcs may lack them).
	#include <fcntl.h>
	#include <unistd.h>
	#define sem_unlink( arg )
	// dimhotepus: File-local macros carry the S1_ prefix so they cannot clash
	// with system / SDK / other projects' names.
	#define S1_OS_TO_PTHREAD(x) ((pthread_t)(x))
#else
	#define pthread_yield pthread_yield_np
	#include <mach/thread_act.h>
	#include <mach/mach.h>
	// dimhotepus: ThreadId_t is pthread_t on POSIX (was mach port here).
	#define S1_OS_TO_PTHREAD(x) ((pthread_t)(x))
#endif // !OSX

#ifdef LINUX
#include <dlfcn.h> // RTLD_NEXT
#endif

typedef int (*PTHREAD_START_ROUTINE)(
    void *lpThreadParameter
    );
typedef PTHREAD_START_ROUTINE LPTHREAD_START_ROUTINE;
#include <sched.h>
#include <exception>
#include <cerrno>
#include <csignal>
#include <pthread.h>
#include <sys/time.h>
#include <ctime>
#include <sys/resource.h>
#ifdef LINUX
#include <sys/syscall.h> // dimhotepus: gettid / tgkill.
#endif
#if defined(PLATFORM_FREEBSD)
// dimhotepus: pthread_setname_np, pthread_setaffinity_np, pthread_timedjoin_np,
// pthread_suspend_np / pthread_resume_np, cpuset_t.
#include <pthread_np.h>
#include <sys/cpuset.h>
#endif
#define GetLastError() errno
typedef void *LPVOID;
#endif

#include "tier0/valve_minmax_off.h"
#include <memory>
#include "tier0/valve_minmax_on.h"

#include "tier0/threadtools.h"
#include "tier0/vcrmode.h"

#ifdef _X360
#include "xbox/xbox_win32stubs.h"
#endif

#include "tier0/vprof_telemetry.h"

// Must be last header...
#include "tier0/memdbgon.h"

#define S1_THREADS_DEBUG 1

// Need to ensure initialized before other clients call in for main thread ID
#ifdef _WIN32
#pragma warning(disable:4073)
#pragma init_seg(lib)
#endif

#ifdef _WIN32
ASSERT_INVARIANT(TT_SIZEOF_CRITICALSECTION == sizeof(CRITICAL_SECTION));
ASSERT_INVARIANT(TT_INFINITE == INFINITE);
#endif

//-----------------------------------------------------------------------------
// Simple thread functions. 
// Because _beginthreadex uses stdcall, we need to convert to cdecl
//-----------------------------------------------------------------------------
struct ThreadProcInfo_t
{
	ThreadProcInfo_t( ThreadFunc_t pfnThread_, void *pParam_ )
	  : pfnThread( pfnThread_ ),
		pParam( pParam_ )
	{
	}
	
	ThreadFunc_t pfnThread;
	void *		 pParam;
};

//---------------------------------------------------------

#ifdef _WIN32
static unsigned __stdcall ThreadProcConvert( void *pParam )
#elif defined(POSIX)
static void *ThreadProcConvert( void *pParam )
#else
#error "Please define your platform"
#endif
{
	ThreadProcInfo_t info = *((ThreadProcInfo_t *)pParam);
	delete ((ThreadProcInfo_t *)pParam);
#ifdef _WIN32
	return (*info.pfnThread)(info.pParam);
#elif defined(POSIX)
	// dimhotepus: Go through uintptr_t, direct unsigned -> void* cast is ill-formed on 64-bit.
	return reinterpret_cast<void *>( static_cast<uintptr_t>( (*info.pfnThread)(info.pParam) ) );
#else
#error "Please define your platform"
#endif
}


//---------------------------------------------------------

ThreadHandle_t CreateSimpleThread( ThreadFunc_t pfnThread, void *pParam, ThreadId_t *pID, unsigned stackSize )
{
	// dimhotepus: Allocate once so we can free it if thread creation fails (was leaked).
	auto *info = new ThreadProcInfo_t( pfnThread, pParam );
#ifdef _WIN32
	ThreadId_t idIgnored;
	if ( !pID )
		pID = &idIgnored;
	HANDLE h = VCRHook_CreateThread(nullptr, stackSize, reinterpret_cast<void*>(ThreadProcConvert), info, CREATE_SUSPENDED, pID);
	// dimhotepus: VCRHook_CreateThread returns nullptr on failure.
	if ( h != nullptr )
	{
		Plat_ApplyHardwareDataBreakpointsToNewThread( *pID );
		ResumeThread( h );
		return (ThreadHandle_t)h;
	}
	delete info;
	return nullptr;
#elif defined(POSIX)
	pthread_t tid;

	// If we need to create threads that are detached right out of the gate, we would need to do something like this:
	//   pthread_attr_t attr;
	//   int rc = pthread_attr_init(&attr);
	//   rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	//   ... pthread_create( &tid, &attr, ... ) ...
	//   rc = pthread_attr_destroy(&attr);
	//   ... pthread_join will now fail

	int ret = pthread_create( &tid, NULL, ThreadProcConvert, info );
	if ( ret )
	{
		delete info;
		// There are only PTHREAD_THREADS_MAX number of threads, and we're probably leaking handles if ret == EAGAIN here?
		Error( "CreateSimpleThread: pthread_create failed. Someone not calling pthread_detach() or pthread_join. Ret:%d\n", ret );
		return nullptr;
	}
	if ( pID )
		*pID = (ThreadId_t)tid;
	// dimhotepus: Cast to ThreadId_t.
	Plat_ApplyHardwareDataBreakpointsToNewThread( (ThreadId_t)tid );
	return (ThreadHandle_t)tid;
#endif
}

ThreadHandle_t CreateSimpleThread( ThreadFunc_t pfnThread, void *pParam, unsigned stackSize )
{
	return CreateSimpleThread( pfnThread, pParam, nullptr, stackSize );
}

PLATFORM_INTERFACE void ThreadDetach( [[maybe_unused]] ThreadHandle_t hThread )
{
#if defined( POSIX )
	// The resources of this thread will be freed immediately when it terminates,
	//  instead of waiting for another thread to perform PTHREAD_JOIN.
	pthread_t tid = ( pthread_t )hThread;

	pthread_detach( tid );
#endif
}

bool ReleaseThreadHandle( ThreadHandle_t hThread )
{
#ifdef _WIN32
	return ( CloseHandle( hThread ) != 0 );
#else
	return true;
#endif
}

//-----------------------------------------------------------------------------
//
// Wrappers for other simple threading operations
//
//-----------------------------------------------------------------------------

void ThreadSleep(unsigned nMilliseconds)
{
	
	// dimhotepus: Do not use std thread APIs. Causes issues with ASAN.
#ifdef _WIN32
	Sleep(nMilliseconds);
#else
	// dimhotepus: usleep(ms * 1000) overflowed unsigned after ~71 min, and usleep(0) does not yield. Use nanosleep / sched_yield.
	if ( nMilliseconds == 0 )
	{
		sched_yield();
		return;
	}
	timespec ts;
	ts.tv_sec = static_cast<time_t>( nMilliseconds / 1000 );
	ts.tv_nsec = static_cast<long>( nMilliseconds % 1000 ) * 1000000L;
	while ( nanosleep( &ts, &ts ) == -1 && errno == EINTR )
	{
		// do nothing.
	}
#endif
}

//-----------------------------------------------------------------------------

#ifndef ThreadGetCurrentId
ThreadId_t ThreadGetCurrentId()
{
#ifdef _WIN32
	return GetCurrentThreadId();
#elif defined(POSIX)
	return (ThreadId_t)pthread_self();
#endif
}
#endif

//-----------------------------------------------------------------------------
ThreadHandle_t ThreadGetCurrentHandle()
{
#ifdef _WIN32
	return (ThreadHandle_t)GetCurrentThread();
#elif defined(POSIX)
	return (ThreadHandle_t)pthread_self();
#endif
}

// On PS3, this will return true for zombie threads
// dimhotepus: static, internal helper (not declared in any header, and
// not exported under -fvisibility=hidden anyway).  Only CThread on Windows
// calls it, hence [[maybe_unused]].
[[maybe_unused]] static bool ThreadIsThreadIdRunning( ThreadId_t uThreadId )
{
#ifdef _WIN32
	bool bRunning = true;
	HANDLE hThread = ::OpenThread( THREAD_QUERY_INFORMATION , false, uThreadId );
	if ( hThread )
	{
		DWORD dwExitCode;
		if( !::GetExitCodeThread( hThread, &dwExitCode ) || dwExitCode != STILL_ACTIVE )
			bRunning = false;

		CloseHandle( hThread );
	}
	else
	{
		bRunning = false;
	}
	return bRunning;
#elif defined( _PS3 )
	
	// will return CELL_OK for zombie threads
	int priority;
	return (sys_ppu_thread_get_priority( uThreadId, &priority ) == CELL_OK );

#elif defined(POSIX)
	pthread_t thread = S1_OS_TO_PTHREAD(uThreadId);
	if ( thread )
	{
		int iResult = pthread_kill( thread, 0 );
		if ( iResult == 0 )
			return true;
	}
	else
	{
		// We really ought not to be passing NULL in to here
		AssertMsg( false, "ThreadIsThreadIdRunning received a null thread ID" );
	}

	return false;
#endif
}

//-----------------------------------------------------------------------------

int ThreadGetPriority( ThreadHandle_t hThread )
{
	if ( !hThread )
	{
		hThread = ThreadGetCurrentHandle();
	}

#ifdef _WIN32
	return ::GetThreadPriority( (HANDLE)hThread );
#elif defined( LINUX )
	// dimhotepus: SCHED_OTHER priority is always 0 on Linux. TP_PRIORITY_* are nice values here, and nice is per OS thread,
	// so we can query current thread only.
	if ( pthread_equal( (pthread_t)hThread, pthread_self() ) )
	{
		errno = 0;
		const int nice = getpriority( PRIO_PROCESS, static_cast<id_t>( syscall( SYS_gettid ) ) );
		if ( errno == 0 )
			return nice;
	}
	return TP_PRIORITY_DEFAULT;
#else
	// dimhotepus: Check the result, thread_param was read uninitialized on
	// failure (MSan: use-of-uninitialized-value).
	struct sched_param thread_param{};
	int policy{ 0 };
	if ( pthread_getschedparam( (pthread_t)hThread, &policy, &thread_param ) != 0 )
		return TP_PRIORITY_DEFAULT;
	return thread_param.sched_priority;
#endif
}

//-----------------------------------------------------------------------------

bool ThreadSetPriority( ThreadHandle_t hThread, int priority )
{
	if ( !hThread )
	{
		hThread = ThreadGetCurrentHandle();
	}

#ifdef _WIN32
	return ( SetThreadPriority(hThread, priority) != 0 );
#elif defined( LINUX )
	// dimhotepus: Was SCHED_OTHER + pthread_setschedparam: always failed for non-zero priority but returned true.
	// Use nice for current thread.  Lowering nice (raising priority) needs privileges, so report real result.
	return pthread_equal( (pthread_t)hThread, pthread_self() ) &&
		setpriority( PRIO_PROCESS, static_cast<id_t>( syscall( SYS_gettid ) ), priority ) == 0;
#elif defined(POSIX)
	// dimhotepus: Report the real result (always returned true).
	struct sched_param thread_param{};
	thread_param.sched_priority = priority;
	return pthread_setschedparam( (pthread_t)hThread, SCHED_OTHER, &thread_param ) == 0;
#endif
}

//-----------------------------------------------------------------------------

void ThreadSetAffinity( ThreadHandle_t hThread, intp nAffinityMask )
{
	if ( !hThread )
	{
		hThread = ThreadGetCurrentHandle();
	}

#ifdef _WIN32
	SetThreadAffinityMask( hThread, nAffinityMask );
#elif defined(LINUX)
	// dimhotepus: Implement affinity on Linux (was no-op).
	cpu_set_t cpuSet;
	CPU_ZERO( &cpuSet );
	// dimhotepus: Bits of intp, not always 64 (32-bit targets shifted past width).
	for ( int i = 0; i < static_cast<int>( sizeof( nAffinityMask ) * CHAR_BIT ) && i < CPU_SETSIZE; i++ )
	{
		if ( ( static_cast<uint64>( nAffinityMask ) >> i ) & 1 )
			CPU_SET( i, &cpuSet );
	}
#if defined(PLATFORM_ANDROID)
	// dimhotepus: Bionic has no pthread_setaffinity_np; sched_setaffinity
	// works on the calling thread only.
	if ( pthread_equal( (pthread_t)hThread, pthread_self() ) )
		sched_setaffinity( 0, sizeof( cpuSet ), &cpuSet );
#else
	pthread_setaffinity_np( (pthread_t)hThread, sizeof( cpuSet ), &cpuSet );
#endif
#elif defined(PLATFORM_FREEBSD)
	// dimhotepus: FreeBSD affinity (was no-op).
	cpuset_t cpuSet;
	CPU_ZERO( &cpuSet );
	for ( int i = 0; i < static_cast<int>( sizeof( nAffinityMask ) * CHAR_BIT ) && i < CPU_SETSIZE; i++ )
	{
		if ( ( static_cast<uint64>( nAffinityMask ) >> i ) & 1 )
			CPU_SET( i, &cpuSet );
	}
	pthread_setaffinity_np( (pthread_t)hThread, sizeof( cpuSet ), &cpuSet );
#elif defined(POSIX)
// 	cpu_set_t cpuSet;
// 	CPU_ZERO( cpuSet );
// 	for( int i = 0 ; i < 32; i++ )
// 	  if ( nAffinityMask & ( 1 << i ) )
// 	    CPU_SET( cpuSet, i );
// 	sched_setaffinity( hThread, sizeof( cpuSet ), &cpuSet );
#endif

}

//-----------------------------------------------------------------------------

ThreadId_t InitMainThread()
{
#ifndef LINUX
	// Skip doing the setname on Linux for the main thread. Here is why...

	// From Pierre-Loup e-mail about why pthread_setname_np() on the main thread
	// in Linux will cause some tools to display "MainThrd" as the executable name:
	//
	// You have two things in procfs, comm and cmdline.  Each of the threads have
	// a different `comm`, which is the value you set through pthread_setname_np
	// or prctl(PR_SET_NAME).  Top can either display cmdline or comm; it
	// switched to display comm by default; htop still displays cmdline by
	// default. Top -c will output cmdline rather than comm.
	// 
	// If you press 'H' while top is running it will display each thread as a
	// separate process, so you will have different entries for MainThrd,
	// MatQueue0, etc with their own CPU usage.  But when that mode isn't enabled
	// it just displays the 'comm' name from the first thread.
	ThreadSetDebugName( "MainThrd" );
#endif

#ifdef _WIN32
	return ThreadGetCurrentId();
#elif defined(POSIX)
	// dimhotepus: Keep ids consistent with ThreadGetCurrentId.
	return ThreadGetCurrentId();
#endif
}

ThreadId_t g_ThreadMainThreadID = InitMainThread();

bool ThreadInMainThread()
{
	return ( ThreadGetCurrentId() == g_ThreadMainThreadID );
}

//-----------------------------------------------------------------------------
void DeclareCurrentThreadIsMainThread()
{
	g_ThreadMainThreadID = ThreadGetCurrentId();
}

bool ThreadJoin( ThreadHandle_t hThread, unsigned timeout )
{
	// You should really never be calling this with a NULL thread handle. If you
	// are then that probably implies a race condition or threading misunderstanding.
	Assert( hThread );
	if ( !hThread )
	{
		return false;
	}

#ifdef _WIN32
	DWORD dwWait = VCRHook_WaitForSingleObject((HANDLE)hThread, timeout);
	if ( dwWait == WAIT_TIMEOUT)
		return false;
	// dimhotepus: Old condition treated WAIT_FAILED as success.
	if ( dwWait != WAIT_OBJECT_0 )
	{
		// WAIT_TIMEOUT
		// WAIT_ABANDONED
		// WAIT_FAILED
		std::string error = dwWait == WAIT_FAILED
			? std::system_category().message( ::GetLastError() )
			: "N/A";
		AssertMsg( false,
			"WaitForSingleObject(0x%p, %u) failed with %lu: %s.",
			hThread,
			timeout,
			dwWait,
			error.c_str() );
		return false;
	}
#elif ( defined(LINUX) && !defined(PLATFORM_ANDROID) ) || defined(PLATFORM_FREEBSD)
	// dimhotepus: Bionic has no pthread_timedjoin_np (Android didn't link);
	// FreeBSD has it, so it honors the timeout too.
	if ( timeout != TT_INFINITE )
	{
		// dimhotepus: Respect timeout on Linux.
		timespec ts;
		clock_gettime( CLOCK_REALTIME, &ts );
		const uint64 nNs = static_cast<uint64>( ts.tv_nsec ) + static_cast<uint64>( timeout ) * 1000000ull;
		ts.tv_sec += static_cast<time_t>( nNs / 1000000000ull );
		ts.tv_nsec = static_cast<long>( nNs % 1000000000ull );
		if ( pthread_timedjoin_np( (pthread_t)hThread, NULL, &ts ) != 0 )
			return false;
	}
	else if ( pthread_join( (pthread_t)hThread, NULL ) != 0 )
		return false;
#elif defined(POSIX)
	if ( pthread_join( (pthread_t)hThread, NULL ) != 0 )
		return false;
#endif
	return true;
}

#ifdef POSIX
// dimhotepus: Set name by pthread_t (not by ThreadId_t, which is OS thread id and can not be converted to pthread_t).
static void SetPthreadDebugName( [[maybe_unused]] pthread_t thread, [[maybe_unused]] const char *pszName )
{
// dimhotepus: FreeBSD 12.2+ has the Linux-style pthread_setname_np.
#if defined( LINUX ) || defined( PLATFORM_FREEBSD )
	// The thread name is a meaningful C language string, whose length is
	// restricted to 16 characters, including the terminating null byte ('\0').
	char szThreadName[ 16 ];
	strncpy( szThreadName, pszName, std::size( szThreadName ) );
	szThreadName[ std::size( szThreadName ) - 1 ] = 0;

	pthread_setname_np( thread, szThreadName );
#elif defined( OSX )
	// MacOS only supports set name for current thread.
	if ( pthread_equal( thread, pthread_self() ) )
	{
		char szThreadName[ 64 ];
		strncpy( szThreadName, pszName, std::size( szThreadName ) );
		szThreadName[ std::size( szThreadName ) - 1 ] = 0;

		pthread_setname_np( szThreadName );
	}
#endif
}
#endif

#ifdef RAD_TELEMETRY_ENABLED
void TelemetryThreadSetDebugName( ThreadId_t id, const char *pszName );
#endif

//-----------------------------------------------------------------------------

void ThreadSetDebugName( ThreadId_t id, const char *pszName )
{
	if( !pszName )
		return;

#ifdef RAD_TELEMETRY_ENABLED
	TelemetryThreadSetDebugName( id, pszName );
#endif

#ifdef _WIN32
	// dimhotepus: Always set thread debug name, not just for debug session.
	{
		HANDLE handle = OpenThread( STANDARD_RIGHTS_READ | THREAD_SET_INFORMATION,
			FALSE,
			id != INVALID_THREAD_ID ? id : GetThreadId( GetCurrentThread() ) );
		RunCodeAtScopeExitOpt( handle, ::CloseHandle( handle ) );
		if ( handle )
		{
			const size_t wcharsNeeded = mbstowcs( nullptr, pszName, INT_MAX );
			// dimhotepus: (size_t)-1 on invalid multibyte sequence made descriptionSize 0 and index -1 below.
			if ( wcharsNeeded == static_cast<size_t>( -1 ) )
				return;
			const size_t descriptionSize = (wcharsNeeded + 1) * sizeof(wchar_t);
			auto *description = static_cast<wchar_t*>( stackalloc( descriptionSize ) );

			[[maybe_unused]] const size_t wcharsConverted = mbstowcs( description, pszName, wcharsNeeded + 1 );
			Assert( wcharsNeeded == wcharsConverted );
			description[descriptionSize / sizeof(wchar_t) - 1] = L'\0';

			::SetThreadDescription( handle, description );
		}
	}
#elif defined( _LINUX ) || defined( PLATFORM_FREEBSD )
	// dimhotepus: ThreadId_t is pthread_t on POSIX.
	SetPthreadDebugName( id == INVALID_THREAD_ID ? pthread_self() : (pthread_t)id, pszName );
#elif defined( OSX )
	// dimhotepus: MacOS only supports set name for current thread.
	if ( id == ThreadGetCurrentId() || id == INVALID_THREAD_ID )
	{
		// The thread name is a meaningful C language string, whose length is
		// restricted to 64 characters, including the terminating null byte ('\0').
		char szThreadName[ 64 ];
		strncpy( szThreadName, pszName, std::size( szThreadName ) );
		szThreadName[ std::size( szThreadName ) - 1 ] = 0;

		pthread_setname_np( szThreadName );
	}
#endif
}


//-----------------------------------------------------------------------------

#ifdef _WIN32
ASSERT_INVARIANT( TW_FAILED == WAIT_FAILED );
ASSERT_INVARIANT( TW_TIMEOUT  == WAIT_TIMEOUT );
ASSERT_INVARIANT( WAIT_OBJECT_0 == 0 );

// dimhotepus: int -> unsigned.
[[nodiscard]] unsigned ThreadWaitForObjects( int nEvents, const HANDLE *pHandles, bool bWaitAll, unsigned timeout )
{
	return VCRHook_WaitForMultipleObjects( nEvents, pHandles, bWaitAll, timeout );
}
#endif


//-----------------------------------------------------------------------------
// Used to thread LoadLibrary on the 360
//-----------------------------------------------------------------------------
static ThreadedLoadLibraryFunc_t s_ThreadedLoadLibraryFunc = nullptr;
PLATFORM_INTERFACE void SetThreadedLoadLibraryFunc( ThreadedLoadLibraryFunc_t func )
{
	s_ThreadedLoadLibraryFunc = func;
}

PLATFORM_INTERFACE ThreadedLoadLibraryFunc_t GetThreadedLoadLibraryFunc()
{
	return s_ThreadedLoadLibraryFunc;
}


//-----------------------------------------------------------------------------
//
//-----------------------------------------------------------------------------

CThreadSyncObject::CThreadSyncObject()
#ifdef _WIN32
  : m_hSyncObject( nullptr ), m_bCreatedHandle(false)
#elif defined(POSIX)
  : m_bInitalized( false )
#endif
{
}

//---------------------------------------------------------

CThreadSyncObject::~CThreadSyncObject()
{
#ifdef _WIN32
   if ( m_hSyncObject && m_bCreatedHandle )
   {
      if ( !CloseHandle(m_hSyncObject) )
	  {
		  AssertMsg(
			  false,
			  "Failed to close handle 0x%p: %s.",
			  m_hSyncObject,
			  std::system_category().message( ::GetLastError() ).c_str() );
		  Warning( "CloseHandle(0x%p) failed: %s.\n",
			  m_hSyncObject,
			  std::system_category().message( ::GetLastError() ).c_str() );
	  }
   }
#elif defined(POSIX)
   if ( m_bInitalized )
   {
	pthread_cond_destroy( &m_Condition );
        pthread_mutex_destroy( &m_Mutex );
	m_bInitalized = false;
   }
#endif
}

//---------------------------------------------------------

bool CThreadSyncObject::operator!() const
{
#ifdef _WIN32
   return !m_hSyncObject;
#elif defined(POSIX)
   return !m_bInitalized;
#endif
}

//---------------------------------------------------------

void CThreadSyncObject::AssertUseable()
{
#ifdef S1_THREADS_DEBUG
#ifdef _WIN32
   AssertMsg( m_hSyncObject, "Thread synchronization object is unuseable" );
#elif defined(POSIX)
   AssertMsg( m_bInitalized, "Thread synchronization object is unuseable" );
#endif
#endif
}

//---------------------------------------------------------

bool CThreadSyncObject::Wait( uint32 dwTimeout )
{
#ifdef S1_THREADS_DEBUG
   AssertUseable();
#endif
#ifdef _WIN32
   return ( VCRHook_WaitForSingleObject( m_hSyncObject, dwTimeout ) == WAIT_OBJECT_0 );
#elif defined(POSIX)
    pthread_mutex_lock( &m_Mutex );
    bool bRet = false;
    if ( m_cSet > 0 )
    {
        bRet = true;
        m_bWakeForEvent = false;
    }
    else
    {
        int ret = 0;

        // dimhotepus: Compute deadline once. Was recomputed after every spurious wakeup, so timeouts could stretch.
        timespec deadline;
        const auto armDeadline = [&]()
        {
            timespec now;
            // dimhotepus: Must use the clock the condition variable was
            // created with: monotonic everywhere but Apple (no
            // pthread_condattr_setclock there).  FreeBSD/Android used wall
            // clock, so a clock change shortened or stretched waits.
#if !defined( PLATFORM_APPLE )
            clock_gettime( CLOCK_MONOTONIC, &now );
#else
            clock_gettime( CLOCK_REALTIME, &now );
#endif
            const uint64 nNs = (uint64)now.tv_nsec + (uint64)dwTimeout * 1000000ull;
            deadline.tv_sec = now.tv_sec + static_cast<time_t>( nNs / 1000000000ull );
            deadline.tv_nsec = static_cast<long>( nNs % 1000000000ull );
        };
        armDeadline();

        while ( !m_bWakeForEvent && ret != ETIMEDOUT )
        {
            do
            {
                ret = pthread_cond_timedwait( &m_Condition, &m_Mutex, &deadline );
            }
            while( ret == EINTR );

            bRet = ( ret == 0 );

            if ( m_bManualReset )
            {
                if ( m_cSet )
                {
                    bRet = true;
                    break;
                }
            }
            // dimhotepus: No 10 ms polling anymore (Set broadcasts). "Infinite" is ~49 days, re-arm when it ends.
            // Was manual-reset only, so an infinite auto-reset wait returned false after ~49 days.
            if ( dwTimeout == TT_INFINITE && ret == ETIMEDOUT && !m_bWakeForEvent )
            {
                ret = 0; // force the loop to spin back around
                armDeadline();
            }
        }

        if ( bRet )
            m_bWakeForEvent = false;
    }
    if ( !m_bManualReset && bRet )
        m_cSet = 0;
    pthread_mutex_unlock( &m_Mutex );
    return bRet;
#endif
}

//-----------------------------------------------------------------------------
//
//-----------------------------------------------------------------------------

CThreadEvent::CThreadEvent( bool bManualReset )
{
#ifdef _WIN32
    m_hSyncObject = CreateEvent( nullptr, bManualReset, FALSE, nullptr );
	m_bCreatedHandle = true;
    AssertMsg(m_hSyncObject, "Failed to create event: %s",
		std::system_category().message(::GetLastError()).c_str() );
#elif defined( POSIX )
    pthread_mutexattr_t Attr;
    pthread_mutexattr_init( &Attr );
    pthread_mutex_init( &m_Mutex, &Attr );
    pthread_mutexattr_destroy( &Attr );
    // dimhotepus: Use monotonic clock for timeouts on Linux, wall clock jumps must not break waits.
    pthread_condattr_t condAttr;
    pthread_condattr_init( &condAttr );
    // dimhotepus: Monotonic on every POSIX that supports it (FreeBSD, Android
    // too), not only LINUX.  Wait() computes deadlines on the same clock.
#if !defined( PLATFORM_APPLE )
    pthread_condattr_setclock( &condAttr, CLOCK_MONOTONIC );
#endif
    pthread_cond_init( &m_Condition, &condAttr );
    pthread_condattr_destroy( &condAttr );
    m_bInitalized = true;
    m_cSet = 0;
	m_bWakeForEvent = false;
    m_bManualReset = bManualReset;
#else
#error "Implement me"
#endif
}

#ifdef _WIN32
CThreadEvent::CThreadEvent( HANDLE hHandle )
{
	m_hSyncObject = hHandle;
	m_bCreatedHandle = false;
	AssertMsg(m_hSyncObject, "Null event passed into constructor" );
}
#endif

//-----------------------------------------------------------------------------
//
//-----------------------------------------------------------------------------


//---------------------------------------------------------

bool CThreadEvent::Set()
{
   AssertUseable();
#ifdef _WIN32
   return ( SetEvent( m_hSyncObject ) != 0 );
#elif defined(POSIX)
    pthread_mutex_lock( &m_Mutex );
    m_cSet = 1;
	m_bWakeForEvent = true;
    // dimhotepus: Manual reset event releases ALL waiters. Signal woke one, others relied on 10 ms polling.
    int ret = m_bManualReset ? pthread_cond_broadcast( &m_Condition ) : pthread_cond_signal( &m_Condition );
    pthread_mutex_unlock( &m_Mutex );
    return ret == 0;
#endif
}

//---------------------------------------------------------

bool CThreadEvent::Reset()
{
#ifdef S1_THREADS_DEBUG
   AssertUseable();
#endif
#ifdef _WIN32
   return ( ResetEvent( m_hSyncObject ) != 0 );
#elif defined(POSIX)
	pthread_mutex_lock( &m_Mutex );
	m_cSet = 0;
	m_bWakeForEvent = false;
	pthread_mutex_unlock( &m_Mutex );
	return true; 
#endif
}

//---------------------------------------------------------

bool CThreadEvent::Check()
{
#ifdef S1_THREADS_DEBUG
   AssertUseable();
#endif
	return Wait( 0 );
}



bool CThreadEvent::Wait( uint32 dwTimeout )
{
	return CThreadSyncObject::Wait( dwTimeout );
}

#ifdef _WIN32
//-----------------------------------------------------------------------------
//
// CThreadSemaphore
//
// To get Posix implementation, try http://www-128.ibm.com/developerworks/eserver/library/es-win32linux-sem.html
//
//-----------------------------------------------------------------------------

CThreadSemaphore::CThreadSemaphore( long initialValue, long maxValue )
{
	if ( maxValue )
	{
		AssertMsg( maxValue > 0, "Invalid max value for semaphore" );
		AssertMsg( initialValue >= 0 && initialValue <= maxValue, "Invalid initial value for semaphore" );

		m_hSyncObject = CreateSemaphore( nullptr, initialValue, maxValue, nullptr );

		AssertMsg(m_hSyncObject, "Failed to create semaphore: %s",
			std::system_category().message(::GetLastError()).c_str() );
	}
	else
	{
		m_hSyncObject = nullptr;
	}
}

//---------------------------------------------------------

bool CThreadSemaphore::Release( long releaseCount, long *pPreviousCount )
{
#ifdef THRDTOOL_DEBUG
   AssertUseable();
#endif
   return ( ReleaseSemaphore( m_hSyncObject, releaseCount, pPreviousCount ) != 0 );
}

//-----------------------------------------------------------------------------
//
//-----------------------------------------------------------------------------

CThreadFullMutex::CThreadFullMutex( bool bEstablishInitialOwnership, const char *pszName )
{
   m_hSyncObject = CreateMutex( nullptr, bEstablishInitialOwnership, pszName );

   AssertMsg( m_hSyncObject, "Failed to create mutex: %s",
	   std::system_category().message(::GetLastError()).c_str() );
}

//---------------------------------------------------------

bool CThreadFullMutex::Release()
{
#ifdef THRDTOOL_DEBUG
   AssertUseable();
#endif
   return ( ReleaseMutex( m_hSyncObject ) != 0 );
}

#endif

#ifdef _WIN32

// dimhotepus: TlsGetValue2 and TlsGetValue have same signatures,
// so use TlsGetValue as TlsGetValue2 is from Windows 11 24H2 SDK not installed for some users.
using TlsGetValue2Function = decltype(&TlsGetValue);

static const s1::ScopedDll scopedKernel32Dll{ "kernel32.dll", LOAD_LIBRARY_SEARCH_SYSTEM32 };
// dimhotepus: TlsGetValue2 doesn't set GetLastError (involves thread local storage) so is faster.
auto [tlsGetValue2, tlsRc] = scopedKernel32Dll.GetFunction<TlsGetValue2Function>("TlsGetValue2");
static const TlsGetValue2Function tlsGetValueFunction = !tlsRc && tlsGetValue2 ? tlsGetValue2 : &TlsGetValue;

#endif

//-----------------------------------------------------------------------------
//
//-----------------------------------------------------------------------------

CThreadLocalBase::CThreadLocalBase()
{
#ifdef _WIN32
	m_index = TlsAlloc();
	AssertMsg( m_index != TLS_OUT_OF_INDEXES, "Bad thread local" );
	if ( m_index == TLS_OUT_OF_INDEXES )
		Error( "Out of thread local storage: %s\n",
			std::system_category().message(::GetLastError()).c_str() );
#elif defined(POSIX)
	if ( pthread_key_create( &m_index, NULL ) != 0 )
		Error( "Out of thread local storage!\n" );
#endif
}

//---------------------------------------------------------

CThreadLocalBase::~CThreadLocalBase()
{
#ifdef _WIN32
	if ( m_index != TLS_OUT_OF_INDEXES )
		TlsFree( m_index );
	m_index = TLS_OUT_OF_INDEXES;
#elif defined(POSIX)
	pthread_key_delete( m_index );
#endif
}

//---------------------------------------------------------

void * CThreadLocalBase::Get() const
{
#ifdef _WIN32
	// dimhotepus: Speedup access to thread local storage on Windows 11 24H2+.
	if ( m_index != TLS_OUT_OF_INDEXES )
		return tlsGetValueFunction( m_index );
	AssertMsg( 0, "Bad thread local" );
	return nullptr;
#elif defined(POSIX)
	void *value = pthread_getspecific( m_index );
	return value;
#endif
}

//---------------------------------------------------------

void CThreadLocalBase::Set( void *value )
{
#ifdef _WIN32
	if ( m_index != TLS_OUT_OF_INDEXES )
		TlsSetValue( m_index, value );
	else
		AssertMsg( 0, "Bad thread local" );
#elif defined(POSIX)
	if ( pthread_setspecific( m_index, value ) != 0 )
		AssertMsg( 0, "Bad thread local" );
#endif
}

//-----------------------------------------------------------------------------


//-----------------------------------------------------------------------------

#ifdef _WIN32
#ifdef _X360
#define S1_TO_INTERLOCK_PARAM(p)		((long *)p)
#define S1_TO_INTERLOCK_PTR_PARAM(p)	((void **)p)
#else
#define S1_TO_INTERLOCK_PARAM(p)		(p)
#define S1_TO_INTERLOCK_PTR_PARAM(p)	(p)
#endif

#ifndef USE_INTRINSIC_INTERLOCKED
long ThreadInterlockedIncrement( long volatile *pDest )
{
	Assert( (size_t)pDest % 4 == 0 );
	return InterlockedIncrement( S1_TO_INTERLOCK_PARAM(pDest) );
}

long ThreadInterlockedDecrement( long volatile *pDest )
{
	Assert( (size_t)pDest % 4 == 0 );
	return InterlockedDecrement( S1_TO_INTERLOCK_PARAM(pDest) );
}

long ThreadInterlockedExchange( long volatile *pDest, long value )
{
	Assert( (size_t)pDest % 4 == 0 );
	return InterlockedExchange( S1_TO_INTERLOCK_PARAM(pDest), value );
}

long ThreadInterlockedExchangeAdd( long volatile *pDest, long value )
{
	Assert( (size_t)pDest % 4 == 0 );
	return InterlockedExchangeAdd( S1_TO_INTERLOCK_PARAM(pDest), value );
}

long ThreadInterlockedCompareExchange( long volatile *pDest, long value, long comperand )
{
	Assert( (size_t)pDest % 4 == 0 );
	return InterlockedCompareExchange( S1_TO_INTERLOCK_PARAM(pDest), value, comperand );
}

bool ThreadInterlockedAssignIf( long volatile *pDest, long value, long comperand )
{
	Assert( (size_t)pDest % 4 == 0 );

#if !(defined(_WIN64) || defined (_X360))
	__asm 
	{
		mov	eax,comperand
		mov	ecx,pDest
		mov edx,value
		lock cmpxchg [ecx],edx 
		mov eax,0
		setz al
	}
#else
	return ( InterlockedCompareExchange( S1_TO_INTERLOCK_PARAM(pDest), value, comperand ) == comperand );
#endif
}

#endif

#if !defined( USE_INTRINSIC_INTERLOCKED ) || defined( _WIN64 )
void *ThreadInterlockedExchangePointer( void * volatile *pDest, void *value )
{
	Assert( (size_t)pDest % 4 == 0 );
	return InterlockedExchangePointer( S1_TO_INTERLOCK_PARAM(pDest), value );
}

void *ThreadInterlockedCompareExchangePointer( void * volatile *pDest, void *value, void *comperand )
{
	Assert( (size_t)pDest % 4 == 0 );
	return InterlockedCompareExchangePointer( S1_TO_INTERLOCK_PTR_PARAM(pDest), value, comperand );
}

bool ThreadInterlockedAssignPointerIf( void * volatile *pDest, void *value, void *comperand )
{
	Assert( (size_t)pDest % 4 == 0 );
#if !(defined(_WIN64) || defined (_X360))
	__asm 
	{
		mov	eax,comperand
		mov	ecx,pDest
		mov edx,value
		lock cmpxchg [ecx],edx 
		mov eax,0
		setz al
	}
#else
	return ( InterlockedCompareExchangePointer( S1_TO_INTERLOCK_PTR_PARAM(pDest), value, comperand ) == comperand );
#endif
}
#endif

int64 ThreadInterlockedCompareExchange64( int64 volatile *pDest, int64 value, int64 comperand )
{
	Assert( (size_t)pDest % 8 == 0 );

#if defined(_WIN32)
	// Both x86 and x86-64.
	return InterlockedCompareExchange64( pDest, value, comperand );
#else
	__asm 
	{
		lea esi,comperand;
		lea edi,value;

		mov eax,[esi];
		mov edx,4[esi];
		mov ebx,[edi];
		mov ecx,4[edi];
		mov esi,pDest;
		lock cmpxchg8b [esi];			
	}
#endif
}

bool ThreadInterlockedAssignIf64(volatile int64 *pDest, int64 value, int64 comperand ) 
{
	Assert( (size_t)pDest % 8 == 0 );

	return ( ThreadInterlockedCompareExchange64( pDest, value, comperand ) == comperand ); 
}

#if defined( PLATFORM_64BITS )

bool ThreadInterlockedAssignIf128( volatile int128 *pDest, const int128 &value, const int128 &comperand )
{
	Assert( ( (size_t)pDest % 16 ) == 0 );

	volatile auto *pDest64 = ( volatile int64 * )pDest;
	auto *pValue64 = ( int64 * )&value;
	auto *pComperand64 = ( int64 * )&comperand;

	// Description:
	//  The CMPXCHG16B instruction compares the 128-bit value in the RDX:RAX and RCX:RBX registers
	//  with a 128-bit memory location. If the values are equal, the zero flag (ZF) is set,
	//  and the RCX:RBX value is copied to the memory location.
	//  Otherwise, the ZF flag is cleared, and the memory value is copied to RDX:RAX.

	// _InterlockedCompareExchange128: https://docs.microsoft.com/en-us/cpp/intrinsics/interlockedcompareexchange128
	return _InterlockedCompareExchange128( pDest64, pValue64[1], pValue64[0], pComperand64 ) == 1;
}

#endif // PLATFORM_64BITS

int64 ThreadInterlockedIncrement64( int64 volatile *pDest )
{
	Assert( (size_t)pDest % 8 == 0 );

	int64 Old;

	do 
	{
		Old = *pDest;
	} while (ThreadInterlockedCompareExchange64(pDest, Old + 1, Old) != Old);

	return Old + 1;
}

int64 ThreadInterlockedDecrement64( int64 volatile *pDest )
{
	Assert( (size_t)pDest % 8 == 0 );
	int64 Old;

	do 
	{
		Old = *pDest;
	} while (ThreadInterlockedCompareExchange64(pDest, Old - 1, Old) != Old);

	return Old - 1;
}

int64 ThreadInterlockedExchange64( int64 volatile *pDest, int64 value )
{
	Assert( (size_t)pDest % 8 == 0 );
	int64 Old;

	do 
	{
		Old = *pDest;
	} while (ThreadInterlockedCompareExchange64(pDest, value, Old) != Old);

	return Old;
}

int64 ThreadInterlockedExchangeAdd64( int64 volatile *pDest, int64 value )
{
	Assert( (size_t)pDest % 8 == 0 );
	int64 Old;

	do 
	{
		Old = *pDest;
	} while (ThreadInterlockedCompareExchange64(pDest, Old + value, Old) != Old);

	return Old;
}

#elif defined(GNUC)


long ThreadInterlockedIncrement( long volatile *pDest )
{
	return __sync_fetch_and_add( pDest, 1 ) + 1;
}

long ThreadInterlockedDecrement( long volatile *pDest )
{
	return __sync_fetch_and_sub( pDest, 1 ) - 1;
}

long ThreadInterlockedExchange( long volatile *pDest, long value )
{
	// dimhotepus: __sync_lock_test_and_set is acquire-only barrier. Windows Interlocked* are full barriers.
	return __atomic_exchange_n( pDest, value, __ATOMIC_SEQ_CST );
}

long ThreadInterlockedExchangeAdd( long volatile *pDest, long value )
{
	return  __sync_fetch_and_add( pDest, value );
}

long ThreadInterlockedCompareExchange( long volatile *pDest, long value, long comperand )
{
	return  __sync_val_compare_and_swap( pDest, comperand, value );
}

bool ThreadInterlockedAssignIf( long volatile *pDest, long value, long comperand )
{
	return __sync_bool_compare_and_swap( pDest, comperand, value );
}

void *ThreadInterlockedExchangePointer( void * volatile *pDest, void *value )
{
	// dimhotepus: __sync_lock_test_and_set is acquire-only barrier. Windows Interlocked* are full barriers.
	return __atomic_exchange_n( pDest, value, __ATOMIC_SEQ_CST );
}

void *ThreadInterlockedCompareExchangePointer( void *volatile *pDest, void *value, void *comperand )
{	
	return  __sync_val_compare_and_swap( pDest, comperand, value );
}

bool ThreadInterlockedAssignPointerIf( void * volatile *pDest, void *value, void *comperand )
{
	return  __sync_bool_compare_and_swap( pDest, comperand, value );
}

int64 ThreadInterlockedCompareExchange64( int64 volatile *pDest, int64 value, int64 comperand )
{
	// dimhotepus: The OSX branch returned the *new* value on success and a
	// stale pre-read on failure (callers compare the result with comperand,
	// so a successful CAS looked failed and vice versa), and used the
	// deprecated OSAtomic API.  The builtin is correct everywhere.
	return __sync_val_compare_and_swap( pDest, comperand, value  );
}

bool ThreadInterlockedAssignIf64( int64 volatile * pDest, int64 value, int64 comperand ) 
{
	return __sync_bool_compare_and_swap( pDest, comperand, value );
}

int64 ThreadInterlockedExchange64( int64 volatile *pDest, int64 value )
{
	Assert( (size_t)pDest % 8 == 0 );
	// dimhotepus: Single atomic exchange instead of a CAS retry loop with a
	// plain (racy, TSan-reported) read of *pDest.
	return __atomic_exchange_n( pDest, value, __ATOMIC_SEQ_CST );
}


// dimhotepus: Declared in header, but were missing for GNUC -> link errors for any user
// (and for 64-bit ThreadInterlockedIncrement(__int64*) wrappers).
int64 ThreadInterlockedIncrement64( int64 volatile *pDest )
{
	Assert( (size_t)pDest % 8 == 0 );
	return __atomic_add_fetch( pDest, 1, __ATOMIC_SEQ_CST );
}

int64 ThreadInterlockedDecrement64( int64 volatile *pDest )
{
	Assert( (size_t)pDest % 8 == 0 );
	return __atomic_sub_fetch( pDest, 1, __ATOMIC_SEQ_CST );
}

int64 ThreadInterlockedExchangeAdd64( int64 volatile *pDest, int64 value )
{
	Assert( (size_t)pDest % 8 == 0 );
	// Returns old value, same as Windows version above.
	return __atomic_fetch_add( pDest, value, __ATOMIC_SEQ_CST );
}

#if defined( PLATFORM_64BITS )
bool ThreadInterlockedAssignIf128( volatile int128 *pDest, const int128 &value, const int128 &comperand )
{
	Assert( ( (size_t)pDest % 16 ) == 0 );
#if defined( __GCC_HAVE_SYNC_COMPARE_AND_SWAP_16 )
	return __sync_bool_compare_and_swap( pDest, comperand, value );
#else
	// No native cmpxchg16b (build without -mcx16) and we do not want to require libatomic.
	// Serialize through spinlock: atomic only against other callers of this function.
	// dimhotepus: Read / write the two 64-bit halves with atomic accesses.  CTSQueue
	// and CTSList read head / tail halves with lock-free atomic loads while this
	// writes, so the old plain *pDest read / write was a data race (UB, TSan
	// report on every x86-64 build without -mcx16 and on RISC-V).
	using Half = uint64 __attribute__(( may_alias ));
	auto *halves = reinterpret_cast< volatile Half * >( pDest );
	Half expected[2], desired[2];
	static_assert( sizeof( expected ) == sizeof( int128 ) );
	memcpy( expected, &comperand, sizeof( expected ) );
	memcpy( desired, &value, sizeof( desired ) );

	static std::atomic_flag s_lock = ATOMIC_FLAG_INIT;
	while ( s_lock.test_and_set( std::memory_order_acquire ) )
		ThreadPause();
	const bool bSuccess =
		__atomic_load_n( &halves[0], __ATOMIC_ACQUIRE ) == expected[0] &&
		__atomic_load_n( &halves[1], __ATOMIC_ACQUIRE ) == expected[1];
	if ( bSuccess )
	{
		__atomic_store_n( &halves[0], desired[0], __ATOMIC_RELEASE );
		__atomic_store_n( &halves[1], desired[1], __ATOMIC_RELEASE );
	}
	s_lock.clear( std::memory_order_release );
	return bSuccess;
#endif
}
#endif

#else
// This will perform horribly,
#error "Falling back to mutexed interlocked operations, you really don't have intrinsics you can use?"
CThreadMutex g_InterlockedMutex;

long ThreadInterlockedIncrement( long volatile *pDest )
{
	AUTO_LOCK( g_InterlockedMutex );
	return ++(*pDest);
}

long ThreadInterlockedDecrement( long volatile *pDest )
{
	AUTO_LOCK( g_InterlockedMutex );
	return --(*pDest);
}

long ThreadInterlockedExchange( long volatile *pDest, long value )
{
	AUTO_LOCK( g_InterlockedMutex );
	long retVal = *pDest;
	*pDest = value;
	return retVal;
}

void *ThreadInterlockedExchangePointer( void * volatile *pDest, void *value )
{
	AUTO_LOCK( g_InterlockedMutex );
	void *retVal = *pDest;
	*pDest = value;
	return retVal;
}

long ThreadInterlockedExchangeAdd( long volatile *pDest, long value )
{
	AUTO_LOCK( g_InterlockedMutex );
	long retVal = *pDest;
	*pDest += value;
	return retVal;
}

long ThreadInterlockedCompareExchange( long volatile *pDest, long value, long comperand )
{
	AUTO_LOCK( g_InterlockedMutex );
	long retVal = *pDest;
	if ( *pDest == comperand )
		*pDest = value;
	return retVal;
}

void *ThreadInterlockedCompareExchangePointer( void * volatile *pDest, void *value, void *comperand )
{
	AUTO_LOCK( g_InterlockedMutex );
	void *retVal = *pDest;
	if ( *pDest == comperand )
		*pDest = value;
	return retVal;
}


int64 ThreadInterlockedCompareExchange64( int64 volatile *pDest, int64 value, int64 comperand )
{
	Assert( (size_t)pDest % 8 == 0 );
	AUTO_LOCK( g_InterlockedMutex );
	int64 retVal = *pDest;
	if ( *pDest == comperand )
		*pDest = value;
	return retVal;
}

int64 ThreadInterlockedExchange64( int64 volatile *pDest, int64 value )
{
	Assert( (size_t)pDest % 8 == 0 );
	int64 Old;

	do 
	{
		Old = *pDest;
	} while (ThreadInterlockedCompareExchange64(pDest, value, Old) != Old);

	return Old;
}

bool ThreadInterlockedAssignIf64(volatile int64 *pDest, int64 value, int64 comperand ) 
{
	Assert( (size_t)pDest % 8 == 0 );
	return ( ThreadInterlockedCompareExchange64( pDest, value, comperand ) == comperand ); 
}

bool ThreadInterlockedAssignIf( long volatile *pDest, long value, long comperand )
{
	Assert( (size_t)pDest % 4 == 0 );
	return ( ThreadInterlockedCompareExchange( pDest, value, comperand ) == comperand ); 
}

#endif

//-----------------------------------------------------------------------------

#if defined(_WIN32) && defined(THREAD_PROFILER)
void ThreadNotifySyncNoop(void *p) {}

#define S1_MAP_THREAD_PROFILER_CALL( from, to ) \
	void from(void *p) \
	{ \
		static CDynamicFunction<void (*)(void *)> dynFunc( "libittnotify.dll", #to, ThreadNotifySyncNoop ); \
		(*dynFunc)(p); \
	}

S1_MAP_THREAD_PROFILER_CALL( ThreadNotifySyncPrepare, __itt_notify_sync_prepare );
S1_MAP_THREAD_PROFILER_CALL( ThreadNotifySyncCancel, __itt_notify_sync_cancel );
S1_MAP_THREAD_PROFILER_CALL( ThreadNotifySyncAcquired, __itt_notify_sync_acquired );
S1_MAP_THREAD_PROFILER_CALL( ThreadNotifySyncReleasing, __itt_notify_sync_releasing );

#endif

//-----------------------------------------------------------------------------
//
// CThreadMutex
//
//-----------------------------------------------------------------------------

#ifndef POSIX
CThreadMutex::CThreadMutex() : CThreadMutex{4000}
{
}

// dimhotepus: Ctor with spin count.
CThreadMutex::CThreadMutex(unsigned int spinCount)
{
#ifdef THREAD_MUTEX_TRACING_ENABLED
	BitwiseClear( m_CriticalSection );
#endif
	static_assert(sizeof(m_CriticalSection) == sizeof(CRITICAL_SECTION));
	// This function always succeeds and returns a nonzero value on XP+.
	// See https://docs.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-initializecriticalsectionandspincount
	(void)InitializeCriticalSectionAndSpinCount((CRITICAL_SECTION *)&m_CriticalSection, spinCount);
#ifdef THREAD_MUTEX_TRACING_SUPPORTED
	// These need to be initialized unconditionally in case mixing release & debug object modules
	// Lock and unlock may be emitted as COMDATs, in which case may get spurious output
	m_currentOwnerID = m_lockCount = 0;
	m_bTrace = false;
#endif
}

CThreadMutex::~CThreadMutex()
{
	DeleteCriticalSection((CRITICAL_SECTION *)&m_CriticalSection);
}
#endif // !POSIX

bool CThreadMutex::TryLock()
{
#if defined( _WIN32 )
#ifdef THREAD_MUTEX_TRACING_ENABLED
	ThreadId_t thisThreadID = ThreadGetCurrentId();
	if ( m_bTrace && m_currentOwnerID && ( m_currentOwnerID != thisThreadID ) )
		Msg( "Thread %lu about to try-wait for lock %p owned by %lu\n", ThreadGetCurrentId(), (CRITICAL_SECTION *)&m_CriticalSection, m_currentOwnerID );
#endif

	// dimhotepus: Use TryEnterCriticalSection directly instead of dynamic linking.
	if ( TryEnterCriticalSection( (CRITICAL_SECTION *)&m_CriticalSection ) != FALSE )
	{
#ifdef THREAD_MUTEX_TRACING_ENABLED
		if (m_lockCount == 0)
		{
			// we now own it for the first time.  Set owner information
			m_currentOwnerID = thisThreadID;
			if ( m_bTrace )
				Msg( "Thread %lu now owns lock 0x%p\n", m_currentOwnerID, (CRITICAL_SECTION *)&m_CriticalSection );
		}
		m_lockCount++;
#endif
		return true;
	}

	return false;
#elif defined( POSIX )
	return pthread_mutex_trylock( &m_Mutex ) == 0;
#else
#error "Implement me!"
	return true;
#endif
}

//-----------------------------------------------------------------------------
//
// CThreadFastMutex
//
//-----------------------------------------------------------------------------

enum {
  THREAD_SPIN = (8*1024)
};

void CThreadFastMutex::Lock( const ThreadId_t threadId, unsigned nSpinSleepTime ) 
{
	int i;
	if ( nSpinSleepTime != TT_INFINITE )
	{
		for ( i = THREAD_SPIN; i != 0; --i )
		{
			if ( TryLock( threadId ) )
			{
				return;
			}
			ThreadPause();
		}

		for ( i = THREAD_SPIN; i != 0; --i )
		{
			if ( TryLock( threadId ) )
			{
				return;
			}
			ThreadPause();
			if ( i % 1024 == 0 )
			{
				ThreadSleep( 0 );
			}
		}

#ifdef _WIN32
		if ( !nSpinSleepTime && GetThreadPriority( GetCurrentThread() ) > THREAD_PRIORITY_NORMAL )
		{
			nSpinSleepTime = 1;
		} 
		else
#endif

		if ( nSpinSleepTime )
		{
			for ( i = THREAD_SPIN; i != 0; --i )
			{
				if ( TryLock( threadId ) )
				{
					return;
				}

				ThreadPause();
				ThreadSleep( 0 );
			}

		}

		for ( ;; ) // coded as for instead of while to make easy to breakpoint success
		{
			if ( TryLock( threadId ) )
			{
				return;
			}

			ThreadPause();
			ThreadSleep( nSpinSleepTime );
		}
	}
	else
	{
		for ( ;; ) // coded as for instead of while to make easy to breakpoint success
		{
			if ( TryLock( threadId ) )
			{
				return;
			}

			ThreadPause();
		}
	}
}

//-----------------------------------------------------------------------------
//
// CThreadRWLock
//
//-----------------------------------------------------------------------------

void CThreadRWLock::WaitForRead()
{
	m_nPendingReaders++;

	do
	{
		m_mutex.Unlock();
		m_CanRead.Wait();
		m_mutex.Lock();
	}
	while (m_nWriters);

	m_nPendingReaders--;
}


void CThreadRWLock::LockForWrite()
{
	bool bWait;

	{
		AUTO_LOCK(m_mutex);

		bWait = m_nWriters != 0 || m_nActiveReaders != 0;

		++m_nWriters;
		m_CanRead.Reset();
	}

	if ( bWait )
	{
		m_CanWrite.Wait();
	}
}

void CThreadRWLock::UnlockWrite()
{
	AUTO_LOCK(m_mutex);
	if ( --m_nWriters == 0)
	{
		if ( m_nPendingReaders )
		{
			m_CanRead.Set();
		}
	}
	else
	{
		m_CanWrite.Set();
	}
}

//-----------------------------------------------------------------------------
//
// CThreadSpinRWLock
//
//-----------------------------------------------------------------------------

void CThreadSpinRWLock::SpinLockForWrite( const ThreadId_t threadId )
{
	for ( int i = 1000; i != 0; --i )
	{
		if ( TryLockForWrite( threadId ) )
		{
			return;
		}
		ThreadPause();
	}

	for ( int i = 20000; i != 0; --i )
	{
		if ( TryLockForWrite( threadId ) )
		{
			return;
		}

		ThreadPause();
		ThreadSleep( 0 );
	}

	for ( ;; ) // coded as for instead of while to make easy to breakpoint success
	{
		if ( TryLockForWrite( threadId ) )
		{
			return;
		}

		ThreadPause();
		ThreadSleep( 1 );
	}
}

void CThreadSpinRWLock::LockForRead()
{
	for ( int i = 1000; i != 0; --i )
	{
		if ( TryLockForRead() )
		{
			return;
		}
		ThreadPause();
	}

	for ( int i = 20000; i != 0; --i )
	{
		if ( TryLockForRead() )
		{
			return;
		}

		ThreadPause();
		ThreadSleep( 0 );
	}

	for ( ;; ) // coded as for instead of while to make easy to breakpoint success
	{
		if ( TryLockForRead() )
		{
			return;
		}

		ThreadPause();
		ThreadSleep( 1 );
	}
}

void CThreadSpinRWLock::UnlockRead()
{
	const auto lockInfo = m_lockInfo.load();
	Assert( lockInfo.m_nReaders > 0 && lockInfo.m_writerId == 0 );

	LockInfo_t oldValue{0UL, lockInfo.m_nReaders};
	LockInfo_t newValue{0UL, oldValue.m_nReaders - 1};
	
	if( AssignIf( newValue, oldValue ) )
		return;
	ThreadPause();
	oldValue.m_nReaders = m_lockInfo.load().m_nReaders;
	newValue.m_nReaders = oldValue.m_nReaders - 1;

	for ( int i = 500; i != 0; --i )
	{
		if( AssignIf( newValue, oldValue ) )
			return;
		ThreadPause();
		oldValue.m_nReaders = m_lockInfo.load().m_nReaders;
		newValue.m_nReaders = oldValue.m_nReaders - 1;
	}

	for ( int i = 20000; i != 0; --i )
	{
		if( AssignIf( newValue, oldValue ) )
			return;
		ThreadPause();
		ThreadSleep( 0 );
		oldValue.m_nReaders = m_lockInfo.load().m_nReaders;
		newValue.m_nReaders = oldValue.m_nReaders - 1;
	}

	for ( ;; ) // coded as for instead of while to make easy to breakpoint success
	{
		if( AssignIf( newValue, oldValue ) )
			return;
		ThreadPause();
		ThreadSleep( 1 );
		oldValue.m_nReaders = m_lockInfo.load().m_nReaders;
		newValue.m_nReaders = oldValue.m_nReaders - 1;
	}
}

void CThreadSpinRWLock::UnlockWrite()
{
	const auto lockInfo = m_lockInfo.load();

	Assert( lockInfo.m_writerId == ThreadIdToLockOwnerId( ThreadGetCurrentId() ) );
	Assert( lockInfo.m_nReaders == 0 );

	m_lockInfo.exchange(LockInfo_t{0, 0});
	--m_nWriters;
}



//-----------------------------------------------------------------------------
//
// CThread
//
//-----------------------------------------------------------------------------

static thread_local CThread *g_pCurThread;

//---------------------------------------------------------

CThread::CThread()
:	
#ifdef _WIN32
	m_hThread( nullptr ),
#endif
	m_threadId( 0 ),
	m_result( 0 ),
	m_pStackBase{ nullptr },
	m_flags( 0 )
{
	m_szName[0] = '\0';
}

//---------------------------------------------------------

CThread::~CThread()
{
#ifdef _WIN32
	if (m_hThread)
#elif defined(POSIX)
	if ( m_bJoinable )
#endif
	{
		if ( IsAlive() )
		{
			Msg( "Illegal termination of worker thread! Threads must negotiate an end to the thread before the CThread object is destroyed.\n" ); 
#ifdef _WIN32

			if ( DoNewAssertDialog( __FILE__, __LINE__,
				"Illegal termination of worker thread! Threads must negotiate an end to the thread before the CThread object is destroyed.\n" ) )
			{
				// dimhotepus: If user want to break debugger then do it.
				DebuggerBreakIfDebugging();
			}
#endif
			if ( GetCurrentCThread() == this )
			{
				Stop(); // BUGBUG: Alfred - this doesn't make sense, this destructor fires from the hosting thread not the thread itself!!
			}
		}

#ifdef _WIN32
		// Now that the worker thread has exited (which we know because we presumably waited
		// on the thread handle for it to exit) we can finally close the thread handle. We
		// cannot do this any earlier, and certainly not in CThread::ThreadProc().
		CloseHandle( m_hThread );
#elif defined(POSIX)
		// dimhotepus: Reclaim pthread resources, thread object is going away. Was leaked.
		if ( IsAlive() )
			ThreadDetach( (ThreadHandle_t)m_threadId );
		else
			ThreadJoin( (ThreadHandle_t)m_threadId );
		m_bJoinable = false;
		m_threadId = 0;
#endif
	}
}


//---------------------------------------------------------

const char *CThread::GetName()
{
	AUTO_LOCK( m_Lock );
	if ( !m_szName[0] )
	{
#ifdef _WIN32
		_snprintf( m_szName, std::size(m_szName) - 1, "Thread(%p/%p)", this, m_hThread );
#elif defined(POSIX)
		_snprintf( m_szName, std::size(m_szName) - 1, "Thread(%p/0x%p)", this, reinterpret_cast<void*>((uintp)m_threadId) );
#endif
		m_szName[std::size(m_szName) - 1] = '\0';
	}
	return m_szName;
}

//---------------------------------------------------------

void CThread::SetName(const char *pszName)
{
	AUTO_LOCK( m_Lock );
	strncpy( m_szName, pszName, std::size(m_szName) );
	m_szName[std::size(m_szName) - 1] = '\0';
}

//---------------------------------------------------------

bool CThread::Start( unsigned nBytesStack )
{
	AUTO_LOCK( m_Lock );

	if ( IsAlive() )
	{
		AssertMsg( 0, "Tried to create a thread that has already been created!" );
		return false;
	}

#ifdef POSIX
	// dimhotepus: Reclaim previous run of this object if nobody joined it.
	if ( m_bJoinable )
	{
		ThreadJoin( (ThreadHandle_t)m_threadId );
		m_bJoinable = false;
		m_threadId = 0;
	}
#endif

	bool  bInitSuccess = false;
	CThreadEvent createComplete;
	ThreadInit_t init = { this, &createComplete, &bInitSuccess, GetThreadProc() };

#ifdef _WIN32
	HANDLE       hThread;
	m_hThread = hThread = (HANDLE)VCRHook_CreateThread( nullptr,
														nBytesStack,
														reinterpret_cast<void*>(GetThreadProc()),
														new ThreadInit_t(init),
														CREATE_SUSPENDED,
														&m_threadId );
	if ( !hThread )
	{
		AssertMsg( 0, "Failed to create thread: %s",
			std::system_category().message(::GetLastError()).c_str() );
		return false;
	}
	Plat_ApplyHardwareDataBreakpointsToNewThread( m_threadId );
	ResumeThread( hThread );

#elif defined(POSIX)
	m_bRunning.store( true, std::memory_order_release );

	pthread_attr_t attr;
	pthread_attr_init( &attr );
	// From https://man7.org/linux/man-pages/man3/pthread_attr_setstacksize.3.html
	//  A thread's stack size is fixed at the time of thread creation. Only the main thread can dynamically grow its stack.
	pthread_attr_setstacksize( &attr, MAX( nBytesStack, 1024u*1024 ) );
	auto *pInit = new ThreadInit_t( init );
	// dimhotepus: Use trampoline instead of casting unsigned(*)(void*) to void*(*)(void*) (UB).
	const int createResult = pthread_create( &m_threadId, &attr, &CThread::PosixThreadMain, pInit );
	pthread_attr_destroy( &attr );
	if ( createResult != 0 )
	{
		delete pInit;
		m_bRunning.store( false, std::memory_order_release );
		m_threadId = 0;
		AssertMsg( false, "Failed to create thread: %s",
			std::system_category().message(createResult).c_str() );
		return false;
	}
	m_bJoinable = true;
	// dimhotepus: Cast to ThreadId_t.
	Plat_ApplyHardwareDataBreakpointsToNewThread( (ThreadId_t)m_threadId );
	// dimhotepus: Do not write bInitSuccess here: it raced with the new thread which stores real Init() result.
#endif

	// dimhotepus: Always set thread name.
	ThreadSetDebugName( m_threadId, m_szName );

	if ( !WaitForCreateComplete( &createComplete ) )
	{
		Msg( "Thread failed to initialize\n" );
#ifdef _WIN32
		CloseHandle( m_hThread );
		m_hThread = nullptr;
		m_threadId = 0;
#elif defined(POSIX)
		// dimhotepus: Detach so pthread resources are reclaimed.
		ThreadDetach( (ThreadHandle_t)m_threadId );
		m_bJoinable = false;
		m_threadId = 0;
		m_bRunning.store( false, std::memory_order_release );
#endif
		return false;
	}

	if ( !bInitSuccess )
	{
		Msg( "Thread failed to initialize\n" );
#ifdef _WIN32
		CloseHandle( m_hThread );
		m_hThread = nullptr;
		m_threadId = 0;
#elif defined(POSIX)
		// dimhotepus: Detach so pthread resources are reclaimed.
		ThreadDetach( (ThreadHandle_t)m_threadId );
		m_bJoinable = false;
		m_threadId = 0;
		m_bRunning.store( false, std::memory_order_release );
#endif
		return false;
	}

#ifdef _WIN32
	if ( !m_hThread )
	{
		Msg( "Thread exited immediately\n" );
	}
#endif

#ifdef _WIN32
	return !!m_hThread;
#elif defined(POSIX)
	return !!m_threadId;
#endif
}

//---------------------------------------------------------
//
// Return true if the thread exists. false otherwise
//

bool CThread::IsAlive() const
{
#ifdef _WIN32
	DWORD dwExitCode;

	return ( m_hThread &&
		GetExitCodeThread( m_hThread, &dwExitCode ) &&
		dwExitCode == STILL_ACTIVE );
#elif defined(POSIX)
	// dimhotepus: Was m_threadId, which Cleanup zeroed.
	return m_bRunning.load( std::memory_order_acquire );
#endif
}

//---------------------------------------------------------

bool CThread::Join( unsigned timeout )
{
#ifdef _WIN32
	if ( m_hThread )
#elif defined(POSIX)
	// dimhotepus: Was m_threadId, which thread zeroed on exit, so finished threads were never pthread_join-ed (leak).
	if ( m_bJoinable )
#endif
	{
		AssertMsg(GetCurrentCThread() != this, _T("Thread cannot be joined with self"));

#ifdef _WIN32
		// dimhotepus: Respect timeout (was ignored).
		return ThreadJoin( (ThreadHandle_t)m_hThread, timeout );
#elif defined(POSIX)
		if ( !ThreadJoin( (ThreadHandle_t)m_threadId, timeout ) )
			return false;
		m_bJoinable = false;
		m_threadId = 0;
		return true;
#endif
	}
	return true;
}

//---------------------------------------------------------

#ifdef _WIN32

HANDLE CThread::GetThreadHandle()
{
	return m_hThread;
}

#endif

#if defined( _WIN32 ) || defined( LINUX )

//---------------------------------------------------------

ThreadId_t CThread::GetThreadId()
{
	return m_threadId;
}

#endif

//---------------------------------------------------------

int CThread::GetResult() const
{
	return m_result;
}

//---------------------------------------------------------
//
// Forcibly, abnormally, but relatively cleanly stop the thread
//

void CThread::Stop(int exitCode)
{
	if ( !IsAlive() )
		return;

	if ( GetCurrentCThread() == this )
	{
		m_result = exitCode;
		if ( !( m_flags & SUPPORT_STOP_PROTOCOL ) )
		{
			OnExit();
			g_pCurThread = nullptr;

#ifdef _WIN32
			CloseHandle( m_hThread );
			m_hThread = nullptr;
#endif
			Cleanup();
		}
		throw exitCode;
	}
	else
		AssertMsg( 0, "Only thread can stop self: Use a higher-level protocol");
}

//---------------------------------------------------------

int CThread::GetPriority() const
{
#ifdef _WIN32
	return GetThreadPriority(m_hThread);
#elif defined(POSIX)
	// dimhotepus: Same path as ThreadGetPriority (nice on Linux).
	return ThreadGetPriority( (ThreadHandle_t)m_threadId );
#endif
}

//---------------------------------------------------------

bool CThread::SetPriority(int priority)
{
#ifdef _WIN32
	return ThreadSetPriority( (ThreadHandle_t)m_hThread, priority );
#else
	return ThreadSetPriority( (ThreadHandle_t)m_threadId, priority );
#endif
}


//---------------------------------------------------------

void CThread::SuspendCooperative()
{
#ifdef POSIX
	// dimhotepus: ThreadId_t (OS tid) is not comparable with pthread_t.
	if ( pthread_equal( pthread_self(), m_threadId ) )
#else
	if ( ThreadGetCurrentId() == m_threadId )
#endif
	{
		// dimhotepus: Fix resume suspend count assert.
		// dimhotepus: Must follow sync protocol and set suspend count first.
		m_nSuspendCount = 1;
		m_SuspendEventSignal.Set();
		m_SuspendEvent.Wait();
		m_nSuspendCount = 0;
	}
	else
	{
		AssertMsg( false, "Suspend not called from worker thread, this would be a bug" );
	}
}

//---------------------------------------------------------

void CThread::ResumeCooperative()
{
	[[maybe_unused]] const int suspendCount = m_nSuspendCount;
	AssertMsg( suspendCount == 1, "Suspend event count %d should be 1", suspendCount );
	m_SuspendEvent.Set();
}


void CThread::BWaitForThreadSuspendCooperative()
{
	m_SuspendEventSignal.Wait();
}


#ifndef LINUX
//---------------------------------------------------------

unsigned int CThread::Suspend()
{
#ifdef _WIN32
  return SuspendThread(m_hThread) != static_cast<DWORD>(-1); //-V720
#elif defined(OSX)
	int susCount = m_nSuspendCount++;
	while ( thread_suspend( pthread_mach_thread_np(m_threadId) ) != KERN_SUCCESS )
	{
	};
	return ( susCount) != 0;
#elif defined(PLATFORM_FREEBSD)
	// dimhotepus: FreeBSD (was #error).
	const int susCount = m_nSuspendCount++;
	pthread_suspend_np( m_threadId );
	return susCount != 0;
#else
	// dimhotepus: No way to suspend another thread here (was #error).
	AssertMsg( false, "CThread::Suspend is unsupported on this platform" );
	return 0;
#endif
}

//---------------------------------------------------------

unsigned int CThread::Resume()
{
#ifdef _WIN32
	return ( ResumeThread(m_hThread) != 0 );
#elif defined(OSX)
	// dimhotepus: Resume must decrement suspend count (was incremented).
	int susCount = m_nSuspendCount--;
	while ( thread_resume( pthread_mach_thread_np(m_threadId) )  != KERN_SUCCESS )
	{
	};	
	return ( susCount - 1) != 0;
#elif defined(PLATFORM_FREEBSD)
	// dimhotepus: FreeBSD (was #error).
	const int susCount = m_nSuspendCount--;
	pthread_resume_np( m_threadId );
	return ( susCount - 1 ) != 0;
#else
	// dimhotepus: No way to resume another thread here (was #error).
	AssertMsg( false, "CThread::Resume is unsupported on this platform" );
	return 0;
#endif
}
#endif


//---------------------------------------------------------

bool CThread::Terminate(int exitCode)
{
#ifndef _X360
#ifdef _WIN32
	// I hope you know what you're doing!
	if (!TerminateThread(m_hThread, exitCode))
		return false;
	CloseHandle( m_hThread );
	m_hThread = nullptr;
	Cleanup();
#elif defined(POSIX)
	// dimhotepus: SIGKILL sent to a thread kills the whole process. Cancel the thread instead.
	pthread_cancel( m_threadId );
	Cleanup();
#endif

	return true;
#else
	AssertMsg( 0, "Cannot terminate a thread on the Xbox!" );
	return false;
#endif
}

//---------------------------------------------------------
//
// Get the Thread object that represents the current thread, if any.
// Can return NULL if the current thread was not created using
// CThread
//

CThread *CThread::GetCurrentCThread()
{
	return g_pCurThread;
}

//---------------------------------------------------------
//
// Offer a context switch. Under Win32, equivalent to Sleep(0)
//
//

void CThread::Yield()
{
#ifdef _WIN32
	// Context switch.
	Sleep( 0 );
#elif defined(POSIX)
	// dimhotepus: pthread_yield is deprecated (removed from some libcs). Use sched_yield.
	sched_yield();
#endif
}

//---------------------------------------------------------
//
// This method causes the current thread to yield and not to be
// scheduled for further execution until a certain amount of real
// time has elapsed, more or less.
//

void CThread::Sleep(unsigned duration)
{
	::ThreadSleep(duration);
}

//---------------------------------------------------------

bool CThread::Init()
{
	return true;
}

//---------------------------------------------------------

void CThread::OnExit()
{
}

//---------------------------------------------------------

void CThread::Cleanup()
{
#ifdef POSIX
	// dimhotepus: Keep pthread_t for Join / Detach. Only mark as not running.
	m_bRunning.store( false, std::memory_order_release );
#else
	m_threadId = 0;
#endif
}

//---------------------------------------------------------
bool CThread::WaitForCreateComplete(CThreadEvent * pEvent)
{
	// Force serialized thread creation...
	if (!pEvent->Wait(60000))
	{
		AssertMsg( 0, "Probably deadlock or failure waiting for thread to initialize." );
		return false;
	}
	return true;
}

//---------------------------------------------------------

bool CThread::IsThreadRunning()
{
#ifdef _PS3
    // ThreadIsThreadIdRunning() doesn't work on PS3 if the thread is in a zombie state
    return m_eventTheadExit.Check();
#else
#ifdef POSIX
    // dimhotepus: ThreadId_t is not pthread_t, use own state.
    return IsAlive();
#else
    return ThreadIsThreadIdRunning( (ThreadId_t)m_threadId );
#endif
#endif
}

//---------------------------------------------------------

CThread::ThreadProc_t CThread::GetThreadProc()
{
	return ThreadProc;
}

//---------------------------------------------------------

#ifdef POSIX
void *CThread::PosixThreadMain( void *pv )
{
	const ThreadProc_t pfnProc = static_cast<ThreadInit_t *>( pv )->pfnProc;
	return reinterpret_cast<void *>( static_cast<uintptr_t>( pfnProc( pv ) ) );
}
#endif

//---------------------------------------------------------

unsigned __stdcall CThread::ThreadProc(LPVOID pv)
{
	// dimhotepus: std::auto_ptr -> std::unique_ptr
	std::unique_ptr<ThreadInit_t> pInit((ThreadInit_t *)pv);
 
	CThread *pThread = pInit->pThread;
	g_pCurThread = pThread;
	
	pThread->m_pStackBase = AlignValue(&pThread, 4096);
	pThread->m_result = -1;
	
	bool bInitSuccess = true;
	if ( pInit->pfInitSuccess )
		*(pInit->pfInitSuccess) = false;
	
	try
	{
		bInitSuccess = pThread->Init();
	}
	catch (...)
	{
		pInit->pInitCompleteEvent->Set();
		throw;
	}
	
	if ( pInit->pfInitSuccess )
		*(pInit->pfInitSuccess) = bInitSuccess;
#ifdef POSIX
	// dimhotepus: Before signaling: after Set() owner may destroy the thread object.
	if ( !bInitSuccess )
		pThread->m_bRunning.store( false, std::memory_order_release );
#endif
	pInit->pInitCompleteEvent->Set();
	if (!bInitSuccess)
		return 0;
	
	if ( pThread->m_flags & SUPPORT_STOP_PROTOCOL )
	{
		try
		{
			pThread->m_result = pThread->Run();
		}
		catch ( const std::exception &e )
		{
			Warning( "Thread exception occured: %s", e.what() );
		}
		// dimhotepus: Stop() ends this thread with throw exitCode, it must not leave
		// ThreadProc: std::terminate.  Not catch ( ... ): glibc aborts the process when
		// the unwind of pthread_cancel (Terminate) is swallowed.
		catch ( int )
		{
		}
	}
	else
	{
		pThread->m_result = pThread->Run();
	}
	
	pThread->OnExit();
	g_pCurThread = nullptr;
	// dimhotepus: Read result first. After Cleanup owner may see thread as finished and destroy it.
	const int result = pThread->m_result;
	pThread->Cleanup();
	
	return result;
}


//-----------------------------------------------------------------------------
//
//-----------------------------------------------------------------------------
CWorkerThread::CWorkerThread()
:	m_EventSend(true),                 // must be manual-reset for PeekCall()
	m_EventComplete(true),             // must be manual-reset to handle multiple wait with thread properly
	m_Param(0),
	m_pParamFunctor(nullptr),
	m_ReturnVal(0)
{
}

//---------------------------------------------------------

int CWorkerThread::CallWorker(unsigned dw, unsigned timeout, bool fBoostWorkerPriorityToMaster, CFunctor *pParamFunctor)
{
	return Call(dw, timeout, fBoostWorkerPriorityToMaster, nullptr, pParamFunctor);
}

//---------------------------------------------------------

int CWorkerThread::CallMaster(unsigned dw, unsigned timeout)
{
	return Call(dw, timeout, false);
}

//---------------------------------------------------------

CThreadEvent &CWorkerThread::GetCallHandle()
{
	return m_EventSend;
}

//---------------------------------------------------------

unsigned CWorkerThread::GetCallParam( CFunctor **ppParamFunctor ) const
{
	if( ppParamFunctor )
		*ppParamFunctor = m_pParamFunctor;
	return m_Param;
}

//---------------------------------------------------------

int CWorkerThread::BoostPriority()
{
	int iInitialPriority = GetPriority();
	const int iNewPriority = ThreadGetPriority( GetThreadID() );
	if (iNewPriority > iInitialPriority)
		ThreadSetPriority( GetThreadID(), iNewPriority);
	return iInitialPriority;
}

//---------------------------------------------------------

static uint32 __stdcall DefaultWaitFunc( int nEvents, CThreadEvent * const *pEvents, int bWaitAll, uint32 timeout )
{
	return ThreadWaitForEvents( nEvents, pEvents, bWaitAll!=0, timeout );
//	return VCRHook_WaitForMultipleObjects( nHandles, (const void **)pHandles, bWaitAll, timeout );
}


int CWorkerThread::Call(unsigned dwParam, unsigned timeout, bool fBoostPriority, WaitFunc_t pfnWait, CFunctor *pParamFunctor)
{
	AssertMsg(!m_EventSend.Check(), "Cannot perform call if there's an existing call pending" );

	AUTO_LOCK( m_Lock );

	if (!IsAlive())
		return WTCR_FAIL;

	int iInitialPriority = 0;
	if (fBoostPriority)
	{
		iInitialPriority = BoostPriority();
	}

	// set the parameter, signal the worker thread, wait for the completion to be signaled
	m_Param = dwParam;
	m_pParamFunctor = pParamFunctor;

	m_EventComplete.Reset();
	m_EventSend.Set();

	WaitForReply( timeout, pfnWait );

	// MWD: Investigate why setting thread priorities is killing the 360
#ifndef _X360
	if (fBoostPriority)
		SetPriority(iInitialPriority);
#endif

	return m_ReturnVal;
}

//---------------------------------------------------------
//
// Wait for a request from the client
//
//---------------------------------------------------------
int CWorkerThread::WaitForReply( unsigned timeout )
{
	return WaitForReply( timeout, nullptr );
}

int CWorkerThread::WaitForReply( unsigned timeout, WaitFunc_t pfnWait )
{
	if (!pfnWait)
	{
		pfnWait = DefaultWaitFunc;
	}

#ifdef WIN32
	CThreadEvent threadEvent( GetThreadHandle() );
#endif
	
	CThreadEvent *waits[] =
	{
#ifdef WIN32
		&threadEvent,
#endif
		&m_EventComplete
	};
	

	unsigned result;
	bool bInDebugger = Plat_IsInDebugSession();

	do
	{
#ifdef WIN32
		// Make sure the thread handle hasn't been closed
		if ( !GetThreadHandle() )
		{
			result = WAIT_OBJECT_0 + 1;
			break;
		}
#endif
		result = (*pfnWait)(std::size(waits), waits, 0,
			(timeout != TT_INFINITE) ? timeout : 30000);

		AssertMsg(timeout != TT_INFINITE || result != WAIT_TIMEOUT, "Possible hung thread, call to thread timed out");

	} while ( bInDebugger && ( timeout == TT_INFINITE && result == WAIT_TIMEOUT ) );

	// dimhotepus: On POSIX waits[] has only completion event (index 0).
	// Comparing with +1 made every successful call look like failure.
#ifdef WIN32
	constexpr unsigned kCompleteResult = WAIT_OBJECT_0 + 1;
#else
	constexpr unsigned kCompleteResult = WAIT_OBJECT_0;
#endif
	if ( result != kCompleteResult )
	{
		if (result == WAIT_TIMEOUT)
			m_ReturnVal = WTCR_TIMEOUT;
		else if (result == WAIT_OBJECT_0)
		{
			DevMsg( 2, "Thread failed to respond, probably exited\n");
			m_EventSend.Reset();
			m_ReturnVal = WTCR_TIMEOUT;
		}
		else
		{
			m_EventSend.Reset();
			m_ReturnVal = WTCR_THREAD_GONE;
		}
	}

	return m_ReturnVal;
}


//---------------------------------------------------------
//
// Wait for a request from the client
//
//---------------------------------------------------------

bool CWorkerThread::WaitForCall(unsigned * pResult)
{
	return WaitForCall(TT_INFINITE, pResult);
}

//---------------------------------------------------------

bool CWorkerThread::WaitForCall(unsigned dwTimeout, unsigned * pResult)
{
	bool returnVal = m_EventSend.Wait(dwTimeout);
	if (pResult)
		*pResult = m_Param;
	return returnVal;
}

//---------------------------------------------------------
//
// is there a request?
//

bool CWorkerThread::PeekCall(unsigned * pParam, CFunctor **ppParamFunctor)
{
	if (!m_EventSend.Check())
	{
		return false;
	}
	else
	{
		if (pParam)
		{
			*pParam = m_Param;
		}
		if( ppParamFunctor )
		{
			*ppParamFunctor = m_pParamFunctor;
		}
		return true;
	}
}

//---------------------------------------------------------
//
// Reply to the request
//

void CWorkerThread::Reply(unsigned dw)
{
	m_Param = 0;
	m_ReturnVal = dw;

	// The request is now complete so PeekCall() should fail from
	// now on
	//
	// This event should be reset BEFORE we signal the client
	m_EventSend.Reset();

	// Tell the client we're finished
	m_EventComplete.Set();
}

//-----------------------------------------------------------------------------