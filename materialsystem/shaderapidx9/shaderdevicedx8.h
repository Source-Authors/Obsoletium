//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//
//===========================================================================//

#ifndef SHADERDEVICEDX8_H
#define SHADERDEVICEDX8_H

#ifdef _WIN32
#pragma once
#endif


#include "shaderdevicebase.h"
#include "shaderapidx8_global.h"
#include "tier1/utlvector.h"

#ifdef _WIN32
#include "windows/com_ptr.h"

#include <atomic>
#endif


// Describes which D3DDEVTYPE to use
#ifndef USE_REFERENCE_RASTERIZER
constexpr inline D3DDEVTYPE DX8_DEVTYPE{D3DDEVTYPE_HAL};
#else
constexpr inline D3DDEVTYPE DX8_DEVTYPE{D3DDEVTYPE_REF};
#endif
    

// PC:    By default, PIX profiling is explicitly disallowed using the D3DPERF_SetOptions(1) API on PC
// Uncomment to use PIX instrumentation:
#if PIX_ENABLE
#define	PIX_INSTRUMENTATION
#endif

#define MAX_PIX_ERRORS		3

#if defined( PIX_INSTRUMENTATION ) && defined ( DX_TO_GL_ABSTRACTION ) && defined( _WIN32 )
typedef int (WINAPI *D3DPERF_BeginEvent_FuncPtr)( D3DCOLOR col, LPCWSTR wszName );
typedef int (WINAPI *D3DPERF_EndEvent_FuncPtr)( void );
typedef void (WINAPI *D3DPERF_SetMarker_FuncPtr)( D3DCOLOR col, LPCWSTR wszName );
typedef void (WINAPI *D3DPERF_SetOptions_FuncPtr)( DWORD dwOptions );
#endif

//-----------------------------------------------------------------------------
// The Base implementation of the shader device
//-----------------------------------------------------------------------------
class CShaderDeviceMgrDx8 final : public CShaderDeviceMgrBase
{
	typedef CShaderDeviceMgrBase BaseClass;

public:
	// dimhotepus: The display format (D3D9's AdapterFormat) the caps checks
	// (ComputeCapsFromD3D and the vendor checks), the mode list and the current
	// mode fallback assume.  A display format has no alpha: the A8R8G8B8 back
	// buffer runs in an X8R8G8B8 display mode.  CShaderDeviceDx8::InitDevice
	// reads the desktop's live format (m_AdapterFormat) and warns when it
	// differs from this one.
	static constexpr inline D3DFORMAT m_AdapterImageFormat = D3DFMT_X8R8G8B8;

	// constructor, destructor
	CShaderDeviceMgrDx8();
	~CShaderDeviceMgrDx8();

	// Methods of IAppSystem
	bool Connect( CreateInterfaceFn factory ) override;
	void Disconnect() override;
	InitReturnVal_t Init() override;
	void Shutdown() override;

	// Methods of IShaderDevice
	unsigned	 GetAdapterCount() const override;
	void GetAdapterInfo( unsigned adapter, MaterialAdapterInfo_t& info ) const override;
	unsigned	 GetModeCount( unsigned nAdapter ) const override;
	void GetModeInfo( ShaderDisplayMode_t* pInfo, unsigned nAdapter, unsigned mode ) const override;
	void GetCurrentModeInfo( ShaderDisplayMode_t* pInfo, unsigned nAdapter ) const override;
	bool SetAdapter( unsigned nAdapter, int nFlags ) override;
	CreateInterfaceFn SetMode( void *hWnd, unsigned nAdapter, const ShaderDeviceInfo_t& mode ) override;

	// Determines hardware caps from D3D
	bool ComputeCapsFromD3D( HardwareCaps_t *pCaps, unsigned nAdapter );

	// Forces caps to a specific dx level
	void ForceCapsToDXLevel( HardwareCaps_t *pCaps, int nDxLevel, const HardwareCaps_t &actualCaps );

	// Validates the mode...
	bool ValidateMode( unsigned nAdapter, const ShaderDeviceInfo_t &info ) const;

	// Returns the amount of video memory in bytes for a particular adapter
	[[nodiscard]] size_t GetVidMemBytes( unsigned nAdapter ) const override;

	// dimhotepus: Describes the renderer.
	void GetRendererInfo( RendererInfo_t &info ) const override;

