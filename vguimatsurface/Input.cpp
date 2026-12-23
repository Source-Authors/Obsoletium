//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Implementation of the VGUI ISurface interface using the 
// material system to implement it
//
//===========================================================================//

#if defined( WIN32 ) && !defined( _X360 )
#include "winlite.h"

#include <windowsx.h>
#include <hidusage.h>
#include <imm.h>
#endif
#include "inputsystem/iinputsystem.h"
#include "tier2/tier2.h"
#include "Input.h"
#include "vguimatsurface.h"
#include "../vgui2/src/VPanel.h"
#include "vgui/KeyCode.h"
#include "vgui/MouseCode.h"
#include "vgui/IVGui.h"
#include "vgui/IPanel.h"
#include "vgui/ISurface.h"
#include "vgui/IClientPanel.h"
#include "inputsystem/ButtonCode.h"
#include "Cursor.h"
#include "tier0/dbg.h"
#include "../vgui2/src/vgui_key_translation.h"
#include "vgui/IInputInternal.h"
#include "tier0/icommandline.h"
#ifdef _X360
#include "xbox/xbox_win32stubs.h"
#endif

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

using namespace vgui;

//-----------------------------------------------------------------------------
// Vgui input events
//-----------------------------------------------------------------------------
enum VguiInputEventType_t
{
	IE_Close = IE_FirstVguiEvent,
	IE_LocateMouseClick,
	IE_SetCursor,
	IE_KeyTyped,
	IE_KeyCodeTyped,
	IE_InputLanguageChanged,
	IE_IMESetWindow,
	IE_IMEStartComposition,
	IE_IMEComposition,
	IE_IMEEndComposition,
	IE_IMEShowCandidates,
	IE_IMEChangeCandidates,
	IE_IMECloseCandidates,
	IE_IMERecomputeModes,
};

void InitInput()
{
	EnableInput( true );
}


static bool s_bInputEnabled = true;
#ifdef WIN32
//-----------------------------------------------------------------------------
// Translates actual keys into VGUI ids
//-----------------------------------------------------------------------------
static WNDPROC s_ChainedWindowProc = NULL;
extern HWND thisWindow;


//-----------------------------------------------------------------------------
// Initializes the input system
//-----------------------------------------------------------------------------

static HWND s_hLastHWnd = nullptr;
// dimhotepus: Use raw mouse input.
static bool s_bRawInputSupported = false;
// dimhotepus: True only if we registered raw mouse ourselves (inputsystem may own it).
static bool s_bRawInputRegisteredByUs = false;
static bool s_bIMEComposing = false;

// dimhotepus: Get window cursor position.
static POINT GetWindowCursorPos( HWND window )
{
	Assert( window );

	POINT cursorPos;
	GetCursorPos( &cursorPos );
	ScreenToClient( window, &cursorPos );

	return cursorPos;
}

