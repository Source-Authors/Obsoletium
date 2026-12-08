//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: A collection of utility classes to simplify file I/O, and
//			as much as possible contain portability problems. Here avoiding 
//			including windows.h.
//
//=============================================================================

#if defined(OSX)
#include <CoreServices/CoreServices.h>
#include <sys/types.h>
#include <dirent.h>
#include <sys/time.h>
#endif

// dimhotepus: ASYNC_FILEIO / <aio.h> were never used by anything in this file
// (and <aio.h> pulls librt on old glibc, is absent on Android < 26).

#if defined(_WIN32)
//#include <direct.h>
#include <io.h>
// unset to force to use stdio implementation 
#define WIN32_FILEIO

#else /* not defined (_WIN32) */
#include <utime.h>
#include <dirent.h>
#include <unistd.h> // for unlink
#include <climits> // defines PATH_MAX
// dimhotepus: <alloca.h>, <sys/fcntl.h>, <sys/statvfs.h>, <sched.h> unused
// (and <alloca.h> / <sys/fcntl.h> are not on every POSIX). int64 comes from
// tier0/basetypes.h, no local redefinition.
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#if defined(__linux__)
#include <sys/inotify.h>
#endif

#define _A_SUBDIR S_IFDIR

// FUTURE map _A_HIDDEN via checking filename against .*
#define _A_HIDDEN 0

// FUTURE check 'read only' by checking mode against S_IRUSR
#define _A_RDONLY 0

// no files under posix are 'system' or 'archive'
#define _A_SYSTEM 0
#define _A_ARCH   0

#endif 

#include "tier1/fileio.h"
#include "tier1/utlbuffer.h"
#include "tier1/strtools.h"
#include <cerrno>

#if defined( WIN32_FILEIO )
#include "winlite.h"
#endif

#if !defined(_WIN32)
#include "tier0/platform.h"  // Plat_FloatTime
#endif

//-----------------------------------------------------------------------------
// Purpose: Constructor from UTF8
//-----------------------------------------------------------------------------
CPathString::CPathString( const char *pchUTF8Path )
{
	// Need to first turn into an absolute path, so \\?\ pre-pended paths will be ok
	m_pchUTF8Path = new char[ MAX_UNICODE_PATH_IN_UTF8 ];
	m_pwchWideCharPathPrepended = nullptr;

	// First, convert to absolute path, which also does Q_FixSlashes for us.
	Q_MakeAbsolutePath( m_pchUTF8Path, MAX_UNICODE_PATH * 4, pchUTF8Path );

	// Second, fix any double slashes
	V_FixDoubleSlashes( m_pchUTF8Path );
}


//-----------------------------------------------------------------------------
// Purpose: Destructor
//-----------------------------------------------------------------------------
CPathString::~CPathString()
{
	if ( m_pwchWideCharPathPrepended )
	{
		delete[] m_pwchWideCharPathPrepended;
		m_pwchWideCharPathPrepended = nullptr;
	}

	if ( m_pchUTF8Path )
	{
		delete[] m_pchUTF8Path;
		m_pchUTF8Path = nullptr;
	}
}


//-----------------------------------------------------------------------------
// Purpose: Access UTF8 path
//-----------------------------------------------------------------------------
const char * CPathString::GetUTF8Path()
{
	return m_pchUTF8Path;
}


//-----------------------------------------------------------------------------
// Purpose: Gets wchar_t based path, with \\?\ pre-pended (allowing long paths 
// on Win32, should only be used with unicode extended path aware filesystem calls)
//-----------------------------------------------------------------------------
const wchar_t *CPathString::GetWCharPathPrePended()
{
	PopulateWCharPath();
	return m_pwchWideCharPathPrepended; 
}


