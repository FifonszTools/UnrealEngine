// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "IInputDevice.h"
#include "GenericPlatform/GenericApplicationMessageHandler.h"

// Provides FWindowsApplication, IWindowsMessageHandler, and the Windows types (HWND, RECT, POINT) used here.
#include "Windows/WindowsApplication.h"

#include <atomic>

class FWindowsApplication;
class FWindowsWindow;
class FGenericWindow;

/**
 * Keyboard / mouse / touch input device for Windows.
 *
 * Created and owned by FWindowsApplication (gated by the WindowsApplication.EnableMessageInput CVar, so a
 * project whose keyboard/mouse comes from another source — e.g. GameInput — can turn message-based input
 * off and avoid double-processing; WindowsApplication.MessageInput.ProcessKeyboard / ProcessMouse do the same
 * at runtime while keeping the window-level handling, modifier tracking and touch/pen alive, which is how a
 * GameInput keyboard/mouse takeover is switched on and off without recreating the application). Implements
 * IInputDevice (registered as an external input device, so the
 * engine polls and propagates message handlers to it like any other input device) and IWindowsMessageHandler
 * (so it receives the raw WM_* messages from FWindowsApplication, the same seam the RawInput plugin uses).
 * Owns all interpretation and emission of native Windows input — keyboard VK translation, mouse
 * buttons/move/wheel, raw input (WM_INPUT) including the high-precision-mouse worker thread and RDP
 * cursor-wrap simulation, and touch/pen (WM_TOUCH / WM_POINTER*).
 *
 * Beyond ownership, FWindowsApplication interacts with it only through the standard seams:
 * AddMessageHandler/RemoveMessageHandler for input, SendPlatformInputEvents (the Platform-channel device
 * poll, where the raw-input worker upkeep runs), plus two delegates — OnSetHighPrecisionMouseMode (the
 * high-precision raw-mouse path, since SetHighPrecisionMouseMode is a GenericApplication virtual Slate
 * calls directly on the app) and OnPostPumpMessages (the missed-shift-key-up poll, which must keep firing
 * inside Slate modal loops where the device poll is suppressed).
 *
 * Modifier key state is owned by FWindowsApplication (consumed by GetModifierKeys throughout Slate
 * and the editor). This device pushes modifier transitions back via FWindowsApplication::SetModifierKeyState
 * just before emitting each key event, mirroring the Sony platform's IME modifier handling.
 */
class FWindowsMessageInputDevice : public IInputDevice, public IWindowsMessageHandler
{
public:
	/** Creates the device attached to the given application. Called only by FWindowsApplication. */
	static TSharedRef<FWindowsMessageInputDevice> Create(FWindowsApplication& InWindowsApplication, const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler);

	virtual ~FWindowsMessageInputDevice() override;

	/**
	 * Unregisters from the owning application (message handler, delegates, raw-input registration). Called
	 * from ~FWindowsApplication while its members are still alive: the GenericApplication ExternalInputDevices
	 * array shares ownership of this device and is destroyed after FWindowsApplication's members, so the
	 * device destructor itself must not touch the application.
	 */
	void DetachFromApplication();

	/**
	 * Clears key-down tracking for keys that are no longer physically held. Called whenever the application
	 * refreshes modifier key state after input may have been missed, so a consumed release cannot leave its
	 * tracking bit stuck.
	 */
	void ClearStaleKeyDownTracking();

	//~ Begin IInputDevice interface
	virtual void Tick(float DeltaTime) override {}
	virtual void SendControllerEvents() override {}
	virtual void SendPlatformInputEvents() override;
	virtual void SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler) override;
	virtual bool Exec(UWorld* InWorld, const TCHAR* Cmd, FOutputDevice& Ar) override { return false; }
	virtual void SetChannelValue(int32 ControllerId, FForceFeedbackChannelType ChannelType, float Value) override {}
	virtual void SetChannelValues(int32 ControllerId, const FForceFeedbackValues& Values) override {}
	virtual EInputDeviceThreadAffinity GetThreadAffinity() const override;
	virtual bool IsKeyboardAttached() const override { return bIsKeyboardAttached; }
	//~ End IInputDevice interface

	//~ Begin IWindowsMessageHandler interface
	virtual bool ProcessMessage(HWND hwnd, uint32 msg, WPARAM wParam, LPARAM lParam, int32& OutResult) override;
	//~ End IWindowsMessageHandler interface

