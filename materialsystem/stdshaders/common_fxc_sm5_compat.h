//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Shader Model 5 (stdshader_dx11) compatibility for SM2/SM3 era
//          stdshaders.  Included first by common_fxc.h.
//
//=============================================================================//
#ifndef COMMON_FXC_SM5_COMPAT_H_
#define COMMON_FXC_SM5_COMPAT_H_

#if defined( SHADER_MODEL_VS_5_0 ) || defined( SHADER_MODEL_PS_5_0 )

// dimhotepus: Shader Model 4+ build of stdshaders (shaderapidx11).
#define SHADER_MODEL_SM5 1

// The SM5 build mirrors the shader model Direct3D 9 shader API runs on SM3
// hardware, so the same code paths and combos are used:
//   * SM2.0b (ps_2_b / vs_2_0) by default,
//   * SM3.0 when the .fxc defines SHADER_MODEL_SM5_COMPAT_30 before including
//     common headers (shaders the C++ selects with SupportsShaderModel_3_0()).
// Combos are tagged [ps50] / [vs50] next to the matching [ps20b] / [vs20] /
// [ps30] / [vs30] tags.
#if defined( SHADER_MODEL_SM5_COMPAT_30 )
	#if defined( SHADER_MODEL_VS_5_0 )
		#define SHADER_MODEL_VS_3_0 1
	#else
		#define SHADER_MODEL_PS_3_0 1
	#endif
#else
	#if defined( SHADER_MODEL_VS_5_0 )
		#define SHADER_MODEL_VS_2_0 1
	#else
		#define SHADER_MODEL_PS_2_B 1
	#endif
#endif

// Constant buffer layout, shaderapidx11 emulates Direct3D 9 register files:
//   b0 ($Globals): float registers.  "register( cN )" on a global is offset
//                  N * 16 bytes in $Globals, one buffer per shader stage.
//   b1:            vertex shader integer (i0..i15) and boolean (b0..b15)
//                  registers, see D3D9_INT_BOOL_CONSTANTS below.
//   b2:            pixel shader alpha test emulation, see FinalOutput in
//                  common_ps_fxc.h.
// Float registers hold floats: declare int / bool values living in "c"
// registers as float and convert, D3D9 converted them implicitly.
#define D3D9_FLOAT_CONSTANT_BUFFER_SLOT		0
#define D3D9_INT_BOOL_CONSTANT_BUFFER_SLOT	1
#define D3D9_ALPHA_TEST_CONSTANT_BUFFER_SLOT	2

// Source has no 1D textures: tex1D samples Wx1 2D textures (lightwarp, gamma
// table, color ramps).  D3D9 accepts a 2D texture on a 1D sampler, D3D11
// fails the draw when the bound view's type differs from the declared one,
// so sample them as 2D.
#if defined( SHADER_MODEL_PS_5_0 )
	#define sampler1D sampler2D
	#define tex1D( s, t ) tex2D( s, float2( ( t ), 0.5f ) )
#endif

#define D3D9_INT_BOOL_CONSTANTS \
	cbuffer D3D9IntBoolConstants : register( b1 ) \
	{ \
		int4 g_D3D9IntRegisters[16]; \
		uint4 g_D3D9BoolRegisters[16]; \
	};

#endif // SHADER_MODEL_VS_5_0 || SHADER_MODEL_PS_5_0

#endif // COMMON_FXC_SM5_COMPAT_H_
