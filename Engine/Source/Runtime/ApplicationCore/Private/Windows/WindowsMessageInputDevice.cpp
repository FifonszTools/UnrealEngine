// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Windows/WindowsMessageInputDevice.h"

#include "GenericPlatform/GenericApplication.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "Containers/Queue.h"
#include "Windows/WindowsWindow.h"
#include "Windows/WindowsCursor.h"
#include "Windows/WindowsPlatformApplicationMisc.h"

#include <atomic>

// Allow Windows Platform types for the rest of the file.
#include "Windows/AllowWindowsPlatformTypes.h"
THIRD_PARTY_INCLUDES_START
#include <dwmapi.h>
#include <windowsx.h>
THIRD_PARTY_INCLUDES_END

DEFINE_LOG_CATEGORY_STATIC(LogWindowsMessageInput, Log, All);

// FInputDeviceScope attribution. Identical strings to the historical inline FWindowsApplication handling
// so input device attribution (and the FInputDeviceRegistry "KBM" descriptor) is unchanged.
static const FName WindowsMessageInputClassName = "WindowsApplication";
static const FString KBMInputHardwareName = "KBM";
static const FString TouchInputHardwareName = "MobileTouch";

// Synthetic messages used by the raw-input worker thread window.
constexpr uint32 WM_UE_RAWINPUT_QUIT = WM_APP;
constexpr uint32 WM_UE_RAWINPUT_REGISTER = WM_APP + 1;
constexpr uint32 WM_UE_RAWINPUT_UNREGISTER = WM_APP + 2;

static bool bUsePointerMessagesForTouch = true;
FAutoConsoleVariableRef CVarUsePointerMessagesForTouch(
	TEXT("WindowsApplication.UsePointerMessagesForTouch"),
	bUsePointerMessagesForTouch,
	TEXT("Uses the WM_POINTER messages for touch input instead of WM_TOUCH. This avoids touch input generating mouse messages.")
);

static bool bUsePointerMessagesForPen = true;
FAutoConsoleVariableRef CVarUsePointerMessagesForPen(
	TEXT("WindowsApplication.UsePointerMessagesForPen"),
	bUsePointerMessagesForPen,
	TEXT("Uses the WM_POINTER messages for pen input instead of WM_TOUCH. This avoids pen input generating mouse messages.")
);

static bool bUseRawInputKeyboardDuringHighPrecisionMouse = false;
FAutoConsoleVariableRef CVarUseRawInputKeyboardDuringHighPrecisionMouse(
	TEXT("WindowsApplication.UseRawInputKeyboardDuringHighPrecisionMouse"),
	bUseRawInputKeyboardDuringHighPrecisionMouse,
	TEXT("Use raw input for the keyboard to reduce overhead from game thread.")
);

static bool bEnableFirstTouchEvent = false;
FAutoConsoleVariableRef CVarEnableFirstTouchEvent(
	TEXT("WindowsApplication.EnableFirstTouchEvent"),
	bEnableFirstTouchEvent,
	TEXT("Enable FirstTouch Event which prevents small pop on some touch input devices")
);

namespace UE::WindowsMessageInput
{
	static bool bProcessKeyboard = true;
	FAutoConsoleVariableRef CVarProcessKeyboard(
		TEXT("WindowsApplication.MessageInput.ProcessKeyboard"),
		bProcessKeyboard,
		TEXT("Emit keyboard events (key down/up, characters) from native Windows messages and raw input. Turn off when another input source, e.g. GameInput, owns the keyboard so a key press is not reported twice."
			" Window-level handling (Alt+F4, the system menu, modifier key tracking) keeps working while off.")
	);

	static bool bProcessMouse = true;
	FAutoConsoleVariableRef CVarProcessMouse(
		TEXT("WindowsApplication.MessageInput.ProcessMouse"),
		bProcessMouse,
		TEXT("Emit mouse events (buttons, movement, wheel, raw input) from native Windows messages. Turn off when another input source, e.g. GameInput, owns the mouse so a click or move is not reported twice.")
	);
}

#if !UE_BUILD_SHIPPING
static int32 EnableRawInputSimulationOverRDP = true;
FAutoConsoleVariableRef CVarEnableRawInputSimulationOverRDP(
	TEXT("Slate.EnableRawInputSimulationOverRDP"),
	EnableRawInputSimulationOverRDP,
	TEXT("")
);

static int32 ForceRawInputSimulation = false;
FAutoConsoleVariableRef CVarForceRawInputSimulation(
	TEXT("Slate.ForceRawInputSimulation"),
	ForceRawInputSimulation,
	TEXT("")
);
#else
static int32 ForceRawInputSimulation = false;
static int32 EnableRawInputSimulationOverRDP = false;
#endif

static bool ShouldSimulateRawInput()
{
	return ForceRawInputSimulation || (EnableRawInputSimulationOverRDP && FPlatformMisc::IsRemoteSession());
}

// Restore clipboard screenshots suppressed by RIDEV_NOLEGACY.
static void HandleRawPrintScreen(HWND hwnd, bool bActiveWindowOnly)
{
	RECT CaptureRect;
	if (bActiveWindowOnly)
	{
		const HWND ForegroundWindow = ::GetForegroundWindow();
		if (!ForegroundWindow ||
			FAILED(::DwmGetWindowAttribute(ForegroundWindow, DWMWA_EXTENDED_FRAME_BOUNDS, &CaptureRect, sizeof(CaptureRect))))
		{
			return;
		}
	}
	else
	{
		CaptureRect.left = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
		CaptureRect.top = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
		CaptureRect.right = CaptureRect.left + ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
		CaptureRect.bottom = CaptureRect.top + ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
	}

	const int32 Width = CaptureRect.right - CaptureRect.left;
	const int32 Height = CaptureRect.bottom - CaptureRect.top;
	if (Width <= 0 || Height <= 0)
	{
		return;
	}

	const HDC ScreenDC = ::GetDC(nullptr);
	const HDC MemoryDC = ::CreateCompatibleDC(ScreenDC);
	HBITMAP Bitmap = ::CreateCompatibleBitmap(ScreenDC, Width, Height);
	if (Bitmap)
	{
		const HGDIOBJ PreviousObject = ::SelectObject(MemoryDC, Bitmap);
		const BOOL bCaptured = ::BitBlt(MemoryDC, 0, 0, Width, Height, ScreenDC, CaptureRect.left, CaptureRect.top, SRCCOPY | CAPTUREBLT);
		::SelectObject(MemoryDC, PreviousObject);
		if (bCaptured)
		{
			// A null clipboard owner makes SetClipboardData fail, so open it against our window.
			if (::OpenClipboard(hwnd))
			{
				::EmptyClipboard();
				if (::SetClipboardData(CF_BITMAP, Bitmap))
				{
					Bitmap = nullptr;
				}
				::CloseClipboard();
			}
		}
		if (Bitmap)
		{
			::DeleteObject(Bitmap);
		}
	}
	::DeleteDC(MemoryDC);
	::ReleaseDC(nullptr, ScreenDC);
}

namespace UE::WindowsMessageInput::RawInputThread
{
	static bool bUseWorkerThreadForRawInput = false;
	FAutoConsoleVariableRef CVarUseWorkerThreadForRawInput(
		TEXT("WindowsApplication.UseWorkerThreadForRawInput"),
		bUseWorkerThreadForRawInput,
		TEXT("Use a worker thread for raw input messages to remove processing from game thread."
			" Mice with high polling rates can take multiple milliseconds per frame even on fast CPUs.")
	);

	static bool ShouldUseWorkerThread()
	{
		return bUseWorkerThreadForRawInput && FPlatformProcess::SupportsMultithreading();
	}

	/**
	 * Dedicated high-priority thread that owns a message-only window registered for raw mouse input.
	 * Incoming RAWMOUSE packets are pushed onto a queue and drained on the game thread in ProcessWorkerInputs.
	 */
	class FWindowsRawInputRunnable : public FRunnable
	{
		/** Non-null only while the worker is running with its window created — doubles as the initialized state. */
		static FRunnableThread* Thread;
		static int32 InitCount;
		static HINSTANCE InstanceHandle;
		static HANDLE CreateWindowEvent;
		static HANDLE UnregisterEvent;

		HWND WindowHandle = nullptr;

		TQueue<RAWMOUSE> MouseInputs;
		std::atomic<uint32> InputCount = 0;

		bool bRegistered = false;

		FWindowsRawInputRunnable() = default;

		virtual uint32 Run() override;
		virtual void Stop() override;

		static LRESULT CALLBACK WndProc(HWND hwnd, uint32 msg, WPARAM wParam, LPARAM lParam);
		void HandleRegister();
		void HandleUnregister();
		void HandleInputMessage(HRAWINPUT InputHandle);

	public:
		static void Initialize(HINSTANCE HInstance);
		static void Shutdown();

		static void Register();
		static void Unregister();
		static uint32 TakeMouseInputCount();
		static void PopMouseInput(RAWMOUSE& Mouse);

	private:
		static FWindowsRawInputRunnable& GetInstance()
		{
			static FWindowsRawInputRunnable Singleton;
			return Singleton;
		}
	};

	FRunnableThread* FWindowsRawInputRunnable::Thread = nullptr;
	int32 FWindowsRawInputRunnable::InitCount = 0;
	HINSTANCE FWindowsRawInputRunnable::InstanceHandle = nullptr;
	HANDLE FWindowsRawInputRunnable::CreateWindowEvent = nullptr;
	HANDLE FWindowsRawInputRunnable::UnregisterEvent = nullptr;

