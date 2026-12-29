//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: shader for drawing sprites as cards, with animation frame lerping
//
// $Header: $
// $NoKeywords: $
//===========================================================================//

#include <atomic>
#include <cfloat>
#include "BaseVSShader.h"
#include "convar.h"
#include "blended_pass_fog_helper.h"

// STDSHADER_DX9_DLL_EXPORT
#include "spritecard_ps20.inc"
#ifdef STDSHADER_DX11
#include "spritecard_ps50.inc"
#include "spritecard_vs50.inc"
#include "splinecard_vs50.inc"
#else
#include "spritecard_ps20b.inc"
#include "spritecard_vs20.inc"
#include "splinecard_vs20.inc"
#endif

#if SUPPORT_DX8
// STDSHADER_DX8_DLL_EXPORT
#include "spritecard_vs11.inc"
#include "spritecard_ps11.inc"
#include "splinecard_vs11.inc"
#endif

#include "tier0/icommandline.h" //command line

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

#define DEFAULT_PARTICLE_FEATHERING_ENABLED 1

#ifdef STDSHADER_DX8_DLL_EXPORT
DEFINE_FALLBACK_SHADER( Spritecard, Spritecard_DX8 )
#endif

// dimhotepus: mat_spritecard_guards for the render thread (the far fade constants), as
// mat_spritecard_fog below.
static std::atomic_bool s_bSpriteCardGuards{ true };

// dimhotepus: The SpriteCard convars are in the DirectX 9 / 11 builds only. At DirectX 9 levels
// the DX8 DLL loads beside the DX9 one, and a convar defined in both is linked to the copy
// registered first (the DX8 one): only its change callback runs, so the DX9 mirrors never
// changed. The DX8 build (Spritecard_DX8) keeps the defaults of the mirrors.
#ifdef STDSHADER_DX9_DLL_EXPORT
static void OnSpriteCardGuardsChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bSpriteCardGuards.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_spritecard_guards( "mat_spritecard_guards", "1", FCVAR_NONE,
	"SpriteCard: 1 treats a negative $farfadeinterval as 0 (a hard cut at $maxdistance; it hid "
	"near particles and showed far ones) and sends no infinite far fade factor; materials "
	"loaded after mat_reduceparticles went back to 0 get soft particles again (also "
	"ParticleSphere). 0 as before (Valve).",
	OnSpriteCardGuardsChanged );
#endif

int GetDefaultDepthFeatheringValue( void ) //Allow the command-line to go against the default soft-particle value
{
	// dimhotepus: The command line part once, in a magic static (no race on its first use);
	// mat_reduceparticles on every call. It was written into the cached value, so once it was 1,
	// every material loaded later had no soft particles, also after mat_reduceparticles 0.
	static const int iCommandLineValue = []
	{
#		if( DEFAULT_PARTICLE_FEATHERING_ENABLED == 1 )
		return CommandLine()->HasParm( "-softparticlesdefaultoff" ) ? 0 : 1;
#		else
		return CommandLine()->HasParm( "-softparticlesdefaulton" ) ? 1 : 0;
#		endif
	}();
	// mat_spritecard_guards 0: once reduced, always 0, as before. Material init runs on the main
	// thread, as the original static did.
	static bool s_bReducedOnce = false;

	// On low end parts on the Mac, we reduce particles and shut off depth blending here
	static ConVarRef mat_reduceparticles( "mat_reduceparticles" );
	if ( !mat_reduceparticles.GetBool() )
	{
		return ( s_bReducedOnce && !s_bSpriteCardGuards.load( std::memory_order_relaxed ) ) ? 0 : iCommandLineValue;
	}

	s_bReducedOnce = true;
	return 0;
}

// dimhotepus: mat_spritecard_fog for the render thread: the console sets the convar on the main
// thread, its plain int is not safe to read from another thread.
static std::atomic_bool s_bSpriteCardFog{ true };
static_assert( std::atomic_bool::is_always_lock_free, "Read on the render thread every draw." );

#ifdef STDSHADER_DX9_DLL_EXPORT
static void OnSpriteCardFogChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bSpriteCardFog.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_spritecard_fog( "mat_spritecard_fog", "1", FCVAR_NONE,
	"SpriteCard particles: 1 fogs them as the world (alpha blended ones to the fog colour, "
	"additive ones to black; not with $nofog), 0 leaves them unfogged as before. Materials "
	"loaded while it is 0 fog after they reload. Needs the new shaders.",
	OnSpriteCardFogChanged );
#endif

// dimhotepus: mat_spritecard_maxlum2 for the render thread, as mat_spritecard_fog.
static std::atomic_bool s_bSpriteCardMaxLum2{ true };

#ifdef STDSHADER_DX9_DLL_EXPORT
static void OnSpriteCardMaxLum2Changed( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bSpriteCardMaxLum2.store( var.GetBool(), std::memory_order_relaxed );
}
#endif