//-----------------------------------------------------------------------------
// Handles input messages
//-----------------------------------------------------------------------------
static LRESULT CALLBACK MatSurfaceWindowProc( HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam )
{
	if ( !s_bInputEnabled )
		goto chainWndProc;

	InputEvent_t event;
	BitwiseClear( event );
	event.m_nTick = g_pInputSystem->GetPollTick();

	if ( hwnd != s_hLastHWnd )
	{
		s_hLastHWnd = hwnd;
		event.m_nType = IE_IMESetWindow;
#ifdef PLATFORM_64BITS
		event.m_nData = static_cast<int>((reinterpret_cast<intp>(s_hLastHWnd) >> 32) & 0xFFFFFFFF);
#endif
		event.m_nData2 = static_cast<int>((reinterpret_cast<intp>(s_hLastHWnd)) & 0xFFFFFFFF);
		g_pInputSystem->PostUserEvent( event );
	}

	switch(uMsg)
	{
	case WM_QUIT:
		// According to windows docs, WM_QUIT should never be passed to wndprocs 
		Assert( 0 );
		break;

	case WM_CLOSE:
		// Handle close messages
		{
			LONG_PTR wndProc = GetWindowLongPtrW( hwnd, GWLP_WNDPROC );
			if ( wndProc == (LONG_PTR)MatSurfaceWindowProc )
			{
				event.m_nType = IE_Close;
				g_pInputSystem->PostUserEvent( event );
			}
		}
		return 0;

	case WM_INPUT:
		{
			// dimhotepus: Use raw mouse input to read mouse buttons for performance.
			// Only foreground input: RIM_INPUTSINK is input while in background (clicks in other apps).
			if ( s_bRawInputSupported && wParam == RIM_INPUT )
			{
				UINT bufferSize{ sizeof(RAWINPUT) };
				alignas(RAWINPUT) BYTE buffer[sizeof(RAWINPUT)];

				const auto hInput = reinterpret_cast<HRAWINPUT>( lParam );
				if ( UINT_MAX != GetRawInputData(hInput, RID_INPUT, buffer, &bufferSize, sizeof(RAWINPUTHEADER)) )
				{
					const auto* raw = reinterpret_cast<RAWINPUT*>( buffer );
					if ( raw->header.dwType == RIM_TYPEMOUSE )
					{
						constexpr USHORT kButtonMask =
							RI_MOUSE_BUTTON_1_DOWN | RI_MOUSE_BUTTON_1_UP |
							RI_MOUSE_BUTTON_2_DOWN | RI_MOUSE_BUTTON_2_UP |
							RI_MOUSE_BUTTON_3_DOWN | RI_MOUSE_BUTTON_3_UP |
							RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_4_UP |
							RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_BUTTON_5_UP;
						// Buttons only, ignore vertical / horizontal wheel.
						if ( raw->data.mouse.usButtonFlags & kButtonMask )
						{
							POINT cursorPos = GetWindowCursorPos( hwnd );
							event.m_nType = IE_LocateMouseClick;
							event.m_nData = (int)cursorPos.x;
							event.m_nData2 = (int)cursorPos.y;
							g_pInputSystem->PostUserEvent( event );
						}
					}
				}
			}

			if ( wParam == RIM_INPUT && !s_ChainedWindowProc )
			{
				// dimhotepus: Input occurred while the application was in the foreground.
				// The application must call DefWindowProc so the system can perform cleanup.
				// If no chained proc which should handle this, than do.
				return DefWindowProc( hwnd, uMsg, wParam, lParam );
			}
		}
		break;

	// All mouse messages need to mark where the click occurred before chaining down
	case WM_LBUTTONDOWN:
	case WM_RBUTTONDOWN:
	case WM_MBUTTONDOWN:
	case WM_XBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_RBUTTONUP:
	case WM_MBUTTONUP:
	case WM_XBUTTONUP:
	case WM_LBUTTONDBLCLK:
	case WM_RBUTTONDBLCLK:
	case WM_MBUTTONDBLCLK:
	case WM_XBUTTONDBLCLK:
		// dimhotepus: Raw input mouse buttons support.
		if ( !s_bRawInputSupported )
		{
			event.m_nType = IE_LocateMouseClick;
			// dimhotepus: LOWORD -> GET_X_LPARAM, HIWORD -> GET_Y_LPARAM
			event.m_nData = GET_X_LPARAM(lParam);
			event.m_nData2 = GET_Y_LPARAM(lParam);
			g_pInputSystem->PostUserEvent( event );
		}
		break;

	case WM_SETCURSOR:
		event.m_nType = IE_SetCursor;
		g_pInputSystem->PostUserEvent( event );
		break;

	case WM_XCONTROLLER_KEY:
		break;

	// Need to deal with key repeat for keydown since inputsystem doesn't
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
		{
			// First have to insert the edge case event
			LRESULT nRetVal = 0;
			if ( s_ChainedWindowProc )
			{
				nRetVal = CallWindowProcW( s_ChainedWindowProc, hwnd, uMsg, wParam, lParam );
			}

			int nKeyRepeat = LOWORD( lParam );
			for ( int i = 0; i < nKeyRepeat; ++i )
			{
				event.m_nType = IE_KeyCodeTyped;
				event.m_nData = KeyCode_VirtualKeyToVGUI( static_cast<int>( wParam ) );
				g_pInputSystem->PostUserEvent( event );
			}

			return nRetVal;
		}

	case WM_SYSCHAR:
	case WM_CHAR:
		if ( !s_bIMEComposing )
		{
			event.m_nType = IE_KeyTyped;
			event.m_nData = (int)wParam;
			g_pInputSystem->PostUserEvent( event );
		}
		break;

	case WM_INPUTLANGCHANGE:
		event.m_nType = IE_InputLanguageChanged;
		g_pInputSystem->PostUserEvent( event );
		break;

	case WM_IME_STARTCOMPOSITION:
		s_bIMEComposing = true;
		event.m_nType = IE_IMEStartComposition;
		g_pInputSystem->PostUserEvent( event );
		return TRUE;

	case WM_IME_COMPOSITION:
		event.m_nType = IE_IMEComposition;
		event.m_nData = (int)lParam;
		g_pInputSystem->PostUserEvent( event );
		return TRUE;

	case WM_IME_ENDCOMPOSITION:
		s_bIMEComposing = false;
		event.m_nType = IE_IMEEndComposition;
		g_pInputSystem->PostUserEvent( event );
		return TRUE;

	case WM_IME_NOTIFY:
		{
			switch (wParam)
			{
			default:
				break;

			case IMN_PRIVATE:  // Chinese Traditional IMN_PRIVATE...
				break; 

			case IMN_OPENCANDIDATE:
				event.m_nType = IE_IMEShowCandidates;
				g_pInputSystem->PostUserEvent( event );
				return 1;

			case IMN_CHANGECANDIDATE:
				event.m_nType = IE_IMEChangeCandidates;
				g_pInputSystem->PostUserEvent( event );
				return 0;

			case IMN_CLOSECANDIDATE:
				event.m_nType = IE_IMECloseCandidates;
				g_pInputSystem->PostUserEvent( event );
				break;

			// To detect the change of IME mode, or the toggling of Japanese IME 
			case IMN_SETCONVERSIONMODE:
			case IMN_SETSENTENCEMODE:
			case IMN_SETOPENSTATUS:   
				event.m_nType = IE_IMERecomputeModes;
				g_pInputSystem->PostUserEvent( event );
				if ( wParam == IMN_SETOPENSTATUS )
					return 0;
				break;

			case IMN_CLOSESTATUSWINDOW:   
			case IMN_GUIDELINE:   
			case IMN_OPENSTATUSWINDOW:   
			case IMN_SETCANDIDATEPOS:   
			case IMN_SETCOMPOSITIONFONT:   
			case IMN_SETCOMPOSITIONWINDOW:   
			case IMN_SETSTATUSWINDOWPOS:   
				break;
			}
			// dimhotepus: Add missed break.
			break;
		}

	case WM_IME_SETCONTEXT:
		// We draw all IME windows ourselves
		lParam &= ~ISC_SHOWUICOMPOSITIONWINDOW;
		lParam &= ~ISC_SHOWUIGUIDELINE;
		lParam &= ~ISC_SHOWUIALLCANDIDATEWINDOW;
		break;

	case WM_IME_CHAR:
		// We need to process this message so that the IME doesn't double convert the unicode IME characters into garbage characters and post
		//  them to our window... (get ? marks after text entry ).
		return 0;
	}

chainWndProc:
	if ( s_ChainedWindowProc )
		return CallWindowProcW( s_ChainedWindowProc, hwnd, uMsg, wParam, lParam );

	// This means the application is driving the messages (calling our window procedure manually)
	// rather than us hooking their window procedure. The engine needs to do this in order for VCR 
	// mode to play back properly.
	return 0;	
}

