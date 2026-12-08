//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Implementation of SHA-1
//
//=============================================================================

#ifndef CHECKSUM_SHA1_H
#define CHECKSUM_SHA1_H

/*
	100% free public domain implementation of the SHA-1
	algorithm by Dominik Reichl <dominik.reichl@t-online.de>


	=== Test Vectors (from FIPS PUB 180-1) ===

	SHA1("abc") =
		A9993E36 4706816A BA3E2571 7850C26C 9CD0D89D

	SHA1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") =
		84983E44 1C3BD26E BAAE4AA1 F95129E5 E54670F1

	SHA1(A million repetitions of "a") =
		34AA973C D4C4DAA4 F61EEB2B DBAD2731 6534016F
*/

#if !defined(_MINIMUM_BUILD_)
#include <cstdio>   // Needed for file access
#include <cstddef>  // std::ptrdiff_t
#include <memory.h>
#endif
#include <cstdint>

// If you're compiling big endian, just comment out the following line
#define SHA1_LITTLE_ENDIAN

// dimhotepus: SHA-1 works on 32-bit words. Was "unsigned long", which is
// 64-bit on LP64 (Linux / macOS / Android / FreeBSD): l[16] was 128 bytes laid
// over the 64-byte m_workspace (heap / stack corruption of m_block), and ROL32
// on 64-bit values produced wrong digests. Same layout as before on Win32/Win64.
union SHA1_WORKSPACE_BLOCK
{
	unsigned char c[64];
	uint32_t l[16];
};

// SHA1 hash
const unsigned int k_cubHash = 20;
const unsigned int k_cchHash = 41; // k_cubHash * 2, plus 1 for terminator
#pragma pack( push, 1 )
typedef	unsigned char SHADigest_t[ k_cubHash ];
#pragma pack( pop )

#if !defined(_MINIMUM_BUILD_)
class CSHA1
#else 
class Minimum_CSHA1 
#endif
{
public:
	// Two different formats for ReportHash(...)
	enum
	{
		REPORT_HEX = 0,
		REPORT_DIGIT = 1
	};

	// Constructor and Destructor
#if !defined(_MINIMUM_BUILD_) 
	CSHA1();
	virtual ~CSHA1() ;
#else
	Minimum_CSHA1() ; 
	~Minimum_CSHA1() ;	// no virtual destructor's in the minimal builds !
#endif	

	uint32_t m_state[5];
	uint32_t m_count[2];
	unsigned char m_buffer[64];
	unsigned char m_digest[k_cubHash];

	void Reset();

	// Update the hash value
	void Update(const unsigned char *data, unsigned int len);
#if !defined(_MINIMUM_BUILD_) 
	bool HashFile(char *szFileName);
#endif

	// Finalize hash and report
	void Final();
#if !defined(_MINIMUM_BUILD_) 
	void ReportHash(char *szReport, std::ptrdiff_t nReportSize, unsigned char uReportType = REPORT_HEX);
#endif
	void GetHash(unsigned char *uDest);

private:
	// Private SHA-1 transformation
	void Transform(uint32_t state[5], const unsigned char buffer[64]);

	// Member variables
	// dimhotepus: Accessed as uint32_t words through m_block.
	alignas(uint32_t) unsigned char m_workspace[64];
	SHA1_WORKSPACE_BLOCK *m_block; // SHA1 pointer to the byte array above
};

#define GenerateHash( hash, pubData, cubData ) { CSHA1 sha1; sha1.Update( (byte *)pubData, cubData ); sha1.Final(); sha1.GetHash( hash ); } 

#if !defined(_MINIMUM_BUILD_)
// hash comparison function, for use with CUtlMap/CUtlRBTree
[[nodiscard]] bool HashLessFunc( SHADigest_t const &lhs, SHADigest_t const &rhs );

// utility class for manipulating SHA1 hashes in their compact form
struct CSHA
{
public:
	SHADigest_t m_shaDigest;

	CSHA()
	{
		memset( m_shaDigest, 0, k_cubHash );
	}

	explicit CSHA( const SHADigest_t rhs )
	{
		memcpy( m_shaDigest, rhs, k_cubHash );
	}

	[[nodiscard]] SHADigest_t &SHADigest()
	{
		return m_shaDigest;
	}

	[[nodiscard]] bool operator<( const CSHA &rhs ) const
	{
		return memcmp( m_shaDigest, rhs.m_shaDigest, k_cubHash ) < 0;
	}

	[[nodiscard]] bool operator==( const CSHA &rhs ) const
	{
		return memcmp( m_shaDigest, rhs.m_shaDigest, k_cubHash ) == 0;
	}

	[[nodiscard]] bool operator!=( const CSHA &rhs ) const
	{
		return !(*this == rhs);
	}

	[[nodiscard]] bool operator==( const SHADigest_t &rhs ) const
	{
		return memcmp( m_shaDigest, rhs, k_cubHash ) == 0;
	}

	[[nodiscard]] bool operator!=( const SHADigest_t &rhs ) const
	{
		return !(*this == rhs);
	}

	CSHA &operator=( const SHADigest_t &rhs )
	{
		memcpy( m_shaDigest, rhs, k_cubHash );
		return *this;
	}

	void AssignTo( SHADigest_t rhs ) const
	{
		memcpy( rhs, m_shaDigest, k_cubHash );
	}
};
#endif // _MINIMUM_BUILD_

#endif // CHECKSUM_SHA1_H
