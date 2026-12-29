//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// Define local cl_dll hooks to the renderable textures in material system
//
//=============================================================================//

#ifndef RENDERTARGETS_H
#define RENDERTARGETS_H

ITexture *GetPowerOfTwoFrameBufferTexture( void );
ITexture *GetFullFrameFrameBufferTexture( int textureIndex );
ITexture *GetWaterReflectionTexture( void );
ITexture *GetWaterRefractionTexture( void );
ITexture *GetFullscreenTexture( void );
ITexture *GetCameraTexture( void );
ITexture *GetFullFrameDepthTexture( void );

// SmallBufferHDRx=r16g16b16a16 quarter-sized texture
ITexture *GetSmallBufferHDR0( void );
ITexture *GetSmallBufferHDR1( void );

ITexture *GetSmallBuffer0( void );							// quarter-sized texture, same fmt as screen
ITexture *GetSmallBuffer1( void );							// quarter-sized texture, same fmt as screen

#define MAX_TEENY_TEXTURES 3

ITexture *GetTeenyTexture(int which);						// tiny 32x32 texture, always 8888

// dimhotepus: Float HDR only, NULL otherwise. The full-frame and water
// targets are FP16 there, but the back buffer is 8-bit with gamma values;
// copy it into these, as integer HDR copies it into 8-bit targets.
ITexture *GetFullFrameLDRTexture( void );					// full frame, back buffer format
ITexture *GetScreenEffectLDRTexture( void );				// 1024x1024 (picmip) RGBA8888, as _rt_WaterRefraction

class IMatRenderContext;
// dimhotepus: GetFullFrameLDRTexture() while the render target is 8-bit (the
// back buffer), NULL while it is FP16 (_rt_FullFrameFB): the target to copy
// it into instead of _rt_FullFrameFB1.
ITexture *GetFullFrameLDRCopyTexture( IMatRenderContext *pRenderContext );

void ReleaseRenderTargets( void );

#endif // RENDERTARGETS_H