#endif


//-----------------------------------------------------------------------------
// Enables/disables input (enabled by default)
//-----------------------------------------------------------------------------
void EnableInput( bool bEnable )
{
#if 0 // #ifdef BENCHMARK
	s_bInputEnabled = false;
#else
	s_bInputEnabled = bEnable;
#endif
}


#ifdef WIN32
#if defined( PLATFORM_WINDOWS_PC ) && !defined( USE_SDL )
// dimhotepus: Is raw mouse already registered for this window (inputsystem does it)?
static bool IsRawMouseRegisteredFor( HWND hwnd )
{
	RAWINPUTDEVICE devices[16];
	UINT count = static_cast<UINT>( std::size( devices ) );
	const UINT n = GetRegisteredRawInputDevices( devices, &count, sizeof( devices[0] ) );
	if ( n == static_cast<UINT>( -1 ) )
		return false;

	for ( UINT i = 0; i < n; ++i )
	{
		if ( devices[i].usUsagePage == HID_USAGE_PAGE_GENERIC &&
			 devices[i].usUsage == HID_USAGE_GENERIC_MOUSE &&
			 devices[i].hwndTarget == hwnd )
		{
			return true;
		}
	}

	return false;
}
#endif

//-----------------------------------------------------------------------------
// Hooks input listening up to a window
//-----------------------------------------------------------------------------
void InputAttachToWindow(void *hwnd)
{
#if !defined( USE_SDL )
	s_ChainedWindowProc = (WNDPROC)GetWindowLongPtrW( (HWND)hwnd, GWLP_WNDPROC );
	SetWindowLongPtrW( (HWND)hwnd, GWLP_WNDPROC, (LONG_PTR)MatSurfaceWindowProc );

#if defined( PLATFORM_WINDOWS_PC ) && !defined( USE_SDL )
	// dimhotepus: Read raw mouse input. Reuse inputsystem registration if present:
	// registration is per process, re-registering overwrites it and our RIDEV_REMOVE
	// on detach would remove it for inputsystem too.
	if ( IsRawMouseRegisteredFor( static_cast<HWND>( hwnd ) ) )
	{
		s_bRawInputSupported = true;
		s_bRawInputRegisteredByUs = false;
	}
	else
	{
		RAWINPUTDEVICE Rid[1];
		Rid[0].usUsagePage = HID_USAGE_PAGE_GENERIC;
		Rid[0].usUsage = HID_USAGE_GENERIC_MOUSE;
		// Foreground only.
		Rid[0].dwFlags = 0;
		Rid[0].hwndTarget = static_cast<HWND>( hwnd );
		s_bRawInputSupported = !!RegisterRawInputDevices(Rid, std::size(Rid), sizeof(Rid[0]));
		s_bRawInputRegisteredByUs = s_bRawInputSupported;
		Assert(s_bRawInputSupported);
	}
#endif
#endif
}

