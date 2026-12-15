// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GameInputDeviceContainer.h"
#include "Framework/Application/SlateApplication.h"	// for GetPlatformCursor
#include "GenericPlatform/ICursor.h"
#include "GameInputUtils.h"
#include "GameInputLogging.h"
#include "GameInputDeveloperSettings.h"
#include "HAL/IConsoleManager.h"
#include "Processors/IGameInputDeviceProcessor.h"
#include "Processors/GameInputDeviceProcessor_Touch.h"
#include "Processors/GameInputDeviceProcessor_Sensor.h"
#include "Processors/GameInputDeviceProcessor_Raw.h"
#include "Processors/GameInputDeviceProcessor_RacingWheel.h"
#include "Processors/GameInputDeviceProcessor_KeyboardMouse.h"
#include "Processors/GameInputDeviceProcessor_Gamepad.h"
#include "Processors/GameInputDeviceProcessor_FlightStick.h"
#include "Processors/GameInputDeviceProcessor_Controller.h"
#include "Processors/GameInputDeviceProcessor_ArcadeStick.h"

#include "GameInputSynchronization.h"
#include "GameInputTouch.h"

namespace GameInputDeviceContainerCVars
{
	static TAutoConsoleVariable<bool> CVarRecoverOnReferenceReadingTooOld(
		TEXT("GameInput.Rollback.RecoverOnReferenceReadingTooOld"),
		true,
		TEXT("When true, recover same-frame via GetCurrentReading if GetNextReading returns GAMEINPUT_E_REFERENCE_READING_TOO_OLD instead of resetting LastReading and dropping the poll."));
}

FGameInputDeviceContainer::FGameInputDeviceContainer(
	const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler,
	IGameInputDevice* InDevice,
	GameInputKind InAllowedGameInputKinds,
	FPlatformUserId InUserId, 
	FInputDeviceId InDeviceId)
	: MessageHandler(InMessageHandler)
	, Device(InDevice)
	, AllowedGameInputKinds(InAllowedGameInputKinds)
	, UserId(InUserId)
	, AssignedDeviceId(InDeviceId)
	, IgnoreReadingTimestamp(0)
{
	if (!InDevice)
	{
		ensureAlwaysMsgf(false, TEXT("A Game Input container was created without a valid IGameInputDevice! This container will fail to process any input and we should not have gotten here."));
		return;
	}

	// Initialize the App Local ID, which should never change on this container
	if (const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(Device))
	{
		LocalDeviceId = Info->deviceId;

		// Resolve the "v0" DLI synchronization interface once, here, rather than QueryInterface-ing the
		// device every frame in ProcessInput. Restrict it to controller-class devices: DLI only applies to
		// them, and QueryInterface for the v0 interface faults inside the GameInput runtime on non-controller
		// devices - e.g. a chatpad that enumerates as a Keyboard - even though direct calls on the same
		// object succeed. Caching the result also holds a strong reference that keeps the device alive.
		if ((Info->supportedInput & GameInputKindController) != 0)
		{
			SynchronizationInterface.Attach(UE::GameInput::QuerySynchronizationInterfaceV0(Device));
		}
	}
}

void FGameInputDeviceContainer::SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
{
	MessageHandler = InMessageHandler;
}

