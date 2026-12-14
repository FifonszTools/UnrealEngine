// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformCrt.h"
#include "Math/IntPoint.h"
#include "Math/MathFwd.h"
#include "Math/Vector2D.h"
#include "Math/Vector4.h"
#include "Templates/FunctionFwd.h"
#include "Templates/SharedPointer.h"
#include "GenericPlatform/GenericApplicationMessageHandler.h"
#include "GenericPlatform/GenericWindow.h"
#include "GenericPlatform/GenericWindowDefinition.h"
#include "GenericPlatform/ModifierKeysState.h"

class FGameThreadInputEventConsumer;
struct FAsyncInputDrainStamp;
class FGenericAccessibleMessageHandler;
class FMultiThreadedInputMessageHandler;
class FSlateApplication;
class IAnalyticsProvider;
class ICursor;
class IInputDevice;
class IInputInterface;
class IModularFeature;
class ITextInputMethodSystem;
enum class EWindowTransparency;

namespace EPopUpOrientation
{
	enum Type
	{
		Horizontal,
		Vertical,
	};
}


struct FPlatformRect
{
	int32 Left;
	int32 Top;
	int32 Right;
	int32 Bottom;

	FPlatformRect() : Left(0), Top(0), Right(0), Bottom(0) {}
	FPlatformRect(int32 InLeft, int32 InTop, int32 InRight, int32 InBottom) : Left(InLeft), Top(InTop), Right(InRight), Bottom(InBottom) {}

	bool operator==(const FPlatformRect& Other) const
	{
		return Left == Other.Left && Top == Other.Top && Right == Other.Right && Bottom == Other.Bottom;
	}
};


/**
 * Contains info on a physical monitor connected to the display device
 */
struct FMonitorInfo
{
	/** Legacy name that may not be as friendly as FriendlyName for surfacing to UI. */
	FString Name;

	/** Friendly name for surfacing to UI. */
	FString FriendlyName;

	/** String used for monitor identification, which is less likely to alias displays than Name or FriendlyName. */
	FString ID;

	int32 NativeWidth = 0;
	int32 NativeHeight = 0;
	FIntPoint MaxResolution = FIntPoint(ForceInitToZero);
	FPlatformRect DisplayRect;
	FPlatformRect WorkArea;
	bool bIsPrimary = false;
	int32 DPI = 0;
	void* NativeHandle = nullptr;
};


/**
 * Contains metrics information for the desktop area
 */
struct FDisplayMetrics
{
	FDisplayMetrics()
		: TitleSafePaddingSize(0, 0, 0, 0)
		, ActionSafePaddingSize(0, 0, 0, 0)
	{
	}

	/** Width of the primary display in pixels */
	int32 PrimaryDisplayWidth;

	/** Height of the primary display in pixels */
	int32 PrimaryDisplayHeight;

	/** Info on connected physical monitors. Only available on platforms where this information is accessible (PC currently) */
	TArray<FMonitorInfo> MonitorInfo;

	/** Area of the primary display not covered by task bars or other docked widgets */
	FPlatformRect PrimaryDisplayWorkAreaRect;

	/** Virtual display coordinate range (includes all active displays) */
	FPlatformRect VirtualDisplayRect;

	/**
	 * The safe area for all content on TVs (see http://en.wikipedia.org/wiki/Safe_area_%28television%29) - content will be inset 
	 * Left - X
	 * Top - Y
	 * Right - Z
	 * Bottom - W
	 */
	FVector4 TitleSafePaddingSize;

	/** The safe area for less important spill over on TVs (see TitleSafePaddingSize) */
	FVector4 ActionSafePaddingSize;

	APPLICATIONCORE_API static void RebuildDisplayMetrics(struct FDisplayMetrics& OutDisplayMetrics);

	/** Gets the monitor work area from a position in the global display rect */
	APPLICATIONCORE_API FPlatformRect GetMonitorWorkAreaFromPoint(const FVector2D& Point) const;

	/** Gets the closest monitor from monitor id and index favoring id */
	APPLICATIONCORE_API int32 GetClosestMonitorFromIDAndIndex(const FString& MonitorID, int32 MonitorIndex) const;

