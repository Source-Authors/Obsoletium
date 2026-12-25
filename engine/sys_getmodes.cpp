//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//===========================================================================//

#if defined( USE_SDL )
#undef PROTECTED_THINGS_ENABLE
#include "include/SDL3/SDL.h"
#include "include/SDL3/SDL_syswm.h"
#endif

#if defined( _WIN32 )
#include "winlite.h"
#elif defined(POSIX)
typedef void *HDC;
#endif

#include "appframework/ilaunchermgr.h"

#include "tier0/basetypes.h"
#include "sysexternal.h"
#include "cmd.h"
#include "modelloader.h"
#include "gl_matsysiface.h"
#include "vmodes.h"
#include "modes.h"
#include "ivideomode.h"
#include "igame.h"
#include "iengine.h"
#include "engine_launcher_api.h"
#include "iregistry.h"
#include "common.h"
#include "tier0/icommandline.h"
#include "cl_main.h"
#include "filesystem_engine.h"
#include "host.h"
#include "gl_model_private.h"
#include "bitmap/tgawriter.h"
#include "vtf/vtf.h"
#include "materialsystem/materialsystem_config.h"
#include "materialsystem/itexture.h"
#include "materialsystem/imaterialsystemhardwareconfig.h"
#include "libjpeg-turbo/src/jpeglib.h"
#include "vgui/ISurface.h"
#include "vgui_controls/Controls.h"
#include "gl_shader.h"
#include "sys_dll.h"
#include "materialsystem/imaterial.h"
#include "IHammer.h"
#include "sourcevr/isourcevirtualreality.h"
#include "tier2/tier2.h"
#include "tier2/renderutils.h"
#include "tier0/etwprof.h"
#include "video/ivideoservices.h"
#include "bitmap/float_bm.h"
#if !defined(NO_STEAM)
#include "cl_steamauth.h"
#endif

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

//-----------------------------------------------------------------------------

void CL_GetBackgroundLevelName(char *pszBackgroundName, int bufSize, bool bMapName);
void ClientDLL_HudVidInit( void );

ConVar cl_savescreenshotstosteam( "cl_savescreenshotstosteam", "0", FCVAR_HIDDEN, "Saves screenshots to the Steam's screenshot library" );
ConVar cl_screenshotusertag( "cl_screenshotusertag", "", FCVAR_HIDDEN, "User to tag in the screenshot" );
ConVar cl_screenshotlocation( "cl_screenshotlocation", "", FCVAR_HIDDEN, "Location to tag the screenshot with" );

//-----------------------------------------------------------------------------
// Purpose: Functionality shared by all video modes
//-----------------------------------------------------------------------------
class CVideoMode_Common : public IVideoMode
{
public:
                        CVideoMode_Common();
    virtual             ~CVideoMode_Common();

    // Methods of IVideoMode
    bool        Init( ) override;
    void        Shutdown( void ) override;
    vmode_t     *GetMode( int num ) override;
    int         GetModeCount( void ) override;
    void        UpdateModeList() override {}
    void        OnDesktopChanged() override;
    bool        IsWindowedMode( void ) const override;
    void        UpdateWindowPosition( void ) override;
    void        RestoreVideo( void ) override;
    void        ReleaseVideo( void ) override;
    void        DrawNullBackground( void *hdc, int w, int h ) override;
    void        InvalidateWindow() override;
    void        DrawStartupGraphic() override;
    bool        CreateGameWindow( int nWidth, int nHeight, int refreshRate, bool bWindowed, bool bBorderless ) override;
    int         GetModeWidth( void ) const override;
    int         GetModeHeight( void ) const override;
	int			GetModeStereoWidth() const override;
	int			GetModeStereoHeight() const override;
	int			GetModeUIWidth() const  override;
	int			GetModeUIHeight() const override;
    const vrect_t &GetClientViewRect( ) const override;
    void        SetClientViewRect( const vrect_t &viewRect ) override;
    void        MarkClientViewRectDirty() override;
    void        TakeSnapshotTGA( const char *pFileName ) override;
    void        TakeSnapshotTGARect( const char *pFilename, int x, int y, int w, int h, int resampleWidth, int resampleHeight, bool bPFM, CubeMapFaceIndex_t faceIndex ) override;
    void        WriteMovieFrame( const MovieInfo_t& info ) override;
    void        TakeSnapshotJPEG( const char *pFileName, int quality ) override;
    bool        TakeSnapshotJPEGToBuffer( CUtlBuffer& buf, int quality ) override;
protected:
    bool                GetInitialized( ) const;
    void                SetInitialized( bool init );
    void                AdjustWindow( int nWidth, int nHeight, int nBPP, bool bWindowed, bool bBorderless );
    void                ResetCurrentModeForNewResolution( int width, int height, bool bWindowed, bool bBorderless );
    int                 GetModeBPP( ) const { return 32; }
    void                DrawStartupVideo();
    void                ComputeStartupGraphicName( char *pBuf, int nBufLen );
	void				WriteScreenshotToSteam( uint8 *pImage, int cubImage, int width, int height );
	void				AddScreenshotToSteam( const char *pchFilenameJpeg, int width, int height );
#if !defined(NO_STEAM)
	void				ApplySteamScreenshotTags( ScreenshotHandle hScreenshot );
#endif

    // Finds the video mode in the list of video modes 
    int                 FindVideoMode( int nDesiredWidth, int nDesiredHeight, bool bWindowed );

    // Purpose: Returns the optimal refresh rate for the specified mode
    int                 GetRefreshRateForMode( const vmode_t *pMode );

    // Inline accessors
    vmode_t&            DefaultVideoMode();
    vmode_t&            RequestedWindowVideoMode();

    bool                IsBorderlessMode() const;

private:
    // Purpose: Loads the startup graphic
    void                SetupStartupGraphic();
    void                CenterEngineWindow(int width, int height);
    IVTFTexture         *LoadVTF( CUtlBuffer &temp, const char *szFileName );
    void                RecomputeClientViewRect();

    // Overridden by derived classes
    virtual void        ReleaseFullScreen( void );
    virtual void        ChangeDisplaySettingsToFullscreen( int nWidth, int nHeight, int nBPP );
    void        ReadScreenPixels( int x, int y, int w, int h, void *pBuffer, ImageFormat format ) override;

    // PFM screenshot methods
    ITexture *GetFullFrameFB0( void );

    void TakeSnapshotPFMRect( const char *pFilename, int x, int y, int w, int h, int resampleWidth, int resampleHeight, CubeMapFaceIndex_t faceIndex );

protected:
    enum
    {
        MAX_MODE_LIST = 512
    };

    enum
    {
        VIDEO_MODE_DEFAULT = -1,
        VIDEO_MODE_REQUESTED_WINDOW_SIZE = -2,
        CUSTOM_VIDEO_MODES = 2
    };

    // Master mode list
    int                 m_nNumModes;
    vmode_t             m_rgModeList[MAX_MODE_LIST];
    vmode_t             m_nCustomModeList[CUSTOM_VIDEO_MODES];
    bool                m_bInitialized;
    bool                m_bPlayedStartupVideo;

    // Renderable surface information
    int                 m_nModeWidth;
    int                 m_nModeHeight;
    int                 m_nStereoWidth;
    int                 m_nStereoHeight;
    int                 m_nUIWidth;
    int                 m_nUIHeight;
	int					m_nVROverrideX;
	int					m_nVROverrideY;
#if defined( USE_SDL )
	int					m_nRenderWidth;
	int					m_nRenderHeight;
#endif
    bool                m_bWindowed;
    bool                m_bBorderless;

    // Desktop size of the monitor when AdjustWindow placed the window last,
    // see OnDesktopChanged.
    int                 m_nModeDesktopWidth;
    int                 m_nModeDesktopHeight;
    bool                m_bSetModeOnce;
	bool				m_bVROverride;

    // Client view rectangle
    vrect_t             m_ClientViewRect;
    bool                m_bClientViewRectDirty;

    // loading image
    IVTFTexture         *m_pBackgroundTexture;
    IVTFTexture         *m_pLoadingTexture;
};


//-----------------------------------------------------------------------------
// Inline accessors
//-----------------------------------------------------------------------------
inline vmode_t& CVideoMode_Common::DefaultVideoMode()
{
    return m_nCustomModeList[ - VIDEO_MODE_DEFAULT - 1 ];
}

inline vmode_t& CVideoMode_Common::RequestedWindowVideoMode()
{
    return m_nCustomModeList[ - VIDEO_MODE_REQUESTED_WINDOW_SIZE - 1 ];
}

