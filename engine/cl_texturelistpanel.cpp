//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//=============================================================================//

#include "client_pch.h"

#include "cl_texturelistpanel.h"

#include "bitvec.h"
#include "con_nprint.h"
#include "client.h"
#include "client_class.h"
#include "gl_matsysiface.h"
#include "host.h"
#include "icliententitylist.h"
#include "igame.h"
#include "ivideomode.h"
#include "ivtex.h"
#include "vgui_basepanel.h"
#include "vgui_helpers.h"
// dimhotepus: Exclude perforce
// #include "p4lib/ip4.h"

#include "vgui/ISurface.h"
#include "vgui/IScheme.h"
#include "vgui/IVGui.h"
#include "vgui/ISystem.h"
#include "vgui/ILocalize.h"

#include "vgui_controls/Controls.h"
#include "vgui_controls/Frame.h"
#include "vgui_controls/TreeView.h"
#include "vgui_controls/ListPanel.h"
#include "vgui_controls/ListViewPanel.h"
#include "vgui_controls/TreeViewListControl.h"

#include "tier0/vprof.h"
#include "tier1/KeyValues.h"
#include "tier1/smartptr.h"
#include "tier1/utlsymbol.h"
#include "tier1/UtlStringMap.h"
#include "tier1/utldict.h"
#include "tier2/tier2.h"
#include "tier2/fileutils.h"
#include "tier2/p4helpers.h"

#include "materialsystem/imaterial.h"
#include "materialsystem/imaterialvar.h"
#include "materialsystem/imesh.h"
#include "materialsystem/idebugtextureinfo.h"
#include "materialsystem/itexture.h"

#include "VGuiMatSurface/IMatSystemSurface.h"
#include "vtf/vtf.h"

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

#define KEYNAME_NAME			"Name"
#define KEYNAME_PATH			"Path"
#define KEYNAME_BINDS_MAX		"BindsMax"
#define KEYNAME_BINDS_FRAME		"BindsFrame"
#define KEYNAME_SIZE			"Size"
#define KEYNAME_FORMAT			"Format"
#define KEYNAME_WIDTH			"Width"
#define KEYNAME_HEIGHT			"Height"
#define KEYNAME_TEXTURE_GROUP	"TexGroup"

#define COPYTOCLIPBOARD_CMDNAME "CopyToClipboard"

// dimhotepus: Restrict to 0...1 range as bool.
static ConVar mat_texture_list( "mat_texture_list", "0", FCVAR_CHEAT, "For debugging, show a list of used textures per frame", true, 0, true, 1 );

enum class TxListPanelRequest
{
	TXR_NONE,
	TXR_SHOW,
	TXR_RUNNING,
	TXR_HIDE
};

static TxListPanelRequest s_eTxListPanelRequest = TxListPanelRequest::TXR_NONE;

IVTex* VTex_Load( CSysModule** pModule );
void VTex_Unload( CSysModule *pModule );
void* CubemapsFSFactory( const char *pName, int *pReturnCode );
bool StripDirName( char *pFilename );

// These are here so you can bind a key to +mat_texture_list and toggle it on and off.
void mat_texture_list_on_f();
void mat_texture_list_off_f();

ConCommand mat_texture_list_on( "+mat_texture_list", mat_texture_list_on_f );
ConCommand mat_texture_list_off( "-mat_texture_list", mat_texture_list_off_f );

// dimhotepus: Restrict to 0...1 range as bool.
ConVar mat_texture_list_all( "mat_texture_list_all", "0", FCVAR_NEVER_AS_STRING|FCVAR_CHEAT, "If this is nonzero, then the texture list panel will show all currently-loaded textures.", true, 0, true, 1 );

// dimhotepus: Restrict to 0...1 range as bool.
ConVar mat_texture_list_view( "mat_texture_list_view", "1", FCVAR_NEVER_AS_STRING|FCVAR_CHEAT, "If this is nonzero, then the texture list panel will render thumbnails of currently-loaded textures.", true, 0, true, 1 );

// dimhotepus: Restrict to 0...1 range as bool.
ConVar mat_show_texture_memory_usage( "mat_show_texture_memory_usage", "0", FCVAR_NEVER_AS_STRING|FCVAR_CHEAT, "Display the texture memory usage on the HUD.", true, 0, true, 1 );


static int g_warn_texkbytes = 1499;
static int g_warn_texdimensions = 1024;
static bool g_warn_enable = true;
static bool g_cursorset = false;

class CTextureListPanel;
static CTextureListPanel *g_pTextureListPanel = nullptr;
static bool g_bRecursiveRequestToShowTextureList = false;
static int g_nSaveQueueState = std::numeric_limits<int>::min();


//
// A class to mimic a list view
//

namespace vgui
{

class TileViewPanelEx : public Panel
{
	DECLARE_CLASS_SIMPLE_OVERRIDE( TileViewPanelEx, Panel );

public:
	TileViewPanelEx( Panel *parent, const char *panelName );
	~TileViewPanelEx();

public:
	virtual void SetFont( HFont hFont );
	virtual HFont GetFont();

public:
	enum class HitTest_t
	{
		HT_NOTHING = 0,
		HT_TILE
	};
	virtual HitTest_t HitTest( int x, int y, int &iTile );
	virtual bool GetTileOrg( int iTile, int &x, int &y );

protected: // Overrides for contents
	virtual intp GetNumTiles() = 0;
	virtual void GetTileSize( int &wide, int &tall ) = 0;
	virtual void RenderTile( int iTile, int x, int y ) = 0;

protected:
	// Handlers
	void OnMouseWheeled( int delta ) override;
	void OnSizeChanged( int wide, int tall ) override; 
	void PerformLayout() override;
	void Paint() override;
	void ApplySchemeSettings( IScheme *pScheme ) override;
	MESSAGE_FUNC( OnSliderMoved, "ScrollBarSliderMoved" );

protected:
	virtual bool ComputeLayoutInfo();
	intp m_li_numTiles;							//!< Total number of tiles
	int m_li_numVisibleTiles;					//!< Number of tiles fitting in the client area
	int m_li_wide, m_li_tall;					//!< Tile area width/height
	int m_li_wideItem, m_li_tallItem;			//!< Every item width/height
	int m_li_colVisible, m_li_rowVisible;		//!< Num columns/rows fitting in the client area
	int m_li_rowNeeded;							//!< Num rows required to fit all numTiles
	int m_li_startTile, m_li_endTile;			//!< Start/end tile that are rendered in the client area

private:
	ScrollBar	*m_hbar;
	HFont		m_hFont;
};



//
//  Implementation details
//

TileViewPanelEx::TileViewPanelEx( Panel *parent, const char *panelName ) :
	Panel( parent, panelName ),
	m_hbar( nullptr ),
	m_hFont( INVALID_FONT )
{
	m_hbar = new ScrollBar( this, "VerticalScrollBar", true );
	m_hbar->AddActionSignalTarget( this );
	m_hbar->SetVisible( true );
}

TileViewPanelEx::~TileViewPanelEx()
{
	delete m_hbar;
}

void TileViewPanelEx::SetFont( HFont hFont )
{
	m_hFont = hFont;
	Repaint();
}

HFont TileViewPanelEx::GetFont()
{
	return m_hFont;
}

TileViewPanelEx::HitTest_t TileViewPanelEx::HitTest( int x, int y, int &iTile )
{
	iTile = -1;

	if ( !ComputeLayoutInfo() )
		return HitTest_t::HT_NOTHING;

	int hitCol = ( x / m_li_wideItem );
	int hitRow = ( y / m_li_tallItem );

	if ( hitCol >= m_li_colVisible )
		return HitTest_t::HT_NOTHING;
	if ( hitRow > m_li_rowVisible )
		return HitTest_t::HT_NOTHING;

	int hitTile = m_li_startTile + hitCol + hitRow * m_li_colVisible;
	if ( hitTile >= m_li_endTile )
		return HitTest_t::HT_NOTHING;

	// Hit tile
	iTile = hitTile;
	return HitTest_t::HT_TILE;
}

bool TileViewPanelEx::GetTileOrg( int iTile, int &x, int &y )
{
	if ( m_li_colVisible <= 0 )
		return false;
	if ( iTile < m_li_startTile || iTile >= m_li_endTile )
		return false;

	x = 0 + ( ( iTile - m_li_startTile ) % m_li_colVisible ) * m_li_wideItem;
	y = 0 + ( ( iTile - m_li_startTile ) / m_li_colVisible ) * m_li_tallItem;

	return true;
}

void TileViewPanelEx::OnMouseWheeled( int delta )
{
	if ( m_hbar->IsVisible() )
	{
		int val = m_hbar->GetValue();
		val -= delta;
		m_hbar->SetValue( val );
	}
}

void TileViewPanelEx::OnSizeChanged( int wide, int tall )
{
	BaseClass::OnSizeChanged( wide, tall );
	InvalidateLayout();
	Repaint();
}

void TileViewPanelEx::PerformLayout()
{
	intp numTiles = GetNumTiles();
	m_hbar->SetVisible( false );

	int wide, tall;
	GetSize( wide, tall );
	wide -= m_hbar->GetWide();

	// dimhotepus: Scale UI.
	m_hbar->SetPos( wide - QuickPropScale( 2 ), 0 );
	m_hbar->SetTall( tall );
	
	if ( !numTiles )
		return;

	int wideItem, tallItem;
	wideItem = tallItem = QuickPropScale( 1 );
	GetTileSize( wideItem, tallItem );
	if ( !wideItem || !tallItem )
		return;

	int colVisible = wide / wideItem;
	int rowVisible = tall / tallItem;
	if ( rowVisible <= 0 || colVisible <= 0 )
		return;

	int rowNeeded = ( numTiles + colVisible - 1 ) / colVisible;

	int startTile = 0;
	if ( rowNeeded > rowVisible )
	{
		m_hbar->SetRange( 0, rowNeeded );
		m_hbar->SetRangeWindow( rowVisible );
		m_hbar->SetButtonPressedScrollValue( 1 );

		m_hbar->SetVisible( true );
		m_hbar->InvalidateLayout();

		int val = m_hbar->GetValue();
		startTile = val * colVisible;
	}
}

bool TileViewPanelEx::ComputeLayoutInfo()
{
	m_li_numTiles = GetNumTiles();
	if ( !m_li_numTiles )
		return false;

	GetSize( m_li_wide, m_li_tall );
	m_li_wide -= m_hbar->GetWide();

	m_li_wideItem = QuickPropScale( 1 ), m_li_tallItem = QuickPropScale( 1 );
	GetTileSize( m_li_wideItem, m_li_tallItem );
	if ( !m_li_wideItem || !m_li_tallItem )
		return false;

	m_li_colVisible = m_li_wide / m_li_wideItem;
	m_li_rowVisible = m_li_tall / m_li_tallItem;
	if ( m_li_rowVisible <= 0 || m_li_colVisible <= 0 )
		return false;

	m_li_rowNeeded = ( m_li_numTiles + m_li_colVisible - 1 ) / m_li_colVisible;
	m_li_numVisibleTiles = m_li_colVisible * m_li_rowVisible;

	m_li_startTile = 0;
	if ( m_li_rowNeeded > m_li_rowVisible )
	{
		int val = m_hbar->GetValue();
		m_li_startTile = val * m_li_colVisible;
	}

	if ( m_li_startTile >= m_li_numTiles )
		m_li_startTile = m_li_numTiles - m_li_numVisibleTiles;
	if ( m_li_startTile < 0 )
		m_li_startTile = 0;

	m_li_endTile = m_li_startTile + m_li_numVisibleTiles + m_li_colVisible; // draw the partly visible items
	if ( m_li_endTile > m_li_numTiles )
		m_li_endTile = m_li_numTiles;

	return true;
}

void TileViewPanelEx::Paint()
{
	BaseClass::Paint();

	// Now render all our tiles
	if ( !ComputeLayoutInfo() )
		return;

	for ( int iRenderTile = m_li_startTile; iRenderTile < m_li_endTile; ++ iRenderTile )
	{
		int x = 0 + ( ( iRenderTile - m_li_startTile ) % m_li_colVisible ) * m_li_wideItem;
		int y = 0 + ( ( iRenderTile - m_li_startTile ) / m_li_colVisible ) * m_li_tallItem;
		RenderTile( iRenderTile, x, y );
	}
}

void TileViewPanelEx::ApplySchemeSettings( IScheme *pScheme )
{
	BaseClass::ApplySchemeSettings( pScheme );

	SetBgColor( GetSchemeColor( "ListPanel.BgColor", pScheme ) );
	SetBorder( pScheme->GetBorder("ButtonDepressedBorder" ) );

	SetFont( pScheme->GetFont( "Default", IsProportional() ) );
}

void TileViewPanelEx::OnSliderMoved()
{
	InvalidateLayout();
	Repaint();
}



}; // namespace vgui


//////////////////////////////////////////////////////////////////////////
//
// Material access
//
//////////////////////////////////////////////////////////////////////////

class CAutoMatSysDebugMode
{
public:
	CAutoMatSysDebugMode();
	~CAutoMatSysDebugMode();

	void ScheduleCleanupTextureVar( IMaterialVar *pVar );

protected:
	bool bOldDebugMode;
	// dimhotepus: Use uin32 for index as expected by code.
	CUtlRBTree< IMaterialVar *, uint32 > arrCleanupVars;
};

CAutoMatSysDebugMode::CAutoMatSysDebugMode() :
	arrCleanupVars( DefLessFunc(IMaterialVar *) )
{
	g_pMaterialSystem->Flush();
	bOldDebugMode = g_pMaterialSystemDebugTextureInfo->SetDebugTextureRendering( true );
}

CAutoMatSysDebugMode::~CAutoMatSysDebugMode()
{
	g_pMaterialSystem->Flush();
	g_pMaterialSystemDebugTextureInfo->SetDebugTextureRendering( bOldDebugMode );

	for ( uint32 k = 0; k < arrCleanupVars.Count(); ++ k )
	{
		IMaterialVar *pVar = arrCleanupVars.Element( k );
		pVar->SetUndefined();
	}
}

void CAutoMatSysDebugMode::ScheduleCleanupTextureVar( IMaterialVar *pVar )
{
	if ( !pVar )
		return;

	arrCleanupVars.InsertIfNotFound( pVar );
}

static IMaterial * UseDebugMaterial( char const *szMaterial, ITexture *pMatTexture, CAutoMatSysDebugMode *pRestoreVars )
{
	if ( !szMaterial || !pMatTexture )
		return nullptr;

	bool foundVar;

	IMaterial *pMaterial = materials->FindMaterial( szMaterial, TEXTURE_GROUP_OTHER, false );
	// IMaterial *pMaterial = materials->FindMaterial( "debug/debugempty", TEXTURE_GROUP_OTHER, false );
	if ( !pMaterial )
		return nullptr;

	IMaterialVar *BaseTextureVar = pMaterial->FindVar( "$basetexture", &foundVar, false );
	// IMaterialVar *BaseTextureVar = pMaterial->FindVar( "$basetexture", &foundVar, false );
	if ( !foundVar || !BaseTextureVar )
		return nullptr;

	IMaterialVar *FrameVar = pMaterial->FindVar( "$frame", &foundVar, false );
	if ( foundVar && FrameVar )
	{
		int numAnimFrames = pMatTexture->GetNumAnimationFrames();

		if ( pMatTexture->IsRenderTarget() || pMatTexture->IsProcedural() )
			numAnimFrames = 0; // Cannot use the stencil parts of the render targets and shouldn't use the other frames of procedural textures

		FrameVar->SetIntValue( ( numAnimFrames > 0 ) ? ( g_ClientGlobalVariables.tickcount % numAnimFrames ) : 0 );
	}

	BaseTextureVar->SetTextureValue( pMatTexture );

	if ( pRestoreVars )
	{
		pRestoreVars->ScheduleCleanupTextureVar( BaseTextureVar );
	}

	return pMaterial;
}

static void RenderTexturedRect( vgui::Panel *pPanel, IMaterial *pMaterial, int x, int y, int x1, int y1, int xoff = 0, int yoff = 0 )
{
	CAutoMatSysDebugMode auto_matsysdebugmode;

	int tall = pPanel->GetTall();
	float fHeightUV = 1.0f;
	if ( y1 > tall )
	{
		fHeightUV = float( tall - y ) / float( y1 - y );
		y1 = tall;
	}
	if ( y1 <= y )
		return;

	pPanel->LocalToScreen( x, y );
	pPanel->LocalToScreen( x1, y1 );

	x += xoff; x1 += xoff; y += yoff; y1 += yoff;

	CMatRenderContextPtr pRenderContext( materials );
	pRenderContext->Bind( pMaterial );
	IMesh* pMesh = pRenderContext->GetDynamicMesh( true );

	CMeshBuilder meshBuilder;
	meshBuilder.Begin( pMesh, MATERIAL_QUADS, 1 );

	meshBuilder.Position3f( x, y, 0.0f );
	meshBuilder.TexCoord2f( 0, 0.0f, 0.0f );
	meshBuilder.AdvanceVertex();

	meshBuilder.Position3f( x1, y, 0.0f );
	meshBuilder.TexCoord2f( 0, 1.0f, 0.0f );
	meshBuilder.AdvanceVertex();

	meshBuilder.Position3f( x1, y1, 0.0f );
	meshBuilder.TexCoord2f( 0, 1.0f, fHeightUV );
	meshBuilder.AdvanceVertex();

	meshBuilder.Position3f( x, y1, 0.0f );
	meshBuilder.TexCoord2f( 0, 0.0f, fHeightUV );
	meshBuilder.AdvanceVertex();

	meshBuilder.End();
	pMesh->Draw();
}

