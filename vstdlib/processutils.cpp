//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//===========================================================================//

#if !defined( _X360 )
#include "winlite.h"
#endif

#include <system_error>
#include "vstdlib/iprocessutils.h"
#include "tier1/utllinkedlist.h"
#include "tier1/utlstring.h"
#include "tier1/utlbuffer.h"
#include "tier1/tier1.h"

//-----------------------------------------------------------------------------
// At the moment, we can only run one process at a time 
//-----------------------------------------------------------------------------
class CProcessUtils final : public CTier1AppSystem< IProcessUtils >
{
	using BaseClass = CTier1AppSystem<IProcessUtils>;

public:
	CProcessUtils() : BaseClass( false ) {}

	// Inherited from IAppSystem
	InitReturnVal_t Init() override;
	void Shutdown() override;

	// Inherited from IProcessUtils
	ProcessHandle_t StartProcess( const char *pCommandLine, bool bConnectStdPipes ) override;
	ProcessHandle_t StartProcess( int argc, const char **argv, bool bConnectStdPipes ) override;
	void CloseProcess( ProcessHandle_t hProcess ) override;
	void AbortProcess( ProcessHandle_t hProcess ) override;
	bool IsProcessComplete( ProcessHandle_t hProcess ) override;
	void WaitUntilProcessCompletes( ProcessHandle_t hProcess ) override;
	intp SendProcessInput( ProcessHandle_t hProcess, char *pBuf, intp nBufLen ) override;
	intp GetProcessOutputSize( ProcessHandle_t hProcess ) override;
	intp GetProcessOutput( ProcessHandle_t hProcess, char *pBuf, intp nBufLen ) override;
	int GetProcessExitCode( ProcessHandle_t hProcess ) override;

private:
	struct ProcessInfo_t
	{
		HANDLE m_hChildStdinRd;
		HANDLE m_hChildStdinWr;
		HANDLE m_hChildStdoutRd;
		HANDLE m_hChildStdoutWr;
		HANDLE m_hChildStderrWr;
		HANDLE m_hProcess;
		HANDLE m_hThread;
		CUtlString m_CommandLine;
		CUtlBuffer m_ProcessOutput;
	};

	// Returns the last error that occurred
	template<intp size>
	char *GetErrorString( char (&pBuf)[size] )
	{
		const std::string error{std::system_category().message( ::GetLastError() )};
		const size_t index{error.find('\r')};
		if ( index != std::string::npos )
		{
			const std::string substr{error.substr( 0, std::max( index, static_cast<size_t>(1) ) - 1 )};
			V_strcpy_safe( pBuf, substr.c_str() );
			return pBuf;
		}
		V_strcpy_safe( pBuf, error.c_str() );
		return pBuf;
	}

	// creates the process, adds it to the list and writes the windows HANDLE into info.m_hProcess
	ProcessHandle_t CreateProcess( ProcessInfo_t &info, bool bConnectStdPipes );

	// Shuts down the process handle
	void ShutdownProcess( ProcessHandle_t hProcess );

	// dimhotepus: Closes handle once and marks it invalid.
	static void CloseValidHandle( HANDLE &h )
	{
		if ( h != INVALID_HANDLE_VALUE && h != nullptr )
		{
			CloseHandle( h );
		}
		h = INVALID_HANDLE_VALUE;
	}

	// Methods used to read	output back from a process
	intp GetActualProcessOutputSize( ProcessHandle_t hProcess );
	intp GetActualProcessOutput( ProcessHandle_t hProcess, char *pBuf, intp nBufLen );

	CUtlFixedLinkedList< ProcessInfo_t >	m_Processes;
	ProcessHandle_t m_hCurrentProcess{PROCESS_HANDLE_INVALID};
	bool m_bInitialized{false};
};


//-----------------------------------------------------------------------------
// Purpose: singleton accessor
//-----------------------------------------------------------------------------
static CProcessUtils s_ProcessUtils;
EXPOSE_SINGLE_INTERFACE_GLOBALVAR( CProcessUtils, IProcessUtils, PROCESS_UTILS_INTERFACE_VERSION, s_ProcessUtils );


//-----------------------------------------------------------------------------
// Initialize, shutdown process system
//-----------------------------------------------------------------------------
InitReturnVal_t CProcessUtils::Init()
{
	InitReturnVal_t nRetVal = BaseClass::Init();
	if ( nRetVal != INIT_OK )
		return nRetVal;

	m_bInitialized = true;
	m_hCurrentProcess = PROCESS_HANDLE_INVALID;
	return INIT_OK;
}