//-----------------------------------------------------------------------------
// Purpose: Builds wchar path string
//-----------------------------------------------------------------------------
void CPathString::PopulateWCharPath()
{
	if ( m_pwchWideCharPathPrepended )
		return;

	// Check if the UTF8 path starts with \\, which on Win32 means it's a UNC path, and then needs a different prefix
	if ( m_pchUTF8Path[0] == '\\' && m_pchUTF8Path[1] == '\\' )
	{
		m_pwchWideCharPathPrepended = new wchar_t[MAX_UNICODE_PATH+8];
		Q_memcpy( m_pwchWideCharPathPrepended, L"\\\\?\\UNC\\", 8*sizeof(wchar_t) );
#ifdef DBGFLAG_ASSERT
		intp cchResult =
#endif
			Q_UTF8ToUnicode( m_pchUTF8Path+2, m_pwchWideCharPathPrepended+8, MAX_UNICODE_PATH*sizeof(wchar_t) );
		Assert( cchResult );

		// Be sure we NULL terminate within our allocated region incase Q_UTF8ToUnicode failed, though we're already in bad shape then.
		m_pwchWideCharPathPrepended[MAX_UNICODE_PATH+7] = 0;
	}
	else
	{
		m_pwchWideCharPathPrepended = new wchar_t[MAX_UNICODE_PATH+4];
		Q_memcpy( m_pwchWideCharPathPrepended, L"\\\\?\\", 4*sizeof(wchar_t) );
#ifdef DBGFLAG_ASSERT
		intp cchResult =
#endif
			Q_UTF8ToUnicode( m_pchUTF8Path, m_pwchWideCharPathPrepended+4, MAX_UNICODE_PATH*sizeof(wchar_t) );
		Assert( cchResult );

		// Be sure we NULL terminate within our allocated region incase Q_UTF8ToUnicode failed, though we're already in bad shape then.
		m_pwchWideCharPathPrepended[MAX_UNICODE_PATH+3] = 0;
	}
}

#ifdef WIN32
struct DirWatcherOverlapped : public OVERLAPPED
{
	CDirWatcher *m_pDirWatcher;
};
#endif

#if defined(WIN32)
// a buffer full of file names
// dimhotepus: Only ReadDirectoryChangesW uses it.
static constexpr int k_cubDirWatchBufferSize = 8 * 1024;
#endif
#if !defined(_PS3) && !defined(_X360)

#if !defined(WIN32) && !defined(OSX)
// dimhotepus: Linux / Android / FreeBSD / iOS had no directory watcher at all
// (Assert "Impl me"). Linux and Android use inotify (one watch per directory,
// recursive like Win32 ReadDirectoryChangesW( bWatchSubtree = TRUE )); other
// POSIX systems poll a (mtime, size, inode) snapshot at most once a second.
// State lives in m_hFile, so CDirWatcher layout / ABI is unchanged.
namespace
{

struct S1_FileStamp
{
	time_t mtime;
	off_t size;
	ino_t ino;

	bool operator==( const S1_FileStamp &o ) const { return mtime == o.mtime && size == o.size && ino == o.ino; }
	bool operator!=( const S1_FileStamp &o ) const { return !( *this == o ); }
};

struct S1_DirWatchState
{
	std::string base;
#if defined(__linux__)
	int fd{ -1 };
	std::unordered_map<int, std::string> wds;
#endif
	std::unordered_map<std::string, S1_FileStamp> snapshot;
	double nextScanTime{ 0.0 };
};

std::string S1_JoinRel( const std::string &dir, const char *name )
{
	return dir.empty() ? std::string{ name } : dir + '/' + name;
}

// Calls fn( relPath, stat ) for every entry under base/rel, recursively.
// Symlinks are not followed (lstat), so cycles are impossible.
template<typename Fn>
void S1_WalkDir( const std::string &base, const std::string &rel, Fn &&fn )
{
	const std::string full = rel.empty() ? base : base + '/' + rel;
	DIR *dir = opendir( full.c_str() );
	if ( !dir )
		return;

	while ( const dirent *entry = readdir( dir ) )
	{
		if ( !strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." ) )
			continue;

		const std::string childRel = S1_JoinRel( rel, entry->d_name );
		struct stat st;
		if ( lstat( ( base + '/' + childRel ).c_str(), &st ) != 0 )
			continue;

		fn( childRel, st );
		if ( S_ISDIR( st.st_mode ) )
			S1_WalkDir( base, childRel, fn );
	}
	closedir( dir );
}

std::unordered_map<std::string, S1_FileStamp> S1_TakeSnapshot( const std::string &base )
{
	std::unordered_map<std::string, S1_FileStamp> snapshot;
	S1_WalkDir( base, std::string{}, [&]( const std::string &rel, const struct stat &st )
	{
		snapshot.emplace( rel, S1_FileStamp{ st.st_mtime, st.st_size, st.st_ino } );
	} );
	return snapshot;
}

#if defined(__linux__)
constexpr uint32_t k_S1InotifyMask = IN_MODIFY | IN_CLOSE_WRITE | IN_CREATE | IN_DELETE |
	IN_MOVED_FROM | IN_MOVED_TO | IN_ONLYDIR | IN_DONT_FOLLOW;

// pExisting (optional) receives entries already inside rel. Directory created after the watch started can get
// files before its own watch is added (events are pumped lazily), those would be lost otherwise.
void S1_AddWatchRecursive( S1_DirWatchState &state, const std::string &rel, std::vector<std::string> *pExisting = nullptr )
{
	const std::string full = rel.empty() ? state.base : state.base + '/' + rel;
	const int wd = inotify_add_watch( state.fd, full.c_str(), k_S1InotifyMask );
	if ( wd < 0 )
		return;
	state.wds[wd] = rel;

	S1_WalkDir( state.base, rel, [&]( const std::string &childRel, const struct stat &st )
	{
		if ( pExisting )
			pExisting->push_back( childRel );

		if ( S_ISDIR( st.st_mode ) )
		{
			const std::string childFull = state.base + '/' + childRel;
			const int childWd = inotify_add_watch( state.fd, childFull.c_str(), k_S1InotifyMask );
			if ( childWd >= 0 )
				state.wds[childWd] = childRel;
		}
	} );
}
#endif

}  // namespace

class CDirWatcherFriend
{
public:
	static S1_DirWatchState *State( CDirWatcher *w ) { return static_cast<S1_DirWatchState *>( w->m_hFile ); }