	FORCEINLINE IDirect3D9Ex *D3D() const
	{ 
		return m_pD3D;
	}

#if defined( PIX_INSTRUMENTATION ) && defined ( DX_TO_GL_ABSTRACTION ) && defined( _WIN32 )
	HMODULE m_hD3D9;
	D3DPERF_BeginEvent_FuncPtr m_pBeginEvent;
	D3DPERF_EndEvent_FuncPtr m_pEndEvent;
	D3DPERF_SetMarker_FuncPtr m_pSetMarker;
	D3DPERF_SetOptions_FuncPtr m_pSetOptions;
#endif

protected:
	// Determine capabilities
	bool DetermineHardwareCaps( );

private:
	// Initialize adapter information
	bool InitGpuInfo();

	// Code to detect support for texture border mode (not a simple caps check)
	void CheckBorderColorSupport( HardwareCaps_t *pCaps, unsigned nAdapter );

	// Vendor-dependent code to detect support for various flavors of shadow mapping
	void CheckVendorDependentShadowMappingSupport( HardwareCaps_t *pCaps, unsigned nAdapter );

	// Vendor-dependent code to detect Alpha To Coverage Backdoors
	void CheckVendorDependentAlphaToCoverage( HardwareCaps_t *pCaps, unsigned nAdapter );

	// Compute the effective DX support level based on all the other caps
	void ComputeDXSupportLevel( HardwareCaps_t &caps );

	// Used to enumerate adapters, attach to windows
	s1::win::com::com_ptr<IDirect3D9Ex> m_pD3D;

	bool m_bObeyDxCommandlineOverride : 1;
	bool m_bAdapterInfoIntialized : 1;

	// D3D adapter scanline ordering used to enum adapters.
	static constexpr inline D3DSCANLINEORDERING m_AdapterEnumScanlineOrdering = D3DSCANLINEORDERING_UNKNOWN;
};

static_assert( CShaderDeviceMgrDx8::m_AdapterImageFormat == D3DFMT_X8R8G8B8 ||
	CShaderDeviceMgrDx8::m_AdapterImageFormat == D3DFMT_R5G6B5 ||
	CShaderDeviceMgrDx8::m_AdapterImageFormat == D3DFMT_X1R5G5B5,
	"D3D9's AdapterFormat is a display format, without alpha (A8R8G8B8 is a back buffer format only)." );

extern CShaderDeviceMgrDx8* g_pShaderDeviceMgrDx8;


//-----------------------------------------------------------------------------
// IDirect3D accessor
//-----------------------------------------------------------------------------
inline IDirect3D9Ex* D3D()  
{
	return g_pShaderDeviceMgrDx8->D3D();
}

#define NUM_FRAME_SYNC_QUERIES 2
#define NUM_FRAME_SYNC_FRAMES_LATENCY 0

//-----------------------------------------------------------------------------
// The Dx8implementation of the shader device
//-----------------------------------------------------------------------------
class CShaderDeviceDx8 : public CShaderDeviceBase
{
	// Methods of IShaderDevice
public:
	bool IsUsingGraphics() const override;
	ImageFormat GetBackBufferFormat() const override;
	void GetBackBufferDimensions( int& width, int& height ) const override;
	void Present() override;
	IShaderBuffer* CompileShader( const char *pProgram, size_t nBufLen, const char *pShaderVersion ) override;
	VertexShaderHandle_t CreateVertexShader( IShaderBuffer *pBuffer ) override;
	void DestroyVertexShader( VertexShaderHandle_t hShader ) override;
	GeometryShaderHandle_t CreateGeometryShader( IShaderBuffer* pShaderBuffer ) override;
	void DestroyGeometryShader( GeometryShaderHandle_t hShader ) override;
	PixelShaderHandle_t CreatePixelShader( IShaderBuffer* pShaderBuffer ) override;
	void DestroyPixelShader( PixelShaderHandle_t hShader ) override;
	void ReleaseResources() override;
	void ReacquireResources() override;
	IMesh* CreateStaticMesh( VertexFormat_t format, const char *pBudgetGroup, IMaterial * pMaterial = NULL ) override;
	void DestroyStaticMesh( IMesh* mesh ) override;
	IVertexBuffer *CreateVertexBuffer( ShaderBufferType_t type, VertexFormat_t fmt, int nVertexCount, const char *pBudgetGroup ) override;
	void DestroyVertexBuffer( IVertexBuffer *pVertexBuffer ) override;
	IIndexBuffer *CreateIndexBuffer( ShaderBufferType_t bufferType, MaterialIndexFormat_t fmt, int nIndexCount, const char *pBudgetGroup ) override;
	void DestroyIndexBuffer( IIndexBuffer *pIndexBuffer ) override;
	IVertexBuffer *GetDynamicVertexBuffer( int nStreamID, VertexFormat_t vertexFormat, bool bBuffered = true ) override;
	IIndexBuffer *GetDynamicIndexBuffer( MaterialIndexFormat_t fmt, bool bBuffered = true ) override;
	void SetHardwareGammaRamp( float fGamma, float fGammaTVRangeMin, float fGammaTVRangeMax, float fGammaTVExponent, bool bTVEnabled ) override;
	void SpewDriverInfo() const override;
	unsigned GetCurrentAdapter() const override;
	void EnableNonInteractiveMode( MaterialNonInteractiveMode_t mode, ShaderNonInteractiveInfo_t *pInfo = NULL ) override;
	void RefreshFrontBufferNonInteractive() override;
	const char *GetDisplayDeviceName() override; 

