// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IGameInputDeviceInterface.h"
#include "GameInputDeveloperSettings.h"
#include "GameInputLogging.h"
#include "GameInputUtils.h"

#include "GameInputHapticEndpointFactory.h"
#include "GameInputHaptics.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "GenericPlatform/GenericPlatformInputPump.h"
#include "Misc/CoreDelegates.h"
#include "GenericPlatform/IInputInterface.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"

namespace UE::GameInput
{
	static TAutoConsoleVariable<bool> CVarGameInputEnumerateDeviceTypeOnConnection
	(
		TEXT("gameinput.bEnumerateDeviceTypeOnConnection"),
		true,
		TEXT("If true, EnumerateCurrentlyConnectedDeviceTypes will be called upon device connect and disconnect"),
		ECVF_Default
	);

	static TAutoConsoleVariable<bool> CVarGameInputSkipInitIfRenderDocAttached
	(
		TEXT("gameinput.bSkipInitIfRenderDocAttached"),
		true,
		TEXT("If true, GameInput device callbacks will not be registered when the RenderDoc plugin is active. "
			 "The RenderDoc plugin attempts to load the same DLLs as some of GameInput, which causes an internal abort in GameInputRedist.dll's dispatcher thread."
			 "This issue is for GameInputRedist.dll versions 3.2+"),
		ECVF_Default
	);
	
	static bool ShouldSkipFromRenderDoc()
	{
		if (!UE::GameInput::CVarGameInputSkipInitIfRenderDocAttached.GetValueOnAnyThread())
		{
			return false;
		}

		// -attachrenderdoc on the command line triggers RenderDoc to attach at startup
		if (FParse::Param(FCommandLine::Get(), TEXT("attachrenderdoc")))
		{
			return true;
		}

		// renderdoc.AutoAttach non-zero also causes RenderDoc to attach
		if (const IConsoleVariable* AutoAttachCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("renderdoc.AutoAttach")))
		{
			if (AutoAttachCVar->GetInt() != 0)
			{
				return true;
			}
		}

		return false;
	}
	
};

IGameInputDeviceInterface::IGameInputDeviceInterface(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler, IGameInput* InGameInput)
	: MessageHandler(InMessageHandler)
	, GameInput(InGameInput)
	, ConnectionChangeCallbackToken{}
	, CurrentlyConnectedDeviceTypes(GameInputKindUnknown)
	, bWasinitialized(false)
	, bIsAppCurrentlyConstrained(false)
	, bWasAppConstrainedLastTick(false)
{
	// Resolve the platform settings on the game thread before this device is polled. Polls on the input thread then
	// read the cached object instead of looking it up there (see UGameInputPlatformSettings::Get). Input device modules
	// can register, and so create their device, off the game thread. Then lookups go through the settings manager, as
	// before, until a game-thread call (such as the game thread's own device poll) fills the cache.
	if (IsInGameThread())
	{
		UGameInputPlatformSettings::Get();
	}
}

IGameInputDeviceInterface::~IGameInputDeviceInterface()
{
	if (ConnectionChangeCallbackToken)
	{
		if (GameInput)
		{
#if GAMEINPUT_API_VERSION >= 1
			GameInput->UnregisterCallback(ConnectionChangeCallbackToken);
#else
			GameInput->UnregisterCallback(ConnectionChangeCallbackToken, UINT64_MAX);
#endif
			
			GameInput.Reset();
		}

#if GAMEINPUT_API_VERSION >= 1
		ConnectionChangeCallbackToken = {};
#else
		ConnectionChangeCallbackToken = GAMEINPUT_INVALID_CALLBACK_TOKEN_VALUE;
#endif
	}

	FCoreDelegates::ApplicationWillDeactivateDelegate.RemoveAll(this);
	FCoreDelegates::ApplicationHasReactivatedDelegate.RemoveAll(this);
}

void IGameInputDeviceInterface::Initialize()
{
	BindDeviceStatusCallbacks();
	bWasinitialized = true;
}