void CProcessUtils::Shutdown()
{
	Assert( m_bInitialized );
	Assert( m_Processes.Count() == 0 );
	if ( m_Processes.Count() != 0 )
	{
		AbortProcess( m_hCurrentProcess );
	}
	m_bInitialized = false;
	return BaseClass::Shutdown();
}

ProcessHandle_t CProcessUtils::CreateProcess( ProcessInfo_t &info, bool bConnectStdPipes )
{
	// dimhotepus: Value-initialize all fields (was partial aggregate init, -Wmissing-field-initializers).
	STARTUPINFO si = {};
	si.cb = sizeof(si);
	if ( bConnectStdPipes )
	{
		si.dwFlags = STARTF_USESTDHANDLES | STARTF_UNTRUSTEDSOURCE;
		si.hStdInput = info.m_hChildStdinRd;
		si.hStdError = info.m_hChildStderrWr;
		si.hStdOutput = info.m_hChildStdoutWr;
	}

	PROCESS_INFORMATION pi;
	if ( ::CreateProcess( nullptr, info.m_CommandLine.GetForModify(), nullptr, nullptr, TRUE, DETACHED_PROCESS, nullptr, nullptr, &si, &pi ) )
	{
		info.m_hProcess = pi.hProcess;
		info.m_hThread = pi.hThread;
		m_hCurrentProcess = m_Processes.AddToTail( info );
		return m_hCurrentProcess;
	}

	char buf[ 512 ];
	// dimhotepus: Adjust error message to drop "Windows gave the error message"
	Warning( "Could not execute the command %s:\"%s\"\n",
		info.m_CommandLine.Get(), GetErrorString( buf ) );

	return PROCESS_HANDLE_INVALID;
}

//-----------------------------------------------------------------------------
// Options for compilation
//-----------------------------------------------------------------------------
ProcessHandle_t CProcessUtils::StartProcess( const char *pCommandLine, bool bConnectStdPipes )
{
	Assert( m_bInitialized );

	// NOTE: For the moment, we can only run one process at a time
	// although in the future, I expect to have a process queue.
	if ( m_hCurrentProcess != PROCESS_HANDLE_INVALID )
	{
		WaitUntilProcessCompletes( m_hCurrentProcess ); 
	}

	ProcessInfo_t info;
	info.m_CommandLine = pCommandLine;

	if ( !bConnectStdPipes )
	{
		info.m_hChildStderrWr = INVALID_HANDLE_VALUE;
		info.m_hChildStdinRd = info.m_hChildStdinWr = INVALID_HANDLE_VALUE;
		info.m_hChildStdoutRd = info.m_hChildStdoutWr = INVALID_HANDLE_VALUE;

		return CreateProcess( info, false );
	}

    SECURITY_ATTRIBUTES saAttr = {}; 

    // Set the bInheritHandle flag so pipe handles are inherited.
	saAttr.nLength = sizeof(SECURITY_ATTRIBUTES); 
    saAttr.bInheritHandle = TRUE; 
    saAttr.lpSecurityDescriptor = nullptr; 
 
	// dimhotepus: Every pipe handle was closed by RunCodeAtScopeExit when StartProcess returned, including
	// the parent ends kept in m_Processes: output was read from closed handles and ShutdownProcess closed
	// them again (closing whatever reused those values). Now on failure all created handles are closed,
	// on success only the child ends (the child has its own copies), parent ends live until ShutdownProcess.
	const auto CloseAll = [&info]()
	{
		CloseValidHandle( info.m_hChildStdoutRd );
		CloseValidHandle( info.m_hChildStdoutWr );
		CloseValidHandle( info.m_hChildStdinRd );
		CloseValidHandle( info.m_hChildStdinWr );
		CloseValidHandle( info.m_hChildStderrWr );
	};

	info.m_hChildStderrWr = INVALID_HANDLE_VALUE;
	info.m_hChildStdinRd = info.m_hChildStdinWr = INVALID_HANDLE_VALUE;
	info.m_hChildStdoutRd = info.m_hChildStdoutWr = INVALID_HANDLE_VALUE;

	// Create a pipe for the child's STDOUT.
	if ( !CreatePipe( &info.m_hChildStdoutRd, &info.m_hChildStdoutWr, &saAttr, 0 ) )
	{
		info.m_hChildStdoutRd = info.m_hChildStdoutWr = INVALID_HANDLE_VALUE;
		return PROCESS_HANDLE_INVALID;
	}

	if ( !CreatePipe( &info.m_hChildStdinRd, &info.m_hChildStdinWr, &saAttr, 0 ) )
	{
		info.m_hChildStdinRd = info.m_hChildStdinWr = INVALID_HANDLE_VALUE;
		CloseAll();
		return PROCESS_HANDLE_INVALID;
	}

	if ( !DuplicateHandle( GetCurrentProcess(), info.m_hChildStdoutWr, GetCurrentProcess(), 
		&info.m_hChildStderrWr, 0, TRUE, DUPLICATE_SAME_ACCESS ) )
	{
		info.m_hChildStderrWr = INVALID_HANDLE_VALUE;
		CloseAll();
		return PROCESS_HANDLE_INVALID;
	}

	// dimhotepus: Parent ends must not be inherited, else the child keeps its own stdout read / stdin write
	// ends open and never sees EOF on stdin.
	SetHandleInformation( info.m_hChildStdoutRd, HANDLE_FLAG_INHERIT, 0 );
	SetHandleInformation( info.m_hChildStdinWr, HANDLE_FLAG_INHERIT, 0 );

//		_setmode( info.m_hChildStdoutRd, _O_TEXT );
//		_setmode( info.m_hChildStdoutWr, _O_TEXT );
//		_setmode( info.m_hChildStderrWr, _O_TEXT );

	ProcessHandle_t hProcess = CreateProcess( info, true );
	if ( hProcess == PROCESS_HANDLE_INVALID )
	{
		CloseAll();
		return PROCESS_HANDLE_INVALID;
	}

	// Child ends are duplicated into the child now. Closing them here lets reads see EOF when it exits.
	ProcessInfo_t &stored = m_Processes[hProcess];
	CloseValidHandle( stored.m_hChildStdoutWr );
	CloseValidHandle( stored.m_hChildStdinRd );
	CloseValidHandle( stored.m_hChildStderrWr );
	return hProcess;
}