	uint32 FWindowsRawInputRunnable::Run()
	{
		WNDCLASS wc{};
		wc.style = 0;
		wc.lpfnWndProc = &WndProc;
		wc.cbClsExtra = 0;
		wc.cbWndExtra = 0;
		wc.hInstance = InstanceHandle;
		wc.hIcon = nullptr;
		wc.hCursor = nullptr;
		wc.hbrBackground = nullptr;
		wc.lpszMenuName = nullptr;
		wc.lpszClassName = L"UnrealRawInputWindow";
		if (RegisterClassW(&wc))
		{
			WindowHandle = CreateWindowW(wc.lpszClassName, wc.lpszClassName, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, InstanceHandle, nullptr);
			if (WindowHandle)
			{
				SetEvent(CreateWindowEvent);

				MSG Msg;
				BOOL bRet;
				while ((bRet = GetMessageW(&Msg, nullptr, 0, 0)) != 0)
				{
					if (bRet != -1)
					{
						TranslateMessage(&Msg);
						DispatchMessage(&Msg);
					}
				}

				HandleUnregister();

				DestroyWindow(WindowHandle);
				WindowHandle = nullptr;
			}
			else
			{
				UE_LOGF(LogWindowsMessageInput, Error, "Could not CreateWindowW for the raw input thread. Error code: %u", GetLastError());
			}

			UnregisterClassW(wc.lpszClassName, InstanceHandle);
		}
		else
		{
			UE_LOGF(LogWindowsMessageInput, Error, "Could not RegisterClassW for the raw input thread. Error code: %u", GetLastError());
		}

		// Unblocks game thread on failure, redundant on success
		SetEvent(CreateWindowEvent);

		return 0;
	}

	void FWindowsRawInputRunnable::Stop()
	{
		SendMessageW(WindowHandle, WM_UE_RAWINPUT_QUIT, 0, 0);
	}

	LRESULT CALLBACK FWindowsRawInputRunnable::WndProc(HWND hWnd, uint32 Msg, WPARAM wParam, LPARAM lParam)
	{
		switch (Msg)
		{
		case WM_INPUT:
			FWindowsRawInputRunnable::GetInstance().HandleInputMessage((HRAWINPUT)lParam);
			// RIM_INPUTSINK should not appear since we don't use RIDEV_INPUTSINK
			check(GET_RAWINPUT_CODE_WPARAM(wParam) == RIM_INPUT);
			break;
		case WM_UE_RAWINPUT_QUIT:
			PostQuitMessage(0);
			return 0;
		case WM_UE_RAWINPUT_REGISTER:
			FWindowsRawInputRunnable::GetInstance().HandleRegister();
			return 0;
		case WM_UE_RAWINPUT_UNREGISTER:
			FWindowsRawInputRunnable::GetInstance().HandleUnregister();
			return 0;
		default:;
		}

		return DefWindowProc(hWnd, Msg, wParam, lParam);
	}

	void FWindowsRawInputRunnable::HandleRegister()
	{
		if (!bRegistered)
		{
			RAWINPUTDEVICE RawInputDevice;
			RawInputDevice.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
			RawInputDevice.usUsage = 0x02; // HID_USAGE_GENERIC_MOUSE
			RawInputDevice.dwFlags = RIDEV_NOLEGACY;
			RawInputDevice.hwndTarget = WindowHandle;
			bRegistered = ::RegisterRawInputDevices(&RawInputDevice, 1, sizeof(RAWINPUTDEVICE)) == TRUE;
			UE_LOGF(LogWindowsMessageInput, Verbose, "Registering worker thread for raw input: bRegistered=%d", (int)bRegistered);
		}
	}

	void FWindowsRawInputRunnable::HandleUnregister()
	{
		if (bRegistered)
		{
			RAWINPUTDEVICE RawInputDevice;
			RawInputDevice.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
			RawInputDevice.usUsage = 0x02; // HID_USAGE_GENERIC_MOUSE
			RawInputDevice.dwFlags = RIDEV_REMOVE;
			RawInputDevice.hwndTarget = nullptr;
			bRegistered = ::RegisterRawInputDevices(&RawInputDevice, 1, sizeof(RAWINPUTDEVICE)) != TRUE;
			UE_LOGF(LogWindowsMessageInput, Verbose, "Unregistering worker thread for raw input: bRegistered=%d", (int)bRegistered);
		}

		SetEvent(UnregisterEvent);
	}

	void FWindowsRawInputRunnable::HandleInputMessage(HRAWINPUT InputHandle)
	{
		uint32 Size = 0;
		if (::GetRawInputData(InputHandle, RID_INPUT, nullptr, &Size, sizeof(RAWINPUTHEADER)) == 0)
		{
			void* const RawData = FMemory_Alloca(Size);

			if (::GetRawInputData(InputHandle, RID_INPUT, RawData, &Size, sizeof(RAWINPUTHEADER)) == Size)
			{
				const RAWINPUT* const Raw = static_cast<RAWINPUT*>(RawData);
				MouseInputs.Enqueue(Raw->data.mouse);
				++InputCount;
			}
		}
	}

	void FWindowsRawInputRunnable::Initialize(HINSTANCE HInstance)
	{
		ensure(IsInGameThread());

		// Two devices can exist transiently if the input device is recreated; the shared worker thread must
		// survive until the last owner is destroyed.
		++InitCount;

		if (Thread == nullptr)
		{
			CreateWindowEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			UnregisterEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
			if (CreateWindowEvent && UnregisterEvent)
			{
				InstanceHandle = HInstance;

				// Imitate DirectInput which also uses THREAD_PRIORITY_HIGHEST for its input thread
				FWindowsRawInputRunnable& Runnable = GetInstance();
				Thread = FRunnableThread::Create(&Runnable, TEXT("WindowsRawInputThread"), 0, TPri_Highest);

				if (Thread)
				{
					// Don't read WindowHandle until this event clears
					WaitForSingleObject(CreateWindowEvent, INFINITE);
				}

				if (!Thread || !Runnable.WindowHandle)
				{
					// The worker exited without creating its window (or never started); discard the dead
					// thread so a later Initialize can retry cleanly (the refcount makes re-initialization a
					// supported path).
					if (Thread)
					{
						Thread->Kill(true);
						delete Thread;
						Thread = nullptr;
					}

					CloseHandle(UnregisterEvent);
					UnregisterEvent = nullptr;
					CloseHandle(CreateWindowEvent);
					CreateWindowEvent = nullptr;
				}
			}
			else
			{
				UE_LOGF(LogWindowsMessageInput, Error, "Could not create events for the raw input thread. Error code: %u", GetLastError());

				if (UnregisterEvent)
				{
					CloseHandle(UnregisterEvent);
					UnregisterEvent = nullptr;
				}

				if (CreateWindowEvent)
				{
					CloseHandle(CreateWindowEvent);
					CreateWindowEvent = nullptr;
				}
			}
		}
	}

	void FWindowsRawInputRunnable::Shutdown()
	{
		ensure(IsInGameThread());

		if (--InitCount > 0)
		{
			return;
		}

		if (Thread)
		{
			Thread->Kill(true);
			delete Thread;
			Thread = nullptr;

			CloseHandle(CreateWindowEvent);
			CreateWindowEvent = nullptr;
			CloseHandle(UnregisterEvent);
			UnregisterEvent = nullptr;

			InstanceHandle = nullptr;
		}
	}

	void FWindowsRawInputRunnable::Register()
	{
		ensure(IsInGameThread());

		SendMessageW(GetInstance().WindowHandle, WM_UE_RAWINPUT_REGISTER, 0, 0);
	}

	void FWindowsRawInputRunnable::Unregister()
	{
		ensure(IsInGameThread());

		SendMessageW(GetInstance().WindowHandle, WM_UE_RAWINPUT_UNREGISTER, 0, 0);
		WaitForSingleObject(UnregisterEvent, INFINITE);
	}

	uint32 FWindowsRawInputRunnable::TakeMouseInputCount()
	{
		return Thread ? GetInstance().InputCount.exchange(0) : 0;
	}

	void FWindowsRawInputRunnable::PopMouseInput(RAWMOUSE& Mouse)
	{
		ensure(IsInGameThread());
		GetInstance().MouseInputs.Dequeue(Mouse);
	}
}