void IGameInputDeviceInterface::Tick(float DeltaTime)
{

	FScopeLock Lock(&DeviceInfoCS);

	// Tick opens every poll, ahead of both event passes, so the bookkeeping they share starts fresh here.
	PlatformUsersWhoHaveHadInputThisFrame.Reset();

	// At this point we normally will have a valid game input object.
	// However, during boot it may be still getting created in the background, 
	// so early exit in that case.
	if (!GameInput)
	{
		return;
	}
	
	// Process any input devices so long as we are not constrained
	if (!bIsAppCurrentlyConstrained)
	{
		// Handle any device connection/disconnection state changes first before attempting to process any devices
		ProcessDeferredDeviceConnectionChanges();
	}
	
}

void IGameInputDeviceInterface::SendPlatformInputEvents()
{
	if (!bWasinitialized || !GameInput)
	{
		return;
	}

	FScopeLock Lock(&DeviceInfoCS);

	if (bIsAppCurrentlyConstrained)
	{
		return;
	}

	// Keyboards and mice are polled here, on the Platform input channel, so their events reach Slate like
	// message-pump keyboard/mouse input does: not held back by the modal/focus gate that applies to gamepads,
	// and drained ahead of any typed characters a platform sequences after the Platform drain (see
	// GenericApplication::OnPlatformInputEventsDrained), which text entry such as the debug console requires
	// to arrive after their key-down. A device combining either with other kinds (e.g. a gamepad with a
	// chatpad) has a single reading cursor, so it stays on the Game channel with the rest of its input.
	const GameInputKind AllowedInputKindsThisFrame = GetCurrentGameInputKindSupport();

	for (const TSharedPtr<FGameInputDeviceContainer>& KnownDevice : DeviceData)
	{
		if (KnownDevice->IsKeyboardMouseOnlyDevice())
		{
			ProcessDeviceInput(KnownDevice, AllowedInputKindsThisFrame);
		}
	}
}

void IGameInputDeviceInterface::SendControllerEvents()
{

	// At this point we normally will have a valid game input object.
	// However, during boot it may be still getting created in the background, 
	// so early exit in that case.
	
	if (!bWasinitialized)
	{
		return;
	}
	
	if (!GameInput)
	{
		return;
	}

	FScopeLock Lock(&DeviceInfoCS);

	// On the first update coming back from being constrained, we want to reset
	// the state of inputs
	if (bIsAppCurrentlyConstrained && !bWasAppConstrainedLastTick)
	{
		DetermineStateAfterFirstUnconstrainedUpdate();
	}

	// Process any input devices so long as we are not constrained
	if (!bIsAppCurrentlyConstrained)
	{
		// The allowed input kinds that we can read from the IGameInput interface.
		const GameInputKind AllowedInputKindsThisFrame = GetCurrentGameInputKindSupport();

		for (const TSharedPtr<FGameInputDeviceContainer>& KnownDevice : DeviceData)
		{
			// Keyboard/mouse-only devices were already polled on the Platform channel by SendPlatformInputEvents
			if (!KnownDevice->IsKeyboardMouseOnlyDevice())
			{
				ProcessDeviceInput(KnownDevice, AllowedInputKindsThisFrame);
			}
		}
	}

	bWasAppConstrainedLastTick = bIsAppCurrentlyConstrained;

}