static bool ShallWarnTx( KeyValues *kv, ITexture *tx )
{
	if ( !tx )
	{
		return false;
	}

 	if ( tx->GetFlags() & ( TEXTUREFLAGS_NOLOD | TEXTUREFLAGS_NOMIP | TEXTUREFLAGS_ONEBITALPHA	) )
 		return true;

	if ( stricmp( "DXT1", kv->GetString( KEYNAME_FORMAT ) )  && stricmp( "DXT5", kv->GetString( KEYNAME_FORMAT ) ) &&
		 stricmp( "ATI1N", kv->GetString( KEYNAME_FORMAT ) ) && stricmp( "ATI2N", kv->GetString( KEYNAME_FORMAT ) ) &&
		 stricmp( "DXT5_RUNTIME", kv->GetString( KEYNAME_FORMAT ) ) )
		return true;

	if ( kv->GetInt( KEYNAME_SIZE ) > g_warn_texkbytes )
		return true;

	if ( kv->GetInt( KEYNAME_WIDTH ) > g_warn_texdimensions )
		return true;

	if ( kv->GetInt( KEYNAME_HEIGHT ) > g_warn_texdimensions )
		return true;

	return false;
}

template<intp bufferSize>
static void FmtCommaNumber( char (&pchBuffer)[bufferSize], unsigned int uiNumber )
{
	pchBuffer[0] = '\0';
	for ( unsigned int uiDivisor = 1000u * 1000 * 1000; uiDivisor > 0; uiDivisor /= 1000u )
	{
		if ( uiNumber > uiDivisor )
		{
			unsigned int uiPrint = ( uiNumber / uiDivisor ) % 1000u;

			intp bufferLen = V_strlen(pchBuffer);

			V_snprintf( pchBuffer + bufferLen,
				bufferSize - bufferLen,
				( uiNumber / uiDivisor < 1000u ) ? "%u," : "%03u,", uiPrint );
		}
	}

	intp len = V_strlen( pchBuffer );
	if ( !len )
		V_sprintf_safe( pchBuffer, "0" );
	else if ( pchBuffer[ len - 1 ] == ',' )
		pchBuffer[ len - 1 ] = '\0';
}

namespace
{

	char s_chLastViewedTextureBuffer[ 0x200 ] = {0};

}; // end `anonymous` namespace

static bool CanAdjustTextureSize( char const *szTextureName, bool bMoveSizeUp )
{
	ITexture *pMatTexture = materials->FindTexture( szTextureName, "", false );
	if ( !pMatTexture )
		return false;

	// Determine the texture current size
	if ( !bMoveSizeUp )
	{
		return ( pMatTexture->GetActualWidth() > 4 || pMatTexture->GetActualHeight() > 4 );
	}
	else
	{
		return ( pMatTexture->GetActualWidth() < pMatTexture->GetMappingWidth() ||
			pMatTexture->GetActualHeight() < pMatTexture->GetMappingHeight() );
	}
}

static bool AdjustTextureSize( char const *szTextureName, bool bMoveSizeUp )
{
	ITexture *pMatTexture = materials->FindTexture( szTextureName, "", false );

	if ( !pMatTexture )
		return false;

	pMatTexture->ForceLODOverride( bMoveSizeUp ? +1 : -1 );
	return true;
}

CON_COMMAND_F( mat_texture_list_txlod, "Adjust LOD of the last viewed texture +1 to inc resolution, -1 to dec resolution", FCVAR_DONTRECORD )
{
	if ( args.ArgC() == 2 )
	{
		int iAdjustment = atoi( args.Arg( 1 ) );
		switch ( iAdjustment )
		{
			case 1:
			case -1:
				if ( !CanAdjustTextureSize( s_chLastViewedTextureBuffer, iAdjustment > 0 ) )
					Warning( "mat_texture_list_txlod cannot adjust lod for '%s'\n", s_chLastViewedTextureBuffer );
				else if ( !AdjustTextureSize( s_chLastViewedTextureBuffer, iAdjustment > 0 ) )
					Warning( "mat_texture_list_txlod failed adjusting lod for '%s'\n", s_chLastViewedTextureBuffer );
				else
					Msg( "mat_texture_list_txlod adjusted lod %c1 for '%s'\n", ( iAdjustment > 0 ) ? '+' : '-' , s_chLastViewedTextureBuffer );
				return;
			default:
				break;
		}
	}
	Warning( "Usage: 'mat_texture_list_txlod +1' to inc lod | 'mat_texture_list_txlod -1' to dec lod\n" );
}

static bool SaveTextureImage( char const *szTextureName )
{
	bool bRet;
	char fileName[ MAX_PATH ];
	char baseName[ MAX_PATH ];
	ITexture *pMatTexture = materials->FindTexture( szTextureName, "", false );

	if ( !pMatTexture )
	{
		Msg( "materials->FindTexture( '%s' ) failed.\n", szTextureName );
		return false;
	}

	V_FileBase( szTextureName, baseName );
	V_sprintf_safe( fileName, "//MOD/tex_%s.tga", baseName );

	bRet = pMatTexture->SaveToFile( fileName );

	Msg( "SaveTextureImage( '%s' ): %s\n", fileName, bRet ? "succeeded" : "failed" );
	return bRet;
}

namespace MatViewOverride
{


//
// View override parameters request
//
struct ViewParamsReq
{
	CUtlVector< UtlSymId_t > lstMaterials;
}
s_viewParamsReq;

static void RequestSelectNone( void )
{
	s_viewParamsReq.lstMaterials.RemoveAll();
}
static void RequestSelected( int nCount, UtlSymId_t const *pNameIds )
{
	s_viewParamsReq.lstMaterials.AddMultipleToTail( nCount, pNameIds );
}

//
// View override last parameters
//
struct ViewParamsLast
{
	ViewParamsLast() : flTime( 0.0 ), bHighlighted( false ), lstMaterials( DefLessFunc( UtlSymId_t ) ) {}

	double flTime;
	bool bHighlighted;

	struct TxInfo
	{
		ITexture *pTx;
		CUtlSymbol name;
	};
	
	struct VarMap : public CUtlMap< UtlSymId_t, TxInfo >
	{
		VarMap() : CUtlMap< UtlSymId_t, TxInfo >( DefLessFunc( UtlSymId_t ) ) {}
		VarMap( VarMap const &x ) { const_cast< VarMap & >( x ).Swap( *this ); } // Fast-swap data //-V2018
	};

	CUtlMap< UtlSymId_t, VarMap > lstMaterials;
}
s_viewParamsLast;

//
// DisplaySelectedTextures
//	Executed every frame to toggle the selected/unselected
//	textures for a list of materials.
//
static void DisplaySelectedTextures()
{
	// Nothing selected
	if ( !s_viewParamsLast.lstMaterials.Count() &&
		 !s_viewParamsReq.lstMaterials.Count() )
		 return;

	if ( !s_viewParamsLast.lstMaterials.Count() &&
		 s_viewParamsReq.lstMaterials.Count() )
	{
		// First time selection
		s_viewParamsLast.flTime = Plat_FloatTime();
		s_viewParamsLast.bHighlighted = false;
	}
	else
	{
		// Wait for the flash-time
		double fCurTime = Plat_FloatTime();
		if ( fCurTime >= s_viewParamsLast.flTime &&
			 fCurTime < s_viewParamsLast.flTime + 0.4 )
			 return;

		s_viewParamsLast.flTime = fCurTime;
		s_viewParamsLast.bHighlighted = !s_viewParamsLast.bHighlighted;
	}

	// Find the empty texture
	ITexture *txEmpty = materials->FindTexture( "debugempty", "", false );

	using MapIdx = unsigned short;

	// Now walk over all the materials in the req list and push them to the params
	for ( intp k = 0, kEnd = s_viewParamsReq.lstMaterials.Count(); k < kEnd; ++ k )
	{
		UtlSymId_t idMat = s_viewParamsReq.lstMaterials[ k ];
		MapIdx idx = s_viewParamsLast.lstMaterials.Find( idMat );
		if ( idx == s_viewParamsLast.lstMaterials.InvalidIndex() )
		{
			// Insert the new material
			idx = s_viewParamsLast.lstMaterials.Insert( idMat );
			ViewParamsLast::VarMap &vars = s_viewParamsLast.lstMaterials.Element( idx );

			// Locate the material
			char const *szMaterialName = CUtlSymbol( idMat ).String();
			IMaterial *pMat = materials->FindMaterial( szMaterialName, TEXTURE_GROUP_OTHER, false );
			if ( pMat )
			{
				int numParams = pMat->ShaderParamCount();
				IMaterialVar **arrVars = pMat->GetShaderParams();
				for ( int idxParam = 0; idxParam < numParams; ++ idxParam )
				{
					if ( !arrVars[ idxParam ]->IsTexture() )
						continue;

					ITexture *pTex = arrVars[ idxParam ]->GetTextureValue();
					if ( !pTex || pTex->IsError() )
						continue;

					ViewParamsLast::TxInfo txinfo;
					txinfo.name = CUtlSymbol( pTex->GetName() );
					txinfo.pTx = pTex;
					vars.Insert( CUtlSymbol( arrVars[ idxParam ]->GetName() ), txinfo );
				}
			}
		}
	}

	// Now walk over all the materials that we have to highlight or unhighlight
	for ( MapIdx idx = s_viewParamsLast.lstMaterials.FirstInorder();
		idx != s_viewParamsLast.lstMaterials.InvalidIndex();
		/* advance inside */ )
	{
		UtlSymId_t idMat = s_viewParamsLast.lstMaterials.Key( idx );
		ViewParamsLast::VarMap &vars = s_viewParamsLast.lstMaterials.Element( idx );

		bool bRemovedSelection = ( s_viewParamsReq.lstMaterials.Find( idMat ) < 0 );

		char const *szMaterialName = CUtlSymbol( idMat ).String();
		IMaterial *pMat = materials->FindMaterial( szMaterialName, TEXTURE_GROUP_OTHER, false );
		if ( pMat )
		{
			int numParams = pMat->ShaderParamCount();
			IMaterialVar **arrVars = pMat->GetShaderParams();
			for ( int idxParam = 0; idxParam < numParams; ++ idxParam )
			{
				char const *szVarName = arrVars[ idxParam ]->GetName();
				CUtlSymbol symVarName( szVarName );
				MapIdx idxVarsTxInfo = vars.Find( symVarName );
				if ( idxVarsTxInfo != vars.InvalidIndex() )
				{
					ViewParamsLast::TxInfo &ti = vars.Element( idxVarsTxInfo );

					ITexture *pTx = ( s_viewParamsLast.bHighlighted && !bRemovedSelection ) ? txEmpty : ti.pTx;
					Assert( ti.pTx && !ti.pTx->IsError() );

					arrVars[ idxParam ]->SetTextureValue( pTx );
				}
			}
		}

		// Index advance
		if ( bRemovedSelection )
		{
			MapIdx idxRemove = idx;
			idx = s_viewParamsLast.lstMaterials.NextInorder( idx );
			s_viewParamsLast.lstMaterials.RemoveAt( idxRemove );
		}
		else
		{
			idx = s_viewParamsLast.lstMaterials.NextInorder( idx );
		}
	}
}

}; // end namespace MatViewOverride


//////////////////////////////////////////////////////////////////////////
//
// Custom text entry with "Open" for vmt's
//
//////////////////////////////////////////////////////////////////////////

class CVmtTextEntry : public vgui::TextEntry
{
	DECLARE_CLASS_SIMPLE_OVERRIDE( CVmtTextEntry, vgui::TextEntry );

public:
	CVmtTextEntry( vgui::Panel *parent, char const *szName ) : BaseClass( parent, szName ) {}

public:
	MESSAGE_FUNC( OpenVmtSelected, "DoOpenVmtSelected" );

	void OpenEditMenu() override;
};

void CVmtTextEntry::OpenEditMenu()
{
	vgui::Menu *pEditMenu = BaseClass::GetEditMenu();

	int pos = pEditMenu->AddMenuItem( "Open VMT", new KeyValues("DoOpenVmtSelected"), this );
	pEditMenu->MoveMenuItem( pos, 0 );

	intp x0, x1;
	pEditMenu->SetItemEnabled( "Open VMT", GetSelectedRange(x0, x1) );

	BaseClass::OpenEditMenu();
}

void CVmtTextEntry::OpenVmtSelected()
{
	intp x0, x1;
	if ( !GetSelectedRange(x0, x1) )
		return;

	CUtlVector<char> buf;
	buf.SetCount( x1 - x0 + 1 );
	GetTextRange( buf.Base(), x0, x1 - x0 );
	
	for ( char *pchName = buf.Base(), *pchNext = nullptr; pchName; pchName = pchNext )
	{
		if ( ( pchNext = strchr( pchName, '\n' ) ) != nullptr )
			*( pchNext ++ ) = 0;

		char chResolveName[ 256 ] = {0}, chResolveNameArg[ 256 ] = {0};
		V_sprintf_safe( chResolveNameArg, "materials/%s.vmt", pchName );
		char const *szResolvedName = g_pFileSystem->RelativePathToFullPath_safe( chResolveNameArg, "game", chResolveName );

		if ( szResolvedName )
			vgui::system()->ShellExecuteEx( "open", szResolvedName, "" );
	}
}

#ifdef IS_WINDOWS_PC
static bool IsSpaceOrQuote( char val )
{
	return (V_isspace(val) || val == '\"');
}

static bool SetBufferValue( INOUT_Z_CAP(nTxtFileBufferSize) char *chTxtFileBuffer,
	size_t nTxtFileBufferSize,
	IN_Z char const *szLookupKey,
	IN_Z char const *szNewValue )
{
	bool bResult = false;

	size_t nTxtFileBufferLen = strlen( chTxtFileBuffer );
	size_t lenTmp = strlen( szNewValue );
	// dimhotepus: Cache invariant out of loop.
	size_t lenLookup = strlen( szLookupKey );

	for ( char *pch = chTxtFileBuffer;
		( nullptr != ( pch = strstr( pch, szLookupKey ) ) );
		++ pch )
	{
		char *val = pch + lenLookup;
		if ( !IsSpaceOrQuote( *val ) )
			continue;
		else
			++ val;

		// Skip over the whitespace and quotes
		while ( *val && IsSpaceOrQuote( *val ) )
			++ val;
		char *pValStart = val;

		// Okay, here comes the value
		while ( *val && IsSpaceOrQuote( *val ) )
			++ val;
		while ( *val && !IsSpaceOrQuote( *val ) )
			++ val;

		char *pValEnd = val; // Okay, here ends the value

		memmove( pValStart + lenTmp, pValEnd, chTxtFileBuffer + nTxtFileBufferLen + 1 - pValEnd );
		memcpy( pValStart, szNewValue, lenTmp );

		nTxtFileBufferLen += ( lenTmp - ( pValEnd - pValStart ) );
		bResult = true;
	}

	if ( !bResult )
	{
		char *pchAdd = chTxtFileBuffer + nTxtFileBufferLen;
		const intp bufferSize = nTxtFileBufferSize - strlen(pchAdd);
		// dimhotepus: strcpy + strlen -> V_strcat.
		V_strcat( pchAdd, "\n", bufferSize );
		V_strcat( pchAdd, szLookupKey, bufferSize );
		V_strcat( pchAdd, " ", bufferSize );
		V_strcat( pchAdd, szNewValue, bufferSize );
		V_strcat( pchAdd, "\n", bufferSize );
		bResult = true;
	}

	return bResult;
}

// Replaces the first occurrence of "szFindData" with "szNewData"
// Returns the remaining buffer past the replaced data or nullptr if
// no replacement occurred.
template<intp bufSize>
static char * BufferReplace( char (&buf)[bufSize], char const *szFindData, char const *szNewData )
{
	size_t len = strlen( buf ), lFind = strlen( szFindData ), lNew = strlen( szNewData );
	if ( char *pBegin = strstr( buf, szFindData ) )
	{
		memmove( pBegin + lNew, pBegin + lFind, buf + len - ( pBegin + lFind ) );
		memmove( pBegin, szNewData, lNew );
		return pBegin + lNew;
	}
	return nullptr;
}

class CP4Requirement
{
public:
	CP4Requirement();
	~CP4Requirement();

protected:
	bool m_bLoadedModule;
	CSysModule *m_pP4Module;
};