TSharedRef<FWindowsMessageInputDevice> FWindowsMessageInputDevice::Create(FWindowsApplication& InWindowsApplication, const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
{
	return MakeShareable(new FWindowsMessageInputDevice(InWindowsApplication, InMessageHandler));
}

FWindowsMessageInputDevice::FWindowsMessageInputDevice(FWindowsApplication& InWindowsApplication, const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
	: WindowsApplication(InWindowsApplication)
	, MessageHandler(InMessageHandler)
{
	// Spin up the raw-input worker thread before we may register it for high-precision mouse mode.
	if (FPlatformProcess::SupportsMultithreading())
	{
		UE::WindowsMessageInput::RawInputThread::FWindowsRawInputRunnable::Initialize(WindowsApplication.GetInstanceHandle());
	}

	// Receive raw keyboard/mouse/touch WM_* via the standard message-handler seam (same as the RawInput plugin).
	// OnSetHighPrecisionMouseMode delivers the high-precision raw-mouse path (SetHighPrecisionMouseMode is a
	// GenericApplication virtual). OnPostPumpMessages drives the missed-shift-key-up poll, which must keep
	// running inside Slate modal loops where the device poll is suppressed.
	WindowsApplication.AddMessageHandler(*this);
	WindowsApplication.OnSetHighPrecisionMouseMode.BindRaw(this, &FWindowsMessageInputDevice::HandleSetHighPrecisionMouseMode);
	WindowsApplication.OnPostPumpMessages.BindRaw(this, &FWindowsMessageInputDevice::HandlePostPumpMessages);

	bEmittingKeyboard = UE::WindowsMessageInput::bProcessKeyboard;
	bEmittingMouse = UE::WindowsMessageInput::bProcessMouse;

	QueryConnectedKeyboards();
}

void FWindowsMessageInputDevice::QueryConnectedKeyboards()
{
	bIsKeyboardAttached = FWindowsApplication::CountRawInputDevices(RIM_TYPEKEYBOARD, TEXT("RDP_KBD")) > 0;
}

FWindowsMessageInputDevice::~FWindowsMessageInputDevice()
{
	// The application must be detached from before destruction: this destructor runs from
	// ~GenericApplication's teardown of ExternalInputDevices, after FWindowsApplication's members are gone.
	ensure(bDetachedFromApplication);

	if (FPlatformProcess::SupportsMultithreading())
	{
		UE::WindowsMessageInput::RawInputThread::FWindowsRawInputRunnable::Shutdown();
	}
}

void FWindowsMessageInputDevice::DetachFromApplication()
{
	if (bDetachedFromApplication)
	{
		return;
	}
	bDetachedFromApplication = true;

	WindowsApplication.RemoveMessageHandler(*this);
	WindowsApplication.OnSetHighPrecisionMouseMode.Unbind();
	WindowsApplication.OnPostPumpMessages.Unbind();

	// If raw input is still registered (application torn down while high-precision mode is active), unregister
	// it so the OS stops sending WM_INPUT to a window whose handler is gone. Done after the handler is
	// removed: the flush pump inside Unregister must not re-enter this detached device.
	if (WindowsApplication.IsUsingHighPrecisionMouseMode())
	{
		UnregisterHighPrecisionMouseMode();
	}
}

void FWindowsMessageInputDevice::SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
{
	MessageHandler = InMessageHandler;
}

EInputDeviceThreadAffinity FWindowsMessageInputDevice::GetThreadAffinity() const
{
	// To get full fidelity windows messages we need the window handle, which requires us to be on the game thread.
	return EInputDeviceThreadAffinity::GameThreadOnly;
}

bool FWindowsMessageInputDevice::ProcessMessage(HWND hwnd, uint32 msg, WPARAM wParam, LPARAM lParam, int32& OutResult)
{
	OutResult = 0;

	SyncEmissionWithInputOwnership();

	// Broadcast to every top-level window, so it is not tied to the input window lookup below. Never consumed.
	if (msg == WM_DEVICECHANGE)
	{
		QueryConnectedKeyboards();
		return false;
	}

	// All input we handle is associated with one of our windows. WM_INPUT targets the high-precision window.
	const TSharedPtr<FWindowsWindow> Window = WindowsApplication.FindWindowByHWND(hwnd);
	if (!Window.IsValid())
	{
		return false;
	}

	switch (msg)
	{
		// ---- Keyboard ----
	case WM_CHAR:
	case WM_KEYDOWN:
	case WM_SYSKEYUP:
	case WM_KEYUP:
		// "Disabled" windows (e.g. behind a modal) consume input without emitting it, but still keep the cached
		// key state fresh since we may have just swallowed a key transition. The same goes for every key while
		// another source owns the keyboard.
		if (!MessageHandler->ShouldProcessUserInputMessages(Window) || !UE::WindowsMessageInput::bProcessKeyboard)
		{
			WindowsApplication.UpdateAllModifierKeyStates();
			return true;
		}
		switch (msg)
		{
		case WM_CHAR:   ProcessKeyChar(wParam, lParam); break;
		case WM_KEYDOWN: ProcessKeyDown(wParam, lParam); break;
		default:        ProcessKeyUp(wParam, lParam); break; // WM_SYSKEYUP / WM_KEYUP
		}
		return true;

	case WM_SYSKEYDOWN:
		// Always let DefWindowProc see it (Alt+F4, system menu), so never consume — return false.
		if (MessageHandler->ShouldProcessUserInputMessages(Window) && UE::WindowsMessageInput::bProcessKeyboard)
		{
			// Alt+F4 is never reported as a key event (DefWindowProc closes the window), and Alt+Space is
			// only reported when the application consumes it instead of letting the system menu open.
			if (wParam != VK_F4 && (WindowsApplication.ShouldConsumeAltSpace() || wParam != VK_SPACE))
			{
				ProcessKeyDown(wParam, lParam);
			}
		}
		else
		{
			WindowsApplication.UpdateAllModifierKeyStates();
		}
		return false;

	case WM_ACTIVATE:
		// (De)activation can swallow key-up transitions; forget all held keys so the next real press is not
		// suppressed as a repeat. Observe only — the application owns activation processing.
		FMemory::Memzero(bRawKeyDown);
		FMemory::Memzero(bSuppressNextKeyUp);
		return false;

		// ---- Mouse ----
	case WM_LBUTTONDBLCLK:
	case WM_LBUTTONDOWN:
	case WM_MBUTTONDBLCLK:
	case WM_MBUTTONDOWN:
	case WM_RBUTTONDBLCLK:
	case WM_RBUTTONDOWN:
	case WM_XBUTTONDBLCLK:
	case WM_XBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_MBUTTONUP:
	case WM_RBUTTONUP:
	case WM_XBUTTONUP:
		if (MessageHandler->ShouldProcessUserInputMessages(Window) && UE::WindowsMessageInput::bProcessMouse)
		{
			ProcessMouseButtonMessage(msg, hwnd, wParam, lParam, Window);
		}
		return true;

	case WM_NCMOUSEMOVE:
	case WM_MOUSEMOVE:
		if (MessageHandler->ShouldProcessUserInputMessages(Window) && UE::WindowsMessageInput::bProcessMouse)
		{
			FVector2D PreviousPosition;
			const EMouseMoveSource Source = ResolveMouseMoveSource(hwnd, msg, lParam, PreviousPosition);
			if (Source == EMouseMoveSource::Ignored)
			{
				// Hardware movement over a background window while Slate.UseEventsForDeviceInput is on: the person is
				// working elsewhere, and passing over the window must not disturb the position an injected session uses.
			}
			else
			{
				if (Source == EMouseMoveSource::Message && FWindowsCursor::IsUsingEventsForDeviceInput())
				{
					// An injected move reaching a background application: Slate must consider the application active for
					// the hover, capture and focus that follow.
					ActivateForInjectedInput();
				}

				if (!WindowsApplication.IsUsingHighPrecisionMouseMode())
				{
					ProcessMouseMove();
				}
				else if (Source == EMouseMoveSource::Message)
				{
					// Hardware movement reaches high-precision mode as raw input. A move with no raw-input counterpart (the OS
					// cursor is unavailable, or the move was injected) is forwarded as the delta Slate expects instead.
					ProcessMouseMoveAsRawDelta(PreviousPosition);
				}
			}
		}
		return true;

	case WM_MOUSEWHEEL:
		if (MessageHandler->ShouldProcessUserInputMessages(Window) && UE::WindowsMessageInput::bProcessMouse)
		{
			ProcessMouseWheel(wParam, lParam);
		}
		return true;

		// ---- Raw input ----
	case WM_INPUT:
		// Emission is gated like other input; DefWindowProc must always run for raw-input cleanup, so return false.
		if (MessageHandler->ShouldProcessUserInputMessages(Window))
		{
			ProcessRawInput(hwnd, wParam, lParam);
		}
		else
		{
			// A swallowed raw keyboard packet may carry a modifier transition; keep the cached state fresh.
			RefreshModifierKeysForSwallowedRawInput(lParam);
		}
		return false;

		// ---- Touch / pen (not subject to the disabled-window gate, matching the historical behaviour) ----
	case WM_TOUCH:
		ProcessTouch(hwnd, wParam, lParam, Window);
		return true;

	case WM_POINTERDOWN:
	case WM_POINTERUPDATE:
	case WM_POINTERUP:
		return ProcessPointer(msg, wParam, Window);

	default:
		break;
	}

	return false;
}

void FWindowsMessageInputDevice::ProcessKeyChar(WPARAM wParam, LPARAM lParam)
{
	const TCHAR Character = IntCastChecked<TCHAR>(wParam);

	// LPARAM bit 30 will be ZERO for new presses, or ONE if this is a repeat
	const bool bIsRepeat = (lParam & 0x40000000) != 0;
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	MessageHandler->OnKeyChar(Character, bIsRepeat);
}

void FWindowsMessageInputDevice::ProcessKeyDown(WPARAM wParam, LPARAM lParam)
{
	const int32 Win32Key = IntCastChecked<int32>(wParam);
	int32 ActualKey = Win32Key;

	// LPARAM bit 30 will be ZERO for new presses, or ONE if this is a repeat
	bool bIsRepeat = (lParam & 0x40000000) != 0;

	switch (Win32Key)
	{
	case VK_MENU:
		// Differentiate between left and right alt
		if ((lParam & 0x1000000) == 0)
		{
			ActualKey = VK_LMENU;
			bIsRepeat = WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::LeftAlt);
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftAlt, true);
		}
		else
		{
			ActualKey = VK_RMENU;
			bIsRepeat = WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::RightAlt);
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightAlt, true);
		}
		break;
	case VK_CONTROL:
		// Differentiate between left and right control
		if ((lParam & 0x1000000) == 0)
		{
			ActualKey = VK_LCONTROL;
			bIsRepeat = WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::LeftControl);
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftControl, true);
		}
		else
		{
			ActualKey = VK_RCONTROL;
			bIsRepeat = WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::RightControl);
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightControl, true);
		}
		break;
	case VK_SHIFT:
		// Differentiate between left and right shift
		ActualKey = MapVirtualKey((lParam & 0x00ff0000) >> 16, MAPVK_VSC_TO_VK_EX);
		if (ActualKey == VK_LSHIFT)
		{
			bIsRepeat = WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::LeftShift);
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftShift, true);
		}
		else
		{
			bIsRepeat = WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::RightShift);
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightShift, true);
		}
		break;
	case VK_CAPITAL:
		WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::CapsLock, (::GetKeyState(VK_CAPITAL) & 0x0001) != 0);
		bIsRepeat = bRawKeyDown[VK_CAPITAL];
		break;
	default:
		// The previous-state bit is unreliable for keys pressed or released while the raw input keyboard
		// was registered, since no legacy messages updated the queue state then: a still held key repeats
		// as a fresh press, and a released key comes back as a repeat, dropping the press for consumers
		// that ignore repeats. Report repeats from our own tracking instead, as the modifier cases above do.
		if (ActualKey < UE_ARRAY_COUNT(bRawKeyDown))
		{
			bIsRepeat = bRawKeyDown[ActualKey];
		}
		break;
	}

	// Track the key before emitting it: the emission can process messages reentrantly (opening a screen can
	// unregister high-precision mouse mode, which pumps the queue), and this key's release may be handled in
	// there. Writing afterwards would clobber that with stale held state.
	if (ActualKey < UE_ARRAY_COUNT(bRawKeyDown))
	{
		bRawKeyDown[ActualKey] = true;
		bSuppressNextKeyUp[ActualKey] = false;
	}

	// Get the character code from the virtual key pressed. If 0, no translation from virtual key to character exists
	uint32 CharCode = ::MapVirtualKey(Win32Key, MAPVK_VK_TO_CHAR);
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	MessageHandler->OnKeyDown(ActualKey, CharCode, bIsRepeat);
}