void IGameInputDeviceInterface::ProcessDeviceInput(const TSharedPtr<FGameInputDeviceContainer>& KnownDevice, GameInputKind AllowedInputKinds)
{
	const FPlatformUserId UserId = KnownDevice->GetPlatformUserId();

	// Figure out what GameInputKind's this platform user has already handled this frame.
	GameInputKind& AlreadyProcessedInputKinds = PlatformUsersWhoHaveHadInputThisFrame.FindOrAdd(UserId, /* default init value */ GameInputKindUnknown);

	// Actually process our input here, and get a bitmask back of what GameInputKind's have sent events.
	const GameInputKind InputKindsWithEvents = KnownDevice->ProcessInput(GameInput, AllowedInputKinds, AlreadyProcessedInputKinds);

	// Keep track what kinds of input that this platform user has processed this frame for use on the next device
	AlreadyProcessedInputKinds |= InputKindsWithEvents;

	// Keep track of the most recent device that is being used by each given platform user
	// We need to do this whenever we receive input, which is true as long as there was an input kind processed this frame.
	if (InputKindsWithEvents != GameInputKindUnknown)
	{
		// If we know input came from a device associated to this platform user already, then check our timestamp to see if it is newer then it
		if (const TSharedPtr<FGameInputDeviceContainer>* MostRecentKnownDevice = PlatformUserIdToMostRecentDeviceContainer.Find(UserId))
		{
			// If the current device that was just processed has a more recent timestamp then the known one, then
			// use it as our most recent device instead
			if (KnownDevice->GetLastReadingTimestamp() > (*MostRecentKnownDevice)->GetLastReadingTimestamp())
			{
				PlatformUserIdToMostRecentDeviceContainer[UserId] = KnownDevice;
			}
		}
		else
		{
			PlatformUserIdToMostRecentDeviceContainer.Add(UserId, KnownDevice);
		}
	}
}

void IGameInputDeviceInterface::SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
{
	MessageHandler = InMessageHandler;

	for (const TSharedPtr<FGameInputDeviceContainer>& KnownDevice : DeviceData)
	{
		KnownDevice->SetMessageHandler(InMessageHandler);
	}
}

bool IGameInputDeviceInterface::Exec(UWorld* InWorld, const TCHAR* Cmd, FOutputDevice& Ar)
{
	// required by IInputDevice interface
	return false;
}

void IGameInputDeviceInterface::SetChannelValue(int32 ControllerId, FForceFeedbackChannelType ChannelType, float Value)
{
	IPlatformInputDeviceMapper& DeviceMapper = IPlatformInputDeviceMapper::Get();
	FPlatformUserId UserId = PLATFORMUSERID_NONE;
	FInputDeviceId DeviceId = INPUTDEVICEID_NONE;
	DeviceMapper.RemapControllerIdToPlatformUserAndDevice(ControllerId, UserId, DeviceId);

	if (!UserId.IsValid())
	{
		return;
	}

	GameInputRumbleParams RumbleParams = {};

	switch (ChannelType)
	{
	case FForceFeedbackChannelType::LEFT_LARGE:
		RumbleParams.lowFrequency = FMath::Clamp(Value, 0.0f, 1.0f);
		break;
	case FForceFeedbackChannelType::LEFT_SMALL:
		RumbleParams.leftTrigger = FMath::Clamp(Value, 0.0f, 1.0f);
		break;
	case FForceFeedbackChannelType::RIGHT_LARGE:
		RumbleParams.highFrequency = FMath::Clamp(Value, 0.0f, 1.0f);
		break;
	case FForceFeedbackChannelType::RIGHT_SMALL:
		RumbleParams.rightTrigger = FMath::Clamp(Value, 0.0f, 1.0f);
		break;
	}

	// Send a rumble event for every input device that is mapped to this platform user
	for (const TSharedPtr<FGameInputDeviceContainer>& KnownDevice : DeviceData)
	{
		if (DeviceMapper.GetUserForInputDevice(KnownDevice->GetDeviceId()) == UserId)
		{
			if (IGameInputDevice* Device = KnownDevice->GetGameInputDevice())
			{
				Device->SetRumbleState(&RumbleParams);
			}
		}
	}

}