void FGameInputDeviceContainer::InitializeDeviceProcessors()
{
	if (!Device)
	{
		return;
	}

	// Based on the GameInputKind of this device, create any processors that are supported
	const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(Device);

	const GameInputKind DeviceKind = Info->supportedInput;

	UE_LOGF(LogGameInput, Log, "InitializeDeviceProcessors for device kind %ls with an allowed kind of %ls", *UE::GameInput::LexToString(DeviceKind), *UE::GameInput::LexToString(AllowedGameInputKinds));

	InitializeDeviceProcessors_Impl();
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
void FGameInputDeviceContainer::InitalizeDeviceProcessors()
{
	InitializeDeviceProcessors();
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

void FGameInputDeviceContainer::RecreateDeviceProcessors(const GameInputKind InAllowedGameInputKinds)
{
	UE_CLOGF(AllowedGameInputKinds != InAllowedGameInputKinds,
		LogGameInput, Log, "[%s] Recreating device processors with new allowance. Changing from %ls to %ls",
		__func__, *UE::GameInput::LexToString(AllowedGameInputKinds), *UE::GameInput::LexToString(InAllowedGameInputKinds));
	
	AllowedGameInputKinds = InAllowedGameInputKinds;

	// Tear down the old input processors
	ClearInputState(nullptr);
	Processors.Empty();

	// Create them again with the new allowed input kinds
	InitializeDeviceProcessors();
}

void FGameInputDeviceContainer::InitializeDeviceProcessors_Impl()
{
	if (!Device)
	{
		return;
	}

	// Based on the GameInputKind of this device, create any processors that are supported
	const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(Device);

	const GameInputKind DeviceKind = Info->supportedInput;

	if (DeviceKind & AllowedGameInputKinds & GameInputKindGamepad)
	{
		Processors.Emplace(MakeShared<FGameInputGamepadDeviceProcessor>());
	}
	
	if (DeviceKind & AllowedGameInputKinds & GameInputKindKeyboard)
	{
		Processors.Emplace(MakeShared<FGameInputKeyboardDeviceProcessor>());
	}
	
	// TODO: This was throwing a linker error on some platforms, investigate.
	//if (DeviceKind & AllowedGameInputKinds & GameInputKindMouse)
	//{
	//	// TODO: Make high precision mouse a config setting
	//	Processors.Emplace(MakeShared<FGameInputMouseDeviceProcessor>(FSlateApplication::Get().GetPlatformCursor()));
	//}

	// GameInputKindTouch is absent from newer ("v3") GameInput headers; use the version-agnostic value
	// from the GameInputUtilities shim so this check compiles regardless of the active header version.
	if (DeviceKind & AllowedGameInputKinds & static_cast<GameInputKind>(UE::GameInput::TouchReadingKindV0))
	{
		Processors.Emplace(MakeShared<FGameInputTouchDeviceProcessor>());
	}

	// Only allow for external controller devices have have specified configs if that is enabled
	const UGameInputDeveloperSettings* Settings = GetDefault<UGameInputDeveloperSettings>();
	const UGameInputPlatformSettings* PlatformSettings = UGameInputPlatformSettings::Get();
	
	// "Controller" types
	if (DeviceKind & AllowedGameInputKinds & GameInputKindController)
	{
		const bool bIsDeviceAllowed =
			PlatformSettings->bSpecialDevicesRequireExplicitDeviceConfiguration ?
			(Settings->FindDeviceConfiguration(Info) != nullptr) :
			true;

		if (bIsDeviceAllowed)
		{
			Processors.Emplace(MakeShared<FGameInputControllerDeviceProcessor>());
		}
		else
		{
			UE_LOGF(
				LogGameInput,
				Warning,
				"A game input controller device (%ls) was connected but will not be processed because it does not have an explict device configuration",
				*UE::GameInput::LexToString(Device));
		}
	}

#if UE_GAMEINPUT_SUPPORTS_RAW
	// Raw Input
	if (DeviceKind & AllowedGameInputKinds & GameInputKindRawDeviceReport)
	{
		const bool bIsDeviceAllowed =
			PlatformSettings->bSpecialDevicesRequireExplicitDeviceConfiguration ?
			(Settings->FindDeviceConfiguration(Info) != nullptr) :
			true;

		if (bIsDeviceAllowed)
		{
			Processors.Emplace(MakeShared<FGameInputRawDeviceProcessor>());
		}
		else
		{
			UE_LOGF(
				LogGameInput,
				Warning,
				"A raw game input device (%ls) was connected but will not be processed because it does not have an explicit device configuration",
				*UE::GameInput::LexToString(Device));
		}
	}
#endif	// UE_GAMEINPUT_SUPPORTS_RAW

	// Racing wheels
	if (DeviceKind & AllowedGameInputKinds & GameInputKindRacingWheel)
	{
		Processors.Emplace(MakeShared<FGameInputRacingWheelProcessor>());
	}

	// Arcade sticks
	if (DeviceKind & AllowedGameInputKinds & GameInputKindArcadeStick)
	{
		Processors.Emplace(MakeShared<FGameInputArcadeStickProcessor>());
	}

	// Flight sticks
	if (DeviceKind & AllowedGameInputKinds & GameInputKindFlightStick)
	{
		Processors.Emplace(MakeShared<FGameInputFlightStickProcessor>());
	}

	// If this gamepad device has any "Sensor" support, then add that as well.
#if UE_GAMEINPUT_SUPPORTS_SENSORS
	if (DeviceKind & AllowedGameInputKinds & GameInputKindSensors)
	{
		Processors.Emplace(MakeShared<FGameInputGamepadSensorDeviceProcessor>());
	}
#endif
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
void FGameInputDeviceContainer::InitalizeDeviceProcessors_Impl()
{
	InitializeDeviceProcessors_Impl();
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

const GameInputKind FGameInputDeviceContainer::ProcessInput(IGameInput* GameInput, const GameInputKind CurrentSupportedKind, const GameInputKind ProcessedKindsForPlatformUserThisFrame)
{
	GameInputKind OutProcessedInputKinds = GameInputKindUnknown;

	// If we don't have a valid IGameInputDevice, then this device has been disconnected and there
	// is no need to attempt to get any Game Input readings from it. 
	//	
	// Calling GetCurrentReading with a null IGameInputDevice will actually return _all_ game input readings, which 
	// we don't want to process. We only care about readings associated with this container's device.
	// 
	// @see https://docs.xbox.com/reference/input/gameinput/interfaces/igameinput/methods/igameinput_getcurrentreading
	if (!Device)
	{
		return OutProcessedInputKinds;
	}

	const bool bDoNotProcessDuplicateCapabilitiesForSingleUser = GetDefault<UGameInputDeveloperSettings>()->bDoNotProcessDuplicateCapabilitiesForSingleUser;

	// We can send a Synchronization Hint to Game Input to make possible improvements to input latency with
	// the Dynamic Latency Input (DLI) interface. The docs say to send this hint just before the first read of
	// any input on the device for the simulation, which will be directly below in the "GetCurrentReading" call.
	//
	// For supported devices, DLI will then attempt to sync the reporting rate of the controller
	// with that of the game simulation, providing better input latency.
	// Note: If you call this at higher than 125hz, the DLI interface will disable itself
	//
	// Send it only for reads on the game thread. With the input thread off, every read is the game thread's one read
	// per frame, as before. With the input thread on, the device is also read on the input thread, well over that
	// rate, and the game thread's read is its pre-drain poll (input.Thread.GameThreadTopUpPoll), right before the
	// frame consumes the input, which is the read the hint is for. That poll is skipped for a frame when the input
	// thread is in the middle of a pass, and then the frame has no hint. With that poll turned off, the game thread reads
	// the device only while the input thread's polling is paused, so at other times no hint is sent and DLI does not sync
	// the device, which is also what happens when the hint rate disables it.
	if (IsInGameThread())
	{
		UE::GameInput::SendInputSynchronizationHintV0(SynchronizationInterface.Get());
	}

	// keep reading the input snapshots for this device
	if (!LastReading.IsValid())
	{				
		GameInput->GetCurrentReading(CurrentSupportedKind, Device, &LastReading);
	}

	int32 NumReadingsProcessed = 0;

	while (LastReading.IsValid())
	{
		// The current game input reading. This can be null if there is nothing else in the input stack
		TComPtr<IGameInputReading> Reading;
		HRESULT hr = GameInput->GetNextReading(LastReading.Get(), CurrentSupportedKind, Device, &Reading);
		
		// On the last reading of the frame for this device, there will not be a "next" reading.
		bool bIsLastReadingOfFrame = (hr == GAMEINPUT_E_READING_NOT_FOUND);

		if (FAILED(hr) && !bIsLastReadingOfFrame)
		{
			if (hr == GAMEINPUT_E_REFERENCE_READING_TOO_OLD && GameInputDeviceContainerCVars::CVarRecoverOnReferenceReadingTooOld.GetValueOnAnyThread())
			{
				// Under NuGet GameInput v3, unchanged readings are suppressed, so LastReading can age out of
				// the history buffer during idle/steady periods. Recover immediately in this same poll via
				// GetCurrentReading instead of resetting LastReading and dropping a frame of input.
				TComPtr<IGameInputReading> CurrentReading;
				const HRESULT CurrentHr = GameInput->GetCurrentReading(CurrentSupportedKind, Device, &CurrentReading);
				if (SUCCEEDED(CurrentHr) && CurrentReading.IsValid())
				{
					const uint64 LastTs = LastReading->GetTimestamp();
					const uint64 CurrentTs = CurrentReading->GetTimestamp();
					const bool bHasNewerReading = (CurrentTs > LastTs);

					if (bHasNewerReading)
					{
						UE_LOGF(LogGameInput, Verbose, "Recovered newer reading same-frame after GAMEINPUT_E_REFERENCE_READING_TOO_OLD (lastTs=%llu, curTs=%llu, device=%ls)",
							LastTs, CurrentTs, *UE::GameInput::LexToString(Device));
						// Process the newer reading this frame, then continue draining from it.
						Reading = CurrentReading;
					}
					else
					{
						UE_LOGF(LogGameInput, VeryVerbose, "Recovered unchanged reading same-frame after GAMEINPUT_E_REFERENCE_READING_TOO_OLD (ts=%llu, device=%ls)",
							CurrentTs, *UE::GameInput::LexToString(Device));
						// No newer reading exists yet; fall through to PostProcessInput for held state/repeats.
						Reading.Reset();
						bIsLastReadingOfFrame = true;
					}
				}
				else
				{
					LastReading.Reset();
					break;
				}
			}
			else
			{
				UE_LOGF(LogGameInput, VeryVerbose, "GetNextReading failed with 0x%08X; resetting LastReading for next frame (device=%ls)",
					static_cast<uint32>(hr), *UE::GameInput::LexToString(Device));
				// unexpected error - start from scratch next frame
				LastReading.Reset();
				break;
			}
		}

		// ignore this input if we're suppressing input for a while
		if (Reading && Reading->GetTimestamp() < IgnoreReadingTimestamp)
		{
			LastReading = Reading;
			return OutProcessedInputKinds;
		}

		const GameInputKind CurrentReadingKind = Reading ? Reading->GetInputKind() : LastReading->GetInputKind();

		// Pass along this reading to our Input Processors, who will actually do the work of sending messages
		// and events to the message handler
		IGameInputDeviceProcessor::FGameInputEventParams Params = {};
		Params.Reading = Reading;
		Params.PreviousReading = LastReading;
		Params.Device = Device;
		Params.MessageHandler = MessageHandler;
		Params.PlatformUserId = UserId;
		Params.InputDeviceId = AssignedDeviceId;

		for (TSharedPtr<IGameInputDeviceProcessor>& Processor : Processors)
		{
			const GameInputKind ProcessorKind = Processor->GetSupportedReadingKind();

			// The first time we process this, check for if the user has already handled a processor of this kind during this frame.
			// If they have, then we should skip processing for the rest of this frame.
			if (NumReadingsProcessed == 0 && bDoNotProcessDuplicateCapabilitiesForSingleUser && (ProcessedKindsForPlatformUserThisFrame & ProcessorKind) != 0)
			{
				continue;
			}

			// Only try and process this processor if the GameInput reading has readings for it
			if ((ProcessorKind & CurrentReadingKind) != 0)
			{
				bool bHasInputThisFrame = false;
				if (bIsLastReadingOfFrame)
				{
					// On the last reading input for the frame, the current reading pointer should be null
					ensure(!Params.Reading && Params.PreviousReading);
					bHasInputThisFrame |= Processor->PostProcessInput(Params);
				}
				else
				{
					// When processing normal input we should always have a current
					// and previous reading
					ensure(Params.Reading && Params.PreviousReading);
					bHasInputThisFrame |= Processor->ProcessInput(Params);
					++NumReadingsProcessed;
				}

				// Keep track of what input processors have sent events
				if (bHasInputThisFrame)
				{
					OutProcessedInputKinds |= ProcessorKind;
				}				
			}
		}

		// if this was the last reading of the frame, then Reading is going to be null
		// we don't need to track anything here because it happened on the previous iteration
		if (bIsLastReadingOfFrame)
		{
			break;
		}

		// Remember this reading so that we can diff against it next frame if we need to
		LastReading = Reading;

		// Keep track of the timestamp of this reading so that we can later determine the most recently used device
		LastReadingTimestamp = LastReading->GetTimestamp();
	}

	UE_CLOGF(NumReadingsProcessed > 0, LogGameInput, VeryVerbose, "Processed '%d' GameInput readings off the input stack for device: %ls", NumReadingsProcessed, *UE::GameInput::LexToString(Device));

	return OutProcessedInputKinds;
}

void FGameInputDeviceContainer::ClearInputState(IGameInput* GameInput)
{
	IGameInputDeviceProcessor::FGameInputEventParams Params = {};
	Params.Reading = nullptr;	// We have no reading when we clear input
	Params.PreviousReading = nullptr;
	Params.Device = Device;
	Params.MessageHandler = MessageHandler;
	Params.PlatformUserId = UserId;
	Params.InputDeviceId = AssignedDeviceId;

	for (TSharedPtr<IGameInputDeviceProcessor>& Processor : Processors)
	{
		Processor->ClearState(Params);
	}

	LastReading.Reset();
}

IGameInputDevice* FGameInputDeviceContainer::GetGameInputDevice() const
{
	return Device;
}

void FGameInputDeviceContainer::SetGameInputDevice(IGameInputDevice* InDevice)
{
	// If the devices are the same, we can early exit. Nothing needs to happen
	if (InDevice == Device)
	{
		return;
	}

	Device = InDevice;

	// The device changed, so drop any cached synchronization interface; it is re-resolved below for a
	// valid controller-class device (and stays null for a null or non-controller device).
	SynchronizationInterface.Reset();

	if (Device)
	{
		// Ensure that the local app device ID is the same as it was before
		// Every input device that is connected to game input has a unique App Local ID, so if we are
		// using the same container then it should be the same.
		//
		// In this case, we would get here if the IGameInputDevice pointer was set to null upon disconnection,
		// and then the device was re-connected.
		if (const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(Device))
		{
			const bool bAppIdsAreTheSame = (FMemory::Memcmp(&Info->deviceId, &LocalDeviceId, sizeof(LocalDeviceId)) == 0);
			ensure(bAppIdsAreTheSame);

			// See the constructor: only controller-class devices get the v0 DLI query - it faults inside
			// the GameInput runtime on others.
			if ((Info->supportedInput & GameInputKindController) != 0)
			{
				SynchronizationInterface.Attach(UE::GameInput::QuerySynchronizationInterfaceV0(Device));
			}
		}
	}
}

APP_LOCAL_DEVICE_ID FGameInputDeviceContainer::GetGameInputDeviceId() const
{
	return LocalDeviceId;
}

void FGameInputDeviceContainer::SetPlatformUserId(const FPlatformUserId InUserId)
{
	UserId = InUserId;
}

FPlatformUserId FGameInputDeviceContainer::GetPlatformUserId() const
{
	return UserId;
}

void FGameInputDeviceContainer::SetInputDeviceId(const FInputDeviceId InDeviceId)
{
	AssignedDeviceId = InDeviceId;
}

FInputDeviceId FGameInputDeviceContainer::GetDeviceId() const
{
	return AssignedDeviceId;
}

uint64 FGameInputDeviceContainer::GetLastReadingTimestamp() const 
{ 
	return LastReadingTimestamp; 
}

const int32 FGameInputDeviceContainer::GetNumberOfProcessors() const
{
	return Processors.Num();
}

bool FGameInputDeviceContainer::IsKeyboardMouseOnlyDevice() const
{
	if (Processors.IsEmpty())
	{
		return false;
	}

	for (const TSharedPtr<IGameInputDeviceProcessor>& Processor : Processors)
	{
		if ((Processor->GetSupportedReadingKind() & ~(GameInputKindKeyboard | GameInputKindMouse)) != 0)
		{
			return false;
		}
	}

	return true;
}
