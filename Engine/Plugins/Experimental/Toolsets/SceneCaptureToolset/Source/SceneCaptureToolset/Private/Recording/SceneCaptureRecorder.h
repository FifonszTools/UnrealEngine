// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Delegates/IDelegateInstance.h"
#include "MediaToolsetVideo/MediaRequest.h"
#include "Misc/Optional.h"
#include "Recording/RecordingFrameSource.h"
#include "SceneCaptureRecordingTypes.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UToolCallAsyncResultSceneCaptureRecording;
class UWorld;
struct FDateTime;

namespace UE::RealtimeRecorder
{
	enum class ERecordingState : uint8;
}

namespace UE::SceneCaptureToolset::Recording
{
	class FViewportRecordingRequest;

	/** Viewport_<yyyyMMdd-HHmmss>_<RecordingId>.mp4; the GUID keeps editors recording into one project apart. */
	FString MakeRecordingFileName(const FDateTime& Time, const FGuid& RecordingId);

	/** What the recorder reaches outside itself for, so tests can stand in for each. */
	struct FRecorderHooks
	{
		/** Defaults to FPlatformTime::Seconds; times the status' ElapsedSeconds. */
		TFunction<double()> Now;
		/** Defaults to FPlatformMisc::GetDiskTotalAndFreeSpace; checked at Start. Unset means unknown, which never refuses. */
		TFunction<TOptional<uint64>(const FString& Directory)> FreeDiskBytes;
		/** Defaults to CreateViewportFrameSource. */
		TFunction<TUniquePtr<IRecordingFrameSource>(const FSceneCaptureRecordingOptions&, FIntPoint&, FString&)> CreateSource;
		/** Defaults to the ListWorlds entry for a GameViewport recording's World. */
		TFunction<TOptional<FSceneCaptureWorldInfo>(const UWorld*)> FindWorldInfo;
		/** Defaults to <ProjectSaved>/Recordings, made absolute. */
		FString RecordingsDirectory;
		/** Whether the recording indicator is shown. */
		bool bShowIndicator = true;
	};

	/**
	 * The toolset's viewport recordings, each a URealtimeRecorderSubsystem recording with its own encoder session, plus
	 * what only the toolset owns: its tool contract and file placement, the on-screen indicator and the user's Cancel,
	 * retention of old files, and the session's finished results. Game thread only.
	 */
	class FSceneCaptureRecorder
	{
	public:
		static FSceneCaptureRecorder& Get();

		/** StartupModule: initializes the module's FMediaRequestTracker. */
		void Initialize();
		/** ShutdownModule: shuts the tracker down, which finalizes active recordings or, past its timeout, discards them. */
		void Shutdown();

		/** Validates and starts. Returns false with OutError (a complete, agent-facing sentence) on failure. */
		bool Start(const FSceneCaptureRecordingOptions& Options, TOptional<double> RequestedDurationSeconds, FSceneCaptureRecordingStatus& OutStatus, FString& OutError);
		/** Completes Result now (stored outcome or error) or when the recording settles. */
		void Stop(const FGuid& RecordingId, UToolCallAsyncResultSceneCaptureRecording* Result);
		/** Start with RequestedDurationSeconds, then wait on Result. */
		void Record(const FSceneCaptureRecordingOptions& Options, float DurationSeconds, UToolCallAsyncResultSceneCaptureRecording* Result);
		TArray<FSceneCaptureRecordingStatus> List() const;

		/** The human's controls on one recording's indicator. No-ops for an id that is not active. */
		void StopFromUser(const FGuid& RecordingId);
		void CancelFromUser(const FGuid& RecordingId);

#if WITH_SCENECAPTURE_REALTIME_RECORDER
		/** The human's controls applied to every active recording. */
		void StopFromUser();
		void CancelFromUser();

		/** The status of the most recently started active recording; unset when idle. */
		TOptional<FSceneCaptureRecordingStatus> GetActiveStatus() const;
#endif

		/** The hooks the next Start will use. */
		FRecorderHooks GetHooks() const;

#if WITH_DEV_AUTOMATION_TESTS && WITH_SCENECAPTURE_REALTIME_RECORDER
		/** Unset restores the defaults. */
		void SetHooksForTesting(TOptional<FRecorderHooks> Hooks);
		/** Discards every active recording, waits for them and forgets stored results. */
		void ResetForTesting();
		/** Runs one tick of each active recording synchronously, so tests need not wait on FTSTicker. */
		void TickForTesting();
		/** Runs what FCoreDelegates::OnEnginePreExit runs, without broadcasting the engine-wide delegate. */
		void HandleEnginePreExitForTesting();
		/** Whether the recorder's entry is in GEditor's ShouldDisableCPUThrottlingDelegates. False outside the editor. */
		bool IsCPUThrottlingOptOutRegisteredForTesting() const;
		/** The most recently started active recording's Realtime Recorder state, or unset when idle. */
		TOptional<UE::RealtimeRecorder::ERecordingState> GetActiveRecorderStateForTesting() const;
		/** The active recordings' frame sources, for counters. */
		TArray<const IRecordingFrameSource*> GetActiveSourcesForTesting() const;
#endif

	private:
		FSceneCaptureRecorder();

#if WITH_SCENECAPTURE_REALTIME_RECORDER
		friend class FViewportRecordingRequest;

		/** A recording that has settled, kept for the rest of the session. */
		struct FFinishedRecording
		{
			/** Result's world pointer is cleared; WorldObject supplies it on read for Game worlds and never for PIE ones. */
			FSceneCaptureRecordingStatus Status;
			TWeakObjectPtr<UWorld> WorldObject;
		};

		/** Finalizes the active recordings while rendering is still alive, so module shutdown has nothing left to do. */
		void HandleEnginePreExit();

		/** Called by an active request once, as it settles. */
		void OnRecordingSettled(const FViewportRecordingRequest& Request, FFinishedRecording&& Finished);

		TSharedPtr<FViewportRecordingRequest> FindActive(const FGuid& RecordingId) const;

		/**
		 * A backgrounded editor with "Use less CPU when in background" throttles to a few frames a second and forces
		 * every editor viewport non-realtime, so recordings opt out for as long as any is capturing or finalizing.
		 * Both are no-ops outside the editor, and removing is a no-op when nothing was added.
		 */
		void AddCPUThrottlingOptOut();
		void RemoveCPUThrottlingOptOut();

		/** Completes Result from a stored outcome. */
		static void CompleteFromFinished(const FFinishedRecording& Finished, UToolCallAsyncResultSceneCaptureRecording* Result);
		static FSceneCaptureRecordingStatus ResolveStatus(const FFinishedRecording& Finished);

		/** In start order. */
		TArray<TSharedPtr<FViewportRecordingRequest>> ActiveRequests;
		TArray<FFinishedRecording> FinishedRecordings;
		FDelegateHandle EnginePreExitHandle;
		/** Identifies the recorder's entry in GEditor's ShouldDisableCPUThrottlingDelegates while it is registered. */
		FDelegateHandle CPUThrottlingOptOutHandle;
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER

		UE::MediaToolsetVideo::FMediaRequestTracker Tracker;
		TOptional<FRecorderHooks> HooksOverride;
	};
}