//-----------------------------------------------------------------------------
// Start up a process
//-----------------------------------------------------------------------------
ProcessHandle_t CProcessUtils::StartProcess( int argc, const char **argv, bool bConnectStdPipes )
{
	CUtlString commandLine;
	for ( int i = 0; i < argc; ++i )
	{
		commandLine += argv[i];
		if ( i != argc-1 )
		{
			commandLine += " ";
		}
	}
	return StartProcess( commandLine.Get(), bConnectStdPipes );
}


//-----------------------------------------------------------------------------
// Shuts down the process handle
//-----------------------------------------------------------------------------
void CProcessUtils::ShutdownProcess( ProcessHandle_t hProcess )
{
	ProcessInfo_t& info = m_Processes[hProcess];
	// dimhotepus: Skip already closed / never created handles.
	CloseValidHandle( info.m_hChildStderrWr );
	CloseValidHandle( info.m_hChildStdinRd );
	CloseValidHandle( info.m_hChildStdinWr );
	CloseValidHandle( info.m_hChildStdoutRd );
	CloseValidHandle( info.m_hChildStdoutWr );
	CloseValidHandle( info.m_hProcess );
	CloseValidHandle( info.m_hThread );

	// dimhotepus: Forget current process, else IsProcessComplete / Wait used removed slot.
	if ( m_hCurrentProcess == hProcess )
	{
		m_hCurrentProcess = PROCESS_HANDLE_INVALID;
	}

	m_Processes.Remove( hProcess );
}


//-----------------------------------------------------------------------------
// Closes the process
//-----------------------------------------------------------------------------
void CProcessUtils::CloseProcess( ProcessHandle_t hProcess )
{
	Assert( m_bInitialized );
	if ( hProcess != PROCESS_HANDLE_INVALID )
	{
		WaitUntilProcessCompletes( hProcess );
		ShutdownProcess( hProcess );
	}
}


