// Copyright Valve Corporation, All rights reserved.

#ifndef SE_PUBLIC_TIER0_DBG_H_
#define SE_PUBLIC_TIER0_DBG_H_

#include "basetypes.h"
#include "dbgflag.h"
#include "platform.h"

// dimhotepus: Include what we use instead of relying on transitive includes.
#include <atomic>       // std::atomic (thread-safe *Once asserts, reentry guard)
#include <cmath>        // std::fabs (Assert*FloatEquals)
#include <cstdarg>
#include <cstdio>
#include <cstdlib>      // EXIT_FAILURE (Plat_FatalError)
#include <iterator>     // std::size (CDbgFmtMsg)
#include <type_traits>  // std::enable_if_t, std::is_pointer_v (assert_cast)

//-----------------------------------------------------------------------------
// dll export stuff
//-----------------------------------------------------------------------------
#ifndef STATIC_TIER0

#ifdef TIER0_DLL_EXPORT
#define DBG_INTERFACE	DLL_EXPORT
#define DBG_OVERLOAD	DLL_GLOBAL_EXPORT
#define DBG_CLASS		DLL_CLASS_EXPORT
#else
#define DBG_INTERFACE	DLL_IMPORT
#define DBG_OVERLOAD	DLL_GLOBAL_IMPORT
#define DBG_CLASS		DLL_CLASS_IMPORT
#endif

#else // BUILD_AS_DLL

#define DBG_INTERFACE	extern
#define DBG_OVERLOAD	
#define DBG_CLASS		
#endif // BUILD_AS_DLL


class Color;


//-----------------------------------------------------------------------------
// Usage model for the Dbg library
//
// 1. Spew.
// 
//   Spew can be used in a static and a dynamic mode. The static
//   mode allows us to display assertions and other messages either only
//   in debug builds, or in non-release builds. The dynamic mode allows us to
//   turn on and off certain spew messages while the application is running.
// 
//   Static Spew messages:
//
//     Assertions are used to detect and warn about invalid states
//     Spews are used to display a particular status/warning message.
//
//     To use an assertion, use
//
//     Assert( (f == 5) );
//     AssertMsg( (f == 5), "F needs to be %d here!\n", 5 );
//     AssertFunc( (f == 5), BadFunc() );
//     AssertEquals( f, 5 );
//     AssertFloatEquals( f, 5.0f, 1e-3 );
//
//     The first will simply report that an assertion failed on a particular
//     code file and line. The second version will display a print-f formatted message 
//	   along with the file and line, the third will display a generic message and
//     will also cause the function BadFunc to be executed, and the last two
//	   will report an error if f is not equal to 5 (the last one asserts within
//	   a particular tolerance).
//
//     To use a warning, use
//      
//     Warning("Oh I feel so %s all over\n", "yummy");
//
//	   dimhotepus: Doc said Warning is debug-only and RelWarning exists; neither is true.
//	   Msg, Warning, Log, and Error are compiled into all builds.
//
//	   Msg( "Isn't this exciting %d?", 5 );
//	   Error( "I'm just thrilled" );
//
//   Dynamic Spew messages
//
//     It is possible to dynamically turn spew on and off. Dynamic spew is 
//     identified by a spew group and priority level. To turn spew on for a 
//     particular spew group, use SpewActivate( "group", level ). This will 
//     cause all spew in that particular group with priority levels <= the 
//     level specified in the SpewActivate function to be printed. Use DSpew 
//     to perform the spew:
//
//     DWarning( "group", level, "Oh I feel even yummier!\n" );
//
//     Priority level 0 means that the spew will *always* be printed, and group
//     '*' is the default spew group. If a DWarning is encountered using a group 
//     whose priority has not been set, it will use the priority of the default 
//     group. The priority of the default group is initially set to 0.      
//
//   Spew output
//   
//     The output of the spew system can be redirected to an externally-supplied
//     function which is responsible for outputting the spew. By default, the 
//     spew is simply printed using printf.
//
//     To redirect spew output, call SpewOutput.
//
//     SpewOutputFunc( OutputFunc );
//
//     This will cause OutputFunc to be called every time a spew message is
//     generated. OutputFunc will be passed a spew type and a message to print.
//     It must return a value indicating whether the debugger should be invoked,
//     whether the program should continue running, or whether the program 
//     should abort. 
//
//   Threading
//
//     dimhotepus: Documented the threading contract.
//     All functions in this header may be called from any thread. A spew
//     output function may be invoked concurrently from several threads, so it
//     must be thread-safe itself. Spew functions may spew recursively.
//
// 2. Code activation
//
//   To cause code to be run only in debug builds, use DBG_CODE:
//   An example is below.
//
//   DBG_CODE(
//				{
//					int x = 5;
//					++x;
//				}
//           ); 
//
//   Code can be activated based on the dynamic spew groups also. Use
//  
//   DBG_DCODE( "group", level,
//              { int x = 5; ++x; }
//            );
//
// 3. Breaking into the debugger.
//
//   To cause an unconditional break into the debugger in debug builds only, use DBG_BREAK
//
//   DBG_BREAK();
//
//	 You can force a break in any build (release or debug) using
//
//	 DebuggerBreak();
//-----------------------------------------------------------------------------

/* Various types of spew messages */
// I'm sure you're asking yourself why SPEW_ instead of DBG_ ?
// It's because DBG_ is used all over the place in windows.h
// For example, DBG_CONTINUE is defined. Feh.
enum SpewType_t
{
	SPEW_MESSAGE = 0,
	SPEW_WARNING,
	SPEW_ASSERT,
	SPEW_ERROR,
	SPEW_LOG,