bool CVideoMode_Common::IsBorderlessMode() const
{
    return m_bBorderless;
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CVideoMode_Common::CVideoMode_Common( void )
{
    m_nNumModes    = 0;
    m_nModeDesktopWidth = 0;
    m_nModeDesktopHeight = 0;
    m_bInitialized = false;

    DefaultVideoMode().width  = BASE_WIDTH;
    DefaultVideoMode().height = BASE_HEIGHT;
    DefaultVideoMode().bpp    = 32;
    DefaultVideoMode().refreshRate = 0;

    RequestedWindowVideoMode().width  = -1;
    RequestedWindowVideoMode().height = -1;
    RequestedWindowVideoMode().bpp    = 32;
    RequestedWindowVideoMode().refreshRate = 0;
    
    m_bClientViewRectDirty = false;
    m_pBackgroundTexture   = nullptr;
    m_pLoadingTexture      = nullptr;
    m_bWindowed            = false;
    m_bBorderless          = false;
    m_nModeWidth           = 1024;
    m_nModeHeight          = 768;
	m_bVROverride = false;
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CVideoMode_Common::~CVideoMode_Common( void )
{
}

//-----------------------------------------------------------------------------
// Purpose: 
// Output : Returns true on success, false on failure.
//-----------------------------------------------------------------------------
bool CVideoMode_Common::GetInitialized( void ) const
{
    return m_bInitialized;
}

//-----------------------------------------------------------------------------
// Purpose: 
// Input  : init - 
//-----------------------------------------------------------------------------
void CVideoMode_Common::SetInitialized( bool init )
{
    m_bInitialized = init;
}

//-----------------------------------------------------------------------------
// Purpose: 
// Output : Returns true on success, false on failure.
//-----------------------------------------------------------------------------
bool CVideoMode_Common::IsWindowedMode( void ) const
{
    return m_bWindowed;
}


//-----------------------------------------------------------------------------
// Returns the video mode width + height.
//-----------------------------------------------------------------------------
int CVideoMode_Common::GetModeWidth( void ) const
{
    return m_nModeWidth;
}

int CVideoMode_Common::GetModeHeight( void ) const
{
    return m_nModeHeight;
}


//-----------------------------------------------------------------------------
// Returns the video mode width + height for one stereo view.
//-----------------------------------------------------------------------------
int CVideoMode_Common::GetModeStereoWidth( void ) const
{
	return m_nStereoWidth;
}

int CVideoMode_Common::GetModeStereoHeight( void ) const
{
	return m_nStereoHeight;
}


//-----------------------------------------------------------------------------
// Returns the video mode full screen UI width + height.
//-----------------------------------------------------------------------------

int CVideoMode_Common::GetModeUIWidth( void ) const
{
	return m_nUIWidth;
}

int CVideoMode_Common::GetModeUIHeight( void ) const
{
    return m_nUIHeight;
}


//-----------------------------------------------------------------------------
// Returns the enumerated video mode
//-----------------------------------------------------------------------------
vmode_t *CVideoMode_Common::GetMode( int num )
{
    if ( num < 0 )
    {
        // dimhotepus: Only CUSTOM_VIDEO_MODES (2) special modes exist, anything else indexed past the array.
        if ( -num - 1 >= CUSTOM_VIDEO_MODES )
            return &DefaultVideoMode();

        return &m_nCustomModeList[-num - 1];
    }

    if ( num >= m_nNumModes )
        return &DefaultVideoMode();

    return &m_rgModeList[num];
}


//-----------------------------------------------------------------------------
// Returns the number of fullscreen video modes 
//-----------------------------------------------------------------------------
int CVideoMode_Common::GetModeCount( void )
{
    return m_nNumModes;
}


//-----------------------------------------------------------------------------
// Purpose: Compares video modes so we can sort the list
// Input  : *arg1 - 
//          *arg2 - 
// Output : static int
//-----------------------------------------------------------------------------
struct VideoModeComparer
{
    constexpr bool operator()( const vmode_t &m1, const vmode_t &m2 ) noexcept
    {
        if ( m1.width < m2.width )
        {
            return true;
        }

        return
            m1.width == m2.width &&
            m1.height < m2.height;
    }
};

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
bool CVideoMode_Common::Init( )
{   
    return true;
}


//-----------------------------------------------------------------------------
// Finds the video mode in the list of video modes 
//-----------------------------------------------------------------------------
int CVideoMode_Common::FindVideoMode( int nDesiredWidth, int nDesiredHeight, bool bWindowed )
{
#if defined( USE_SDL )

	// If we want to scale the 3D portion of the game and leave the UI at the same res, then
	//	re-enable this code. Not that on retina displays the UI will be super small and that
	//	should probably be fixed.
#if 0
	static ConVarRef mat_viewportscale( "mat_viewportscale" );

	if ( !bWindowed )
	{
		m_nRenderWidth = nDesiredWidth;
		m_nRenderHeight = nDesiredHeight;

		uint nWidth, nHeight, nRefreshHz;

		g_pLauncherMgr->GetNativeDisplayInfo( -1, nWidth, nHeight, nRefreshHz );

		for ( int i = 0; i < m_nNumModes; i++)
		{
			if ( m_rgModeList[i].width != ( int )nWidth )
			{
				continue;
			}

			if ( m_rgModeList[i].height != ( int )nHeight )
			{
				continue;
			}

			if ( m_rgModeList[i].refreshRate != ( int )nRefreshHz )
			{
				continue;
			}

			mat_viewportscale.SetValue( ( float )nDesiredWidth / ( float )nWidth );
			return i;
		}

		Assert( 0 );	// we should have found our native resolution, why not???
	}
	else
	{
		mat_viewportscale.SetValue( 1.0f );
	}
#endif // 0

#endif // USE_SDL

    // Check the default window size..
    if ( ( nDesiredWidth == DefaultVideoMode().width) && (nDesiredHeight == DefaultVideoMode().height) )
        return VIDEO_MODE_DEFAULT;

    // Check the requested window size, but only if we're running windowed
    if ( bWindowed )
    {
        if ( ( nDesiredWidth == RequestedWindowVideoMode().width) && (nDesiredHeight == RequestedWindowVideoMode().height) )
            return VIDEO_MODE_REQUESTED_WINDOW_SIZE;
    }

    int i;
    int iOK = VIDEO_MODE_DEFAULT;
    for ( i = 0; i < m_nNumModes; i++)
    {
        // Match width first
        if ( m_rgModeList[i].width != nDesiredWidth )
            continue;
        
        iOK = i;

        if ( m_rgModeList[i].height != nDesiredHeight )
            continue;

        // Found a decent match
        break;
    }

    // No match, use mode 0
    if ( i >= m_nNumModes )
    {
        if ( iOK != VIDEO_MODE_DEFAULT )
        {
            i = iOK;
        }
        else
        {
            i = 0;
        }
    }

    return i;
}


//-----------------------------------------------------------------------------
// Choose the actual video mode based on the available modes
//-----------------------------------------------------------------------------
void CVideoMode_Common::ResetCurrentModeForNewResolution( int nWidth, int nHeight, bool bWindowed, bool bBorderless )
{
    // Fill in vid structure for the mode
    int nGameMode = FindVideoMode( nWidth, nHeight, bWindowed || bBorderless );
    vmode_t *pMode = GetMode( nGameMode );

	// default to non-VR values
	m_bWindowed = bWindowed;
    m_bBorderless = bBorderless;
	m_nModeWidth = pMode->width;
	m_nModeHeight = pMode->height;
	m_nUIWidth = pMode->width;
	m_nUIHeight = pMode->height;
	m_nStereoWidth = pMode->width;
	m_nStereoHeight = pMode->height;

	// assume we won't be overriding the position
	m_bVROverride = false;

	if ( UseVR() || ShouldForceVRActive() )
	{
		g_pSourceVR->GetViewportBounds( ISourceVirtualReality::VREye_Left, nullptr, nullptr, &m_nStereoWidth, &m_nStereoHeight );
		VRRect_t vrBounds;
		if( g_pSourceVR->GetDisplayBounds( &vrBounds ) )
		{
			ConVarRef vr_force_windowed( "vr_force_windowed" );

			RequestedWindowVideoMode().width = m_nModeWidth = vrBounds.nWidth;
			RequestedWindowVideoMode().height = m_nModeHeight = vrBounds.nHeight;
			m_bVROverride = true;
			m_bWindowed = vr_force_windowed.GetBool();


			// This is the smallest size the the UI in source games can handle.
			m_nUIWidth =	BASE_WIDTH;
			m_nUIHeight =	BASE_HEIGHT;

#if defined( WIN32 ) && !defined( USE_SDL )
			m_nVROverrideX = vrBounds.nX;
			m_nVROverrideY = vrBounds.nY;
#elif defined( USE_SDL )
            // dimhotepus: SDL3 port.
			int nDisplays = 0;
			SDL_DisplayID *pDisplays = SDL_GetDisplays( &nDisplays );
			RunCodeAtScopeExit( SDL_free( pDisplays ) );

			for ( int i = 0; i < nDisplays; i++ )
			{
				SDL_Rect sdlRect;
				SDL_GetDisplayBounds( pDisplays[i], &sdlRect );

				if( sdlRect.x == vrBounds.nX && sdlRect.y == vrBounds.nY 
					&& sdlRect.w == vrBounds.nWidth && sdlRect.h == vrBounds.nHeight )
				{
					static ConVarRef sdl_displayindex( "sdl_displayindex" );
					sdl_displayindex.SetValue( i );
					break;
				}
			}
#endif
		}
	}
	else if( materials->GetCurrentConfigForVideoCard().m_nVRModeAdapter == materials->GetCurrentAdapter() )
	{
		// if we aren't in VR mode but we do have a VR mode adapter set, we must not be full
		// screen because that would show up on the HMD
		m_bWindowed = true;
	}
}


//-----------------------------------------------------------------------------
// Creates the game window, plays the startup movie
//-----------------------------------------------------------------------------
bool CVideoMode_Common::CreateGameWindow( int nWidth, int nHeight, int refreshRate, bool bWindowed, bool bBorderless )
{
    COM_TimestampedLog( "CVideoMode_Common::Init  CreateGameWindow" );

	if ( ShouldForceVRActive() )
	{
		// First make sure we're running a compatible version of DirectX
		ConVarRef mat_dxlevel( "mat_dxlevel" );
		if ( mat_dxlevel.IsValid() )
		{
			if ( mat_dxlevel.GetInt() < 90 )
			{
				Warning( "VR mode does not work with DirectX8.\nPlease use at least \"-dxlevel 90\" or higher.\n" );
				return false;
			}
		}

		VRRect_t bounds;
		g_pSourceVR->GetDisplayBounds( &bounds );

		nWidth = bounds.nWidth;
		nHeight = bounds.nHeight;

		m_nVROverrideX = bounds.nX;
		m_nVROverrideY = bounds.nY;
	}

	// This allows you to have a window of any size.
    // Requires you to set both width and height for the window and
    // that you start in windowed mode
    if ( bWindowed && nWidth && nHeight )
    {
        // FIXME: There's some ordering issues related to the config record
        // and reading the command-line. Would be nice for just one place where this is done.
        RequestedWindowVideoMode().width = nWidth;
        RequestedWindowVideoMode().height = nHeight;
        // dimhotepus: Honor refresh rate for requested mode.
        RequestedWindowVideoMode().refreshRate = refreshRate;
    }
    
    if ( !InEditMode() )
    {
        // Fill in vid structure for the mode.
        // Note: ModeWidth/Height may *not* match requested nWidth/nHeight
        ResetCurrentModeForNewResolution( nWidth, nHeight, bWindowed, bBorderless );

		COM_TimestampedLog( "CreateGameWindow - Start" );
        // When running in stand-alone mode, create your own window 
        if ( !game->CreateGameWindow() )
            return false;
		COM_TimestampedLog( "CreateGameWindow - Finish" );

        // Re-size and re-center the window
        AdjustWindow( GetModeWidth(), GetModeHeight(), GetModeBPP(), IsWindowedMode(), IsBorderlessMode() );

		COM_TimestampedLog( "SetMode - Start" );
        // Set the mode and let the materialsystem take over
        if ( !SetMode( GetModeWidth(), GetModeHeight(), IsWindowedMode(), IsBorderlessMode() ) )
            return false;

#if defined( USE_SDL ) && 0
		static ConVarRef mat_viewportscale( "mat_viewportscale" );

		if ( !bWindowed )
		{
			m_nRenderWidth = nWidth;
			m_nRenderHeight = nHeight;

			mat_viewportscale.SetValue(  ( float )nWidth / ( float )GetModeWidth() );
		}
#endif

		COM_TimestampedLog( "SetMode - Finish" );

        // Play our videos for the background after the render device has been initialized
        DrawStartupVideo();

		COM_TimestampedLog( "DrawStartupGraphic - Start" );
        // Play our videos or display our temp image for the background
        DrawStartupGraphic();

		COM_TimestampedLog( "DrawStartupGraphic - Finish" );
    }

    return true;
}

//-----------------------------------------------------------------------------
// Purpose: loads a vtf, through the temporary buffer
//-----------------------------------------------------------------------------
IVTFTexture *CVideoMode_Common::LoadVTF( CUtlBuffer &temp, const char *szFileName )
{
	if ( !g_pFileSystem->ReadFile( szFileName, nullptr, temp ) )
		return nullptr;

    IVTFTexture *texture = CreateVTFTexture();
    if ( !texture->Unserialize( temp ) )
    {
        Error( "Invalid or corrupt background texture %s\n", szFileName );
    }
    texture->ConvertImageFormat( IMAGE_FORMAT_RGBA8888, false );
    return texture;
}

//-----------------------------------------------------------------------------
// Computes the startup graphic name
//-----------------------------------------------------------------------------
void CVideoMode_Common::ComputeStartupGraphicName( char *pBuf, int nBufLen )
{
    char szBackgroundName[MAX_PATH];
    CL_GetBackgroundLevelName( szBackgroundName, sizeof(szBackgroundName), false );

    float aspectRatio = (float)GetModeStereoWidth() / GetModeStereoHeight();
    if ( aspectRatio >= 1.6f )
    {
        // use the widescreen version
        Q_snprintf( pBuf, nBufLen, "materials/console/%s_widescreen.vtf", szBackgroundName );
    }
    else
    {
        Q_snprintf( pBuf, nBufLen, "materials/console/%s.vtf", szBackgroundName );
    }

    if ( !g_pFileSystem->FileExists( pBuf, "GAME" ) )
    {
        Q_strncpy( pBuf, ( aspectRatio >= 1.6f ) ? "materials/console/background01_widescreen.vtf" : "materials/console/background01.vtf", nBufLen );
    }
}


//-----------------------------------------------------------------------------
// Writes a screenshot to Steam screenshot library given an RGB buffer
// and applies any tags that have been set for it
//-----------------------------------------------------------------------------
void CVideoMode_Common::WriteScreenshotToSteam( uint8 *pImage, int cubImage, int width, int height )
{
#if !defined(NO_STEAM)
	if ( cl_savescreenshotstosteam.GetBool() )
	{
		if ( Steam3Client().SteamScreenshots() )
		{
			ScreenshotHandle hScreenshot = Steam3Client().SteamScreenshots()->WriteScreenshot( pImage, cubImage, width, height );
			ApplySteamScreenshotTags( hScreenshot );
		}
	}
	cl_screenshotusertag.SetValue(0);
	cl_screenshotlocation.SetValue("");
#endif
}


//-----------------------------------------------------------------------------
// Adds a screenshot to the Steam screenshot library from disk
// and applies any tags that have been set for it
//-----------------------------------------------------------------------------
void CVideoMode_Common::AddScreenshotToSteam( const char *pchFilename, int width, int height )
{
#if !defined(NO_STEAM)
	if ( cl_savescreenshotstosteam.GetBool() )
	{
		if ( Steam3Client().SteamScreenshots() )
		{
			ScreenshotHandle hScreenshot = Steam3Client().SteamScreenshots()->AddScreenshotToLibrary( pchFilename, nullptr, width, height );
			ApplySteamScreenshotTags( hScreenshot );
		}
	}
	cl_screenshotusertag.SetValue(0);
	cl_screenshotlocation.SetValue("");
#endif
}


//-----------------------------------------------------------------------------
// Applies tags to a screenshot for the Steam screenshot library, which are
// passed in through convars
//-----------------------------------------------------------------------------
#if !defined(NO_STEAM)
void CVideoMode_Common::ApplySteamScreenshotTags( ScreenshotHandle hScreenshot )
{
	if ( hScreenshot != INVALID_SCREENSHOT_HANDLE )
	{
		if ( cl_screenshotusertag.GetBool() )
		{
			if ( Steam3Client().SteamUtils() )
			{
				CSteamID steamID( cl_screenshotusertag.GetInt(), Steam3Client().SteamUtils()->GetConnectedUniverse(), k_EAccountTypeIndividual );
				Steam3Client().SteamScreenshots()->TagUser( hScreenshot, steamID );
			}
		}
		const char *pchLocation = cl_screenshotlocation.GetString();
		if ( pchLocation && pchLocation[0] )
		{
			Steam3Client().SteamScreenshots()->SetLocation( hScreenshot, pchLocation );
		}
	}	
}
#endif

void CVideoMode_Common::SetupStartupGraphic()
{
    COM_TimestampedLog( "CVideoMode_Common::Init  SetupStartupGraphic" );

    char szBackgroundName[MAX_PATH];
    CL_GetBackgroundLevelName( szBackgroundName, sizeof(szBackgroundName), false );

    // get the image to load
    char material[MAX_PATH];
    CUtlBuffer buf;

    float aspectRatio = (float)GetModeWidth() / GetModeHeight();
    if ( aspectRatio >= 1.6f )
    {
        // use the widescreen version
        Q_snprintf( material, sizeof(material), 
            "materials/console/%s_widescreen.vtf", szBackgroundName );
    }
    else
    {
        Q_snprintf( material, sizeof(material), 
            "materials/console/%s.vtf", szBackgroundName );
    }

    // load in the background vtf
	buf.Clear();
    m_pBackgroundTexture = LoadVTF( buf, material );
    if ( !m_pBackgroundTexture )
    {
        // fallback to opening just the default background
        m_pBackgroundTexture = LoadVTF( buf, ( aspectRatio >= 1.6f ) ? "materials/console/background01_widescreen.vtf" : "materials/console/background01.vtf" );
        if ( !m_pBackgroundTexture )
        {
            Error( "Can't find background image '%s'\n", material );
            return;
        }
    }

    // loading.vtf
    buf.Clear();	// added this Clear() because we saw cases where LoadVTF was not emptying the buf fully in the above section
    // dimhotepus: Better SteamDeck support. HL2:DM before Anniversary Update
    // has no gamepadui.
    const bool isHl2Dm = V_strieq(COM_GetModDirectory(), "hl2mp");
    const char *loadingVtf = !IsSteamDeck() || isHl2Dm
        ? "materials/console/startup_loading.vtf"
        : "materials/gamepadui/game_logo.vtf";
    m_pLoadingTexture = LoadVTF( buf, loadingVtf );
    if ( !m_pLoadingTexture )
    {
        Error( "Can't find background image %s\n", loadingVtf );
        return;
    }
}


//-----------------------------------------------------------------------------
// Purpose: Renders the startup video into the HWND
//-----------------------------------------------------------------------------
void CVideoMode_Common::DrawStartupVideo()
{
    CETWScope timer( "CVideoMode_Common::DrawStartupGraphic" );

    // render an avi, if we have one
	if ( !m_bPlayedStartupVideo && !InEditMode() && !ShouldForceVRActive() )
    {
        game->PlayStartupVideos();
        m_bPlayedStartupVideo = true;
    }
}


//-----------------------------------------------------------------------------
// Purpose: Renders the startup graphic into the HWND
//-----------------------------------------------------------------------------
void CVideoMode_Common::DrawStartupGraphic()
{
    bool debugstartup = CommandLine()->HasParm("-debugstartupscreen");

    SetupStartupGraphic();

    if ( !m_pBackgroundTexture || !m_pLoadingTexture )
        return;

    CMatRenderContextPtr pRenderContext( g_pMaterialSystem );

    char pStartupGraphicName[MAX_PATH];
    ComputeStartupGraphicName( pStartupGraphicName, sizeof(pStartupGraphicName) );

	if(debugstartup)
	{
		// slam the startup graphic name for sanity - take your pick
		V_strcpy_safe( pStartupGraphicName, "materials/console/background01.vtf");
		//V_strcpy_safe( pStartupGraphicName, "materials/console/testramp.vtf");
	}
	
    // Allocate a white material
    KeyValues *pVMTKeyValues = new KeyValues( "UnlitGeneric" );
    pVMTKeyValues->SetString( "$basetexture", pStartupGraphicName + 10 );
    pVMTKeyValues->SetInt( "$ignorez", 1 );
    pVMTKeyValues->SetInt( "$nofog", 1 );
    pVMTKeyValues->SetInt( "$no_fullbright", 1 );
    pVMTKeyValues->SetInt( "$nocull", 1 );
    IMaterial *pMaterial = g_pMaterialSystem->CreateMaterial( "__background", pVMTKeyValues );
    RunCodeAtScopeExit(pMaterial->Release());

    // dimhotepus: Better SteamDeck support. HL2:DM before Anniversary Update
    // has no gamepadui.
    const bool isHl2Dm = V_strieq(COM_GetModDirectory(), "hl2mp");
    const char *loadingVtf = !IsSteamDeck() || isHl2Dm
        ? "console/startup_loading.vtf"
        : "gamepadui/game_logo.vtf";

    pVMTKeyValues = new KeyValues( "UnlitGeneric" );
    pVMTKeyValues->SetString( "$basetexture", loadingVtf );
    pVMTKeyValues->SetInt( "$translucent", 1 );
    pVMTKeyValues->SetInt( "$ignorez", 1 );
    pVMTKeyValues->SetInt( "$nofog", 1 );
    pVMTKeyValues->SetInt( "$no_fullbright", 1 );
    pVMTKeyValues->SetInt( "$nocull", 1 );
    IMaterial *pLoadingMaterial = g_pMaterialSystem->CreateMaterial( "__loading", pVMTKeyValues );
    RunCodeAtScopeExit(pLoadingMaterial->Release());

    int w = GetModeStereoWidth();
    int h = GetModeStereoHeight();
    int tw = m_pBackgroundTexture->Width();
    int th = m_pBackgroundTexture->Height();
    int lw = m_pLoadingTexture->Width();
    int lh = m_pLoadingTexture->Height();

	if (debugstartup)
	{
		for ( int repeat = 0; repeat<100000; repeat++)
		{
			pRenderContext->Viewport( 0, 0, w, h );
			pRenderContext->DepthRange( 0, 1 );
			pRenderContext->ClearColor3ub( 0, (repeat & 0x7) << 3, 0 );
			pRenderContext->ClearBuffers( true, true, true );
			pRenderContext->SetToneMappingScaleLinear( Vector(1,1,1) );

			if(1)	// draw normal BK
			{
				float depth = 0.55f;
				int slide = (repeat) % 200;	// 100 down and 100 up
				if (slide > 100)
				{
					slide = 200-slide;		// aka 100-(slide-100).
				}
				
				// stop sliding about
				slide = 0;
				
				DrawScreenSpaceRectangle( pMaterial, 0, 0 + slide, w, h - 50, 0, 0, tw - 1, th - 1, tw, th, nullptr, 1, 1, depth );
				DrawScreenSpaceRectangle( pLoadingMaterial, w - lw, h - lh + slide / 2, lw, lh, 0, 0, lw - 1, lh - 1, lw, lh, nullptr, 1, 1, depth - 0.1f );
			}

			if(0)
			{
					// draw a grid too
				int grid_size = 8;
				float depthacc = 0.0;
				float depthinc = 1.0F / (float)((grid_size * grid_size)+1);
				
				for( int x = 0; x<grid_size; x++)
				{
					float cornerx = ((float)x) * 20.0f;
					
					for( int y=0; y<grid_size; y++)
					{
						float cornery = ((float)y) * 20.0f;

						//if (! ((x^y) & 1) )
						{
							DrawScreenSpaceRectangle( pMaterial, 10.0f + cornerx, 10.0f + cornery, 15, 15, 0, 0, tw - 1, th - 1, tw, th, nullptr, 1, 1, depthacc );
						}
						
						depthacc += depthinc;
					}
				}
			}

			g_pMaterialSystem->SwapBuffers();
		}
	}
	else
	{
		pRenderContext->Viewport( 0, 0, w, h );
		pRenderContext->DepthRange( 0, 1 );
		pRenderContext->SetToneMappingScaleLinear( Vector(1,1,1) );
		
		float depth = 0.5f;

		// Make sure we clear both front & back buffer.
		for (int i = 0; i < 2; ++i)
		{
			pRenderContext->ClearColor3ub( 0, 0, 0 );
			pRenderContext->ClearBuffers( true, true, true );
			DrawScreenSpaceRectangle( pMaterial, 0, 0, w, h, 0, 0, tw - 1, th - 1, tw, th, nullptr, 1, 1, depth );
			DrawScreenSpaceRectangle( pLoadingMaterial, w - lw, h - lh, lw, lh, 0, 0, lw - 1, lh - 1, lw, lh, nullptr, 1, 1, depth );
			g_pMaterialSystem->SwapBuffers();
		}
	}

#ifdef DX_TO_GL_ABSTRACTION
	g_pMaterialSystem->DoStartupShaderPreloading();
#endif

    // release graphics
    DestroyVTFTexture( m_pBackgroundTexture );
	m_pBackgroundTexture = nullptr;
    DestroyVTFTexture( m_pLoadingTexture );
	m_pLoadingTexture = nullptr;
}

void CVideoMode_Common::InvalidateWindow()
{
    if ( CommandLine()->HasParm( "-noshaderapi" ) )
    {
#if defined( USE_SDL )
		SDL_Event fake;
		memset(&fake, '\0', sizeof (SDL_Event));
		fake.type = SDL_EVENT_WINDOW_EXPOSED;
		fake.window.windowID = SDL_GetWindowID( (SDL_Window *) g_pLauncherMgr->GetWindowRef() );
		SDL_PushEvent(&fake);
#else
		InvalidateRect( (HWND)game->GetMainWindow(), nullptr, FALSE );
#endif
    }
}

void CVideoMode_Common::DrawNullBackground( void *hHDC, int w, int h )
{
#ifdef WIN32
    HDC hdc = (HDC)hHDC;

    // Show a message if running without renderer..
    if ( CommandLine()->HasParm( "-noshaderapi" ) )
    {
        HFONT fnt = CreateFontA( -18, 
         0,
         0,
         0,
         FW_NORMAL,
         FALSE,
         FALSE,
         FALSE,
         ANSI_CHARSET,
         OUT_TT_PRECIS,
         CLIP_DEFAULT_PRECIS,
         CLEARTYPE_NATURAL_QUALITY,
         DEFAULT_PITCH,
         "Arial" );
        RunCodeAtScopeExit(DeleteObject(fnt));

        HFONT oldFont = (HFONT)SelectObject( hdc, fnt );
        RunCodeAtScopeExit(SelectObject(hdc, oldFont));

        int oldBkMode = SetBkMode( hdc, TRANSPARENT );
        RunCodeAtScopeExit(SetBkMode(hdc, oldBkMode));

        COLORREF oldFgColor = SetTextColor( hdc, RGB( 255, 255, 255 ) );
        RunCodeAtScopeExit(SetTextColor(hdc, oldFgColor));

        HBRUSH br = ::CreateSolidBrush( RGB( 0, 0, 0  ) );
        RunCodeAtScopeExit(::DeleteObject(br));

        HBRUSH oldBr = (HBRUSH)SelectObject( hdc, br );
        RunCodeAtScopeExit(SelectObject(hdc, oldBr));

        Rectangle( hdc, 0, 0, w, h );
        RECT rc{0, 0, w, h};

        DrawText( hdc, "Running with -noshaderapi", -1, &rc, DT_NOPREFIX | DT_VCENTER | DT_CENTER | DT_SINGLELINE  );

        rc.top = rc.bottom - 30;

        if ( host_state.worldmodel != nullptr )
        {
            rc.left += 10;
            DrawText( hdc, modelloader->GetName( host_state.worldmodel ), -1, &rc, DT_NOPREFIX | DT_VCENTER | DT_SINGLELINE  );
        }
    }
#else
    AssertMsg( false, "Impl me" );
#endif

}

//-----------------------------------------------------------------------------
// Purpose: This is called in response to a WM_MOVE message
//-----------------------------------------------------------------------------
void CVideoMode_Common::UpdateWindowPosition( void )
{
    int x, y, w, h;

    // Get the window from the game ( right place for it? )
    game->GetWindowRect( &x, &y, &w, &h );

#ifdef WIN32
    RECT window_rect;
    window_rect.left = x;
    window_rect.right = x + w;
    window_rect.top = y;
    window_rect.bottom = y + h;
#endif
    // NOTE: We need to feed this back into the video mode stuff
    // esp. in Resizing window mode.
}

void CVideoMode_Common::ChangeDisplaySettingsToFullscreen( int nWidth, int nHeight, int nBPP )
{
}

void CVideoMode_Common::ReleaseFullScreen( void )
{
}


//-----------------------------------------------------------------------------
// Purpose: Returns the optimal refresh rate for the specified mode
//-----------------------------------------------------------------------------
int CVideoMode_Common::GetRefreshRateForMode( const vmode_t *pMode )
{
    int nRefreshRate = pMode->refreshRate;

    // FIXME: We should only read this once, at the beginning
    // override the refresh rate from the command-line maybe
    nRefreshRate = CommandLine()->ParmValue( "-freq", nRefreshRate );
    nRefreshRate = CommandLine()->ParmValue( "-refresh", nRefreshRate );
    nRefreshRate = CommandLine()->ParmValue( "-refreshrate", nRefreshRate );

    return nRefreshRate;
}


//-----------------------------------------------------------------------------
// Purpose: 
// Input  : *mode - 
// Output : Returns true on success, false on failure.
//-----------------------------------------------------------------------------
void CVideoMode_Common::AdjustWindow( int nWidth, int nHeight, int nBPP, bool bWindowed, bool bBorderless )
{
	if ( g_bTextMode )
		return;

#if defined( USE_SDL )
	// Use Change Display Settings to go full screen
	ChangeDisplaySettingsToFullscreen( nWidth, nHeight, nBPP );
#else
	// dimhotepus: On Windows the shader API owns the display mode (exclusive
	// fullscreen through D3D9Ex / DXGI), the engine only owns the window.  A
	// second mode switch here made the API save the game mode as the desktop
	// one, which it then "restored" when leaving fullscreen.  See
	// materialsystem/shader_api_common/shaderdevicebase.h.
	(void)nBPP;
#endif

#ifndef USE_SDL
	RECT WindowRect;
	WindowRect.top      = 0;
	WindowRect.left     = 0;
	WindowRect.right    = nWidth;
	WindowRect.bottom   = nHeight;

	DWORD style = GetWindowLong( (HWND)game->GetMainWindow(), GWL_STYLE ); //-V303 //-V2002
	DWORD exStyle = GetWindowLong( (HWND)game->GetMainWindow(), GWL_EXSTYLE ); //-V303 //-V2002

	if ( bWindowed && !bBorderless && !m_bVROverride )
	{
		// dimhotepus: A normal overlapped window with a frame (pretty much
		// WS_OVERLAPPEDWINDOW except for we do not modify the flags
		// corresponding to resizing-frame and maximize-box), not a popup with
		// a caption bolted on.
		style &= ~WS_POPUP;
		style |= WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
	}
	else
	{
		// Borderless and fullscreen: a popup window without a frame.  Fullscreen
		// has no border to avoid Vista sizing issues when DWM is enabled.
		style &= ~WS_OVERLAPPEDWINDOW;
		style |= WS_POPUP;
	}

	// dimhotepus: Never topmost.  Exclusive fullscreen owns the display
	// anyway, and a topmost window only covered other windows (dialogs,
	// notifications, other monitors) while it wasn't exclusive.
	exStyle &= ~WS_EX_TOPMOST;
	SetWindowLong( (HWND)game->GetMainWindow(), GWL_EXSTYLE, exStyle ); //-V303 //-V2002
	SetWindowLong( (HWND)game->GetMainWindow(), GWL_STYLE, style ); //-V303 //-V2002

    // Compute rect needed for that size client area based on window style
	// dimhotepus: Honor DPI.
	AdjustWindowRectExForDpi( &WindowRect, style, FALSE, exStyle, ::GetDpiForWindow((HWND)game->GetMainWindow()) );

	nWidth = WindowRect.right - WindowRect.left;
	nHeight = WindowRect.bottom - WindowRect.top;

	// Move the window to 0, 0 and the new true size.  HWND_NOTOPMOST clears
	// topmost of windows made topmost by older builds / the D3D runtime,
	// SWP_FRAMECHANGED applies the new style.
	SetWindowPos( (HWND)game->GetMainWindow(),
		HWND_NOTOPMOST,
		0, 0, nWidth, nHeight,
		SWP_NOREDRAW | SWP_FRAMECHANGED );
#endif // !USE_SDL

	// Now center. WindowRect is always {0,0,nWidth,nHeight}, so the Win32 and
	// SDL paths below are simply nWidth x nHeight.
	CenterEngineWindow( nWidth, nHeight );
#if defined( USE_SDL )
	g_pLauncherMgr->SetWindowFullScreen( !bWindowed, nWidth, nHeight );

	CenterEngineWindow( nWidth, nHeight );

	g_pLauncherMgr->SizeWindow( nWidth, nHeight );

	if( bWindowed )
	{
		SDL_Window* win = (SDL_Window*)g_pLauncherMgr->GetWindowRef();
		if ( m_bVROverride || bBorderless )
			SDL_SetWindowBordered( win, false );
		else
			SDL_SetWindowBordered( win, true );
			
	}
#endif

	game->SetWindowSize( nWidth, nHeight );

	// Make sure we have updated window information
	UpdateWindowPosition();
	MarkClientViewRectDirty();

	// The desktop the window was placed for, see OnDesktopChanged.
	int nDesktopRefresh;
	game->GetDesktopInfo( m_nModeDesktopWidth, m_nModeDesktopHeight, nDesktopRefresh );
}


//-----------------------------------------------------------------------------
// The desktop display mode changed while running (display settings, monitor
// plugged).  Our own exclusive fullscreen switches change it too: nothing to
// do in fullscreen, and nothing when the desktop the window was placed for is
// still the same.
//-----------------------------------------------------------------------------
void CVideoMode_Common::OnDesktopChanged()
{
#if !defined( USE_SDL )
	if ( !GetInitialized() || !IsWindowedMode() || InEditMode() )
		return;

	int nWidth, nHeight, nRefresh;
	game->GetDesktopInfo( nWidth, nHeight, nRefresh );
	if ( nWidth <= 0 || nHeight <= 0 ||
		 ( nWidth == m_nModeDesktopWidth && nHeight == m_nModeDesktopHeight ) )
		return;

	const int nOldWidth = m_nModeDesktopWidth;
	const int nOldHeight = m_nModeDesktopHeight;

	// Windows sends several WM_DISPLAYCHANGE for one change (and one per
	// monitor): handle each desktop size once.  AdjustWindow records it again.
	m_nModeDesktopWidth = nWidth;
	m_nModeDesktopHeight = nHeight;

	// Borderless at the desktop size keeps covering the monitor, and a window
	// which doesn't fit the new desktop shrinks to it: new video mode.
	const bool bFollowDesktop = IsBorderlessMode() &&
		GetModeWidth() == nOldWidth && GetModeHeight() == nOldHeight;
	if ( bFollowDesktop || GetModeWidth() > nWidth || GetModeHeight() > nHeight )
	{
		const int nNewWidth = bFollowDesktop || GetModeWidth() > nWidth ? nWidth : GetModeWidth();
		const int nNewHeight = bFollowDesktop || GetModeHeight() > nHeight ? nHeight : GetModeHeight();

		Msg( "Desktop changed from %dx%d to %dx%d, video mode %dx%d -> %dx%d.\n",
			 nOldWidth, nOldHeight, nWidth, nHeight,
			 GetModeWidth(), GetModeHeight(), nNewWidth, nNewHeight );

		char cmd[96];
		V_sprintf_safe( cmd, "mat_setvideomode %d %d 1 %d\n", nNewWidth, nNewHeight,
			IsBorderlessMode() ? 1 : 0 );
		Cbuf_AddText( cmd );
		return;
	}

	// Still fits.  Borderless stays centered on its monitor.  A bordered window
	// stays where the user put it unless it is no longer inside the work area.
	const HWND hWnd = (HWND)game->GetMainWindow();
	if ( !hWnd || ::IsIconic( hWnd ) )
		return;

	if ( !IsBorderlessMode() )
	{
		RECT window;
		MONITORINFO monitor = {};
		monitor.cbSize = sizeof( monitor );
		if ( ::GetWindowRect( hWnd, &window ) &&
			 ::GetMonitorInfoW( ::MonitorFromWindow( hWnd, MONITOR_DEFAULTTONEAREST ), &monitor ) &&
			 window.left >= monitor.rcWork.left && window.top >= monitor.rcWork.top &&
			 window.right <= monitor.rcWork.right && window.bottom <= monitor.rcWork.bottom )
			return;
	}

	AdjustWindow( GetModeWidth(), GetModeHeight(), GetModeBPP(), IsWindowedMode(), IsBorderlessMode() );
#endif
}


//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void CVideoMode_Common::Shutdown( void )
{
    ReleaseFullScreen();
    game->DestroyGameWindow();

    if ( !GetInitialized() )
        return;

    SetInitialized( false );
}


//-----------------------------------------------------------------------------
// Gets/sets the client view rectangle
//-----------------------------------------------------------------------------
const vrect_t &CVideoMode_Common::GetClientViewRect( ) const
{
    const_cast<CVideoMode_Common*>(this)->RecomputeClientViewRect();
    return m_ClientViewRect;
}

void CVideoMode_Common::SetClientViewRect( const vrect_t &viewRect )
{
    m_ClientViewRect = viewRect;
}


//-----------------------------------------------------------------------------
// Marks the client view rect dirty
//-----------------------------------------------------------------------------
void CVideoMode_Common::MarkClientViewRectDirty()
{
    m_bClientViewRectDirty = true;
}

void CVideoMode_Common::RecomputeClientViewRect()
{
    if ( !InEditMode() )
    {
        if ( !m_bClientViewRectDirty )
            return;
    }

    m_bClientViewRectDirty = false;

    int nWidth, nHeight;
    CMatRenderContextPtr pRenderContext( materials );

    pRenderContext->GetRenderTargetDimensions( nWidth, nHeight );
    m_ClientViewRect.width  = nWidth;
    m_ClientViewRect.height = nHeight;
    m_ClientViewRect.x      = 0;
    m_ClientViewRect.y      = 0;

    if (!nWidth || !nHeight)
    {
        // didn't successfully get the screen size, try again next frame
        // window is probably minimized
        m_bClientViewRectDirty = true;
    }
}


//-----------------------------------------------------------------------------
// Purpose: 
// Input  : width - 
//          height - 
// Output : static void
//-----------------------------------------------------------------------------
void CVideoMode_Common::CenterEngineWindow( int width, int height)
{
    int     CenterX, CenterY;

#if defined(USE_SDL)
	// Get the displayindex, and center our window on that display.
	static ConVarRef sdl_displayindex( "sdl_displayindex" );
	int displayindex = sdl_displayindex.IsValid() ? sdl_displayindex.GetInt() : 0;

	// dimhotepus: SDL3 port.
	int            nDisplays = 0;
	SDL_DisplayID *pDisplays = SDL_GetDisplays( &nDisplays );
	RunCodeAtScopeExit( SDL_free( pDisplays ) );

	if ( !pDisplays || nDisplays <= 0 )
	{
		CenterX = 0;
		CenterY = 0;
		return;
	}

	if ( displayindex < 0 || displayindex >= nDisplays )
		displayindex = 0;

	const SDL_DisplayMode *pMode = SDL_GetCurrentDisplayMode( pDisplays[displayindex] );
	const int wide = pMode ? pMode->w : width;
	const int tall = pMode ? pMode->h : height;

	CenterX = (wide - width) / 2;
	CenterY = (tall - height) / 2;
	CenterX = (CenterX < 0) ? 0: CenterX;
	CenterY = (CenterY < 0) ? 0: CenterY;

	// tweak the x and w positions if the user species them on the command-line
	CenterX = CommandLine()->ParmValue( "-x", CenterX );
	CenterY = CommandLine()->ParmValue( "-y", CenterY );

	// also check for the negated form (since it is hard to say "-x -1000")
	int negx = CommandLine()->ParmValue( "-negx", 0 ); 
	if (negx > 0)
	{
		CenterX = -negx;
	}
	int negy = CommandLine()->ParmValue( "-negy", 0 ); 
	if (negy > 0)
	{
		CenterY = -negy;
	}

	SDL_Rect rect = { 0, 0, 0, 0 };
	SDL_GetDisplayBounds( displayindex, &rect );

	CenterX += rect.x;
	CenterY += rect.y;

	game->SetWindowXY( CenterX, CenterY );
	g_pLauncherMgr->MoveWindow( CenterX, CenterY );
#else
    HWND hWndCenter = static_cast<HWND>(game->GetMainWindow());

    // dimhotepus: Place the window on the monitor it is on, not on the primary
    // one.  Fullscreen goes to the monitor origin (the shader API takes the
    // display it is on for exclusive mode), borderless is centered on the whole
    // monitor (covers it when of the same size, which allows fast flip
    // presentation), windowed is centered in the work area.
    RECT area{ 0, 0, GetSystemMetrics( SM_CXSCREEN ), GetSystemMetrics( SM_CYSCREEN ) };

    MONITORINFO monitor = {};
    monitor.cbSize = sizeof( monitor );
    const HMONITOR hMonitor = ::MonitorFromWindow( hWndCenter, MONITOR_DEFAULTTONEAREST );
    if ( hMonitor && ::GetMonitorInfo( hMonitor, &monitor ) )
    {
        area = ( m_bWindowed && !m_bBorderless ) ? monitor.rcWork : monitor.rcMonitor;
    }

    const int areaWidth = area.right - area.left;
    const int areaHeight = area.bottom - area.top;

    // Compute top-left corner offset
    if ( m_bWindowed || m_bBorderless )
    {
        CenterX = area.left + std::max( 0, ( areaWidth - width ) / 2 );
        CenterY = area.top + std::max( 0, ( areaHeight - height ) / 2 );
    }
    else
    {
        CenterX = area.left;
        CenterY = area.top;
    }

	if ( m_bVROverride )
	{
		CenterX = m_nVROverrideX;
		CenterY = m_nVROverrideY;
	}

    // tweak the x and w positions if the user species them on the command-line
    CenterX = CommandLine()->ParmValue( "-x", CenterX );
    CenterY = CommandLine()->ParmValue( "-y", CenterY );

    game->SetWindowXY( CenterX, CenterY );

    SetWindowPos( hWndCenter, nullptr, CenterX, CenterY, 0, 0,
                  SWP_NOSIZE | SWP_NOZORDER | SWP_SHOWWINDOW | SWP_DRAWFRAME);
#endif

}


//-----------------------------------------------------------------------------
// Handle alt-tab
//-----------------------------------------------------------------------------
void CVideoMode_Common::RestoreVideo( void )
{
}

void CVideoMode_Common::ReleaseVideo( void )
{
}


//-----------------------------------------------------------------------------
// Read screen pixels
//-----------------------------------------------------------------------------
void CVideoMode_Common::ReadScreenPixels( int x, int y, int w, int h, void *pBuffer, ImageFormat format )
{
    intp nBytes = ImageLoader::GetMemRequired( w, h, 1, format, false );
    memset( pBuffer, 0, nBytes );
}

//-----------------------------------------------------------------------------
// Purpose: Write vid.buffer out as a .tga file
//-----------------------------------------------------------------------------
void CVideoMode_Common::TakeSnapshotTGA( const char *pFilename )
{
    // bitmap bits
    std::unique_ptr<uint8[]> pImage = std::make_unique<uint8[]>( GetModeStereoWidth() * 3 * GetModeStereoHeight() );

    // Get Bits from the material system
    ReadScreenPixels( 0, 0, GetModeStereoWidth(), GetModeStereoHeight(), pImage.get(), IMAGE_FORMAT_RGB888 );

    CUtlBuffer outBuf;
    if ( TGAWriter::WriteToBuffer( pImage.get(), outBuf, GetModeStereoWidth(), GetModeStereoHeight(), IMAGE_FORMAT_RGB888,
        IMAGE_FORMAT_RGB888 ) )
    {
        if ( !g_pFileSystem->WriteFile( pFilename, nullptr, outBuf ) )
        {
            Warning( "Couldn't write bitmap data snapshot to file %s.\n", pFilename );
        }
		else
		{
			char szPath[MAX_PATH];
			szPath[0] = 0;
			if ( g_pFileSystem->GetLocalPath_safe( pFilename, szPath ) )
			{
				AddScreenshotToSteam( szPath, GetModeStereoWidth(), GetModeStereoHeight() );
			}
		}
    }
}

//-----------------------------------------------------------------------------
// PFM screenshot helpers
//-----------------------------------------------------------------------------
ITexture *CVideoMode_Common::GetFullFrameFB0( void )
{
    return materials->FindTexture( "_rt_FullFrameFB", TEXTURE_GROUP_RENDER_TARGET );
}

void GetCubemapOffset( CubeMapFaceIndex_t faceIndex, int &x, int &y, int &faceDim )
{
    int fbWidth, fbHeight;
    materials->GetBackBufferDimensions( fbWidth, fbHeight );

    if( fbWidth * 4 > fbHeight * 3 )
    {
        faceDim = fbHeight / 3;
    }
    else
    {
        faceDim = fbWidth / 4;
    }

    switch( faceIndex )
    {
    case CUBEMAP_FACE_RIGHT:
        x = 2;
        y = 1;
        break;
    case CUBEMAP_FACE_LEFT:
        x = 0;
        y = 1;
        break;
    case CUBEMAP_FACE_BACK:
        x = 1;
        y = 1;
        break;
    case CUBEMAP_FACE_FRONT:
        x = 3;
        y = 1;
        break;
    case CUBEMAP_FACE_UP:
        x = 2;
        y = 0;
        break;
    case CUBEMAP_FACE_DOWN:
        x = 2;
        y = 2;
        break;
    default:
        Assert(0);
        unreachable();
    }
    x *= faceDim;
    y *= faceDim;
}

//-----------------------------------------------------------------------------
// Takes a snapshot to PFM
//-----------------------------------------------------------------------------
void CVideoMode_Common::TakeSnapshotPFMRect( const char *pFilename, int x, int y, int w, int h, int resampleWidth, int resampleHeight, CubeMapFaceIndex_t faceIndex )
{
    if ( g_pMaterialSystemHardwareConfig->GetHDRType() == HDR_TYPE_NONE )
    {
        Warning( "Unable to take PFM screenshots if HDR isn't enabled!\n" );
        return;
    }

    // bitmap bits
    float16 *pImage = ( float16 * )malloc( w * h * ImageLoader::SizeInBytes( IMAGE_FORMAT_RGBA16161616F ) );
    RunCodeAtScopeExit( free( pImage ) );

    float *pImage1 = ( float * )malloc( w * h * ImageLoader::SizeInBytes( IMAGE_FORMAT_RGB323232F ) );
    RunCodeAtScopeExit( free( pImage1 ) );

    CMatRenderContextPtr pRenderContext( materials );

    // Save the current render target.
    ITexture *pSaveRenderTarget = pRenderContext->GetRenderTarget();

    // Set this as the render target so that we can read it.
    pRenderContext->SetRenderTarget( GetFullFrameFB0() );

    // Get Bits from the material system
    ReadScreenPixels( x, y, w, h, pImage, IMAGE_FORMAT_RGBA16161616F );

    // Draw what we just grabbed to the screen
    pRenderContext->SetRenderTarget( nullptr );

    int scrw, scrh;
    pRenderContext->GetRenderTargetDimensions( scrw, scrh );
    pRenderContext->Viewport( 0, 0, scrw,scrh );

    int offsetX, offsetY, faceDim;
    GetCubemapOffset( faceIndex, offsetX, offsetY, faceDim );
    pRenderContext->DrawScreenSpaceRectangle( materials->FindMaterial( "dev/copyfullframefb", "" ),
        offsetX, offsetY, faceDim, faceDim, 0, 0, w-1, h-1, scrw, scrh );

    // Restore the render target.
    pRenderContext->SetRenderTarget( pSaveRenderTarget );

    // convert from float16 to float32
    ImageLoader::ConvertImageFormat( ( unsigned char * )pImage, IMAGE_FORMAT_RGBA16161616F, 
        ( unsigned char * )pImage1, IMAGE_FORMAT_RGB323232F, 
        w, h );

    Assert( w == h ); // garymcthack - this only works for square images

    float *pFloatImage = ( float * )malloc( resampleWidth * resampleHeight * ImageLoader::SizeInBytes( IMAGE_FORMAT_RGB323232F ) );
    RunCodeAtScopeExit( free( pFloatImage ) );

    ImageLoader::ResampleInfo_t info;
    info.m_pSrc = ( unsigned char * )pImage1;
    info.m_pDest = ( unsigned char * )pFloatImage;
    info.m_nSrcWidth = w;
    info.m_nSrcHeight = h;
    info.m_nDestWidth = resampleWidth;
    info.m_nDestHeight = resampleHeight;
    info.m_flSrcGamma = 1.0f;
    info.m_flDestGamma = 1.0f;

    if( !ImageLoader::ResampleRGB323232F( info ) )
    {
        Sys_Error( "Unable to resample GPU screenshot RGB323232F image.\n" );
    }

    if ( !PFMWrite( g_pFullFileSystem, pFloatImage, pFilename, resampleWidth, resampleHeight ) )
    {
        Warning( "Unable to write %dx%d PFM to '%s'.\n", resampleWidth, resampleHeight, pFilename );
    }
}


//-----------------------------------------------------------------------------
// Takes a snapshot
//-----------------------------------------------------------------------------
void CVideoMode_Common::TakeSnapshotTGARect( const char *pFilename, int x, int y, int w, int h, int resampleWidth, int resampleHeight, bool bPFM, CubeMapFaceIndex_t faceIndex )
{
    if ( bPFM )
    {
        TakeSnapshotPFMRect( pFilename, x, y, w, h, resampleWidth, resampleHeight, faceIndex );
        return;
    }

    // bitmap bits
    std::unique_ptr<uint8[]> pImage = std::make_unique<uint8[]>( w * h * 4 );
    std::unique_ptr<uint8[]> pImage1 = std::make_unique<uint8[]>( resampleWidth * resampleHeight * 4 );

    // Get Bits from the material system
    ReadScreenPixels( x, y, w, h, pImage.get(), IMAGE_FORMAT_RGBA8888 );

    Assert( w == h ); // garymcthack - this only works for square images

    ImageLoader::ResampleInfo_t info;
    info.m_pSrc = pImage.get();
    info.m_pDest = pImage1.get();
    info.m_nSrcWidth = w;
    info.m_nSrcHeight = h;
    info.m_nDestWidth = resampleWidth;
    info.m_nDestHeight = resampleHeight;
    info.m_flSrcGamma = 1.0f;
    info.m_flDestGamma = 1.0f;

    if( !ImageLoader::ResampleRGBA8888( info ) )
    {
        Sys_Error( "Unable to resample GPU screenshot RGBA8888 image.\n" );
    }
    
    CUtlBuffer outBuf;
    if ( TGAWriter::WriteToBuffer( pImage1.get(), outBuf, resampleWidth, resampleHeight, IMAGE_FORMAT_RGBA8888, IMAGE_FORMAT_RGBA8888 ) )
    {
        if ( !g_pFileSystem->WriteFile( pFilename, nullptr, outBuf ) )
        {
            Error( "Couldn't write bitmap data snapshot to file %s.\n", pFilename );
        }
		else
		{
			DevMsg( "Screenshot: %dx%d saved to '%s'.\n", w, h, pFilename );
		}
    }

    materials->SwapBuffers();
}


//-----------------------------------------------------------------------------
// Purpose: Writes the data in *data to the sequentially number .bmp file filename
// Input  : *filename - 
//          width - 
//          height - 
//          depth - 
//          *data - 
// Output : static void
//-----------------------------------------------------------------------------
static void VID_ProcessMovieFrame( const MovieInfo_t& info, bool jpeg, const char *filename, int width, int height, byte *data )
{
    CUtlBuffer outBuf;
    bool bSuccess = false;
    if ( jpeg )
    {
        bSuccess = videomode->TakeSnapshotJPEGToBuffer( outBuf, info.jpeg_quality );
    }
    else
    {
        bSuccess = TGAWriter::WriteToBuffer( data, outBuf, width, height, IMAGE_FORMAT_BGR888, IMAGE_FORMAT_RGB888 );
    }

    if ( bSuccess )
    {
        if ( !g_pFileSystem->WriteFile( filename, nullptr, outBuf ) )
        {
            Warning( "Couldn't write movie snapshot to file %s.\n", filename );
            Cbuf_AddText( "endmovie\n" );
        }
    }
}

//-----------------------------------------------------------------------------
// Purpose: Store current frame to numbered .bmp file
// Input  : *pFilename - 
//-----------------------------------------------------------------------------
extern IVideoRecorder *g_pVideoRecorder;

void CVideoMode_Common::WriteMovieFrame( const MovieInfo_t& info )
{
    char const *pMovieName = info.moviename;
    int nMovieFrame = info.movieframe;

    if ( g_LostVideoMemory )
        return;

    if ( !pMovieName[0] )
    {
        Cbuf_AddText( "endmovie\n" );
        ConMsg( "Tried to write movie buffer with no filename set!\n" );
        return;
    }

    int imagesize = GetModeStereoWidth() * GetModeStereoHeight();
    BGR888_t *hp = new BGR888_t[ imagesize ];

    // Get Bits from material system
    ReadScreenPixels( 0, 0, GetModeStereoWidth(), GetModeStereoHeight(), hp, IMAGE_FORMAT_BGR888 );

    // Store frame to disk
    if ( info.DoTga() )
    {
        VID_ProcessMovieFrame( info, false, va( "%s%04d.tga", pMovieName, nMovieFrame ), 
            GetModeStereoWidth(), GetModeStereoHeight(), (unsigned char*)hp );
    }

    if ( info.DoJpg() )
    {
        VID_ProcessMovieFrame( info, true, va( "%s%04d.jpg", pMovieName, nMovieFrame ), 
            GetModeStereoWidth(), GetModeStereoHeight(), (unsigned char*)hp );
    }

    if ( info.DoVideo() )
    {
		g_pVideoRecorder->AppendVideoFrame( hp );
    }

    delete[] hp;
}

//-----------------------------------------------------------------------------
// Purpose: Expanded data destination object for CUtlBuffer output
//-----------------------------------------------------------------------------
struct JPEGDestinationManager_t
{
    struct jpeg_destination_mgr pub; // public fields
    
    CUtlBuffer  *pBuffer;       // target/final buffer
    byte        *buffer;        // start of temp buffer
};

// choose an efficiently bufferaable size
#define OUTPUT_BUF_SIZE  4096   

//-----------------------------------------------------------------------------
// Purpose:  Initialize destination --- called by jpeg_start_compress
//  before any data is actually written.
//-----------------------------------------------------------------------------
METHODDEF(void) init_destination (j_compress_ptr cinfo)
{
    JPEGDestinationManager_t *dest = ( JPEGDestinationManager_t *) cinfo->dest;
    
    // Allocate the output buffer --- it will be released when done with image
    dest->buffer = (byte *)
        (*cinfo->mem->alloc_small) ((j_common_ptr) cinfo, JPOOL_IMAGE,
        OUTPUT_BUF_SIZE * sizeof(byte));
    
    dest->pub.next_output_byte = dest->buffer;
    dest->pub.free_in_buffer = OUTPUT_BUF_SIZE;
}

//-----------------------------------------------------------------------------
// Purpose: Empty the output buffer --- called whenever buffer fills up.
// Input  : boolean - 
//-----------------------------------------------------------------------------
METHODDEF(boolean) empty_output_buffer (j_compress_ptr cinfo)
{
    JPEGDestinationManager_t *dest = ( JPEGDestinationManager_t * ) cinfo->dest;
    
    CUtlBuffer *buf = dest->pBuffer;

    // Add some data
    buf->Put( dest->buffer, OUTPUT_BUF_SIZE ); //-V2002
    
    dest->pub.next_output_byte = dest->buffer;
    dest->pub.free_in_buffer = OUTPUT_BUF_SIZE;
    
    return TRUE;
}

//-----------------------------------------------------------------------------
// Purpose: Terminate destination --- called by jpeg_finish_compress
// after all data has been written.  Usually needs to flush buffer.
//
// NB: *not* called by jpeg_abort or jpeg_destroy; surrounding
// application must deal with any cleanup that should happen even
// for error exit.
//-----------------------------------------------------------------------------
METHODDEF(void) term_destination (j_compress_ptr cinfo)
{
    JPEGDestinationManager_t *dest = (JPEGDestinationManager_t *) cinfo->dest;
    size_t datacount = OUTPUT_BUF_SIZE - dest->pub.free_in_buffer;
    
    CUtlBuffer *buf = dest->pBuffer;

    /* Write any data remaining in the buffer */
    if (datacount > 0) 
    {
        buf->Put( dest->buffer, datacount ); //-V2002
    }
}

//-----------------------------------------------------------------------------
// Purpose: Set up functions for writing data to a CUtlBuffer instead of FILE *
//-----------------------------------------------------------------------------
GLOBAL(void) jpeg_UtlBuffer_dest (j_compress_ptr cinfo, CUtlBuffer *pBuffer )
{
    JPEGDestinationManager_t *dest;
    
    /* The destination object is made permanent so that multiple JPEG images
    * can be written to the same file without re-executing jpeg_stdio_dest.
    * This makes it dangerous to use this manager and a different destination
    * manager serially with the same JPEG object, because their private object
    * sizes may be different.  Caveat programmer.
    */
    if (cinfo->dest == nullptr) {  /* first time for this JPEG object? */
        cinfo->dest = (struct jpeg_destination_mgr *)
            (*cinfo->mem->alloc_small) ((j_common_ptr) cinfo, JPOOL_PERMANENT,
            sizeof(JPEGDestinationManager_t));
    }
    
    dest = ( JPEGDestinationManager_t * ) cinfo->dest;

    dest->pub.init_destination      = init_destination;
    dest->pub.empty_output_buffer   = empty_output_buffer;
    dest->pub.term_destination      = term_destination;
    dest->pBuffer                   = pBuffer;
}

bool CVideoMode_Common::TakeSnapshotJPEGToBuffer( CUtlBuffer& buf, int quality )
{
    if ( g_LostVideoMemory )
        return false;

    // Validate quality level
    quality = clamp( quality, 1, 100 );

    // Allocate space for bits
    std::unique_ptr<uint8[]> pImage = std::make_unique<uint8[]>( GetModeStereoWidth() * 3 * GetModeStereoHeight() );
    if ( !pImage )
    {
        Warning( "Unable to allocate %i bytes for image\n", GetModeStereoWidth() * 3 * GetModeStereoHeight() );
        return false;
    }

    // Get Bits from the material system
    ReadScreenPixels( 0, 0, GetModeStereoWidth(), GetModeStereoHeight(), pImage.get(), IMAGE_FORMAT_RGB888 );

    JSAMPROW row_pointer[1];     // pointer to JSAMPLE row[s]

    // physical row width in image buffer
    int row_stride = GetModeStereoWidth() * 3; // JSAMPLEs per row in image_buffer

    // stderr handler
    jpeg_error_mgr jerr;
    // compression data structure
    jpeg_compress_struct cinfo = {};
    // point at stderr
    cinfo.err = jpeg_std_error(&jerr);

    // create compressor
    jpeg_create_compress(&cinfo);
    RunCodeAtScopeExit(jpeg_destroy_compress(&cinfo));

    // Hook CUtlBuffer to compression
    jpeg_UtlBuffer_dest(&cinfo, &buf );

    // image width and height, in pixels
    cinfo.image_width = GetModeStereoWidth();
    cinfo.image_height = GetModeStereoHeight();
    // RGB is 3 componnent
    cinfo.input_components = 3;
    // # of color components per pixel
    cinfo.in_color_space = JCS_RGB;

    // Apply settings
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, quality, TRUE );

    // Start compressor
    jpeg_start_compress(&cinfo, TRUE);
    RunCodeAtScopeExit(jpeg_finish_compress(&cinfo));
    
    // Write scanlines
    while ( cinfo.next_scanline < cinfo.image_height ) 
    {
        row_pointer[ 0 ] = &pImage[ cinfo.next_scanline * row_stride ];
        jpeg_write_scanlines( &cinfo, row_pointer, 1 );
    }

    return true;
}

//-----------------------------------------------------------------------------
// Purpose: Write vid.buffer out as a .jpg file
// Input  : *pFilename - 
//-----------------------------------------------------------------------------
void CVideoMode_Common::TakeSnapshotJPEG( const char *pFilename, int quality )
{
    Assert( pFilename );

    // Output buffer
    CUtlBuffer buf( (intp)0, 0 );

    // dimhotepus: The result was ignored. When the screen can not be captured (lost video memory) the buffer is
    // empty, yet an empty .jpg was created, the "Wrote" message printed and nothing else reported.
    if ( !TakeSnapshotJPEGToBuffer( buf, quality ) )
    {
        Warning( "Unable to take a screenshot for '%s'.\n", pFilename );
        return;
    }

    int finalSize = 0;
    FileHandle_t fh = g_pFileSystem->Open( pFilename, "wb" );
    if ( fh )
    {
        RunCodeAtScopeExit(g_pFileSystem->Close( fh ));

        g_pFileSystem->Write( buf.Base(), buf.TellPut(), fh );

        finalSize = g_pFileSystem->Tell( fh );
    }

    // Show info to console.
    char orig[ 64 ];
    char final[ 64 ];
    V_strcpy_safe( orig, Q_pretifymem( GetModeStereoWidth() * 3 * GetModeStereoHeight(), 2, true ) );
    V_strcpy_safe( final, Q_pretifymem( finalSize, 2, true ) );

    Msg( "Wrote '%s': %s (%dx%d) compressed (quality %d) to %s.\n",
        pFilename, orig, GetModeStereoWidth(), GetModeStereoHeight(), quality, final );

	if ( finalSize > 0 )
	{
		char szPath[MAX_PATH];
		szPath[0] = 0;
		if ( g_pFileSystem->GetLocalPath_safe( pFilename, szPath ) )
		{
			AddScreenshotToSteam( szPath, GetModeStereoWidth(), GetModeStereoHeight() );
		}
	}
}

//-----------------------------------------------------------------------------
// The version of the VideoMode class for the material system 
//-----------------------------------------------------------------------------
class CVideoMode_MaterialSystem: public CVideoMode_Common
{
public:
    typedef CVideoMode_Common BaseClass;
    
    CVideoMode_MaterialSystem( );

    virtual bool        Init( );
    virtual void        Shutdown( void );
    void                UpdateModeList() override;
    virtual void        SetGameWindow( void *hWnd );
    virtual bool        SetMode( int nWidth, int nHeight, bool bWindowed, bool bBorderless );
    virtual void        ReleaseVideo( void );
    virtual void        RestoreVideo( void );
    virtual void        AdjustForModeChange( void );
    virtual void        ReadScreenPixels( int x, int y, int w, int h, void *pBuffer, ImageFormat format );

private:
    virtual void        ReleaseFullScreen( void );
    virtual void        ChangeDisplaySettingsToFullscreen( int nWidth, int nHeight, int nBPP );
};

static void VideoMode_AdjustForModeChange( void )
{
    ( ( CVideoMode_MaterialSystem * )videomode )->AdjustForModeChange();
}


//-----------------------------------------------------------------------------
// Constructor, destructor
//-----------------------------------------------------------------------------
CVideoMode_MaterialSystem::CVideoMode_MaterialSystem( )
{
}


//-----------------------------------------------------------------------------
// Initialization
//-----------------------------------------------------------------------------
bool CVideoMode_MaterialSystem::Init( )
{
    m_bSetModeOnce = false;
    m_bPlayedStartupVideo = false;

    UpdateModeList();

    materials->AddModeChangeCallBack( &VideoMode_AdjustForModeChange );
    SetInitialized( true );
    return true;
}


//-----------------------------------------------------------------------------
// Rebuilds the mode list.  The shader API lists the modes of the monitor the
// game window is on (DirectX 11) or of its adapter (DirectX 9), and the
// desktop refresh rate is that monitor's, so the list follows the window.
//-----------------------------------------------------------------------------
void CVideoMode_MaterialSystem::UpdateModeList()
{
    m_nNumModes = 0;

    // we only support 32-bit rendering.
    constexpr int bitsperpixel = 32;
    const bool bAllowSmallModes = CommandLine()->HasParm( "-small" );

    const unsigned nAdapter = materials->GetCurrentAdapter();
    const unsigned nModeCount = materials->GetModeCount(nAdapter);

    int nDesktopWidth, nDesktopHeight, nDesktopRefresh;
    game->GetDesktopInfo( nDesktopWidth, nDesktopHeight, nDesktopRefresh );

	MaterialVideoMode_t info;
    for ( unsigned i = 0; i < nModeCount; i++ )
    {
        materials->GetModeInfo( nAdapter, i, info );

        if ( info.m_Width < BASE_WIDTH || info.m_Height < BASE_HEIGHT )
        {
            // dimhotepus: 0 x 0 is a mode the shader API failed to get (the
            // list changed since GetModeCount), not a small mode.
            if ( !bAllowSmallModes || info.m_Width <= 0 || info.m_Height <= 0 )
                continue;
        }

        // make sure we don't already have this mode listed
        bool bAlreadyInList = false;
        for ( int j = 0; j < m_nNumModes; j++ )
        {
            auto &mode = m_rgModeList[j];
            if ( info.m_Width == mode.width && info.m_Height == mode.height )
            {
				// in VR mode we want the highest refresh rate, without regard for the desktop refresh rate
				if ( UseVR() || ShouldForceVRActive() )
				{
					if ( info.m_RefreshRate > mode.refreshRate )
					{
						mode.refreshRate = info.m_RefreshRate;
					}
				}
				else
				{
					// choose the highest refresh rate available for each mode up to the desktop rate

					// if the new mode is valid and current is invalid or not as high, choose the new one
					if ( info.m_RefreshRate <= nDesktopRefresh &&
                        (mode.refreshRate > nDesktopRefresh ||
                         mode.refreshRate < info.m_RefreshRate) )
					{
						mode.refreshRate = info.m_RefreshRate;
					}
				}

                bAlreadyInList = true;
                break;
            }
        }

        if ( bAlreadyInList )
            continue;

        auto &mode = m_rgModeList[m_nNumModes];
        mode.width = info.m_Width;
        mode.height = info.m_Height;
        mode.bpp = bitsperpixel;
        // NOTE: Don't clamp this to the desktop rate because we want to be sure we've only added
        // modes that the adapter can do and maybe the desktop rate isn't available in this mode
        mode.refreshRate = info.m_RefreshRate;

        if ( ++m_nNumModes >= MAX_MODE_LIST )
            break;
    }

    // Sort modes for easy searching later
    if ( m_nNumModes > 1 )
    {
        std::sort( &m_rgModeList[0], &m_rgModeList[0] + m_nNumModes, VideoModeComparer{} );
    }
}


void CVideoMode_MaterialSystem::Shutdown()
{
    materials->RemoveModeChangeCallBack( &VideoMode_AdjustForModeChange );
    BaseClass::Shutdown();
}


//-----------------------------------------------------------------------------
// Sets the video mode
//-----------------------------------------------------------------------------
bool CVideoMode_MaterialSystem::SetMode( int nWidth, int nHeight, bool bWindowed, bool bBorderless )
{
    // Necessary for mode selection to work
    int nFoundMode = FindVideoMode( nWidth, nHeight, bWindowed || bBorderless );
    vmode_t *pMode = GetMode( nFoundMode );

    // update current video state
    MaterialSystem_Config_t config = *g_pMaterialSystemConfig;
    config.m_VideoMode.m_Width = pMode->width;
    config.m_VideoMode.m_Height = pMode->height;

	// make sure VR mode is up to date
	config.SetFlag( MATSYS_VIDCFG_FLAGS_VR_MODE, UseVR() || ShouldForceVRActive() );

	if ( ShouldForceVRActive() )
	{
		config.m_nVRModeAdapter = materials->GetCurrentAdapter();
	}

#ifdef SWDS
    config.m_VideoMode.m_RefreshRate = 60;
#else
    config.m_VideoMode.m_RefreshRate = GetRefreshRateForMode( pMode );
#endif

    config.SetFlag( MATSYS_VIDCFG_FLAGS_WINDOWED, bWindowed );
	config.SetFlag( MATSYS_VIDCFG_FLAGS_NO_WINDOW_BORDER, bBorderless );

    // FIXME: This is trash. We have to do *different* things depending on how we're setting the mode!
    if ( !m_bSetModeOnce )
    {
		//Debugger();
		
        if ( !materials->SetMode( game->GetMainDeviceWindow(), config ) )
            return false;

        m_bSetModeOnce = true;

        // dimhotepus: Device exists now, report the real renderer.
        game->UpdateRendererInfo();

        return true;
    }

    // update the config 
    OverrideMaterialSystemConfig( config );
    return true;
}


//-----------------------------------------------------------------------------
// Called by the material system when mode changes after a call to OverrideConfig
//-----------------------------------------------------------------------------
void CVideoMode_MaterialSystem::AdjustForModeChange( void )
{
    if ( InEditMode() )
        return;

    // get previous size
    int nOldUIWidth = GetModeUIWidth();
    int nOldUIHeight = GetModeUIHeight();

    // Get the new mode info from the config record
    int nNewWidth = g_pMaterialSystemConfig->m_VideoMode.m_Width;
    int nNewHeight = g_pMaterialSystemConfig->m_VideoMode.m_Height;
    bool bWindowed = g_pMaterialSystemConfig->Windowed();
    bool bBorderless = g_pMaterialSystemConfig->NoWindowBorder();

    // reset the window size
    CMatRenderContextPtr pRenderContext( materials );

    ResetCurrentModeForNewResolution( nNewWidth, nNewHeight, bWindowed, bBorderless );
    AdjustWindow( GetModeWidth(), GetModeHeight(), GetModeBPP(), IsWindowedMode(), IsBorderlessMode() );
    MarkClientViewRectDirty();
    pRenderContext->Viewport( 0, 0, GetModeStereoWidth(), GetModeStereoHeight() );

    // fixup vgui
    vgui::surface()->OnScreenSizeChanged( nOldUIWidth, nOldUIHeight );
    
    // Re-init the HUD
    ClientDLL_HudVidInit();

    // dimhotepus: Device may be recreated (other adapter), refresh the renderer.
    game->UpdateRendererInfo();
}


//-----------------------------------------------------------------------------
// Sets the game window in editor mode
//-----------------------------------------------------------------------------
void CVideoMode_MaterialSystem::SetGameWindow( void *hWnd )
{
    if ( hWnd == nullptr )
    {
        // No longer confine rendering into this view
        materials->SetView( nullptr );
        return;
    }

    // When running in edit mode, just use hammer's window
    game->SetGameWindow( (HWND)hWnd );

    // FIXME: Move this code into the _MaterialSystem version of CVideoMode
    // In editor mode, the mode width + height is equal to the desktop width + height
    MaterialVideoMode_t mode;
    materials->GetDisplayMode( mode );
    m_bWindowed = true;
    m_nModeWidth = mode.m_Width;
    m_nModeHeight = mode.m_Height;

    materials->SetView( game->GetMainDeviceWindow() );
}


//-----------------------------------------------------------------------------
// Called when we lose the video buffer (alt-tab)
//-----------------------------------------------------------------------------
void CVideoMode_MaterialSystem::ReleaseVideo( void )
{
    if ( IsWindowedMode() || IsBorderlessMode() )
        return;

    ReleaseFullScreen();
}


//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void CVideoMode_MaterialSystem::RestoreVideo( void )
{
    if ( IsWindowedMode() || IsBorderlessMode() )
        return;

#if defined( USE_SDL )
	SDL_ShowWindow( (SDL_Window*)game->GetMainWindow() );
#else
	ShowWindow( (HWND)game->GetMainWindow(), SW_SHOWNORMAL );
#endif
    AdjustWindow( GetModeWidth(), GetModeHeight(), GetModeBPP(), IsWindowedMode(), IsBorderlessMode() );
}


//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
void CVideoMode_MaterialSystem::ReleaseFullScreen( void )
{
    if ( IsWindowedMode() || IsBorderlessMode() )
        return;

#if !defined( USE_SDL )
	// dimhotepus: The shader API leaves exclusive fullscreen and restores the
	// desktop display mode (D3D9Ex / DXGI do on focus loss), the engine only
	// hides the window.  See shaderdevicebase.h.
	ShowWindow( (HWND)game->GetMainWindow(), SW_MINIMIZE );
#endif
}


//-----------------------------------------------------------------------------
// Purpose: Use Change Display Settings to go Full Screen
//-----------------------------------------------------------------------------
void CVideoMode_MaterialSystem::ChangeDisplaySettingsToFullscreen( int nWidth, int nHeight, int nBPP )
{
    if ( IsWindowedMode() || IsBorderlessMode() )
        return;

#if defined( USE_SDL )
	g_pLauncherMgr->SetWindowFullScreen( true, nWidth, nHeight );
#else
	// dimhotepus: Not called on Windows: the shader API owns the display
	// mode, see AdjustWindow.
	(void)nWidth;
	(void)nHeight;
	(void)nBPP;
#endif
}

void CVideoMode_MaterialSystem::ReadScreenPixels( int x, int y, int w, int h, void *pBuffer, ImageFormat format )
{
    if ( !g_LostVideoMemory )
    {
        bool bReadPixelsFromFrontBuffer = g_pMaterialSystemHardwareConfig->ReadPixelsFromFrontBuffer();
        if( bReadPixelsFromFrontBuffer )
        {
            Shader_SwapBuffers();
        }

        CMatRenderContextPtr pRenderContext( materials );

        Rect_t rect;
        rect.x = x;
        rect.y = y;
        rect.width = w;
        rect.height = h;

        pRenderContext->ReadPixelsAndStretch( &rect, &rect, (unsigned char*)pBuffer, format, w * ImageLoader::SizeInBytes( format ) );

        if( bReadPixelsFromFrontBuffer )
        {
            Shader_SwapBuffers();
        }
    }
    else
    {
        intp nBytes = ImageLoader::GetMemRequired( w, h, 1, format, false );
        memset( pBuffer, 0, nBytes );
    }
}


//-----------------------------------------------------------------------------
// Class factory
//-----------------------------------------------------------------------------

IVideoMode *videomode = nullptr;

void VideoMode_Create( )
{
    videomode = new CVideoMode_MaterialSystem;
    Assert( videomode );
}

void VideoMode_Destroy()
{
    if ( videomode )
    {
        auto *pVideoMode_MS = static_cast<CVideoMode_MaterialSystem*>(videomode);
        delete pVideoMode_MS;
        videomode = nullptr;
    }
}