private:
	explicit FWindowsMessageInputDevice(FWindowsApplication& InWindowsApplication, const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler);

	/** Bound to FWindowsApplication::OnSetHighPrecisionMouseMode. */
	void HandleSetHighPrecisionMouseMode(bool bEnable, const TSharedPtr<FGenericWindow>& InWindow);

	/**
	 * Bound to FWindowsApplication::OnPostPumpMessages: polls for a missed shift key-up. Runs every message
	 * pump, including inside Slate modal loops — unlike SendPlatformInputEvents (raw-input maintenance),
	 * whose driving device poll does not run while a modal window is open.
	 */
	void HandlePostPumpMessages();

	/** Per-message emission, parameterized directly from the WndProc message. */
	void ProcessKeyChar(WPARAM wParam, LPARAM lParam);
	void ProcessKeyDown(WPARAM wParam, LPARAM lParam);
	void ProcessKeyUp(WPARAM wParam, LPARAM lParam);
	void ProcessMouseButtonMessage(uint32 msg, HWND hwnd, WPARAM wParam, LPARAM lParam, const TSharedPtr<FWindowsWindow>& Window);
	void ProcessMouseMove();
	/** Where the movement a mouse move message represents comes from; see ResolveMouseMoveSource. */
	enum class EMouseMoveSource : uint8
	{
		OSCursor,	// hardware movement with the OS cursor available: Slate reads the OS cursor as it always has
		Message,	// the message's own position is the only source: the OS cursor is unavailable, or the move was injected while Slate.UseEventsForDeviceInput is on
		Ignored,	// hardware movement over a window of an application that is not the foreground app while Slate.UseEventsForDeviceInput is on
	};
	/**
	 * Records the screen position a mouse message carries in FWindowsCursor (see FWindowsCursor::SetPositionFromMessage)
	 * and says where its movement comes from. OutPreviousPosition is the position known before the message, for callers
	 * that turn the message into a delta.
	 */
	EMouseMoveSource ResolveMouseMoveSource(HWND hwnd, uint32 msg, LPARAM lParam, FVector2D& OutPreviousPosition);
	/** Forwards a mouse move message as the raw delta high-precision mode expects, for moves that have no raw-input counterpart. */
	void ProcessMouseMoveAsRawDelta(const FVector2D& PreviousPosition);
	/**
	 * Slate.UseEventsForDeviceInput: injected input reaching an application that is not the foreground app tells the
	 * message handler the application is active, as the OS would after a real click, so Slate grants it mouse capture
	 * and focus. Slate ignores the call once it already considers itself active.
	 */
	void ActivateForInjectedInput();
	void ProcessMouseWheel(WPARAM wParam, LPARAM lParam);
	void ProcessTouch(HWND hwnd, WPARAM wParam, LPARAM lParam, const TSharedPtr<FWindowsWindow>& Window);
	/** Returns true if the pointer message was consumed (touch/pen); false to let DefWindowProc translate it. */
	bool ProcessPointer(uint32 msg, WPARAM wParam, const TSharedPtr<FWindowsWindow>& Window);
	/** WM_INPUT: parse the raw mouse/keyboard packet and emit directly (no deferral). */
	void ProcessRawInput(HWND hwnd, WPARAM wParam, LPARAM lParam);

	/** Handles the raw keyboard presses Windows would otherwise act on: Alt+F4 closes the window, Print Screen copies to the clipboard. */
	void HandleRawWindowKey(HWND hwnd, int32 ActualKey);

	/** Re-reads the cached modifier state if a raw input packet swallowed by a disabled window was a keyboard packet. */
	void RefreshModifierKeysForSwallowedRawInput(LPARAM lParam);

	/** Result of parsing a raw mouse input packet (see ProcessRawMouseInput). */
	struct FRawMouseInputResult
	{
		bool bIsAbsoluteInput = false;
		bool bSimulateRelativeMovement = false;
		int32 DeltaX = 0;
		int32 DeltaY = 0;
	};

	/** Parses a single RAWMOUSE packet into deltas, handling RDP absolute-to-relative cursor-wrap simulation. */
	void ProcessRawMouseInput(const RAWMOUSE& Mouse, FRawMouseInputResult& OutResult);

	/** Emits mouse button down/up/double-click events for raw input (worker thread flush path). */
	void ProcessMouseButton(double CurrentTime, const TSharedPtr<FGenericWindow>& Window, USHORT ButtonFlags, USHORT DownFlag, USHORT UpFlag, EMouseButtons::Type MouseButton, FVector2D CursorPos);

	/** Flush raw mouse input gathered on the raw-input worker thread (called from the Platform-channel
	    device poll, SendPlatformInputEvents, and as a final flush from UnregisterHighPrecisionMouseMode). */
	void ProcessWorkerInputs();

	/**
	 * Applies a change of WindowsApplication.MessageInput.ProcessKeyboard / ProcessMouse before anything else is emitted,
	 * so every reported press keeps a matching release: handing a kind over releases each key or button reported down,
	 * and taking it back suppresses the release of anything already held, whose press this device never reported.
	 */
	void SyncEmissionWithInputOwnership();

	/** Polls for a missed shift key-up (VK_SHIFT does not generate an up message if the other shift is held). */
	void CheckForShiftUpEvents(int32 KeyCode);

	/** Repairs missed modifier releases across raw keyboard registration changes. */
	void ClearReleasedModifierKeys();

	/** Gets the engine touch index for a given Windows touch/pointer ID, or INDEX_NONE. */
	int32 GetTouchIndexForID(int32 TouchID);

	/** Returns the first unused touch index, growing the array if needed. */
	int32 GetFirstFreeTouchIndex();

	/** Registers raw input devices (or the worker thread) for high-precision mouse mode. */
	void RegisterHighPrecisionMouseMode();

	/** Unregisters raw input devices (or the worker thread) for high-precision mouse mode. */
	void UnregisterHighPrecisionMouseMode();

	/** Re-reads whether any keyboard is connected. Called on creation and on WM_DEVICECHANGE. */
	void QueryConnectedKeyboards();

	/** The owning Windows platform application. Only valid until DetachFromApplication. */
	FWindowsApplication& WindowsApplication;

	/** The message handler events are dispatched to (same instance owned by the platform application). */
	TSharedRef<FGenericApplicationMessageHandler> MessageHandler;

	/** Set by DetachFromApplication; afterwards WindowsApplication must not be touched. */
	bool bDetachedFromApplication = false;

	/** Written by the message pump, read by IsKeyboardAttached from any thread. */
	std::atomic<bool> bIsKeyboardAttached = false;

	/** High-precision (raw input) mouse mode registration state. (bUsingHighPrecisionMouseInput is owned by the app.) */
	bool bCachedUseWorkerThreadForRawInput = false;
	bool bRawInputKeyboardActive = false;
	HWND HighPrecisionMouseInputWindowHandle = nullptr;

	bool bClearReleasedModifierKeysAfterPump = false;

	/**
	 * Which keys are currently reported down, indexed by virtual key. Raw input (RIDEV_NOLEGACY) reports
	 * auto-repeats as fresh key-makes, so this is what turns them into a single key-down; it also dedupes
	 * presses that span the raw/legacy transition. Cleared on WM_ACTIVATE (missed key-ups while inactive).
	 */
	bool bRawKeyDown[255] = {};

	/** Suppress a late real release after synthesizing one for a missed modifier release. */
	bool bSuppressNextKeyUp[255] = {};

	/** The ProcessKeyboard / ProcessMouse values SyncEmissionWithInputOwnership last applied. */
	bool bEmittingKeyboard = true;
	bool bEmittingMouse = true;

	/** Which mouse buttons are currently reported down, and which releases to drop (see SyncEmissionWithInputOwnership). */
	bool bMouseButtonDown[EMouseButtons::Invalid] = {};
	bool bSuppressNextMouseUp[EMouseButtons::Invalid] = {};

	/** RDP raw-input simulation state (absolute-to-relative cursor wrapping). */
	bool bSimulatingHighPrecisionMouseInputForRDP = false;
	FIntPoint LastCursorPoint = FIntPoint::ZeroValue;
	FIntPoint LastCursorPointPreWrap = FIntPoint::ZeroValue;
	int32 NumPreWrapMsgsToRespect = 0;
	/** True from a cursor wrap until the RDP client reports a position nearer the wrap target than its previous report. */
	bool bAwaitingWrapFromClient = false;
	/** Where the last wrap sent the client, kept after the client applies it because a re-sent copy can still arrive. */
	FIntPoint WrapTarget = FIntPoint::ZeroValue;
	/** Re-sent copies of the last wrap that have not been seen to reach the client. */
	int32 NumResentWrapsInFlight = 0;
	/** False until the first report after high precision mode starts, which only sets the reference position. */
	bool bHasReferenceReport = false;
	RECT ClipCursorRect{};

	/** Per-touch tracking, indexed by engine touch index. */
	struct FTouchInfo
	{
		bool bHasMoved = false;
		FVector2D PreviousLocation = FVector2D::ZeroVector;
		TOptional<int32> TouchID;
	};
	TArray<FTouchInfo> TouchInfoArray;

	/** Last time each mouse button was pressed, for raw-input double-click detection. */
	double RepeatTime[EMouseButtons::Invalid] = {};
};