// dimhotepus: mat_spritecard_fade for the render thread, as mat_spritecard_fog.
static std::atomic_bool s_bSpriteCardFade{ true };

#ifdef STDSHADER_DX9_DLL_EXPORT
static void OnSpriteCardFadeChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bSpriteCardFade.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_spritecard_fade( "mat_spritecard_fade", "1", FCVAR_NONE,
	"SpriteCard particles: 1 fades them out by alpha alone where alpha is their opacity, when "
	"they get too big on screen ($startfadesize / $endfadesize), far away ($maxdistance) or "
	"close with z aligned orientation; 0 fades colour and alpha as before (alpha blended "
	"particles went dark, additive ones faded quadratically). Needs the new shaders.",
	OnSpriteCardFadeChanged );
#endif

// dimhotepus: mat_splinecard_gamma for the render thread, as mat_spritecard_fog.
static std::atomic_bool s_bSplineCardGamma{ true };

#ifdef STDSHADER_DX9_DLL_EXPORT
static void OnSplineCardGammaChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bSplineCardGamma.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_splinecard_gamma( "mat_splinecard_gamma", "1", FCVAR_NONE,
	"SpriteCard ropes ($splinetype): 1 takes their colour from gamma to linear as SpriteCard "
	"particles take theirs, 0 uses it as linear, as before (too bright). Needs the new shaders.",
	OnSplineCardGammaChanged );
#endif

// dimhotepus: mat_spritecard_orientation for the render thread, as mat_spritecard_fog. Off by
// default: shipped flat SpriteCard effects were tuned with the XY plane, so 1 is opt-in.
static std::atomic_bool s_bSpriteCardOrientation{ false };

#ifdef STDSHADER_DX9_DLL_EXPORT
static void OnSpriteCardOrientationChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bSpriteCardOrientation.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_spritecard_orientation( "mat_spritecard_orientation", "0", FCVAR_NONE,
	"SpriteCard particles with orientation_type 2 / 3 (flat): 1 lays them in the particle "
	"system's orientation control point, and type 3 tilts them by the particle's yaw, as other "
	"materials do; 0 (Valve, default) as before (always in the world's XY plane, no yaw), which shipped "
	"effects were made with. Needs the new shaders.",
	OnSpriteCardOrientationChanged );

static ConVar mat_spritecard_maxlum2( "mat_spritecard_maxlum2", "1", FCVAR_NONE,
	"SpriteCard $dualsequence: 1 blends the second sequence's frames by max luminance when "
	"$maxlumframeblend2 asks for it, weighted by that sequence's frame blend; 0 as before, "
	"when $maxlumframeblend1 decided it with the first sequence's weights. Materials loaded "
	"while it is 0 follow it after they reload. Needs the new shaders.",
	OnSpriteCardMaxLum2Changed );
#endif


#ifdef STDSHADER_DX9_DLL_EXPORT
BEGIN_VS_SHADER_FLAGS( Spritecard, "Help for Spritecard", SHADER_NOT_EDITABLE )
#else
BEGIN_VS_SHADER_FLAGS( Spritecard_DX8, "Help for Spritecard_DX8", SHADER_NOT_EDITABLE )
#endif

