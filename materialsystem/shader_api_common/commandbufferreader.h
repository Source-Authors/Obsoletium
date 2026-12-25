//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Reading the shader command buffers (shaderapi/commandbuffer.h) of
// ExecuteCommandBuffer, shared by the Direct3D 9 and 11 shader APIs.
//
//===========================================================================//

#ifndef SHADERAPI_COMMANDBUFFERREADER_H
#define SHADERAPI_COMMANDBUFFERREADER_H

#ifdef _WIN32
#pragma once
#endif

#include <cstring>
#include <type_traits>

#include "tier0/platform.h"
#include "shaderapi/ishaderapi.h"

// dimhotepus: Types a command buffer field can be read as: memcpy needs a
// trivially copyable type, the out value a trivially default constructible
// one; no cv-qualified, array or reference types.
template<class T>
inline constexpr bool kIsCommandBufferDataType =
	std::is_same_v<T, std::remove_cv_t<T>> &&
	!std::is_array_v<T> &&
	!std::is_reference_v<T> &&
	std::is_trivially_copyable_v<T> &&
	std::is_trivially_default_constructible_v<T>;

// dimhotepus: Command fields are packed: an 8-byte pointer (CBCMD_JUMP,
// CBCMD_JSR) or texture handle (CBCMD_BIND_SHADERAPI_TEXTURE_HANDLE) follows a
// 4-byte command id, so it is misaligned.  Read fields with memcpy, as
// CFixedCommandStorageBuffer::Put writes them: dereferencing a misaligned
// pointer is undefined behavior (and faults on strict-alignment ARM).
template<class T, std::enable_if_t<kIsCommandBufferDataType<T>, int> = 0>
[[nodiscard]] FORCEINLINE T GetCommandBufferData( const uint8 *pData ) noexcept
{
	T value;
	memcpy( &value, pData, sizeof( value ) );
	return value;
}

namespace commandbufferreader_detail
{

// Has a non-trivial copy constructor: memcpy can't copy it.
struct NonTrivialCopy
{
	NonTrivialCopy( const NonTrivialCopy & );
};

// Is GetCommandBufferData<T> callable, i.e. not removed by SFINAE?
template<class T, class = void>
struct CanGetCommandBufferData : std::false_type {};

template<class T>
struct CanGetCommandBufferData<T, std::void_t<decltype( GetCommandBufferData<T>( nullptr ) )>> : std::true_type {};

static_assert( kIsCommandBufferDataType<int> );
static_assert( kIsCommandBufferDataType<float> );
static_assert( kIsCommandBufferDataType<uint8 *> );
static_assert( kIsCommandBufferDataType<ShaderAPITextureHandle_t> );
static_assert( !kIsCommandBufferDataType<const int> );
static_assert( !kIsCommandBufferDataType<volatile int> );
static_assert( !kIsCommandBufferDataType<int &> );
static_assert( !kIsCommandBufferDataType<int[2]> );
static_assert( !kIsCommandBufferDataType<NonTrivialCopy> );

static_assert( CanGetCommandBufferData<int>::value );
static_assert( CanGetCommandBufferData<uint8 *>::value );
static_assert( !CanGetCommandBufferData<const int>::value );
static_assert( !CanGetCommandBufferData<int &>::value );
static_assert( !CanGetCommandBufferData<int[2]>::value );
static_assert( !CanGetCommandBufferData<NonTrivialCopy>::value );

}  // namespace commandbufferreader_detail

// dimhotepus: Field sizes of the commands, see commandbuffer.h and
// CCommandBufferBuilder.  Texture handles are written with PutIntPtr.
constexpr intp kCommandBufferIntSize = sizeof( int );
constexpr intp kCommandBufferPtrSize = sizeof( uint8 * );
constexpr intp kCommandBufferHandleSize = sizeof( ShaderAPITextureHandle_t );
constexpr intp kCommandBufferConstantSize = 4 * sizeof( float );

static_assert( kCommandBufferIntSize == 4 );
// CCommandBufferBuilder::Goto / Call write the pointer with PutPtr( void * ).
static_assert( kCommandBufferPtrSize == sizeof( void * ) );
static_assert( sizeof( float ) == kCommandBufferIntSize );
static_assert( kCommandBufferHandleSize == sizeof( intp ) );
static_assert( kCommandBufferConstantSize == 16 );

// dimhotepus: What to do with a float constant command (first register, count).
enum class CommandBufferConstantsCheck
{
	// In range.
	Valid,
	// Count is sane, so the command length is known: skip the command.
	Skip,
	// Count is negative or bigger than the register file: the command length
	// can't be trusted, stop executing the buffer.
	Stop
};

[[nodiscard]] constexpr CommandBufferConstantsCheck CheckCommandBufferConstants( int nFirst, int nCount, int nLimit ) noexcept
{
	if ( nCount >= 0 && nCount <= nLimit )
	{
		// No overflow: 0 <= nCount <= nLimit.
		return nFirst >= 0 && nFirst <= nLimit - nCount
			? CommandBufferConstantsCheck::Valid
			: CommandBufferConstantsCheck::Skip;
	}

	return CommandBufferConstantsCheck::Stop;
}

static_assert( CheckCommandBufferConstants( 0, 0, 224 ) == CommandBufferConstantsCheck::Valid );
static_assert( CheckCommandBufferConstants( 0, 224, 224 ) == CommandBufferConstantsCheck::Valid );
static_assert( CheckCommandBufferConstants( 223, 1, 224 ) == CommandBufferConstantsCheck::Valid );
static_assert( CheckCommandBufferConstants( 224, 1, 224 ) == CommandBufferConstantsCheck::Skip );
static_assert( CheckCommandBufferConstants( 223, 2, 224 ) == CommandBufferConstantsCheck::Skip );
static_assert( CheckCommandBufferConstants( -1, 1, 224 ) == CommandBufferConstantsCheck::Skip );
static_assert( CheckCommandBufferConstants( 0x7fffffff, 1, 224 ) == CommandBufferConstantsCheck::Skip );
static_assert( CheckCommandBufferConstants( 0, -1, 224 ) == CommandBufferConstantsCheck::Stop );
static_assert( CheckCommandBufferConstants( 0, 225, 224 ) == CommandBufferConstantsCheck::Stop );
static_assert( CheckCommandBufferConstants( 0, 0x7fffffff, 224 ) == CommandBufferConstantsCheck::Stop );

// dimhotepus: Is the index in [0, nLimit)?
[[nodiscard]] constexpr bool IsCommandBufferIndexValid( int nIndex, int nLimit ) noexcept
{
	return nIndex >= 0 && nIndex < nLimit;
}

static_assert( IsCommandBufferIndexValid( 0, 16 ) );
static_assert( IsCommandBufferIndexValid( 15, 16 ) );
static_assert( !IsCommandBufferIndexValid( 16, 16 ) );
static_assert( !IsCommandBufferIndexValid( -1, 16 ) );
static_assert( !IsCommandBufferIndexValid( 0, 0 ) );

#endif // SHADERAPI_COMMANDBUFFERREADER_H