void FWindowsMessageInputDevice::ProcessKeyUp(WPARAM wParam, LPARAM lParam)
{
	int32 Win32Key = IntCastChecked<int32>(wParam);
	int32 ActualKey = Win32Key;

	switch (Win32Key)
	{
	case VK_MENU:
		// Differentiate between left and right alt
		if ((lParam & 0x1000000) == 0)
		{
			ActualKey = VK_LMENU;
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftAlt, false);
		}
		else
		{
			ActualKey = VK_RMENU;
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightAlt, false);
		}
		break;
	case VK_CONTROL:
		// Differentiate between left and right control
		if ((lParam & 0x1000000) == 0)
		{
			ActualKey = VK_LCONTROL;
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftControl, false);
		}
		else
		{
			ActualKey = VK_RCONTROL;
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightControl, false);
		}
		break;
	case VK_SHIFT:
		// Differentiate between left and right shift
		ActualKey = MapVirtualKey((lParam & 0x00ff0000) >> 16, MAPVK_VSC_TO_VK_EX);
		if (ActualKey == VK_LSHIFT)
		{
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftShift, false);
		}
		else
		{
			WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightShift, false);
		}
		break;
	case VK_CAPITAL:
		WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::CapsLock, (::GetKeyState(VK_CAPITAL) & 0x0001) != 0);
		break;
	default:
		// No translation needed
		break;
	}

	// Get the character code from the virtual key pressed. If 0, no translation from virtual key to character exists
	uint32 CharCode = ::MapVirtualKey(Win32Key, MAPVK_VK_TO_CHAR);

	// Track the key before emitting it, mirroring ProcessKeyDown's reentrancy handling
	if (ActualKey < UE_ARRAY_COUNT(bRawKeyDown))
	{
		bRawKeyDown[ActualKey] = false;
		if (bSuppressNextKeyUp[ActualKey])
		{
			bSuppressNextKeyUp[ActualKey] = false;
			return;
		}
	}

	// Key up events are never repeats
	const bool bIsRepeat = false;
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	MessageHandler->OnKeyUp(ActualKey, CharCode, bIsRepeat);
}

void FWindowsMessageInputDevice::ProcessMouseButtonMessage(uint32 msg, HWND hwnd, WPARAM wParam, LPARAM lParam, const TSharedPtr<FWindowsWindow>& Window)
{
	POINT CursorPoint;
	CursorPoint.x = GET_X_LPARAM(lParam);
	CursorPoint.y = GET_Y_LPARAM(lParam);

	ClientToScreen(hwnd, &CursorPoint);

	const FVector2D CursorPos(CursorPoint.x, CursorPoint.y);
	static_cast<FWindowsCursor&>(*WindowsApplication.Cursor).SetPositionFromMessage(CursorPos);

	if (FWindowsCursor::IsUsingEventsForDeviceInput())
	{
		// A hardware button's message agrees with the cursor position the system recorded for it (see ResolveMouseMoveSource).
		const DWORD MessagePos = ::GetMessagePos();
		const bool bHardwareButton = GET_X_LPARAM(MessagePos) == CursorPoint.x && GET_Y_LPARAM(MessagePos) == CursorPoint.y;
		if (!bHardwareButton)
		{
			ActivateForInjectedInput();
		}
	}

	EMouseButtons::Type MouseButton = EMouseButtons::Invalid;
	bool bDoubleClick = false;
	bool bMouseUp = false;
	switch (msg)
	{
	case WM_LBUTTONDBLCLK:
		bDoubleClick = true;
		MouseButton = EMouseButtons::Left;
		break;
	case WM_LBUTTONUP:
		bMouseUp = true;
		MouseButton = EMouseButtons::Left;
		break;
	case WM_LBUTTONDOWN:
		MouseButton = EMouseButtons::Left;
		break;
	case WM_MBUTTONDBLCLK:
		bDoubleClick = true;
		MouseButton = EMouseButtons::Middle;
		break;
	case WM_MBUTTONUP:
		bMouseUp = true;
		MouseButton = EMouseButtons::Middle;
		break;
	case WM_MBUTTONDOWN:
		MouseButton = EMouseButtons::Middle;
		break;
	case WM_RBUTTONDBLCLK:
		bDoubleClick = true;
		MouseButton = EMouseButtons::Right;
		break;
	case WM_RBUTTONUP:
		bMouseUp = true;
		MouseButton = EMouseButtons::Right;
		break;
	case WM_RBUTTONDOWN:
		MouseButton = EMouseButtons::Right;
		break;
	case WM_XBUTTONDBLCLK:
		bDoubleClick = true;
		MouseButton = (HIWORD(wParam) & XBUTTON1) ? EMouseButtons::Thumb01 : EMouseButtons::Thumb02;
		break;
	case WM_XBUTTONUP:
		bMouseUp = true;
		MouseButton = (HIWORD(wParam) & XBUTTON1) ? EMouseButtons::Thumb01 : EMouseButtons::Thumb02;
		break;
	case WM_XBUTTONDOWN:
		MouseButton = (HIWORD(wParam) & XBUTTON1) ? EMouseButtons::Thumb01 : EMouseButtons::Thumb02;
		break;
	default:
		check(0);
	}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	if (bMouseUp)
	{
		bMouseButtonDown[MouseButton] = false;
		if (bSuppressNextMouseUp[MouseButton])
		{
			bSuppressNextMouseUp[MouseButton] = false;
			return;
		}
		MessageHandler->OnMouseUp(MouseButton, CursorPos);
	}
	else
	{
		bMouseButtonDown[MouseButton] = true;
		bSuppressNextMouseUp[MouseButton] = false;
		if (bDoubleClick)
		{
			MessageHandler->OnMouseDoubleClick(Window, MouseButton, CursorPos);
		}
		else
		{
			MessageHandler->OnMouseDown(Window, MouseButton, CursorPos);
		}
	}
}

void FWindowsMessageInputDevice::ProcessMouseMove()
{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	MessageHandler->OnMouseMove();
}

FWindowsMessageInputDevice::EMouseMoveSource FWindowsMessageInputDevice::ResolveMouseMoveSource(HWND hwnd, uint32 msg, LPARAM lParam, FVector2D& OutPreviousPosition)
{
	POINT Point;
	Point.x = GET_X_LPARAM(lParam);
	Point.y = GET_Y_LPARAM(lParam);
	if (msg != WM_NCMOUSEMOVE)
	{
		// Client coordinates; WM_NCMOUSEMOVE already reports screen coordinates.
		::ClientToScreen(hwnd, &Point);
	}

	// A hardware move's message carries the cursor position the system recorded for it, so the two agree exactly; a
	// posted or replayed move carries whatever position its sender chose while the system still recorded where the OS
	// cursor really was. ::GetMessagePos reads that record for the message being dispatched (this runs from the window
	// procedure). ::GetCursorPos would race the cursor's later movement, so it is only consulted to learn whether the
	// OS cursor is available at all, which it is not while the input desktop is not this process's (locked workstation).
	const DWORD MessagePos = ::GetMessagePos();
	const bool bHardwareMove = GET_X_LPARAM(MessagePos) == Point.x && GET_Y_LPARAM(MessagePos) == Point.y;
	POINT OSPoint;
	const bool bOSCursorAvailable = !!::GetCursorPos(&OSPoint);
	const bool bUseEvents = FWindowsCursor::IsUsingEventsForDeviceInput();

	if (bUseEvents && bHardwareMove && !FWindowsPlatformApplicationMisc::IsThisApplicationForeground())
	{
		return EMouseMoveSource::Ignored;
	}

	// The reference for a converted move is the previous message, not the tracked position: a programmatic warp in
	// between (a viewport re-centring its hidden cursor during capture) would otherwise turn every delta into an offset
	// from the warp point, and a sweep of small steps into an accelerating turn.
	FWindowsCursor& Cursor = static_cast<FWindowsCursor&>(*WindowsApplication.Cursor);
	OutPreviousPosition = (bOSCursorAvailable && !bUseEvents) ? FVector2D(OSPoint.x, OSPoint.y) : Cursor.GetLastMessagePosition();
	Cursor.SetPositionFromMessage(FVector2D(Point.x, Point.y));

	return (!bOSCursorAvailable || (bUseEvents && !bHardwareMove)) ? EMouseMoveSource::Message : EMouseMoveSource::OSCursor;
}

void FWindowsMessageInputDevice::ActivateForInjectedInput()
{
	if (!FWindowsPlatformApplicationMisc::IsThisApplicationForeground())
	{
		MessageHandler->OnApplicationActivationChanged(true);
	}
}

void FWindowsMessageInputDevice::ProcessMouseMoveAsRawDelta(const FVector2D& PreviousPosition)
{
	const FVector2D Delta = static_cast<FWindowsCursor&>(*WindowsApplication.Cursor).GetLastMessagePosition() - PreviousPosition;
	if (!Delta.IsNearlyZero())
	{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
		MessageHandler->OnRawMouseMove(FMath::RoundToInt32(Delta.X), FMath::RoundToInt32(Delta.Y));
	}
}

void FWindowsMessageInputDevice::ProcessMouseWheel(WPARAM wParam, LPARAM lParam)
{
	const float SpinFactor = 1 / 120.0f;
	const SHORT WheelDelta = GET_WHEEL_DELTA_WPARAM(wParam);

	POINT CursorPoint;
	CursorPoint.x = GET_X_LPARAM(lParam);
	CursorPoint.y = GET_Y_LPARAM(lParam);

	const FVector2D CursorPos(CursorPoint.x, CursorPoint.y);
	static_cast<FWindowsCursor&>(*WindowsApplication.Cursor).SetPositionFromMessage(CursorPos);

PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	MessageHandler->OnMouseWheel(static_cast<float>(WheelDelta) * SpinFactor, CursorPos);
}