	// Alternative method for ib/vs
	// NOTE: If this works, remove GetDynamicVertexBuffer/IndexBuffer

	// Methods of CShaderDeviceBase
public:
	bool InitDevice( void* hWnd, unsigned nAdapter, const ShaderDeviceInfo_t &info ) override;
	void ShutdownDevice() override;
	bool IsDeactivated() const override;
	// dimhotepus: Deactivated except by occlusion: resources can be created,
	// filled and uploaded.  D3D9Ex resources stay valid while the window is
	// occluded, only rendering is skipped then (IsDeactivated).
	[[nodiscard]] bool IsDeviceUnusable() const;

	// Other public methods
public:
	// constructor, destructor
	CShaderDeviceDx8();
	virtual ~CShaderDeviceDx8();

	// Call this when another app is initializing or finished initializing
	void OtherAppInitializing( bool initializing ) override;
	
	// This handles any events queued because they were called outside of the owning thread
	void HandleThreadEvent( uint32 threadEvent ) override;

	IDirect3DDevice9Ex* D3D9Device() { return m_d3d9_device_ex; }

protected:
	enum DeviceState_t
	{
		DEVICE_STATE_OK = 0,
		DEVICE_STATE_OTHER_APP_INIT,
		DEVICE_STATE_LOST_DEVICE,
		// dimhotepus: Handle D3DERR_DEVICEHUNG.
		DEVICE_STATE_HUNG_DEVICE,
		// dimhotepus: Handle D3DERR_OUTOFVIDEOMEMORY.
		DEVICE_STATE_OUT_OF_GPU_MEMORY,
		// dimhotepus: Handle S_PRESENT_MODE_CHANGED.
		DEVICE_STATE_DISPLAY_MODE_CHANGED,
		DEVICE_STATE_NEEDS_RESET,
	};

protected:
	// Creates the D3D Device
	bool CreateD3DDevice( void* pHWnd, unsigned nAdapter, const ShaderDeviceInfo_t &info );

	// Actually creates the D3D Device once the present parameters are set up
	s1::win::com::com_ptr<IDirect3DDevice9Ex> InvokeCreateDevice( void* hWnd, unsigned nAdapter, DWORD deviceCreationFlags );

	// Checks for CreateQuery support
	void DetectQuerySupport( IDirect3DDevice9* pD3DDevice );

	// Computes the presentation parameters
	void SetPresentParameters( void* hWnd, unsigned nAdapter, const ShaderDeviceInfo_t &info );

	// Computes the supersample flags
	D3DMULTISAMPLE_TYPE ComputeMultisampleType( int nSampleCount );

	// Computes display mode from presentation parameters.
	[[nodiscard]] static D3DDISPLAYMODEEX GetFullScreenDisplayModeFromPresentParameters(const D3DPRESENT_PARAMETERS &paramters);

	// Is the device active?
	bool IsActive() const;

	// Try to reset the device, returned true if it succeeded
	bool TryDeviceReset( DeviceState_t deviceState );

	// dimhotepus: Purges unreferenced materials before the resources are released,
	// on the main thread only (see the definition).
	void UncacheUnusedMaterialsBeforeRelease();

	// dimhotepus: SetMode releases the resources before it shuts the device down
	// and reacquires them once the new device works.  A failed SetMode left them
	// released with no device, and the next SetMode, seeing no device, never
	// reacquired them: its device stayed deactivated.  These remember the owed
	// reacquire across failed SetMode calls.  bDeviceInUse is each SetMode's own
	// release test: IsActive() for the shader API one, g_pShaderDevice for the
	// device manager one (set by SetAdapter before the first mode set too).
	void ReleaseResourcesForSetMode( bool bDeviceInUse );
	void ReacquireResourcesAfterSetMode();