	static void Destroy( CDirWatcher *w )
	{
		S1_DirWatchState *state = State( w );
		if ( !state )
			return;
#if defined(__linux__)
		if ( state->fd >= 0 )
			close( state->fd );
#endif
		delete state;
		w->m_hFile = nullptr;
	}

	static void Start( CDirWatcher *w, const char *pchAbsDir )
	{
		Destroy( w );

		auto *state = new S1_DirWatchState;
		state->base = pchAbsDir;
		// Normalize: no trailing slash (except root).
		while ( state->base.size() > 1 && state->base.back() == '/' )
			state->base.pop_back();
		w->m_hFile = state;

#if defined(__linux__)
		state->fd = inotify_init1( IN_NONBLOCK | IN_CLOEXEC );
		if ( state->fd >= 0 )
		{
			S1_AddWatchRecursive( *state, std::string{} );
			return;
		}
		// inotify unavailable (seccomp / limits): fall back to polling.
#endif
		state->snapshot = S1_TakeSnapshot( state->base );
		state->nextScanTime = Plat_FloatTime() + 1.0;
	}

	static void Pump( CDirWatcher *w )
	{
		S1_DirWatchState *state = State( w );
		if ( !state )
			return;

#if defined(__linux__)
		if ( state->fd >= 0 )
		{
			alignas( inotify_event ) char buf[ 16 * 1024 ];
			for ( ;; )
			{
				const ssize_t len = read( state->fd, buf, sizeof( buf ) );
				if ( len <= 0 )
					break;  // EAGAIN: drained.

				for ( ssize_t off = 0; off + static_cast<ssize_t>( sizeof( inotify_event ) ) <= len; )
				{
					inotify_event ev;
					memcpy( &ev, buf + off, sizeof( ev ) );
					const char *name = buf + off + sizeof( inotify_event );
					off += static_cast<ssize_t>( sizeof( inotify_event ) + ev.len );

					if ( ev.mask & IN_IGNORED )
					{
						state->wds.erase( ev.wd );
						continue;
					}

					const auto it = state->wds.find( ev.wd );
					if ( it == state->wds.end() || ev.len == 0 || !name[0] )
						continue;

					const std::string rel = S1_JoinRel( it->second, name );
					w->AddFileToChangeList( rel.c_str() );

					if ( ( ev.mask & IN_ISDIR ) && ( ev.mask & ( IN_CREATE | IN_MOVED_TO ) ) )
					{
						// dimhotepus: Report what was created inside new dir before its watch existed.
						std::vector<std::string> existing;
						S1_AddWatchRecursive( *state, rel, &existing );
						for ( const auto &e : existing )
							w->AddFileToChangeList( e.c_str() );
					}
				}
			}
			return;
		}
#endif

		const double now = Plat_FloatTime();
		if ( now < state->nextScanTime )
			return;
		state->nextScanTime = now + 1.0;

		auto snapshot = S1_TakeSnapshot( state->base );
		for ( const auto &[rel, stamp] : snapshot )
		{
			const auto it = state->snapshot.find( rel );
			if ( it == state->snapshot.end() || it->second != stamp )
				w->AddFileToChangeList( rel.c_str() );
		}
		for ( const auto &[rel, stamp] : state->snapshot )
		{
			if ( snapshot.find( rel ) == snapshot.end() )
				w->AddFileToChangeList( rel.c_str() );
		}
		state->snapshot = std::move( snapshot );
	}
};
#endif // !WIN32 && !OSX

//-----------------------------------------------------------------------------
// Purpose: directory watching
//-----------------------------------------------------------------------------
CDirWatcher::CDirWatcher()
{
	// dimhotepus: Win32 dtor compared against INVALID_HANDLE_VALUE, so a never
	// started watcher did CancelIo / CloseHandle( nullptr ). Use one sentinel.
#ifdef WIN32
	m_hFile = INVALID_HANDLE_VALUE;
#else
	m_hFile = nullptr;
#endif
	m_pOverlapped = nullptr;
	m_pFileInfo = nullptr;
#ifdef OSX
	m_WatcherStream = 0;
#endif
}


//-----------------------------------------------------------------------------
// Purpose: directory watching
//-----------------------------------------------------------------------------
CDirWatcher::~CDirWatcher()
{
#ifdef WIN32
	if ( m_pOverlapped )
	{
		// mark the overlapped structure as gone
		auto *pDirWatcherOverlapped = (DirWatcherOverlapped *)m_pOverlapped;
		pDirWatcherOverlapped->m_pDirWatcher = nullptr;
	}

	if ( m_hFile != INVALID_HANDLE_VALUE )
	{
		// make sure we flush any pending I/O's on the handle
		::CancelIo( m_hFile );
		::SleepEx( 0, TRUE );
		// close the handle
		::CloseHandle( m_hFile );
		m_hFile = INVALID_HANDLE_VALUE;
	}
#elif defined(OSX)
	if ( m_WatcherStream )
	{
		FSEventStreamStop( (FSEventStreamRef)m_WatcherStream );
		FSEventStreamInvalidate( (FSEventStreamRef)m_WatcherStream );
		FSEventStreamRelease( (FSEventStreamRef)m_WatcherStream );		
		m_WatcherStream = 0;
	}
#else
	CDirWatcherFriend::Destroy( this );
#endif
	free( m_pFileInfo );
	free( m_pOverlapped );
}


#ifdef WIN32
//-----------------------------------------------------------------------------
// Purpose: callback watch
//			gets called on the same thread whenever a SleepEx() occurs
//-----------------------------------------------------------------------------
class CDirWatcherFriend
{
public:
	static void WINAPI DirWatchCallback( DWORD dwErrorCode, DWORD dwNumberOfBytesTransfered, OVERLAPPED *pOverlapped )
	{
		auto *pDirWatcherOverlapped = (DirWatcherOverlapped *)pOverlapped;

		// see if we've been cancelled
		if ( !pDirWatcherOverlapped->m_pDirWatcher )
			return;

		// dimhotepus: Cancelled / failed I/O: do not parse stale buffer.
		if ( dwErrorCode == ERROR_OPERATION_ABORTED )
			return;

		// parse and pass back
		// dimhotepus: Was "> sizeof(FILE_NOTIFY_INFORMATION)", which dropped a single
		// event for a one-character file name (record is exactly that size).
		if ( dwErrorCode == ERROR_SUCCESS && dwNumberOfBytesTransfered >= offsetof(FILE_NOTIFY_INFORMATION, FileName) )
		{
			auto *pFileNotifyInformation = (FILE_NOTIFY_INFORMATION *)pDirWatcherOverlapped->m_pDirWatcher->m_pFileInfo;
			do 
			{
				// null terminate the string and turn it to UTF-8
				int cNumWChars = pFileNotifyInformation->FileNameLength / sizeof(wchar_t);
				auto *pwchT = new wchar_t[cNumWChars + 1];
				memcpy( pwchT, pFileNotifyInformation->FileName, pFileNotifyInformation->FileNameLength );
				pwchT[cNumWChars] = 0;
				CStrAutoEncode strAutoEncode( pwchT );

				// add it to our list
				pDirWatcherOverlapped->m_pDirWatcher->AddFileToChangeList( strAutoEncode.ToString() );
				delete[] pwchT;
				if ( pFileNotifyInformation->NextEntryOffset == 0 )
					break;

				// move to the next file
				pFileNotifyInformation = (FILE_NOTIFY_INFORMATION *)(((byte*)pFileNotifyInformation) + pFileNotifyInformation->NextEntryOffset);
			} while ( true );
		}


		// watch again
		pDirWatcherOverlapped->m_pDirWatcher->PostDirWatch();
	}
};
#elif defined(OSX)
void CheckDirectoryForChanges( const char *path_buff, CDirWatcher *pDirWatch, bool bRecurse )
{
	DIR *dir = opendir(path_buff);
	// dimhotepus: Directory may be gone by the time event is delivered.
	if ( !dir )
		return;
	// dimhotepus: Was char[MAX_PATH] (260) written with snprintf( ..., PATH_MAX )
	// (1024): stack buffer overflow on long paths.
	char fullpath[PATH_MAX];
	struct dirent *dirent;
	struct timespec ts = { 0, 0 };
	bool bTimeSet = false;
	
	while ( (dirent = readdir(dir)) != NULL ) 
	{
		if (strcmp(dirent->d_name, ".") == 0 || strcmp(dirent->d_name, "..") == 0)
			continue;
		
		snprintf( fullpath, sizeof(fullpath), "%s/%s", path_buff, dirent->d_name );
		
		struct stat    st;
		if (lstat(fullpath, &st) != 0)
			continue;
		
		if ( S_ISDIR(st.st_mode) && bRecurse )
		{
			CheckDirectoryForChanges( fullpath, pDirWatch, bRecurse );
		}
		else if ( st.st_mtimespec.tv_sec > pDirWatch->m_modTime.tv_sec ||
				 ( st.st_mtimespec.tv_sec == pDirWatch->m_modTime.tv_sec && st.st_mtimespec.tv_nsec > pDirWatch->m_modTime.tv_nsec ) )
		{
			ts = st.st_mtimespec;
			bTimeSet = true;
			// the win32 size only sends up the dir relative to the watching dir, so replicate that here
			pDirWatch->AddFileToChangeList( fullpath + pDirWatch->m_BaseDir.Length() + 1 );
		}
	}

	if ( bTimeSet )
		pDirWatch->m_modTime = ts;
	closedir(dir);	
}

static void fsevents_callback( ConstFSEventStreamRef streamRef, void *clientCallBackInfo, size_t numEvents,void *eventPaths, 
							  const FSEventStreamEventFlags eventMasks[], const FSEventStreamEventId eventIDs[] )
{
    char  path_buff[PATH_MAX];
	for (size_t i=0; i < numEvents; i++)
	{
		char **paths = (char **)eventPaths;
		
		// dimhotepus: strcpy could overflow, empty path read path_buff[-1].
        V_strncpy(path_buff, paths[i], sizeof(path_buff));
        intp len = V_strlen(path_buff);
        if (len > 0 && path_buff[len-1] == '/')
		{
            // chop off a trailing slash
            path_buff[--len] = '\0';
        }
		
		bool bRecurse = false;
		
        if (eventMasks[i] & kFSEventStreamEventFlagMustScanSubDirs
			|| eventMasks[i] & kFSEventStreamEventFlagUserDropped
			|| eventMasks[i] & kFSEventStreamEventFlagKernelDropped) 
		{
            bRecurse = true;
        } 
		
		CDirWatcher *pDirWatch = (CDirWatcher *)clientCallBackInfo;
		// make sure its in our subdir
		if ( !V_strnicmp( path_buff, pDirWatch->m_BaseDir.String(), pDirWatch->m_BaseDir.Length() ) )
			CheckDirectoryForChanges( path_buff, pDirWatch, bRecurse );
    }
}




#endif

//-----------------------------------------------------------------------------
// Purpose: only one directory can be watched at a time
//-----------------------------------------------------------------------------
void CDirWatcher::SetDirToWatch( const char *pchDir )
{
	if ( !pchDir || !*pchDir )
		return;
	
	CPathString strPath( pchDir );
#ifdef WIN32
	// dimhotepus: Watching another directory leaked the previous handle and buffers.
	if ( m_hFile != INVALID_HANDLE_VALUE )
	{
		if ( m_pOverlapped )
			static_cast<DirWatcherOverlapped *>( m_pOverlapped )->m_pDirWatcher = nullptr;
		::CancelIo( m_hFile );
		::SleepEx( 0, TRUE );
		::CloseHandle( m_hFile );
		m_hFile = INVALID_HANDLE_VALUE;
	}

	// open the directory
	m_hFile = ::CreateFileW( strPath.GetWCharPathPrePended(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_BACKUP_SEMANTICS, nullptr );
	// dimhotepus: Posting a watch on INVALID_HANDLE_VALUE.
	if ( m_hFile == INVALID_HANDLE_VALUE )
	{
		Warning( "CDirWatcher: unable to watch '%s'.\n", strPath.GetUTF8Path() );
		return;
	}

	// create our buffers (reused when watching another directory)
	if ( !m_pFileInfo )
		m_pFileInfo = malloc( k_cubDirWatchBufferSize );
	if ( !m_pOverlapped )
		m_pOverlapped = malloc( sizeof( DirWatcherOverlapped ) );

	// post a watch
	PostDirWatch();
#elif defined(OSX)
	// dimhotepus: Path is UTF-8, not MacRoman (non-ASCII dirs were mangled).
	CFStringRef mypath = CFStringCreateWithCString( NULL, strPath.GetUTF8Path(), kCFStringEncodingUTF8 );
	if ( !mypath )
	{
		Assert( !"Failed to CFStringCreateWithCString watcher path" );
		return;
	}
	
    CFArrayRef pathsToWatch = CFArrayCreate(NULL, (const void **)&mypath, 1, NULL);
    FSEventStreamContext callbackInfo = {0, this, NULL, NULL, NULL};
    CFAbsoluteTime latency = 1.0; // Latency in seconds

    m_WatcherStream = (void *)FSEventStreamCreate(NULL,
								 &fsevents_callback,
								 &callbackInfo,
								 pathsToWatch,
								 kFSEventStreamEventIdSinceNow, 
								 latency,
								 kFSEventStreamCreateFlagNoDefer
								 );
	
    FSEventStreamScheduleWithRunLoop( (FSEventStreamRef)m_WatcherStream, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
	CFRelease(pathsToWatch );
	CFRelease( mypath );
	
	FSEventStreamStart( (FSEventStreamRef)m_WatcherStream );

	char szFullPath[MAX_PATH];
	Q_MakeAbsolutePath( szFullPath, sizeof(szFullPath), pchDir );
	m_BaseDir = szFullPath;
	
	struct timeval tv;
	gettimeofday( &tv, NULL );
	TIMEVAL_TO_TIMESPEC( &tv, &m_modTime );
		
#else
	CDirWatcherFriend::Start( this, strPath.GetUTF8Path() );
#endif
}


#ifdef WIN32
//-----------------------------------------------------------------------------
// Purpose: used by callback functions to push a file onto the list
//-----------------------------------------------------------------------------
void CDirWatcher::PostDirWatch()
{
	memset( m_pOverlapped, 0, sizeof(DirWatcherOverlapped) );
	auto *pDirWatcherOverlapped = (DirWatcherOverlapped *)m_pOverlapped;
	pDirWatcherOverlapped->m_pDirWatcher = this;

	DWORD dwBytes;
	::ReadDirectoryChangesW( m_hFile, m_pFileInfo, k_cubDirWatchBufferSize, TRUE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME, &dwBytes, (OVERLAPPED *)m_pOverlapped, &CDirWatcherFriend::DirWatchCallback );
}
#endif


//-----------------------------------------------------------------------------
// Purpose: used by callback functions to push a file onto the list
//-----------------------------------------------------------------------------
void CDirWatcher::AddFileToChangeList( const char *pchFile )
{
	// make sure it isn't already in the list
	FOR_EACH_LL( m_listChangedFiles, i )
	{
		if ( V_strieq( m_listChangedFiles[i], pchFile ) )
			return;
	}

	m_listChangedFiles.AddToTail( pchFile );
}


//-----------------------------------------------------------------------------
// Purpose: retrieve any changes
//-----------------------------------------------------------------------------
bool CDirWatcher::GetChangedFile( CUtlString *psFile )
{
#ifdef WIN32
	// this will trigger any pending directory reads
	// this does get hit other places in the code; so the callback can happen at any time
	::SleepEx( 0, TRUE );
#elif !defined(OSX)
	CDirWatcherFriend::Pump( this );
#endif

	if ( !m_listChangedFiles.Count() )
		return false;

	*psFile = m_listChangedFiles[m_listChangedFiles.Head()];
	m_listChangedFiles.Remove( m_listChangedFiles.Head() );
	return true;
}



#ifdef DBGFLAG_VALIDATE
void CDirWatcher::Validate( CValidator &validator, const char *pchName )
{
	VALIDATE_SCOPE();

	validator.ClaimMemory( m_pOverlapped );
	validator.ClaimMemory( m_pFileInfo );
	ValidateObj( m_listChangedFiles );
	FOR_EACH_LL( m_listChangedFiles, i )
	{
		ValidateObj( m_listChangedFiles[i] );
	}
}
#endif

#endif // _PS3 || _X360