BEGIN_SHADER_PARAMS
SHADER_PARAM( DEPTHBLEND, SHADER_PARAM_TYPE_INTEGER, "0", "fade at intersection boundaries" )
SHADER_PARAM( DEPTHBLENDSCALE, SHADER_PARAM_TYPE_FLOAT, "50.0", "Amplify or reduce DEPTHBLEND fading. Lower values make harder edges." )
SHADER_PARAM( ORIENTATION, SHADER_PARAM_TYPE_INTEGER, "0", "0 = always face camera, 1 = rotate around z, 2= parallel to ground" )
SHADER_PARAM( ADDBASETEXTURE2, SHADER_PARAM_TYPE_FLOAT, "0.0", "amount to blend second texture into frame by" )
SHADER_PARAM( OVERBRIGHTFACTOR, SHADER_PARAM_TYPE_FLOAT, "1.0", "overbright factor for texture. For HDR effects.")
SHADER_PARAM( DUALSEQUENCE, SHADER_PARAM_TYPE_INTEGER, "0", "blend two separate animated sequences.")
SHADER_PARAM( SEQUENCE_BLEND_MODE, SHADER_PARAM_TYPE_INTEGER, "0", "defines the blend mode between the images un dual sequence particles. 0 = avg, 1=alpha from first, rgb from 2nd, 2= first over second" )
SHADER_PARAM( MAXLUMFRAMEBLEND1, SHADER_PARAM_TYPE_INTEGER, "0", "instead of blending between animation frames for the first sequence, select pixels based upon max luminance" )
SHADER_PARAM( MAXLUMFRAMEBLEND2, SHADER_PARAM_TYPE_INTEGER, "0", "instead of blending between animation frames for the 2nd sequence, select pixels based upon max luminance" )
SHADER_PARAM( RAMPTEXTURE, SHADER_PARAM_TYPE_TEXTURE, "", "if specified, then the red value of the image is used to index this ramp to produce the output color" )
SHADER_PARAM( ZOOMANIMATESEQ2, SHADER_PARAM_TYPE_FLOAT, "1.0", "amount to gradually zoom between frames on the second sequence. 2.0 will double the size of a frame over its lifetime.")
SHADER_PARAM( EXTRACTGREENALPHA, SHADER_PARAM_TYPE_INTEGER, "0", "grayscale data sitting in green/alpha channels")
SHADER_PARAM( ADDOVERBLEND, SHADER_PARAM_TYPE_INTEGER, "0", "use ONE:INVSRCALPHA blending")
SHADER_PARAM( ADDSELF, SHADER_PARAM_TYPE_FLOAT, "0.0", "amount of base texture to additively blend in" )
SHADER_PARAM( BLENDFRAMES, SHADER_PARAM_TYPE_BOOL, "1", "whether or not to smoothly blend between animated frames" )
SHADER_PARAM( MINSIZE, SHADER_PARAM_TYPE_FLOAT, "0.0", "minimum screen fractional size of particle")
SHADER_PARAM( STARTFADESIZE, SHADER_PARAM_TYPE_FLOAT, "10.0", "screen fractional size to start fading particle out")
SHADER_PARAM( ENDFADESIZE, SHADER_PARAM_TYPE_FLOAT, "20.0", "screen fractional size to finish fading particle out")
SHADER_PARAM( MAXSIZE, SHADER_PARAM_TYPE_FLOAT, "20.0", "maximum screen fractional size of particle")
SHADER_PARAM( USEINSTANCING, SHADER_PARAM_TYPE_BOOL, "1", "whether to use GPU vertex instancing (submit 1 vert per particle quad)")
SHADER_PARAM( SPLINETYPE, SHADER_PARAM_TYPE_INTEGER, "0", "spline type 0 = none,  1=ctamull rom")
SHADER_PARAM( MAXDISTANCE, SHADER_PARAM_TYPE_FLOAT, "100000.0", "maximum distance to draw particles at")
SHADER_PARAM( FARFADEINTERVAL, SHADER_PARAM_TYPE_FLOAT, "400.0", "interval over which to fade out far away particles")
// dimhotepus: The particle renderer sets it (C_OP_RenderSprites, orientation_type 2 / 3): the
// orientation control point's transform. SpriteCard had no such parameter, so it was dropped.
SHADER_PARAM( ORIENTATIONMATRIX, SHADER_PARAM_TYPE_MATRIX, "center .5 .5 scale 1 1 rotate 0 translate 0 0", "orientation 2: the frame to lay the particles in (set by the particle renderer)" )
END_SHADER_PARAMS

SHADER_INIT_PARAMS()
{
	INIT_FLOAT_PARM( MAXDISTANCE, 100000.0);
	INIT_FLOAT_PARM( FARFADEINTERVAL, 400.0);
	INIT_FLOAT_PARM( MAXSIZE, 20.0 );
	INIT_FLOAT_PARM( ENDFADESIZE, 20.0 );
	INIT_FLOAT_PARM( STARTFADESIZE, 10.0 );
	INIT_FLOAT_PARM( DEPTHBLENDSCALE, 50.0 );
	INIT_FLOAT_PARM( OVERBRIGHTFACTOR, 1.0 );
	INIT_FLOAT_PARM( ADDBASETEXTURE2, 0.0 );
	INIT_FLOAT_PARM( ADDSELF, 0.0 );
	INIT_FLOAT_PARM( ZOOMANIMATESEQ2, 0.0 );

	if ( !params[DEPTHBLEND]->IsDefined() )
	{
		params[ DEPTHBLEND ]->SetIntValue( GetDefaultDepthFeatheringValue() );
	}
	if ( !g_pHardwareConfig->SupportsPixelShaders_2_b() )
	{
		params[ DEPTHBLEND ]->SetIntValue( 0 );
	}
	if ( !params[DUALSEQUENCE]->IsDefined() )
	{
		params[DUALSEQUENCE]->SetIntValue( 0 );
	}
	if ( !params[MAXLUMFRAMEBLEND1]->IsDefined() )
	{
		params[MAXLUMFRAMEBLEND1]->SetIntValue( 0 );
	}
	if ( !params[MAXLUMFRAMEBLEND2]->IsDefined() )
	{
		params[MAXLUMFRAMEBLEND2]->SetIntValue( 0 );
	}
	if ( !params[EXTRACTGREENALPHA]->IsDefined() )
	{
		params[EXTRACTGREENALPHA]->SetIntValue( 0 );
	}
	if ( !params[ADDOVERBLEND]->IsDefined() )
	{
		params[ADDOVERBLEND]->SetIntValue( 0 );
	}
	if ( !params[BLENDFRAMES]->IsDefined() )
	{
		params[ BLENDFRAMES ]->SetIntValue( 1 );
	}
	if ( !params[USEINSTANCING]->IsDefined() )
	{
		params[ USEINSTANCING ]->SetIntValue( IsX360() ? 1 : 0 );
	}
	SET_FLAGS2( MATERIAL_VAR2_IS_SPRITECARD );
}