	// Queue up the fact that the device was lost
	void MarkDeviceLost();

	// Queue up the fact that the device was hung
	void MarkDeviceHung();
	
	// Queue up the fact that the device was out of GPU memory.
	void MarkDeviceOutOfGpuMemory();

	// Queue up the fact that the display mode changed and device need to adjust.
	void MarkDeviceDisplayModeChange();

	// Deals with lost or hung or out of GPU memory devices or desktop mode changes.
	void CheckDeviceState( bool bOtherAppInitializing );

	// Describe device state.
	[[maybe_unused]] static const char *GetDeviceStateDescription( DeviceState_t state ); 

	// Changes the window size
	bool ResizeWindow( const ShaderDeviceInfo_t &info );

	// Invoke display mode change callbacks.
	void NotifyDisplayModeChange();
	
	// Handle presentation area occlusion.
	bool IsPresentOccluded();
	void MarkPresentOccluded();
	// Handle desktop display mode change (ex. resolution or DPI change).
	void HandlePresentModeChange();

	void BeginPresent();
	void EndPresent();

	// Deals with the frame synching object
	void AllocFrameSyncObjects( void );
	void FreeFrameSyncObjects( void );

	// Alloc and free objects that are necessary for frame syncing
	void AllocFrameSyncTextureObject();
	void FreeFrameSyncTextureObject();

	// Alloc and free objects necessary for noninteractive frame refresh on the x360
	bool AllocNonInteractiveRefreshObjects();
	void FreeNonInteractiveRefreshObjects();

	// FIXME: This is for backward compat; I still haven't solved a way of decoupling this
	virtual bool OnAdapterSet() = 0;
	virtual void ResetRenderState( bool bFullReset = true ) = 0;

	// Resolves the multisampled back buffer into the swap chain before it is presented
	virtual void ResolveBackBuffer() = 0;

	// RaphaelIT7: The multisample type the back buffer is rendered with.
	D3DMULTISAMPLE_TYPE GetBackBufferMultiSampleType() const
	{
		return m_ResolveMultiSampleType != D3DMULTISAMPLE_NONE ? m_ResolveMultiSampleType : m_PresentParameters.MultiSampleType;
	}

	void ReacquireResourcesInternal( bool bResetState = false, bool bForceReacquire = false, char const *pszForceReason = NULL );

#ifdef DX_TO_GL_ABSTRACTION
public:
	virtual void DoStartupShaderPreloading( void );
protected:
#endif

	s1::win::com::com_ptr<IDirect3DDevice9Ex> m_d3d9_device_ex;

	UINT				  m_DisplayAdapter;
	D3DDEVTYPE			  m_DeviceType;

	D3DPRESENT_PARAMETERS m_PresentParameters;
	// RaphaelIT7: Add resolved MSAA parameter to support MSAA on FLIPEX.
	D3DMULTISAMPLE_TYPE	  m_ResolveMultiSampleType = D3DMULTISAMPLE_NONE;
	DWORD				  m_ResolveMultiSampleQuality = 0;
	ImageFormat			  m_AdapterFormat;

	// Mode info
	int					m_DeviceSupportsCreateQuery;

	ShaderDeviceInfo_t	m_PendingVideoModeChangeConfig;
	// dimhotepus: Written on the device thread, read on any (IsDeactivated).
	std::atomic<DeviceState_t>	m_DeviceState;

	// dimhotepus: Flags written by more than one thread (main and material queue /
	// device thread) are atomics.  They were bit fields sharing one memory
	// location, so a write to one could overwrite a concurrent write to another
	// (like a "device lost" from an occlusion query on the main thread).
	std::atomic_bool	m_bOtherAppInitializing;
	// D3DERR_DEVICELOST support handling support.
	std::atomic_bool	m_bQueuedDeviceLost;
	// dimhotepus: Add D3DERR_DEVICEHUNG handling support.
	std::atomic_bool	m_bQueuedDeviceHung;
	// dimhotepus: Add D3DERR_OUTOFVIDEOMEMORY handling support. Similar to D3DERR_DEVICEHUNG + try to free GPU memory.
	std::atomic_bool	m_bQueuedDeviceOutOfGpuMemory;
	// dimhotepus: Add S_PRESENT_MODE_CHANGED handling support.
	std::atomic_bool	m_bQueuedDeviceDisplayModeChange;
	// dimhotepus: Add S_PRESENT_OCCLUDED handling support.
	std::atomic_bool	m_bRenderingOccluded;
	std::atomic_bool	m_bPendingVideoModeChange;
	std::atomic_bool	m_bResourcesReleased;
	// Written on device creation only.
	bool				m_IsResizing;
	bool				m_bUsingStencil;

