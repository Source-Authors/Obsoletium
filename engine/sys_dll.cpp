// Copyright Valve Corporation, All rights reserved.
//
//

#include "sys_dll.h"

#include <cerrno>

#if defined( _WIN32 )
#include <io.h>
#include <system_error>

#include "winlite.h"
#endif
#if defined( POSIX )
#include <unistd.h>
#include <fcntl.h>
#include <sys/utsname.h>
#endif

#include "tier0/vcrmode.h"
#include "tier0/icommandline.h"
#include "tier0/platform.h"
#include "tier0/systeminformation.h"
#include "tier0/etwprof.h"

// dimhotepus: NO_STEAM
#ifdef NO_STEAM
#include "tier0/minidump.h"
#endif

#include "tier2/tier2.h"
#include "vstdlib/coroutine.h"

#include "quakedef.h"
#include "igame.h"
#include "host.h"
#include "profiling.h"
#include "server.h"
#include "vengineserver_impl.h"
#include "filesystem_engine.h"
#include "sys.h"
#include "ivideomode.h"
#include "host_cmd.h"
#include "crtmemdebug.h"
#include "sv_log.h"
#include "sv_main.h"
#include "traceinit.h"
#include "dt_test.h"
#include "keys.h"
#include "gl_matsysiface.h"
#include "cmd.h"
#include <ihltvdirector.h>
#if defined( REPLAY_ENABLED )
#include "replay/ireplaysystem.h"
#endif
#include "MapReslistGenerator.h"
#include "DevShotGenerator.h"
#include "cdll_engine_int.h"
#include "dt_send.h"
#include "idedicatedexports.h"
#include "eiface.h"
#include "cl_steamauth.h"

#include "vgui_baseui_interface.h"
#include "audio/public/snd_device.h"
#include "audio/private/sound_private.h"
#include "toolframework/itoolframework.h"

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

constexpr inline size_t ONE_HUNDRED_TWENTY_EIGHT_MIB{128 * 1024 * 1024u};

ConVar mem_min_heapsize( "mem_min_heapsize",
#ifdef PLATFORM_64BITS	
	"96"
#else
	"48"
#endif
	, FCVAR_INTERNAL_USE,
	"Minimum amount of memory to dedicate to engine hunk and datacache (in MiB)." );
ConVar mem_max_heapsize( "mem_max_heapsize",
#ifdef PLATFORM_64BITS	
	"512"
#else
	"256"
#endif
	, FCVAR_INTERNAL_USE,
	"Maximum amount of memory to dedicate to engine hunk and datacache (in MiB)." );
ConVar mem_max_heapsize_dedicated( "mem_max_heapsize_dedicated",
#ifdef PLATFORM_64BITS
	"128"
#else
    "64"
#endif
	, FCVAR_INTERNAL_USE,
	"Maximum amount of memory to dedicate to engine hunk and datacache, for dedicated server (in MiB)." );

inline size_t GetMinimumHeapSize() noexcept { return static_cast<size_t>(mem_min_heapsize.GetInt()) * 1024 * 1024; }
inline size_t GetMaximumHeapSize() noexcept { return max( static_cast<size_t>(mem_max_heapsize.GetInt()) * 1024 * 1024, GetMinimumHeapSize() ); }
inline size_t GetMaximumDedicatedHeapSize() noexcept { return static_cast<size_t>(mem_max_heapsize_dedicated.GetInt()) * 1024 * 1024; }


void SeedRandomNumberGenerator( bool random_invariant );
void Con_ColorPrintf( const Color& clr, PRINTF_FORMAT_STRING const char *fmt, ... ) FMTFUNCTION( 2, 3 );

void COM_ShutdownFileSystem( void );
void COM_InitFilesystem( const char *pFullModPath );

modinfo_t			gmodinfo;

#ifdef PLATFORM_WINDOWS
HWND				*pmainwindow = NULL;
#endif

char				gszDisconnectReason[256];
char				gszExtendedDisconnectReason[256];
bool				gfExtendedError = false;
uint8				g_eSteamLoginFailure = 0;
bool				g_bV3SteamInterface = false;
CreateInterfaceFn	g_AppSystemFactory = NULL;

static bool			s_bIsDedicated = false;
ConVar *sv_noclipduringpause = NULL;

// Special mode where the client uses a console window and has no graphics. Useful for stress-testing a server
// without having to round up 32 people.
bool g_bTextMode = false;

// Set to true when we exit from an error.
bool g_bInErrorExit = false;

static FileFindHandle_t	g_hfind = FILESYSTEM_INVALID_FIND_HANDLE;

// The extension DLL directory--one entry per loaded DLL
CSysModule *g_GameDLL = NULL;

// Prototype of an global method function
using PFN_GlobalMethod = void (DLLEXPORT *)( edict_t *pEntity );

IServerGameDLL	*serverGameDLL = NULL;
int g_iServerGameDLLVersion = 0;
IServerGameEnts *serverGameEnts = NULL;

IServerGameClients *serverGameClients = NULL;
int g_iServerGameClientsVersion = 0;	// This matches the number at the end of the interface name (so for "ServerGameClients004", this would be 4).

IHLTVDirector	*serverGameDirector = NULL;

IServerGameTags *serverGameTags = NULL;

//-----------------------------------------------------------------------------
// Purpose: Compare file times
// Input  : ft1 - 
//			ft2 - 
// Output : int
//-----------------------------------------------------------------------------
// dimhotepus: long -> time_t
int Sys_CompareFileTime( time_t ft1, time_t ft2 )
{
	if ( ft1 < ft2 )
	{
		return -1;
	}
	else if ( ft1 > ft2 )
	{
		return 1;
	}

	return 0;
}


//-----------------------------------------------------------------------------
// Is slash?
//-----------------------------------------------------------------------------
inline bool IsSlash( char c )
{
	return ( c == '\\') || ( c == '/' );
}


//-----------------------------------------------------------------------------
// Purpose: Create specified directory
// Input  : *path - 
// Output : void Sys_mkdir
//-----------------------------------------------------------------------------
void Sys_mkdir( const char *path )
{
	char testpath[ MAX_OSPATH ];

	// Remove any terminal backslash or /
	V_strcpy_safe( testpath, path );
	intp nLen = Q_strlen( testpath );
	if ( (nLen > 0) && IsSlash( testpath[ nLen - 1 ] ) )
	{
		testpath[ nLen - 1 ] = 0;
	}

	// Look for URL
	const char *pPathID = "MOD";
	if ( IsSlash( testpath[0] ) && IsSlash( testpath[1] ) )
	{
		pPathID = NULL;
	}

	if ( g_pFileSystem->FileExists( testpath, pPathID ) )
	{
		// if there is a file of the same name as the directory we want to make, just kill it
		if ( !g_pFileSystem->IsDirectory( testpath, pPathID ) )
		{
			g_pFileSystem->RemoveFile( testpath, pPathID );
		}
	}

	g_pFileSystem->CreateDirHierarchy( path, pPathID );
}


//-----------------------------------------------------------------------------
// Purpose: 
// Input  : *path - 
//			*basename - 
// Output : char *Sys_FindFirst
//-----------------------------------------------------------------------------
const char *Sys_FindFirst(const char *path, char *basename, int namelength )
{
	if (g_hfind != FILESYSTEM_INVALID_FIND_HANDLE)
	{
		// dimhotepus: Sys_Error -> Warning.
		Warning("Sys_FindFirst(%s) without closing old find handle!", path);
		g_pFileSystem->FindClose(g_hfind);
	}

	const char* psz = g_pFileSystem->FindFirst(path, &g_hfind);
	if (basename && psz)
	{
		Q_FileBase(psz, basename, namelength );
	}

	return psz;
}