SHADER_FALLBACK
{
#ifdef STDSHADER_DX9_DLL_EXPORT
	if ( g_pHardwareConfig->GetDXSupportLevel() < 90 )
		return "SpriteCard_DX8";
#endif
#ifdef STDSHADER_DX8_DLL_EXPORT
	// STDSHADER_DX8_DLL_EXPORT
	if ( g_pHardwareConfig->GetDXSupportLevel() < 80 )
		return "Wireframe";
#endif
	return 0;
}

SHADER_INIT
{
#ifdef STDSHADER_DX9_DLL_EXPORT
	const bool bDX8 = false;
#endif
#ifdef STDSHADER_DX8_DLL_EXPORT
	const bool bDX8 = true;
#endif

	SET_FLAGS2( MATERIAL_VAR2_LIGHTING_VERTEX_LIT );

	if ( params[BASETEXTURE]->IsDefined() )
	{
		bool bExtractGreenAlpha = false;
		if ( params[EXTRACTGREENALPHA]->IsDefined() )
		{
			bExtractGreenAlpha = params[EXTRACTGREENALPHA]->GetIntValue() != 0;
		}

		LoadTexture( BASETEXTURE, !bExtractGreenAlpha && !bDX8 ? TEXTUREFLAGS_SRGB : 0 );
	}
	if ( params[RAMPTEXTURE]->IsDefined() )
	{
		LoadTexture( RAMPTEXTURE, TEXTUREFLAGS_SRGB );
	}
}