	// dimhotepus: The GPU was reset (TDR) or the device lost / hung / removed.  All
	// D3DPOOL_DEFAULT buffers must be freed before ResetEx.  Set from any thread
	// (occlusion queries run on the main one), so not a bit field sharing a
	// memory location with the flags above.
	std::atomic_bool	m_bAdapterReset;
	// dimhotepus: The adapter reset was simulated by mat_forcelostdevice / mat_forcehungdevice.
	// Device thread only.
	bool				m_bAdapterResetSimulated;
	// dimhotepus: Static buffers were freed for the adapter reset and must be restored.
	// Device thread only.
	bool				m_bDeviceBuffersReleased;

	// dimhotepus: ResetEx in ResizeWindow failed, resources stay released until
	// TryDeviceReset succeeds.  Device thread only.
	bool				m_bResizeResetFailed;

	// dimhotepus: CheckDeviceState left OK on a thread that cannot release the
	// resources (render thread in queued mode): purge unreferenced materials when
	// the main thread handles SHADER_THREAD_RELEASE_RESOURCES.
	std::atomic_bool	m_bUncacheMaterialsOnRelease;

	// dimhotepus: A SetMode released the resources and no SetMode succeeded since:
	// the next successful one reacquires them.  SetMode (main thread) only.
	bool				m_bSetModeReacquirePending;

	// dimhotepus: When ResetEx started to fail while foreground after an adapter
	// reset or a failed ResizeWindow, 0 if not.
	double				m_flAdapterResetFailStart;
	// dimhotepus: Times of the last real GPU reset recoveries, 0 if empty.
	double				m_flAdapterResetTimes[3];

	// amount of stencil variation we have available
	int					m_iStencilBufferBits;

	// Frame sync objects
	s1::win::com::com_ptr<IDirect3DQuery9> m_pFrameSyncQueryObject[NUM_FRAME_SYNC_QUERIES];
	bool				m_bQueryIssued[NUM_FRAME_SYNC_QUERIES];
	int					m_currentSyncQuery;
	s1::win::com::com_ptr<IDirect3DTexture9> m_pFrameSyncTexture;

	CUtlString			m_sDisplayDeviceName;

	friend class CShaderDeviceMgrDx8;

	// This is holding the number of ReleaseResources calls queued up,
	// for every ReleaseResources call there should be a matching call to
	// ReacquireResources, only the last top-level ReacquireResources will
	// have effect. Nested ReleaseResources calls are bugs.
	// dimhotepus: Written on the device thread, read on any (IsDeactivated).
	std::atomic_int	m_numReleaseResourcesRefCount;

#ifdef DEBUG
	// dimhotepus: Some DirectX API calls require to be performed on the same
	// thread as device created.
	ThreadId_t m_createDeviceThreadId;
#endif
};


//-----------------------------------------------------------------------------
// Globals
//-----------------------------------------------------------------------------
extern CShaderDeviceDx8* g_pShaderDeviceDx8;
FORCEINLINE IDirect3DDevice9Ex* Dx9Device()
{
	return g_pShaderDeviceDx8->D3D9Device();
}

//-----------------------------------------------------------------------------
// Inline methods
//-----------------------------------------------------------------------------
FORCEINLINE bool CShaderDeviceDx8::IsActive() const
{
	return Dx9Device() != nullptr;
}

FORCEINLINE bool CShaderDeviceDx8::IsDeviceUnusable() const
{
	return m_DeviceState != DEVICE_STATE_OK ||
		m_bQueuedDeviceLost ||
		m_bQueuedDeviceHung ||
		m_bQueuedDeviceOutOfGpuMemory ||
		m_numReleaseResourcesRefCount;
}

// used to determine if we're deactivated
FORCEINLINE bool CShaderDeviceDx8::IsDeactivated() const 
{ 
	// dimhotepus: Occlusion only skips rendering, see IsDeviceUnusable.
	return IsDeviceUnusable() || m_bRenderingOccluded;
}


#endif // SHADERDEVICEDX8_H