//-----------------------------------------------------------------------------
// Purpose: Sys_FindFirst with a path ID filter.
//-----------------------------------------------------------------------------
const char *Sys_FindFirstEx( const char *pWildcard, const char *pPathID, char *basename, int namelength )
{
	if (g_hfind != FILESYSTEM_INVALID_FIND_HANDLE)
	{
		// dimhotepus: Sys_Error -> Warning.
		Warning("Sys_FindFirst(%s, %s) without closing old find handle!", pWildcard, pPathID);
		g_pFileSystem->FindClose(g_hfind);
	}

	const char* psz = g_pFileSystem->FindFirstEx( pWildcard, pPathID, &g_hfind);
	if (basename && psz)
	{
		Q_FileBase(psz, basename, namelength );
	}

	return psz;
}

//-----------------------------------------------------------------------------
// Purpose: 
// Input  : *basename - 
// Output : char *Sys_FindNext
//-----------------------------------------------------------------------------
const char* Sys_FindNext(char *basename, int namelength)
{
	const char *psz = g_pFileSystem->FindNext(g_hfind);
	if ( basename && psz )
	{
		Q_FileBase(psz, basename, namelength );
	}

	return psz;
}

//-----------------------------------------------------------------------------
// Purpose: 
// Output : void Sys_FindClose
//-----------------------------------------------------------------------------

void Sys_FindClose()
{
	if ( FILESYSTEM_INVALID_FIND_HANDLE != g_hfind )
	{
		g_pFileSystem->FindClose(g_hfind);
		g_hfind = FILESYSTEM_INVALID_FIND_HANDLE;
	}
}