//-----------------------------------------------------------------------------
// Aborts the process
//-----------------------------------------------------------------------------
void CProcessUtils::AbortProcess( ProcessHandle_t hProcess )
{
	Assert( m_bInitialized );
	if ( hProcess != PROCESS_HANDLE_INVALID )
	{
		if ( !IsProcessComplete( hProcess ) )
		{
			ProcessInfo_t& info = m_Processes[hProcess];

#ifdef _WIN32
			// dimhotepus: 1 -> Abort on windows exit with error code 3.
			// See https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/abort
			TerminateProcess( info.m_hProcess, 3 );  //-V2014
#else
			// dimhotepus: 1 -> Abort on POSIX is 128 + signal abort code.
			// See https://stackoverflow.com/questions/23098695/strange-return-value-134-to-call-gawk-in-a-bash-script
			exit(128 + SIGABRT);  //-V2014
#endif
		}
		ShutdownProcess( hProcess );
	}
}


//-----------------------------------------------------------------------------
// Returns true if the process is complete
//-----------------------------------------------------------------------------
bool CProcessUtils::IsProcessComplete( ProcessHandle_t hProcess )
{
	Assert( m_bInitialized );
	Assert( hProcess != PROCESS_HANDLE_INVALID );
	if ( m_hCurrentProcess != hProcess )
		return true;

	HANDLE h = m_Processes[hProcess].m_hProcess;
	return ( WaitForSingleObject( h, 0 ) != WAIT_TIMEOUT );
}


//-----------------------------------------------------------------------------
// Methods used to write input into a process
//-----------------------------------------------------------------------------
intp CProcessUtils::SendProcessInput( ProcessHandle_t, char *, intp )
{
	// Unimplemented yet
	Assert( 0 );
	return 0;
}


//-----------------------------------------------------------------------------
// Methods used to read	output back from a process
//-----------------------------------------------------------------------------
intp CProcessUtils::GetActualProcessOutputSize( ProcessHandle_t hProcess )
{
	Assert( hProcess != PROCESS_HANDLE_INVALID );

	ProcessInfo_t& info = m_Processes[ hProcess ];
	if ( info.m_hChildStdoutRd == INVALID_HANDLE_VALUE )
		return 0;

	DWORD dwCount = 0;
	if ( !PeekNamedPipe( info.m_hChildStdoutRd, nullptr, 0, nullptr, &dwCount, nullptr ) )
	{
		char buf[ 512 ];
		// dimhotepus: Adjust error message to drop "Windows gave the error message"
		Warning( "Could not read from pipe associated with command %s:\"%s\"\n",
			info.m_CommandLine.Get(), GetErrorString( buf ) );
		return 0;
	}

	// Add 1 for auto-NULL termination
	return ( dwCount > 0 ) ? (intp)dwCount + 1 : 0;
}

intp CProcessUtils::GetActualProcessOutput( ProcessHandle_t hProcess, char *pBuf, intp nBufLen )
{
	ProcessInfo_t& info = m_Processes[ hProcess ];
	if ( info.m_hChildStdoutRd == INVALID_HANDLE_VALUE )
		return 0;

	DWORD dwCount = 0;
	DWORD dwRead = 0;

	// dimhotepus: Need room for at least one char and terminator. (DWORD)0 - 1 read ~4GB below.
	if ( nBufLen <= 1 )
		return 0;

	// FIXME: Is there a way of making pipes be text mode so we don't get /n/rs back?
	// dimhotepus: Read straight into pBuf and convert in place (output never overtakes input).
	// Was stackalloc of caller-controlled nBufLen bytes (stack overflow for large buffers).
	char *pTempBuf = pBuf;
	if ( !PeekNamedPipe( info.m_hChildStdoutRd, nullptr, 0, nullptr, &dwCount, nullptr ) )
	{
		char buf[ 512 ];
		// dimhotepus: Adjust error message to drop "Windows gave the error message"
		Warning( "Could not read from pipe associated with command %s:\n\"%s\"\n",
			info.m_CommandLine.Get(), GetErrorString( buf ) );
		return 0;
	}

	dwCount = min( dwCount, static_cast<DWORD>( min( nBufLen - 1, static_cast<intp>( MAXDWORD ) ) ) );
	if ( !::ReadFile( info.m_hChildStdoutRd, pTempBuf, dwCount, &dwRead, nullptr) )
	{
		char buf[ 512 ];
		// dimhotepus: Adjust error message to drop "Windows gave the error message"
		Warning( "Could not read from pipe associated with command %s:\n\"%s\"\n",
			info.m_CommandLine.Get(), GetErrorString( buf ) );
		return 0;
	}
	
	// Convert /n/r -> /n
	intp nActualCountRead = 0;
	for ( unsigned int i = 0; i < dwRead; ++i )
	{
		char c = pTempBuf[i];
		if ( c == '\r' )
		{
			if ( ( i+1 < dwRead ) && ( pTempBuf[i+1] == '\n' ) )
			{
				pBuf[nActualCountRead++] = '\n';
				++i;
				continue;
			}
		}

		pBuf[nActualCountRead++] = c;
	}

	return nActualCountRead;
}