	/** Logs out display metrics */
	APPLICATIONCORE_API void PrintToLog() const;

	// The title safe zone ratio that will be returned by FDisplayMetrics::GetDisplayMetrics on platforms that don't have a defined safe zone
	APPLICATIONCORE_API static float GetDebugTitleSafeZoneRatio();
protected:
	// Fills the InOutTitleSafePaddingSize with CVar overwrites (Sets padding to 0 for values that are not set).
	bool TryGetTitleSafeZoneOverwrite(FVector4& InOutTitleSafePaddingSize);

	// The action safe zone ratio that will be returned by FDisplayMetrics::GetDisplayMetrics on platforms that don't have a defined safe zone
	static float GetDebugActionSafeZoneRatio();

	// Apply the debug/default safe zones
	void ApplyDefaultSafeZones();
};


/**
 * Enumerates available horizontal alignments for window title bars.
 */
namespace EWindowTitleAlignment
{
	enum Type
	{
		/** The window title should be aligned to the left. */
		Left,
		/** The window title should be centered within the title bar. */
		Center,
		/** The window title should be aligned to the right. */
		Right
	};
}


/**
 * Generic platform application interface
 */
class GenericApplication 
{
public:

	DECLARE_MULTICAST_DELEGATE_OneParam( FOnConsoleCommandAdded, const FString& /*Command*/ );
	typedef FOnConsoleCommandAdded::FDelegate FOnConsoleCommandListener;

	APPLICATIONCORE_API GenericApplication(const TSharedPtr< ICursor >& InCursor);
	APPLICATIONCORE_API virtual ~GenericApplication();

	virtual void SetMessageHandler( const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler ) { MessageHandler = InMessageHandler; }

	TSharedRef< FGenericApplicationMessageHandler > GetMessageHandler() { return MessageHandler; }

	// The input pipeline functions (InitializeInputProcessing through GetGameInputDrainStamp, ForEachInputDevice and
	// GetExternalInputDevices) are virtual so an application that wraps another one and is installed through
	// FSlateApplication::OverridePlatformApplication can forward them; otherwise they act on the wrapper's own empty
	// consumers and device list while the wrapped application's queues fill up undrained.

	/**
	 * Creates the proxy input thread message handler and game thread consumer for input thread
	 * events. Only enable them if the input thread is actually active.
	 */
	APPLICATIONCORE_API virtual void InitializeInputProcessing();

	/**
	 * If true, set the app's message handler to the multithreaded input proxy handle.
	 * If false, then set the app's message handler to the default.
	 */
	APPLICATIONCORE_API virtual void SetInputProxyEnabled(bool bEnabled);

	/**
	 * Full teardown: removes the proxy (restoring the real handler), then unregisters + drops the
	 * game-thread consumer. Idempotent. Used at application shutdown / platform-application swap —
	 * runtime CVar toggles use SetInputProxyEnabled instead (which keeps the consumer). The caller
	 * must ensure no off-game-thread poll is in flight (stop the input thread first). Game thread only.
	 */
	APPLICATIONCORE_API virtual void ShutdownInputProcessing();

	/**
	 * Drain the PLATFORM-channel input queue (keyboard/mouse and any IInputDevice platform input),
	 * dispatching each event into the real message handler. Called UNGUARDED at the pump-adjacent frame
	 * edge so platform input reaches Slate regardless of modal/focus/debug state — matching the
	 * input-thread-off baseline where keyboard/mouse dispatch synchronously during PumpMessages.
	 *
	 * No-op when threaded input is disabled (queue empty / no consumer registered).
	 */
	APPLICATIONCORE_API virtual void ProcessPlatformInputEvents();

	/**
	 * Drain the GAME-channel input queue (gamepad/controller from IInputDevice::SendControllerEvents),
	 * dispatching each event into the real message handler. Called INSIDE the PollGameDeviceState guard,
	 * so gamepad input is suppressed during modal windows / when unfocused / at a breakpoint.
	 *
	 * No-op when threaded input is disabled (queue empty / no consumer registered).
	 */
	APPLICATIONCORE_API virtual void ProcessGameInputEvents();

