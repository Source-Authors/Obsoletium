//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//
//===========================================================================//

#ifndef SHADERDEVICEBASE_H
#define SHADERDEVICEBASE_H

#ifdef _WIN32
#pragma once
#endif


#include "togl/rendermechanism.h"
#include "shaderapi/IShaderDevice.h"
#include "IHardwareConfigInternal.h"
#include "bitmap/imageformat.h"
#include "materialsystem/imaterialsystem.h"
#include "hardwareconfig.h"

#include "windows/com_ptr.h"


//-----------------------------------------------------------------------------
// Forward declarations
//-----------------------------------------------------------------------------
class KeyValues;


//-----------------------------------------------------------------------------
// define this if you want to run with NVPERFHUD
//-----------------------------------------------------------------------------
//#define NVPERFHUD 1


//-----------------------------------------------------------------------------
// Uncomment this to activate the reference rasterizer
//-----------------------------------------------------------------------------
//#define USE_REFERENCE_RASTERIZER 1

//-----------------------------------------------------------------------------
// Uncomment to check for -nulldevice on command line and use D3DDEVTYPE_NULLREF.
//-----------------------------------------------------------------------------
#define ENABLE_NULLREF_DEVICE_SUPPORT

//-----------------------------------------------------------------------------
// The Base implementation of the shader device
//-----------------------------------------------------------------------------
class CShaderDeviceMgrBase : public IShaderDeviceMgr
{
public:
	// constructor, destructor
	CShaderDeviceMgrBase();
	virtual ~CShaderDeviceMgrBase();

	// Methods of IAppSystem
	bool Connect( CreateInterfaceFn factory ) override;
	void Disconnect() override;
	void *QueryInterface( const char *pInterfaceName ) override;

	// Methods of IShaderDeviceMgr
	bool GetRecommendedConfigurationInfo( unsigned nAdapter, int nDXLevel, KeyValues *pCongifuration ) override;
	void AddModeChangeCallback( ShaderModeChangeCallbackFunc_t func ) override;
	void RemoveModeChangeCallback( ShaderModeChangeCallbackFunc_t func ) override;

	// Reads in the hardware caps from the dxsupport.cfg file
	void ReadHardwareCaps( HardwareCaps_t &caps, int nDxLevel );

	// Reads in the max + preferred DX support level
	void ReadDXSupportLevels( HardwareCaps_t &caps );

	// Returns the hardware caps for a particular adapter
	const HardwareCaps_t& GetHardwareCaps( unsigned nAdapter ) const;

	// Invokes mode change callbacks
	void InvokeModeChangeCallbacks();

	// Factory to return from SetMode
	static void* ShaderInterfaceFactory( const char *pInterfaceName, int *pReturnCode );

	// Returns only valid dx levels
	int GetClosestActualDXLevel( int nDxLevel ) const;

protected:
	struct AdapterInfo_t
	{
		HardwareCaps_t m_ActualCaps;
	};

private:
	// Reads in the dxsupport.cfg keyvalues
	KeyValues *ReadDXSupportKeyValues();

	// Reads in ConVars + config variables
	void LoadConfig( KeyValues *pKeyValues, KeyValues *pConfiguration );

	// Loads the hardware caps, for cases in which the D3D caps lie or where we need to augment the caps
	void LoadHardwareCaps( KeyValues *pGroup, HardwareCaps_t &caps );

	// Gets the recommended configuration associated with a particular dx level
	bool GetRecommendedConfigurationInfo( unsigned nAdapter, int nDXLevel, int nVendorID, int nDeviceID, KeyValues *pConfiguration );

	// Returns the amount of video memory in bytes for a particular adapter
	virtual size_t GetVidMemBytes( unsigned nAdapter ) const = 0;

	// Looks for override keyvalues in the dxsupport cfg keyvalues
	KeyValues *FindDXLevelSpecificConfig( KeyValues *pKeyValues, int nDxLevel );
	KeyValues *FindDXLevelAndVendorSpecificConfig( KeyValues *pKeyValues, int nDxLevel, int nVendorID );
	KeyValues *FindCPUSpecificConfig( KeyValues *pKeyValues, int nCPUMhz, bool bAMD );
	KeyValues *FindMemorySpecificConfig( KeyValues *pKeyValues, int nSystemRamMB );
	KeyValues *FindVidMemSpecificConfig( KeyValues *pKeyValues, size_t nVideoRamMB );
	KeyValues *FindCardSpecificConfig( KeyValues *pKeyValues, int nVendorID, int nDeviceID );

protected:
	// Stores adapter info for all adapters
	CUtlVector<AdapterInfo_t> m_Adapters;

	// Installed mode change callbacks
	CUtlVector< ShaderModeChangeCallbackFunc_t > m_ModeChangeCallbacks;

	KeyValues *m_pDXSupport;
};


//-----------------------------------------------------------------------------
// The Base implementation of the shader device
//-----------------------------------------------------------------------------
class CShaderDeviceBase : public IShaderDevice
{
public:
	enum IPCMessage_t
	{
		RELEASE_MESSAGE		= 0x5E740DE0,
		REACQUIRE_MESSAGE	= 0x5E740DE1,
		EVICT_MESSAGE		= 0x5E740DE2,
	};