void IGameInputDeviceInterface::SetChannelValues(int32 ControllerId, const FForceFeedbackValues& Values)
{
	// TODO: Allow native input device id's to FInputDeviceId's in the platform input device mapper
	IPlatformInputDeviceMapper& DeviceMapper = IPlatformInputDeviceMapper::Get();
	FPlatformUserId UserId = PLATFORMUSERID_NONE;
	FInputDeviceId DeviceId = INPUTDEVICEID_NONE;
	DeviceMapper.RemapControllerIdToPlatformUserAndDevice(ControllerId, UserId, DeviceId);

	if (!UserId.IsValid())
	{
		return;
	}

	GameInputRumbleParams RumbleParams = {};

	RumbleParams.lowFrequency = FMath::Clamp(Values.LeftLarge, 0.0f, 1.0f);
	RumbleParams.leftTrigger = FMath::Clamp(Values.LeftSmall, 0.0f, 1.0f);
	RumbleParams.highFrequency = FMath::Clamp(Values.RightLarge, 0.0f, 1.0f);
	RumbleParams.rightTrigger = FMath::Clamp(Values.RightSmall, 0.0f, 1.0f);

	// Send a rumble event for every input device that is mapped to this platform user
	for (const TSharedPtr<FGameInputDeviceContainer>& KnownDevice : DeviceData)
	{
		if (DeviceMapper.GetUserForInputDevice(KnownDevice->GetDeviceId()) == UserId)
		{
			if (IGameInputDevice* Device = KnownDevice->GetGameInputDevice())
			{
				Device->SetRumbleState(&RumbleParams);
			}
		}
	}
}

bool IGameInputDeviceInterface::IsGamepadAttached() const
{
	// We will treat both Gamepads and Controller's as "Gamepads" as far as UE is concerned. 
	return CurrentlyConnectedDeviceTypes & GameInputKindGamepad || CurrentlyConnectedDeviceTypes & GameInputKindController;
}

bool IGameInputDeviceInterface::IsKeyboardAttached() const
{
	return (CurrentlyConnectedDeviceTypes & GameInputKindKeyboard) != 0;
}

GameInputKind IGameInputDeviceInterface::GetCurrentGameInputKindSupport() const
{
	GameInputKind RegisterInputKindMask = GameInputKindUnknown;
	
	const UGameInputPlatformSettings* PlatformSettings = UGameInputPlatformSettings::Get();
	
	if (PlatformSettings->bProcessController)
	{
		RegisterInputKindMask |= (GameInputKindController | GameInputKindControllerAxis | GameInputKindControllerButton | GameInputKindControllerSwitch);
	}

#if UE_GAMEINPUT_SUPPORTS_RAW
	if (PlatformSettings->bProcessRawInput)
	{
		RegisterInputKindMask |= GameInputKindRawDeviceReport;
	}
#endif

	if (PlatformSettings->bProcessGamepad)
	{
		RegisterInputKindMask |= GameInputKindGamepad;
	}

#if UE_GAMEINPUT_SUPPORTS_SENSORS
	if (PlatformSettings->bProcessSensors)
	{
		RegisterInputKindMask |= GameInputKindSensors;
	}
#endif
	
	if (PlatformSettings->bProcessKeyboard)
	{
		RegisterInputKindMask |= GameInputKindKeyboard;
	}

	if (PlatformSettings->bProcessMouse)
	{
		RegisterInputKindMask |= GameInputKindMouse;
	}

	if (PlatformSettings->bProcessRacingWheel)
	{
		RegisterInputKindMask |= GameInputKindRacingWheel;
	}

	if (PlatformSettings->bProcessArcadeStick)
	{
		RegisterInputKindMask |= GameInputKindArcadeStick;
	}

	if (PlatformSettings->bProcessFlightStick)
	{
		RegisterInputKindMask |= GameInputKindFlightStick;
	}

	return RegisterInputKindMask;
}