	/**
	 * Discard (drain without dispatching) the GAME-channel queue. Called at the drain site when gamepad
	 * input is suppressed this frame, so the input thread's continued polling can't pile up a stale
	 * backlog that bursts into Slate when the guard re-opens.
	 *
	 * No-op when threaded input is disabled.
	 */
	APPLICATIONCORE_API virtual void DiscardGameInputEvents();

	/**
	 * Stamp of the Game-channel consumer's most recent drain or discard (see FAsyncInputDrainStamp). Zero
	 * before InitializeInputProcessing, after ShutdownInputProcessing, and until the first drain.
	 * Callable from any thread. To pair the stamp with game-thread state, read it on the game thread after
	 * the drain returns: a stamp read on another thread can be ahead of that state.
	 */
	APPLICATIONCORE_API virtual FAsyncInputDrainStamp GetGameInputDrainStamp() const;

#if WITH_ACCESSIBILITY
	APPLICATIONCORE_API virtual void SetAccessibleMessageHandler(const TSharedRef<FGenericAccessibleMessageHandler>& InAccessibleMessageHandler);
	APPLICATIONCORE_API TSharedRef<FGenericAccessibleMessageHandler> GetAccessibleMessageHandler() const;
#endif

	virtual void PollGameDeviceState( const float TimeDelta ) { }

	/**
	 * Called once ProcessPlatformInputEvents() has dispatched this frame's already-queued
	 * PLATFORM-channel events. Lets a platform enqueue further Platform-channel input that must be
	 * ordered after those events - e.g. a platform whose typed characters arrive via a separate,
	 * synchronous OS message rather than through the same input-thread-polled device that reports
	 * key-down - and drain it itself, so the two sources don't race through the queue with no
	 * ordering guarantee between them.
	 */
	virtual void OnPlatformInputEventsDrained( const float TimeDelta ) { }

	virtual void PumpMessages( const float TimeDelta ) { }

	virtual void ProcessDeferredEvents( const float TimeDelta ) { }

	virtual void Tick ( const float TimeDelta ) { }

	virtual TSharedRef< FGenericWindow > MakeWindow() { return MakeShareable( new FGenericWindow() ); }

	virtual void InitializeWindow( const TSharedRef< FGenericWindow >& Window, const TSharedRef< FGenericWindowDefinition >& InDefinition, const TSharedPtr< FGenericWindow >& InParent, const bool bShowImmediately ) { }

	virtual void SetCapture( const TSharedPtr< FGenericWindow >& InWindow ) { }

	virtual void* GetCapture( void ) const { return NULL; }

	virtual FModifierKeysState GetModifierKeys() const  { return FModifierKeysState(); }

	/** @return true if the system cursor is currently directly over a slate window. */
	virtual bool IsCursorDirectlyOverSlateWindow() const { return true; }

	/** @return Native window under the mouse cursor. */
	virtual TSharedPtr< FGenericWindow > GetWindowUnderCursor() { return TSharedPtr< FGenericWindow >( nullptr ); }

	virtual bool IsMinimized() const { return false; }

	virtual void SetHighPrecisionMouseMode( const bool Enable, const TSharedPtr< FGenericWindow >& InWindow ) { };

	virtual bool IsUsingHighPrecisionMouseMode() const { return false; }
	
	virtual bool IsUsingTrackpad() const { return false; }

	virtual bool IsMouseAttached() const { return true; }

	virtual bool IsGamepadAttached() const { return false; }

	/**
	 * @return true if a physical keyboard is attached. Platforms that cannot observe keyboard presence keep this
	 * default and assume one is attached, matching IsMouseAttached().
	 */
	virtual bool IsKeyboardAttached() const { return true; }

	virtual void RegisterConsoleCommandListener(const FOnConsoleCommandListener& InListener) {}

	virtual void AddPendingConsoleCommand(const FString& InCommand) {}

	virtual FPlatformRect GetWorkArea( const FPlatformRect& CurrentWindow ) const
	{
		FPlatformRect OutRect;
		OutRect.Left = 0;
		OutRect.Top = 0;
		OutRect.Right = 0;
		OutRect.Bottom = 0;

		return OutRect;
	}