void FWindowsMessageInputDevice::ProcessTouch(HWND hwnd, WPARAM wParam, LPARAM lParam, const TSharedPtr<FWindowsWindow>& Window)
{
	UINT InputCount = LOWORD(wParam);
	if (InputCount > 0)
	{
		TUniquePtr<TOUCHINPUT[]> Inputs = MakeUnique<TOUCHINPUT[]>(InputCount);
		if (GetTouchInputInfo((HTOUCHINPUT)lParam, InputCount, Inputs.Get(), sizeof(TOUCHINPUT)))
		{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
			FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), TouchInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS

			for (uint32 i = 0; i < InputCount; i++)
			{
				TOUCHINPUT Input = Inputs[i];
				FVector2D Location((float)Input.x / 100.0f, (float)Input.y / 100.0f);
				if (Input.dwFlags & TOUCHEVENTF_DOWN)
				{
					int32 TouchIndex = GetTouchIndexForID(Input.dwID);
					if (TouchIndex == INDEX_NONE)
					{
						TouchIndex = GetFirstFreeTouchIndex();
						check(TouchIndex >= 0);

						TouchInfoArray[TouchIndex].TouchID = TOptional<int32>(Input.dwID);
						TouchInfoArray[TouchIndex].bHasMoved = false;
						TouchInfoArray[TouchIndex].PreviousLocation = Location;

						UE_LOGF(LogWindowsMessageInput, Verbose, "OnTouchStarted at (%f, %f), finger %d (system touch id %d)", Location.X, Location.Y, TouchIndex, Input.dwID);
						MessageHandler->OnTouchStarted(Window, Location, 1.0f, TouchIndex, 0);
					}
				}
				else if (Input.dwFlags & TOUCHEVENTF_MOVE)
				{
					int32 TouchIndex = GetTouchIndexForID(Input.dwID);
					if (TouchIndex >= 0)
					{
						UE_LOGF(LogWindowsMessageInput, Verbose, "OnTouchMoved at (%f, %f), finger %d (system touch id %d)", Location.X, Location.Y, TouchIndex, Input.dwID);

						if (bEnableFirstTouchEvent)
						{
							// track first move event, for helping with "pop" on the filtered small movements
							if (!TouchInfoArray[TouchIndex].bHasMoved)
							{
								if (TouchInfoArray[TouchIndex].PreviousLocation != Location)
								{
									TouchInfoArray[TouchIndex].bHasMoved = true;
									MessageHandler->OnTouchFirstMove(Location, 1.0f, TouchIndex, 0);
								}
							}
						}

						TouchInfoArray[TouchIndex].PreviousLocation = Location;
						MessageHandler->OnTouchMoved(Location, 1.0f, TouchIndex, 0);
					}
				}
				else if (Input.dwFlags & TOUCHEVENTF_UP)
				{
					int32 TouchIndex = GetTouchIndexForID(Input.dwID);
					if (TouchIndex >= 0)
					{
						TouchInfoArray[TouchIndex].TouchID = TOptional<int32>();
						UE_LOGF(LogWindowsMessageInput, Verbose, "OnTouchEnded at (%f, %f), finger %d (system touch id %d)", Location.X, Location.Y, TouchIndex, Input.dwID);
						MessageHandler->OnTouchEnded(Location, TouchIndex, 0);
					}
				}
			}
			CloseTouchInputHandle((HTOUCHINPUT)lParam);
		}
	}
}

bool FWindowsMessageInputDevice::ProcessPointer(uint32 msg, WPARAM wParam, const TSharedPtr<FWindowsWindow>& Window)
{
	const int32 PointerId = GET_POINTERID_WPARAM(wParam);

	// Touch input is handled using WM_POINTER instead of WM_TOUCH (avoids WM_TOUCH generating duplicate mouse
	// messages). Determine whether we own this pointer; if not, let DefWindowProc translate it to mouse messages.
	POINTER_INPUT_TYPE Type;
	POINTER_TOUCH_INFO TouchInfo;
	POINTER_PEN_INFO PenInfo;
	POINTER_INFO* PointerInfo = nullptr;

	if (GetPointerType(PointerId, &Type))
	{
		if (bUsePointerMessagesForTouch && Type == PT_TOUCH)
		{
			if (GetPointerTouchInfo(PointerId, &TouchInfo))
			{
				PointerInfo = &TouchInfo.pointerInfo;
			}
		}
		else if (bUsePointerMessagesForPen && Type == PT_PEN)
		{
			if (GetPointerPenInfo(PointerId, &PenInfo))
			{
				PointerInfo = &PenInfo.pointerInfo;
			}
		}
	}

	if (PointerInfo == nullptr)
	{
		return false;
	}

	const FVector2D Location(PointerInfo->ptPixelLocation.x, PointerInfo->ptPixelLocation.y);

PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), TouchInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS

	switch (msg)
	{
	case WM_POINTERDOWN:
	{
		int32 TouchIndex = GetTouchIndexForID(PointerId);
		if (TouchIndex == INDEX_NONE)
		{
			TouchIndex = GetFirstFreeTouchIndex();
			check(TouchIndex >= 0);

			TouchInfoArray[TouchIndex].TouchID = TOptional<int32>(PointerId);
			TouchInfoArray[TouchIndex].bHasMoved = false;
			TouchInfoArray[TouchIndex].PreviousLocation = Location;

			UE_LOGF(LogWindowsMessageInput, Verbose, "OnTouchStarted at (%f, %f), finger %d (system touch id %d)", Location.X, Location.Y, TouchIndex, PointerId);
			MessageHandler->OnTouchStarted(Window, Location, 1.0f, TouchIndex, 0);
		}
		break;
	}
	case WM_POINTERUPDATE:
	{
		int32 TouchIndex = GetTouchIndexForID(PointerId);
		if (TouchIndex >= 0)
		{
			UE_LOGF(LogWindowsMessageInput, Verbose, "OnTouchMoved at (%f, %f), finger %d (system touch id %d)", Location.X, Location.Y, TouchIndex, PointerId);

			if (bEnableFirstTouchEvent)
			{
				// track first move event, for helping with "pop" on the filtered small movements
				if (!TouchInfoArray[TouchIndex].bHasMoved)
				{
					if (TouchInfoArray[TouchIndex].PreviousLocation != Location)
					{
						TouchInfoArray[TouchIndex].bHasMoved = true;
						MessageHandler->OnTouchFirstMove(Location, 1.0f, TouchIndex, 0);
					}
				}
			}

			TouchInfoArray[TouchIndex].PreviousLocation = Location;
			MessageHandler->OnTouchMoved(Location, 1.0f, TouchIndex, 0);
		}
		break;
	}
	case WM_POINTERUP:
	{
		int32 TouchIndex = GetTouchIndexForID(PointerId);
		if (TouchIndex >= 0)
		{
			TouchInfoArray[TouchIndex].TouchID = TOptional<int32>();
			UE_LOGF(LogWindowsMessageInput, Verbose, "OnTouchEnded at (%f, %f), finger %d (system touch id %d)", Location.X, Location.Y, TouchIndex, PointerId);
			MessageHandler->OnTouchEnded(Location, TouchIndex, 0);
		}
		break;
	}
	default:
		break;
	}

	return true;
}

void FWindowsMessageInputDevice::ProcessRawInput(HWND hwnd, WPARAM wParam, LPARAM lParam)
{
	uint32 Size = 0;
	if (::GetRawInputData((HRAWINPUT)lParam, RID_INPUT, nullptr, &Size, sizeof(RAWINPUTHEADER)) != 0)
	{
		return;
	}

	void* const RawData = FMemory_Alloca(Size);
	if (::GetRawInputData((HRAWINPUT)lParam, RID_INPUT, RawData, &Size, sizeof(RAWINPUTHEADER)) != Size)
	{
		return;
	}

	const RAWINPUT* const Raw = static_cast<RAWINPUT*>(RawData);

	if (Raw->header.dwType == RIM_TYPEMOUSE)
	{
		if (!UE::WindowsMessageInput::bProcessMouse)
		{
			return;
		}

		FRawMouseInputResult Result;
		ProcessRawMouseInput(Raw->data.mouse, Result);

PRAGMA_DISABLE_DEPRECATION_WARNINGS
		FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS

		if (Result.bIsAbsoluteInput)
		{
			if (bSimulatingHighPrecisionMouseInputForRDP)
			{
				if (Result.bSimulateRelativeMovement)
				{
					MessageHandler->OnRawMouseMove(Result.DeltaX, Result.DeltaY);
				}
			}
			else
			{
				// Absolute raw input (tablet or virtual desktop): use a mouse move to recover relative motion.
				MessageHandler->OnMouseMove();
			}
		}
		else
		{
			MessageHandler->OnRawMouseMove(Result.DeltaX, Result.DeltaY);
		}
	}
	else if (Raw->header.dwType == RIM_TYPEKEYBOARD)
	{
		const RAWKEYBOARD& Keyboard = Raw->data.keyboard;

		// Keyboard buffer overrun / invalid packets carry no usable key.
		if ((Keyboard.MakeCode == KEYBOARD_OVERRUN_MAKE_CODE) || (Keyboard.VKey == 0xFF))
		{
			return;
		}

		const USHORT Flags = Keyboard.Flags;
		const USHORT Win32Key = Keyboard.VKey;
		int32 ActualKey = Win32Key;
		switch (Win32Key)
		{
		case VK_MENU:
			ActualKey = (Flags & RI_KEY_E0) ? VK_RMENU : VK_LMENU;
			break;
		case VK_CONTROL:
			ActualKey = (Flags & RI_KEY_E0) ? VK_RCONTROL : VK_LCONTROL;
			break;
		case VK_SHIFT:
			ActualKey = (Keyboard.MakeCode == 0x36) ? VK_RSHIFT : VK_LSHIFT;
			break;
		default:
			// No translation needed
			break;
		}

		const bool bKeyDown = !(Flags & RI_KEY_BREAK);
		switch (ActualKey)
		{
		case VK_LMENU:    WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftAlt, bKeyDown); break;
		case VK_RMENU:    WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightAlt, bKeyDown); break;
		case VK_LCONTROL: WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftControl, bKeyDown); break;
		case VK_RCONTROL: WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightControl, bKeyDown); break;
		case VK_LSHIFT:   WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::LeftShift, bKeyDown); break;
		case VK_RSHIFT:   WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::RightShift, bKeyDown); break;
		case VK_CAPITAL:
			// Toggle-key: raw input has no equivalent of WM_KEYDOWN's post-toggle GetKeyState, so track it ourselves.
			if (bKeyDown)
			{
				WindowsApplication.SetModifierKeyState(FWindowsApplication::EModifierKey::CapsLock, !WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::CapsLock));
			}
			break;
		default:
			break;
		}

		if (ActualKey < UE_ARRAY_COUNT(bRawKeyDown) && !UE::WindowsMessageInput::bProcessKeyboard)
		{
			// Another source reports the key, but Alt+F4 and Print Screen still need handling. The tracking keeps an
			// auto-repeat from repeating them and is reset when the keyboard is taken back.
			const bool bIsNewPress = bKeyDown && !bRawKeyDown[ActualKey];
			bRawKeyDown[ActualKey] = bKeyDown;
			if (bIsNewPress)
			{
				HandleRawWindowKey(hwnd, ActualKey);
			}
		}
		else if (ActualKey < UE_ARRAY_COUNT(bRawKeyDown))
		{
			// Raw input reports auto-repeats as fresh key-makes; only the first press emits a key-down. The raw
			// path never synthesizes OnKeyChar (no WM_CHAR while RIDEV_NOLEGACY is active).
			const uint32 CharCode = (!bKeyDown || !bRawKeyDown[ActualKey])
				? ::MapVirtualKeyW(Win32Key, MAPVK_VK_TO_CHAR)
				: 0;

PRAGMA_DISABLE_DEPRECATION_WARNINGS
			FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
			if (bKeyDown)
			{
				bSuppressNextKeyUp[ActualKey] = false;
				if (!bRawKeyDown[ActualKey])
				{
					// Track the key before emitting it, mirroring ProcessKeyDown's reentrancy handling
					bRawKeyDown[ActualKey] = true;

					MessageHandler->OnKeyDown(ActualKey, CharCode, false);

					HandleRawWindowKey(hwnd, ActualKey);
				}
			}
			else
			{
				bRawKeyDown[ActualKey] = false;

				if (bSuppressNextKeyUp[ActualKey])
				{
					bSuppressNextKeyUp[ActualKey] = false;
				}
				else
				{
					MessageHandler->OnKeyUp(ActualKey, CharCode, false);
				}
			}
		}
		else
		{
			checkNoEntry();
		}
	}
}