//-----------------------------------------------------------------------------
// Purpose: OS Specific initializations
//-----------------------------------------------------------------------------
void Sys_Init()
{
	// Set default FPU control word to truncate (chop) mode for optimized _ftol()
	// This does not "stick", the mode is restored somewhere down the line.
//	Sys_TruncateFPU();	
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void Sys_Shutdown()
{
}


//-----------------------------------------------------------------------------
// Purpose: Print to system console
// Input  : *fmt - 
//			... - 
// Output : void Sys_Printf
//-----------------------------------------------------------------------------
void Sys_Printf(const char *fmt, ...)
{
	va_list		argptr;
	char		text[1024];

	va_start (argptr,fmt); //-V2019 //-V2018
	V_vsprintf_safe (text, fmt, argptr);
	va_end (argptr);
		
	if ( developer.GetInt() )
	{
		Plat_DebugString( text );
#ifdef _WIN32
		ThreadSleep( 0 );
#endif
	}

	if ( s_bIsDedicated )
	{
		fprintf( stderr, "%s", text );
	}
}


bool Sys_MessageBox(const char *title, const char *info, bool bShowOkAndCancel, bool bError)
{
	// dimhotepus: Use modern looking dialog.
	return Plat_MessageBox(
		title,
		title,
		info,
		Plat_MessageBoxButton::Ok | ( bShowOkAndCancel ? Plat_MessageBoxButton::Cancel : Plat_MessageBoxButton::Ok ),
		bError ? Plat_MessageBoxIcon::Error : Plat_MessageBoxIcon::Warning ) == Plat_MessageBoxButton::Ok;
}

void BuildMinidumpComment( char const *pchSysErrorText, bool bRealCrash );

// dimhotepus: Support graceful shutdown.
[[noreturn]] static void Sys_FatalExit_Internal( bool bGracefulExit )
{
	if ( bGracefulExit )
	{
		// Normal exit, run destructors, etc.
		std::exit( ENOTRECOVERABLE );
	}
	else
	{
		// Don't run global destructors, so abrupt and bad to use.
		// Generates minidump, too.
		Plat_ExitProcessWithError( ENOTRECOVERABLE, true );
	}
}

[[noreturn]] static void Sys_Error_Internal( bool bMinidump, const char *error, va_list argsList )
{
	char		text[1024];
	static		bool bReentry = false; // Don't meltdown

	V_vsprintf_safe( text, error, argsList );

	if ( bReentry )
	{
		// dimhotepus: Write by default printf instead of stderr only.
		Sys_Printf( "%s\n", text );
		
		// dimhotepus: If no minidump we shutdown gracefully.
		Sys_FatalExit_Internal( !bMinidump );
	}

	bReentry = true;

	// dimhotepus: Dedicated now uses it, too, as it basically same + dev debug printf.
	Sys_Printf( "%s\n", text );

	// Write the error to the log and ensure the log contents get written to disk
	g_Log.Printf( "Engine error: %s\n", text );
	g_Log.Flush();

	g_bInErrorExit = true;

#if !defined( SWDS )
	if ( videomode )
		videomode->Shutdown();
#endif

	if (!CommandLine()->HasParm( "-makereslists" ) &&
		!CommandLine()->HasParm( "-nomessagebox" ) &&
		!CommandLine()->HasParm( "-nocrashdialog" ) )
	{
		// dimhotepus: Use common message box.
		Sys_MessageBox( V_STRINGIFY(VPCGAME) " - Error", text, false, true );
	}

	DebuggerBreakIfDebugging();

	BuildMinidumpComment( text, true );

	
#ifdef POSIX
	fflush( stdout );
#endif

	host_initialized = false;

	// dimhotepus: If no minidump we shutdown gracefully.
	Sys_FatalExit_Internal( !bMinidump );
}

//-----------------------------------------------------------------------------
// Purpose: Exit engine with error
// Input  : *error - 
//			... - 
// Output : void Sys_Error
//-----------------------------------------------------------------------------
void Sys_Error( PRINTF_FORMAT_STRING const char *error, ...) FMTFUNCTION( 1, 2 )
{
	va_list		argptr;

	va_start( argptr, error ); //-V2019 //-V2018
	Sys_Error_Internal( true, error, argptr );
	// dimhotepus: Comment unreachable code.
	// va_end( argptr );
}


//-----------------------------------------------------------------------------
// Purpose: Exit engine with error
// Input  : *error - 
//			... - 
// Output : void Sys_Error
//-----------------------------------------------------------------------------
void Sys_Exit( PRINTF_FORMAT_STRING const char *error, ...) FMTFUNCTION( 1, 2 )
{
	va_list		argptr;

	va_start( argptr, error ); //-V2019 //-V2018
	Sys_Error_Internal( false, error, argptr );
	// dimhotepus: Comment unreachable code.
	// va_end( argptr );
}


bool IsInErrorExit()
{
	return g_bInErrorExit;
}

//-----------------------------------------------------------------------------
// Purpose: 
// Input  : msec - 
// Output : void Sys_Sleep
//-----------------------------------------------------------------------------
void Sys_Sleep( int msec )
{
	ThreadSleep ( msec );
}

#if defined(_WIN32) && !defined( _X360 )
int prevCRTMemDebugState = -1;

BOOL WINAPI DllMain(HMODULE m, ULONG ulInit, LPVOID)
{
	if (ulInit == DLL_PROCESS_ATTACH)
	{
		// dimhotepus: Do not notify on thread creation for performance.
		::DisableThreadLibraryCalls(m);
		prevCRTMemDebugState = InitCRTMemDebug();
	} 
	else if (ulInit == DLL_PROCESS_DETACH)
	{
		ShutdownCRTMemDebug(prevCRTMemDebugState);
		prevCRTMemDebugState = -1;
	}

	return TRUE;
}
#endif


//-----------------------------------------------------------------------------
// Purpose: Allocate memory for engine hunk
// Input  : *parms - 
//-----------------------------------------------------------------------------
void Sys_InitMemory()
{
	// Allow overrides
	if ( CommandLine()->HasParm( "-minmemory" ) )
	{
		host_parms.memsize = GetMinimumHeapSize();
		return;
	}

	host_parms.memsize = 0;

	MemoryInformation info;
	if (GetMemoryInformation(&info))
	{
#ifdef PLATFORM_64BITS
		host_parms.memsize = static_cast<uintp>(info.m_nPhysicalRamMbTotal) * 1024 * 1024;
#else
		host_parms.memsize = info.m_nPhysicalRamMbTotal > 4095
			? 0xFFFFFFFFUL
			: info.m_nPhysicalRamMbTotal * 1024 * 1024;
#endif
	}

	if ( host_parms.memsize == 0 )
	{
		host_parms.memsize = GetMaximumHeapSize();
	}

	if ( host_parms.memsize < ONE_HUNDRED_TWENTY_EIGHT_MIB )
	{
		Sys_Error( "Host available memory %s is less than required %s.\n\n"
			"Please close other apps and try again.",
			Q_pretifymem( host_parms.memsize, 2, true ),
			Q_pretifymem( ONE_HUNDRED_TWENTY_EIGHT_MIB, 2, true ) );
	}

	// take one quarter the physical memory
	if ( host_parms.memsize <= 512u*1024u*1024u)
	{
		host_parms.memsize >>= 2;
		// Apply cap of 64MB for 512MB systems
		// this keeps the code the same as HL2 gold
		// but allows us to use more memory on 1GB+ systems
		if (host_parms.memsize > GetMaximumDedicatedHeapSize())
		{
			host_parms.memsize = GetMaximumDedicatedHeapSize();
		}
	}
	else
	{
		// just take one quarter, no cap
		host_parms.memsize >>= 2;
	}

	host_parms.memsize = std::clamp(host_parms.memsize, GetMinimumHeapSize(), GetMaximumHeapSize());
}


//-----------------------------------------------------------------------------
// Purpose: 
// Input  : *parms - 
// Output : Returns true on success, false on failure.
//-----------------------------------------------------------------------------
void Sys_ShutdownMemory( void )
{
	host_parms.memsize = 0;
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void Sys_InitAuthentication( void )
{
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void Sys_ShutdownAuthentication( void )
{
}

//-----------------------------------------------------------------------------
// Debug library spew output
//-----------------------------------------------------------------------------
// dimhotepus: CThreadLocalInt<> -> threadlocal as former asserts on failure which causes recursive spew and stack overflow.
thread_local bool g_bInSpew;

#include "tier1/fmtstr.h"

static ConVar sys_minidumpspewlines( "sys_minidumpspewlines", "500", 0, "Lines of crash dump console spew to keep." );

static CUtlLinkedList< CUtlString > g_SpewHistory;
static int g_nSpewLines = 1;
static CThreadFastMutex g_SpewMutex;

static void AddSpewRecord( char const *pMsg )
{
	AUTO_LOCK( g_SpewMutex );

	static bool s_bReentrancyGuard = false;
	if ( s_bReentrancyGuard )
		return;

	s_bReentrancyGuard = true;

	if ( g_SpewHistory.Count() > sys_minidumpspewlines.GetInt() )
	{
		g_SpewHistory.Remove( g_SpewHistory.Head() );
	}

	g_SpewHistory[ g_SpewHistory.AddToTail() ].Format( "%d(%f):  %s", g_nSpewLines++, Plat_FloatTime(), pMsg );

	s_bReentrancyGuard = false;
}

void GetSpew( char *buf, size_t buflen )
{
	AUTO_LOCK( g_SpewMutex );

	// Walk list backward
	char *pcur = buf;
	intp remainder = (intp)buflen - 1;

	// Walk backward(
	for ( auto i = g_SpewHistory.Tail(); i != g_SpewHistory.InvalidIndex(); i = g_SpewHistory.Previous( i ) )
	{
		const CUtlString &rec = g_SpewHistory[ i ];
		intp len = rec.Length();
		intp tocopy = MIN( len, remainder );

		if ( tocopy <= 0 )
			break;
		
		Q_memcpy( pcur, rec.String(), tocopy );
		remainder -= tocopy;
		pcur += tocopy;

		if ( remainder <= 0 )
			break;
	}
	*pcur = 0;
}

ConVar spew_consolelog_to_debugstring( "spew_consolelog_to_debugstring", "0", 0, "Send console log to PLAT_DebugString()" );

template <size_t out_size>
const char* PrefixMessageGroup(OUT_Z_ARRAY char (&out)[out_size],
                               const char* group,
                               const char *message) {
  const char *out_group{GetSpewOutputGroup()};

  out_group = !Q_isempty( out_group ) ? out_group : group;

  const size_t length{strlen(message)};
  if (length > 1 && message[length - 1] == '\n' && !V_isuniform(message, '\n')) {
    V_sprintf_safe(out, "[%.3f][%s] %s", Plat_FloatTime(), out_group, message);
  } else {
    V_strcpy_safe(out, message);
  }

  return out;
}

SpewRetval_t Sys_SpewFunc( SpewType_t spewType, const char *pMsg )
{
	char message[4096];
	bool suppress = g_bInSpew;

	g_bInSpew = true;

	AddSpewRecord( pMsg );

	// Text output shows up on dedicated server profiles, both as consuming CPU
	// time and causing IPC delays. Sending the messages to ETW will help us
	// understand why, and save us time when server operators are triggering
	// excessive spew. Having the output in traces is also generically useful
	// for understanding slowdowns.
	ETWMark1I( pMsg, spewType );

	PrefixMessageGroup(message, "engine", pMsg);

	if ( !suppress )
	{
		// If this is a dedicated server, then we have taken over its spew function, but we still
		// want its vgui console to show the spew, so pass it into the dedicated server.
		if ( dedicated )
			dedicated->Sys_Printf( message );

		if( spew_consolelog_to_debugstring.GetBool() )
		{
			Plat_DebugString( message );
		}

		if ( g_bTextMode )
		{
			if (spewType == SPEW_MESSAGE || spewType == SPEW_LOG)
			{
				printf( "%s", message );
			}
			else
			{
				fprintf( stderr, "%s", message );
			}
		}

		if ((spewType != SPEW_LOG) || (sv.GetMaxClients() == 1))
		{
			Color color;
			switch ( spewType )
			{
#ifndef SWDS
			case SPEW_WARNING:
				{
					// dimhotepus: Use portal orange for warnings.
					color.SetColor( 0xEE, 0x7F, 0x1B, 255 );
				}
				break;
			case SPEW_ASSERT:
				{
					color.SetColor( 255, 20, 20, 255 );
				}
				break;
			case SPEW_ERROR:
				{
					color.SetColor( 20, 70, 255, 255 );
				}
				break;
#endif
			default:
				{
					color = *GetSpewOutputColor();
				}
				break;
			}
			Con_ColorPrintf( color, "%s", message );

		}
		else
		{
			g_Log.Printf( "%s", message );
		}
	}

	g_bInSpew = false;

	if (spewType == SPEW_ERROR)
	{
		Sys_Error( "%s", message );
	}
	if (spewType == SPEW_ASSERT)
	{
		return CommandLine()->HasParm("-noassert") ? SPEW_CONTINUE
													: SPEW_DEBUGGER;
	}
	return SPEW_CONTINUE;
}

void DeveloperChangeCallback( IConVar *pConVar, const char *pOldString, float flOldValue )
{
	// Set the "developer" spew group to the value...
	ConVarRef var( pConVar );
	int val = var.GetInt();
	SpewActivate( "developer", val );

	// Activate console spew (spew value 2 == developer console spew)
	SpewActivate( "console", val ? 2 : 1 );
}

//-----------------------------------------------------------------------------
// Purpose: factory comglomerator, gets the client, server, and gameui dlls together
//-----------------------------------------------------------------------------
void *GameFactory( const char *pName, int *pReturnCode )
{
	// first ask the app factory
	void *pRetVal = g_AppSystemFactory( pName, pReturnCode );
	if (pRetVal)
		return pRetVal;

#ifndef SWDS
	// now ask the client dll
	CreateInterfaceFn factory = ClientDLL_GetFactory();
	if (factory)
	{
		pRetVal = factory( pName, pReturnCode );
		if (pRetVal)
			return pRetVal;
	}

	// gameui.dll
	factory = EngineVGui()->GetGameUIFactory();
	if (factory)
	{
		pRetVal = factory( pName, pReturnCode );
		if (pRetVal)
			return pRetVal;
	}
#endif	
	// server dll factory access would go here when needed

	return nullptr;
}

// factory instance
CreateInterfaceFn g_GameSystemFactory = GameFactory;


//-----------------------------------------------------------------------------
// Purpose: 
// Input  : *lpOrgCmdLine - 
//			launcherFactory - 
//			*pwnd - 
//			bIsDedicated - 
// Output : int
//-----------------------------------------------------------------------------
int Sys_InitGame( CreateInterfaceFn appSystemFactory, const char* pBaseDir, void *pwnd, int bIsDedicated )
{
#ifdef BENCHMARK
	if ( bIsDedicated )
	{
		Error( "Dedicated server isn't supported by this benchmark!" );
	}
#endif

	extern void InitMathlib();
	InitMathlib();
	
	FileSystem_SetWhitelistSpewFlags();

	// Activate console spew
	// Must happen before developer.InstallChangeCallback because that callback may reset it 
	SpewActivate( "console", 1 );

	// Install debug spew output....
	developer.InstallChangeCallback( DeveloperChangeCallback );

	SpewOutputFunc( Sys_SpewFunc );
	
	// Assume failure
	host_initialized = false;

#ifdef PLATFORM_WINDOWS
	// Grab main window pointer
	pmainwindow = (HWND *)pwnd;
#endif

	// Remember that this is a dedicated server
	s_bIsDedicated = bIsDedicated ? true : false;

	memset( &gmodinfo, 0, sizeof( modinfo_t ) );

	static char s_pBaseDir[256];
	Q_strncpy( s_pBaseDir, pBaseDir, sizeof( s_pBaseDir ) );
	Q_strlower( s_pBaseDir );
	Q_FixSlashes( s_pBaseDir );
	host_parms.basedir = s_pBaseDir;

	if ( CommandLine()->HasParm ( "-pidfile" ) )
	{	
		FileHandle_t pidFile = g_pFileSystem->Open( CommandLine()->ParmValue ( "-pidfile", "srcds.pid" ), "w+" );
		if ( pidFile )
		{
			RunCodeAtScopeExit(g_pFileSystem->Close(pidFile));

			g_pFileSystem->FPrintf( pidFile, "%i\n", getpid() );
		}
		else
		{
			Warning("Unable to open pidfile (%s)\n", CommandLine()->CheckParm ( "-pidfile" ));
		}
	}

	// Initialize clock
	TRACEINIT( Sys_Init(), Sys_Shutdown() );

#if !defined(NDEBUG)
	if( !CommandLine()->HasParm( "-nodttest" ) && !CommandLine()->HasParm( "-dti" ) )
	{
		RunDataTableTest();
	}

	// dimhotepus: Add coroutine self-tests.
#ifdef PLATFORM_INTEL 
	if ( !CommandLine()->HasParm( "-nocoroutinetest" ))
	{
		Coroutine_Test();
	}
#endif
#endif

	// NOTE: Can't use COM_CheckParm here because it hasn't been set up yet.
	SeedRandomNumberGenerator( CommandLine()->HasParm( "-random_invariant" ) );

	TRACEINIT( Sys_InitMemory(), Sys_ShutdownMemory() );

	TRACEINIT( Host_Init( s_bIsDedicated ), Host_Shutdown() );

	if ( !host_initialized )
	{
		return 0;
	}

	TRACEINIT( Sys_InitAuthentication(), Sys_ShutdownAuthentication() );

	MapReslistGenerator_BuildMapList();

	BuildMinidumpComment( NULL, false );
	return 1;
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void Sys_ShutdownGame( void )
{
	TRACESHUTDOWN( Sys_ShutdownAuthentication() );

	TRACESHUTDOWN( Host_Shutdown() );

	TRACESHUTDOWN( Sys_ShutdownMemory() );

	TRACESHUTDOWN( Sys_Shutdown() );

	// Remove debug spew output....
	SpewOutputFunc( nullptr );
	developer.InstallChangeCallback( nullptr );
	developer.Revert();

	// dimhotepus: Free spew memory, etc.
	SpewDeactivate();
}

//
// Try to load a single DLL.  If it conforms to spec, keep it loaded, and add relevant
// info to the DLL directory.  If not, ignore it entirely.
//

CreateInterfaceFn g_ServerFactory;

// dimhotepus: Unloader to match loader order.
static void UnloadThisDll( CSysModule *&pDLL )
{
	if ( pDLL != nullptr )
	{
		// dimhotepus: Cleanup all and in reverse order.
		serverGameTags = nullptr;
		serverGameDirector = nullptr;
		g_iServerGameClientsVersion = 0;
		serverGameClients = nullptr;
		serverGameEnts = nullptr;
		serverGameDLL = nullptr;
		g_iServerGameDLLVersion = 0;
		g_ServerFactory = nullptr;
		g_pFileSystem->UnloadModule( pDLL );
		pDLL = nullptr;
	}
}

static bool LoadThisDll( const char *szDllFilename, bool bIsServerOnly )
{
	CSysModule *pDLL = nullptr;

	// check signature, don't let users with modified binaries connect to secure servers, they will get VAC banned
	if ( !Host_AllowLoadModule( szDllFilename, "GAMEBIN", true, bIsServerOnly ) )
	{
		// not supposed to load this but we will anyway
		Host_DisallowSecureServers();
		Host_AllowLoadModule( szDllFilename, "GAMEBIN", true, bIsServerOnly );
	}
	// Load DLL, ignore if cannot
	// ensures that the game.dll is running under Steam
	// this will have to be undone when we want mods to be able to run
	if ((pDLL = g_pFileSystem->LoadModule(szDllFilename, "GAMEBIN", false)) == NULL)
	{
		ConWarning("Failed to load %s\n", szDllFilename);
		goto IgnoreThisDLL;
	}

	// Load interface factory and any interfaces exported by the game .dll
	g_iServerGameDLLVersion = 0;
	g_ServerFactory = Sys_GetFactory( pDLL );
	if ( g_ServerFactory )
	{
		// Figure out latest version we understand
		g_iServerGameDLLVersion = INTERFACEVERSION_SERVERGAMEDLL_INT;

		// Scan for most recent version the game DLL understands.
		for (;;)
		{
			char archVersion[64];
			V_sprintf_safe( archVersion, "ServerGameDLL%03d", g_iServerGameDLLVersion );
			serverGameDLL = (IServerGameDLL*)g_ServerFactory(archVersion, NULL);
			if ( serverGameDLL )
				break;
			--g_iServerGameDLLVersion;
			if ( g_iServerGameDLLVersion < 4 )
			{
				g_iServerGameDLLVersion = 0;
				Msg( "Could not get IServerGameDLL interface from library %s", szDllFilename );
				goto IgnoreThisDLL;
			}
		}

		serverGameEnts = (IServerGameEnts*)g_ServerFactory(INTERFACEVERSION_SERVERGAMEENTS, NULL);
		if ( !serverGameEnts )
		{
			ConMsg( "Could not get IServerGameEnts interface from library %s", szDllFilename );
			goto IgnoreThisDLL;
		}
		
		serverGameClients = (IServerGameClients*)g_ServerFactory(INTERFACEVERSION_SERVERGAMECLIENTS, NULL);
		if ( serverGameClients )
		{
			g_iServerGameClientsVersion = 4;
		}
		else
		{
			// Try the previous version.
			const char *pINTERFACEVERSION_SERVERGAMECLIENTS_V3 = "ServerGameClients003";
			serverGameClients = (IServerGameClients*)g_ServerFactory(pINTERFACEVERSION_SERVERGAMECLIENTS_V3, NULL);
			if ( serverGameClients )
			{
				g_iServerGameClientsVersion = 3;
			}
			else
			{
				ConMsg( "Could not get IServerGameClients interface from library %s", szDllFilename );
				goto IgnoreThisDLL;
			}
		}
		serverGameDirector = (IHLTVDirector*)g_ServerFactory(INTERFACEVERSION_HLTVDIRECTOR, NULL);
		if ( !serverGameDirector )
		{
			ConMsg( "Could not get IHLTVDirector interface from library %s", szDllFilename );
			// this is not a critical 
		}

		serverGameTags = (IServerGameTags*)g_ServerFactory(INTERFACEVERSION_SERVERGAMETAGS, NULL);
		// Possible that this is NULL - optional interface
	}
	else
	{
		ConMsg( "Could not find factory interface in library %s", szDllFilename );
		goto IgnoreThisDLL;
	}

	g_GameDLL = pDLL;
	return true;

IgnoreThisDLL:
	// dimhotepus: Cleanup all and in reverse order.
	UnloadThisDll( pDLL );
	return false;
}

//
// Scan DLL directory, load all DLLs that conform to spec.
//
void LoadEntityDLLs( const char *szBaseDir, bool bIsServerOnly )
{
	memset( &gmodinfo, 0, sizeof( modinfo_t ) );
	gmodinfo.version = 1;
	gmodinfo.svonly  = true;

	// Run through all DLLs found in the extension DLL directory
	g_GameDLL = NULL;
	sv_noclipduringpause = NULL;

	{
		// Listing file for this game.
		KeyValuesAD modinfo("modinfo");
		MEM_ALLOC_CREDIT();
		if (modinfo->LoadFromFile(g_pFileSystem, "gameinfo.txt"))
		{
			V_strcpy_safe( gmodinfo.szInfo, modinfo->GetString("url_info") );
			V_strcpy_safe( gmodinfo.szDL, modinfo->GetString("url_dl") );

			gmodinfo.version = modinfo->GetInt("version");
			gmodinfo.size = modinfo->GetInt("size");
			gmodinfo.svonly = modinfo->GetInt("svonly") ? true : false;
			gmodinfo.cldll = modinfo->GetInt("cldll") ? true : false;

			V_strcpy_safe( gmodinfo.szHLVersion, modinfo->GetString("hlversion") );
		}
	}
	
	// Load the game .dll
	LoadThisDll( "server" DLL_EXT_STRING, bIsServerOnly );

	if ( serverGameDLL )
	{
		Msg("server%s loaded for \"%s\"\n", DLL_EXT_STRING, serverGameDLL->GetGameDescription());
	}
	else
	{
		// dimhotepus: Show explicit error if no server DLL. Same as for client.dll
		Error("Could not load server" DLL_EXT_STRING " library. Try restarting. If that doesn't work, verify the cache.");
	}
}

//-----------------------------------------------------------------------------
// Purpose: Retrieves a string value from the registry
//-----------------------------------------------------------------------------
#if defined(_WIN32)
void Sys_GetRegKeyValueUnderRoot( HKEY rootKey, const char *pszSubKey, const char *pszElement, OUT_Z_CAP(nReturnLength) char *pszReturnString, int nReturnLength, const char *pszDefaultValue )
{
	HKEY hKey;              // Handle of opened/created key
	char szBuff[128];       // Temp. buffer
	ULONG dwDisposition;    // Type of key opening event
	DWORD dwType;           // Type of key
	DWORD dwSize;           // Size of element data

	// Copying a string to itself is both unnecessary and illegal.
	// Address sanitizer prohibits this so we have to fix this in order
	// to continue testing with it.
	if ( pszReturnString != pszDefaultValue )
	{
		// Assume the worst
		Q_strncpy(pszReturnString, pszDefaultValue, nReturnLength );
	}

	// Create it if it doesn't exist.  (Create opens the key otherwise)
	LONG lResult = VCRHook_RegCreateKeyEx(
		rootKey,	// handle of open key 
		pszSubKey,			// address of name of subkey to open 
		0ul,					// DWORD ulOptions,	  // reserved 
		nullptr,			// Type of value
		REG_OPTION_NON_VOLATILE, // Store permanently in reg.
		KEY_ALL_ACCESS,		// REGSAM samDesired, // security access mask 
		NULL,
		&hKey,				// Key we are creating
		&dwDisposition);    // Type of creation
	if (lResult != ERROR_SUCCESS)  // Failure
		return;

	RunCodeAtScopeExit(VCRHook_RegCloseKey(hKey));

	// First time, just set to Valve default
	if (dwDisposition == REG_CREATED_NEW_KEY)
	{
		// Just Set the Values according to the defaults
		lResult = VCRHook_RegSetValueEx( hKey, pszElement, 0, REG_SZ, (CONST BYTE *)pszDefaultValue, static_cast<unsigned long>(strlen(pszDefaultValue)) + 1 ); 
	}
	else
	{
		// We opened the existing key. Now go ahead and find out how big the key is.
		dwSize = nReturnLength;
		lResult = VCRHook_RegQueryValueEx( hKey, pszElement, 0, &dwType, (unsigned char *)szBuff, &dwSize );

		// Success?
		if (lResult == ERROR_SUCCESS)
		{
			// Only copy strings, and only copy as much data as requested.
			if (dwType == REG_SZ)
			{
				// dimhotepus: Always zero-terminate.
				szBuff[dwSize / sizeof(char)] = '\0';
				Q_strncpy(pszReturnString, szBuff, nReturnLength);
				pszReturnString[nReturnLength - 1] = '\0';
			}
		}
		else
		// Didn't find it, so write out new value
		{
			// Just Set the Values according to the defaults
			lResult = VCRHook_RegSetValueEx( hKey, pszElement, 0, REG_SZ, (CONST BYTE *)pszDefaultValue, static_cast<unsigned long>(strlen(pszDefaultValue)) + 1 ); 
		}
	};
}


//-----------------------------------------------------------------------------
// Purpose: Retrieves a DWORD value from the registry
//-----------------------------------------------------------------------------
void Sys_GetRegKeyValueUnderRootInt( HKEY rootKey, const char *pszSubKey, const char *pszElement, long *plReturnValue, const long lDefaultValue )
{
	HKEY hKey;              // Handle of opened/created key
	ULONG dwDisposition;    // Type of key opening event
	DWORD dwType;           // Type of key
	DWORD dwSize;           // Size of element data

	// Assume the worst
	// Set the return value to the default
	*plReturnValue = lDefaultValue; 

	// Create it if it doesn't exist.  (Create opens the key otherwise)
	LONG lResult = VCRHook_RegCreateKeyEx(
		rootKey,	// handle of open key 
		pszSubKey,			// address of name of subkey to open 
		0ul,					// DWORD ulOptions,	  // reserved 
		nullptr,			// Type of value
		REG_OPTION_NON_VOLATILE, // Store permanently in reg.
		KEY_ALL_ACCESS,		// REGSAM samDesired, // security access mask 
		nullptr,
		&hKey,				// Key we are creating
		&dwDisposition);    // Type of creation
	if (lResult != ERROR_SUCCESS)  // Failure
		return;

	RunCodeAtScopeExit(VCRHook_RegCloseKey(hKey));

	// First time, just set to Valve default
	if (dwDisposition == REG_CREATED_NEW_KEY)
	{
		// Just Set the Values according to the defaults
		lResult = VCRHook_RegSetValueEx( hKey, pszElement, 0, REG_DWORD, (CONST BYTE *)&lDefaultValue, sizeof( DWORD ) ); 
	}
	else
	{
		// We opened the existing key. Now go ahead and find out how big the key is.
		dwSize = sizeof( DWORD );
		lResult = VCRHook_RegQueryValueEx( hKey, pszElement, 0, &dwType, (unsigned char *)plReturnValue, &dwSize );

		// Success?
		// dimhotepus: Harden. If not REG_DWORD than overwrite with default.
		if (lResult != ERROR_SUCCESS || dwType != REG_DWORD)
			// Didn't find it, so write out new value
		{
			// Just Set the Values according to the defaults
			lResult = VCRHook_RegSetValueEx( hKey, pszElement, 0, REG_DWORD, (const LPBYTE)&lDefaultValue, sizeof( DWORD ) ); 
		}
	};
}


void Sys_SetRegKeyValueUnderRoot( HKEY rootKey, const char *pszSubKey, const char *pszElement, const char *pszValue )
{
	HKEY hKey;              // Handle of opened/created key
	ULONG dwDisposition;    // Type of key opening event

	// Create it if it doesn't exist.  (Create opens the key otherwise)
	LONG lResult = VCRHook_RegCreateKeyEx(
		rootKey,			// handle of open key 
		pszSubKey,			// address of name of subkey to open 
		0ul,				// DWORD ulOptions,	
		nullptr,			// Type of value
		REG_OPTION_NON_VOLATILE, // Store permanently in reg.
		KEY_ALL_ACCESS,		// REGSAM samDesired, // security access mask 
		nullptr,
		&hKey,				// Key we are creating
		&dwDisposition);    // Type of creation
	if (lResult != ERROR_SUCCESS)  // Failure
		return;
	
	RunCodeAtScopeExit(VCRHook_RegCloseKey(hKey));

	// Just Set the Values according to the defaults
	lResult = VCRHook_RegSetValueEx( hKey, pszElement, 0, REG_SZ, (CONST BYTE *)pszValue, static_cast<unsigned long>(strlen(pszValue)) + 1 ); 
}
#endif

void Sys_GetRegKeyValue( const char *pszSubKey, const char *pszElement, OUT_Z_CAP(nReturnLength) char *pszReturnString, int nReturnLength, const char *pszDefaultValue )
{
#if defined(_WIN32)
	Sys_GetRegKeyValueUnderRoot( HKEY_CURRENT_USER, pszSubKey, pszElement, pszReturnString, nReturnLength, pszDefaultValue );
#else
	//hushed AssertMsg( false, "Impl me" );
	// Copying a string to itself is both unnecessary and illegal.
	if ( pszReturnString != pszDefaultValue )
	{
		Q_strncpy( pszReturnString, pszDefaultValue, nReturnLength );
	}
#endif
}

void Sys_GetRegKeyValueInt( const char *pszSubKey, const char *pszElement, long *plReturnValue, long lDefaultValue)
{
#if defined(_WIN32)
	Sys_GetRegKeyValueUnderRootInt( HKEY_CURRENT_USER, pszSubKey, pszElement, plReturnValue, lDefaultValue );
#else
	//hushed AssertMsg( false, "Impl me" );
	*plReturnValue = lDefaultValue;
#endif
}

void Sys_SetRegKeyValue( const char *pszSubKey, const char *pszElement,	const char *pszValue )
{
#if defined(_WIN32)
	Sys_SetRegKeyValueUnderRoot( HKEY_CURRENT_USER, pszSubKey, pszElement, pszValue );
#else
	//hushed AssertMsg( false, "Impl me" );
#endif
}

#define SOURCE_ENGINE_APP_CLASS "Valve.Source"

void Sys_CreateFileAssociations( int count, FileAssociationInfo *list )
{
#if defined(_WIN32)
	char appname[ 512 ];

	Plat_GetModuleFilename( appname, sizeof( appname ) );
	Q_FixSlashes( appname );
	Q_strlower( appname );

	char quoted_appname_with_arg[ 512 ];
	V_sprintf_safe(quoted_appname_with_arg, "\"%s\" \"%%1\"", appname );
	char base_exe_name[ 256 ];
	Q_FileBase( appname, base_exe_name );
	Q_DefaultExtension( base_exe_name, ".exe" );

	// HKEY_CLASSES_ROOT/Valve.Source/shell/open/command == "u:\tf2\hl2.exe" "%1" quoted
	Sys_SetRegKeyValueUnderRoot( HKEY_CLASSES_ROOT, va( "%s\\shell\\open\\command", SOURCE_ENGINE_APP_CLASS ), "", quoted_appname_with_arg );
	// HKEY_CLASSES_ROOT/Applications/hl2.exe/shell/open/command == "u:\tf2\hl2.exe" "%1" quoted
	Sys_SetRegKeyValueUnderRoot( HKEY_CLASSES_ROOT, va( "Applications\\%s\\shell\\open\\command", base_exe_name ), "", quoted_appname_with_arg );

	char binding[32];
	for ( int i = 0; i < count ; i++ )
	{
		FileAssociationInfo *fa = &list[ i ];

		binding[0] = '\0';

		// Create file association for our .exe
		// HKEY_CLASSES_ROOT/.dem == "Valve.Source"
		Sys_GetRegKeyValueUnderRoot( HKEY_CLASSES_ROOT, fa->extension, "", binding, sizeof(binding), "" );
		if ( Q_isempty( binding ) )
		{
			Sys_SetRegKeyValueUnderRoot( HKEY_CLASSES_ROOT, fa->extension, "", SOURCE_ENGINE_APP_CLASS );
		}
	}
#endif
}

void Sys_TestSendKey( const char *pKey )
{
#if defined(_WIN32) && !defined(USE_SDL)
	int key = pKey[0];
	if ( pKey[0] == '\\' && pKey[1] == 'r' )
	{
		key = VK_RETURN;
	}

	HWND hWnd = static_cast<HWND>(game->GetMainWindow());
	PostMessageA( hWnd, WM_KEYDOWN, key, 0 );
	PostMessageA( hWnd, WM_KEYUP, key, 0 );
#endif
}

void Sys_OutputDebugString(const char *msg)
{
	Plat_DebugString( msg );
}


//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void UnloadEntityDLLs( void )
{
	// dimhotepus: Cleanup all and in reverse order.
	UnloadThisDll( g_GameDLL );

	sv_noclipduringpause = NULL;

	// dimhotepus: Clean game mod info.
	memset( &gmodinfo, 0, sizeof( modinfo_t ) );
}


static bool CheckCPUFMA3Technology( unsigned ecx )
{
	return ( ecx & (1U << 12U) ) != 0;
}

static bool CheckCPUCMPXCHG16BTechnology( unsigned ecx )
{
	return ( ecx & (1U << 13U) ) != 0;
}

static bool CheckCPUPOPCNTTechnology( unsigned ecx )
{
	return ( ecx & (1U << 23U) ) != 0;
}

static bool CheckCPUAESTechnology( unsigned ecx )
{
	return ( ecx & (1U << 25U) ) != 0;
}

static bool CheckCPUAVXTechnology( unsigned ecx )
{
	return ( ecx & (1U << 28U) ) != 0;
}

static bool CheckCPUF16CTechnology( unsigned ecx )
{
	return ( ecx & (1U << 29U) ) != 0;
}

CON_COMMAND( star_cpu, "Dump CPU stats" )
{
	const CPUInformation& pi{*GetCPUInformation()};

	// Compute Frequency in GHz:
	constexpr char frequence_denomination[]{"GHz"};
	const float frequency{pi.m_Speed / 1000'000'000.0f};

	char features[256];
	features[0] = '\0';

	if( pi.m_bMMX )
	{
		Q_strncat(features,
			MathLib_SSEEnabled() ? "MMX " : "(MMX) ",
			sizeof( features ) );
	}

	if( pi.m_b3DNow )
	{
		Q_strncat(features,
			MathLib_SSEEnabled() ? "3DNow " : "(3DNow) ",
			sizeof( features ) );
	}

	if( pi.m_bSSE )
	{
		Q_strncat(features,
			MathLib_SSEEnabled() ? "SSE " : "(SSE) ",
			sizeof( features ) );
	}

	if( pi.m_bSSE2 )
	{
		Q_strncat(features,
			MathLib_SSE2Enabled() ? "SSE2 " : "(SSE2) ",
			sizeof( features ) );
	}

	if (pi.m_bSSE3)
	{
		Q_strncat( features,
#ifdef _XM_SSE3_INTRINSICS_
			"SSE3 ",
#else
			"(SSE3) ",
#endif
			sizeof(features) );
	}

	if (pi.m_bSSSE3)
	{
		Q_strncat( features,
			"(SSSE3) ",
			sizeof(features) );
	}

	if (pi.m_bSSE4a)
	{
		Q_strncat( features,
			"(SSE4a) ",
			sizeof(features) );
	}

	if (pi.m_bSSE41)
	{
		Q_strncat( features,
#ifdef _XM_SSE4_INTRINSICS_
			"SSE4.1 ",
#else
			"(SSE4.1) ",
#endif
			sizeof(features) );
	}

	if (pi.m_bSSE42)
	{
		Q_strncat( features,
#ifdef _XM_SSE4_INTRINSICS_
			"SSE4.2 ",
#else
			"(SSE4.2) ",
#endif
			sizeof(features) );
	}
	
	if( CheckCPUAVXTechnology( pi.m_nFeatures[1]) )
		Q_strncat(features,
#ifdef _XM_AVX_INTRINSICS_
			"AVX ",
#else
			"(AVX) ",
#endif			
			sizeof( features ) );

	
	if( CheckCPUFMA3Technology(pi.m_nFeatures[1]) )
		Q_strncat(features,
#ifdef _XM_FMA3_INTRINSICS_
			"FMA3 ",
#else
			"(FMA3) ",
#endif
			sizeof( features ) );

	if( CheckCPUF16CTechnology( pi.m_nFeatures[1]) )
		Q_strncat(features,
#ifdef _XM_F16C_INTRINSICS_
			"F16C ",
#else
			"(F16C) ",
#endif
			sizeof( features ) );

	if( pi.m_bFCMOV )
		Q_strncat(features, "FCMOV ", sizeof( features ) );

	if( pi.m_bRDTSC )
		Q_strncat(features, "RDTSC ", sizeof( features ) );
	if( pi.m_bCMOV )
		Q_strncat(features, "CMOV ", sizeof( features ) );

	if( CheckCPUCMPXCHG16BTechnology( pi.m_nFeatures[1]) )
		Q_strncat(features, "CMPXCHG16B ", sizeof( features ) );
	if( CheckCPUPOPCNTTechnology( pi.m_nFeatures[1]) )
		Q_strncat(features, "POPCNT ", sizeof( features ) );
	if( CheckCPUAESTechnology( pi.m_nFeatures[1]) )
		Q_strncat(features, "AES ", sizeof( features ) );

	// Remove the trailing space.  There will always be one.
	features[Q_strlen(features)-1] = '\0';

	// Dump CPU information:
	if( pi.m_nLogicalProcessors != 1 )
	{
		char buffer[256];
		buffer[0] = '\0';
		if( pi.m_nPhysicalProcessors != pi.m_nLogicalProcessors )
		{
			Q_snprintf(buffer,
				sizeof( buffer ),
				" (%hhu physical)",
				pi.m_nPhysicalProcessors );
		}

		ConDMsg( "hardware: CPU %s, %hhu logical%s cores.\nFrequency: %.01f %s.\nFeatures: %s\n",
			pi.m_szProcessorBrand,
			pi.m_nLogicalProcessors,
			buffer,
			frequency,
			frequence_denomination,
			features
		);
		return;
	}

	ConDMsg( "hardware: CPU %s, 1 logical (1 physical) core.\nFrequency: %.01f %s.\nFeatures: %s\n",
		pi.m_szProcessorBrand,
		frequency,
		frequence_denomination,
		features
	);
}

CON_COMMAND( star_memory, "Dump RAM stats" )
{
#ifdef LINUX
	struct mallinfo memstats{ mallinfo( ) };
	ConDMsg( "hardware: RAM sbrk size: %s, Used: %s, #mallocs = %d\n",
		Q_pretifymem(memstats.arena, 2, true),
		Q_pretifymem(memstats.uordblks, 2, true),
		memstats.hblks );
#elif OSX
	struct mstats memstats{ mstats( ) };
	ConDMsg( "hardware: RAM available %s, Used: %s, #mallocs = %lu\n",
		Q_pretifymem(memstats.bytes_free, 2, true),
		Q_pretifymem(memstats.bytes_used, 2, true),
		memstats.chunks_used );
#else
	MEMORYSTATUSEX stat = { sizeof(stat), 0, 0, 0, 0, 0, 0, 0, 0 };
	if ( GlobalMemoryStatusEx( &stat ) )
	{
		ConDMsg( "hardware: RAM available: %s, Used: %s, Free: %s\n",
			Q_pretifymem(stat.ullTotalPhys, 2, true),
			Q_pretifymem(stat.ullTotalPhys - stat.ullAvailPhys, 2, true),
			Q_pretifymem(stat.ullAvailPhys, 2, true) );
	}
	else
	{
		Warning( "hardware: Unable to get RAM available: %s ",
			std::system_category().message( (int) ::GetLastError() ).c_str() );
	}

	ConDMsg( "hardware: Host dedicated RAM available: %s\n",
			Q_pretifymem(host_parms.memsize, 2, true) );
#endif
}

CON_COMMAND( star_gpu, "Dump GPU stats" )
{
	MaterialAdapterInfo_t info;
	materials->GetDisplayAdapterInfo( materials->GetCurrentAdapter(), info );
	char gpuInfo[ 2048 ];

	const char *dxlevel{ "N/A" };
	const char *gpuRamSize{ nullptr };
	if ( g_pMaterialSystemHardwareConfig )
	{
		dxlevel = COM_DXLevelToString( g_pMaterialSystemHardwareConfig->GetDXSupportLevel() ) ;
		gpuRamSize = Q_pretifymem(g_pMaterialSystemHardwareConfig->TextureMemorySize(), 2, true);
	}

	if (videomode)
	{
		Q_snprintf( gpuInfo, sizeof( gpuInfo ),
			"GPU %s, VRAM %s, DirectX level '%s', Viewport %d x %d",
			info.m_pDriverName,
			gpuRamSize,
			dxlevel ? dxlevel : "N/A",
			videomode->GetModeWidth(), videomode->GetModeHeight());
	}
	else
	{
		// Console mode.
		Q_snprintf( gpuInfo, sizeof( gpuInfo ),
			"GPU %s, VRAM %s, DirectX level '%s', no viewport",
			info.m_pDriverName[0] ? info.m_pDriverName : "N/A",
			gpuRamSize,
			dxlevel ? dxlevel : "N/A");
	}

	ConDMsg( "hardware: %s\n", gpuInfo );
}

CON_COMMAND( star_audio_render, "Dump audio render device stats" )
{
	if ( g_AudioDevice )
	{
		ConDMsg( "hardware: Audio renderer %s, %d channel(s), %d bits/sample, %d Hz\n",
			g_AudioDevice->DeviceName(), g_AudioDevice->DeviceChannels(),
			g_AudioDevice->DeviceSampleBits(), g_AudioDevice->DeviceDmaSpeed() );
	}
	else
	{
		ConDMsg( "hardware: Audio renderer N/A\n" );
	}
}

void DisplaySystemVersion(char *osversion, int maxlen);

CON_COMMAND( star_os, "Dump operating system stats" )
{
	char osversion[ 256 ];
	DisplaySystemVersion( osversion, sizeof( osversion ) );

	ConDMsg( "os: %s\n", osversion );
}

#if defined(WIN32)
static bool GetWindowsBuildInfo( OSVERSIONINFOEXW &version )
{
	version = {};
	version.dwOSVersionInfoSize = sizeof(version);

	using RtlGetVersionFn = LONG(WINAPI *)(OSVERSIONINFOW *);
	const HMODULE ntdll{ GetModuleHandleW(L"ntdll.dll") };
	if (!ntdll)
		return false;

	const auto rtlGetVersion =
		reinterpret_cast<RtlGetVersionFn>(
			GetProcAddress(ntdll, "RtlGetVersion"));

	return rtlGetVersion && rtlGetVersion(reinterpret_cast<OSVERSIONINFOW*>(&version)) == 0;
}
#endif

static const char *GetArchitectureName()
{
#if defined(PLATFORM_ARM_64)
	return "AArch64";
#elif defined(PLATFORM_ARM_32)
	return "ARM32";
#elif defined(PLATFORM_X86) && (PLATFORM_X86 == 64)
	return "x86-64";
#elif defined(PLATFORM_X86) && (PLATFORM_X86 == 32)
	return "x86";
#elif defined(PLATFORM_64BITS)
	return "64-bit";
#else
	return "N/A";
#endif
}

void DisplaySystemVersion(char *osversion, int maxlen)
{
	if (!osversion || maxlen <= 0)
		return;

	osversion[0] = '\0';

#if defined(WIN32)
	OSVERSIONINFOEXW osvi = {};
	if (!GetWindowsBuildInfo(osvi))
	{
		Q_snprintf(osversion, maxlen, "Windows N/A");
		return;
	}

	const char *name = "Windows";
	if (osvi.dwPlatformId == VER_PLATFORM_WIN32_NT)
	{
		if (osvi.dwMajorVersion == 6 && osvi.dwMinorVersion == 1)
			name = osvi.wProductType == VER_NT_WORKSTATION ? "Windows 7" : "Windows Server 2008 R2 ";
		else if (osvi.dwMajorVersion == 6 && osvi.dwMinorVersion == 2)
			name = osvi.wProductType == VER_NT_WORKSTATION ? "Windows 8" : "Windows Server 2012";
		else if (osvi.dwMajorVersion == 6 && osvi.dwMinorVersion == 3)
			name = osvi.wProductType == VER_NT_WORKSTATION ? "Windows 8.1" : "Windows Server 2012 R2";
		else if (osvi.dwMajorVersion == 10 && osvi.dwMinorVersion == 0)
			name = osvi.dwBuildNumber >= 22000
				? (osvi.wProductType == VER_NT_WORKSTATION ? "Windows 11+" : "Windows Server 2022+")
				: (osvi.wProductType == VER_NT_WORKSTATION ? "Windows 10" : "Windows Server 2016+");
		else if (osvi.dwMajorVersion == 6 && osvi.dwMinorVersion == 0)
			name = osvi.wProductType == VER_NT_WORKSTATION ? "Windows Vista" : "Windows Server 2008";
		else if (osvi.dwMajorVersion == 5 && osvi.dwMinorVersion == 1)
			name = "Windows XP";
		else if (osvi.dwMajorVersion == 5 && osvi.dwMinorVersion == 2)
			name = "Windows Server 2003";
	}
	else
	{
		name = "Windows (legacy)";
	}

	char servicePack[128] = {};
	if (osvi.szCSDVersion[0] != L'\0')
	{
		// Convert the service pack string for the narrow output buffer.
		WideCharToMultiByte(
			CP_UTF8, 0, osvi.szCSDVersion, -1,
			servicePack, sizeof(servicePack), nullptr, nullptr);
	}

	Q_snprintf(
		osversion,
		maxlen,
		"%s (Build %lu, version %lu.%lu%s%s) (%s) (admin: %s)",
		name,
		static_cast<unsigned long>(osvi.dwBuildNumber),
		static_cast<unsigned long>(osvi.dwMajorVersion),
		static_cast<unsigned long>(osvi.dwMinorVersion),
		servicePack[0] ? ", " : "",
		servicePack,
		GetArchitectureName(),
		Plat_IsUserAnAdmin() ? "yes" : "no");

#elif defined(OSX)
	char version[64] = {};
	size_t versionSize = sizeof(version);

	if (sysctlbyname("kern.osproductversion",
	                 version, &versionSize, nullptr, 0) != 0)
	{
		Q_snprintf(osversion, maxlen, "OSX version unavailable (%s)",
			GetArchitectureName());
		return;
	}

	Q_snprintf(
		osversion,
		maxlen,
		"OSX %s (%s) (super user: %s)",
		version,
		GetArchitectureName(),
		Plat_IsUserAnAdmin() ? "yes" : "no");

#elif defined(LINUX)
	struct utsname info = {};
	if (uname(&info) != 0)
	{
		Q_snprintf(osversion, maxlen, "Linux version unavailable (%s)",
			GetArchitectureName());
		return;
	}

	Q_snprintf(
		osversion,
		maxlen,
		"%s %s (%s) (super user: %s)",
		info.sysname,
		info.release,
		GetArchitectureName(),
		Plat_IsUserAnAdmin() ? "yes" : "no");
#else
	Q_snprintf(osversion, maxlen, "Unknown OS");
#endif
}