bool IGameInputDeviceInterface::BindDeviceStatusCallbacks()
{
	if (!GameInput)
	{
		return false;
	}
	
	// First, check if we are already bound to something. If so, unbind it
	if (ConnectionChangeCallbackToken)
	{
#if GAMEINPUT_API_VERSION >= 1
		GameInput->UnregisterCallback(ConnectionChangeCallbackToken);
		ConnectionChangeCallbackToken = {};
#else
		GameInput->UnregisterCallback(ConnectionChangeCallbackToken, UINT64_MAX);
		ConnectionChangeCallbackToken = GAMEINPUT_INVALID_CALLBACK_TOKEN_VALUE;
#endif
	}

	// Hook up device callbacks 
	auto DeviceCallbackFn = [](GameInputCallbackToken CallbackToken, void* Context, IGameInputDevice* Device, uint64 Timestamp, GameInputDeviceStatus CurrentStatus, GameInputDeviceStatus PreviousStatus)
	{
		static_cast<IGameInputDeviceInterface*>(Context)->OnDeviceConnectionChanged(CallbackToken, Device, Timestamp, CurrentStatus, PreviousStatus);
	};

	// TODO: should this be a member variable that subclasses can override? That might be desirable on PC
	GameInputDeviceStatus DeviceStatusMask = (GameInputDeviceNoStatus | GameInputDeviceConnected);

	// Only register for the haptic status when this client can receive it. The runtime filters what it reports by
	// the API version a client was created with, and a QueryInterface for another version can succeed on a client
	// that still never receives that version's data (touch on a "v3" client, see FGameInputTouchReaderV0). This
	// client was created through the GameInputCreate of GameInputBaseIncludes.h, so its version is GAMEINPUT_API_VERSION.
	constexpr bool bClientCreatedWithHapticsApi = (GAMEINPUT_API_VERSION >= 3);
	if (GetDefault<UGameInputDeveloperSettings>()->IsHapticSupportEnabled())
	{
		if (!bClientCreatedWithHapticsApi)
		{
			UE_LOGF(LogGameInput, Log, "Haptic support is enabled, but the IGameInput client was created with API v%d, which does not report haptic info. Haptic audio will not be available.", GAMEINPUT_API_VERSION);
		}
		else if (!UE::GameInput::IsHapticInfoSupportedV3(GameInput.Get()))
		{
			UE_LOGF(LogGameInput, Log, "Haptic support is enabled, but the GameInput runtime does not implement the v3 interface. Haptic audio will not be available.");
		}
		else
		{
			DeviceStatusMask |= static_cast<GameInputDeviceStatus>(UE::GameInput::HapticInfoReadyDeviceStatusV3);
		}
	}
	const GameInputKind RegisterInputKindMask = GetCurrentGameInputKindSupport();

	UE_LOGF(LogGameInput, Log, "Registering Device Callback for GameInputKind: '%ls'. Listening for Device Status: '%ls'.", *UE::GameInput::LexToString(RegisterInputKindMask), *UE::GameInput::LexToString(DeviceStatusMask));
	
	// There is a crash in the internals of the GameInput library when render doc attaches,
	// So for now, avoid attempting to bind because it will crash the editor. 
	if (UE::GameInput::ShouldSkipFromRenderDoc())
	{
		UE_LOGF(LogGameInput, Warning, "RenderDoc attach detected (-attachrenderdoc on the command line, or renderdoc.AutoAttach is non-zero). Skipping GameInput device callback registration to avoid a known crash in GameInputRedist.dll (toggle 'gameinput.bSkipInitIfRenderDocAttached' to disable this and proceed anyway.).");
		return false;
	}

	GameInput->RegisterDeviceCallback(nullptr, RegisterInputKindMask, DeviceStatusMask, GameInputAsyncEnumeration, this, DeviceCallbackFn, &ConnectionChangeCallbackToken);

	// get notified when the app is constrained & unconstrained
	FCoreDelegates::ApplicationWillDeactivateDelegate.AddRaw(this, &IGameInputDeviceInterface::OnAppConstrained);
	FCoreDelegates::ApplicationHasReactivatedDelegate.AddRaw(this, &IGameInputDeviceInterface::OnAppUnconstrained);

	// We are successful if the callback token is valid
#if GAMEINPUT_API_VERSION >= 1
	return true;
#else
	return ConnectionChangeCallbackToken != GAMEINPUT_INVALID_CALLBACK_TOKEN_VALUE;
#endif
}