void InputDetachFromWindow(void *hwnd)
{
	if (!hwnd)
		return;
	if ( s_ChainedWindowProc )
	{
#if defined( PLATFORM_WINDOWS_PC ) && !defined( USE_SDL )
		// dimhotepus: Unregister read raw mouse input.
		if ( s_bRawInputSupported )
		{
			// Only unregister what we registered, inputsystem owns its registration.
			if ( s_bRawInputRegisteredByUs )
			{
				// unregister raw mouse input
				RAWINPUTDEVICE Rid[1];
				Rid[0].usUsagePage = HID_USAGE_PAGE_GENERIC;
				Rid[0].usUsage = HID_USAGE_GENERIC_MOUSE;
				Rid[0].dwFlags = RIDEV_REMOVE;
				// RegisterRawInputDevices requires nullptr window when RIDEV_REMOVE.
				Rid[0].hwndTarget = nullptr;
				[[maybe_unused]] const bool is_succeeded{!!RegisterRawInputDevices(Rid, std::size(Rid), sizeof(Rid[0]))};
				Assert(is_succeeded);
			}

			s_bRawInputSupported = false;
			s_bRawInputRegisteredByUs = false;
		}
#endif

		SetWindowLongPtrW( (HWND)hwnd, GWLP_WNDPROC, (LONG_PTR) s_ChainedWindowProc );
		s_ChainedWindowProc = NULL;
	}
}
#else
void InputAttachToWindow(void *hwnd)
{
#if !defined( OSX ) && !defined( LINUX )
	if ( hwnd && !HushAsserts() )
	{
		// under OSX we use the Cocoa mgr to route events rather than hooking winprocs
		// and under Linux we use SDL
		AssertMsg( false, "Implement me" );
	}
#endif
}

void InputDetachFromWindow(void *hwnd)
{
#if !defined( OSX ) && !defined( LINUX )
	if ( hwnd && !HushAsserts() )
	{
		// under OSX we use the Cocoa mgr to route events rather than hooking winprocs
		// and under Linux we use SDL
		AssertMsg( false, "Implement me" );
	}
#endif
}
#endif


//-----------------------------------------------------------------------------
// Converts an input system button code to a vgui key code
// FIXME: Remove notion of vgui::KeyCode + vgui::MouseCode altogether
//-----------------------------------------------------------------------------
static vgui::KeyCode ButtonCodeToKeyCode( ButtonCode_t buttonCode )
{
	return ( vgui::KeyCode )buttonCode;
}

static vgui::MouseCode ButtonCodeToMouseCode( ButtonCode_t buttonCode )
{
	return ( vgui::MouseCode )buttonCode;
}