	SPEW_TYPE_COUNT
};

enum SpewRetval_t
{
	SPEW_DEBUGGER = 0,
	SPEW_CONTINUE,
	SPEW_ABORT
};

/* type of externally defined function used to display debug spew */
using SpewOutputFunc_t = SpewRetval_t (*)(SpewType_t, const tchar *);

/* Used to redirect spew output */
DBG_INTERFACE void SpewOutputFunc(SpewOutputFunc_t func);
// dimhotepus: Add ^ which returns old spew.
DBG_INTERFACE SpewOutputFunc_t SpewOutputFunc2(SpewOutputFunc_t func);

/* Used to get the current spew output function */
DBG_INTERFACE SpewOutputFunc_t GetSpewOutputFunc( void );

/* This is the default spew fun, which is used if you don't specify one */
DBG_INTERFACE SpewRetval_t DefaultSpewFunc( SpewType_t type, const tchar *pMsg );

/* Same as the default spew func, but returns SPEW_ABORT for asserts */
DBG_INTERFACE SpewRetval_t DefaultSpewFuncAbortOnAsserts( SpewType_t type, const tchar *pMsg );

// dimhotepus: Documented that scopes must nest, copy ops take const& (idiomatic).
// Installs a spew function for the lifetime of the scope, then restores the
// previous one. The spew function is process-wide, so scopes must nest (LIFO);
// overlapping scopes on different threads restore in arbitrary order.
class ScopedSpewOutputFunc
{
public:
  explicit ScopedSpewOutputFunc(SpewOutputFunc_t new_spew)
	  : m_old_spew{SpewOutputFunc2(new_spew)}
  {
  }
  ~ScopedSpewOutputFunc()
  {
	  SpewOutputFunc2(m_old_spew);
  }

  ScopedSpewOutputFunc(const ScopedSpewOutputFunc &) = delete;
  ScopedSpewOutputFunc& operator=(const ScopedSpewOutputFunc &) = delete;
  ScopedSpewOutputFunc(ScopedSpewOutputFunc &&) = delete;
  ScopedSpewOutputFunc& operator=(ScopedSpewOutputFunc &&) = delete;

private:
  const SpewOutputFunc_t m_old_spew;
};

/* Should be called only inside a SpewOutputFunc_t, returns groupname, level, color */
DBG_INTERFACE const tchar* GetSpewOutputGroup( void );
DBG_INTERFACE int GetSpewOutputLevel( void );
DBG_INTERFACE const Color* GetSpewOutputColor( void );

/* Used to manage spew groups and subgroups */
DBG_INTERFACE void   SpewActivate( const tchar* pGroupName, int level );
DBG_INTERFACE void   SpewDeactivate();
DBG_INTERFACE bool   IsSpewActive( const tchar* pGroupName, int level );