CP4Requirement::CP4Requirement() :
	m_bLoadedModule( false ),
	m_pP4Module( nullptr )
{
#ifdef STAGING_ONLY
	if ( p4 )
		return;

	// load the p4 lib
	m_pP4Module = Sys_LoadModule( "p4lib" );
	m_bLoadedModule = true;
		
	if ( m_pP4Module )
	{
		CreateInterfaceFn factory = Sys_GetFactory( m_pP4Module );
		if ( factory )
		{
			p4 = ( IP4 * )factory( P4_INTERFACE_VERSION, nullptr );

			if ( p4 )
			{
				extern CreateInterfaceFn g_AppSystemFactory;
				p4->Connect( g_AppSystemFactory );
				p4->Init();
			}
		}
	}
#endif // STAGING_ONLY

	if ( !p4 )
	{
		Warning( "Can't load p4lib" DLL_EXT_STRING ".\n" );
	}
}

CP4Requirement::~CP4Requirement()
{
  // dimhotepus: Exclude perforce
#ifdef STAGING_ONLY
	if ( m_bLoadedModule && m_pP4Module )
	{
		if ( p4 )
		{
			p4->Shutdown();
			p4->Disconnect();
		}

		Sys_UnloadModule( m_pP4Module );
		m_pP4Module = nullptr;
		p4 = nullptr;
	}
#endif
}
#endif // #ifdef IS_WINDOWS_PC

//////////////////////////////////////////////////////////////////////////
//
// Render textures edit panel
//
//////////////////////////////////////////////////////////////////////////

class CRenderTextureEditor : public vgui::Frame
{
	DECLARE_CLASS_SIMPLE_OVERRIDE( CRenderTextureEditor, vgui::Frame );

public:
	CRenderTextureEditor( vgui::Panel *parent, char const *szName );
	~CRenderTextureEditor();

public:
	void ApplySchemeSettings( vgui::IScheme *pScheme ) override;
	void PerformLayout() override;
	void OnCommand( const char *command ) override;
	virtual void SetFont( vgui::HFont hFont ) { m_hFont = hFont; Repaint(); }
	virtual vgui::HFont GetFont() { return m_hFont; }

public:
	void OnMousePressed( vgui::MouseCode code ) override;
	void OnMouseDoublePressed( vgui::MouseCode code ) override { OnMousePressed( code ); }
	void Activate() override;
	void Close() override;

public:
	void SetDispInfo( KeyValues *kv, intp iHint );
	void GetDispInfo( KeyValues *&kv, intp &iHint );

public:
	void Paint() override;

	enum
	{
		TILE_BORDER = 10,
		TILE_SIZE = 550,
		TILE_TEXTURE_SIZE = 256,
		TILE_TEXT = 70
	};

protected:
	vgui::HFont			m_hFont;
	CVmtTextEntry		*m_pMaterials;
	vgui::Button		*m_pExplore;
	vgui::Button		*m_pReload;
	vgui::Button		*m_pRebuild;
	vgui::Button		*m_pToggleNoMip;
	vgui::Button		*m_pCopyTxt;
#ifndef POSIX
	vgui::Button		*m_pCopyImg;
#endif
	vgui::Button		*m_pSaveImg;
	vgui::Button		*m_pSizeControls[2];
	vgui::Button		*m_pFlashBtn;
	KeyValues			*m_pInfo;
	CUtlBuffer			m_bufInfoText;
	CUtlVector< UtlSymId_t > m_lstMaterials;
	intp				m_iInfoHint;
};

CRenderTextureEditor::CRenderTextureEditor( vgui::Panel *parent, char const *szName ) :
	BaseClass( parent, szName ),
	m_hFont( vgui::INVALID_FONT ),
	m_pInfo( nullptr ),
	m_bufInfoText( (intp)0, 0, CUtlBuffer::TEXT_BUFFER ),
	m_iInfoHint( 0 )
{
	m_pMaterials = vgui::SETUP_PANEL( new CVmtTextEntry( this, "Materials" ) );
	m_pMaterials->SetMultiline( true );
	m_pMaterials->SetEditable( false );
	m_pMaterials->SetEnabled( false );
	m_pMaterials->SetVerticalScrollbar( true );
	m_pMaterials->SetVisible( true );

	m_pExplore = vgui::SETUP_PANEL( new vgui::Button( this, "Explore", "Open", this, "Explore" ) );
	m_pExplore->SetVisible( true );

	m_pReload = vgui::SETUP_PANEL( new vgui::Button( this, "Reload", "Reload", this, "Reload" ) );
	m_pReload->SetVisible( true );

	m_pRebuild = vgui::SETUP_PANEL( new vgui::Button( this, "RebuildVTF", "Rebuild VTF", this, "RebuildVTF" ) );
	m_pRebuild->SetVisible( true );

	m_pToggleNoMip = vgui::SETUP_PANEL( new vgui::Button( this, "ToggleNoMip", "ToggleNoMip", this, "ToggleNoMip" ) );
	m_pToggleNoMip->SetVisible( true );

	m_pCopyTxt = vgui::SETUP_PANEL( new vgui::Button( this, "CopyTxt", "Copy Text", this, "CopyTxt" ) );
	m_pCopyTxt->SetVisible( true );

#ifndef POSIX
	m_pCopyImg = vgui::SETUP_PANEL( new vgui::Button( this, "CopyImg", "Copy Image", this, "CopyImg" ) );
	m_pCopyImg->SetVisible( true );
#endif

	m_pSaveImg = vgui::SETUP_PANEL( new vgui::Button( this, "SaveImg", "Save Image", this, "SaveImg" ) );
	m_pSaveImg->SetVisible( true );

	m_pFlashBtn = vgui::SETUP_PANEL( new vgui::Button( this, "FlashBtn", "Flash in Game", this, "FlashBtn" ) );
	m_pFlashBtn->SetVisible( true );

	m_pSizeControls[0] = vgui::SETUP_PANEL( new vgui::Button( this, "--", "--", this, "size-" ) );
	m_pSizeControls[1] = vgui::SETUP_PANEL( new vgui::Button( this, "+", "+", this, "size+" ) );
}

CRenderTextureEditor::~CRenderTextureEditor()
{
	SetDispInfo( nullptr, 0 );
}

void CRenderTextureEditor::GetDispInfo( KeyValues *&kv, intp &iHint )
{
	iHint = m_iInfoHint;
	kv = m_pInfo;
}

void CRenderTextureEditor::SetDispInfo( KeyValues *kv, intp iHint )
{
	m_iInfoHint = iHint;

	if ( m_pInfo )
		m_pInfo->deleteThis();

	m_pInfo = kv ? kv->MakeCopy() : nullptr;


	CUtlStringMap< bool > arrMaterials, arrMaterialsFullNames;

	if ( kv )
	{
		char const *szTextureName = kv->GetString( KEYNAME_NAME );
		for ( MaterialHandle_t hm = materials->FirstMaterial();
			hm != materials->InvalidMaterial(); hm = materials->NextMaterial( hm ) )
		{
			IMaterial *pMat = materials->GetMaterial( hm );
			if ( !pMat )
				continue;

			int numParams = pMat->ShaderParamCount();
			IMaterialVar **arrVars = pMat->GetShaderParams();
			for ( int idxParam = 0; idxParam < numParams; ++ idxParam )
			{
				if ( !arrVars[ idxParam ]->IsTexture() )
					continue;

				ITexture *pTex = arrVars[ idxParam ]->GetTextureValue();
				if ( !pTex || pTex->IsError() )
					continue;

				if ( V_strieq( pTex->GetName(), szTextureName ) )
				{
					bool bRealMaterial = true;

					if ( StringHasPrefix( pMat->GetName(), "debug/debugtexture" ) )
						bRealMaterial = false;

					if ( StringHasPrefix( pMat->GetName(), "maps/" ) )
					{
						// Format:   maps/mapname/[matname]_x_y_z
						bRealMaterial = false;

						char chName[ MAX_PATH ];
						Q_strncpy( chName, pMat->GetName() + 5, sizeof( chName ) - 1 );
						
						if ( char *szMatName = strchr( chName, '/' ) )
						{
							++ szMatName;
							for ( int k = 0; k < 3; ++ k )
							{
								if ( char *rUnderscore = strrchr( szMatName, '_' ) )
									*rUnderscore = 0;
							}

							// dimhotepus: chName holds up to MAX_PATH - 1 characters of the material name, appending the
							// suffix with sprintf overflowed it for long names. Append within the buffer.
							V_strncat( szMatName, " (cubemap)", sizeof( chName ) - ( szMatName - chName ) );
							arrMaterials[ szMatName ] = true;
						}
						arrMaterialsFullNames[ pMat->GetName() ] = true;
					}

					if ( bRealMaterial )
					{
						arrMaterials[ pMat->GetName() ] = true;
						arrMaterialsFullNames[ pMat->GetName() ] = true;
					}

					break;
				}
			}
		}
	}

	// Now that we have a list of materials make a printable version
	CUtlBuffer bufText( (intp)0, 0, CUtlBuffer::TEXT_BUFFER );

	if ( !arrMaterials.GetNumStrings() )
	{
		bufText.Printf( "-- no materials --" );
	}
	else
	{
		unsigned short c = arrMaterials.GetNumStrings();
		bufText.Printf( "  %hu material%s:", c, ( c%10 == 1 && c != 11 ) ? "" : "s" );
	}

	for ( unsigned short k = 0; k < arrMaterials.GetNumStrings(); ++ k )
	{
		bufText.Printf( "\n%s", arrMaterials.String( k ) );
	}

	m_pSaveImg->SetVisible( false );

	// Set text except for the cases when m_pInfo and no materials found
	if ( !( m_pInfo && !arrMaterials.GetNumStrings() ) )
	{
		if ( kv )
		{
			int iTxWidth = kv->GetInt( KEYNAME_WIDTH );
			int iTxHeight = kv->GetInt( KEYNAME_HEIGHT );
			char const *szTxFormat = kv->GetString( KEYNAME_FORMAT );

			bufText.Printf( "\n%dx%d Format:%s", iTxWidth, iTxHeight, szTxFormat );

			// We support saving the 8888 formats right now: "RGBA8888", "ABGR8888", "ARGB8888", "BGRA8888", "BGRX8888"
			if( Q_strstr( szTxFormat, "8888" ) )
			{
				m_pSaveImg->SetVisible( true );
			}
		}

		m_pMaterials->SetText( bufText.Base<const char>() );

		m_lstMaterials.RemoveAll();
		m_lstMaterials.EnsureCapacity( arrMaterialsFullNames.GetNumStrings() );
		for ( unsigned short k = 0; k < arrMaterialsFullNames.GetNumStrings(); ++ k )
		{
			m_lstMaterials.AddToTail( CUtlSymbol( arrMaterialsFullNames.String( k ) ) );
		}
	}

	m_bufInfoText.Clear();

	InvalidateLayout();
}

void CRenderTextureEditor::Close()
{
	BaseClass::Close();

	SetDispInfo( nullptr, 0 );
}

void CRenderTextureEditor::Activate()
{
	BaseClass::Activate();
}

void CRenderTextureEditor::PerformLayout()
{
	BaseClass::PerformLayout();

	int iRenderedHeight = 4 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_TEXT + TILE_SIZE );

	SetSize( 4 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_SIZE ),
		iRenderedHeight + QuickPropScale( 90 + TILE_BORDER ) );
	
	m_pMaterials->SetPos( QuickPropScale( TILE_BORDER ), iRenderedHeight + QuickPropScale( 2 ) );
	m_pMaterials->SetSize( 2 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_SIZE ), QuickPropScale( 90 ) );

	m_pExplore->SetPos( 2 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_SIZE - 50 ), 2 * QuickPropScale( TILE_BORDER ) );
	m_pExplore->SetWide( QuickPropScale( 50 ) );

	m_pReload->SetPos( 2 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_SIZE - 50 - 65 ), 2 * QuickPropScale( TILE_BORDER ) );
	m_pReload->SetWide( QuickPropScale( 60 ) );
	m_pReload->SetVisible( m_lstMaterials.Count() > 0 );

	m_pRebuild->SetPos( 2 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_SIZE - 50 - 65 - 95 ), 2 * QuickPropScale( TILE_BORDER ) );
	m_pRebuild->SetWide( QuickPropScale( 90 ) );
	m_pRebuild->SetVisible( m_lstMaterials.Count() > 0 );

	m_pToggleNoMip->SetPos( 2 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_SIZE - 50 - 95 ), 2 * QuickPropScale( TILE_BORDER ) + m_pReload->GetTall() + QuickPropScale( 1 ) );
	m_pToggleNoMip->SetWide( QuickPropScale( 90 ) );
	m_pToggleNoMip->SetVisible( m_lstMaterials.Count() > 0 );

	m_pExplore->SetVisible( false );
	m_pSizeControls[0]->SetVisible( false );
	m_pSizeControls[1]->SetVisible( false );

	if ( m_pInfo )
	{
		char chResolveName[ 256 ] = {0}, chResolveNameArg[ 256 ] = {0};
		V_sprintf_safe( chResolveNameArg, "materials/%s.vtf", m_pInfo->GetString( KEYNAME_NAME ) );
		char const *szResolvedName = g_pFileSystem->RelativePathToFullPath_safe( chResolveNameArg, "game", chResolveName );
		if ( szResolvedName )
		{
			m_pExplore->SetVisible( true );
		}

		if ( !m_pInfo->GetInt( "SpecialTx" ) )
		{
			m_pSizeControls[0]->SetVisible( true );
			m_pSizeControls[1]->SetVisible( true );

			m_pSizeControls[0]->SetEnabled( CanAdjustTextureSize( m_pInfo->GetString( KEYNAME_NAME ), false ) );
			m_pSizeControls[1]->SetEnabled( CanAdjustTextureSize( m_pInfo->GetString( KEYNAME_NAME ), true ) );

			int posX, posY;
			m_pExplore->GetPos( posX, posY );
			m_pSizeControls[0]->SetPos( posX, posY + m_pExplore->GetTall() + QuickPropScale( 1 ) );
			m_pSizeControls[0]->SetWide( m_pExplore->GetWide() / 2 );
			m_pSizeControls[1]->SetPos( posX + m_pSizeControls[0]->GetWide() + QuickPropScale( 1 ), posY + m_pExplore->GetTall() + QuickPropScale( 1 ) );
			m_pSizeControls[1]->SetWide( m_pExplore->GetWide() - ( m_pSizeControls[0]->GetWide() + QuickPropScale( 1 ) ) );
		}
	}

	{
		int posX, posY;
		m_pExplore->GetPos( posX, posY );
		posY += m_pExplore->GetTall() * 2 + QuickPropScale( 2 );
		posX += m_pExplore->GetWide();

		posX -= QuickPropScale( 80 );
		m_pSaveImg->SetPos( posX, posY );
		m_pSaveImg->SetWide( QuickPropScale( 80 ) );

#ifndef POSIX
		posX -= QuickPropScale( 80 + 5 );
		m_pCopyImg->SetPos( posX, posY );
		m_pCopyImg->SetWide( QuickPropScale( 80 ) );
#endif

		posX -= QuickPropScale( 80 + 5 );
		m_pCopyTxt->SetPos( posX, posY );
		m_pCopyTxt->SetWide( QuickPropScale( 80 ) );

		posX -= QuickPropScale( 95 + 5 );
		m_pFlashBtn->SetPos( posX, posY );
		m_pFlashBtn->SetWide( QuickPropScale( 95 ) );
	}
}

#ifdef IS_WINDOWS_PC
template<intp nBufSize>
bool GetTextureContentPath( const char *pszVTF, OUT_Z_ARRAY char (&szTextureContentPath)[nBufSize] )
{
	char vhRelVTF[MAX_PATH];
	V_sprintf_safe( vhRelVTF, "materials/%s.vtf", pszVTF );

	ConVarRef mat_texture_list_content_path( "mat_texture_list_content_path" );
	if ( !mat_texture_list_content_path.GetString()[0] )
	{
		const char *path = g_pFileSystem->RelativePathToFullPath_safe( vhRelVTF, "game", szTextureContentPath );

		if ( !path )
		{
			Warning( " texture '%s' is not loaded from file system.\n", pszVTF );
			return false;
		}
		if ( !BufferReplace( szTextureContentPath, "\\game\\", "\\content\\" ) ||
			!BufferReplace( szTextureContentPath, "\\materials\\", "\\materialsrc\\" ) )
		{
			Warning( " texture '%s' cannot be mapped to content directory.\n", pszVTF );
			return false;
		}
	}
	else
	{
		V_strcpy_safe( szTextureContentPath, mat_texture_list_content_path.GetString() );
		V_strcat_safe( szTextureContentPath, "/" );
		V_strcat_safe( szTextureContentPath, pszVTF );
		V_strcat_safe( szTextureContentPath, ".vtf" );
	}

	return true;
}
#endif // #ifdef IS_WINDOWS_PC