	// Methods of IShaderDevice
public:
	ImageFormat GetBackBufferFormat() const override;
	int StencilBufferBits() const override;
	bool IsAAEnabled() const override;
	bool AddView( void* hWnd ) override;
	void RemoveView( void* hWnd ) override;
	void SetView( void* hWnd ) override;
	void GetWindowSize( int& nWidth, int& nHeight ) const override;

	// Methods exposed to the rest of shader api
	virtual bool InitDevice( void *hWnd, unsigned nAdapter, const ShaderDeviceInfo_t& mode ) = 0;
	virtual void ShutdownDevice() = 0;
	virtual bool IsDeactivated() const = 0;

public:
	// constructor, destructor
	CShaderDeviceBase();
	virtual ~CShaderDeviceBase();

	virtual void OtherAppInitializing( bool ) {}
	virtual void EvictManagedResourcesInternal() {}

	void* GetIPCHWnd();
	void SendIPCMessage( IPCMessage_t message );

protected:
	// IPC communication for multiple shaderapi apps
	void InstallWindowHook( void *hWnd );
	void RemoveWindowHook( void *hWnd );
	void SetCurrentThreadAsOwner();
	void RemoveThreadOwner();
	bool ThreadOwnsDevice() const;

	// Finds a child window
	int  FindView( void* hWnd ) const;

	unsigned m_nAdapter;
	void *m_hWnd;
	void* m_hWndCookie;
	bool m_bInitialized : 1;

	// The current view hwnd
	void* m_ViewHWnd;

	int	m_nWindowWidth;
	int m_nWindowHeight;
	// dimhotepus: Make atomic as multithreaded access.
	std::atomic<ThreadId_t> m_dwThreadId;

	constexpr static inline wchar_t kShaderApiWindowClassName[]{L"shaderdx8"};
};


//-----------------------------------------------------------------------------
// Inline methods
//-----------------------------------------------------------------------------
inline void* CShaderDeviceBase::GetIPCHWnd()
{
	return m_hWndCookie;
}


//-----------------------------------------------------------------------------
// Helper class to reduce code related to shader buffers
//-----------------------------------------------------------------------------
template<typename TShader>
class CShaderBuffer final : public IShaderBuffer
{
public:
	using interface_concept = s1::win::com::com_interface_concept<TShader>;

	CShaderBuffer( s1::win::com::com_ptr<TShader> &&pBlob ) : m_pBlob( std::move(pBlob) ) {}
	~CShaderBuffer() = default;

	size_t GetSize() const override
	{
		return m_pBlob ? m_pBlob->GetBufferSize() : 0;
	}

	const void* GetBits() const override
	{
		return m_pBlob ? m_pBlob->GetBufferPointer() : nullptr;
	}

private:
	s1::win::com::com_ptr<TShader> m_pBlob;
};



//-----------------------------------------------------------------------------
// Video mode changes, the same for every shader API:
//
// One owner per part:
//   * Display mode: the shader API only (exclusive fullscreen through D3D9Ex
//     ResetEx / DXGI).  The engine doesn't call ChangeDisplaySettings on
//     Windows: a second mode switch made the API save the wrong desktop mode.
//   * Window style, size, position, z-order: the engine only (mode change
//     callbacks, CVideoMode_MaterialSystem::AdjustForModeChange).
//   * Swap chain / back buffer size: the shader API.
//
// Order of a mode change:
//   1. Leave exclusive fullscreen when the new mode isn't exclusive.  The API
//      restores the window it saved on entering, so this must come before the
//      engine sizes the window.
//   2. InvokeModeChangeCallbacks: the engine sizes and styles the window.
//   3. Enter exclusive fullscreen or switch its display mode, size buffers,
//      release / reacquire resources.
//
// Mode changes run on the main thread only: the callbacks touch the window,
// VGUI and the HUD.
//-----------------------------------------------------------------------------

// mat_modechange_spew 1: one line per mode change step.
bool IsModeChangeSpewEnabled();

// Prints the window, its monitor and the shader API state for |step|.
void SpewModeChangeStep( const char *api, const char *step, void *hwnd,
						 bool bExclusiveFullscreen, unsigned nBackBufferWidth,
						 unsigned nBackBufferHeight );

// dimhotepus: Current display mode of the |hMonitor| (HMONITOR) from Windows
// display settings, the primary monitor's when |hMonitor| is null or gone.
// Size and integer refresh rate (0 / 0 when Windows reports the default rate),
// |format| as the mode format.  For when the D3D / DXGI query fails (adapter
// or output gone: unplug, dock, display change in progress).  False and
// |pInfo| untouched when Windows has no mode either.  On success
// |pbOfGivenMonitor|, when not null, tells whether the mode is |hMonitor|'s
// (false: the primary monitor's in its place).
[[nodiscard]] bool GetMonitorCurrentDisplayMode( void *hMonitor, ImageFormat format,
												 ShaderDisplayMode_t *pInfo,
												 bool *pbOfGivenMonitor = nullptr );

#endif // SHADERDEVICEBASE_H