	virtual bool TryCalculatePopupWindowPosition( const FPlatformRect& InAnchor, const FVector2D& InSize, const FVector2D& ProposedPlacement, const EPopUpOrientation::Type Orientation, /*OUT*/ FVector2D* const CalculatedPopUpPosition ) const { return false; }

	DECLARE_EVENT_OneParam(GenericApplication, FOnDisplayMetricsChanged, const FDisplayMetrics&);
	
	/** Notifies subscribers when any of the display metrics change: e.g. resolution changes or monitor sare re-arranged. */
	FOnDisplayMetricsChanged& OnDisplayMetricsChanged(){ return OnDisplayMetricsChangedEvent; }

	virtual void GetInitialDisplayMetrics( FDisplayMetrics& OutDisplayMetrics ) const { FDisplayMetrics::RebuildDisplayMetrics(OutDisplayMetrics); }

	
	/** Delegate for virtual keyboard being shown/hidden in case UI wants to slide out of the way */
	DECLARE_EVENT_OneParam(FSlateApplication, FVirtualKeyboardShownEvent, FPlatformRect);
	FVirtualKeyboardShownEvent& OnVirtualKeyboardShown()  { return VirtualKeyboardShownEvent; }
	
	DECLARE_EVENT(FSlateApplication, FVirtualKeyboardHiddenEvent);
	FVirtualKeyboardHiddenEvent& OnVirtualKeyboardHidden()  { return VirtualKeyboardHiddenEvent; }
	
	DECLARE_EVENT(FSlateApplication, FOnClipboardContentChanged);
	FOnClipboardContentChanged& OnClipboardContentChanged()  { return OnClipboardContentChangedEvent; }
	
	/** Gets the horizontal alignment of the window title bar's title text. */
	virtual EWindowTitleAlignment::Type GetWindowTitleAlignment() const
	{
		return EWindowTitleAlignment::Left;
	}

	APPLICATIONCORE_API virtual EWindowTransparency GetWindowTransparencySupport() const;

	virtual void DestroyApplication() { }

	virtual IInputInterface* GetInputInterface() { return nullptr; }

	/**
	 * Adds an externally-implemented input device (created from an IInputDeviceModule) to this application.
	 * The base implementation stores the device in the thread-safe ExternalInputDevices array. Platforms that
	 * route external devices through a dedicated input interface should override this to forward the device on.
	 */
	APPLICATIONCORE_API virtual void AddExternalInputDevice(TSharedPtr<IInputDevice> InputDevice);

	/**
	 * Invokes the given function for each currently-registered external input device. A snapshot of the device
	 * list is taken under the ExternalInputDevices lock and the lock is released before Func is called, so Func
	 * may safely call back into the input-device registry; a device registered during the traversal is simply
	 * not visited until the next call.
	 */
	APPLICATIONCORE_API virtual void ForEachInputDevice(TFunctionRef<void(const TSharedPtr<IInputDevice>&)> Func) const;

	/**
	 * Returns a thread-safe snapshot copy of the currently-registered external input devices. Prefer ForEachInputDevice
	 * when you only need to iterate; this exists for callers (e.g. IInputInterface::GetAllInputDevices) that must return
	 * an array. The snapshot is scope-local — see IInputInterface::GetAllInputDevices for lifetime caveats.
	 */
	APPLICATIONCORE_API virtual TArray<TSharedPtr<IInputDevice>> GetExternalInputDevices() const;

	/** Function to return the current implementation of the Text Input Method System */
	virtual ITextInputMethodSystem *GetTextInputMethodSystem() { return NULL; }
	
	/** Send any analytics captured by the application */
	virtual void SendAnalytics(IAnalyticsProvider* Provider) { }

	virtual bool SupportsSystemHelp() const { return false; }

	/** Whether the platform requires a separate tooltip window per toplevel window.
	 *  On platforms where tooltip popups cannot be re-parented at runtime (e.g. Linux/Wayland),
	 *  Slate must destroy and recreate the tooltip when the mouse moves to a different toplevel. */
	virtual bool RequiresPerWindowTooltips() const { return false; }

	virtual void ShowSystemHelp() {}

	virtual bool ApplicationLicenseValid(FPlatformUserId PlatformUser = PLATFORMUSERID_NONE) { return true; }