void CRenderTextureEditor::OnCommand( const char *command )
{
	BaseClass::OnCommand( command );

	if ( V_strieq( command, "Explore" ) && m_pInfo )
	{
		char chResolveName[ 256 ] = {0}, chResolveNameArg[ 256 ] = {0};
		V_sprintf_safe( chResolveNameArg, "materials/%s.vtf", m_pInfo->GetString( KEYNAME_NAME ) );
		char const *szResolvedName = g_pFileSystem->RelativePathToFullPath_safe( chResolveNameArg, "game", chResolveName );

		char params[256];
		V_sprintf_safe( params, "/E,/SELECT,%s", szResolvedName );
		vgui::system()->ShellExecuteEx( "open", "explorer.exe", params );
	}

	if ( V_strieq( command, "Reload" ) && m_lstMaterials.Count() )
	{
		CUtlBuffer bufCommand( (intp)0, 0, CUtlBuffer::TEXT_BUFFER );
		int idxMaterial = 0;

		//
		// Issue the console command several times in case we overflow the
		// console command buffer size.
		//
		Cbuf_Execute();
		for ( ; idxMaterial < m_lstMaterials.Count(); )
		{
			int iOldIdx = idxMaterial;
			bufCommand.Printf( "mat_reloadmaterial \"" );

			for ( ; idxMaterial < m_lstMaterials.Count(); ++ idxMaterial )
			{
				int iOldSize = bufCommand.TellPut();
				int const iSizeLimit = CCommand::MaxCommandLength() - 3;

				char const *szString = CUtlSymbol( m_lstMaterials[idxMaterial] ).String();
				bufCommand.Printf( "%s%s", ( idxMaterial > iOldIdx ) ? "*" : "", szString );

				if ( bufCommand.TellPut() > iSizeLimit &&
					 idxMaterial > iOldIdx )
				{
					bufCommand.SeekPut( CUtlBuffer::SEEK_HEAD, iOldSize );
					break;
				}
			}

			bufCommand.Printf( "\"\n" );
			bufCommand.PutChar( 0 );

			Cbuf_AddText( bufCommand.Base<const char>() );
			bufCommand.Clear();
			Cbuf_Execute();
		}
	}

	if ( V_strieq( command, "CopyTxt" ) )
	{
		char const *szName = ( char const * ) m_bufInfoText.Base();
		if ( !m_bufInfoText.TellPut() || !szName )
			szName = "";
		vgui::system()->SetClipboardText( szName, strlen( szName ) + 1 );
	}

	if ( V_strieq( command, "CopyImg" ) )
	{
		int x = 0, y = 0;
		this->LocalToScreen( x, y );

		void *pMainWnd = game->GetMainWindow();
		vgui::system()->SetClipboardImage( pMainWnd, x, y, x + GetWide(), y + GetTall() );
	}

	if ( V_strieq( command, "SaveImg" ) && m_pInfo )
	{
		SaveTextureImage( m_pInfo->GetString( KEYNAME_NAME ) );
	}

	if ( V_strieq( command, "FlashBtn" ) )
	{
		MatViewOverride::RequestSelectNone();
		MatViewOverride::RequestSelected( m_lstMaterials.Count(), m_lstMaterials.Base() );
		mat_texture_list_off_f();
	}

	if ( ( V_strieq( command, "size-" ) || V_strieq( command, "size+" ) ) && m_pInfo )
	{
		bool bSizeUp = ( command[4] == '+' );
		bool bResult = AdjustTextureSize( m_pInfo->GetString( KEYNAME_NAME ), bSizeUp );
		if ( bResult )
		{
			CAutoPushPop<bool> auto_g_bRecursiveRequestToShowTextureList( g_bRecursiveRequestToShowTextureList, true );
			mat_texture_list_on_f();
		}

		InvalidateLayout();
	}

	if ( V_strieq( command, "ToggleNoMip" ) && m_pInfo )
	{
#ifdef IS_WINDOWS_PC
		CP4Requirement p4req;
		if ( !p4 )
			g_p4factory->SetDummyMode( true );

		char const *szTextureFile = m_pInfo->GetString( KEYNAME_NAME );
		char const *szTextureGroup = m_pInfo->GetString( KEYNAME_TEXTURE_GROUP );

		ITexture *pMatTexture = nullptr;
		if ( *szTextureFile )
			pMatTexture = materials->FindTexture( szTextureFile, szTextureGroup, false );
		if ( !pMatTexture )
			pMatTexture = materials->FindTexture( "debugempty", "", false );

		bool bNewNoMip = !(pMatTexture->GetFlags() & TEXTUREFLAGS_NOMIP);

		char szFileName[MAX_PATH];
		if ( !GetTextureContentPath( szTextureFile, szFileName ) )
			return;

		// Figure out what kind of source content is there:
		// 1. look for TGA - if found, get the txt file (if txt file missing, create one)
		// 2. otherwise look for PSD - affecting psdinfo
		// 3. else error
		char *pExtPut = szFileName + strlen( szFileName ) - (ssize( ".vtf" ) - 1); // compensating the TEXTURE_FNAME_EXTENSION(.vtf) extension

		// 1.tga
		V_strcpy( pExtPut, ".tga" );
		if ( g_pFullFileSystem->FileExists( szFileName ) )
		{
			// Have tga - pump in the txt file
			V_strcpy( pExtPut, ".txt" );

			CUtlBuffer bufTxtFileBuffer( (intp)0, 0, CUtlBuffer::TEXT_BUFFER );
			g_pFullFileSystem->ReadFile( szFileName, 0, bufTxtFileBuffer );
			for ( int k = 0; k < 1024; ++ k ) bufTxtFileBuffer.PutChar( 0 );

			// Now fix maxwidth/maxheight settings
			SetBufferValue( bufTxtFileBuffer.Base<char>(), bufTxtFileBuffer.Size(), "nomip", bNewNoMip ? "1" : "0" );
			bufTxtFileBuffer.SeekPut( CUtlBuffer::SEEK_HEAD, strlen( bufTxtFileBuffer.Base<const char>() ) );

			// Check out or add the file
			g_p4factory->SetOpenFileChangeList( "Texture LOD Autocheckout" );
			CP4AutoEditFile autop4_edit( szFileName );

			// Save the file contents
			if ( g_pFullFileSystem->WriteFile( szFileName, 0, bufTxtFileBuffer ) )
			{
				Msg(" '%s' : saved.\n", szFileName );
				CP4AutoAddFile autop4_add( szFileName );
			}
			else
			{
				Warning( " '%s' : failed to save - toggle \"nomip\" manually.\n",
					szFileName );
			}
		}
		else
		{
			// 2.psd
			V_strcpy( pExtPut, ".psd" );
			if ( g_pFullFileSystem->FileExists( szFileName ) )
			{
				char chCommand[MAX_PATH];
				char szTxtFileName[MAX_PATH] = {0};
				GetModSubdirectory( "tmp_lod_psdinfo.txt", szTxtFileName );
				V_sprintf_safe( chCommand, "/C psdinfo \"%s\" > \"%s\"", szFileName, szTxtFileName);
				vgui::system()->ShellExecuteEx( "open", "cmd.exe", chCommand );
				Sys_Sleep( 200 );

				CUtlBuffer bufTxtFileBuffer( (intp)0, 0, CUtlBuffer::TEXT_BUFFER );
				g_pFullFileSystem->ReadFile( szTxtFileName, 0, bufTxtFileBuffer );
				for ( int k = 0; k < 1024; ++ k ) bufTxtFileBuffer.PutChar( 0 );

				// Now fix maxwidth/maxheight settings
				SetBufferValue( bufTxtFileBuffer.Base<char>(), bufTxtFileBuffer.Size(), "nomip", bNewNoMip ? "1" : "0" );
				bufTxtFileBuffer.SeekPut( CUtlBuffer::SEEK_HEAD, strlen( bufTxtFileBuffer.Base<const char>() ) );

				// Check out or add the file
				// Save the file contents
				if ( g_pFullFileSystem->WriteFile( szTxtFileName, 0, bufTxtFileBuffer ) )
				{
					g_p4factory->SetOpenFileChangeList( "Texture LOD Autocheckout" );
					CP4AutoEditFile autop4_edit( szFileName );

					V_sprintf_safe( chCommand, "/C psdinfo -write \"%s\" < \"%s\"", szFileName, szTxtFileName );
					Sys_Sleep( 200 );
					vgui::system()->ShellExecuteEx( "open", "cmd.exe", chCommand );
					Sys_Sleep( 200 );

					Msg(" '%s' : saved.\n", szFileName );
					CP4AutoAddFile autop4_add( szFileName );
				}
				else
				{
					Warning( " '%s' : failed to save - toggle \"nomip\" manually.\n",
						szFileName );
				}
			}
			else
			{
				// 3. - error
				V_strcpy( pExtPut, "" );
				Warning( " '%s' : doesn't specify a valid TGA or PSD file!\n", szFileName );
				return;
			}
		}

		// Now reload the texture
		OnCommand( "RebuildVTF" );
#endif // #ifdef IS_WINDOWS_PC
	}
	
	if ( V_strieq( command, "RebuildVTF" ) && m_pInfo )
	{
#ifdef IS_WINDOWS_PC
		CP4Requirement p4req;
		if ( !p4 )
			g_p4factory->SetDummyMode( true );

		CSysModule *pModule;
		IVTex *pIVTex = VTex_Load( &pModule );
		if ( !pIVTex )
			return;

		char const *szTextureFile = m_pInfo->GetString( KEYNAME_NAME );

		char szContentFilename[MAX_PATH];
		if ( !GetTextureContentPath( szTextureFile, szContentFilename ) )
			return;

		char pGameDir[MAX_OSPATH];
		COM_GetGameDir( pGameDir );

		// Check out the VTF
		char szVTFFilename[MAX_PATH];
		V_sprintf_safe( szVTFFilename, "%s/materials/%s.vtf", pGameDir, szTextureFile );
		g_p4factory->SetOpenFileChangeList( "Texture LOD Autocheckout" );
		CP4AutoEditFile autop4_edit( szVTFFilename );

		// Get the directory for the outdir
		StripDirName( szVTFFilename );

		// Now we've modified the source, rebuild the texture
		char *argv[64];
		int iArg = 0;
		argv[iArg++] = (char*)"";
		argv[iArg++] = (char*)"-quiet";
		argv[iArg++] = (char*)"-UseStandardError";	// These are only here for the -currently released- version of vtex.dll.
		argv[iArg++] = (char*)"-WarningsAsErrors";
		argv[iArg++] = (char*)"-outdir";
		argv[iArg++] = szVTFFilename;
		argv[iArg++] = szContentFilename;

		{
			// dimhotepus: This can take a while, put up a waiting cursor.
			const vgui::ScopedPanelWaitCursor scopedWaitCursor{this};

			pIVTex->VTex( CubemapsFSFactory, pGameDir, iArg, argv );
		}

		VTex_Unload( pModule );

		Sys_Sleep( 200 );

		// Now reload the texture
		OnCommand( "Reload" );
#endif // #ifdef IS_WINDOWS_PC
	}
}

void CRenderTextureEditor::ApplySchemeSettings( vgui::IScheme *pScheme )
{
	BaseClass::ApplySchemeSettings( pScheme );

	SetFont( pScheme->GetFont( "Default", IsProportional() ) );
}

void CRenderTextureEditor::OnMousePressed( vgui::MouseCode code )
{
	Close();
}