void IGameInputDeviceInterface::OnDeviceConnectionChanged(GameInputCallbackToken CallbackToken, IGameInputDevice* Device, uint64 Timestamp, GameInputDeviceStatus CurrentStatus, GameInputDeviceStatus PreviousStatus)
{
	// This runs on a GameInput thread, so do not touch any UObject here (IsSupportedDevice reads the developer settings).
	// The first callback of the async enumeration can arrive after the UObject subsystem has shut down during engine exit.
	// The device is filtered in ProcessDeferredDeviceConnectionChanges on the poll thread (game or input thread) instead.
	FScopeLock Lock(&DeviceInfoCS);

	// This event may come in async from GameInput from outside the game thread, so defer it until Tick so we can guarantee game thread access
	IGameInputDeviceInterface::FDeferredDeviceConnectionChanges Event = {};
	Event.Device = Device;
	Event.Timestamp = Timestamp;
	Event.Status = UE::GameInput::DeviceStateToConnectionState(CurrentStatus, PreviousStatus);
	Event.CurrentStatus = CurrentStatus;
	Event.PreviousStatus = PreviousStatus;

	DeferredDeviceConnectionChanges.Emplace(MoveTemp(Event));

	UE_LOGF(LogGameInput, Log, "%ls : Device Connection Changed from '%ls' to '%ls', deferring event processing to next game thread tick",
		*UE::GameInput::LexToString(Device) ,*UE::GameInput::LexToString(PreviousStatus), *UE::GameInput::LexToString(CurrentStatus));
}

bool IGameInputDeviceInterface::IsSupportedDevice(IGameInputDevice* Device) const
{
	if (!Device)
	{
		return false;
	}
	
	const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(Device);
	
	if (!Info)
	{
		return false;
	}

	const UGameInputDeveloperSettings* Settings = GetDefault<UGameInputDeveloperSettings>();

	if (Settings && Settings->ShouldIgnoreDevice(Info))
	{
		return false;
	}
	
	return true;
}