	virtual bool IsAllowedToRender() const { return true; }

	virtual void FinishedInputThisFrame() {}
public:

	const TSharedPtr< ICursor > Cursor;

protected:

	TSharedRef< class FGenericApplicationMessageHandler > MessageHandler;

	/**
	 * Game-thread consumer for the GAME channel (gamepad/controller) when the input thread is enabled.
	 * Drained inside the PollGameDeviceState guard. Coalesces oversampled analog axes.
	 */
	TSharedPtr<FGameThreadInputEventConsumer> GameThreadInputEventConsumer;

	/** Guards assigning and resetting GameThreadInputEventConsumer against GetGameInputDrainStamp on other threads. */
	mutable FCriticalSection GameThreadInputEventConsumerLock;

	/**
	 * Game-thread consumer for the PLATFORM channel (keyboard/mouse and IInputDevice platform input)
	 * when the input thread is enabled. Drained unguarded at the pump-adjacent edge so it survives modal
	 * windows. Does not coalesce (carries no absolute analog axis).
	 */
	TSharedPtr<FGameThreadInputEventConsumer> PlatformInputEventConsumer;

	/**
	 * The proxy message handler used when the input thread is enabled.
	 */
	TSharedPtr<FMultiThreadedInputMessageHandler> InputMessageHandlerProxy;

#if WITH_ACCESSIBILITY
	TSharedRef<FGenericAccessibleMessageHandler> AccessibleMessageHandler;
#endif

	/**
	 * Creates input devices for all currently-loaded IInputDeviceModule modular features and subscribes to
	 * OnModularFeatureRegistered so that modules loaded later are picked up as well. Safe to call repeatedly;
	 * the work is performed only on the first call. Platforms typically call this from PollGameDeviceState.
	 */
	APPLICATIONCORE_API void RegisterInputDeviceModules();

	/** Callback invoked when a new modular feature is registered; creates an input device for IInputDeviceModule features. */
	APPLICATIONCORE_API void OnInputDeviceModuleRegistered(const FName& Type, IModularFeature* ModularFeature);

	/** Externally-implemented input devices created from IInputDeviceModule modular features. Guarded by ExternalInputDevicesLock. */
	TArray<TSharedPtr<IInputDevice>> ExternalInputDevices;

	/** Guards access to ExternalInputDevices. mutable so const accessors (e.g. ForEachInputDevice) can lock. */
	mutable FCriticalSection ExternalInputDevicesLock;

	/**
	 * Whether RegisterInputDeviceModules has already loaded the external input device modules. RegisterInputDeviceModules
	 * is game-thread-only (it asserts IsInGameThread()), so this is only ever touched from one thread and does not need
	 * to be atomic. It exists purely to make the load run once per lifetime rather than every PollGameDeviceState frame.
	 */
	bool bHasLoadedInputPlugins = false;

	/** SetInputProxyEnabled(false) was called, and the proxy stays installed until the next Game-channel drain. */
	bool bRemoveInputProxyAfterDrain = false;

	/** The number of input drains in progress. A handler can start a drain while another drain dispatches to it. */
	int32 ActiveInputDrains = 0;

	/** Removes the input proxy after a Game-channel drain, if SetInputProxyEnabled(false) asked for it. */
	void RemoveInputProxyAfterDrain();

	/** Trigger the OnDisplayMetricsChanged event with the argument 'InMetrics' */
	void BroadcastDisplayMetricsChanged( const FDisplayMetrics& InMetrics ){ OnDisplayMetricsChangedEvent.Broadcast( InMetrics ); }
	
	// Notifies subscribers when any of the display metrics change: e.g. resolution changes or monitor sare re-arranged.
	FOnDisplayMetricsChanged OnDisplayMetricsChangedEvent;

	/** Delegate for virtual keyboard being shown */
	FVirtualKeyboardShownEvent VirtualKeyboardShownEvent;
	
	/** Delegate for virtual keyboard being shown */
	FVirtualKeyboardHiddenEvent VirtualKeyboardHiddenEvent;
	
	/** Delegate for clipboard contents change */
	FOnClipboardContentChanged OnClipboardContentChangedEvent;
};