void CRenderTextureEditor::Paint()
{
	CAutoMatSysDebugMode auto_matsysdebugmode;

	DisableFadeEffect();
	SetBgColor( Color( 10, 50, 10, 255 ) );

	BaseClass::Paint();

	KeyValues *kv = m_pInfo;
	if ( !kv )
		return;

	char const *szTextureFile = kv->GetString( KEYNAME_NAME );
	V_strcpy_safe( s_chLastViewedTextureBuffer, szTextureFile );
	char const *szTextureGroup = kv->GetString( KEYNAME_TEXTURE_GROUP );

	ITexture *pMatTexture = nullptr;
	if ( *szTextureFile )
		pMatTexture = materials->FindTexture( szTextureFile, szTextureGroup, false );
	if ( !pMatTexture )
		pMatTexture = materials->FindTexture( "debugempty", "", false );

	// Determine the texture size
	int iTxWidth = kv->GetInt( KEYNAME_WIDTH );
	int iTxHeight = kv->GetInt( KEYNAME_HEIGHT );
	int iTxSize = kv->GetInt( KEYNAME_SIZE );
	char const *szTxFormat = kv->GetString( KEYNAME_FORMAT );

	int x, y;
	x = y = QuickPropScale( TILE_BORDER );

	// Dimensions to draw
	int iDrawWidth = iTxWidth;
	int iDrawHeight = iTxHeight;

	if ( pMatTexture && pMatTexture->IsCubeMap() )
	{
		// dimhotepus: Clamp to screen.
		iDrawWidth = MIN(videomode->GetModeStereoWidth(), static_cast<int>(XRES( 1024 )));
		iDrawHeight = MIN(videomode->GetModeStereoHeight(), static_cast<int>(YRES( 1024 )));
	}

	if ( iDrawHeight >= iDrawWidth )
	{
		if ( iDrawHeight > QuickPropScale( TILE_TEXTURE_SIZE ) )
		{
			iDrawWidth = iDrawWidth * ( (float)QuickPropScale( TILE_TEXTURE_SIZE ) / iDrawHeight );
			iDrawHeight = QuickPropScale( TILE_TEXTURE_SIZE );
		}

		if ( iDrawHeight < QuickPropScale( 64 ) )
		{
			iDrawWidth = iDrawWidth * ( (float)QuickPropScale( 64 ) / iDrawHeight );
			iDrawHeight = QuickPropScale( 64 );
		}
	}
	else
	{
		if ( iDrawWidth > QuickPropScale( TILE_TEXTURE_SIZE ) )
		{
			iDrawHeight = iDrawHeight * ( (float)QuickPropScale( TILE_TEXTURE_SIZE ) / iDrawWidth );
			iDrawWidth = QuickPropScale( TILE_TEXTURE_SIZE );
		}

		if ( iDrawWidth < QuickPropScale( 64 ) )
		{
			iDrawHeight = iDrawHeight * ( (float)QuickPropScale( 64 ) / iDrawWidth );
			iDrawWidth = QuickPropScale( 64 );
		}
	}

	iDrawHeight = iDrawHeight / ( (float)QuickPropScale( TILE_TEXTURE_SIZE ) / QuickPropScale( TILE_SIZE ) );
	iDrawWidth = iDrawWidth / ( (float)QuickPropScale( TILE_TEXTURE_SIZE ) / QuickPropScale( TILE_SIZE ) );

	iDrawHeight = max( iDrawHeight, QuickPropScale( 4 ) );
	iDrawWidth = max( iDrawWidth, QuickPropScale( 4 ) );

	//
	// Draw frame
	//
	{
		int tileWidth = 2 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_SIZE );
		int tileHeight = 3 * QuickPropScale( TILE_BORDER ) + QuickPropScale( TILE_SIZE + TILE_TEXT );

		g_pMatSystemSurface->DrawSetColor( 255, 255, 255, 255 );
		g_pMatSystemSurface->DrawOutlinedRect( x + QuickPropScale( 1 ), y + QuickPropScale( 1 ),
			x + tileWidth - QuickPropScale( 2 ) , y + tileHeight - QuickPropScale( 2 ) );
	}

	//
	// Draw all
	//

	x += QuickPropScale( TILE_BORDER );
	y += QuickPropScale( TILE_BORDER );

	char chResolveName[ 256 ] = {0}, chResolveNameArg[ 256 ] = {0};
	V_sprintf_safe( chResolveNameArg, "materials/%s.vtf", szTextureFile );
	char const *szResolvedName = g_pFileSystem->RelativePathToFullPath_safe( chResolveNameArg, "game", chResolveName );

	char const *szPrintFilePrefix = szResolvedName ? "" : "[?]/";
	char const *szPrintFileName = szResolvedName ? szResolvedName : szTextureFile;

	char chSizeBuf[20] = { 0 };
	if ( iTxSize >= 0 )
		// dimhotepus: KB -> KiB.
		FmtCommaNumber( chSizeBuf, iTxSize * 1000 / 1024 );
	else
		chSizeBuf[0] = '-';

	g_pMatSystemSurface->DrawColoredTextRect( GetFont(), x, y, QuickPropScale( TILE_SIZE ), QuickPropScale( TILE_TEXT / 2 ),
		255, 255, 255, 255,
		"%s%s\n"
		"%s KiB    %dx%d    %s",
		szPrintFilePrefix, szPrintFileName,
		chSizeBuf,
		iTxWidth, iTxHeight,
		szTxFormat
		);
	
	if ( !m_bufInfoText.TellPut() )
	{
		m_bufInfoText.Printf(
			"%s%s\r\n"
			"%s KiB    %dx%d    %s",
			szPrintFilePrefix, szPrintFileName,
			chSizeBuf,
			iTxWidth, iTxHeight,
			szTxFormat );
	}

	if ( !kv->GetInt( "SpecialTx" ) )
	{
		char chLine1[256] = {0};
		char chLine2[256] = {0};

		//
		// Line 1
		//
		if ( iTxSize > g_warn_texkbytes )
			V_sprintfcat_safe( chLine1, "  Size(%s KiB)", chSizeBuf );
		if ( ( iTxWidth > g_warn_texdimensions ) ||	( iTxHeight > g_warn_texdimensions ) )
			V_sprintfcat_safe( chLine1, "  Dimensions(%dx%d)", iTxWidth, iTxHeight );
		if ( stricmp( szTxFormat, "DXT1" ) && stricmp( szTxFormat, "DXT5" ) )
			V_sprintfcat_safe( chLine1, "  Format(%s)", szTxFormat );
		if ( pMatTexture && ( pMatTexture->GetFlags() & TEXTUREFLAGS_NOLOD ) )
			V_sprintfcat_safe( chLine1, "  NoLod" );
		if ( pMatTexture && ( pMatTexture->GetFlags() & TEXTUREFLAGS_NOMIP ) )
			V_sprintfcat_safe( chLine1, "  NoMip" );
		if ( pMatTexture && ( pMatTexture->GetFlags() & TEXTUREFLAGS_ONEBITALPHA ) )
			V_sprintfcat_safe( chLine1, "  OneBitAlpha" );

		//
		// Line 2
		//
		// Always show stats for higher/lower mips
		{
			int wmap = pMatTexture->GetMappingWidth(), hmap = pMatTexture->GetMappingHeight(), dmap = pMatTexture->GetMappingDepth();
			int wact = pMatTexture->GetActualWidth(), hact = pMatTexture->GetActualHeight(), dact = pMatTexture->GetActualDepth();
			ImageFormat fmt = pMatTexture->GetImageFormat();

			if ( wact > 4 || hact > 4 )
			{
				char chbuf[50];
				intp mem = ImageLoader::GetMemRequired( max( min( wact, 4 ), wact / 2 ), max( min( hact, 4 ), hact / 2 ), max( 1, dact / 2 ), fmt, true );
				mem = ( mem + 511 ) / 1024;
				FmtCommaNumber( chbuf, mem );
				
				V_sprintfcat_safe( chLine2, "  %s KiB @ lower mip", chbuf );
			}

			if ( wmap > wact || hmap > hact || dmap > dact )
			{
				char chbuf[ 50 ];
				intp mem = ImageLoader::GetMemRequired( min( wmap, wact * 2 ), min( hmap, hact * 2 ), min( dmap, dact * 2 ), fmt, true );
				mem = ( mem + 511 ) / 1024;
				FmtCommaNumber( chbuf, mem );

				V_sprintfcat_safe( chLine2, "      %s KiB @ higher mip", chbuf );
			}
		}

		if ( !Q_isempty( chLine1 ) )
		{
			g_pMatSystemSurface->DrawSetColor( 200, 0, 0, 255 );
			g_pMatSystemSurface->DrawFilledRect( x - QuickPropScale( TILE_BORDER/2 ),
				y + QuickPropScale( TILE_TEXT/2 ),
				x + QuickPropScale( TILE_BORDER/2 + TILE_SIZE/2 ),
				y + QuickPropScale( TILE_TEXT/2 + TILE_TEXT/4 ) );
			g_pMatSystemSurface->DrawColoredTextRect( GetFont(),
				x,
				QuickPropScale( y + TILE_TEXT/2 ),
				QuickPropScale( TILE_SIZE ),
				QuickPropScale( TILE_TEXT/4 ),
				255, 255, 255, 255,
				"%s", chLine1 );
		}
		if ( !Q_isempty( chLine2 ) )
		{
			// g_pMatSystemSurface->DrawSetColor( 200, 0, 0, 255 );
			// g_pMatSystemSurface->DrawFilledRect( x - TILE_BORDER/2, y + TILE_TEXT/2 + TILE_TEXT/4, x + TILE_BORDER/2 + TILE_SIZE, y + TILE_TEXT );
			g_pMatSystemSurface->DrawColoredTextRect( GetFont(),
				x,
				y + QuickPropScale( TILE_TEXT/2 + TILE_TEXT/4 ),
				QuickPropScale( TILE_SIZE ),
				QuickPropScale( TILE_TEXT/4 ),
				255, 255, 255, 255,
				"%s", chLine2 );
		}
	}

	y += QuickPropScale( TILE_TEXT + TILE_BORDER );

	// Images placement
	bool bHasAlpha = !V_strieq( szTxFormat, "DXT1" );

	int extTxWidth = QuickPropScale( TILE_SIZE );
	int extTxHeight = QuickPropScale( TILE_SIZE );

	int orgTxX = 0, orgTxXA = 0;
	int orgTxY = 0, orgTxYA = 0;

	if ( bHasAlpha )
	{
		if ( iTxWidth >= iTxHeight * 2 )
		{
			extTxHeight /= 2;
			orgTxYA = extTxHeight + QuickPropScale( TILE_BORDER/2 );
			extTxHeight -= QuickPropScale( 1 );
		}
		else if ( iTxHeight >= iTxWidth * 2 )
		{
			extTxWidth /= 2;
			orgTxXA = extTxWidth + QuickPropScale( TILE_BORDER/2 );
			extTxWidth -= QuickPropScale( 3 );
		}
		else
		{
			extTxHeight /= 2;
			orgTxYA = extTxHeight + QuickPropScale( TILE_BORDER/2 );
			orgTxX = extTxWidth / 4;
			extTxWidth /= 2;

			if ( iDrawWidth > extTxWidth )
			{
				iDrawWidth /= 2;
				iDrawHeight /= 2;
			}
			extTxWidth -= QuickPropScale( 1 );
			extTxHeight -= QuickPropScale( 1 );
		}
	}

	enum { IMG_FRAME_OFF = 2 };
	if ( IMaterial *pMaterial = UseDebugMaterial( "debug/debugtexturecolor", pMatTexture, &auto_matsysdebugmode ) )
	{
		g_pMatSystemSurface->DrawSetColor( 255, 255, 255, 255 );
		g_pMatSystemSurface->DrawOutlinedRect( x + orgTxX + ( extTxWidth - iDrawWidth ) / 2 - QuickPropScale( IMG_FRAME_OFF ),
			y + orgTxY + ( extTxHeight - iDrawHeight ) / 2 - QuickPropScale( IMG_FRAME_OFF ),
			x + orgTxX + ( extTxWidth + iDrawWidth ) / 2 + QuickPropScale( IMG_FRAME_OFF ),
			y + orgTxY + ( extTxHeight + iDrawHeight ) / 2 + QuickPropScale( IMG_FRAME_OFF ) );
		RenderTexturedRect( this, pMaterial,
			x + orgTxX + ( extTxWidth - iDrawWidth ) / 2, y + orgTxY + ( extTxHeight - iDrawHeight ) / 2,
			x + orgTxX + ( extTxWidth + iDrawWidth ) / 2, y + orgTxY + ( extTxHeight + iDrawHeight ) / 2 );

		if ( bHasAlpha )
		{
			orgTxX += orgTxXA;
			orgTxY += orgTxYA;
			if ( IMaterial *pMaterialDebug = UseDebugMaterial( "debug/debugtexturealpha", pMatTexture, &auto_matsysdebugmode ) )
			{
				g_pMatSystemSurface->DrawOutlinedRect( x + orgTxX + ( extTxWidth - iDrawWidth ) / 2 - QuickPropScale( IMG_FRAME_OFF ),
					y + orgTxY + ( extTxHeight - iDrawHeight ) / 2 - QuickPropScale( IMG_FRAME_OFF ),
					x + orgTxX + ( extTxWidth + iDrawWidth ) / 2 + QuickPropScale( IMG_FRAME_OFF ),
					y + orgTxY + ( extTxHeight + iDrawHeight ) / 2 + QuickPropScale( IMG_FRAME_OFF ) );
				RenderTexturedRect( this, pMaterialDebug,
					x + orgTxX + ( extTxWidth - iDrawWidth ) / 2, y + orgTxY + ( extTxHeight - iDrawHeight ) / 2,
					x + orgTxX + ( extTxWidth + iDrawWidth ) / 2, y + orgTxY + ( extTxHeight + iDrawHeight ) / 2 );
			}
		}
	}
	else
	{
		g_pMatSystemSurface->DrawSetColor( 255, 0, 255, 100 );
		g_pMatSystemSurface->DrawFilledRect(
			x + orgTxX + ( extTxWidth - iDrawWidth ) / 2, y + orgTxY + ( extTxWidth - iDrawHeight ) / 2,
			x + orgTxX + ( extTxWidth + iDrawWidth ) / 2, y + orgTxY + ( extTxWidth + iDrawHeight ) / 2 );
	}
}


//////////////////////////////////////////////////////////////////////////
//
// Render textures view panel
//
//////////////////////////////////////////////////////////////////////////

class CRenderTexturesListViewPanel : public vgui::TileViewPanelEx
{
	DECLARE_CLASS_SIMPLE_OVERRIDE( CRenderTexturesListViewPanel, vgui::TileViewPanelEx );

public:
	CRenderTexturesListViewPanel( vgui::Panel *parent, char const *szName );
	~CRenderTexturesListViewPanel();

protected:
	intp GetNumTiles() override;
	void GetTileSize( int &wide, int &tall ) override;
	void RenderTile( int iTile, int x, int y ) override;

protected:
	void PerformLayout() override;
	void OnMousePressed( vgui::MouseCode code ) override;
	void OnMouseDoublePressed( vgui::MouseCode code ) override { OnMousePressed( code ); }

public:
	void SetDataListPanel( vgui::ListPanel *pPanel );
	void SetPaintAlpha( bool bPaintAlpha );

	CRenderTextureEditor * GetRenderTxEditor() const { return m_pRenderTxEditor; }

protected:
	vgui::ListPanel *m_pListPanel;
	KeyValues * GetTileData( int iTile );

protected:
	CRenderTextureEditor *m_pRenderTxEditor;

protected:
	enum
	{
		TILE_BORDER = 20,
		TILE_SIZE = 192,
		TILE_TEXTURE_SIZE = 256,
		TILE_TEXT = 35
	};

	bool m_bPaintAlpha;
};

CRenderTexturesListViewPanel::CRenderTexturesListViewPanel( vgui::Panel *parent, char const *szName ) :
	vgui::TileViewPanelEx( parent, szName ),
	m_pListPanel( nullptr ),
	m_bPaintAlpha( false )
{
	m_pRenderTxEditor = new CRenderTextureEditor( this, "TxEdt" );
	m_pRenderTxEditor->SetPos( QuickPropScale( 10 ), QuickPropScale( 10 ) );
	m_pRenderTxEditor->PerformLayout();
	m_pRenderTxEditor->SetMoveable( true );
	m_pRenderTxEditor->SetSizeable( false );
	m_pRenderTxEditor->SetClipToParent( true );
	m_pRenderTxEditor->SetTitle( "", true );
	m_pRenderTxEditor->SetCloseButtonVisible( false );
	m_pRenderTxEditor->SetVisible( false );
}

CRenderTexturesListViewPanel::~CRenderTexturesListViewPanel()
{
}

void CRenderTexturesListViewPanel::PerformLayout()
{
	BaseClass::PerformLayout();
}

void CRenderTexturesListViewPanel::OnMousePressed( vgui::MouseCode code )
{
	BaseClass::OnMousePressed( code );

	// Figure out which tile got hit and pass its data for preview
	m_pRenderTxEditor->Close();

	if ( !m_pListPanel )
		return;

	int x, y;
	vgui::input()->GetCursorPos( x, y );
	this->ScreenToLocal( x, y );

	// Hit test the click
	int iTile, tileX, tileY;
	HitTest_t htResult = HitTest( x, y, iTile );
	if ( HitTest_t::HT_NOTHING == htResult )
		return;
	if ( !GetTileOrg( iTile, tileX, tileY ) )
		return;

	// Now having the tile retrieve the keyvalues
	auto itemId = m_pListPanel->GetItemIDFromRow( iTile );
	if ( itemId < 0 )
		return;
	KeyValues *kv = m_pListPanel->GetItem( itemId );
	if ( !kv )
		return;

	// Display the tx editor
	m_pRenderTxEditor->SetDispInfo( kv, itemId );
	
	if ( tileX + m_pRenderTxEditor->GetWide() > m_li_wide - QuickPropScale( 2 ) )
		tileX -= tileX + m_pRenderTxEditor->GetWide() - ( m_li_wide - QuickPropScale( 2 ) );
	if ( tileY + m_pRenderTxEditor->GetTall() > m_li_tall - QuickPropScale( 2 ) )
		tileY -= tileY + m_pRenderTxEditor->GetTall() - ( m_li_tall - QuickPropScale( 2 ) );

	int iTopLeftX = 0, iTopLeftY = 0;
	for ( vgui::Panel *pPanel = this; ( pPanel = pPanel->GetParent() ) != nullptr; )
	{
		iTopLeftX = iTopLeftY = 0;
		pPanel->LocalToScreen( iTopLeftX, iTopLeftY );
	}
	
	LocalToScreen( tileX, tileY );
	if ( tileX < iTopLeftX ) tileX = iTopLeftX;
	if ( tileY < iTopLeftY ) tileY = iTopLeftY;

	m_pRenderTxEditor->SetPos( tileX, tileY );
	m_pRenderTxEditor->Activate();
}

intp CRenderTexturesListViewPanel::GetNumTiles()
{
	return m_pListPanel ? m_pListPanel->GetItemCount() : 0;
}

void CRenderTexturesListViewPanel::GetTileSize( int &wide, int &tall )
{
	wide = QuickPropScale( 2 * TILE_BORDER + TILE_SIZE );
	tall = QuickPropScale( 2 * TILE_BORDER + TILE_SIZE + TILE_TEXT );
};

KeyValues * CRenderTexturesListViewPanel::GetTileData( int iTile )
{
	auto iData = m_pListPanel->GetItemIDFromRow( iTile );
	if ( iData < 0 )
		return nullptr;

	return m_pListPanel->GetItem( iData );
}