void FWindowsMessageInputDevice::HandleRawWindowKey(HWND hwnd, int32 ActualKey)
{
	// Raw keyboard uses RIDEV_NOLEGACY, so there is no DefWindowProc or system capture to do this.
	const bool bAltDown = WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::LeftAlt) || WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::RightAlt);
	if (ActualKey == VK_SNAPSHOT)
	{
		HandleRawPrintScreen(hwnd, bAltDown);
	}
	else if (bAltDown &&
		(ActualKey == VK_F4) &&
		!WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::LeftControl) &&
		!WindowsApplication.GetModifierKeyState(FWindowsApplication::EModifierKey::RightControl))
	{
		UE_LOGF(LogWindowsMessageInput, Log, "Alt-F4 pressed during raw keyboard input");
		::PostMessageW(hwnd, WM_CLOSE, 0, 0);
	}
}

void FWindowsMessageInputDevice::RefreshModifierKeysForSwallowedRawInput(LPARAM lParam)
{
	RAWINPUTHEADER Header;
	uint32 Size = sizeof(Header);
	if (::GetRawInputData((HRAWINPUT)lParam, RID_HEADER, &Header, &Size, sizeof(RAWINPUTHEADER)) == sizeof(Header) &&
		Header.dwType == RIM_TYPEKEYBOARD)
	{
		WindowsApplication.UpdateAllModifierKeyStates();
	}
}

void FWindowsMessageInputDevice::ProcessRawMouseInput(const RAWMOUSE& Mouse, FRawMouseInputResult& OutResult)
{
	OutResult.bIsAbsoluteInput = (Mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == MOUSE_MOVE_ABSOLUTE;
	if (OutResult.bIsAbsoluteInput)
	{
		if (bSimulatingHighPrecisionMouseInputForRDP)
		{
			const bool IsVirtualScreen = (Mouse.usFlags & MOUSE_VIRTUAL_DESKTOP) == MOUSE_VIRTUAL_DESKTOP;

			// Get the new cursor position
			POINT CursorPoint;
			const int32 Left = IsVirtualScreen ? GetSystemMetrics(SM_XVIRTUALSCREEN) : 0;
			const int32 Top = IsVirtualScreen ? GetSystemMetrics(SM_YVIRTUALSCREEN) : 0;
			const int32 Width = GetSystemMetrics(IsVirtualScreen ? SM_CXVIRTUALSCREEN : SM_CXSCREEN);
			const int32 Height = GetSystemMetrics(IsVirtualScreen ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);

			CursorPoint.x = (LONG)(((LONGLONG)Mouse.lLastX * (LONGLONG)Width) / 65535LL) + Left;
			CursorPoint.y = (LONG)(((LONGLONG)Mouse.lLastY * (LONGLONG)Height) / 65535LL) + Top;

			if (!bHasReferenceReport)
			{
				// The position read at the start can be a wrap the client has not applied yet, so the first report only sets the reference.
				bHasReferenceReport = true;
				LastCursorPoint = FIntPoint(CursorPoint.x, CursorPoint.y);
				return;
			}

			// Slate can lock the cursor to a viewport after high precision mode starts, so the wrap edges come from the current clip.
			::GetClipCursor(&ClipCursorRect);

			const int32 ClipWidth = ClipCursorRect.right - ClipCursorRect.left;
			const int32 ClipHeight = ClipCursorRect.bottom - ClipCursorRect.top;

			// Only rejects reports that cannot be one movement, so it comes from the screen: a fast move across a small clip must still pass.
			const int32 DeltaWidthMax = static_cast<int32>(static_cast<float>(Width) * 0.4f);
			const int32 DeltaHeightMax = static_cast<int32>(static_cast<float>(Height) * 0.4f);

			const POINT CursorPointNoWrap = CursorPoint;

			// Calculate the cursor delta from the last position
			// We do this prior to any wrapping for continuous input as that would mean an incorrect delta we'd just ignore
			int32 DeltaX = CursorPoint.x - LastCursorPoint.X;
			int32 DeltaY = CursorPoint.y - LastCursorPoint.Y;

			// Always skip wrapping if no movement has occurred.
			bool bAcceptingPreWrapDelta = DeltaX == 0 && DeltaY == 0;

			if (bAwaitingWrapFromClient && !bAcceptingPreWrapDelta)
			{
				const int32 DeltaXPreWrap = CursorPoint.x - LastCursorPointPreWrap.X;
				const int32 DeltaYPreWrap = CursorPoint.y - LastCursorPointPreWrap.Y;

				const int32 DeltaLen = (DeltaX * DeltaX) + (DeltaY * DeltaY);
				const int32 DeltaPreWrapLen = (DeltaXPreWrap * DeltaXPreWrap) + (DeltaYPreWrap * DeltaYPreWrap);

				if (DeltaPreWrapLen < DeltaLen)
				{
					// The client sent this before it applied our wrap, so the delta is measured from its previous report, never across the wrap.
					bAcceptingPreWrapDelta = true;

					DeltaX = DeltaXPreWrap;
					DeltaY = DeltaYPreWrap;
					LastCursorPointPreWrap.X = CursorPoint.x;
					LastCursorPointPreWrap.Y = CursorPoint.y;

					// The client can miss a pointer update, so the wrap is sent again until the client applies it.
					--NumPreWrapMsgsToRespect;
					if (NumPreWrapMsgsToRespect <= 0)
					{
						MessageHandler->SetCursorPos(FVector2D(WrapTarget.X, WrapTarget.Y));
						++NumResentWrapsInFlight;
						NumPreWrapMsgsToRespect = 10;
					}
				}
				else
				{
					// The client has applied the wrap. A later report near the position before the wrap is a real move toward it.
					bAwaitingWrapFromClient = false;
				}
			}
			else if (NumResentWrapsInFlight > 0 && !bAcceptingPreWrapDelta)
			{
				const int32 DeltaXFromWrap = CursorPoint.x - WrapTarget.X;
				const int32 DeltaYFromWrap = CursorPoint.y - WrapTarget.Y;

				const int32 DeltaLen = (DeltaX * DeltaX) + (DeltaY * DeltaY);
				const int32 DeltaFromWrapLen = (DeltaXFromWrap * DeltaXFromWrap) + (DeltaYFromWrap * DeltaYFromWrap);

				if (DeltaFromWrapLen < DeltaLen)
				{
					// A re-sent wrap landed after an earlier copy and moved the client back to the target, so only the movement after it is input.
					DeltaX = DeltaXFromWrap;
					DeltaY = DeltaYFromWrap;
					--NumResentWrapsInFlight;
				}
			}

			if (!bAcceptingPreWrapDelta)
			{
				// Wrap and set cursor position if necessary
				const int32 WrapLeeway = 50; // We add some leeway on the wrap so that if the user is doing small movements near the border we don't wrap back and forth constantly
				const int32 TopEdge = ClipCursorRect.top + int32(0.1f * float(ClipHeight));
				const int32 BottomEdge = ClipCursorRect.top + int32(0.9f * float(ClipHeight));
				const int32 LeftEdge = ClipCursorRect.left + int32(0.1f * float(ClipWidth));
				const int32 RightEdge = ClipCursorRect.left + int32(0.9f * float(ClipWidth));

				bool bSet = false;
				if (CursorPoint.y < TopEdge) { CursorPoint.y = BottomEdge - WrapLeeway;	bSet = true; }
				else if (CursorPoint.y > BottomEdge) { CursorPoint.y = TopEdge + WrapLeeway; bSet = true; }

				if (CursorPoint.x < LeftEdge) { CursorPoint.x = RightEdge - WrapLeeway;	bSet = true; }
				else if (CursorPoint.x > RightEdge) { CursorPoint.x = LeftEdge + WrapLeeway; bSet = true; }

				if (bSet)
				{
					MessageHandler->SetCursorPos(FVector2D(CursorPoint.x, CursorPoint.y));
					LastCursorPoint.X = CursorPoint.x;
					LastCursorPoint.Y = CursorPoint.y;

					bAwaitingWrapFromClient = true;
					WrapTarget = FIntPoint(CursorPoint.x, CursorPoint.y);
					NumResentWrapsInFlight = 0;
					NumPreWrapMsgsToRespect = 10;
					LastCursorPointPreWrap.X = CursorPointNoWrap.x;
					LastCursorPointPreWrap.Y = CursorPointNoWrap.y;
				}

				LastCursorPoint.X = CursorPoint.x;
				LastCursorPoint.Y = CursorPoint.y;
			}

			// Send a delta assuming it's not zero or beyond our max delta
			OutResult.bSimulateRelativeMovement = (DeltaX != 0 || DeltaY != 0) && FMath::Abs(DeltaX) < DeltaWidthMax && FMath::Abs(DeltaY) < DeltaHeightMax;
			OutResult.DeltaX = DeltaX;
			OutResult.DeltaY = DeltaY;
		}
	}
	else
	{
		// Since raw input is coming in as relative it is likely a traditional mouse device
		OutResult.DeltaX = Mouse.lLastX;
		OutResult.DeltaY = Mouse.lLastY;
	}
}

void FWindowsMessageInputDevice::ProcessWorkerInputs()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(WindowsMessageInput_ProcessWorkerInputs);

PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS

	int32 xPosRelative = 0;
	int32 yPosRelative = 0;

	const auto FlushRelativeMovement =
		[this, &xPosRelative, &yPosRelative]()
		{
			if (xPosRelative || yPosRelative)
			{
				MessageHandler->OnRawMouseMove(xPosRelative, yPosRelative);
				xPosRelative = 0;
				yPosRelative = 0;
			}
		};

	EMouseButtons::Type PrimaryMouseButton = EMouseButtons::Left;
	EMouseButtons::Type SecondaryMouseButton = EMouseButtons::Right;
	if (GetSystemMetrics(SM_SWAPBUTTON))
	{
		Swap(PrimaryMouseButton, SecondaryMouseButton);
	}

	// The queue is always drained so it cannot grow while another source owns the mouse; only the emission is skipped.
	const bool bEmitMouseEvents = UE::WindowsMessageInput::bProcessMouse;

	for (uint32 InputIndex = 0, InputCount = UE::WindowsMessageInput::RawInputThread::FWindowsRawInputRunnable::TakeMouseInputCount(); InputIndex < InputCount; ++InputIndex)
	{
		RAWMOUSE Mouse;
		UE::WindowsMessageInput::RawInputThread::FWindowsRawInputRunnable::PopMouseInput(Mouse);
		if (!bEmitMouseEvents)
		{
			continue;
		}

		FRawMouseInputResult Result;
		ProcessRawMouseInput(Mouse, Result);

		if (Result.bIsAbsoluteInput)
		{
			if (bSimulatingHighPrecisionMouseInputForRDP)
			{
				if (Result.bSimulateRelativeMovement)
				{
					FlushRelativeMovement();

					MessageHandler->OnRawMouseMove(Result.DeltaX, Result.DeltaY);
				}
			}
			else
			{
				FlushRelativeMovement();

				// Since the raw input is coming in as absolute it is likely the user is using a tablet
				// or perhaps is interacting through a virtual desktop
				MessageHandler->OnMouseMove();
			}
		}
		else
		{
			xPosRelative += Result.DeltaX;
			yPosRelative += Result.DeltaY;
		}

		const USHORT ButtonFlags = Mouse.usButtonFlags;
		if (ButtonFlags)
		{
			FlushRelativeMovement();

			TSharedPtr<FWindowsWindow> Window;

			POINT ButtonCursorPoint;
			if (::GetCursorPos(&ButtonCursorPoint))
			{
				const HWND hWnd = ::WindowFromPoint(ButtonCursorPoint);
				if (hWnd)
				{
					Window = WindowsApplication.FindWindowByHWND(hWnd);
				}
			}
			else
			{
				UE_LOGF(LogWindowsMessageInput, Error, "Could not GetCursorPos for raw input. Error code: %u", GetLastError());
				ButtonCursorPoint.x = 0;
				ButtonCursorPoint.y = 0;
			}

			const FVector2D ButtonCursorPos = FVector2D(ButtonCursorPoint.x, ButtonCursorPoint.y);
			const double CurrentTime = FPlatformTime::Seconds();

			ProcessMouseButton(CurrentTime, Window, ButtonFlags, RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP, PrimaryMouseButton, ButtonCursorPos);
			ProcessMouseButton(CurrentTime, Window, ButtonFlags, RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_UP, SecondaryMouseButton, ButtonCursorPos);
			ProcessMouseButton(CurrentTime, Window, ButtonFlags, RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP, EMouseButtons::Middle, ButtonCursorPos);
			ProcessMouseButton(CurrentTime, Window, ButtonFlags, RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP, EMouseButtons::Thumb01, ButtonCursorPos);
			ProcessMouseButton(CurrentTime, Window, ButtonFlags, RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP, EMouseButtons::Thumb02, ButtonCursorPos);

			if (ButtonFlags & RI_MOUSE_WHEEL)
			{
				SHORT SignedDistance;
				memcpy(&SignedDistance, &Mouse.usButtonData, sizeof(SignedDistance));
				MessageHandler->OnMouseWheel(static_cast<float>(SignedDistance) / WHEEL_DELTA, ButtonCursorPos);
			}
		}
	}

	FlushRelativeMovement();
}