intp CProcessUtils::GetProcessOutputSize( ProcessHandle_t hProcess )
{
	Assert( m_bInitialized );
	if ( hProcess == PROCESS_HANDLE_INVALID )
		return 0;

	return GetActualProcessOutputSize( hProcess ) + m_Processes[hProcess].m_ProcessOutput.GetBytesRemaining();
}


intp CProcessUtils::GetProcessOutput( ProcessHandle_t hProcess, char *pBuf, intp nBufLen )
{
	Assert( m_bInitialized );

	if ( hProcess == PROCESS_HANDLE_INVALID )
		return 0;

	ProcessInfo_t &info = m_Processes[hProcess];
	// dimhotepus: Bytes not yet returned. TellPut() counted already consumed ones again after a partial read.
	intp nCachedBytes = info.m_ProcessOutput.GetBytesRemaining();
	intp nBytesRead = 0;
	if ( nCachedBytes )
	{
		nBytesRead = min( nBufLen-1, nCachedBytes );
		info.m_ProcessOutput.Get( pBuf, nBytesRead );
		pBuf[ nBytesRead ] = 0;
		nBufLen -= nBytesRead;
		pBuf += nBytesRead;
		if ( info.m_ProcessOutput.GetBytesRemaining() == 0 )
		{
			info.m_ProcessOutput.Purge();
		}

		if ( nBufLen <= 1 )
			return nBytesRead;
	}

	// Auto-NULL terminate
	intp nActualCountRead = GetActualProcessOutput( hProcess, pBuf, nBufLen );
	pBuf[nActualCountRead] = 0;
	return nActualCountRead + nBytesRead + 1;
}


//-----------------------------------------------------------------------------
// Returns the exit code for the process. Doesn't work unless the process is complete
//-----------------------------------------------------------------------------
int CProcessUtils::GetProcessExitCode( ProcessHandle_t hProcess )
{
	Assert( m_bInitialized );
	ProcessInfo_t &info = m_Processes[hProcess];
	DWORD nExitCode;
	BOOL bOk = GetExitCodeProcess( info.m_hProcess, &nExitCode );
	if ( !bOk || nExitCode == STILL_ACTIVE )
		return -1;
	return nExitCode;
}


//-----------------------------------------------------------------------------
// Waits until a process is complete
//-----------------------------------------------------------------------------
void CProcessUtils::WaitUntilProcessCompletes( ProcessHandle_t hProcess )
{
	Assert( m_bInitialized );

	// For the moment, we can only run one process at a time
	if ( ( hProcess == PROCESS_HANDLE_INVALID ) || ( m_hCurrentProcess != hProcess ) )
		return;

	ProcessInfo_t &info = m_Processes[ hProcess ];

	if ( info.m_hChildStdoutRd == INVALID_HANDLE_VALUE )
	{
		WaitForSingleObject( info.m_hProcess, INFINITE );
	}
	else
	{
		// NOTE: The called process can block during writes to stderr + stdout
		// if the pipe buffer is empty. Therefore, waiting INFINITE is not
		// possible here. We must queue up messages received to allow the 
		// process to continue
		while ( WaitForSingleObject( info.m_hProcess, 100 ) == WAIT_TIMEOUT )
		{
			intp nLen = GetActualProcessOutputSize( hProcess );
			if ( nLen > 0 )
			{
				intp nPut = info.m_ProcessOutput.TellPut();
				info.m_ProcessOutput.EnsureCapacity( nPut + nLen );
				intp nBytesRead = GetActualProcessOutput( hProcess, (char*)info.m_ProcessOutput.PeekPut(), nLen );
				info.m_ProcessOutput.SeekPut( CUtlBuffer::SEEK_HEAD, nPut + nBytesRead );
			}
		}
	}

	m_hCurrentProcess = PROCESS_HANDLE_INVALID;
}



