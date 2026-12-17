// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "InputReplayTypes.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"

class FGenericApplicationMessageHandler;
class FGenericWindow;
class FInputReplayPollDevice;
class GenericApplication;

/**
 * Replays a recorded input file onto the live application.
 *
 * Tick dispatches due events on the game thread unless the selected mode assigns them to the device.
 * The device polls the Platform and Game channels separately. Both channels and Tick use one clock.
 * The loader preserves the recorded order of events with equal timestamps.
 *
 * The message handler receives each event on its recorded channel. With the input thread active,
 * FMultiThreadedInputMessageHandler queues the event for the next eligible drain.
 * With the input thread off, the application handles the event synchronously.
 *
 * FInputReplayInjectionScope identifies replay input. Stop releases all held inputs.
 */
class FInputReplayPlayer
{
public:
	struct FPlaybackOptions
	{
		float TimeScale = 1.0f;

		bool bLoop = false;

		/**
		 * Remap recorded PlatformUserId/InputDeviceId onto this machine's primary
		 * user + default device, so gamepad input recorded from any pairing lands
		 * on local player 0. Off = replay ids verbatim.
		 */
		bool bRemapToPrimaryUser = true;

		/**
		 * Select the device-poll replay mode. Mode 0 dispatches on the game thread.
		 * Mode 1 polls gamepad events. Mode 2 also polls supported keyboard and mouse events.
		 */
		int32 DevicePollMode = 0;
	};

	~FInputReplayPlayer();

	/**
	 * Parses FilePath and holds the events ready without dispatching, so a
	 * deferred start can fail fast at command time instead of silently when the
	 * countdown elapses. Returns false (with OutError set) on load failure.
	 */
	bool LoadFile(const FString& FilePath, const FPlaybackOptions& InOptions, FString& OutError);

	/**
	 * Like LoadFile but from in-memory JSONL content instead of a file - used to
	 * play a recording uploaded from a tool WITHOUT writing it to the target's
	 * disk (required for consoles whose disk is not writable). SourceLabel is
	 * only for status/messages.
	 */
	bool LoadFromContent(const FString& Content, const FString& SourceLabel, const FPlaybackOptions& InOptions, FString& OutError);

	/** Starts dispatching the events held by the last successful LoadFile. */
	bool StartLoaded(FString& OutError);

	/** LoadFile + StartLoaded. */
	bool LoadAndPlay(const FString& FilePath, const FPlaybackOptions& InOptions, FString& OutError);

	/** Stops playback and releases any inputs the recording left held down. Safe to call when idle. */
	void Stop();

	bool IsPlaying() const
	{
		return bPlaying;
	}

	/** Dispatches the events due on the game thread and checks for device completion. */
	void Tick();

	const FString& GetFilePath() const
	{
		return FilePath;
	}

	double GetElapsedSeconds() const;

	int32 GetEventCount() const
	{
		return Events.Num();
	}

	/** Counts all events due at Tick. This count cannot confirm delivery by the device. */
	int32 GetDispatchedCount() const
	{
		return DispatchedCount;
	}

	const FInputReplayFileHeader& GetHeader() const
	{
		return Header;
	}

	/** Tick calls this delegate only for events that it dispatches on the game thread. */
	FOnInputReplayEvent OnEventDispatched;

#if WITH_DEV_AUTOMATION_TESTS
	/** Use a private device for synchronous tests. Do not register it with the application. */
	void AttachTestDevice(const TSharedRef<FGenericApplicationMessageHandler>& Handler);
	void PollTestDevice(EInputEventChannel Channel, double ScriptTime);
#endif

private:
	bool CanLoadOrStart(FString& OutError) const;
	void PreparePollWindow();

	/** Shared parse/sort/store for LoadFile and LoadFromContent. */
	bool LoadFromLines(const TArray<FString>& Lines, const FString& SourceLabel, const FPlaybackOptions& InOptions, FString& OutError);

	void DispatchEvent(const FInputReplayEvent& Event);

	/** Synthesize release events for everything currently tracked as held. */
	void ReleaseHeldInputs();

	void ResolveUserAndDevice(FPlatformUserId& InOutUser, FInputDeviceId& InOutDevice) const;

	/** Active top-level window's native window, for payloads recorded against a window. */
	TSharedPtr<FGenericWindow> ResolveTargetWindow() const;

	void MoveCursorTo(const FVector2D& Position) const;

	/** Whether Event is fed through PollDevice rather than dispatched from Tick, under the current options. */
	bool IsDevicePollEvent(const FInputReplayEvent& Event) const;

	/** True if a keyboard or mouse event needs a live cursor change. */
	bool RequiresGameThreadForKeyboardMouse(const FInputReplayEvent& Event) const;

	/** Hands the device-polled events to PollDevice, creating and registering it with the application on first use. */
	bool StartDevicePlayback(FString& OutError);

	TArray<FInputReplayEvent> Events;

	FInputReplayFileHeader Header;

	FPlaybackOptions Options;

	FString FilePath;

	uint64 StartCycles = 0;

	int32 NextEventIndex = 0;

	int32 DispatchedCount = 0;

	bool bPlaying = false;

	/** True while Tick is inside the dispatch loop; mutations must defer (see Stop). */
	bool bDispatching = false;

	/** Set when Stop was requested from inside a dispatched event; honored at the next Tick. */
	bool bStopRequested = false;

	// Held-input tracking (post-remap ids) so Stop() releases what playback pressed.
	TMap<int32, uint32> HeldKeys;
	TSet<int32> HeldMouseButtons;
	TSet<TTuple<FName, int32, int32>> HeldControllerButtons;
	TMap<int32, TTuple<FVector2D, int32, int32>> HeldTouches;

	/** Virtual input device for device-poll replay. The application keeps it for the process lifetime. */
	TSharedPtr<FInputReplayPollDevice> PollDevice;

	/** Application PollDevice is registered with, so a replaced application gets a fresh device. */
	TWeakPtr<GenericApplication> PollDeviceApplication;

	/** True when one keyboard or mouse event requires game-thread access for the full sequence. */
	bool bUseGameThreadForKeyboardMouse = false;

	/** Keep native windows alive until the last callback returns. Release them on the game thread. */
	TArray<TSharedPtr<FGenericWindow>> PollWindows;
	bool bNeedsPollWindow = false;
};