void FWindowsMessageInputDevice::ProcessMouseButton(double CurrentTime, const TSharedPtr<FGenericWindow>& Window, USHORT ButtonFlags, USHORT DownFlag, USHORT UpFlag, EMouseButtons::Type MouseButton, FVector2D CursorPos)
{
	if (ButtonFlags & DownFlag)
	{
		constexpr float MouseDoubleClickDelay = 0.5f;

		bMouseButtonDown[MouseButton] = true;
		bSuppressNextMouseUp[MouseButton] = false;

		const bool bHasDoubleClick = (CurrentTime <= RepeatTime[MouseButton]);
		if (bHasDoubleClick)
		{
			MessageHandler->OnMouseDoubleClick(Window, MouseButton, CursorPos);
		}
		else
		{
			MessageHandler->OnMouseDown(Window, MouseButton, CursorPos);
		}

		RepeatTime[MouseButton] = CurrentTime + MouseDoubleClickDelay;
	}
	else if (ButtonFlags & UpFlag)
	{
		bMouseButtonDown[MouseButton] = false;
		if (bSuppressNextMouseUp[MouseButton])
		{
			bSuppressNextMouseUp[MouseButton] = false;
			return;
		}
		MessageHandler->OnMouseUp(MouseButton);
	}
}

void FWindowsMessageInputDevice::SyncEmissionWithInputOwnership()
{
	const bool bProcessKeyboard = UE::WindowsMessageInput::bProcessKeyboard;
	if (bEmittingKeyboard != bProcessKeyboard)
	{
		bEmittingKeyboard = bProcessKeyboard;

PRAGMA_DISABLE_DEPRECATION_WARNINGS
		FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
		for (int32 KeyCode = 0; KeyCode < UE_ARRAY_COUNT(bRawKeyDown); ++KeyCode)
		{
			const bool bWasReportedDown = bRawKeyDown[KeyCode];
			bRawKeyDown[KeyCode] = false;
			if (bProcessKeyboard)
			{
				// The press of a key held across the takeback was never reported here, so neither is its release.
				bSuppressNextKeyUp[KeyCode] = (::GetAsyncKeyState(KeyCode) & 0x8000) != 0;
			}
			else
			{
				bSuppressNextKeyUp[KeyCode] = false;
				if (bWasReportedDown)
				{
					MessageHandler->OnKeyUp(KeyCode, ::MapVirtualKey(KeyCode, MAPVK_VK_TO_CHAR), false);
				}
			}
		}
	}

	const bool bProcessMouse = UE::WindowsMessageInput::bProcessMouse;
	if (bEmittingMouse != bProcessMouse)
	{
		bEmittingMouse = bProcessMouse;

		// GetAsyncKeyState reads the physical buttons, before the primary/secondary swap.
		const bool bSwapButtons = ::GetSystemMetrics(SM_SWAPBUTTON) != 0;
		struct FMouseButtonKeyCode
		{
			EMouseButtons::Type MouseButton;
			int32 KeyCode;
		};
		const FMouseButtonKeyCode MouseButtonKeyCodes[] =
		{
			{ EMouseButtons::Left, bSwapButtons ? VK_RBUTTON : VK_LBUTTON },
			{ EMouseButtons::Right, bSwapButtons ? VK_LBUTTON : VK_RBUTTON },
			{ EMouseButtons::Middle, VK_MBUTTON },
			{ EMouseButtons::Thumb01, VK_XBUTTON1 },
			{ EMouseButtons::Thumb02, VK_XBUTTON2 },
		};

PRAGMA_DISABLE_DEPRECATION_WARNINGS
		FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
		for (const FMouseButtonKeyCode& MouseButtonKeyCode : MouseButtonKeyCodes)
		{
			const EMouseButtons::Type MouseButton = MouseButtonKeyCode.MouseButton;
			const bool bWasReportedDown = bMouseButtonDown[MouseButton];
			bMouseButtonDown[MouseButton] = false;
			if (bProcessMouse)
			{
				bSuppressNextMouseUp[MouseButton] = (::GetAsyncKeyState(MouseButtonKeyCode.KeyCode) & 0x8000) != 0;
			}
			else
			{
				bSuppressNextMouseUp[MouseButton] = false;
				if (bWasReportedDown)
				{
					MessageHandler->OnMouseUp(MouseButton);
				}
			}
		}
	}
}

void FWindowsMessageInputDevice::CheckForShiftUpEvents(int32 KeyCode)
{
	check(KeyCode == VK_LSHIFT || KeyCode == VK_RSHIFT);

	// Since VK_SHIFT doesn't get an up message if the other shift key is held we need to poll for it
	const FWindowsApplication::EModifierKey::Type ModifierKeyIndex = KeyCode == VK_LSHIFT ? FWindowsApplication::EModifierKey::LeftShift : FWindowsApplication::EModifierKey::RightShift;
	if (WindowsApplication.GetModifierKeyState(ModifierKeyIndex) && ((::GetKeyState(KeyCode) & 0x8000) == 0))
	{
		WindowsApplication.SetModifierKeyState(ModifierKeyIndex, false);
		bRawKeyDown[KeyCode] = false;

		if (!UE::WindowsMessageInput::bProcessKeyboard)
		{
			return;
		}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
		FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
		MessageHandler->OnKeyUp(KeyCode, 0, false);
	}
}