/* Used to display messages, should never be called directly. */
DBG_INTERFACE void   _SpewInfo( SpewType_t type, const tchar* pFile, int line );
DBG_INTERFACE SpewRetval_t   _SpewMessage( PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_INTERFACE SpewRetval_t   _DSpewMessage( const tchar *pGroupName, int level, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 3, 4 );
DBG_INTERFACE SpewRetval_t   ColorSpewMessage( SpewType_t type, const Color *pColor, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 3, 4 );
DBG_INTERFACE SpewRetval_t   DColorSpewMessage( SpewType_t type, const tchar *pGroupName, const Color *pColor, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 4, 5 );
DBG_INTERFACE void _ExitOnFatalAssert [[noreturn]] ( const tchar* pFile, int line );
DBG_INTERFACE bool ShouldUseNewAssertDialog();

DBG_INTERFACE bool SetupWin32ConsoleIO();

// Returns true if they want to break in the debugger.
DBG_INTERFACE bool DoNewAssertDialog( const tchar *pFile, int line, const tchar *pExpression );

// Allows the assert dialogs to be turned off from code
DBG_INTERFACE bool AreAllAssertsDisabled();
DBG_INTERFACE void SetAllAssertsDisabled( bool bAssertsEnabled );

// Provides a callback that is called on asserts regardless of spew levels
using AssertFailedNotifyFunc_t = void (*)(const char *, int, const char *);
DBG_INTERFACE void SetAssertFailedNotifyFunc( AssertFailedNotifyFunc_t func );
// dimhotepus: Add ^ which returns old assert failed notify.
DBG_INTERFACE AssertFailedNotifyFunc_t SetAssertFailedNotifyFunc2( AssertFailedNotifyFunc_t func );
DBG_INTERFACE void CallAssertFailedNotifyFunc( const char *pchFile, int nLine, const char *pchMessage );

/* True if -hushasserts was passed on command line. */
DBG_INTERFACE bool HushAsserts();

#if defined( USE_SDL )
DBG_INTERFACE void SetAssertDialogParent( struct SDL_Window *window );
DBG_INTERFACE struct SDL_Window * GetAssertDialogParent();
#endif

// dimhotepus: Token pasting helpers (expand arguments before pasting, so __LINE__ works).
#define SE_DBG_INTERNAL_CONCAT_IMPL( a, b )	a##b
#define SE_DBG_INTERNAL_CONCAT( a, b )			SE_DBG_INTERNAL_CONCAT_IMPL( a, b )
// dimhotepus: Unique id per expansion, so two guards on one line do not collide.
// __COUNTER__ is supported by MSVC, GCC and Clang; fall back to __LINE__.
#if defined( __COUNTER__ )
#define SE_DBG_INTERNAL_UNIQUE_ID				__COUNTER__
#else
#define SE_DBG_INTERNAL_UNIQUE_ID				__LINE__
#endif

/* Used to define macros, never use these directly. */

#ifdef _PREFAST_
	// dimhotepus: _AssertMsg / _AssertMsgOnce -> S1_AssertMsg / S1_AssertMsgOnce:
	// _Upper names are reserved for the implementation; S1_ marks tier0 internals.
	// When doing /analyze builds define S1_AssertMsg to be __analysis_assume. This tells
	// the compiler to assume that the condition is true, which helps to suppress many
	// warnings. This define is done in debug and release builds.
	// The unfortunate !! is necessary because otherwise /analyze is incapable of evaluating
	// all of the logical expressions that the regular compiler can handle.
	// Include _msg in the macro so that format errors in it are detected.
	#define S1_AssertMsg( _exp, _msg, _executeExp, _bFatal ) do { __analysis_assume( !!(_exp) ); _msg; } while (0)
	#define S1_AssertMsgOnce( _exp, _msg, _bFatal ) do { __analysis_assume( !!(_exp) ); _msg; } while (0)
	// Force asserts on for /analyze so that we get a __analysis_assume of all of the constraints.
	#define DBGFLAG_ASSERT
	#define DBGFLAG_ASSERTFATAL
	#define DBGFLAG_ASSERTDEBUG
#else
	// dimhotepus: Fatal asserts now terminate regardless of what the spew
	// function returned. Previously the exit was nested under SPEW_DEBUGGER, so
	// with the default release spew (SPEW_CONTINUE) an AssertFatal silently
	// continued, contradicting its contract.
	// dimhotepus: _msg is evaluated exactly once. A string literal decays to const tchar*,
	// a CDbgFmtMsg temporary is materialized in place (C++17 guaranteed elision),
	// so std::move (and <utility>) is not needed.
	// dimhotepus: Format string is _T("%s") to match tchar, the old "%s" broke _UNICODE.
	// dimhotepus: if constexpr for _bFatal, avoids MSVC C4127 "conditional expression is constant".
	// dimhotepus: Locals prefixed _dbg to not shadow user variables.
	#define  S1_AssertMsg( _exp, _msg, _executeExp, _bFatal )									\
		do {																				\
			if ( !!(_exp) ) {																\
			} else {																		\
				_SpewInfo( SPEW_ASSERT, TFILE, __LINE__ );									\
				const auto _dbgHeldMsg = ( _msg );											\
				const tchar *_dbgMessage = static_cast<const tchar *>( _dbgHeldMsg );		\
				const SpewRetval_t _dbgRetAssert = _SpewMessage( _T("%s"), _dbgMessage );	\
				CallAssertFailedNotifyFunc( TFILE, __LINE__, _dbgMessage );					\
				_executeExp;																\
				if ( _dbgRetAssert == SPEW_DEBUGGER &&										\
					 ( !ShouldUseNewAssertDialog() ||										\
					   DoNewAssertDialog( TFILE, __LINE__, _dbgMessage ) ) )				\
				{																			\
					DebuggerBreak();														\
				}																			\
				if constexpr ( _bFatal )													\
				{																			\
					_ExitOnFatalAssert( TFILE, __LINE__ );									\
				}																			\
			}																				\
		} while (0)

	// dimhotepus: Thread-safe "once". The flag is atomic and claimed with an
	// exchange only when the expression actually fails, so exactly one thread
	// reports, and _exp is no longer evaluated after the first failure.
	#define  S1_AssertMsgOnce( _exp, _msg, _bFatal )											\
		do {																				\
			static std::atomic<bool> _dbgAsserted{ false };									\
			if ( !_dbgAsserted.load( std::memory_order_relaxed ) )							\
			{																				\
				S1_AssertMsg( (_exp) || _dbgAsserted.exchange( true, std::memory_order_relaxed ), \
							_msg, ((void)0), _bFatal );										\
			}																				\
		} while (0)
#endif

/* Spew macros... */

// AssertFatal macros
// AssertFatal is used to detect an unrecoverable error condition.
// If enabled, it may display an assert dialog (if DBGFLAG_ASSERTDLG is turned on or running under the debugger),
// and always terminates the application

#ifdef DBGFLAG_ASSERTFATAL

#define  AssertFatal( _exp )									S1_AssertMsg( _exp, _T("Assertion Failed: ") _T(#_exp), ((void)0), true )
#define  AssertFatalOnce( _exp )								S1_AssertMsgOnce( _exp, _T("Assertion Failed: ") _T(#_exp), true )
#define  AssertFatalMsg( _exp, _msg, ... )						S1_AssertMsg( _exp, CDbgFmtMsg( _msg, ##__VA_ARGS__ ), ((void)0), true )
#define  AssertFatalMsgOnce( _exp, _msg )						S1_AssertMsgOnce( _exp, _msg, true )
#define  AssertFatalFunc( _exp, _f )							S1_AssertMsg( _exp, _T("Assertion Failed: ") _T(#_exp), _f, true )
#define  AssertFatalEquals( _exp, _expectedValue )				AssertFatalMsg2( (_exp) == (_expectedValue), _T("Expected %d but got %d!"), (_expectedValue), (_exp) ) 
#define  AssertFatalFloatEquals( _exp, _expectedValue, _tol )   AssertFatalMsg2( std::fabs((_exp) - (_expectedValue)) <= (_tol), _T("Expected %f but got %f!"), (_expectedValue), (_exp) )
#define  VerifyFatal( _exp )									AssertFatal( _exp )
#define  VerifyEqualsFatal( _exp, _expectedValue )				AssertFatalEquals( _exp, _expectedValue )

#define  AssertFatalMsg1( _exp, _msg, a1 )									AssertFatalMsg( _exp, _msg, a1 )
#define  AssertFatalMsg2( _exp, _msg, a1, a2 )								AssertFatalMsg( _exp, _msg, a1, a2 )
#define  AssertFatalMsg3( _exp, _msg, a1, a2, a3 )							AssertFatalMsg( _exp, _msg, a1, a2, a3 )
#define  AssertFatalMsg4( _exp, _msg, a1, a2, a3, a4 )						AssertFatalMsg( _exp, _msg, a1, a2, a3, a4 )
#define  AssertFatalMsg5( _exp, _msg, a1, a2, a3, a4, a5 )					AssertFatalMsg( _exp, _msg, a1, a2, a3, a4, a5 )
#define  AssertFatalMsg6( _exp, _msg, a1, a2, a3, a4, a5, a6 )				AssertFatalMsg( _exp, _msg, a1, a2, a3, a4, a5, a6 )
#define  AssertFatalMsg7( _exp, _msg, a1, a2, a3, a4, a5, a6, a7 )			AssertFatalMsg( _exp, _msg, a1, a2, a3, a4, a5, a6, a7 )
#define  AssertFatalMsg8( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8 )		AssertFatalMsg( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8 )
#define  AssertFatalMsg9( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8, a9 )	AssertFatalMsg( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8, a9 )

#else // DBGFLAG_ASSERTFATAL

#define  AssertFatal( _exp )									((void)0)
#define  AssertFatalOnce( _exp )								((void)0)
// dimhotepus: Variadic like the enabled version, otherwise AssertFatalMsg( e, "%d", x ) fails to compile.
#define  AssertFatalMsg( _exp, _msg, ... )						((void)0)
#define  AssertFatalMsgOnce( _exp, _msg )						((void)0)
#define  AssertFatalFunc( _exp, _f )							((void)0)
#define  AssertFatalEquals( _exp, _expectedValue )				((void)0)
#define  AssertFatalFloatEquals( _exp, _expectedValue, _tol )	((void)0)
#define  VerifyFatal( _exp )									(_exp)
#define  VerifyEqualsFatal( _exp, _expectedValue )				(_exp)

#define  AssertFatalMsg1( _exp, _msg, a1 )									((void)0)
#define  AssertFatalMsg2( _exp, _msg, a1, a2 )								((void)0)
#define  AssertFatalMsg3( _exp, _msg, a1, a2, a3 )							((void)0)
#define  AssertFatalMsg4( _exp, _msg, a1, a2, a3, a4 )						((void)0)
#define  AssertFatalMsg5( _exp, _msg, a1, a2, a3, a4, a5 )					((void)0)
#define  AssertFatalMsg6( _exp, _msg, a1, a2, a3, a4, a5, a6 )				((void)0)
#define  AssertFatalMsg7( _exp, _msg, a1, a2, a3, a4, a5, a6, a7 )			((void)0)
#define  AssertFatalMsg8( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8 )		((void)0)
#define  AssertFatalMsg9( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8, a9 )	((void)0)

#endif // DBGFLAG_ASSERTFATAL

// Assert macros
// Assert is used to detect an important but survivable error.
// It's only turned on when DBGFLAG_ASSERT is true.

#ifdef DBGFLAG_ASSERT

#define  Assert( _exp )           							S1_AssertMsg( _exp, _T("Assertion Failed: ") _T(#_exp), ((void)0), false )
#define  AssertMsg( _exp, _msg, ... )  						S1_AssertMsg( _exp, CDbgFmtMsg( _msg, ##__VA_ARGS__ ), ((void)0), false )
#define  AssertOnce( _exp )       							S1_AssertMsgOnce( _exp, _T("Assertion Failed: ") _T(#_exp), false )
#define  AssertMsgOnce( _exp, _msg )  						S1_AssertMsgOnce( _exp, _msg, false )
#define  AssertFunc( _exp, _f )   							S1_AssertMsg( _exp, _T("Assertion Failed: ") _T(#_exp), _f, false )
#define  AssertEquals( _exp, _expectedValue )              	AssertMsg2( (_exp) == (_expectedValue), _T("Expected %d but got %d!"), (_expectedValue), (_exp) ) 
#define  AssertFloatEquals( _exp, _expectedValue, _tol )  	AssertMsg2( std::fabs((_exp) - (_expectedValue)) <= (_tol), _T("Expected %f but got %f!"), (_expectedValue), (_exp) )
#define  Verify( _exp )           							Assert( _exp )
#define  VerifyMsg1( _exp, _msg, a1 )						AssertMsg1( _exp, _msg, a1 )
#define  VerifyMsg2( _exp, _msg, a1, a2 )					AssertMsg2( _exp, _msg, a1, a2 )
#define  VerifyMsg3( _exp, _msg, a1, a2, a3 )				AssertMsg3( _exp, _msg, a1, a2, a3 )
#define  VerifyEquals( _exp, _expectedValue )           	AssertEquals( _exp, _expectedValue )
#define  DbgVerify( _exp )           						Assert( _exp )

#define  AssertMsg1( _exp, _msg, a1 )									AssertMsg( _exp, _msg, a1 )
#define  AssertMsg2( _exp, _msg, a1, a2 )								AssertMsg( _exp, _msg, a1, a2 )
#define  AssertMsg3( _exp, _msg, a1, a2, a3 )							AssertMsg( _exp, _msg, a1, a2, a3 )
#define  AssertMsg4( _exp, _msg, a1, a2, a3, a4 )						AssertMsg( _exp, _msg, a1, a2, a3, a4 )
#define  AssertMsg5( _exp, _msg, a1, a2, a3, a4, a5 )					AssertMsg( _exp, _msg, a1, a2, a3, a4, a5 )
#define  AssertMsg6( _exp, _msg, a1, a2, a3, a4, a5, a6 )				AssertMsg( _exp, _msg, a1, a2, a3, a4, a5, a6 )
#define  AssertMsg7( _exp, _msg, a1, a2, a3, a4, a5, a6, a7 )			AssertMsg( _exp, _msg, a1, a2, a3, a4, a5, a6, a7 )
#define  AssertMsg8( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8 )		AssertMsg( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8 )
#define  AssertMsg9( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8, a9 )	AssertMsg( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8, a9 )

#else // DBGFLAG_ASSERT

#define  Assert( _exp )										((void)0)
#define  AssertOnce( _exp )									((void)0)
#define  AssertMsg( _exp, _msg, ... )						((void)0)
#define  AssertMsgOnce( _exp, _msg )						((void)0)
#define  AssertFunc( _exp, _f )								((void)0)
#define  AssertEquals( _exp, _expectedValue )				((void)0)
#define  AssertFloatEquals( _exp, _expectedValue, _tol )	((void)0)
#define  Verify( _exp )										(_exp)
#define  VerifyMsg1( _exp, _msg, a1 )						(_exp)
#define  VerifyMsg2( _exp, _msg, a1, a2 )					(_exp)
#define  VerifyMsg3( _exp, _msg, a1, a2, a3 )				(_exp)
#define  VerifyEquals( _exp, _expectedValue )           	(_exp)
#define  DbgVerify( _exp )									(_exp)

#define  AssertMsg1( _exp, _msg, a1 )									((void)0)
#define  AssertMsg2( _exp, _msg, a1, a2 )								((void)0)
#define  AssertMsg3( _exp, _msg, a1, a2, a3 )							((void)0)
#define  AssertMsg4( _exp, _msg, a1, a2, a3, a4 )						((void)0)
#define  AssertMsg5( _exp, _msg, a1, a2, a3, a4, a5 )					((void)0)
#define  AssertMsg6( _exp, _msg, a1, a2, a3, a4, a5, a6 )				((void)0)
#define  AssertMsg7( _exp, _msg, a1, a2, a3, a4, a5, a6, a7 )			((void)0)
#define  AssertMsg8( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8 )		((void)0)
#define  AssertMsg9( _exp, _msg, a1, a2, a3, a4, a5, a6, a7, a8, a9 )	((void)0)

#endif // DBGFLAG_ASSERT

// The Always version of the assert macros are defined even when DBGFLAG_ASSERT is not, 
// so they will be available even in release.
#define  AssertAlways( _exp )           							S1_AssertMsg( _exp, _T("Assertion Failed: ") _T(#_exp), ((void)0), false )
#define  AssertMsgAlways( _exp, _msg )  							S1_AssertMsg( _exp, _msg, ((void)0), false )

// Stringify a number
#define V_STRINGIFY_INTERNAL(x) #x
// Extra level of indirection needed when passing in a macro to avoid getting the macro name instead of value
#define V_STRINGIFY(x) V_STRINGIFY_INTERNAL(x)

// Macros to help decorate warnings or errors with the location in code
#define FILE_LINE_STRING __FILE__ "(" V_STRINGIFY(__LINE__) "):"
// dimhotepus: Only MSVC treats __FUNCTION__ as a string literal that can be
// concatenated. On GCC / Clang it is a variable, so these were compile errors.
// There they degrade to file / line only.
#if defined( _MSC_VER )
#define FILE_LINE_FUNCTION_STRING __FILE__ "(" V_STRINGIFY(__LINE__) "):" __FUNCTION__ ":"
#define FUNCTION_LINE_STRING __FUNCTION__ "(" V_STRINGIFY(__LINE__) "): "
#else
#define FILE_LINE_FUNCTION_STRING FILE_LINE_STRING
#define FUNCTION_LINE_STRING "(" V_STRINGIFY(__LINE__) "): "
#endif

// Handy define for inserting clickable messages into the build output.
// Use like this:
// #pragma MESSAGE("Some message")
#define MESSAGE(msg) message(__FILE__ "(" V_STRINGIFY(__LINE__) "): " msg)


#if !defined( _X360 ) || !defined( _RETAIL )

/* These are always compiled in */
DBG_INTERFACE void Msg( PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_INTERFACE void DMsg( const tchar *pGroupName, int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 3, 4 );
DBG_INTERFACE void MsgV( PRINTF_FORMAT_STRING const tchar *pMsg, va_list arglist );

DBG_INTERFACE void Warning( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_INTERFACE void DWarning( const tchar *pGroupName, int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 3, 4 );
DBG_INTERFACE void WarningV( PRINTF_FORMAT_STRING const tchar *pMsg, va_list arglist );

DBG_INTERFACE void Log( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_INTERFACE void DLog( const tchar *pGroupName, int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 3, 4 );
DBG_INTERFACE void LogV( PRINTF_FORMAT_STRING const tchar *pMsg, va_list arglist );

#ifdef Error
// p4.cpp does a #define Error Warning and in that case the Error prototype needs to
// be consistent with the Warning prototype.
DBG_INTERFACE void Error( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );
#else
DBG_INTERFACE void Error [[noreturn]] ( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_INTERFACE void ErrorV [[noreturn]] ( PRINTF_FORMAT_STRING const tchar *pMsg, va_list arglist );

#endif

#else

inline void Msg( ... ) {}
inline void DMsg( ... ) {}
inline void MsgV( PRINTF_FORMAT_STRING const tchar *, va_list ) {}
inline void Warning( PRINTF_FORMAT_STRING const tchar *, ... ) {}
inline void WarningV( PRINTF_FORMAT_STRING const tchar *, va_list ) {}
inline void DWarning( ... ) {}
inline void Log( ... ) {}
inline void DLog( ... ) {}
inline void LogV( PRINTF_FORMAT_STRING const tchar *, va_list ) {}
inline void Error( ... ) {}
inline void ErrorV( PRINTF_FORMAT_STRING const tchar *, va_list ) {}

#endif

// You can use this macro like a runtime assert macro.
// If the condition fails, then Error is called with the message. This macro is called
// like AssertMsg, where msg must be enclosed in parenthesis:
//
// ErrorIfNot( bCondition, ("a b c %d %d %d", 1, 2, 3) );
//
// dimhotepus: Wrapped in do/while so it is a single statement (was a dangling-else hazard).
#define ErrorIfNot( condition, msg ) \
	do {						\
		if ( condition )		\
			;					\
		else					\
		{						\
			Error msg;			\
		}						\
	} while (0)

#if !defined( _X360 ) || !defined( _RETAIL )

/* A couple of super-common dynamic spew messages, here for convenience */
/* These looked at the "developer" group */
DBG_INTERFACE void DevMsg( int level, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 2, 3 );
DBG_INTERFACE void DevWarning( int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 2, 3 );
DBG_INTERFACE void DevLog( int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 2, 3 );

/* default level versions (level 1) */
DBG_OVERLOAD void DevMsg( PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_OVERLOAD void DevWarning( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_OVERLOAD void DevLog( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );

/* These looked at the "console" group */
DBG_INTERFACE void ConColorMsg( int level, const Color& clr, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 3, 4 );
DBG_INTERFACE void ConMsg( int level, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 2, 3 );
DBG_INTERFACE void ConWarning( int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 2, 3 );
DBG_INTERFACE void ConLog( int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 2, 3 );

/* default console version (level 1) */
DBG_OVERLOAD void ConColorMsg( const Color& clr, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 2, 3 );
DBG_OVERLOAD void ConMsg( PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_OVERLOAD void ConWarning( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_OVERLOAD void ConLog( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );

/* developer console version (level 2) */
DBG_INTERFACE void ConDColorMsg( const Color& clr, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 2, 3 );
DBG_INTERFACE void ConDMsg( PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_INTERFACE void ConDWarning( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );
DBG_INTERFACE void ConDLog( PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 1, 2 );

/* These looked at the "network" group */
DBG_INTERFACE void NetMsg( int level, PRINTF_FORMAT_STRING const tchar* pMsg, ... ) FMTFUNCTION( 2, 3 );
DBG_INTERFACE void NetWarning( int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 2, 3 );
DBG_INTERFACE void NetLog( int level, PRINTF_FORMAT_STRING const tchar *pMsg, ... ) FMTFUNCTION( 2, 3 );

void ValidateSpew( class CValidator &validator );

#else

inline void DevMsg( ... ) {}
inline void DevWarning( ... ) {}
inline void DevLog( ... ) {}
inline void ConMsg( ... ) {}
inline void ConLog( ... ) {}
inline void NetMsg( ... ) {}
inline void NetWarning( ... ) {}
inline void NetLog( ... ) {}

#endif

DBG_INTERFACE void COM_TimestampedLog( PRINTF_FORMAT_STRING char const *fmt, ... ) FMTFUNCTION( 1, 2 );

/* Code macros, debugger interface */

#ifdef DBGFLAG_ASSERT

#define DBG_CODE( _code )            if (0) ; else { _code }
#define DBG_CODE_NOSCOPE( _code )	 _code
#define DBG_DCODE( _g, _l, _code )   if (IsSpewActive( _g, _l )) { _code } else {}
#define DBG_BREAK()                  DebuggerBreak()	/* defined in platform.h */ 

#else /* NDEBUG */

#define DBG_CODE( _code )            ((void)0)
#define DBG_CODE_NOSCOPE( _code )	 
#define DBG_DCODE( _g, _l, _code )   ((void)0)
#define DBG_BREAK()                  ((void)0)

#endif /* !NDEBUG */

//-----------------------------------------------------------------------------

#ifndef _RETAIL
// dimhotepus: explicit ctor, non-copyable, SCOPE_MSG uses unique name so it can be used twice in one scope.
class CScopeMsg
{
public:
	explicit CScopeMsg( const char *pszScope )
		: m_pszScope{ pszScope }
	{
		Msg( "%s { ", pszScope );
	}
	~CScopeMsg()
	{
		Msg( "} %s", m_pszScope );
	}

	CScopeMsg( const CScopeMsg & ) = delete;
	CScopeMsg &operator=( const CScopeMsg & ) = delete;

	const char *m_pszScope;
};
#define SCOPE_MSG( msg ) CScopeMsg SE_DBG_INTERNAL_CONCAT( scopeMsg, SE_DBG_INTERNAL_UNIQUE_ID )( msg )
#else
#define SCOPE_MSG( msg )
#endif


//-----------------------------------------------------------------------------
// This macro predates universal static_assert support in our toolchains
#define COMPILE_TIME_ASSERT( pred ) static_assert( pred, "Compile time assert constraint is not true: " #pred )

// ASSERT_INVARIANT used to be needed in order to allow COMPILE_TIME_ASSERTs at global
// scope. However the new COMPILE_TIME_ASSERT macro supports that by default.
#define ASSERT_INVARIANT( pred )	COMPILE_TIME_ASSERT( pred )

// NOTE: On GCC / Clang, assert_cast can sometimes fire even if the type is correct. We should just workaround these.
// The situation where this would occur is 
// 1. You create an object of a low level type in a DLL, and it really gets created there.
// 2. You pass it across a DLL boundary
// 3. You use assert_cast to verify it in the second DLL boundary (where it also could've been created).
#ifndef NDEBUG
template<typename DEST_POINTER_TYPE, typename SOURCE_POINTER_TYPE>
inline std::enable_if_t<std::is_pointer_v<DEST_POINTER_TYPE>, DEST_POINTER_TYPE>
assert_cast(SOURCE_POINTER_TYPE *pSource) {
    Assert( static_cast<DEST_POINTER_TYPE>(pSource) == dynamic_cast<DEST_POINTER_TYPE>(pSource) );
    return static_cast<DEST_POINTER_TYPE>(pSource);
}
#else
#define assert_cast static_cast
#endif

//-----------------------------------------------------------------------------
// Templates to assist in validating pointers:

// Have to use these stubs so we don't have to include windows.h here.

DBG_INTERFACE void _AssertValidReadPtr( void* ptr, intp count = 1 );
DBG_INTERFACE void _AssertValidWritePtr( void* ptr, intp count = 1 );
DBG_INTERFACE void _AssertValidReadWritePtr( void* ptr, intp count = 1 );
DBG_INTERFACE void AssertValidStringPtr( const tchar* ptr, intp maxchar = 0xFFFFFF );

#ifdef DBGFLAG_ASSERT

FORCEINLINE void AssertValidReadPtr( const void* ptr, intp count = 1 )		{ Assert( !count || ptr ); }
FORCEINLINE void AssertValidWritePtr( const void* ptr, intp count = 1 )		{ Assert( !count || ptr ); }
FORCEINLINE void AssertValidReadWritePtr( const void* ptr, intp count = 1 )	{ Assert( !count || ptr ); }

#else

FORCEINLINE void AssertValidReadPtr( const void*, [[maybe_unused]] intp count = 1 )			 { }
FORCEINLINE void AssertValidWritePtr( const void*, [[maybe_unused]] intp count = 1 )		     { }
FORCEINLINE void AssertValidReadWritePtr( const void*, [[maybe_unused]] intp count = 1 )	     { }
#define AssertValidStringPtr AssertValidReadPtr

#endif

#define AssertValidThis() AssertValidReadWritePtr(this,sizeof(*this))

//-----------------------------------------------------------------------------
// Macro to protect functions that are not reentrant.
//
// dimhotepus: CReentryGuard is explicit and non-copyable now.
// dimhotepus: The counter is now atomic and checked with the same RMW that
// increments it, so concurrent entry from two threads is detected without a
// data race. The old "fSemaphore##__LINE__" never expanded __LINE__, so two
// guards in one scope collided.

#ifndef NDEBUG
class CReentryGuard
{
public:
	explicit CReentryGuard( std::atomic<int> *pSemaphore )
	 : m_pSemaphore( pSemaphore ),
	   m_nPrevious( pSemaphore->fetch_add( 1, std::memory_order_acq_rel ) )
	{
	}
	
	~CReentryGuard()
	{
		m_pSemaphore->fetch_sub( 1, std::memory_order_acq_rel );
	}

	// Count of other holders at the moment this guard was taken.
	[[nodiscard]] int Previous() const { return m_nPrevious; }

	CReentryGuard( const CReentryGuard & ) = delete;
	CReentryGuard &operator=( const CReentryGuard & ) = delete;
	
private:
	std::atomic<int> *m_pSemaphore;
	const int m_nPrevious;
};

#define ASSERT_NO_REENTRY_IMPL( _id ) \
	static std::atomic<int> SE_DBG_INTERNAL_CONCAT( fSemaphore, _id ){ 0 }; \
	const CReentryGuard SE_DBG_INTERNAL_CONCAT( ReentryGuard, _id )( &SE_DBG_INTERNAL_CONCAT( fSemaphore, _id ) ); \
	Assert( SE_DBG_INTERNAL_CONCAT( ReentryGuard, _id ).Previous() == 0 )
#define ASSERT_NO_REENTRY()	ASSERT_NO_REENTRY_IMPL( SE_DBG_INTERNAL_UNIQUE_ID )
#else
#define ASSERT_NO_REENTRY()
#endif

//-----------------------------------------------------------------------------
//
// Purpose: Inline string formatter
//

#include "valve_off.h"
class CDbgFmtMsg
{
public:
	CDbgFmtMsg(PRINTF_FORMAT_STRING const tchar *pszFormat, ...) FMTFUNCTION( 2, 3 )
	{ 
		va_list arg_ptr;

		va_start(arg_ptr, pszFormat); //-V2019 //-V2018
		// dimhotepus: Size in characters, not bytes (tchar may be wchar_t).
		// MSVC's _vsnprintf does not terminate on truncation, hence the explicit 0.
		_vsntprintf(m_szBuf, std::size(m_szBuf) - 1, pszFormat, arg_ptr);
		va_end(arg_ptr);

		m_szBuf[std::size(m_szBuf) - 1] = 0;
	}

	operator const tchar *() const
	{ 
		return m_szBuf; 
	}

private:
	tchar m_szBuf[256];
};
#include "valve_on.h"

//-----------------------------------------------------------------------------
//
// Purpose: Embed debug info in each file.
//
// dimhotepus: #pragma comment is MSVC-only; MinGW defines _WIN32 too.
#if defined( _MSC_VER ) && !defined( _X360 )

	#ifndef NDEBUG
		#pragma comment(compiler)
	#endif

#endif

//-----------------------------------------------------------------------------
//
// Purpose: Wrap around a variable to create a simple place to put a breakpoint
//

#ifndef NDEBUG

template< class Type >
class CDataWatcher
{
public:
	// dimhotepus: The deleted copy ctor suppressed the implicit default ctor,
	// so "CDataWatcher<int> w;" did not compile.
	CDataWatcher() = default;
	// dimhotepus: "CDataWatcher<Type>(...)" as ctor name is ill-formed in C++20.
	CDataWatcher( const CDataWatcher &val ) = delete;

	const Type& operator=( const Type &val ) 
	{ 
		return Set( val ); 
	}
	
	// dimhotepus: Use injected class name instead of CDataWatcher<Type>.
	const Type& operator=( const CDataWatcher &val ) 
	{ 
		return Set( val.m_Value ); 
	}
	
	const Type& Set( const Type &val )
	{
		// Put your breakpoint here
		m_Value = val;
		return m_Value;
	}
	
	Type& GetForModify()
	{
		return m_Value;
	}
	
	const Type& operator+=( const Type &val ) 
	{
		return Set( m_Value + val ); 
	}
	
	const Type& operator-=( const Type &val ) 
	{
		return Set( m_Value - val ); 
	}
	
	const Type& operator/=( const Type &val ) 
	{
		return Set( m_Value / val ); 
	}
	
	const Type& operator*=( const Type &val ) 
	{
		return Set( m_Value * val ); 
	}
	
	const Type& operator^=( const Type &val ) 
	{
		return Set( m_Value ^ val ); 
	}
	
	const Type& operator|=( const Type &val ) 
	{
		return Set( m_Value | val ); 
	}
	
	const Type& operator++()
	{
		return (*this += 1);
	}
	
	// dimhotepus: Prefix -- now mirrors prefix ++ (returned a copy before).
	const Type& operator--()
	{
		return (*this -= 1);
	}
	
	Type operator++( int ) // postfix version..
	{
		Type val = m_Value;
		(*this += 1);
		return val;
	}
	
	Type operator--( int ) // postfix version..
	{
		Type val = m_Value;
		(*this -= 1);
		return val;
	}
	
	// For some reason the compiler only generates type conversion warnings for this operator when used like 
	// CNetworkVarBase<unsigned tchar> = 0x1
	// (it warns about converting from an int to an unsigned char).
	template< class C >
	const Type& operator&=( C val ) 
	{ 
		return Set( m_Value & val ); 
	}
	
	operator const Type&() const 
	{
		return m_Value; 
	}
	
	const Type& Get() const 
	{
		return m_Value; 
	}
	
	const Type* operator->() const 
	{
		return &m_Value; 
	}
	
	// dimhotepus: Value-initialize, was indeterminate for scalar types.
	Type m_Value{};
	
};

#else

template< class Type >
class CDataWatcher
{
private:
	CDataWatcher(); // refuse to compile in non-debug builds
};

#endif

//-----------------------------------------------------------------------------


// This is horrible, but we don't want to integrate CS:GO new logging system atm.
// dimhotepus: Log_Warning / Log_Msg were swapped (Warning went to Msg and vice
// versa). All three are now single statements, safe inside if/else.
#define Log_Warning( ignore, ... )	do { ::Warning( __VA_ARGS__ ); ::Log( __VA_ARGS__ ); } while ( 0 )
#define Log_Msg( ignore, ... )		do { ::Msg( __VA_ARGS__ ); ::Log( __VA_ARGS__ ); } while ( 0 )
#define Log_Error( ignore, ... )	::Error( __VA_ARGS__ )
// dimhotepus: TF2 backport. Expand to a declaration so the caller's ';' is not an extra semicolon.
#define DECLARE_LOGGING_CHANNEL( ... )			static_assert( true, "" )
#define DEFINE_LOGGING_CHANNEL_NO_TAGS( ... )	static_assert( true, "" )
#define Plat_FatalError( ... ) do { Log_Error( LOG_GENERAL, __VA_ARGS__ ); Plat_ExitProcess( EXIT_FAILURE ); } while( 0 )

#endif  // !SE_PUBLIC_TIER0_DBG_H_