SHADER_DRAW
{
#ifdef STDSHADER_DX9_DLL_EXPORT
	const bool bDX8 = false;
#endif
#ifdef STDSHADER_DX8_DLL_EXPORT
	const bool bDX8 = true;
#endif
	bool bUseRampTexture = (! bDX8 ) && ( params[RAMPTEXTURE]->IsDefined() );
	bool bZoomSeq2 = (! bDX8 ) && ( ( params[ZOOMANIMATESEQ2]->GetFloatValue()) > 1.0 );
	bool bDepthBlend = (! bDX8 ) && ( params[DEPTHBLEND]->GetIntValue() != 0 );
	bool bAdditive2ndTexture = params[ADDBASETEXTURE2]->GetFloatValue() != 0.0;
	int nSplineType = params[SPLINETYPE]->GetIntValue();
	// dimhotepus: ONE:INVSRCALPHA blending, colour premultiplied by alpha (the shader does it
	// for $addbasetexture2 and $addself, the texture for $addoverblend).
	const bool bPremultiplied = bAdditive2ndTexture || params[ADDOVERBLEND]->GetIntValue() != 0 ||
		params[ADDSELF]->GetFloatValue() != 0.0f;

	SHADOW_STATE
	{
		bool bSecondSequence = params[DUALSEQUENCE]->GetIntValue() != 0;
		// dimhotepus: MAXLUMFRAMEBLEND2 was set from $maxlumframeblend1, so $maxlumframeblend2 did
		// nothing. With mat_spritecard_maxlum2 the variant is on for either, and c1.z picks which
		// one counts; 0: $maxlumframeblend1 alone, as before. != 0: values above 1 picked another
		// variant.
		const bool bMaxLumFrameBlend1 = params[MAXLUMFRAMEBLEND1]->GetIntValue() != 0;
		const bool bMaxLumFrameBlend2 = bSecondSequence && ( bMaxLumFrameBlend1 ||
			( s_bSpriteCardMaxLum2.load( std::memory_order_relaxed ) && params[MAXLUMFRAMEBLEND2]->GetIntValue() != 0 ) );
		bool bExtractGreenAlpha = (! bDX8 ) && ( params[EXTRACTGREENALPHA]->GetIntValue() != 0 );
		bool bBlendFrames = (! bDX8 ) && ( params[BLENDFRAMES]->GetIntValue() != 0 );
		if ( nSplineType )
		{
			bBlendFrames = false;
		}
		bool bAddSelf = params[ADDSELF]->GetFloatValue() != 0.0;
		bool bUseInstancing = IsX360() ? ( params[ USEINSTANCING ]->GetIntValue() != 0 ) : false;
		if ( nSplineType )
			bUseInstancing = false;

		// draw back-facing because of yaw spin
		pShaderShadow->EnableCulling( false );

		// Be sure not to write to dest alpha
		pShaderShadow->EnableAlphaWrites( false );

		pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );
		if ( bDX8 )
			pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );

		if ( bAdditive2ndTexture && bDX8 )
			pShaderShadow->EnableTexture( SHADER_SAMPLER3, true );

		if ( bUseRampTexture )
		{
			pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER1, true );
		}

		if ( bDepthBlend )
		{
			pShaderShadow->EnableTexture( SHADER_SAMPLER2, true );
		}

		if ( bAdditive2ndTexture || bAddSelf )
			pShaderShadow->EnableAlphaTest( false );
		else
			pShaderShadow->EnableAlphaTest( true );

		pShaderShadow->AlphaFunc( SHADER_ALPHAFUNC_GREATER, 0.01f );

		if ( bPremultiplied )
		{
			EnableAlphaBlending( SHADER_BLEND_ONE, SHADER_BLEND_ONE_MINUS_SRC_ALPHA );
		}
		else
		{
			if ( IS_FLAG_SET(MATERIAL_VAR_ADDITIVE) )
			{
				EnableAlphaBlending( SHADER_BLEND_SRC_ALPHA, SHADER_BLEND_ONE );
			}
			else
			{
				EnableAlphaBlending( SHADER_BLEND_SRC_ALPHA, SHADER_BLEND_ONE_MINUS_SRC_ALPHA );
			}
		}

		// dimhotepus: Fog: SpriteCard set none, particles stayed unfogged. The fog mode gives the
		// pixel shader its fog parameters and colour (black for additive blending), and $nofog
		// keeps it off. Premultiplied blending takes the fog colour times alpha in the shader.
		// Only when mat_spritecard_fog is on: hardware fog (DirectX 9, r_pixelfog 0) uses the
		// vertex shader's fog, which shaders built before do not write.
		if ( !bDX8 && s_bSpriteCardFog.load( std::memory_order_relaxed ) )
		{
			if ( !bPremultiplied && IS_FLAG_SET( MATERIAL_VAR_ADDITIVE ) )
			{
				FogToBlack();
			}
			else
			{
				FogToFogColor();
			}
		}

		unsigned int flags = VERTEX_POSITION | VERTEX_COLOR;
		static int s_TexCoordSize[8]={4,				// 0 = sheet bounding uvs, frame0
			4,				// 1 = sheet bounding uvs, frame 1
			4,				// 2 = frame blend, rot, radius, ???
			2,				// 3 = corner identifier ( 0/0,1/0,1/1, 1/0 )
			4,				// 4 = texture 2 bounding uvs
			4,				// 5 = second sequence bounding uvs, frame0
			4,				// 6 = second sequence bounding uvs, frame1
			4,				// 7 = second sequence frame blend, ?,?,?
		};
		static int s_TexCoordSizeSpline[]={4,				// 0 = sheet bounding uvs, frame0
			4,				// 1 = sheet bounding uvs, frame 1
			4,				// 2 = frame blend, rot, radius, ???
			4,				// 3 = corner identifier ( 0/0,1/0,1/1, 1/0 )
			4,				// 4 = texture 2 bounding uvs
			4,				// 5 = second sequence bounding uvs, frame0
			4,				// 6 = second sequence bounding uvs, frame1
			4,				// 7 = second sequence frame blend, ?,?,?
		};

		int numTexCoords = 4;
		if ( true /* bAdditive2ndTexture */ ) // there is no branch for 2nd texture in the VS! -henryg
		{
			numTexCoords = 5;
		}
		if ( bSecondSequence )
		{
			// the whole shebang - 2 sequences, with a possible multi-image sequence first
			numTexCoords = 8;
		}
		pShaderShadow->VertexShaderVertexFormat( flags,
			numTexCoords, 
			nSplineType? s_TexCoordSizeSpline : s_TexCoordSize, 0 );

		if ( bDX8 )
		{
#if SUPPORT_DX8
			if ( nSplineType )
			{
				DECLARE_STATIC_VERTEX_SHADER( splinecard_vs11 );
				SET_STATIC_VERTEX_SHADER( splinecard_vs11 );
			}
			else
			{
				DECLARE_STATIC_VERTEX_SHADER( spritecard_vs11 );
				if ( bSecondSequence )
					bAdditive2ndTexture = false;
				SET_STATIC_VERTEX_SHADER_COMBO( DUALSEQUENCE, false );
				SET_STATIC_VERTEX_SHADER_COMBO( ZOOM_ANIMATE_SEQ2, false );
				SET_STATIC_VERTEX_SHADER_COMBO( EXTRACTGREENALPHA, bExtractGreenAlpha );
				SET_STATIC_VERTEX_SHADER( spritecard_vs11 );
			}

			DECLARE_STATIC_PIXEL_SHADER( spritecard_ps11 );
			SET_STATIC_PIXEL_SHADER_COMBO( ADDBASETEXTURE2, bAdditive2ndTexture );
			SET_STATIC_PIXEL_SHADER_COMBO( ADDSELF, bAddSelf );
			SET_STATIC_PIXEL_SHADER_COMBO( USEALPHAASRGB, bSecondSequence );
			SET_STATIC_PIXEL_SHADER( spritecard_ps11 );
#endif
		}
		else
		{
			if ( nSplineType )
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_VERTEX_SHADER( splinecard_vs50 );
				SET_STATIC_VERTEX_SHADER( splinecard_vs50 );
#else
				DECLARE_STATIC_VERTEX_SHADER( splinecard_vs20 );
				SET_STATIC_VERTEX_SHADER( splinecard_vs20 );
#endif
			}
			else
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_VERTEX_SHADER( spritecard_vs50 );
#else
				DECLARE_STATIC_VERTEX_SHADER( spritecard_vs20 );