void FWindowsMessageInputDevice::ClearStaleKeyDownTracking()
{
	// Only clear: the live state can already reflect a press whose keydown has not been processed yet and
	// must classify as fresh. No key up is synthesized from this repair for the same reason - the live
	// state can equally lead a genuine release still pending, which would then deliver twice. The shift-up
	// poll may synthesize because queue-synchronized state cannot lead.
	for (int32 KeyCode = 0; KeyCode < UE_ARRAY_COUNT(bRawKeyDown); ++KeyCode)
	{
		if (bRawKeyDown[KeyCode] && ((::GetAsyncKeyState(KeyCode) & 0x8000) == 0))
		{
			bRawKeyDown[KeyCode] = false;
		}
	}
}

void FWindowsMessageInputDevice::ClearReleasedModifierKeys()
{
	struct FModifierKeyCode
	{
		int32 KeyCode;
		FWindowsApplication::EModifierKey::Type ModifierKey;
	};
	static constexpr FModifierKeyCode ModifierKeyCodes[] =
	{
		{ VK_LSHIFT, FWindowsApplication::EModifierKey::LeftShift },
		{ VK_RSHIFT, FWindowsApplication::EModifierKey::RightShift },
		{ VK_LCONTROL, FWindowsApplication::EModifierKey::LeftControl },
		{ VK_RCONTROL, FWindowsApplication::EModifierKey::RightControl },
		{ VK_LMENU, FWindowsApplication::EModifierKey::LeftAlt },
		{ VK_RMENU, FWindowsApplication::EModifierKey::RightAlt },
	};

	// Only clear: marking a queued press as held would misclassify it as a repeat.
	for (const FModifierKeyCode& ModifierKeyCode : ModifierKeyCodes)
	{
		if (WindowsApplication.GetModifierKeyState(ModifierKeyCode.ModifierKey) && ((::GetAsyncKeyState(ModifierKeyCode.KeyCode) & 0x8000) == 0))
		{
			WindowsApplication.SetModifierKeyState(ModifierKeyCode.ModifierKey, false);
			bRawKeyDown[ModifierKeyCode.KeyCode] = false;
			bSuppressNextKeyUp[ModifierKeyCode.KeyCode] = true;

			if (!UE::WindowsMessageInput::bProcessKeyboard)
			{
				continue;
			}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
			FInputDeviceScope InputScope(nullptr, WindowsMessageInputClassName, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice().GetId(), KBMInputHardwareName);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
			MessageHandler->OnKeyUp(ModifierKeyCode.KeyCode, 0, false);
		}
	}
}

int32 FWindowsMessageInputDevice::GetTouchIndexForID(int32 TouchID)
{
	for (int32 Index = 0; Index < TouchInfoArray.Num(); ++Index)
	{
		if (TouchInfoArray[Index].TouchID.IsSet() && TouchInfoArray[Index].TouchID.GetValue() == TouchID)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

int32 FWindowsMessageInputDevice::GetFirstFreeTouchIndex()
{
	for (int32 Index = 0; Index < TouchInfoArray.Num(); ++Index)
	{
		if (!TouchInfoArray[Index].TouchID.IsSet())
		{
			return Index;
		}
	}

	return TouchInfoArray.Add(FTouchInfo());
}

void FWindowsMessageInputDevice::HandleSetHighPrecisionMouseMode(bool bEnable, const TSharedPtr<FGenericWindow>& InWindow)
{
	// FWindowsApplication has already cached bUsingHighPrecisionMouseInput; here we own the actual raw-input
	// registration, the RDP cursor-wrap simulation state, and the worker thread.
	if (ShouldSimulateRawInput())
	{
		if (bEnable)
		{
			bSimulatingHighPrecisionMouseInputForRDP = true;

			POINT CursorPos;
			::GetCursorPos(&CursorPos);

			::GetClipCursor(&ClipCursorRect);

			LastCursorPoint = FIntPoint(CursorPos.x, CursorPos.y);

			LastCursorPointPreWrap = FIntPoint::ZeroValue;
			NumPreWrapMsgsToRespect = 0;
			bAwaitingWrapFromClient = false;
			WrapTarget = FIntPoint::ZeroValue;
			NumResentWrapsInFlight = 0;
			bHasReferenceReport = false;
		}
		else
		{
			bSimulatingHighPrecisionMouseInputForRDP = false;
		}
	}

	HighPrecisionMouseInputWindowHandle = (bEnable && InWindow.IsValid()) ? (HWND)InWindow->GetOSWindowHandle() : nullptr;

	// NOTE: Currently has to be created every time due to conflicts with DirectInput used by the wx unrealed
	if (!bEnable || (bCachedUseWorkerThreadForRawInput != UE::WindowsMessageInput::RawInputThread::ShouldUseWorkerThread()))
	{
		UnregisterHighPrecisionMouseMode();
	}
	if (bEnable)
	{
		RegisterHighPrecisionMouseMode();
	}
}

void FWindowsMessageInputDevice::SendPlatformInputEvents()
{
	// PLATFORM-channel raw-input upkeep. The pump (FGenericPlatformInputPump::PollAllDevices) scopes this
	// call to the Platform channel, so with the input thread on, the raw mouse events emitted here route to
	// the platform consumer and reach Slate from the ProcessPlatformInputEvents drain that follows the poll in
	// FSlateApplication::PollGameDeviceState, ahead of FinishedInputThisFrame and the world tick.
	// Refresh the worker-thread-vs-game-thread raw input registration if the CVar changed, then drain
	// whatever raw mouse input the worker thread has accumulated.
	SyncEmissionWithInputOwnership();

	if (WindowsApplication.IsUsingHighPrecisionMouseMode() &&
		(bCachedUseWorkerThreadForRawInput != UE::WindowsMessageInput::RawInputThread::ShouldUseWorkerThread()))
	{
		UnregisterHighPrecisionMouseMode();
		RegisterHighPrecisionMouseMode();
	}

	ProcessWorkerInputs();
}

void FWindowsMessageInputDevice::HandlePostPumpMessages()
{
	// Also runs inside Slate modal loops, where SendPlatformInputEvents does not.
	SyncEmissionWithInputOwnership();

	// Poll for a missed shift key-up. VK_SHIFT does not generate a WM_KEYUP if the other shift key is still
	// held. Polled here (every message pump, including inside Slate modal loops) rather than from
	// SendPlatformInputEvents: the device poll does not run while a modal window is open, and a stuck shift
	// key must clear even there.
	if (!bRawInputKeyboardActive)
	{
		CheckForShiftUpEvents(VK_LSHIFT);
		CheckForShiftUpEvents(VK_RSHIFT);
	}

	// Preserve queued input's modifier state before repairing missed releases.
	if (bClearReleasedModifierKeysAfterPump)
	{
		bClearReleasedModifierKeysAfterPump = false;
		ClearReleasedModifierKeys();
	}
}

void FWindowsMessageInputDevice::RegisterHighPrecisionMouseMode()
{
	const bool bUseWorkerThreadForRawInputLocal = UE::WindowsMessageInput::RawInputThread::ShouldUseWorkerThread();
	if (bUseWorkerThreadForRawInputLocal)
	{
		UE::WindowsMessageInput::RawInputThread::FWindowsRawInputRunnable::Register();
	}
	else
	{
		RAWINPUTDEVICE RawInputDevice;
		RawInputDevice.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
		RawInputDevice.usUsage = 0x02; // HID_USAGE_GENERIC_MOUSE
		RawInputDevice.dwFlags = 0;
		RawInputDevice.hwndTarget = HighPrecisionMouseInputWindowHandle;
		const BOOL bRegistered = ::RegisterRawInputDevices(&RawInputDevice, 1, sizeof(RAWINPUTDEVICE));
		UE_LOGF(LogWindowsMessageInput, Verbose, "Registering game thread for raw input: %d", bRegistered);
	}

	if (bUseRawInputKeyboardDuringHighPrecisionMouse)
	{
		RAWINPUTDEVICE RawInputDevice;
		RawInputDevice.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
		RawInputDevice.usUsage = 0x06; // HID_USAGE_GENERIC_KEYBOARD
		RawInputDevice.dwFlags = RIDEV_NOLEGACY | RIDEV_APPKEYS;
		RawInputDevice.hwndTarget = HighPrecisionMouseInputWindowHandle;
		::RegisterRawInputDevices(&RawInputDevice, 1, sizeof(RAWINPUTDEVICE));
		bClearReleasedModifierKeysAfterPump = true;
	}

	bCachedUseWorkerThreadForRawInput = bUseWorkerThreadForRawInputLocal;
	bRawInputKeyboardActive = bUseRawInputKeyboardDuringHighPrecisionMouse;
}

void FWindowsMessageInputDevice::UnregisterHighPrecisionMouseMode()
{
	if (bRawInputKeyboardActive)
	{
		RAWINPUTDEVICE RawInputDevice;
		RawInputDevice.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
		RawInputDevice.usUsage = 0x06; // HID_USAGE_GENERIC_KEYBOARD
		RawInputDevice.dwFlags = RIDEV_REMOVE;
		RawInputDevice.hwndTarget = nullptr;
		::RegisterRawInputDevices(&RawInputDevice, 1, sizeof(RAWINPUTDEVICE));
		bRawInputKeyboardActive = false;
		bClearReleasedModifierKeysAfterPump = true;
	}

	if (bCachedUseWorkerThreadForRawInput)
	{
		UE::WindowsMessageInput::RawInputThread::FWindowsRawInputRunnable::Unregister();

		// Flush inputs from worker thread
		ProcessWorkerInputs();
	}
	else
	{
		RAWINPUTDEVICE RawInputDevice;
		RawInputDevice.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
		RawInputDevice.usUsage = 0x02; // HID_USAGE_GENERIC_MOUSE
		RawInputDevice.dwFlags = RIDEV_REMOVE;
		RawInputDevice.hwndTarget = nullptr;
		const BOOL bUnregistered = ::RegisterRawInputDevices(&RawInputDevice, 1, sizeof(RAWINPUTDEVICE));
		UE_LOGF(LogWindowsMessageInput, Verbose, "Unregistering game thread for raw input: %d", bUnregistered);

		// Flush inputs on window thread (and other Windows messages)
		MSG Message;
		while (PeekMessage(&Message, nullptr, 0, 0, PM_REMOVE))
		{
			TranslateMessage(&Message);
			DispatchMessage(&Message);
		}
	}
}

#include "Windows/HideWindowsPlatformTypes.h"