void CRenderTexturesListViewPanel::RenderTile( int iTile, int x, int y )
{
	CAutoMatSysDebugMode auto_matsysdebugmode;

	KeyValues *kv = GetTileData( iTile );
	if ( !kv )
		return;

	char const *szTextureFile = kv->GetString( KEYNAME_NAME );
	char const *szTextureGroup = kv->GetString( KEYNAME_TEXTURE_GROUP );
	ITexture *pMatTexture = nullptr;
	if ( *szTextureFile )
		pMatTexture = materials->FindTexture( szTextureFile, szTextureGroup, false );
	if ( !pMatTexture )
		pMatTexture = materials->FindTexture( "debugempty", "", false );

	// Determine the texture size
	int iTxWidth = kv->GetInt( KEYNAME_WIDTH );
	int iTxHeight = kv->GetInt( KEYNAME_HEIGHT );
	int iTxSize = kv->GetInt( KEYNAME_SIZE );
	char const *szTxFormat = kv->GetString( KEYNAME_FORMAT );

	intp iTxFormatLen = V_strlen( szTxFormat );
	const char *szTxFormatSuffix = "";
	if ( iTxFormatLen > 4 )
	{
fmtlenreduce:
		switch ( szTxFormat[ iTxFormatLen - 1 ] )
		{
		case '8':
			{
				while ( ( iTxFormatLen > 4 ) &&
					( szTxFormat[ iTxFormatLen - 2 ] == '8' ) )
					-- iTxFormatLen;
			}
			break;
		case '6':
			{
				while ( ( iTxFormatLen > 4 ) &&
					( szTxFormat[ iTxFormatLen - 2 ] == '1' ) &&
					( szTxFormat[ iTxFormatLen - 3 ] == '6' ) )
					iTxFormatLen -= 2;
			}
			break;
		case 'F':
			if ( !*szTxFormatSuffix )
			{
				iTxFormatLen --;
				szTxFormatSuffix = "F";
				goto fmtlenreduce;
			}
			break;
		}
	}

	// Dimensions to draw
	int iDrawWidth = iTxWidth;
	int iDrawHeight = iTxHeight;

	if ( pMatTexture && pMatTexture->IsCubeMap() )
	{
		// dimhotepus: Clamp to screen.
		iDrawWidth = MIN(videomode->GetModeStereoWidth(), static_cast<int>(XRES( 1024 )));
		iDrawHeight = MIN(videomode->GetModeStereoHeight(), static_cast<int>(YRES( 1024 )));
	}

	if ( iDrawHeight >= iDrawWidth )
	{
		if ( iDrawHeight > QuickPropScale( TILE_TEXTURE_SIZE ) )
		{
			iDrawWidth = iDrawWidth * ( (float)QuickPropScale( TILE_TEXTURE_SIZE ) / iDrawHeight );
			iDrawHeight = QuickPropScale( TILE_TEXTURE_SIZE );
		}

		if ( iDrawHeight < QuickPropScale( 64 ) )
		{
			iDrawWidth = iDrawWidth * ( (float)QuickPropScale( 64 ) / iDrawHeight );
			iDrawHeight = QuickPropScale( 64 );
		}
	}
	else
	{
		if ( iDrawWidth > QuickPropScale( TILE_TEXTURE_SIZE ) )
		{
			iDrawHeight = iDrawHeight * ( (float)QuickPropScale( TILE_TEXTURE_SIZE ) / iDrawWidth );
			iDrawWidth = QuickPropScale( TILE_TEXTURE_SIZE );
		}

		if ( iDrawWidth < QuickPropScale( 64 ) )
		{
			iDrawHeight = iDrawHeight * ( (float)QuickPropScale( 64 ) / iDrawWidth );
			iDrawWidth = QuickPropScale( 64 );
		}
	}

	iDrawHeight = iDrawHeight / ( (float)QuickPropScale( TILE_TEXTURE_SIZE ) / QuickPropScale( TILE_SIZE ) );
	iDrawWidth = iDrawWidth / ( (float)QuickPropScale( TILE_TEXTURE_SIZE ) / QuickPropScale( TILE_SIZE ) );

	iDrawHeight = max( iDrawHeight, QuickPropScale( 4 ) );
	iDrawWidth = max( iDrawWidth, QuickPropScale( 4 ) );

	//
	// Draw frame
	//
	{
		int tileWidth, tileHeight;
		GetTileSize( tileWidth, tileHeight );
		g_pMatSystemSurface->DrawSetColor( 255, 255, 255, 255 );
		g_pMatSystemSurface->DrawOutlinedRect( x + QuickPropScale( 1 ), y + QuickPropScale( 1 ),
			x + tileWidth - QuickPropScale( 2 ) , y + tileHeight - QuickPropScale( 2 ) );
	}

	//
	// Draw all
	//

	x += QuickPropScale( TILE_BORDER );
	y += QuickPropScale( TILE_BORDER/2 );

	intp iLenFile = V_strlen( szTextureFile );
	char const *szPrintFilePrefix = ( iLenFile > 22 ) ? "..." : "";
	char const *szPrintFileName = ( iLenFile > 22 ) ? ( szTextureFile + iLenFile - 22 ) : szTextureFile;

	char chSizeBuf[20] = {0};
	if ( iTxSize >= 0 ) 
	{
		// dimhotepus: KB -> KiB.
		FmtCommaNumber( chSizeBuf,  iTxSize * 1000 / 1024 );
	}
	else
	{
		chSizeBuf[0] = '-';
	}

	static Color clrLblNormal( 25, 50, 25, 255 );
	static Color clrLblWarn( 75, 75, 0, 255 );
	static Color clrLblError( 200, 0, 0, 255 );
	bool bWarnTile = ( !kv->GetInt( "SpecialTx" ) ) && ( g_warn_enable && ShallWarnTx( kv, pMatTexture ) );
	g_pMatSystemSurface->DrawSetColor( bWarnTile ? clrLblWarn : clrLblNormal );
	g_pMatSystemSurface->DrawFilledRect( x - QuickPropScale( TILE_BORDER/2 ),
		y,
		x + QuickPropScale( TILE_BORDER/2 + TILE_SIZE ),
		y + QuickPropScale( TILE_TEXT ) );

	char chInfoText[256] = { 0 };
	V_sprintf_safe( chInfoText, "%s KiB  %dx%d  %.*s%s  %s",
		chSizeBuf,
		iTxWidth, iTxHeight,
		static_cast<int>(iTxFormatLen), szTxFormat, szTxFormatSuffix,
		( pMatTexture->GetFlags() & (
			TEXTUREFLAGS_NOLOD | TEXTUREFLAGS_NOMIP | TEXTUREFLAGS_ONEBITALPHA
			) ) ? "***" : "" );
	int iTextMargins[4] = { 0 };
	int iTextHeight = g_pMatSystemSurface->GetFontTall( GetFont() );
	{
		// Compute text extents
		intp iTextLen[4] = { 0 };
		iTextLen[0] = 5 + V_strlen( chSizeBuf );
		iTextLen[1] = strchr( chInfoText, 'x' ) + 1 - chInfoText;
		while ( chInfoText[ iTextLen[1] ] != ' ' )
			++ iTextLen[1];
		++ iTextLen[1];
		iTextLen[2] = 2 + iTextLen[1] + iTxFormatLen + V_strlen( szTxFormatSuffix );
		iTextLen[3] = V_strlen( chInfoText );
		for ( int k = 0; k < 4; ++ k )
			iTextMargins[k] = g_pMatSystemSurface->DrawTextLen( GetFont(), "%.*s", iTextLen[k], chInfoText );
	}

	// Highlights
	if ( bWarnTile )
	{
		g_pMatSystemSurface->DrawSetColor( clrLblError );
		if ( iTxSize > g_warn_texkbytes )
			g_pMatSystemSurface->DrawFilledRect( x - QuickPropScale( 2 ),
				y + iTextHeight + QuickPropScale( 1 ),
				x + iTextMargins[0] - QuickPropScale( 5 ),
				y + QuickPropScale( TILE_TEXT ) );
		if ( iTxWidth > g_warn_texdimensions || iTxHeight > g_warn_texdimensions )
			g_pMatSystemSurface->DrawFilledRect( x + iTextMargins[0] - QuickPropScale( 2 ),
				y + iTextHeight + QuickPropScale( 1 ),
				x + iTextMargins[1] - QuickPropScale( 1 ),
				y + QuickPropScale( TILE_TEXT ) );
		if ( strcmp( szTxFormat, "DXT1" ) && strcmp( szTxFormat, "DXT5" ) )
			g_pMatSystemSurface->DrawFilledRect( x + iTextMargins[1] + QuickPropScale( 2 ),
				y + iTextHeight + QuickPropScale( 1 ),
				x + iTextMargins[2] - QuickPropScale( 1 ),
				y + QuickPropScale( TILE_TEXT ) );
		if ( pMatTexture->GetFlags() & (
			TEXTUREFLAGS_NOLOD | TEXTUREFLAGS_NOMIP | TEXTUREFLAGS_ONEBITALPHA
			) )
			g_pMatSystemSurface->DrawFilledRect( x + iTextMargins[2] + QuickPropScale( 3 ),
				y + iTextHeight + QuickPropScale( 1 ),
				x + iTextMargins[3] + QuickPropScale( 2 ),
				y + QuickPropScale( TILE_TEXT ) );
	}

	g_pMatSystemSurface->DrawColoredTextRect( GetFont(),
		x, y, QuickPropScale( TILE_SIZE ), QuickPropScale( TILE_TEXT ),
		255, 255, 255, 255,
		"%s%s\n"
		"%s",
		szPrintFilePrefix, szPrintFileName,
		chInfoText
		);

	y += QuickPropScale( TILE_TEXT + TILE_BORDER/2 );

	// Images placement
	bool bHasAlpha = m_bPaintAlpha && stricmp( szTxFormat, "DXT1" );

	int extTxWidth = QuickPropScale( TILE_SIZE );
	int extTxHeight = QuickPropScale( TILE_SIZE );

	int orgTxX = 0, orgTxXA = 0;
	int orgTxY = 0, orgTxYA = 0;

	if ( bHasAlpha )
	{
		if ( iTxWidth >= iTxHeight * 2 )
		{
			extTxHeight /= 2;
			orgTxYA = extTxHeight + QuickPropScale( TILE_BORDER/2 );
		}
		else if ( iTxHeight >= iTxWidth * 2 )
		{
			extTxWidth /= 2;
			orgTxXA = extTxWidth + QuickPropScale( TILE_BORDER/2 );
			x -= QuickPropScale( TILE_BORDER/4 + 1 );
		}
		else
		{
			extTxHeight /= 2;
			orgTxYA = extTxHeight + QuickPropScale( TILE_BORDER/2 );
			orgTxX = extTxWidth / 4;
			extTxWidth /= 2;
			x -= QuickPropScale( TILE_BORDER/4 + 1 );

			if ( iDrawWidth > extTxWidth )
			{
				iDrawWidth /= 2;
				iDrawHeight /= 2;
			}
		}
	}

	enum { IMG_FRAME_OFF = 2 };
	if ( IMaterial *pMaterial = UseDebugMaterial( "debug/debugtexturecolor", pMatTexture, &auto_matsysdebugmode ) )
	{
		g_pMatSystemSurface->DrawSetColor( 255, 255, 255, 255 );
		g_pMatSystemSurface->DrawOutlinedRect( x + orgTxX + ( extTxWidth - iDrawWidth ) / 2 - QuickPropScale( IMG_FRAME_OFF ),
			y + orgTxY + ( extTxHeight - iDrawHeight ) / 2 - QuickPropScale( IMG_FRAME_OFF ),
			x + orgTxX + ( extTxWidth + iDrawWidth ) / 2 + QuickPropScale( IMG_FRAME_OFF ),
			y + orgTxY + ( extTxHeight + iDrawHeight ) / 2 + QuickPropScale( IMG_FRAME_OFF ) );
		RenderTexturedRect( this, pMaterial,
			x + orgTxX + ( extTxWidth - iDrawWidth ) / 2, y + orgTxY + ( extTxHeight - iDrawHeight ) / 2,
			x + orgTxX + ( extTxWidth + iDrawWidth ) / 2, y + orgTxY + ( extTxHeight + iDrawHeight ) / 2,
			QuickPropScale( 2 ), QuickPropScale( 1 ) );

		if ( bHasAlpha )
		{
			orgTxX += orgTxXA;
			orgTxY += orgTxYA;
			if ( IMaterial *pMaterialDebug = UseDebugMaterial( "debug/debugtexturealpha", pMatTexture, &auto_matsysdebugmode ) )
			{
				g_pMatSystemSurface->DrawOutlinedRect( x + orgTxX + ( extTxWidth - iDrawWidth ) / 2 - QuickPropScale( IMG_FRAME_OFF ),
					y + orgTxY + ( extTxHeight - iDrawHeight ) / 2 - QuickPropScale( IMG_FRAME_OFF ),
					x + orgTxX + ( extTxWidth + iDrawWidth ) / 2 + QuickPropScale( IMG_FRAME_OFF ),
					y + orgTxY + ( extTxHeight + iDrawHeight ) / 2 + QuickPropScale( IMG_FRAME_OFF ) );
				RenderTexturedRect( this, pMaterialDebug,
					x + orgTxX + ( extTxWidth - iDrawWidth ) / 2, y + orgTxY + ( extTxHeight - iDrawHeight ) / 2,
					x + orgTxX + ( extTxWidth + iDrawWidth ) / 2, y + orgTxY + ( extTxHeight + iDrawHeight ) / 2,
					QuickPropScale( 2 ), QuickPropScale( 1 ) );
			}
		}
	}
	else
	{
		g_pMatSystemSurface->DrawSetColor( 255, 0, 255, 100 );
		g_pMatSystemSurface->DrawFilledRect(
			x + orgTxX + ( extTxWidth - iDrawWidth ) / 2, y + orgTxY + ( extTxWidth - iDrawHeight ) / 2,
			x + orgTxX + ( extTxWidth + iDrawWidth ) / 2, y + orgTxY + ( extTxWidth + iDrawHeight ) / 2 );
	}
}

void CRenderTexturesListViewPanel::SetDataListPanel( vgui::ListPanel *pPanel )
{
	m_pListPanel = pPanel;
	InvalidateLayout();
}

void CRenderTexturesListViewPanel::SetPaintAlpha( bool bPaintAlpha )
{
	m_bPaintAlpha = bPaintAlpha;
	Repaint();
}



//-----------------------------------------------------------------------------
// Purpose: Shows entity status report if cl_entityreport cvar is set
//-----------------------------------------------------------------------------
class CTextureListPanel : public vgui::Frame
{
	DECLARE_CLASS_SIMPLE_OVERRIDE( CTextureListPanel, vgui::Frame );

public:
	// Construction
					CTextureListPanel( vgui::Panel *parent );
	virtual			~CTextureListPanel( void );

	// Refresh
	void	Paint() override;
	void			EndPaint(); // Still inside paint
	void	ApplySchemeSettings( vgui::IScheme *pScheme ) override;
	virtual bool	ShouldDraw();
	void	PerformLayout() override;
	void	Close() override;

	void			OnTurnedOn();

private:

	void UpdateTotalUsageLabel();
	void OnCommand( const char *command ) override;
	MESSAGE_FUNC( OnTextChanged, "TextChanged" );

	intp AddListItem( KeyValues *kv );

	bool UpdateDisplayedItem( KeyValues *pDispData, KeyValues *kv );


private:

	// Font to use for drawing
	vgui::HFont			m_hFont;
	vgui::ListPanel *m_pListPanel;
	CRenderTexturesListViewPanel *m_pViewPanel;

	vgui::CheckButton *m_pSpecialTexs;
	vgui::CheckButton *m_pResolveTexturePath;
	CConVarCheckButton *m_pShowTextureMemoryUsageOption;
	CConVarCheckButton *m_pAllTextures;
	CConVarCheckButton *m_pViewTextures;
	vgui::Button *m_pCopyToClipboardButton;
	vgui::ToggleButton *m_pCollapse;
	vgui::CheckButton *m_pAlpha;
	vgui::CheckButton *m_pThumbWarnings;
	
	vgui::CheckButton *m_pHideMipped;
	vgui::CheckButton *m_pFilteringChk;
	vgui::TextEntry *m_pFilteringText;
	int				m_numDisplayedSizeKB;

	vgui::Button	*m_pReloadAllMaterialsButton;
	vgui::Button	*m_pCommitChangesButton;
	vgui::Button	*m_pDiscardChangesButton;

	vgui::Label *m_pCVarListLabel;
	vgui::Label *m_pTotalUsageLabel;
};


static int __cdecl KilobytesSortFunc( vgui::ListPanel *pPanel, const vgui::ListPanelItem &item1, const vgui::ListPanelItem &item2 )
{
	// Reverse sort order so the bigger textures show up first
	const char *string1 = item1.kv->GetString( KEYNAME_SIZE );
	const char *string2 = item2.kv->GetString( KEYNAME_SIZE );
	int a = atoi( string1 );
	int b = atoi( string2 );
	if( a < b )
	{
		return 1;
	}
	if( a > b )
	{
		return -1;
	}
	return 0;
}


//
// Smart texture list
//
class CSmartTextureKeyValues
{
private:
	CSmartTextureKeyValues( CSmartTextureKeyValues const &x ) = delete;
	CSmartTextureKeyValues& operator = ( CSmartTextureKeyValues const &x ) = delete;

public:
	CSmartTextureKeyValues() : m_p( nullptr ) { if ( KeyValues *p = g_pMaterialSystemDebugTextureInfo->GetDebugTextureList() ) m_p = p->MakeCopy(); }
	~CSmartTextureKeyValues() { if ( m_p ) m_p->deleteThis(); m_p = nullptr; }

	KeyValues * Get() const { return m_p; };

protected:
	KeyValues *m_p;
};


