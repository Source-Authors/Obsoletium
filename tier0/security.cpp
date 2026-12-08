// Copyright Valve Corporation, All rights reserved.
//
// Platform level security functions.

// Uncomment the following line to require the prescence of a hardware key.
//#define REQUIRE_HARDWARE_KEY

#include "stdafx.h"

#include "tier0/platform.h"
#include "tier0/vcrmode.h"
#include "tier0/memalloc.h"

#ifdef _WIN32
#include "winlite.h"
#include <bcrypt.h>

#pragma comment(lib, "Bcrypt.lib")
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#if defined( PLATFORM_APPLE ) || defined( PLATFORM_FREEBSD ) || defined( PLATFORM_ANDROID )
#include <cstdlib>  // arc4random_buf
#endif
#endif

#ifdef REQUIRE_HARDWARE_KEY
	// This is the previous key, which was compromised.
	//#define S1_VALVE_DESKEY_ID "uW"	// Identity Password, Uniquely identifies HL2 keys
	// dimhotepus: File-local macros carry the S1_ prefix so they cannot clash
	// with system / SDK / other projects' names.
	#define S1_VALVE_DESKEY_ID "u$"	// Identity Password, Uniquely identifies HL2 keys

	// Include the key's API:
	#include "DESKey/algo.h"
	#include "DESKey/dk2win32.h"
	
	#pragma comment(lib, "DESKey/algo32.lib" )
	#pragma comment(lib, "DESKey/dk2win32.lib" )
#endif

MUST_CHECK_RETURN bool Plat_VerifyHardwareKey()
{
#ifdef REQUIRE_HARDWARE_KEY
		
	// Ensure that a key with our ID exists:
	if ( FindDK2( S1_VALVE_DESKEY_ID, NULL ) )
		return true;

	return false;
#else 
	return true;
#endif
}

MUST_CHECK_RETURN bool Plat_VerifyHardwareKeyDriver()
{
#ifdef REQUIRE_HARDWARE_KEY
	// Ensure that the driver is at least installed:
	return DK2DriverInstalled() != 0; 
#else
	return true;
#endif
}

MUST_CHECK_RETURN bool Plat_VerifyHardwareKeyPrompt()
{
#ifdef REQUIRE_HARDWARE_KEY
	if ( !DK2DriverInstalled() )
	{
		if ( Plat_MessageBoxButton::Cancel == Plat_MessageBox("Platform - Error",
			"No Driver Detected",
			"No drivers detected for the hardware key, please install them and re-run the application.\n",
			Plat_MessageBoxButton::Ok | Plat_MessageBoxButton::Cancel,
			Plat_MessageBoxIcon::Error ) )
		{
			return false;
		}
	}

	while ( !Plat_VerifyHardwareKey() )
	{
		if ( Plat_MessageBoxButton::Cancel == Plat_MessageBox("Platform - Error",
			"Insert Hardware Key",
			"Please insert the hardware key and hit 'ok'.\n",
			Plat_MessageBoxButton::Ok | Plat_MessageBoxButton::Cancel,
			Plat_MessageBoxIcon::Error ) )
		{
			return false;
		}

		for ( int i=0; i < 2; i++ )
		{
			// Is the key in now?
			if( Plat_VerifyHardwareKey() )
			{
				return true;
			}

			// Sleep 2 / 3 of a second before trying again, in case the os recognizes the key slightly after it's being inserted:
			Sleep(666);
		}
	}

	return true;
#else
	return true;
#endif
}

MUST_CHECK_RETURN bool Plat_FastVerifyHardwareKey()
{
#ifdef REQUIRE_HARDWARE_KEY
	static int nIterations = 0;
	
	nIterations++;
	if( nIterations > 100 )
	{
		nIterations = 0;
		return Plat_VerifyHardwareKey();
	}

	return true;
#else
	return true;
#endif
}

MUST_CHECK_RETURN bool Plat_GetSecureRandomBytes(
	void* pBuffer, std::size_t nBytes)
{
#ifdef _WIN32
	if ( nBytes == 0 )
		return true;
	if ( pBuffer == nullptr )
		return false;

	auto *bytes = static_cast< unsigned char * >( pBuffer );

	while ( nBytes != 0 )
	{
		const auto chunk = static_cast< ULONG >(
			nBytes > ULONG_MAX ? ULONG_MAX : nBytes );

		const NTSTATUS status{ BCryptGenRandom(
			nullptr,
			bytes,
			chunk,
			BCRYPT_USE_SYSTEM_PREFERRED_RNG ) };

		if ( !BCRYPT_SUCCESS( status ) )
			return false;

		bytes += chunk;
		nBytes -= chunk;
	}

	return true;
#else
	// dimhotepus: Same contract as the Windows branch: 0 bytes is a success,
	// null buffer is a failure (was a null deref / read() into null).
	if ( nBytes == 0 )
		return true;
	if ( pBuffer == nullptr )
		return false;

#if defined( PLATFORM_APPLE ) || defined( PLATFORM_FREEBSD ) || defined( PLATFORM_ANDROID )
	// dimhotepus: arc4random_buf is the system CSPRNG on Apple / BSD / Bionic.
	// It can't fail, needs no fd and works inside the iOS / macOS sandbox
	// where /dev/urandom may be unavailable.
	arc4random_buf( pBuffer, nBytes );
	return true;
#else
	const int fd = open( "/dev/urandom", O_RDONLY | O_CLOEXEC );
	if ( fd < 0 )
		return false;

	RunCodeAtScopeExit( close( fd ) );

	// dimhotepus: void* doesn't implicitly convert to byte* in C++ (didn't compile).
	byte  *pDest = static_cast< byte * >( pBuffer );
	size_t nLeft = nBytes;
	while ( nLeft > 0 )
	{
		const ssize_t nRead = read( fd, pDest, nLeft );
		if ( nRead < 0 && errno == EINTR )
			continue;

		if ( nRead <= 0 )
			return false;

		pDest += nRead;
		nLeft -= static_cast< size_t >( nRead );
	}

	return true;
#endif
#endif
}
