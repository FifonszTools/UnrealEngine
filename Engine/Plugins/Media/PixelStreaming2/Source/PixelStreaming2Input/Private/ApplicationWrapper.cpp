// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ApplicationWrapper.h"

#include "Async/UniqueLock.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/AsyncInputConsumer.h"
#include "Logging.h"
#include "Templates/Function.h"

/**
 * Macro to safely call a method on the wrapped application or return void if invalid.
 */
#define SAFE_CALL_WRAPPED_APPLICATION_VOID(Method, ...) \
	if (!WrappedApplication.IsValid()) \
	{ \
		UE_LOGFMT(LogPixelStreaming2Input, Warning, "{FUNCTIONNAME}\nFailed to call {METHODNAME}. Wrapped application is no longer valid", ("FUNCTIONNAME", __FUNCTION__), ("METHODNAME", #Method)); \
		return; \
	} \
	return WrappedApplication->Method(__VA_ARGS__);

/**
 * Macro to safely call a method on the wrapped application or return DefaultRetVal if invalid.
 */
#define SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(DefaultRetVal, Method, ...) \
	if (!WrappedApplication.IsValid()) \
	{ \
		UE_LOGFMT(LogPixelStreaming2Input, Warning, "{FUNCTIONNAME}\nFailed to call {METHODNAME}. Wrapped application is no longer valid", ("FUNCTIONNAME", __FUNCTION__), ("METHODNAME", #Method)); \
		return DefaultRetVal; \
	} \
	return WrappedApplication->Method(__VA_ARGS__);

namespace UE::PixelStreaming2Input
{
	FPixelStreaming2ApplicationWrapper::FPixelStreaming2ApplicationWrapper(TSharedPtr<GenericApplication> InWrappedApplication)
		: GenericApplication(MakeShareable(new FCursor()))
		, WrappedApplication(InWrappedApplication)
	{
		InitModifierKeys();

		OnEnginePreExitDelegateHandle = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FPixelStreaming2ApplicationWrapper::OnEnginePreExit);
	}

	FPixelStreaming2ApplicationWrapper::~FPixelStreaming2ApplicationWrapper()
	{
		FCoreDelegates::OnEnginePreExit.Remove(OnEnginePreExitDelegateHandle);
	}

	void FPixelStreaming2ApplicationWrapper::OnEnginePreExit()
	{
		// While this wrapper is installed, Slate references the wrapper rather than the wrapped application, so
		// WrappedApplication can be its last strong reference. Give it back to Slate first. Otherwise releasing it
		// here would destroy the platform application now, or on the input thread if that thread holds a copy from
		// GetWrappedApplicationAnyThread. Slate then destroys it on the game thread in FSlateApplication::Shutdown,
		// after the input thread has stopped.
		if (FSlateApplication::IsInitialized() && FSlateApplication::Get().GetPlatformApplication().Get() == this && WrappedApplication.IsValid())
		{
			FSlateApplication::Get().OverridePlatformApplication(WrappedApplication);
		}

		// Reset the wrapped application before engine exits to ensure we're not the one holding on to the platform application during destruction
		TSharedPtr<GenericApplication> ReleasedApplication;
		{
			UE::TUniqueLock Lock(WrappedApplicationMutex);
			ReleasedApplication = MoveTemp(WrappedApplication);
		}
	}

	TSharedPtr<GenericApplication> FPixelStreaming2ApplicationWrapper::GetWrappedApplicationAnyThread() const
	{
		UE::TUniqueLock Lock(WrappedApplicationMutex);
		return WrappedApplication;
	}

	void FPixelStreaming2ApplicationWrapper::SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(SetMessageHandler, InMessageHandler)
	}

	void FPixelStreaming2ApplicationWrapper::PollGameDeviceState(const float TimeDelta)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(PollGameDeviceState, TimeDelta)
	}

	void FPixelStreaming2ApplicationWrapper::PumpMessages(const float TimeDelta)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(PumpMessages, TimeDelta)
	}

	void FPixelStreaming2ApplicationWrapper::ProcessDeferredEvents(const float TimeDelta)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(ProcessDeferredEvents, TimeDelta)
	}

	void FPixelStreaming2ApplicationWrapper::Tick(const float TimeDelta)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(Tick, TimeDelta)
	}

	TSharedRef<FGenericWindow> FPixelStreaming2ApplicationWrapper::MakeWindow()
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(MakeShared<FGenericWindow>(), MakeWindow)
	}

	void FPixelStreaming2ApplicationWrapper::InitializeWindow(const TSharedRef<FGenericWindow>& Window, const TSharedRef<FGenericWindowDefinition>& InDefinition, const TSharedPtr<FGenericWindow>& InParent, const bool bShowImmediately)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(InitializeWindow, Window, InDefinition, InParent, bShowImmediately)
	}

	void FPixelStreaming2ApplicationWrapper::SetCapture(const TSharedPtr<FGenericWindow>& InWindow)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(SetCapture, InWindow)
	}

	void* FPixelStreaming2ApplicationWrapper::GetCapture(void) const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(nullptr, GetCapture)
	}

	void FPixelStreaming2ApplicationWrapper::SetHighPrecisionMouseMode(const bool Enable, const TSharedPtr<FGenericWindow>& InWindow)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(SetHighPrecisionMouseMode, Enable, InWindow)
	}

	bool FPixelStreaming2ApplicationWrapper::IsUsingHighPrecisionMouseMode() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, IsUsingHighPrecisionMouseMode)
	}

	bool FPixelStreaming2ApplicationWrapper::IsUsingTrackpad() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, IsUsingTrackpad)
	}

	bool FPixelStreaming2ApplicationWrapper::IsGamepadAttached() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, IsGamepadAttached)
	}

	bool FPixelStreaming2ApplicationWrapper::IsKeyboardAttached() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, IsKeyboardAttached)
	}

	void FPixelStreaming2ApplicationWrapper::RegisterConsoleCommandListener(const FOnConsoleCommandListener& InListener)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(RegisterConsoleCommandListener, InListener)
	}

	void FPixelStreaming2ApplicationWrapper::AddPendingConsoleCommand(const FString& InCommand)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(AddPendingConsoleCommand, InCommand)
	}

	FPlatformRect FPixelStreaming2ApplicationWrapper::GetWorkArea(const FPlatformRect& CurrentWindow) const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(FPlatformRect(), GetWorkArea, CurrentWindow)
	}

	bool FPixelStreaming2ApplicationWrapper::TryCalculatePopupWindowPosition(const FPlatformRect& InAnchor, const FVector2D& InSize, const FVector2D& ProposedPlacement, const EPopUpOrientation::Type Orientation, /*OUT*/ FVector2D* const CalculatedPopUpPosition) const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, TryCalculatePopupWindowPosition, InAnchor, InSize, ProposedPlacement, Orientation, CalculatedPopUpPosition)
	}

	void FPixelStreaming2ApplicationWrapper::GetInitialDisplayMetrics(FDisplayMetrics& OutDisplayMetrics) const
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(GetInitialDisplayMetrics, OutDisplayMetrics)
	}

	EWindowTitleAlignment::Type FPixelStreaming2ApplicationWrapper::GetWindowTitleAlignment() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(EWindowTitleAlignment::Left, GetWindowTitleAlignment)
	}

	EWindowTransparency FPixelStreaming2ApplicationWrapper::GetWindowTransparencySupport() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(EWindowTransparency::None, GetWindowTransparencySupport)
	}

	void FPixelStreaming2ApplicationWrapper::DestroyApplication()
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(DestroyApplication)
	}

	IInputInterface* FPixelStreaming2ApplicationWrapper::GetInputInterface()
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(nullptr, GetInputInterface)
	}

	ITextInputMethodSystem* FPixelStreaming2ApplicationWrapper::GetTextInputMethodSystem()
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(nullptr, GetTextInputMethodSystem)
	}
	
	void FPixelStreaming2ApplicationWrapper::SendAnalytics(IAnalyticsProvider* Provider)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(SendAnalytics, Provider)
	}

	bool FPixelStreaming2ApplicationWrapper::SupportsSystemHelp() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, SupportsSystemHelp)
	}

	void FPixelStreaming2ApplicationWrapper::ShowSystemHelp()
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(ShowSystemHelp)
	}

	bool FPixelStreaming2ApplicationWrapper::ApplicationLicenseValid(FPlatformUserId PlatformUser)
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, ApplicationLicenseValid, PlatformUser)
	}

	void FPixelStreaming2ApplicationWrapper::OnPlatformInputEventsDrained(const float TimeDelta)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(OnPlatformInputEventsDrained, TimeDelta)
	}

	bool FPixelStreaming2ApplicationWrapper::IsMinimized() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, IsMinimized)
	}

	void FPixelStreaming2ApplicationWrapper::AddExternalInputDevice(TSharedPtr<IInputDevice> InputDevice)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(AddExternalInputDevice, MoveTemp(InputDevice))
	}

	bool FPixelStreaming2ApplicationWrapper::RequiresPerWindowTooltips() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(false, RequiresPerWindowTooltips)
	}

	bool FPixelStreaming2ApplicationWrapper::IsAllowedToRender() const
	{
		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(true, IsAllowedToRender)
	}

	void FPixelStreaming2ApplicationWrapper::FinishedInputThisFrame()
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(FinishedInputThisFrame)
	}