#endif
				SET_STATIC_VERTEX_SHADER_COMBO( DUALSEQUENCE, bSecondSequence );
				SET_STATIC_VERTEX_SHADER_COMBO( ZOOM_ANIMATE_SEQ2, bZoomSeq2 );
				SET_STATIC_VERTEX_SHADER_COMBO( EXTRACTGREENALPHA, bExtractGreenAlpha );
				SET_STATIC_VERTEX_SHADER_COMBO( USE_INSTANCING, bUseInstancing );
#ifdef STDSHADER_DX11
				SET_STATIC_VERTEX_SHADER( spritecard_vs50 );
#else
				SET_STATIC_VERTEX_SHADER( spritecard_vs20 );
#endif
			}

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_PIXEL_SHADER( spritecard_ps50 );
#else
				DECLARE_STATIC_PIXEL_SHADER( spritecard_ps20b );
#endif
				SET_STATIC_PIXEL_SHADER_COMBO( ADDBASETEXTURE2, bAdditive2ndTexture );
				SET_STATIC_PIXEL_SHADER_COMBO( ADDSELF, bAddSelf );
				SET_STATIC_PIXEL_SHADER_COMBO( ANIMBLEND, bBlendFrames );
				SET_STATIC_PIXEL_SHADER_COMBO( DUALSEQUENCE, bSecondSequence );
				SET_STATIC_PIXEL_SHADER_COMBO( SEQUENCE_BLEND_MODE, bSecondSequence ? params[SEQUENCE_BLEND_MODE]->GetIntValue() : 0 );
				SET_STATIC_PIXEL_SHADER_COMBO( MAXLUMFRAMEBLEND1, bMaxLumFrameBlend1 );
				SET_STATIC_PIXEL_SHADER_COMBO( MAXLUMFRAMEBLEND2, bMaxLumFrameBlend2 );
				SET_STATIC_PIXEL_SHADER_COMBO( COLORRAMP, bUseRampTexture );
				SET_STATIC_PIXEL_SHADER_COMBO( EXTRACTGREENALPHA, bExtractGreenAlpha );
				SET_STATIC_PIXEL_SHADER_COMBO( DEPTHBLEND, bDepthBlend );
#ifdef STDSHADER_DX11
				SET_STATIC_PIXEL_SHADER( spritecard_ps50 );
#else
				SET_STATIC_PIXEL_SHADER( spritecard_ps20b );