//-----------------------------------------------------------------------------
// Purpose: Instances the entity report panel
// Input  : *parent - 
//-----------------------------------------------------------------------------
CTextureListPanel::CTextureListPanel( vgui::Panel *parent ) :
	BaseClass( parent, "CTextureListPanel" ),
	m_numDisplayedSizeKB( 0 )
{
	// Need parent here, before loading up textures, so getSurfaceBase 
	//  will work on this panel ( it's null otherwise )
	// dimhotepus: Scale UI.
	SetSize( videomode->GetModeStereoWidth() - QuickPropScale( 20 ), videomode->GetModeStereoHeight() - QuickPropScale( 20 ) );
	SetPos( QuickPropScale( 10 ), QuickPropScale( 10 ) );
	SetVisible( true );
	SetCursor( vgui::dc_user );

	SetTitle( "Texture list", false );
	SetMenuButtonVisible( false );

	m_hFont = vgui::INVALID_FONT;

	SetFgColor( Color( 0, 0, 0, 255 ) );
	SetPaintBackgroundEnabled( true );

	// Init the buttons.
	m_pCVarListLabel = vgui::SETUP_PANEL( new vgui::Label( this, "m_pCVarListLabel", 
		"cvars: mat_texture_limit, mat_texture_list, mat_picmip, mat_texture_list_txlod, mat_texture_list_txlod_sync" ) );
	m_pCVarListLabel->SetVisible( false ); // m_pCVarListLabel->SetVisible( true );

	m_pTotalUsageLabel = vgui::SETUP_PANEL( new vgui::Label( this, "m_pTotalUsageLabel", "" ) );
	m_pTotalUsageLabel->SetVisible( true );

	m_pSpecialTexs = vgui::SETUP_PANEL( new vgui::CheckButton( this, "service", "Render Targets and Special Textures" ) );
	m_pSpecialTexs->SetVisible( true );
	m_pSpecialTexs->AddActionSignalTarget( this );
	m_pSpecialTexs->SetCommand( "service" );

	m_pResolveTexturePath = vgui::SETUP_PANEL( new vgui::CheckButton( this, "resolvepath", "Resolve Full Texture Path" ) );
	m_pResolveTexturePath->SetVisible( true );
	m_pResolveTexturePath->AddActionSignalTarget( this );
	m_pResolveTexturePath->SetCommand( "resolvepath" );

	m_pShowTextureMemoryUsageOption = vgui::SETUP_PANEL( new CConVarCheckButton( this, "m_pShowTextureMemoryUsageOption", "Show Memory Usage on HUD" ) );
	m_pShowTextureMemoryUsageOption->SetVisible( true );
	m_pShowTextureMemoryUsageOption->SetConVar( &mat_show_texture_memory_usage );

	m_pAllTextures = vgui::SETUP_PANEL( new CConVarCheckButton( this, "m_pAllTextures", "Show ALL textures" ) );
	m_pAllTextures->SetVisible( true );
	m_pAllTextures->SetConVar( &mat_texture_list_all );
	m_pAllTextures->AddActionSignalTarget( this );
	m_pAllTextures->SetCommand( "AllTextures" );

	m_pViewTextures = vgui::SETUP_PANEL( new CConVarCheckButton( this, "m_pViewTextures", "View textures thumbnails" ) );
	m_pViewTextures->SetVisible( true );
	m_pViewTextures->SetConVar( &mat_texture_list_view );
	m_pViewTextures->AddActionSignalTarget( this );
	m_pViewTextures->SetCommand( "ViewThumbnails" );

	m_pCopyToClipboardButton = vgui::SETUP_PANEL( new vgui::Button( this, "CopyToClipboard", "Copy to Clipboard" ) );
	if ( m_pCopyToClipboardButton )
	{
		m_pCopyToClipboardButton->AddActionSignalTarget( this );
		m_pCopyToClipboardButton->SetCommand( COPYTOCLIPBOARD_CMDNAME );
	}

	m_pCollapse = vgui::SETUP_PANEL( new vgui::ToggleButton( this, "Collapse", " " ) );
	m_pCollapse->AddActionSignalTarget( this );
	m_pCollapse->SetCommand( "Collapse" );
	m_pCollapse->SetSelected( true );

	m_pAlpha = vgui::SETUP_PANEL( new vgui::CheckButton( this, "ShowAlpha", "Alpha" ) );
	m_pAlpha->AddActionSignalTarget( this );
	m_pAlpha->SetCommand( "ShowAlpha" );
	bool bDefaultTxAlphaOn = true;
	m_pAlpha->SetSelected( bDefaultTxAlphaOn );
	
	m_pThumbWarnings = vgui::SETUP_PANEL( new vgui::CheckButton( this, "ThumbWarnings", "Warns" ) );
	m_pThumbWarnings->AddActionSignalTarget( this );
	m_pThumbWarnings->SetCommand( "ThumbWarnings" );
	m_pThumbWarnings->SetSelected( g_warn_enable );

	// Filtering
	m_pHideMipped = vgui::SETUP_PANEL( new vgui::CheckButton( this, "HideMipped", "Hide Mipped" ) );
	m_pHideMipped->AddActionSignalTarget( this );
	m_pHideMipped->SetCommand( "HideMipped" );
	m_pHideMipped->SetSelected( false );

	// Filtering
	m_pFilteringChk = vgui::SETUP_PANEL( new vgui::CheckButton( this, "FilteringChk", "Filter: " ) );
	m_pFilteringChk->AddActionSignalTarget( this );
	m_pFilteringChk->SetCommand( "FilteringChk" );
	m_pFilteringChk->SetSelected( true );

	m_pFilteringText = vgui::SETUP_PANEL( new vgui::TextEntry( this, "FilteringTxt" ) );
	m_pFilteringText->AddActionSignalTarget( this );

	m_pReloadAllMaterialsButton = vgui::SETUP_PANEL( new vgui::Button( this, "ReloadAllMaterials", "Reload All Materials" ) );
	if ( m_pReloadAllMaterialsButton )
	{
		m_pReloadAllMaterialsButton->AddActionSignalTarget( this );
		m_pReloadAllMaterialsButton->SetCommand( "ReloadAllMaterials" );
	}
	m_pCommitChangesButton = vgui::SETUP_PANEL( new vgui::Button( this, "CommitChanges", "Commit Changes" ) );
	if ( m_pCommitChangesButton )
	{
		m_pCommitChangesButton->AddActionSignalTarget( this );
		m_pCommitChangesButton->SetCommand( "CommitChanges" );
	}
	m_pDiscardChangesButton = vgui::SETUP_PANEL( new vgui::Button( this, "DiscardChanges", "Discard Changes" ) );
	if ( m_pDiscardChangesButton )
	{
		m_pDiscardChangesButton->AddActionSignalTarget( this );
		m_pDiscardChangesButton->SetCommand( "DiscardChanges" );
	}

	// Create the tree control itself.
	m_pListPanel = vgui::SETUP_PANEL( new vgui::ListPanel( this, "List Panel" ) );
	m_pListPanel->SetVisible( !mat_texture_list_view.GetBool() );
	
	int col = -1;
	// dimhotepus: Scale UI.
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_NAME, "Texture Name", QuickPropScale( 200 ), QuickPropScale( 100 ), QuickPropScale( 700 ), vgui::ListPanel::COLUMN_RESIZEWITHWINDOW );
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_PATH, "Path", QuickPropScale( 50 ), QuickPropScale( 50 ), QuickPropScale( 300 ), 0 );
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_SIZE, "Kilobytes", QuickPropScale( 50 ), QuickPropScale( 50 ), QuickPropScale( 50 ), 0 );
	m_pListPanel->SetSortFunc( col, KilobytesSortFunc );
	m_pListPanel->SetSortColumnEx( col, 0, true );	// advanced sorting setup
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_TEXTURE_GROUP, "Group", QuickPropScale( 100 ), QuickPropScale( 100 ), QuickPropScale( 300 ), 0 );
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_FORMAT, "Format", QuickPropScale( 250 ), QuickPropScale( 50 ), QuickPropScale( 300 ), 0 );
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_WIDTH, "Width", QuickPropScale( 50 ), QuickPropScale( 50 ), QuickPropScale( 50 ), 0 );
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_HEIGHT, "Height", QuickPropScale( 50 ), QuickPropScale( 50 ), QuickPropScale( 50 ), 0 );
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_BINDS_FRAME, "# Binds", QuickPropScale( 50 ), QuickPropScale( 50 ), QuickPropScale( 50 ), 0 );
	m_pListPanel->AddColumnHeader( ++ col, KEYNAME_BINDS_MAX, "BindsMax", QuickPropScale( 50 ), QuickPropScale( 50 ), QuickPropScale( 50 ), 0 );

	SetBgColor( Color( 0, 0, 0, 100 ) );

	m_pListPanel->SetBgColor( Color( 0, 0, 0, 100 ) );

	// Create the view control itself
	m_pViewPanel = vgui::SETUP_PANEL( new CRenderTexturesListViewPanel( this, "View Panel" ) );
	m_pViewPanel->SetVisible( mat_texture_list_view.GetBool() );
	m_pViewPanel->SetBgColor( Color( 0, 0, 0, 255 ) );
	
	m_pViewPanel->SetDragEnabled( false );
	m_pViewPanel->SetDropEnabled( false );
	m_pViewPanel->SetPaintAlpha( bDefaultTxAlphaOn );

	m_pViewPanel->SetDataListPanel( m_pListPanel );
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CTextureListPanel::~CTextureListPanel( void )
{
	g_pTextureListPanel = nullptr;
}

void CTextureListPanel::ApplySchemeSettings( vgui::IScheme *pScheme )
{
	BaseClass::ApplySchemeSettings( pScheme );

	// If you change this font, be sure to mark it with
	// $use_in_fillrate_mode in its .vmt file
	m_hFont = pScheme->GetFont( "DefaultVerySmall", false );
	Assert( m_hFont );
}

//-----------------------------------------------------------------------------
// Purpose: 
// Output : Returns true on success, false on failure.
//-----------------------------------------------------------------------------
bool CTextureListPanel::ShouldDraw( void )
{
	if ( mat_texture_list.GetInt() )
		return true;
	if ( s_eTxListPanelRequest == TxListPanelRequest::TXR_SHOW ||
		 s_eTxListPanelRequest == TxListPanelRequest::TXR_RUNNING )
		return true;
	
	return false;
}

void CTextureListPanel::PerformLayout()
{
	BaseClass::PerformLayout();

	// Put the collapse button in the corner
	m_pCollapse->SetPos( QuickPropScale( 2 ), QuickPropScale( 10 ) );
	m_pCollapse->SetSize( QuickPropScale( 10 ), QuickPropScale( 10 ) );
	m_pCollapse->SetVisible( true );

	bool bCollapsed = m_pCollapse->IsSelected();

	int x, y, w, t;
	GetClientArea( x, y, w, t );

	int yOffset = y;

	// The cvar reminder goes on the top.
	m_pCVarListLabel->SetPos( x, yOffset );
	m_pCVarListLabel->SetWide( w );
	// yOffset += m_pCVarListLabel->GetTall();
	m_pCVarListLabel->SetVisible( false ); // m_pCVarListLabel->SetVisible( !bCollapsed );

	m_pTotalUsageLabel->SetPos( x, yOffset );
	m_pTotalUsageLabel->SetWide( w );
	yOffset += m_pTotalUsageLabel->GetTall();
	m_pTotalUsageLabel->SetVisible( !bCollapsed );

	// Align the check boxes.
	vgui::Panel *buttons[] = {
		m_pSpecialTexs,
		m_pShowTextureMemoryUsageOption,
		m_pAllTextures,
		m_pViewTextures,
		m_pFilteringChk,
		m_pHideMipped,
		m_pResolveTexturePath,
		m_pCopyToClipboardButton };

	for ( auto *button : buttons )
	{
		button->SetPos( x, yOffset );
		button->SetWide( w/2 );
		yOffset += button->GetTall() + QuickPropScale( 2 );
		button->SetVisible( !bCollapsed );

		if ( button == m_pViewTextures )
		{
			m_pViewTextures->SetWide( QuickPropScale( 170 ) );
			int accumw = QuickPropScale( 170 );
			
			m_pAlpha->SetPos( x + accumw + QuickPropScale( 5 ), yOffset - m_pViewTextures->GetTall() );
			m_pAlpha->SetWide( (accumw += QuickPropScale( 85 ), QuickPropScale( 85 )) );

			m_pThumbWarnings->SetPos( x + accumw + QuickPropScale( 5 ), yOffset - m_pViewTextures->GetTall() );
			m_pThumbWarnings->SetWide( (accumw += QuickPropScale( 85 ), QuickPropScale( 85 )) );
		}

		if ( button == m_pFilteringChk )
		{
			m_pFilteringChk->SetWide( QuickPropScale( 60 ) );
			int accumw = QuickPropScale( 60 );

			m_pFilteringText->SetPos( x + accumw + QuickPropScale( 5 ), yOffset - m_pFilteringChk->GetTall() );
			m_pFilteringText->SetWide( ( accumw += QuickPropScale( 170 ), QuickPropScale( 170 ) ) );
			m_pFilteringText->SetTall( m_pFilteringChk->GetTall() );
			m_pFilteringText->SetVisible( !bCollapsed );
		}
	}

	if ( bCollapsed )
	{
		int xOffset = QuickPropScale( 85 ), iWidth;

		struct LayoutHorz_t
		{
			vgui::Panel *pPanel;
			int iWidth;
		}
		layout[] =
		{
			{ m_pTotalUsageLabel, QuickPropScale( 290 ) },
			{ m_pViewTextures, QuickPropScale( 170 ) },
			{ m_pAlpha, QuickPropScale( 60 ) },
			{ m_pAllTextures, QuickPropScale( 135 ) },
			{ m_pHideMipped, QuickPropScale( 100 ) },
			{ m_pFilteringChk, QuickPropScale( 60 ) },
			{ m_pFilteringText, QuickPropScale( 130 ) },
			{ m_pReloadAllMaterialsButton, QuickPropScale( 130 ) },
			{ m_pCommitChangesButton, QuickPropScale( 130 ) },
			{ m_pDiscardChangesButton, QuickPropScale( 130 ) },
		};

		for ( auto &&l : layout )
		{
			l.pPanel->SetPos( xOffset, QuickPropScale( 2 ) );
			iWidth = l.iWidth;
			iWidth = min( w - xOffset - QuickPropScale( 30 ), iWidth );
			l.pPanel->SetWide( iWidth );
			l.pPanel->SetVisible( iWidth > QuickPropScale( 50 ) );
			
			if ( iWidth > QuickPropScale( 50 ) )
				xOffset += iWidth + QuickPropScale( 5 );
		}

		yOffset = y;
	}

	m_pAlpha->SetVisible( m_pViewTextures->IsSelected() );
	m_pThumbWarnings->SetVisible( !bCollapsed && m_pViewTextures->IsSelected() );
					  
	m_pListPanel->SetBounds( x, yOffset, w, t - (yOffset - y) );
	m_pViewPanel->SetBounds( x, yOffset, w, t - (yOffset - y) );

	m_pListPanel->SetVisible( !mat_texture_list_view.GetBool() );
	m_pViewPanel->SetVisible( mat_texture_list_view.GetBool() );
}


bool StripDirName( char *pFilename )
{
	if ( Q_isempty( pFilename ) )
		return false;

	char *pLastSlash = pFilename;
	while ( 1 )
	{
		char *pTestSlash = strchr( pLastSlash, '/' );
		if ( !pTestSlash )
		{
			pTestSlash = strchr( pLastSlash, '\\' );
			if ( !pTestSlash )
				break;
		}
		
		pTestSlash++;	// Skip past the slash.
		pLastSlash = pTestSlash;
	}

	if ( pLastSlash == pFilename )
	{
		return false;
	}
	else
	{
		Assert( pLastSlash[-1] == '/' || pLastSlash[-1] == '\\' );
		pLastSlash[-1] = 0;
		return true;
	}
}

static void KeepSpecialKeys( KeyValues *textureList, bool bServiceKeys )
{
	KeyValues *pNext;

	for ( KeyValues *pCur = textureList->GetFirstSubKey(); pCur; pCur=pNext )
	{
		pNext = pCur->GetNextKey();

		bool bIsServiceKey = false;
		
		char const *szName = pCur->GetString( KEYNAME_NAME );
		if ( StringHasPrefix( szName, "_" ) ||
			 StringHasPrefix( szName, "[" ) ||
			 V_strieq( szName, "backbuffer" ) ||
			 StringHasPrefix( szName, "colorcorrection" ) ||
			 V_strieq( szName, "depthbuffer" ) ||
			 V_strieq( szName, "frontbuffer" ) ||
			 V_strieq( szName, "normalize" ) ||
			 !*szName )
		{
			bIsServiceKey = true;
		}

		if ( bIsServiceKey != bServiceKeys )
		{
			textureList->RemoveSubKey( pCur );
		}
		else if ( bIsServiceKey )
		{
			pCur->SetInt( "SpecialTx", 1 );
		}
	}
}

static void KeepKeysMatchingFilter( KeyValues *textureList, char const *szFilter )
{
	if ( !szFilter || !*szFilter )
		return;

	char chFilter[MAX_PATH] = {0}, chName[MAX_PATH] = {0};
	
	V_strcpy_safe( chFilter, szFilter );
	V_strlwr_safe( chFilter );

	KeyValues *pNext;
	for ( KeyValues *pCur=textureList->GetFirstSubKey(); pCur; pCur=pNext )
	{
		pNext = pCur->GetNextKey();

		char const *szName = pCur->GetString( KEYNAME_NAME );

		V_strcpy_safe( chName, szName );
		V_strlwr_safe( chName );
		
		if ( !strstr( chName, chFilter ) )
		{
			textureList->RemoveSubKey( pCur );
		}
	}
}

static void KeepKeysMarkedNoMip( KeyValues *textureList )
{
	KeyValues *pNext;
	for ( KeyValues *pCur=textureList->GetFirstSubKey(); pCur; pCur=pNext )
	{
		pNext = pCur->GetNextKey();

		char const *szTextureFile = pCur->GetString( KEYNAME_NAME );
		char const *szTextureGroup = pCur->GetString( KEYNAME_TEXTURE_GROUP );
		if ( *szTextureFile )
		{
			ITexture *pMatTexture = materials->FindTexture( szTextureFile, szTextureGroup, false );
			if ( pMatTexture && !(pMatTexture->GetFlags() & TEXTUREFLAGS_NOMIP) )
			{
				textureList->RemoveSubKey( pCur );
			}
		}
	}
}

void CTextureListPanel::UpdateTotalUsageLabel()
{
	char data[1024], kb1[20], kb2[20], kb3[20];
	FmtCommaNumber( kb1, (g_pMaterialSystemDebugTextureInfo->GetTextureMemoryUsed( IDebugTextureInfo::MEMORY_BOUND_LAST_FRAME ) + 511) / 1024 );
	FmtCommaNumber( kb2, (g_pMaterialSystemDebugTextureInfo->GetTextureMemoryUsed( IDebugTextureInfo::MEMORY_TOTAL_LOADED ) + 511) / 1024 );
	FmtCommaNumber( kb3, m_numDisplayedSizeKB );

	if ( bool bCollapsed = m_pCollapse->IsSelected() )
	{
		char const *szTitle = "";
		V_sprintf_safe( data, "%s[F %s KiB] / [T %s KiB] / [S %s KiB]", szTitle, kb1, kb2, kb3 );
	}
	else
	{
		char const *szTitle = "Texture Memory Usage";
		char kbMip1[ 20 ], kbMip2[ 20 ];
		FmtCommaNumber( kbMip1, (g_pMaterialSystemDebugTextureInfo->GetTextureMemoryUsed( IDebugTextureInfo::MEMORY_ESTIMATE_PICMIP_1 ) + 511) / 1024 );
		FmtCommaNumber( kbMip2, (g_pMaterialSystemDebugTextureInfo->GetTextureMemoryUsed( IDebugTextureInfo::MEMORY_ESTIMATE_PICMIP_2 ) + 511) / 1024 );
		V_sprintf_safe( data, "%s:  frame %s KiB  /  total %s KiB ( picmip1 = %s KiB, picmip2 = %s KiB )  /  shown %s KiB", szTitle, kb1, kb2, kbMip1, kbMip2, kb3 );
	}

	wchar_t unicodeString[1024];
	g_pVGuiLocalize->ConvertANSIToUnicode( data, unicodeString );

	m_pTotalUsageLabel->SetText( unicodeString );
}