void IGameInputDeviceInterface::HandleHapticsReady(IGameInputDevice* Device, uint64 Timestamp)
{
	UE::GameInput::FGameInputHapticInfo HapticInfo;
	if (!UE::GameInput::QueryHapticInfoV3(Device, HapticInfo))
	{
		UE_LOGF(LogGameInput, Error, "Failed to get haptic info for device %ls", *UE::GameInput::LexToString(Device));
		return;
	}

	HandleHapticsReady_Impl(Device, Timestamp, HapticInfo);
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
void IGameInputDeviceInterface::HandleHapticsReady_Impl(IGameInputDevice* Device, uint64 Timestamp, struct GameInputHapticInfo& HapticInfo)
{
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

void IGameInputDeviceInterface::HandleHapticsReady_Impl(IGameInputDevice* Device, uint64 Timestamp, const UE::GameInput::FGameInputHapticInfo& HapticInfo)
{
	FGameInputHapticEndpointFactory* HapticFactory = UE::GameInput::GetHapticEndpointFactory();
	if (!HapticFactory)
	{
		return;
	}

	// Get the hardware device ID directly from the IGameInputDevice — this is
	// available even if the engine hasn't assigned an FInputDeviceId yet.
	const APP_LOCAL_DEVICE_ID DeviceId = UE::GameInput::GetDeviceAppLocalDeviceId(Device);

	// We may receive multiple haptics-ready notifications for the same device.
	// Skip if this device's haptic audio is already initialized.
	if (HapticFactory->IsDeviceInitialized(DeviceId))
	{
		return;
	}

	FGameInputDeviceContainer* Container = GetDeviceData(Device);
	if (!Container)
	{
		// The device container may not exist yet if the haptics-ready event arrived
		// before the connected event. We'll be called again once the container is created.
		return;
	}

	// Pass the haptic location GUID array through to the WASAPI renderer so it can
	// build the correct WAVEFORMATEXTENSIBLE channel mask.
	UE_LOGF(LogGameInput, Log,
		"HandleHapticsReady_Impl: setting up haptic audio for endpoint='%ls', locations=%d",
		*HapticInfo.AudioEndpointId, HapticInfo.Locations.Num());

	HapticFactory->InitializeDevice(DeviceId, HapticInfo.AudioEndpointId, HapticInfo.Locations);
}

void IGameInputDeviceInterface::TeardownHapticAudio(IGameInputDevice* Device)
{
	// This is a public dispatch function where, if in the future, there is some shared logic that we want to apply
	// every time haptics are torn down, we can add it here a bit easier.
	TeardownHapticAudio_Impl(Device);
}

void IGameInputDeviceInterface::TeardownHapticAudio_Impl(IGameInputDevice* Device)
{
	FGameInputHapticEndpointFactory* HapticFactory = UE::GameInput::GetHapticEndpointFactory();
	if (!HapticFactory)
	{
		return;
	}

	FGameInputDeviceContainer* Container = GetDeviceData(Device);
	if (!Container)
	{
		return;
	}

	HapticFactory->RemoveDevice(Container->GetGameInputDeviceId());
}

void IGameInputDeviceInterface::ProcessDeferredDeviceConnectionChanges()
{
	if (!DeferredDeviceConnectionChanges.IsEmpty())
	{
		// A bit of pre-processing of the connection events to ensure a stable order of execution
		CoalesceDeferredDeviceConnectionChanges();
		
		for (const FDeferredDeviceConnectionChanges& Event : DeferredDeviceConnectionChanges)
		{
			if (!IsSupportedDevice(Event.Device))
			{
				UE_LOGF(
					LogGameInput,
					Verbose,
					"%ls is an unsupported Device and will not be processed. (Connection Changed detected from '%ls' to '%ls')",
					*UE::GameInput::LexToString(Event.Device), *UE::GameInput::LexToString(Event.PreviousStatus), *UE::GameInput::LexToString(Event.CurrentStatus));

				continue;
			}

			// If this event was for a connection, we also need to check if there is Haptic info ready yet.
			// We may receive an event after the initial connection from the device to handle haptics being ready.
			const bool bCurrentlyHasHapticsReady = (static_cast<uint32>(Event.CurrentStatus) & UE::GameInput::HapticInfoReadyDeviceStatusV3) != 0;
			const bool bHadHapticsReady = (static_cast<uint32>(Event.PreviousStatus) & UE::GameInput::HapticInfoReadyDeviceStatusV3) != 0;

			// If the haptics were previously ready, and they no longer are, then we need to tear them down.
			// This can happen when the device is connected or disconnected
			if (bHadHapticsReady && !bCurrentlyHasHapticsReady)
			{
				TeardownHapticAudio(Event.Device);
			}
			
			// No status means that the device has been disconnected
			if (Event.Status == EInputDeviceConnectionState::Disconnected)
			{
				// The disconnect sends the device's final release and zero events. Send them on the channel that
				// carries the device's other input, so they reach the same consumer and drain after the events it
				// queued earlier. On another channel they could drain first, and an older stick value or press
				// would then be the last one applied. Keyboard/mouse-only devices use the Platform channel, all
				// other devices the Game channel (see SendPlatformInputEvents and SendControllerEvents).
				const FGameInputDeviceContainer* DisconnectedDeviceData = GetDeviceData(Event.Device);
				const EInputEventChannel DeviceChannel = (DisconnectedDeviceData && DisconnectedDeviceData->IsKeyboardMouseOnlyDevice())
					? EInputEventChannel::Platform
					: EInputEventChannel::Game;
				FGenericPlatformInputPump::FScopedInputChannel ChannelScope(DeviceChannel);

				HandleDeviceDisconnected(Event.Device, Event.Timestamp);
			}
			else if (Event.Status == EInputDeviceConnectionState::Connected)
			{
				// It is possible that we receive multiple connection events for devices with haptic support
				// on the same frame. In that case, we may have already run the actual device connection logic
				// from a previous event. We can detect these by checking the actual game input connection status
				// and ensuring that we only actually do any new platform user mapping when we need to.
				// TLDR: This prevents us from "double connecting" if we receive multiple connect events per frame
				if (!(Event.PreviousStatus & GameInputDeviceStatus::GameInputDeviceConnected))
				{
					HandleDeviceConnected(Event.Device, Event.Timestamp);
				}
			}

			// If the haptics are ready, and they weren't before, then we need to init them for a connected device.
			if (bCurrentlyHasHapticsReady && !bHadHapticsReady)
			{
				HandleHapticsReady(Event.Device, Event.Timestamp);
			}
		}
		
		DeferredDeviceConnectionChanges.Reset();
	}
}

void IGameInputDeviceInterface::CoalesceDeferredDeviceConnectionChanges()
{
	// Sort the connection events in their reported timestamp order from GameInput, which may not be the order which we received
	// them in on the game thread. Process the oldest timestamps first.
	DeferredDeviceConnectionChanges.StableSort(
		[](const FDeferredDeviceConnectionChanges& A, const FDeferredDeviceConnectionChanges& B)
			{
				return A.Timestamp < B.Timestamp;
			});
}

void IGameInputDeviceInterface::OnAppConstrained()
{
	bIsAppCurrentlyConstrained = true;
}

void IGameInputDeviceInterface::OnAppUnconstrained()
{
	bIsAppCurrentlyConstrained = false;
}

void IGameInputDeviceInterface::DetermineStateAfterFirstUnconstrainedUpdate()
{
	// This should only be called on the first update after coming back from being constrained
	ensure(bIsAppCurrentlyConstrained && !bWasAppConstrainedLastTick);

	for (const TSharedPtr<FGameInputDeviceContainer>& KnownDevice : DeviceData)
	{
		KnownDevice->ClearInputState(GameInput);
	}	
}

FGameInputDeviceContainer* IGameInputDeviceInterface::GetDeviceData(IGameInputDevice* InDevice)
{
	// Check if we already know about the given device
	if (!InDevice)
	{
		return nullptr;
	}

	// Check if we have seen this device's APP_LOCAL_DEVICE_ID before. The IGameInputDevice* could have been invalidated if the device 
	// is being re-connected, but it will have the APP_LOCAL_DEVICE_ID would be the same.
	const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(InDevice);

	FGameInputDeviceContainer* RetVal = nullptr;

	for (const TSharedPtr<FGameInputDeviceContainer>& KnownDevice : DeviceData)
	{
		const APP_LOCAL_DEVICE_ID KnownDeviceId = KnownDevice->GetGameInputDeviceId();

		if (KnownDevice->GetGameInputDevice() == InDevice ||
			(Info && FMemory::Memcmp(&Info->deviceId, &KnownDeviceId, sizeof(KnownDeviceId)) == 0))
		{
			RetVal = KnownDevice.Get();
			break;
		}
	}


	return RetVal;
}

FGameInputDeviceContainer* IGameInputDeviceInterface::GetOrCreateDeviceData(IGameInputDevice* InDevice)
{
	// Check if we already know about the given device
	if (!InDevice)
	{
		return nullptr;
	}

	// Check if we already have some device data about this...
	if (FGameInputDeviceContainer* ExistingDevice = GetDeviceData(InDevice))
	{
		// For existing devices, we want to ensure that their IGameInputDevice pointer matches up with what was given.
		// This may be the case if you disconnect and then reconnect a device, because we can still find it's associated
		// FGameInputDeviceContainer based on the  APP_LOCAL_DEVICE_ID, but the IGameInputDevice pointer would be null.
		ExistingDevice->SetGameInputDevice(InDevice);

		return ExistingDevice;
	}

	// ... if not, then create a new one.
	return CreateDeviceData(InDevice);
}

void IGameInputDeviceInterface::EnumerateCurrentlyConnectedDeviceTypes()
{
	if (!UE::GameInput::CVarGameInputEnumerateDeviceTypeOnConnection.GetValueOnAnyThread())
	{
		return;
	}

	CurrentlyConnectedDeviceTypes = GameInputKindUnknown;

	// Check all of our devices and their supported input flags
	for (TSharedPtr<FGameInputDeviceContainer>& KnownDevice : DeviceData)
	{
		if (KnownDevice)
		{
			if (IGameInputDevice* Device = KnownDevice->GetGameInputDevice())
			{
				if (const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(Device))				
				{
					CurrentlyConnectedDeviceTypes |= Info->supportedInput;
				}
			}
		}
	}
}