#endif
			}
			else
			{
				DECLARE_STATIC_PIXEL_SHADER( spritecard_ps20 );
				SET_STATIC_PIXEL_SHADER_COMBO( ADDBASETEXTURE2, bAdditive2ndTexture );
				SET_STATIC_PIXEL_SHADER_COMBO( DUALSEQUENCE, bSecondSequence );
				SET_STATIC_PIXEL_SHADER_COMBO( ADDSELF, bAddSelf );
				SET_STATIC_PIXEL_SHADER_COMBO( ANIMBLEND, bBlendFrames );
				SET_STATIC_PIXEL_SHADER_COMBO( SEQUENCE_BLEND_MODE, bSecondSequence ? params[SEQUENCE_BLEND_MODE]->GetIntValue() : 0 );
				SET_STATIC_PIXEL_SHADER_COMBO( MAXLUMFRAMEBLEND1, bMaxLumFrameBlend1 );
				SET_STATIC_PIXEL_SHADER_COMBO( MAXLUMFRAMEBLEND2, bMaxLumFrameBlend2 );
				SET_STATIC_PIXEL_SHADER_COMBO( COLORRAMP, bUseRampTexture );
				SET_STATIC_PIXEL_SHADER_COMBO( EXTRACTGREENALPHA, bExtractGreenAlpha );
				SET_STATIC_PIXEL_SHADER( spritecard_ps20 );
			}

			if ( !bDX8 )
				pShaderShadow->EnableSRGBWrite( true );

			if( !bExtractGreenAlpha && !bDX8 )
				pShaderShadow->EnableSRGBRead( SHADER_SAMPLER0, true );
		}
	}
	DYNAMIC_STATE
	{
		BindTexture( SHADER_SAMPLER0, BASETEXTURE, FRAME );

		if ( bDX8 )										// bind on 2nd sampelr so we can lerp
			BindTexture( SHADER_SAMPLER1, BASETEXTURE, FRAME );

		if ( bDX8 && bAdditive2ndTexture )
			BindTexture( SHADER_SAMPLER3, BASETEXTURE, FRAME );

		if ( bUseRampTexture && ( !bDX8 ) )
		{
			BindTexture( SHADER_SAMPLER1, RAMPTEXTURE, FRAME );
		}

		if ( bDepthBlend )
		{
			pShaderAPI->BindStandardTexture( SHADER_SAMPLER2, TEXTURE_FRAME_BUFFER_FULL_DEPTH );
		}

		LoadViewportTransformScaledIntoVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_10 );

		int nOrientation = params[ORIENTATION]->GetIntValue();
		nOrientation = clamp( nOrientation, 0, 2 );

		// We need these only when screen-orienting
		if ( nOrientation == 0 )
		{
			LoadModelViewMatrixIntoVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0 );
			LoadProjectionMatrixIntoVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_3 );
		}
		else if ( nOrientation == 2 && !bDX8 )
		{
			// dimhotepus: Orientation 2's frame for the new vertex shaders (cOrientationAxes): the
			// rotation columns of $orientationMatrix (texture top, left, normal), and 1 in .w to
			// tilt by the yaw for orientation_type 3, which clamps to 2 above. The vertex shader
			// laid them in the world's XY plane, without yaw. mat_spritecard_orientation 0: X, Y,
			// Z, as before.
			float vAxes[3][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } };
			if ( s_bSpriteCardOrientation.load( std::memory_order_relaxed ) )
			{
				const VMatrix &mat = params[ORIENTATIONMATRIX]->GetMatrixValue();
				for ( int nAxis = 0; nAxis < 3; ++nAxis )
				{
					for ( int i = 0; i < 3; ++i )
					{
						vAxes[nAxis][i] = mat.m[i][nAxis];
					}
				}
				vAxes[0][3] = ( params[ORIENTATION]->GetIntValue() == 3 ) ? 1.0f : 0.0f;
			}
			pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0, vAxes[0], 3 );
		}

		if ( bZoomSeq2 )
		{
			float flZScale=1.0f/(params[ZOOMANIMATESEQ2]->GetFloatValue());
			float C0[4]={ 0.5f*(1.0f+flZScale), flZScale, 0, 0 };
			pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_7, C0,
				ssize(C0)/4 );
		}

		// set fade constants in vsconsts 8 and 9
		const bool bGuards = s_bSpriteCardGuards.load( std::memory_order_relaxed );
		const float flMaxDistance = params[MAXDISTANCE]->GetFloatValue();
		// dimhotepus: A negative interval put the fade start beyond $maxdistance with a negative
		// factor: near particles hidden, far ones shown. As 0: a hard cut at $maxdistance.
		const float flFarFadeInterval = params[FARFADEINTERVAL]->GetFloatValue();
		const float flStartFade = max( 1.f, flMaxDistance - ( bGuards ? max( 0.f, flFarFadeInterval ) : flFarFadeInterval ) );
		const float flFarFadeRange = flMaxDistance - flStartFade;
		// dimhotepus: No range (interval 0, or $maxdistance 1) divided by 0: an infinite factor,
		// NaN at the start distance (0 * inf). FLT_MAX cuts as hard, without the NaN. A negative
		// range ($maxdistance below 1) keeps its factor, which never hides them, as before.
		const float flFarFadeFactor = ( flFarFadeRange != 0.0f || !bGuards ) ? static_cast<float>( 1.0 / flFarFadeRange ) : FLT_MAX;

		const bool bFog = !bDX8 && s_bSpriteCardFog.load( std::memory_order_relaxed );
		// dimhotepus: VC0[7], read by the new vertex shaders: 1 fades alpha alone, where alpha is
		// the opacity: alpha and additive blending, and premultiplied blending where the pixel
		// shader premultiplies by that alpha ($addbasetexture2 without $ramptexture, which it
		// leaves unpremultiplied, wins over $addself). Not for a premultiplied texture
		// ($addoverblend alone): its colour and alpha fade together.
		const bool bAddSelf = params[ADDSELF]->GetFloatValue() != 0.0f;
		const bool bFadeAlphaOnly = bAdditive2ndTexture ? !bUseRampTexture : ( bAddSelf || !bPremultiplied );
		const bool bFadeFix = s_bSpriteCardFade.load( std::memory_order_relaxed ) && bFadeAlphaOnly;
		// dimhotepus: VC0[6], read by the new vertex shaders: hardware fog (DirectX 9,
		// r_pixelfog 0) 1 on, 0 off. Off for premultiplied blending, where it would add the fog
		// colour where the particle is transparent. So with r_pixelfog 0 premultiplied particles
		// ($addself, $addoverblend, $addbasetexture2) stay unfogged: the shader API then rigs the
		// pixel fog parameters to no fog and gives no fog colour (c29 black), so the pixel shader
		// cannot fog them either. With pixel fog (the default, DX11, float HDR) they are fogged.
		float VC0[8]={ params[MINSIZE]->GetFloatValue(), params[MAXSIZE]->GetFloatValue(),
			params[STARTFADESIZE]->GetFloatValue(), params[ENDFADESIZE]->GetFloatValue(),
			flStartFade, flFarFadeFactor,
			( bFog && !bPremultiplied ) ? 1.0f : 0.0f,
			// dimhotepus: VC0[7] for ropes: their colour from gamma to linear (splinecard_vsxx.fxc).
			( nSplineType ? s_bSplineCardGamma.load( std::memory_order_relaxed ) : bFadeFix ) ? 1.0f : 0.0f };

		pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_8, VC0, ssize(VC0)/4 );

		pShaderAPI->SetDepthFeatheringPixelShaderConstant( 2, params[DEPTHBLENDSCALE]->GetFloatValue() );

		float C0[4]={ params[ADDBASETEXTURE2]->GetFloatValue(),
			params[OVERBRIGHTFACTOR]->GetFloatValue(),
			params[ADDSELF]->GetFloatValue(),
			0.0f };

		if ( bDX8 && ( !bAdditive2ndTexture ) )	// deal with 0..1 limit for pix shader constants
		{
			C0[2] *= 0.25;
			C0[1] *= 0.25;
		}

		pShaderAPI->SetPixelShaderConstant( 0, C0, ssize(C0)/4 );

		// dimhotepus: The DX8 build (Spritecard_DX8, dxlevel 80 / 81) has none of this: its
		// ps11 reads c0 alone, and at those levels the shader API keeps 8 pixel shader constants,
		// so the fog registers (c11, c12) were written past its constant arrays.
		if ( !bDX8 )
		{
			// dimhotepus: Fog for the new pixel shaders, as the blended passes over VertexLitGeneric
			// fog (blended_pass_fog_fxc.h), and c1: x 1 on, y 1 premultiplied (fog colour times alpha).
			SetConstantFogRegisters( pShaderAPI );
			// dimhotepus: c1.z 1 blends the second sequence by max luminance (MAXLUMFRAMEBLEND2 on), as
			// $maxlumframeblend2 says (mat_spritecard_maxlum2) or $maxlumframeblend1 did; c1.w 1 weights
			// by the second sequence's frame blend, 0 by the first's as before.
			const bool bMaxLum2Fix = s_bSpriteCardMaxLum2.load( std::memory_order_relaxed );
			const bool bMaxLum2 = params[bMaxLum2Fix ? MAXLUMFRAMEBLEND2 : MAXLUMFRAMEBLEND1]->GetIntValue() != 0;
			const float vControl[4] = { bFog ? 1.0f : 0.0f, bPremultiplied ? 1.0f : 0.0f,
				bMaxLum2 ? 1.0f : 0.0f, bMaxLum2Fix ? 1.0f : 0.0f };
			pShaderAPI->SetPixelShaderConstant( 1, vControl, 1 );
#if !defined( STDSHADER_DX11 )
			if ( bFog )
			{
				static std::atomic_bool s_bWarned{ false };
				WarnHardwareFogNeedsNewShaders( pShaderAPI, params, s_bWarned,
					"r_pixelfog 0: SpriteCard particles need shaders built with their fog fix; older shaders draw them fully fogged (mat_spritecard_fog 0, then mat_reloadallmaterials, avoids it).\n" );
			}
#endif
		}

		if ( g_pHardwareConfig->GetDXSupportLevel() < 90 )
		{
#if SUPPORT_DX8
			if ( nSplineType )
			{
				DECLARE_DYNAMIC_VERTEX_SHADER( splinecard_vs11 );
				SET_DYNAMIC_VERTEX_SHADER( splinecard_vs11 );
			}
			else
			{
				DECLARE_DYNAMIC_VERTEX_SHADER( spritecard_vs11 );
				SET_DYNAMIC_VERTEX_SHADER_COMBO( ORIENTATION, nOrientation );
				SET_DYNAMIC_VERTEX_SHADER( spritecard_vs11 );
			}
#endif
		}
		else
		{
			if ( nSplineType )
			{
#ifdef STDSHADER_DX11
				DECLARE_DYNAMIC_VERTEX_SHADER( splinecard_vs50 );
				SET_DYNAMIC_VERTEX_SHADER( splinecard_vs50 );
#else
				DECLARE_DYNAMIC_VERTEX_SHADER( splinecard_vs20 );
				SET_DYNAMIC_VERTEX_SHADER( splinecard_vs20 );
#endif
			}
			else
			{
#ifdef STDSHADER_DX11
				DECLARE_DYNAMIC_VERTEX_SHADER( spritecard_vs50 );
#else
				DECLARE_DYNAMIC_VERTEX_SHADER( spritecard_vs20 );
#endif
				SET_DYNAMIC_VERTEX_SHADER_COMBO( ORIENTATION, nOrientation );
#ifdef STDSHADER_DX11
				SET_DYNAMIC_VERTEX_SHADER( spritecard_vs50 );
#else
				SET_DYNAMIC_VERTEX_SHADER( spritecard_vs20 );
#endif
			}
		}
	}
	Draw( );
}
END_SHADER