void CTextureListPanel::OnTextChanged( void )
{
	OnCommand( "FilteringTxt" );
}

void CTextureListPanel::OnCommand( const char *command )
{
	if ( V_strieq( command, "Close" ) )
	{
		vgui::Frame::OnCommand( command );
		return;
	}

	if ( V_strieq( command, "Collapse" ) )
	{
		InvalidateLayout();
		return;
	}

	if ( V_strieq( command, "ShowAlpha" ) )
	{
		m_pViewPanel->SetPaintAlpha( m_pAlpha->IsSelected() );
		return;
	}

	if ( V_strieq( command, "ThumbWarnings" ) )
	{
		g_warn_enable = m_pThumbWarnings->IsSelected();
		return;
	}

	if ( V_strieq( command, "ViewThumbnails" ) )
	{
		InvalidateLayout();
		return;
	}

	if ( V_strieq( command, COPYTOCLIPBOARD_CMDNAME ) )
	{
		CopyListPanelToClipboard( m_pListPanel );
		return;
	}

	if ( V_strieq( command, "ReloadAllMaterials" ) )
	{
		Cbuf_AddText( "mat_reloadallmaterials" );
		Cbuf_Execute();
		return;
	}

	if ( V_strieq( command, "CommitChanges" ) )
	{
		Cbuf_AddText( "mat_texture_list_txlod_sync save" );
		Cbuf_Execute();
		return;
	}

	if ( V_strieq( command, "DiscardChanges" ) )
	{
		Cbuf_AddText( "mat_texture_list_txlod_sync reset" );
		Cbuf_Execute();
		return;
	}

	mat_texture_list_on_f();
	InvalidateLayout();
}


bool CTextureListPanel::UpdateDisplayedItem( KeyValues *pDispData, KeyValues *kv )
{
	// Update the item?
	bool bUpdate = false;

	// do the stuff that changes often separately.
	if ( pDispData->GetInt( KEYNAME_BINDS_FRAME ) != kv->GetInt( KEYNAME_BINDS_FRAME ) )
	{
		pDispData->SetInt( KEYNAME_BINDS_FRAME, kv->GetInt( KEYNAME_BINDS_FRAME ) );
		bUpdate = true;
	}
	if ( pDispData->GetInt( KEYNAME_BINDS_MAX ) != kv->GetInt( KEYNAME_BINDS_MAX ) )
	{
		pDispData->SetInt( KEYNAME_BINDS_MAX, kv->GetInt( KEYNAME_BINDS_MAX ) );
		bUpdate = true;
	}

	// stuff that changes less frequently
	if( pDispData->GetInt( KEYNAME_SIZE ) != kv->GetInt( KEYNAME_SIZE ) ||
		pDispData->GetInt( KEYNAME_WIDTH ) != kv->GetInt( KEYNAME_WIDTH ) ||
		pDispData->GetInt( KEYNAME_HEIGHT ) != kv->GetInt( KEYNAME_HEIGHT ) ||
		!V_strieq( pDispData->GetString( KEYNAME_FORMAT ), kv->GetString( KEYNAME_FORMAT ) ) ||
		!V_strieq( pDispData->GetString( KEYNAME_PATH ), kv->GetString( KEYNAME_PATH ) ) ||
		!V_strieq( pDispData->GetString( KEYNAME_TEXTURE_GROUP ), kv->GetString( KEYNAME_TEXTURE_GROUP ) ) )
	{
		pDispData->SetInt( KEYNAME_SIZE, kv->GetInt( KEYNAME_SIZE ) );
		pDispData->SetInt( KEYNAME_WIDTH, kv->GetInt( KEYNAME_WIDTH ) );
		pDispData->SetInt( KEYNAME_HEIGHT, kv->GetInt( KEYNAME_HEIGHT ) );
		pDispData->SetString( KEYNAME_FORMAT, kv->GetString( KEYNAME_FORMAT ) );
		pDispData->SetString( KEYNAME_PATH, kv->GetString( KEYNAME_PATH ) );
		pDispData->SetString( KEYNAME_TEXTURE_GROUP, kv->GetString( KEYNAME_TEXTURE_GROUP ) );
		bUpdate = true;
	}

	return bUpdate;
}

intp CTextureListPanel::AddListItem( KeyValues *kv )
{
	intp iItem = m_pListPanel->GetItem( kv->GetString( KEYNAME_NAME ) );
	if ( iItem == -1 )
	{
		// Set this so the GetItem() call above can use the key's name (as opposed to the value of its
		// "Name" subkey) to find this texture again.
		kv->SetName( kv->GetString( KEYNAME_NAME ) ); 

		// Add this one.
		iItem = m_pListPanel->AddItem( kv, 0, false, false );
		m_pViewPanel->InvalidateLayout();
	}
	else
	{
		KeyValues *pValues = m_pListPanel->GetItem( iItem );
		bool bNeedUpdate = UpdateDisplayedItem( pValues, kv );

		if( bNeedUpdate )
		{
			m_pListPanel->ApplyItemChanges( iItem );
			m_pViewPanel->Repaint();
		}
	}

	return iItem;
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------

void CTextureListPanel::OnTurnedOn()
{
	if ( g_bRecursiveRequestToShowTextureList )
		return;

	if ( m_pListPanel )
		m_pListPanel->DeleteAllItems();

	if ( CRenderTextureEditor *pRe = m_pViewPanel->GetRenderTxEditor() )
		pRe->Close();

	MakePopup( false, false );
	MoveToFront();
}

void CTextureListPanel::Close()
{
	mat_texture_list_off_f();
}

void CTextureListPanel::EndPaint()
{
	UpdateTotalUsageLabel();
}

void CTextureListPanel::Paint() 
{
	VPROF( "CTextureListPanel::Paint" );

	if ( !m_hFont )
		return;

	struct EndPaint_t
	{
		CTextureListPanel *m_p;
		EndPaint_t( CTextureListPanel *p ) : m_p( p ) {}
		~EndPaint_t()
		{
			m_p->EndPaint();
		}
	} endpaint( this );

	if ( !mat_texture_list.GetBool() )
		return;

	if ( !g_pMaterialSystemDebugTextureInfo->IsDebugTextureListFresh( 1 ) )
		return;

	CSmartTextureKeyValues textureList;
	if ( !textureList.Get() )
		return;

	CRenderTextureEditor *pRte = m_pViewPanel->GetRenderTxEditor();
	if ( ( s_eTxListPanelRequest == TxListPanelRequest::TXR_RUNNING ) &&
		 pRte->IsVisible() )
	{
		KeyValues *kv = nullptr;
		intp iHint = 0;
		pRte->GetDispInfo( kv, iHint );
		if ( kv && iHint )
		{
			KeyValues *plv = ( m_pListPanel->IsValidItemID( iHint ) ? m_pListPanel->GetItem( iHint ) : nullptr );
			if ( plv && V_streq( plv->GetString( KEYNAME_NAME ), kv->GetString( KEYNAME_NAME ) ) )
			{
				KeyValues *pValData = plv->GetFirstValue(), *pValRendered = kv->GetFirstValue();
				for ( ; pValData && pValRendered; pValData = pValData->GetNextValue(), pValRendered = pValRendered->GetNextValue() )
				{
					if ( strcmp( pValData->GetString(), pValRendered->GetString() ) )
						break;
				}
				if ( pValData || pValRendered ) // Difference found
					pRte->SetDispInfo( plv, iHint );
			}
			else
				kv = nullptr;
		}
		
		if ( 0 ) // if ( !kv )
		{
			pRte->Close();
			pRte->SetDispInfo( nullptr, 0 );
		}
	}

	// If we are fetching all textures, then stop loading material system:
	if ( mat_texture_list_all.GetBool() )
	{
		if ( s_eTxListPanelRequest == TxListPanelRequest::TXR_RUNNING )
		{
			mat_texture_list.SetValue( 0 );
			s_eTxListPanelRequest = TxListPanelRequest::TXR_SHOW; // Keep displaying our panel
		}
		else
		{
			s_eTxListPanelRequest = TxListPanelRequest::TXR_RUNNING;
		}
	}
	else
	{
		if ( s_eTxListPanelRequest == TxListPanelRequest::TXR_SHOW )
		{
			// Either first show or turned off "all textures"
			m_pListPanel->RemoveAll();
			m_pViewPanel->InvalidateLayout();
			s_eTxListPanelRequest = TxListPanelRequest::TXR_RUNNING;
			return;
		}
	}

	CBitVec<4096 * 8> itemsTouched;

	// Remove the textures we don't care for
	KeepSpecialKeys( textureList.Get(), m_pSpecialTexs->IsSelected() );

	// If filtering is enabled, then do filtering
	if ( m_pFilteringChk->IsSelected() && m_pFilteringText->GetTextLength() )
	{
		char chFilterString[ MAX_PATH ];
		m_pFilteringText->GetText( chFilterString );
		KeepKeysMatchingFilter( textureList.Get(), chFilterString );
	}

	// If we're to hide mipped, remove anything that isn't marked nomip
	if ( m_pHideMipped->IsSelected() )
	{
		KeepKeysMarkedNoMip( textureList.Get() );
	}

	// Compute the total size of the displayed textures
	int cbTotalDisplayedSizeInBytes = 0;
	
	for ( KeyValues *pCur = textureList.Get()->GetFirstSubKey(); pCur; pCur=pCur->GetNextKey() )
	{
		int sizeInBytes = pCur->GetInt( KEYNAME_SIZE );

		// Accumulate
		cbTotalDisplayedSizeInBytes += sizeInBytes;

		// Factor in frames
		int numCount = pCur->GetInt( "Count" );
		if ( numCount > 1 )
			sizeInBytes *= numCount;

		// Size is in kilobytes.
		int sizeInKilo = ( sizeInBytes + 511 ) / 1024;
		pCur->SetInt( KEYNAME_SIZE, sizeInKilo );

		if ( m_pResolveTexturePath->IsSelected() )
		{
			char chResolveName[ 256 ] = {0}, chResolveNameArg[ 256 ] = {0};
			V_sprintf_safe( chResolveNameArg, "materials/%s.vtf", pCur->GetString( KEYNAME_NAME ) );
			char const *szResolvedName = g_pFileSystem->RelativePathToFullPath_safe( chResolveNameArg, "game", chResolveName );
			if ( szResolvedName )
			{
				pCur->SetString( KEYNAME_PATH, szResolvedName );
			}
		}

		intp iItem = AddListItem( pCur );

		if ( iItem < itemsTouched.GetNumBits() )
			itemsTouched.Set( iItem );
	}

	// Set the displayed size
	m_numDisplayedSizeKB = ( cbTotalDisplayedSizeInBytes + 511 ) / 1024;

	// Now remove from view items that weren't used.
	intp iNext, numRemoved = 0;
	for ( intp iCur=m_pListPanel->FirstItem(); iCur != m_pListPanel->InvalidItemID(); iCur=iNext )
	{
		iNext = m_pListPanel->NextItem( iCur );

		if ( iCur >= itemsTouched.GetNumBits() || !itemsTouched.Get( iCur ) )
		{
			m_pListPanel->RemoveItem( iCur );
			++ numRemoved;
		}
	}

	// Sorting in list panel
	{
		int iPri, iSec;
		bool bAsc;
		m_pListPanel->GetSortColumnEx( iPri, iSec, bAsc );
		iSec = 0; // always secondary sort by name
		m_pListPanel->SetSortColumnEx( iPri, iSec, bAsc );
		m_pListPanel->SortList();
	}

	if ( numRemoved )
	{
		m_pViewPanel->InvalidateLayout();
	}
}



// ------------------------------------------------------------------------------ //
// Global functions.
// ------------------------------------------------------------------------------ //

void VGui_UpdateTextureListPanel()
{
	if ( mat_show_texture_memory_usage.GetBool() )
	{
		con_nprint_t info;
		info.index = 4;
		info.time_to_live = 0.2f;
		info.color[0] = 1;
		info.color[1] = 0.5f;
		info.color[2] = 0;
		info.fixed_width_font = true;

		char kb1[20], kb2[20];
		FmtCommaNumber( kb1, (g_pMaterialSystemDebugTextureInfo->GetTextureMemoryUsed( IDebugTextureInfo::MEMORY_BOUND_LAST_FRAME ) + 511) / 1024 );
		FmtCommaNumber( kb2, (g_pMaterialSystemDebugTextureInfo->GetTextureMemoryUsed( IDebugTextureInfo::MEMORY_TOTAL_LOADED ) + 511) / 1024 );

		Con_NXPrintf( &info, "Texture Memory Usage: %s KiB / %s KiB", kb1, kb2 );
	}

	MatViewOverride::DisplaySelectedTextures();

	g_pMaterialSystemDebugTextureInfo->EnableGetAllTextures( mat_texture_list_all.GetBool() );

	g_pMaterialSystemDebugTextureInfo->EnableDebugTextureList( ( mat_texture_list.GetInt() <= 0 ) ? false : true );

	bool bShouldDrawTxListPanel = g_pTextureListPanel->ShouldDraw();
	if ( g_pTextureListPanel->IsVisible() != bShouldDrawTxListPanel )
	{
		g_pTextureListPanel->SetVisible( bShouldDrawTxListPanel );
		bShouldDrawTxListPanel ? mat_texture_list_on_f() : mat_texture_list_off_f();
	}
}


void CL_CreateTextureListPanel( vgui::Panel *parent )
{
	g_pTextureListPanel = new CTextureListPanel( parent );
}


// dimhotepus: Pair with create.
void CL_DestroyTextureListPanel()
{
	g_pTextureListPanel->MarkForDeletion();
	g_pTextureListPanel = nullptr;
}


CON_COMMAND( mat_texture_save_fonts, "Save all font textures" )
{
	// dimhotepus: This can take a while, put up a waiting cursor.
	const vgui::ScopedSurfaceWaitCursor scopedWaitCursor{vgui::surface()};

	for( int i = 0; i < 8192; i++ )
	{
		char szTextureName[ MAX_PATH ];

		V_sprintf_safe( szTextureName, "__font_page_%d.tga", i );

		if( !materials->IsTextureLoaded( szTextureName ) )
			break;

		ITexture *pMatTexture = materials->FindTexture( szTextureName, "", false );
		if( pMatTexture && !pMatTexture->IsError() )
		{
			bool bRet = SaveTextureImage( szTextureName );
			Msg( "SaveTextureImage( '%s' ): %s\n", szTextureName, bRet ? "succeeded" : "failed" );
		}
	}
}

void mat_texture_list_on_f()
{
	ConVarRef sv_cheats( "sv_cheats" );
	// darkx1us: Do not allow in multiplayer.
	if ( !Host_IsSinglePlayerGame() && sv_cheats.IsValid() && !sv_cheats.GetBool())
		return;

	ConVarRef mat_queue_mode( "mat_queue_mode" );

	if( mat_queue_mode.IsValid() && ( g_nSaveQueueState == INT_MIN ) )
	{
		g_nSaveQueueState = mat_queue_mode.GetInt();
		mat_queue_mode.SetValue( 0 );
	}

	mat_texture_list.SetValue( 1 );
	s_eTxListPanelRequest = TxListPanelRequest::TXR_SHOW;

	g_pTextureListPanel->OnTurnedOn();

	MatViewOverride::RequestSelectNone();

	// On Linux, the mouse gets recentered when it's hidden. So if you bring up the texture list
	//	dialog while the game is running, we need to make sure the mouse is shown. Otherwise it's
	//	very tough to use when your mouse keeps getting recentered.
	if( !g_cursorset && g_pVGuiSurface )
	{
		g_pVGuiSurface->SetCursorAlwaysVisible( true );
		g_cursorset = true;
	}
}
void mat_texture_list_off_f()
{
	mat_texture_list.SetValue( 0 );
	s_eTxListPanelRequest = TxListPanelRequest::TXR_HIDE;

	if( g_cursorset )
	{
		g_pVGuiSurface->SetCursorAlwaysVisible( false );
		g_cursorset = false;
	}

	if( g_nSaveQueueState != INT_MIN )
	{
		ConVarRef mat_queue_mode( "mat_queue_mode" );

		mat_queue_mode.SetValue( g_nSaveQueueState );
		g_nSaveQueueState = INT_MIN;
	}
}