#if WITH_ACCESSIBILITY
	void FPixelStreaming2ApplicationWrapper::SetAccessibleMessageHandler(const TSharedRef<FGenericAccessibleMessageHandler>& InAccessibleMessageHandler)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(SetAccessibleMessageHandler, InAccessibleMessageHandler)
	}
#endif

	void FPixelStreaming2ApplicationWrapper::InitializeInputProcessing()
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(InitializeInputProcessing)
	}

	void FPixelStreaming2ApplicationWrapper::SetInputProxyEnabled(bool bEnabled)
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(SetInputProxyEnabled, bEnabled)
	}

	void FPixelStreaming2ApplicationWrapper::ShutdownInputProcessing()
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(ShutdownInputProcessing)
	}

	void FPixelStreaming2ApplicationWrapper::ProcessPlatformInputEvents()
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(ProcessPlatformInputEvents)
	}

	void FPixelStreaming2ApplicationWrapper::ProcessGameInputEvents()
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(ProcessGameInputEvents)
	}

	void FPixelStreaming2ApplicationWrapper::DiscardGameInputEvents()
	{
		SAFE_CALL_WRAPPED_APPLICATION_VOID(DiscardGameInputEvents)
	}

	// The any-thread forwards below don't warn when the wrapped application is gone: the input thread keeps
	// polling ForEachInputDevice from engine pre-exit until it is stopped, so a warning would flood the log.
	FAsyncInputDrainStamp FPixelStreaming2ApplicationWrapper::GetGameInputDrainStamp() const
	{
		const TSharedPtr<GenericApplication> Application = GetWrappedApplicationAnyThread();
		return Application.IsValid() ? Application->GetGameInputDrainStamp() : FAsyncInputDrainStamp();
	}

	void FPixelStreaming2ApplicationWrapper::ForEachInputDevice(TFunctionRef<void(const TSharedPtr<IInputDevice>&)> Func) const
	{
		if (const TSharedPtr<GenericApplication> Application = GetWrappedApplicationAnyThread())
		{
			Application->ForEachInputDevice(Func);
		}
	}

	TArray<TSharedPtr<IInputDevice>> FPixelStreaming2ApplicationWrapper::GetExternalInputDevices() const
	{
		const TSharedPtr<GenericApplication> Application = GetWrappedApplicationAnyThread();
		return Application.IsValid() ? Application->GetExternalInputDevices() : TArray<TSharedPtr<IInputDevice>>();
	}

	bool FPixelStreaming2ApplicationWrapper::IsMouseAttached() const
	{
		return true;
	}

	bool FPixelStreaming2ApplicationWrapper::IsCursorDirectlyOverSlateWindow() const
	{
		return true;
	}

	TSharedPtr<FGenericWindow> FPixelStreaming2ApplicationWrapper::GetWindowUnderCursor()
	{
		TSharedPtr<SWindow> Window = TargetWindow.Pin();
		if (Window.IsValid())
		{
			FVector2D CursorPosition = Cursor->GetPosition();
			FGeometry WindowGeometry = Window->GetWindowGeometryInScreen();

			FVector2D WindowOffset = FVector2D(WindowGeometry.GetAbsolutePosition());
			FVector2D WindowSize = FVector2D(WindowGeometry.GetAbsoluteSize());

			FBox2D WindowRect(WindowOffset, WindowSize);
			if (WindowRect.IsInside(CursorPosition))
			{
				return Window->GetNativeWindow();
			}
		}

		SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL(nullptr, GetWindowUnderCursor)
	}

	void FPixelStreaming2ApplicationWrapper::SetTargetWindow(TWeakPtr<SWindow> InTargetWindow)
	{
		TargetWindow = InTargetWindow;
	}

	/** Initialize the list of possible modifier keys. */
	void FPixelStreaming2ApplicationWrapper::InitModifierKeys()
	{
		ModifierKeys[EModifierKey::LeftShift].AgnosticKey = &EKeys::LeftShift;
		ModifierKeys[EModifierKey::RightShift].AgnosticKey = &EKeys::RightShift;
		ModifierKeys[EModifierKey::LeftControl].AgnosticKey = &EKeys::LeftControl;
		ModifierKeys[EModifierKey::RightControl].AgnosticKey = &EKeys::RightControl;
		ModifierKeys[EModifierKey::LeftAlt].AgnosticKey = &EKeys::LeftAlt;
		ModifierKeys[EModifierKey::RightAlt].AgnosticKey = &EKeys::RightAlt;
		ModifierKeys[EModifierKey::CapsLock].AgnosticKey = &EKeys::CapsLock;
	}

	/**
	 * When the user presses or releases a modifier key then update its state to
	 * active or back to inactive.
	 * @param InAgnosticKey - The key the user is pressing.
	 * @param bInActive - Whether the key is pressed (active) or released (inactive).
	 */
	void FPixelStreaming2ApplicationWrapper::UpdateModifierKey(const FKey* InAgnosticKey, bool bInActive)
	{
		for (int KeyIndex = EModifierKey::LeftShift; KeyIndex < EModifierKey::Count; KeyIndex++)
		{
			FModifierKey& ModifierKey = ModifierKeys[KeyIndex];
			if (ModifierKey.AgnosticKey == InAgnosticKey)
			{
				ModifierKey.bActive = bInActive;
				break;
			}
		}
	}

	/**
	 * Return the current set of active modifier keys.
	 * @return The current set of active modifier keys.
	 */
	FModifierKeysState FPixelStreaming2ApplicationWrapper::GetModifierKeys() const
	{
		FModifierKeysState ModifierKeysState(
			/*bInIsLeftShiftDown*/ ModifierKeys[EModifierKey::LeftShift].bActive,
			/*bInIsRightShiftDown*/ ModifierKeys[EModifierKey::RightShift].bActive,
			/*bInIsLeftControlDown*/ ModifierKeys[EModifierKey::LeftControl].bActive,
			/*bInIsRightControlDown*/ ModifierKeys[EModifierKey::RightControl].bActive,
			/*bInIsLeftAltDown*/ ModifierKeys[EModifierKey::LeftAlt].bActive,
			/*bInIsRightAltDown*/ ModifierKeys[EModifierKey::RightAlt].bActive,
			/*bInIsLeftCommandDown*/ false,
			/*bInIsRightCommandDown*/ false,
			/*bInAreCapsLocked*/ ModifierKeys[EModifierKey::CapsLock].bActive);
		return ModifierKeysState;
	}
} // namespace UE::PixelStreaming2Input

#undef SAFE_CALL_WRAPPED_APPLICATION_VOID
#undef SAFE_CALL_WRAPPED_APPLICATION_WITH_RETVAL