//-----------------------------------------------------------------------------
// Handles an input event, returns true if the event should be filtered
// from the rest of the game
//-----------------------------------------------------------------------------
bool InputHandleInputEvent( const InputEvent_t &event )
{
	switch( event.m_nType )
	{
	case IE_ButtonPressed:
		{
			// NOTE: data2 is the virtual key code (data1 contains the scan-code one)
			ButtonCode_t code = (ButtonCode_t)event.m_nData2;
			if ( IsKeyCode( code ) || IsJoystickCode( code ) )
			{
				vgui::KeyCode keyCode = ButtonCodeToKeyCode( code );
				return g_pIInput->InternalKeyCodePressed( keyCode );
			}

			if ( IsJoystickCode( code ) )
			{
				vgui::KeyCode keyCode = ButtonCodeToKeyCode( code );
				return g_pIInput->InternalKeyCodePressed( keyCode );
			}

			if ( IsMouseCode( code ) )
			{
				vgui::MouseCode mouseCode = ButtonCodeToMouseCode( code );
				return g_pIInput->InternalMousePressed( mouseCode );
			}
		}
		break;

	case IE_ButtonReleased:
		{
			// NOTE: data2 is the virtual key code (data1 contains the scan-code one)
			ButtonCode_t code = (ButtonCode_t)event.m_nData2;
			if ( IsKeyCode( code ) || IsJoystickCode( code ) )
			{
				vgui::KeyCode keyCode = ButtonCodeToKeyCode( code );
				return g_pIInput->InternalKeyCodeReleased( keyCode );
			}

			if ( IsJoystickCode( code ) )
			{
				vgui::KeyCode keyCode = ButtonCodeToKeyCode( code );
				return g_pIInput->InternalKeyCodeReleased( keyCode );
			}

			if ( IsMouseCode( code ) )
			{
				vgui::MouseCode mouseCode = ButtonCodeToMouseCode( code );
				return g_pIInput->InternalMouseReleased( mouseCode );
			}
		}
		break;

	case IE_ButtonDoubleClicked:
		{
			// NOTE: data2 is the virtual key code (data1 contains the scan-code one)
			ButtonCode_t code = (ButtonCode_t)event.m_nData2;
			if ( IsMouseCode( code ) )
			{
				vgui::MouseCode mouseCode = ButtonCodeToMouseCode( code );
				return g_pIInput->InternalMouseDoublePressed( mouseCode );
			}
		}
		break;

	case IE_AnalogValueChanged:
		{
			if ( event.m_nData == MOUSE_WHEEL )
				return g_pIInput->InternalMouseWheeled( event.m_nData3 );
			if ( event.m_nData == MOUSE_XY )
				return g_pIInput->InternalCursorMoved( event.m_nData2, event.m_nData3 );
		}
		break;

	case IE_KeyCodeTyped:
		{
			vgui::KeyCode code = (vgui::KeyCode)event.m_nData;
			g_pIInput->InternalKeyCodeTyped( code );
		}
		return true;

	case IE_KeyTyped:
		{
			vgui::KeyCode code = (vgui::KeyCode)event.m_nData;
			g_pIInput->InternalKeyTyped( code );
		}
		return true;

	case IE_Quit:
		g_pVGui->Stop();
#if defined( USE_SDL )
		return false; // also let higher layers consume it
#else
		return true;
#endif

	case IE_Close:
		// FIXME: Change this so we don't stop until 'save' occurs, etc.
		g_pVGui->Stop();
		return true;

	case IE_SetCursor:
		ActivateCurrentCursor();
		return true;

	case IE_IMESetWindow:
	{
#ifdef PLATFORM_64BITS
		intp hi = static_cast<intp>(event.m_nData) << 32;
#else
		intp hi = 0;
#endif
		intp low  = static_cast<intp>(static_cast<intp>(event.m_nData2) & 0xFFFFFFFF);
		g_pIInput->SetIMEWindow( (void *)(hi | low) );
		return true;
	}

	case IE_LocateMouseClick:
		g_pIInput->InternalCursorMoved( event.m_nData, event.m_nData2 );
		return true;

	case IE_InputLanguageChanged:
		g_pIInput->OnInputLanguageChanged();
		return true;

	case IE_IMEStartComposition:
		g_pIInput->OnIMEStartComposition();
		return true;

	case IE_IMEComposition:
		g_pIInput->OnIMEComposition( event.m_nData );
		return true;

	case IE_IMEEndComposition:
		g_pIInput->OnIMEEndComposition();
		return true;

	case IE_IMEShowCandidates:
		g_pIInput->OnIMEShowCandidates();
		return true;

	case IE_IMEChangeCandidates:
		g_pIInput->OnIMEChangeCandidates();
		return true;

	case IE_IMECloseCandidates:
		g_pIInput->OnIMECloseCandidates();
		return true;

	case IE_IMERecomputeModes:
		g_pIInput->OnIMERecomputeModes();
		return true;
	}

	return false;
}



