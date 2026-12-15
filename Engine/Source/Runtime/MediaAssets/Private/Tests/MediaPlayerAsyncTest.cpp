// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "AsyncFunctionResult/AsyncFunctionResultVoid.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "Containers/UnrealString.h"
#include "FileMediaSource.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "IMediaCache.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaModule.h"
#include "IMediaPlayer.h"
#include "IMediaPlayerFactory.h"
#include "IMediaPlayerLifecycleManager.h"
#include "IMediaTracks.h"
#include "IMediaView.h"
#include "Math/RangeSet.h"
#include "MediaErrorInfo.h"
#include "MediaPlayer.h"
#include "MediaPlayerFacade.h"
#include "MediaSamples.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "StreamMediaSource.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Tests/AutomationCommon.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"


namespace UE::MediaAssets::Tests::Async
{
	/** No real player plugin accepts this scheme, so only the fake factory can open it. */
	const FString FakeUrl(TEXT("asynctest://clip"));

	/** Name of the fake player and its factory. */
	const FName FakePlayerName(TEXT("AsyncTestPlayer"));

	/** What the fake player reports after accepting an open. */
	enum class EFakeOpenOutcome : uint8
	{
		/** Ready, with a MediaOpened event. */
		Opened,

		/** Pushes its errors, then sends MediaOpenFailed. */
		Failed,

		/** Neither ready nor failed, so the open never completes. */
		Nothing,

		/** Ready, without a MediaOpened event, like players that report readiness only through their state. */
		OpenedWithoutEvent,
	};

	/** How the fake player answers; shared so a test step can change it while the player is open. */
	struct FFakePlayerBehavior
	{
		/** Whether the player accepts the URL; when false it pushes its errors and refuses the open. */
		bool bAcceptOpen = true;

		/** What the player reports after accepting an open. */
		EFakeOpenOutcome OpenOutcome = EFakeOpenOutcome::Opened;

		/** Errors the player reports, one per line, when it refuses or fails an open. */
		FString Error;

		/** Whether the player reports that it can seek. */
		bool bCanSeek = true;

		/** Whether the player accepts a seek. */
		bool bAcceptSeek = true;

		/** Read by the facade when a player opens, so change it only while no fake player is open. */
		bool bUseSampleTimestamps = false;

		/** Puts every open fake player in the Error state, as a decoding failure would. */
		bool bInErrorState = false;

		/** False for a player that sends no MediaClosed when it is closed, as some capture-card players do. */
		bool bSendsClosedEvent = true;

		/** Whether closing a player whose open has not completed sends MediaOpenFailed for that open. */
		bool bFailsPendingOpenOnClose = false;

		/** Number of opens the fake players were asked for. */
		int32 NumOpens = 0;
	};

	/**
	 * A player that opens and seeks according to FFakePlayerBehavior. It presents no samples, so a seek on it never lands,
	 * and like some real players it reports SeekCompleted as soon as it accepts a seek.
	 */
	class FFakePlayer
		: public IMediaPlayer
		, public IMediaCache
		, public IMediaControls
		, public IMediaTracks
		, public IMediaView
	{
	public:
		/**
		 * @param InPluginGuid GUID of the fake factory, reported as the player plugin's.
		 * @param InEventSink Receives the player's media events and errors.
		 * @param InBehavior How the player answers.
		 */
		FFakePlayer(const FGuid& InPluginGuid, IMediaEventSink& InEventSink, const TSharedRef<FFakePlayerBehavior>& InBehavior)
			: PluginGuid(InPluginGuid)
			, EventSink(InEventSink)
			, Behavior(InBehavior)
		{
		}

		// IMediaPlayer

		using IMediaPlayer::Open;

		virtual void Close() override
		{
			if (Behavior->bFailsPendingOpenOnClose && !Url.IsEmpty() && OpenOutcome == EFakeOpenOutcome::Nothing)
			{
				EventSink.ReceiveMediaEvent(EMediaEvent::MediaOpenFailed);
			}
			Url.Empty();
			OpenOutcome = EFakeOpenOutcome::Nothing;
			if (Behavior->bSendsClosedEvent)
			{
				EventSink.ReceiveMediaEvent(EMediaEvent::MediaClosed);
			}
		}

		virtual IMediaCache& GetCache() override
		{
			return *this;
		}

		virtual IMediaControls& GetControls() override
		{
			return *this;
		}

		virtual FString GetInfo() const override
		{
			return FString();
		}

		virtual FGuid GetPlayerPluginGUID() const override
		{
			return PluginGuid;
		}

		virtual IMediaSamples& GetSamples() override
		{
			return Samples;
		}

		virtual FString GetStats() const override
		{
			return FString();
		}

		virtual IMediaTracks& GetTracks() override
		{
			return *this;
		}

		virtual FString GetUrl() const override
		{
			return Url;
		}

		virtual IMediaView& GetView() override
		{
			return *this;
		}

		virtual bool GetPlayerFeatureFlag(EFeatureFlag Flag) const override
		{
			return Flag == EFeatureFlag::UsePlaybackTimingV2 && Behavior->bUseSampleTimestamps;
		}

		virtual bool Open(const FString& InUrl, const IMediaOptions* Options) override
		{
			++Behavior->NumOpens;
			if (!Behavior->bAcceptOpen)
			{
				ReportErrors(EMediaErrorCode::UnsupportedMedia);
				return false;
			}
			Url = InUrl;
			OpenOutcome = Behavior->OpenOutcome;
			if (OpenOutcome == EFakeOpenOutcome::Failed)
			{
				ReportErrors(EMediaErrorCode::CorruptMedia);
			}
			if (OpenOutcome == EFakeOpenOutcome::Opened || OpenOutcome == EFakeOpenOutcome::Failed)
			{
				EventSink.ReceiveMediaEvent(OpenOutcome == EFakeOpenOutcome::Failed ? EMediaEvent::MediaOpenFailed : EMediaEvent::MediaOpened);
			}
			return true;
		}

		virtual bool Open(const TSharedRef<FArchive, ESPMode::ThreadSafe>& Archive, const FString& OriginalUrl, const IMediaOptions* Options) override
		{
			return false;
		}

		/** Pushes each line of FFakePlayerBehavior::Error as an error with InCode. */
		void ReportErrors(EMediaErrorCode InCode)
		{
			TArray<FString> Messages;
			Behavior->Error.ParseIntoArrayLines(Messages);
			for (const FString& Message : Messages)
			{
				EventSink.ReceiveMediaError(FMediaErrorInfo(InCode, Message));
			}
		}

		// IMediaControls

		virtual bool CanControl(EMediaControl Control) const override
		{
			return Control == EMediaControl::Seek && Behavior->bCanSeek;
		}

		virtual FTimespan GetDuration() const override
		{
			return FTimespan::FromSeconds(10.0);
		}

		virtual float GetRate() const override
		{
			return 0.0f;
		}

		virtual EMediaState GetState() const override
		{
			if (Url.IsEmpty())
			{
				return EMediaState::Closed;
			}
			if (Behavior->bInErrorState)
			{
				return EMediaState::Error;
			}
			switch (OpenOutcome)
			{
			case EFakeOpenOutcome::Failed:
				return EMediaState::Error;
			case EFakeOpenOutcome::Nothing:
				return EMediaState::Preparing;
			default:
				return EMediaState::Paused;
			}
		}

		virtual EMediaStatus GetStatus() const override
		{
			return EMediaStatus::None;
		}

		virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning Thinning) const override
		{
			return TRangeSet<float>();
		}

		virtual FTimespan GetTime() const override
		{
			return FTimespan::Zero();
		}

		virtual bool IsLooping() const override
		{
			return false;
		}

		virtual bool Seek(const FTimespan& Time) override
		{
			if (!Behavior->bAcceptSeek)
			{
				return false;
			}
			EventSink.ReceiveMediaEvent(EMediaEvent::SeekCompleted);
			return true;
		}

		virtual bool SetLooping(bool Looping) override
		{
			return false;
		}

		virtual bool SetRate(float Rate) override
		{
			return false;
		}

		// IMediaTracks

		virtual bool GetAudioTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaAudioTrackFormat& OutFormat) const override
		{
			return false;
		}

		virtual int32 GetNumTracks(EMediaTrackType TrackType) const override
		{
			return 0;
		}

		virtual int32 GetNumTrackFormats(EMediaTrackType TrackType, int32 TrackIndex) const override
		{
			return 0;
		}

		virtual int32 GetSelectedTrack(EMediaTrackType TrackType) const override
		{
			return INDEX_NONE;
		}

		virtual FText GetTrackDisplayName(EMediaTrackType TrackType, int32 TrackIndex) const override
		{
			return FText::GetEmpty();
		}

		virtual int32 GetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex) const override
		{
			return INDEX_NONE;
		}

		virtual FString GetTrackLanguage(EMediaTrackType TrackType, int32 TrackIndex) const override
		{
			return FString();
		}

		virtual FString GetTrackName(EMediaTrackType TrackType, int32 TrackIndex) const override
		{
			return FString();
		}

		virtual bool GetVideoTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaVideoTrackFormat& OutFormat) const override
		{
			return false;
		}

		virtual bool SelectTrack(EMediaTrackType TrackType, int32 TrackIndex) override
		{
			return false;
		}

		virtual bool SetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex, int32 FormatIndex) override
		{
			return false;
		}

	private:
		/** GUID of the fake factory. */
		FGuid PluginGuid;

		/** Receives the player's media events and errors. */
		IMediaEventSink& EventSink;

		/** How the player answers. */
		TSharedRef<FFakePlayerBehavior> Behavior;

		/** Stays empty: the player presents no samples. */
		FMediaSamples Samples;

		/** URL of the open media; empty when closed. */
		FString Url;

		/** What the player reported for the current open. */
		EFakeOpenOutcome OpenOutcome = EFakeOpenOutcome::Nothing;
	};

	/** Creates FFakePlayer for FakeUrl and refuses everything else. */
	class FFakePlayerFactory : public IMediaPlayerFactory
	{
	public:
		/** @param InBehavior How the players the factory creates answer. */
		explicit FFakePlayerFactory(const TSharedRef<FFakePlayerBehavior>& InBehavior)
			: Guid(FGuid::NewGuid())
			, Behavior(InBehavior)
		{
			Platforms.Add(FString(FPlatformProperties::IniPlatformName()));
		}

		virtual bool CanPlayUrl(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url == FakeUrl;
		}

		virtual int32 GetPlayabilityConfidenceScore(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url == FakeUrl ? 100 : 0;
		}

		virtual TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> CreatePlayer(IMediaEventSink& EventSink) override
		{
			return MakeShared<FFakePlayer, ESPMode::ThreadSafe>(Guid, EventSink, Behavior);
		}

		virtual FText GetDisplayName() const override
		{
			return FText::FromName(FakePlayerName);
		}

		virtual FName GetPlayerName() const override
		{
			return FakePlayerName;
		}

		virtual FGuid GetPlayerPluginGUID() const override
		{
			return Guid;
		}

		virtual const TArray<FString>& GetSupportedPlatforms() const override
		{
			return Platforms;
		}

		virtual bool SupportsFeature(EMediaFeature Feature) const override
		{
			return false;
		}

	private:
		/** GUID of the factory, given to the players it creates. */
		FGuid Guid;

		/** How the players the factory creates answer. */
		TSharedRef<FFakePlayerBehavior> Behavior;

		/** The platform the test runs on. */
		TArray<FString> Platforms;
	};

	/** Holds the next open, as an application that limits player resources does, and lets the others through. */
	class FHoldingLifecycleDelegate : public IMediaPlayerLifecycleManagerDelegate
	{
	public:
		virtual bool OnMediaPlayerOpen(IControlRef Control, IOpenRequestRef OpenRequest) override
		{
			if (!bHoldNextOpen)
			{
				return false;
			}
			bHoldNextOpen = false;
			HeldControl = Control;
			HeldRequest = OpenRequest;
			return true;
		}

		virtual void OnMediaPlayerCreated(IControlRef Control) override
		{
		}

		virtual void OnMediaPlayerCreateFailed(IControlRef Control) override
		{
			++NumCreateFailed;
		}

		virtual void OnMediaPlayerClosed(IControlRef Control) override
		{
		}

		virtual void OnMediaPlayerDestroyed(IControlRef Control) override
		{
		}

		virtual void OnMediaPlayerResourcesReleased(IControlRef Control, uint32 ResourceFlags) override
		{
		}

		/** Whether to hold the next open; cleared once an open is held. */
		bool bHoldNextOpen = false;

		/** The control of the held open. Releasing it without submitting the open denies the open. */
		IControlRef HeldControl;

		/** The request of the held open, to let it through with HeldControl. */
		IOpenRequestRef HeldRequest;

		/** Number of times the delegate was told a player could not be created. */
		int32 NumCreateFailed = 0;
	};

	/** Runs InCall in a script frame, as a Python or MCP call does, and returns the errors it raised. */
	FString CaptureRaisedErrors(TFunction<void()>&& InCall)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(InCall));
		return Capture.GetCapturedMessage();
	}

	/** State shared by the latent steps of one test run. */
	struct FTestState
	{
		/** How the fake players answer. */
		TSharedRef<FFakePlayerBehavior> Behavior = MakeShared<FFakePlayerBehavior>();

		/** The fake factory, registered with the media module for the test. */
		TUniquePtr<FFakePlayerFactory> Factory;

		/** The player most steps use. */
		TStrongObjectPtr<UMediaPlayer> MediaPlayer;

		/** A seek that a later seek replaces before it lands. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> SupersededResult;

		/** The seek that replaces SupersededResult. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> LaterSeekResult;

		/** A call still pending when its media is closed. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> ClosedResult;

		/** An open that succeeds. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> OpenedResult;

		/** An open that the player fails. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> FailedResult;

		/** An open that succeeds without a MediaOpened event. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> OpenedWithoutEventResult;

		/** A second player, for calls kept apart from MediaPlayer's. */
		TStrongObjectPtr<UMediaPlayer> SecondPlayer;

		/** A seek kept pending until a player error fails it. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> PendingSeekResult;

		/** An open that RetriedOpenResult replaces while its failure is still queued. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> FailedOpenResult;

		/** The open that replaces FailedOpenResult. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> RetriedOpenResult;

		/** Holds an open, as an application that limits player resources does. */
		TUniquePtr<FHoldingLifecycleDelegate> LifecycleDelegate;

		/** The media module's lifecycle delegate before LifecycleDelegate replaced it, restored afterwards. */
		IMediaPlayerLifecycleManagerDelegate* PreviousLifecycleDelegate = nullptr;

		/** An open that LifecycleDelegate holds until PassedOpenResult replaces it. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> HeldOpenResult;

		/** The open that replaces HeldOpenResult. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> PassedOpenResult;

		/** An open closed, or replaced by ReplacingOpenResult, before it completes. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> ReplacedOpenResult;

		/** The open that replaces ReplacedOpenResult. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> ReplacingOpenResult;

		/** The control of an open LifecycleDelegate held before the open that replaced it. */
		IMediaPlayerLifecycleManagerDelegate::IControlRef EarlierHeldControl;

		/** The request of the open EarlierHeldControl holds. */
		IMediaPlayerLifecycleManagerDelegate::IOpenRequestRef EarlierHeldRequest;

		/** A player that opens while a failure of the closed MediaPlayer is still queued, and fails its own open. */
		TStrongObjectPtr<UMediaPlayer> ThirdPlayer;

		/** A player whose fake player sends no MediaClosed when it is closed. */
		TStrongObjectPtr<UMediaPlayer> SilentClosePlayer;

		/** An open still pending when SilentClosePlayer is closed. */
		TStrongObjectPtr<UAsyncFunctionResultVoid> SilentCloseResult;

		/** A source with FakeUrl. */
		TStrongObjectPtr<UStreamMediaSource> Source;

		/** Until when a step waits for a result to complete. */
		double Deadline = 0.0;

		/** Until when a step keeps checking that a result stays pending. */
		double MinWaitEnd = 0.0;
	};

	/** Play on open asks the fake player for rate 1, which it refuses with a logged warning: InTest ignores those warnings. */
	void IgnoreRefusedRateWarnings(FAutomationTestBase& InTest)
	{
		InTest.AddExpectedMessagePlain(TEXT("Playback rate change failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	}

	/** Delivers the facade's queued events now, before the core ticker runs the pending calls again. */
	void TickFacade(UMediaPlayer& InPlayer)
	{
		InPlayer.GetPlayerFacade()->TickInput(FTimespan::Zero(), FTimespan::Zero());
		InPlayer.GetPlayerFacade()->TickFetch(FTimespan::Zero(), FTimespan::Zero());
	}

	/** @return Whether InResult is still pending and InDeadline has not passed. */
	bool IsWaiting(const TStrongObjectPtr<UAsyncFunctionResultVoid>& InResult, double InDeadline)
	{
		return InResult.IsValid() && !InResult->bIsComplete && FPlatformTime::Seconds() < InDeadline;
	}

	/** How long a step waits for a result to complete. */
	constexpr double MaxWaitSeconds = 5.0;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerSeekAsyncTest, "System.Media.Assets.MediaPlayer.SeekAsync", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMediaPlayerSeekAsyncTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::Async;

	IMediaModule* MediaModule = FModuleManager::LoadModulePtr<IMediaModule>("Media");
	if (!MediaModule)
	{
		AddError(TEXT("The Media module is not loaded."));
		return false;
	}

	const TSharedRef<FTestState> State = MakeShared<FTestState>();
	State->Factory = MakeUnique<FFakePlayerFactory>(State->Behavior);
	MediaModule->RegisterPlayerFactory(*State->Factory);
	IgnoreRefusedRateWarnings(*this);
	State->MediaPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
	UMediaPlayer* MediaPlayer = State->MediaPlayer.Get();

	// A raise is also logged, so each is declared to keep the run free of unexpected errors.
	AddExpectedErrorPlain(TEXT("has no media open"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("does not report when a seek lands"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("does not support seeking"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("AsyncTestPlayer refused the seek"), EAutomationExpectedErrorFlags::Contains, 1);

	UAsyncFunctionResultVoid* Result = nullptr;
	FString RaisedErrors = CaptureRaisedErrors([MediaPlayer, &Result]() { Result = MediaPlayer->SeekAsync(FTimespan::FromSeconds(1.0)); });
	TestTrue(TEXT("Without open media, SeekAsync raises"), RaisedErrors.Contains(TEXT("has no media open")));
	TestTrue(TEXT("Without open media, SeekAsync returns null"), Result == nullptr);

	UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
	Source->StreamUrl = FakeUrl;
	State->Source.Reset(Source);
	if (!MediaPlayer->OpenSource(Source) || MediaPlayer->GetPlayerName() != FakePlayerName)
	{
		AddError(TEXT("The fake player did not open the fake URL."));
		MediaPlayer->CleanUpBeforeDestroy();
		MediaModule->UnregisterPlayerFactory(*State->Factory);
		return false;
	}

	// Without sample timestamps, only the player's SeekCompleted event could tell, and it may come before the seek lands
	RaisedErrors = CaptureRaisedErrors([MediaPlayer, &Result]() { Result = MediaPlayer->SeekAsync(FTimespan::FromSeconds(1.0)); });
	TestTrue(TEXT("A player without sample timestamps raises"), RaisedErrors.Contains(TEXT("does not report when a seek lands")));
	TestTrue(TEXT("A player without sample timestamps returns null"), Result == nullptr);

	State->Behavior->bUseSampleTimestamps = true;
	MediaPlayer->OpenSource(Source);

	State->Behavior->bCanSeek = false;
	RaisedErrors = CaptureRaisedErrors([MediaPlayer, &Result]() { Result = MediaPlayer->SeekAsync(FTimespan::FromSeconds(1.0)); });
	TestTrue(TEXT("Media that cannot seek raises"), RaisedErrors.Contains(TEXT("does not support seeking")));
	TestTrue(TEXT("Media that cannot seek returns null"), Result == nullptr);

	State->Behavior->bCanSeek = true;
	State->Behavior->bAcceptSeek = false;
	RaisedErrors = CaptureRaisedErrors([MediaPlayer, &Result]() { Result = MediaPlayer->SeekAsync(FTimespan::FromSeconds(1.0)); });
	TestTrue(TEXT("A refused seek raises"), RaisedErrors.Contains(TEXT("AsyncTestPlayer refused the seek")));
	TestTrue(TEXT("A refused seek returns null"), Result == nullptr);

	State->Behavior->bAcceptSeek = true;
	RaisedErrors = CaptureRaisedErrors([MediaPlayer, &Result]() { Result = MediaPlayer->SeekAsync(FTimespan::FromSeconds(2.0)); });
	TestTrue(TEXT("An accepted seek raises nothing"), RaisedErrors.IsEmpty());
	if (Result == nullptr)
	{
		AddError(TEXT("An accepted seek returned no result."));
	}
	State->SupersededResult.Reset(Result);
	State->MinWaitEnd = FPlatformTime::Seconds() + 0.5;

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (FPlatformTime::Seconds() < State->MinWaitEnd)
			{
				return false;
			}
			// The player reported SeekCompleted right away, but presented no sample from the new position
			TestTrue(TEXT("A SeekCompleted event without a presented sample does not land the seek"),
				State->SupersededResult.IsValid() && !State->SupersededResult->bIsComplete);

			UMediaPlayer* Player = State->MediaPlayer.Get();
			UAsyncFunctionResultVoid* Later = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, &Later]() { Later = Player->SeekAsync(FTimespan::FromSeconds(3.0)); });
			TestTrue(TEXT("A second SeekAsync while the first is pending raises nothing"), Raised.IsEmpty());
			State->LaterSeekResult.Reset(Later);
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (IsWaiting(State->SupersededResult, State->Deadline))
			{
				return false;
			}
			TestTrue(TEXT("A second SeekAsync ends the unfinished first one"),
				State->SupersededResult.IsValid() && State->SupersededResult->bIsComplete && State->SupersededResult->Error.Contains(TEXT("later seek was issued")));
			TestTrue(TEXT("The second SeekAsync is pending"), State->LaterSeekResult.IsValid() && !State->LaterSeekResult->bIsComplete);

			UMediaPlayer* Player = State->MediaPlayer.Get();
			TestTrue(TEXT("A plain seek is accepted"), Player->Seek(FTimespan::FromSeconds(4.0)));
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (IsWaiting(State->LaterSeekResult, State->Deadline))
			{
				return false;
			}
			TestTrue(TEXT("A plain seek ends the unfinished SeekAsync"),
				State->LaterSeekResult.IsValid() && State->LaterSeekResult->bIsComplete && State->LaterSeekResult->Error.Contains(TEXT("later seek was issued")));

			// Fail path: the media closes while a seek is pending
			UMediaPlayer* Player = State->MediaPlayer.Get();
			UAsyncFunctionResultVoid* Pending = nullptr;
			const FString RaisedByPending = CaptureRaisedErrors([Player, &Pending]() { Pending = Player->SeekAsync(FTimespan::FromSeconds(5.5)); });
			TestTrue(TEXT("A seek before the close raises nothing"), RaisedByPending.IsEmpty());
			State->ClosedResult.Reset(Pending);

			Player->Close();
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, MediaModule]() -> bool
		{
			const UAsyncFunctionResultVoid* Closed = State->ClosedResult.Get();
			if (Closed != nullptr && !Closed->bIsComplete && FPlatformTime::Seconds() < State->Deadline)
			{
				return false;
			}
			if (Closed == nullptr)
			{
				AddError(TEXT("The pending seek returned no result."));
			}
			else
			{
				TestTrue(TEXT("Closing the media completes the pending seek"), Closed->bIsComplete);
				TestTrue(TEXT("Closing the media fails the pending seek"), Closed->Error.Contains(TEXT("closed or replaced")));
			}

			// The facade keeps the fake player until garbage collection and finds its name through the factory, so retire it before the factory goes.
			if (UMediaPlayer* Player = State->MediaPlayer.Get())
			{
				Player->CleanUpBeforeDestroy();
				Player->MarkAsGarbage();
			}
			State->MediaPlayer.Reset();
			MediaModule->UnregisterPlayerFactory(*State->Factory);
			return true;
		}));

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerOpenSourceAsyncTest, "System.Media.Assets.MediaPlayer.OpenSourceAsync", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMediaPlayerOpenSourceAsyncTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::Async;

	IMediaModule* MediaModule = FModuleManager::LoadModulePtr<IMediaModule>("Media");
	if (!MediaModule)
	{
		AddError(TEXT("The Media module is not loaded."));
		return false;
	}

	const TSharedRef<FTestState> State = MakeShared<FTestState>();
	State->Factory = MakeUnique<FFakePlayerFactory>(State->Behavior);
	MediaModule->RegisterPlayerFactory(*State->Factory);
	IgnoreRefusedRateWarnings(*this);
	State->MediaPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
	UMediaPlayer* MediaPlayer = State->MediaPlayer.Get();
	UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
	Source->StreamUrl = FakeUrl;
	State->Source.Reset(Source);

	// A raise is also logged, so each is declared to keep the run free of unexpected errors.
	AddExpectedErrorPlain(TEXT("No media source was given"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("There is no media player named NoSuchTestPlayer"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("Could not find desired player NoSuchTestPlayer"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("AsyncTestPlayer: fake open refused"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("Failed to validate media source"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("does not exist"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("OpenSource called with null MediaSource"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("Player open rejected (Reason=PlayerOpenFailed, Factory=AsyncTestPlayer"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, 1);

	UAsyncFunctionResultVoid* Result = nullptr;
	FString RaisedErrors = CaptureRaisedErrors([MediaPlayer, &Result]() { Result = MediaPlayer->OpenSourceAsync(nullptr); });
	TestTrue(TEXT("Without a source, OpenSourceAsync raises"), RaisedErrors.Contains(TEXT("No media source was given")));
	TestTrue(TEXT("Without a source, OpenSourceAsync returns null"), Result == nullptr);
	TestFalse(TEXT("Without a source, HasError still reports only the player state"), MediaPlayer->HasError());
	TArray<FMediaErrorInfo> Errors = MediaPlayer->GetMediaErrors();
	TestTrue(TEXT("Without a source, GetMediaErrors reports invalid settings"), Errors.Num() == 1 && Errors[0].Code == EMediaErrorCode::InvalidSettings);

	MediaPlayer->SetDesiredPlayerName(FName(TEXT("NoSuchTestPlayer")));
	RaisedErrors = CaptureRaisedErrors([MediaPlayer, Source, &Result]() { Result = MediaPlayer->OpenSourceAsync(Source); });
	TestTrue(TEXT("An unknown player name raises"), RaisedErrors.Contains(TEXT("There is no media player named NoSuchTestPlayer")));
	TestTrue(TEXT("An unknown player name returns null"), Result == nullptr);
	TestTrue(TEXT("An unknown player name is a failed open"), MediaPlayer->GetPlayerFacade()->HasOpenFailed());
	Errors = MediaPlayer->GetMediaErrors();
	TestTrue(TEXT("An unknown player name is a NoPlayer error for the source URL"),
		Errors.Num() == 1 && Errors[0].Code == EMediaErrorCode::NoPlayer && Errors[0].Url == FakeUrl && Errors[0].PlayerName.IsNone());
	TestFalse(TEXT("An unknown player name leaves HasError to the player state"), MediaPlayer->HasError());
	MediaPlayer->SetDesiredPlayerName(NAME_None);

	UFileMediaSource* MissingFile = NewObject<UFileMediaSource>(GetTransientPackage());
	MissingFile->SetFilePath(FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / TEXT("MediaPlayerAsyncTest_NoSuchFile.mp4")));
	RaisedErrors = CaptureRaisedErrors([MediaPlayer, MissingFile, &Result]() { Result = MediaPlayer->OpenSourceAsync(MissingFile); });
	TestTrue(TEXT("A source that is not valid raises with the reason it gives"), RaisedErrors.Contains(TEXT("does not exist")));
	TestTrue(TEXT("A source that is not valid returns null"), Result == nullptr);
	Errors = MediaPlayer->GetMediaErrors();
	TestTrue(TEXT("A missing file is a SourceNotFound error for the source URL"),
		Errors.Num() == 1 && Errors[0].Code == EMediaErrorCode::SourceNotFound && Errors[0].Url == MissingFile->GetUrl());

	State->Behavior->bAcceptOpen = false;
	State->Behavior->Error = TEXT("fake open refused");
	RaisedErrors = CaptureRaisedErrors([MediaPlayer, Source, &Result]() { Result = MediaPlayer->OpenSourceAsync(Source); });
	TestTrue(TEXT("A player that refuses the URL raises with its reason"), RaisedErrors.Contains(TEXT("AsyncTestPlayer: fake open refused")));
	TestTrue(TEXT("A refused open returns null"), Result == nullptr);
	TestTrue(TEXT("A refused open is a failed open"), MediaPlayer->GetPlayerFacade()->HasOpenFailed());
	TestFalse(TEXT("A refused open leaves HasError to the player state"), MediaPlayer->HasError());
	Errors = MediaPlayer->GetMediaErrors();
	TestTrue(TEXT("The refusal is the error the player pushed, with its name and the URL"), Errors.Num() == 1
		&& Errors[0].Code == EMediaErrorCode::UnsupportedMedia && Errors[0].PlayerName == FName(TEXT("AsyncTestPlayer"))
		&& Errors[0].Url == FakeUrl && Errors[0].Message == TEXT("fake open refused"));

	MediaPlayer->Close();
	TestFalse(TEXT("Close clears the failed open"), MediaPlayer->GetPlayerFacade()->HasOpenFailed());
	TestTrue(TEXT("Close clears the errors"), MediaPlayer->GetMediaErrors().IsEmpty());

	// Success path: the player reports the media opened
	State->Behavior->bAcceptOpen = true;
	State->Behavior->Error.Empty();
	State->Behavior->OpenOutcome = EFakeOpenOutcome::Opened;
	RaisedErrors = CaptureRaisedErrors([MediaPlayer, Source, &Result]() { Result = MediaPlayer->OpenSourceAsync(Source); });
	TestTrue(TEXT("An accepted open raises nothing"), RaisedErrors.IsEmpty());
	if (Result != nullptr)
	{
		TestFalse(TEXT("The result is pending when OpenSourceAsync returns"), Result->bIsComplete);
	}
	State->OpenedResult.Reset(Result);
	State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			UStreamMediaSource* Source = State->Source.Get();
			if (IsWaiting(State->OpenedResult, State->Deadline))
			{
				return false;
			}
			UMediaPlayer* Player = State->MediaPlayer.Get();
			if (!State->OpenedResult.IsValid())
			{
				AddError(TEXT("An accepted open returned no result."));
			}
			else
			{
				TestTrue(TEXT("The open completes"), State->OpenedResult->bIsComplete);
				TestTrue(TEXT("The open completes without error"), State->OpenedResult->Error.IsEmpty());
				TestEqual(TEXT("The media is open"), Player->GetUrl(), FakeUrl);
			}

			// Fail path: the player reports later that it cannot open the media (through the options variant)
			State->Behavior->OpenOutcome = EFakeOpenOutcome::Failed;
			State->Behavior->Error = TEXT("fake decoder failure\nfake demuxer failure");
			UAsyncFunctionResultVoid* Failing = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, Source, &Failing]() { Failing = Player->OpenSourceWithOptionsAsync(Source, FMediaPlayerOptions()); });
			TestTrue(TEXT("An open that fails later raises nothing at first"), Raised.IsEmpty());
			State->FailedResult.Reset(Failing);
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			UStreamMediaSource* Source = State->Source.Get();
			if (IsWaiting(State->FailedResult, State->Deadline))
			{
				return false;
			}
			UMediaPlayer* Player = State->MediaPlayer.Get();
			if (!State->FailedResult.IsValid())
			{
				AddError(TEXT("An open that fails later returned no result."));
			}
			else
			{
				TestTrue(TEXT("The failed open completes"), State->FailedResult->bIsComplete);
				TestTrue(TEXT("The failed open carries the player's reason"), State->FailedResult->Error.Contains(TEXT("fake decoder failure")));
				TestTrue(TEXT("The failed open is a failed open"), Player->GetPlayerFacade()->HasOpenFailed());
				TestTrue(TEXT("The player that failed to open is in its error state"), Player->HasError());
				TArray<FString> Lines;
				State->FailedResult->Error.ParseIntoArrayLines(Lines);
				TestEqual(TEXT("The failed open gives a summary, then each pushed error on its own line"), Lines.Num(), 3);
				TestTrue(TEXT("The summary names the player and the URL"), Lines.Num() > 0 && Lines[0] == TEXT("AsyncTestPlayer could not open asynctest://clip."));
				TestTrue(TEXT("The failed open keeps the player's second error"), State->FailedResult->Error.Contains(TEXT("AsyncTestPlayer: fake demuxer failure")));
				const TArray<FMediaErrorInfo> Errors = Player->GetMediaErrors();
				TestTrue(TEXT("GetMediaErrors gives both errors with their code"), Errors.Num() == 2
					&& Errors[0].Code == EMediaErrorCode::CorruptMedia && Errors[1].Message == TEXT("fake demuxer failure"));
			}

			// An open that never completes, started in the frame after another open whose MediaOpened is still queued:
			// that event must not complete it
			State->Behavior->Error.Empty();
			State->Behavior->OpenOutcome = EFakeOpenOutcome::Opened;
			Player->OpenSource(Source);
			State->Behavior->OpenOutcome = EFakeOpenOutcome::Nothing;
			UAsyncFunctionResultVoid* Pending = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, Source, &Pending]() { Pending = Player->OpenSourceAsync(Source); });
			TestTrue(TEXT("An open that never completes raises nothing"), Raised.IsEmpty());
			State->ClosedResult.Reset(Pending);
			State->MinWaitEnd = FPlatformTime::Seconds() + 0.5;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (FPlatformTime::Seconds() < State->MinWaitEnd)
			{
				return false;
			}
			TestTrue(TEXT("A MediaOpened from the replaced open does not complete the new open"), State->ClosedResult.IsValid() && !State->ClosedResult->bIsComplete);

			// Fail path: the media is closed while it opens
			State->MediaPlayer->Close();
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (IsWaiting(State->ClosedResult, State->Deadline))
			{
				return false;
			}
			if (!State->ClosedResult.IsValid())
			{
				AddError(TEXT("The pending open returned no result."));
			}
			else
			{
				TestTrue(TEXT("Closing the media completes the pending open"), State->ClosedResult->bIsComplete);
				TestTrue(TEXT("Closing the media fails the pending open"), State->ClosedResult->Error.Contains(TEXT("closed or another was opened")));
			}

			// Success path: the player only reports through its state that the media is open
			State->Behavior->OpenOutcome = EFakeOpenOutcome::OpenedWithoutEvent;
			UMediaPlayer* Player = State->MediaPlayer.Get();
			UStreamMediaSource* Source = State->Source.Get();
			UAsyncFunctionResultVoid* WithoutEvent = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, Source, &WithoutEvent]() { WithoutEvent = Player->OpenSourceAsync(Source); });
			TestTrue(TEXT("An open the player reports only through its state raises nothing"), Raised.IsEmpty());
			State->OpenedWithoutEventResult.Reset(WithoutEvent);
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, MediaModule]() -> bool
		{
			if (IsWaiting(State->OpenedWithoutEventResult, State->Deadline))
			{
				return false;
			}
			if (!State->OpenedWithoutEventResult.IsValid())
			{
				AddError(TEXT("The open without an event returned no result."));
			}
			else
			{
				TestTrue(TEXT("An open the player reports only through its state completes"), State->OpenedWithoutEventResult->bIsComplete);
				TestTrue(TEXT("An open the player reports only through its state succeeds"), State->OpenedWithoutEventResult->Error.IsEmpty());
			}

			// The facade keeps the fake player until garbage collection and finds its name through the factory, so retire it before the factory goes.
			if (UMediaPlayer* Player = State->MediaPlayer.Get())
			{
				Player->CleanUpBeforeDestroy();
				Player->MarkAsGarbage();
			}
			State->MediaPlayer.Reset();
			MediaModule->UnregisterPlayerFactory(*State->Factory);
			return true;
		}));

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerAsyncStaleEventsTest, "System.Media.Assets.MediaPlayer.AsyncStaleEvents", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMediaPlayerAsyncStaleEventsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::Async;

	IMediaModule* MediaModule = FModuleManager::LoadModulePtr<IMediaModule>("Media");
	if (!MediaModule)
	{
		AddError(TEXT("The Media module is not loaded."));
		return false;
	}

	const TSharedRef<FTestState> State = MakeShared<FTestState>();
	State->Factory = MakeUnique<FFakePlayerFactory>(State->Behavior);
	MediaModule->RegisterPlayerFactory(*State->Factory);
	IgnoreRefusedRateWarnings(*this);
	State->MediaPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
	State->SecondPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
	UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
	Source->StreamUrl = FakeUrl;
	State->Source.Reset(Source);
	UMediaPlayer* MediaPlayer = State->MediaPlayer.Get();
	UMediaPlayer* SecondPlayer = State->SecondPlayer.Get();

	// A seek kept pending, to fail it with a player error below
	State->Behavior->bUseSampleTimestamps = true;
	MediaPlayer->OpenSource(Source);
	UAsyncFunctionResultVoid* PendingSeek = nullptr;
	FString RaisedErrors = CaptureRaisedErrors([MediaPlayer, &PendingSeek]() { PendingSeek = MediaPlayer->SeekAsync(FTimespan::FromSeconds(2.0)); });
	TestTrue(TEXT("A seek raises nothing"), RaisedErrors.IsEmpty());
	State->PendingSeekResult.Reset(PendingSeek);

	// A failure still queued from an open that a retry replaced is delivered, and clears the URL as it always did, which
	// interrupts the retry; it is not recorded as the retry's failure
	State->Behavior->OpenOutcome = EFakeOpenOutcome::Failed;
	State->Behavior->Error = TEXT("fake stale failure");
	UAsyncFunctionResultVoid* FailedOpen = nullptr;
	UAsyncFunctionResultVoid* RetriedOpen = nullptr;
	RaisedErrors = CaptureRaisedErrors([SecondPlayer, Source, &FailedOpen, &RetriedOpen, State]()
		{
			FailedOpen = SecondPlayer->OpenSourceAsync(Source);
			State->Behavior->OpenOutcome = EFakeOpenOutcome::Opened;
			State->Behavior->Error.Empty();
			RetriedOpen = SecondPlayer->OpenSourceAsync(Source);
		});
	TestTrue(TEXT("An open and its retry raise nothing"), RaisedErrors.IsEmpty());
	State->FailedOpenResult.Reset(FailedOpen);
	State->RetriedOpenResult.Reset(RetriedOpen);
	State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
	State->MinWaitEnd = FPlatformTime::Seconds() + 0.5;

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			const double Now = FPlatformTime::Seconds();
			if ((Now < State->MinWaitEnd || IsWaiting(State->RetriedOpenResult, State->Deadline)) && Now < State->Deadline)
			{
				return false;
			}
			TestTrue(TEXT("The seek is pending"), State->PendingSeekResult.IsValid() && !State->PendingSeekResult->bIsComplete);
			if (!State->FailedOpenResult.IsValid() || !State->RetriedOpenResult.IsValid())
			{
				AddError(TEXT("An open returned no result."));
			}
			else
			{
				TestTrue(TEXT("The replaced open fails as replaced"), State->FailedOpenResult->Error.Contains(TEXT("closed or another was opened")));
				TestTrue(TEXT("The retry ends"), State->RetriedOpenResult->bIsComplete);
				TestTrue(TEXT("The retry fails as interrupted"), State->RetriedOpenResult->Error.Contains(TEXT("interrupted")));
				TestFalse(TEXT("The earlier failure is not the retry's"), State->SecondPlayer->GetPlayerFacade()->HasOpenFailed());
				TestFalse(TEXT("The retried player has no error"), State->SecondPlayer->HasError());
			}

			// A pending seek fails when the player stops with an error
			State->Behavior->bInErrorState = true;
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, MediaModule]() -> bool
		{
			if (IsWaiting(State->PendingSeekResult, State->Deadline))
			{
				return false;
			}
			TestTrue(TEXT("A pending seek fails when the player stops with an error"),
				State->PendingSeekResult.IsValid() && State->PendingSeekResult->Error.Contains(TEXT("stopped with an error")));
			State->Behavior->bInErrorState = false;

			// A lifecycle delegate that denies a held open after the next open started interrupts the next open the same way
			State->LifecycleDelegate = MakeUnique<FHoldingLifecycleDelegate>();
			State->PreviousLifecycleDelegate = MediaModule->GetPlayerLifecycleManagerDelegate();
			MediaModule->SetPlayerLifecycleManagerDelegate(State->LifecycleDelegate.Get());
			UMediaPlayer* Player = State->MediaPlayer.Get();
			UStreamMediaSource* Source = State->Source.Get();
			UAsyncFunctionResultVoid* HeldOpen = nullptr;
			UAsyncFunctionResultVoid* PassedOpen = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, Source, &HeldOpen, &PassedOpen, State]()
				{
					State->LifecycleDelegate->bHoldNextOpen = true;
					HeldOpen = Player->OpenSourceAsync(Source);
					PassedOpen = Player->OpenSourceAsync(Source);
				});
			TestTrue(TEXT("A held open and the next open raise nothing"), Raised.IsEmpty());
			TestTrue(TEXT("The delegate holds the first open"), State->LifecycleDelegate->HeldControl.IsValid());
			State->LifecycleDelegate->HeldControl.Reset();
			State->HeldOpenResult.Reset(HeldOpen);
			State->PassedOpenResult.Reset(PassedOpen);
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			State->MinWaitEnd = FPlatformTime::Seconds() + 0.5;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, MediaModule]() -> bool
		{
			const double Now = FPlatformTime::Seconds();
			if ((Now < State->MinWaitEnd || IsWaiting(State->PassedOpenResult, State->Deadline)) && Now < State->Deadline)
			{
				return false;
			}
			if (!State->HeldOpenResult.IsValid() || !State->PassedOpenResult.IsValid())
			{
				AddError(TEXT("An open returned no result."));
			}
			else
			{
				TestTrue(TEXT("The held open fails as replaced"), State->HeldOpenResult->Error.Contains(TEXT("closed or another was opened")));
				TestTrue(TEXT("The next open ends"), State->PassedOpenResult->bIsComplete);
				TestTrue(TEXT("The next open fails as interrupted"), State->PassedOpenResult->Error.Contains(TEXT("interrupted")));
				TestFalse(TEXT("The denial is not the next open's failure"), State->MediaPlayer->GetPlayerFacade()->HasOpenFailed());
				TestFalse(TEXT("The player has no error after the held open is denied"), State->MediaPlayer->HasError());
			}
			MediaModule->SetPlayerLifecycleManagerDelegate(State->PreviousLifecycleDelegate);

			// A player that fails its unfinished open while it is closed: that failure is not recorded once the media is closed
			State->Behavior->OpenOutcome = EFakeOpenOutcome::Nothing;
			State->Behavior->bFailsPendingOpenOnClose = true;
			UMediaPlayer* Player = State->SecondPlayer.Get();
			UStreamMediaSource* Source = State->Source.Get();
			UAsyncFunctionResultVoid* ClosedOpen = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, Source, &ClosedOpen]() { ClosedOpen = Player->OpenSourceAsync(Source); });
			TestTrue(TEXT("An open that does not finish raises nothing"), Raised.IsEmpty());
			Player->Close();
			State->Behavior->bFailsPendingOpenOnClose = false;
			TickFacade(*Player);
			TestFalse(TEXT("A failure sent while closing is not recorded"), Player->GetPlayerFacade()->HasOpenFailed());
			TestTrue(TEXT("The closed media has no errors"), Player->GetMediaErrors().IsEmpty());
			State->ReplacedOpenResult.Reset(ClosedOpen);
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (IsWaiting(State->ReplacedOpenResult, State->Deadline))
			{
				return false;
			}
			TestTrue(TEXT("The open closed unfinished fails as closed"),
				State->ReplacedOpenResult.IsValid() && State->ReplacedOpenResult->Error.Contains(TEXT("closed or another was opened")));

			// An open that fails before the open it replaced ticks again: its reasons are not the replaced open's
			State->Behavior->OpenOutcome = EFakeOpenOutcome::Nothing;
			UMediaPlayer* Player = State->SecondPlayer.Get();
			UStreamMediaSource* Source = State->Source.Get();
			UAsyncFunctionResultVoid* ReplacedOpen = nullptr;
			UAsyncFunctionResultVoid* ReplacingOpen = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, Source, &ReplacedOpen, &ReplacingOpen, State]()
				{
					ReplacedOpen = Player->OpenSourceAsync(Source);
					State->Behavior->OpenOutcome = EFakeOpenOutcome::Failed;
					State->Behavior->Error = TEXT("fake replacing failure");
					ReplacingOpen = Player->OpenSourceAsync(Source);
				});
			TestTrue(TEXT("An unfinished open and the failing open that replaces it raise nothing"), Raised.IsEmpty());
			TickFacade(*Player);
			State->ReplacedOpenResult.Reset(ReplacedOpen);
			State->ReplacingOpenResult.Reset(ReplacingOpen);
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, MediaModule]() -> bool
		{
			if (IsWaiting(State->ReplacingOpenResult, State->Deadline) || IsWaiting(State->ReplacedOpenResult, State->Deadline))
			{
				return false;
			}
			if (!State->ReplacedOpenResult.IsValid() || !State->ReplacingOpenResult.IsValid())
			{
				AddError(TEXT("An open returned no result."));
			}
			else
			{
				TestTrue(TEXT("The replacing open fails with its own reason"), State->ReplacingOpenResult->Error.Contains(TEXT("fake replacing failure")));
				TestTrue(TEXT("The replaced open fails as replaced"), State->ReplacedOpenResult->Error.Contains(TEXT("closed or another was opened")));
				TestFalse(TEXT("The replaced open does not take the replacing open's reason"), State->ReplacedOpenResult->Error.Contains(TEXT("fake replacing failure")));
			}
			State->Behavior->Error.Empty();
			State->Behavior->OpenOutcome = EFakeOpenOutcome::Opened;

			for (TStrongObjectPtr<UMediaPlayer>* Player : { &State->MediaPlayer, &State->SecondPlayer })
			{
				if (UMediaPlayer* RawPlayer = Player->Get())
				{
					RawPlayer->CleanUpBeforeDestroy();
					RawPlayer->MarkAsGarbage();
				}
				Player->Reset();
			}
			MediaModule->UnregisterPlayerFactory(*State->Factory);
			return true;
		}));

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerAsyncCloseTest, "System.Media.Assets.MediaPlayer.AsyncClose", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMediaPlayerAsyncCloseTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::Async;

	IMediaModule* MediaModule = FModuleManager::LoadModulePtr<IMediaModule>("Media");
	if (!MediaModule)
	{
		AddError(TEXT("The Media module is not loaded."));
		return false;
	}

	const TSharedRef<FTestState> State = MakeShared<FTestState>();
	State->Factory = MakeUnique<FFakePlayerFactory>(State->Behavior);
	MediaModule->RegisterPlayerFactory(*State->Factory);
	IgnoreRefusedRateWarnings(*this);
	State->MediaPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
	State->SecondPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
	UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
	Source->StreamUrl = FakeUrl;
	State->Source.Reset(Source);
	UMediaPlayer* MediaPlayer = State->MediaPlayer.Get();
	UMediaPlayer* SecondPlayer = State->SecondPlayer.Get();
	State->ThirdPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));

	// A failure still queued when the media is closed does not give the closed player an error
	State->Behavior->OpenOutcome = EFakeOpenOutcome::Failed;
	State->Behavior->Error = TEXT("fake failure before close");
	MediaPlayer->OpenSource(Source);
	MediaPlayer->Close();
	State->ThirdPlayer->OpenSource(Source);

	// Cleaning up a player before its destruction ends its pending open
	State->Behavior->OpenOutcome = EFakeOpenOutcome::Nothing;
	State->Behavior->Error.Empty();
	UAsyncFunctionResultVoid* Pending = nullptr;
	const FString RaisedErrors = CaptureRaisedErrors([SecondPlayer, Source, &Pending]() { Pending = SecondPlayer->OpenSourceAsync(Source); });
	TestTrue(TEXT("An open that never reports raises nothing"), RaisedErrors.IsEmpty());
	State->ClosedResult.Reset(Pending);
	SecondPlayer->CleanUpBeforeDestroy();

	// Closing a player that sends no MediaClosed ends its pending open
	State->SilentClosePlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
	State->Behavior->bSendsClosedEvent = false;
	State->SilentCloseResult.Reset(State->SilentClosePlayer->OpenSourceAsync(Source));
	State->SilentClosePlayer->Close();
	State->Behavior->bSendsClosedEvent = true;

	State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
	State->MinWaitEnd = FPlatformTime::Seconds() + 0.5;

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, MediaModule]() -> bool
		{
			const double Now = FPlatformTime::Seconds();
			if ((Now < State->MinWaitEnd || IsWaiting(State->ClosedResult, State->Deadline) || IsWaiting(State->SilentCloseResult, State->Deadline))
				&& Now < State->Deadline)
			{
				return false;
			}
			TestFalse(TEXT("A failure queued before Close leaves no error"), State->MediaPlayer->HasError());
			TestFalse(TEXT("A failure queued before Close leaves no failed open"), State->MediaPlayer->GetPlayerFacade()->HasOpenFailed());
			TestTrue(TEXT("A failure queued before Close leaves no errors"), State->MediaPlayer->GetMediaErrors().IsEmpty());
			if (!State->ClosedResult.IsValid())
			{
				AddError(TEXT("The open returned no result."));
			}
			else
			{
				TestTrue(TEXT("Cleaning up the player ends its pending open"), State->ClosedResult->bIsComplete);
				TestTrue(TEXT("Cleaning up the player fails its pending open"), State->ClosedResult->Error.Contains(TEXT("closed or another was opened")));
			}
			if (!State->SilentCloseResult.IsValid())
			{
				AddError(TEXT("The open of the player that closes silently returned no result."));
			}
			else
			{
				TestTrue(TEXT("Closing a player that sends no MediaClosed fails its pending open"),
					State->SilentCloseResult->bIsComplete && State->SilentCloseResult->Error.Contains(TEXT("closed or another was opened")));
			}

			// A retry that a lifecycle delegate holds after a failed open waits, though the player keeps its error state
			TestTrue(TEXT("The first open of the third player failed"), State->ThirdPlayer->HasError());
			State->LifecycleDelegate = MakeUnique<FHoldingLifecycleDelegate>();
			State->PreviousLifecycleDelegate = MediaModule->GetPlayerLifecycleManagerDelegate();
			MediaModule->SetPlayerLifecycleManagerDelegate(State->LifecycleDelegate.Get());
			State->LifecycleDelegate->bHoldNextOpen = true;
			UMediaPlayer* ThirdPlayer = State->ThirdPlayer.Get();
			UStreamMediaSource* Source = State->Source.Get();
			UAsyncFunctionResultVoid* HeldRetry = nullptr;
			const FString Raised = CaptureRaisedErrors([ThirdPlayer, Source, &HeldRetry]() { HeldRetry = ThirdPlayer->OpenSourceAsync(Source); });
			TestTrue(TEXT("A held retry raises nothing"), Raised.IsEmpty());
			TestTrue(TEXT("The delegate holds the retry"), State->LifecycleDelegate->HeldControl.IsValid());
			State->HeldOpenResult.Reset(HeldRetry);
			State->MinWaitEnd = FPlatformTime::Seconds() + 0.5;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (FPlatformTime::Seconds() < State->MinWaitEnd)
			{
				return false;
			}
			TestTrue(TEXT("A held retry stays pending"), State->HeldOpenResult.IsValid() && !State->HeldOpenResult->bIsComplete);
			State->LifecycleDelegate->HeldControl.Reset();
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, MediaModule]() -> bool
		{
			if (IsWaiting(State->HeldOpenResult, State->Deadline))
			{
				return false;
			}
			TestTrue(TEXT("A denied retry fails"), State->HeldOpenResult.IsValid() && State->HeldOpenResult->bIsComplete && !State->HeldOpenResult->Error.IsEmpty());
			MediaModule->SetPlayerLifecycleManagerDelegate(State->PreviousLifecycleDelegate);

			for (TStrongObjectPtr<UMediaPlayer>* Player : { &State->MediaPlayer, &State->SecondPlayer, &State->ThirdPlayer, &State->SilentClosePlayer })
			{
				if (UMediaPlayer* RawPlayer = Player->Get())
				{
					RawPlayer->CleanUpBeforeDestroy();
					RawPlayer->MarkAsGarbage();
				}
				Player->Reset();
			}
			MediaModule->UnregisterPlayerFactory(*State->Factory);
			return true;
		}));

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerAsyncHeldOpenTest, "System.Media.Assets.MediaPlayer.AsyncHeldOpen", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMediaPlayerAsyncHeldOpenTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::Async;

	IMediaModule* MediaModule = FModuleManager::LoadModulePtr<IMediaModule>("Media");
	if (!MediaModule)
	{
		AddError(TEXT("The Media module is not loaded."));
		return false;
	}

	const TSharedRef<FTestState> State = MakeShared<FTestState>();
	State->Factory = MakeUnique<FFakePlayerFactory>(State->Behavior);
	MediaModule->RegisterPlayerFactory(*State->Factory);
	IgnoreRefusedRateWarnings(*this);
	State->LifecycleDelegate = MakeUnique<FHoldingLifecycleDelegate>();
	State->PreviousLifecycleDelegate = MediaModule->GetPlayerLifecycleManagerDelegate();
	MediaModule->SetPlayerLifecycleManagerDelegate(State->LifecycleDelegate.Get());
	State->MediaPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
	UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
	Source->StreamUrl = FakeUrl;
	State->Source.Reset(Source);
	UMediaPlayer* MediaPlayer = State->MediaPlayer.Get();
	FHoldingLifecycleDelegate* Delegate = State->LifecycleDelegate.Get();

	// A held open that the delegate lets through after a later open was also held does not open; the later one does
	UAsyncFunctionResultVoid* EarlierOpen = nullptr;
	UAsyncFunctionResultVoid* LaterOpen = nullptr;
	const FString Raised = CaptureRaisedErrors([MediaPlayer, Source, Delegate, State, &EarlierOpen, &LaterOpen]()
		{
			Delegate->bHoldNextOpen = true;
			EarlierOpen = MediaPlayer->OpenSourceAsync(Source);
			State->EarlierHeldControl = MoveTemp(Delegate->HeldControl);
			State->EarlierHeldRequest = MoveTemp(Delegate->HeldRequest);
			Delegate->bHoldNextOpen = true;
			LaterOpen = MediaPlayer->OpenSourceAsync(Source);
		});
	TestTrue(TEXT("Two held opens raise nothing"), Raised.IsEmpty());
	State->HeldOpenResult.Reset(EarlierOpen);
	State->PassedOpenResult.Reset(LaterOpen);
	if (State->EarlierHeldControl.IsValid() && Delegate->HeldControl.IsValid())
	{
		State->EarlierHeldControl->SubmitOpenRequest(MoveTemp(State->EarlierHeldRequest));
		TestEqual(TEXT("The earlier held open does not reach the player"), State->Behavior->NumOpens, 0);
		TestEqual(TEXT("The delegate is told the earlier held open failed"), Delegate->NumCreateFailed, 1);
		Delegate->HeldControl->SubmitOpenRequest(MoveTemp(Delegate->HeldRequest));
		TestEqual(TEXT("The later held open reaches the player"), State->Behavior->NumOpens, 1);
	}
	else
	{
		AddError(TEXT("The delegate did not hold both opens."));
	}
	State->EarlierHeldControl.Reset();
	Delegate->HeldControl.Reset();
	State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (IsWaiting(State->PassedOpenResult, State->Deadline))
			{
				return false;
			}
			UMediaPlayer* Player = State->MediaPlayer.Get();
			TestTrue(TEXT("The earlier held open fails as replaced"),
				State->HeldOpenResult.IsValid() && State->HeldOpenResult->Error.Contains(TEXT("closed or another was opened")));
			TestTrue(TEXT("The later held open completes"),
				State->PassedOpenResult.IsValid() && State->PassedOpenResult->bIsComplete && State->PassedOpenResult->Error.IsEmpty());
			TestEqual(TEXT("The player has the later open's media"), Player->GetUrl(), FakeUrl);
			TestFalse(TEXT("The player has no error after the dropped open"), Player->HasError());

			// A held open that the delegate lets through after a later open went straight through does not replace it
			FHoldingLifecycleDelegate* Delegate = State->LifecycleDelegate.Get();
			UStreamMediaSource* Source = State->Source.Get();
			UAsyncFunctionResultVoid* EarlierOpen = nullptr;
			UAsyncFunctionResultVoid* LaterOpen = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, Source, Delegate, State, &EarlierOpen, &LaterOpen]()
				{
					Delegate->bHoldNextOpen = true;
					EarlierOpen = Player->OpenSourceAsync(Source);
					State->EarlierHeldControl = MoveTemp(Delegate->HeldControl);
					State->EarlierHeldRequest = MoveTemp(Delegate->HeldRequest);
					LaterOpen = Player->OpenSourceAsync(Source);
				});
			TestTrue(TEXT("A held open and an open let through raise nothing"), Raised.IsEmpty());
			TestTrue(TEXT("The delegate holds the earlier open"), State->EarlierHeldControl.IsValid());
			State->HeldOpenResult.Reset(EarlierOpen);
			State->PassedOpenResult.Reset(LaterOpen);
			State->Deadline = FPlatformTime::Seconds() + MaxWaitSeconds;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]() -> bool
		{
			if (IsWaiting(State->PassedOpenResult, State->Deadline))
			{
				return false;
			}
			UMediaPlayer* Player = State->MediaPlayer.Get();
			TestTrue(TEXT("The open let through completes"),
				State->PassedOpenResult.IsValid() && State->PassedOpenResult->bIsComplete && State->PassedOpenResult->Error.IsEmpty());
			const int32 NumOpens = State->Behavior->NumOpens;
			if (State->EarlierHeldControl.IsValid())
			{
				State->EarlierHeldControl->SubmitOpenRequest(MoveTemp(State->EarlierHeldRequest));
			}
			State->EarlierHeldControl.Reset();
			TestEqual(TEXT("The earlier held open does not reach the player after the open let through"), State->Behavior->NumOpens, NumOpens);
			TestEqual(TEXT("The delegate is told the second dropped open failed"), State->LifecycleDelegate->NumCreateFailed, 2);
			TestTrue(TEXT("The player stays ready after the dropped open"), Player->IsReady() && !Player->HasError());

			// A held open that the delegate lets through after the media was closed does not open
			FHoldingLifecycleDelegate* Delegate = State->LifecycleDelegate.Get();
			UStreamMediaSource* Source = State->Source.Get();
			UAsyncFunctionResultVoid* HeldOpen = nullptr;
			const FString Raised = CaptureRaisedErrors([Player, Source, Delegate, &HeldOpen]()
				{
					Delegate->bHoldNextOpen = true;
					HeldOpen = Player->OpenSourceAsync(Source);
				});
			TestTrue(TEXT("A held open before Close raises nothing"), Raised.IsEmpty());
			State->ClosedResult.Reset(HeldOpen);
			Player->Close();
			if (Delegate->HeldControl.IsValid())
			{
				Delegate->HeldControl->SubmitOpenRequest(MoveTemp(Delegate->HeldRequest));
			}
			else
			{
				AddError(TEXT("The delegate did not hold the open before Close."));
			}
			Delegate->HeldControl.Reset();
			TestEqual(TEXT("The held open does not reach the player after Close"), State->Behavior->NumOpens, NumOpens);
			TestEqual(TEXT("The delegate is told the open held across Close failed"), Delegate->NumCreateFailed, 3);
			State->MinWaitEnd = FPlatformTime::Seconds() + 0.5;
			return true;
		}));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, MediaModule]() -> bool
		{
			if (FPlatformTime::Seconds() < State->MinWaitEnd)
			{
				return false;
			}
			UMediaPlayer* Player = State->MediaPlayer.Get();
			TestTrue(TEXT("The open held across Close fails as closed"),
				State->ClosedResult.IsValid() && State->ClosedResult->bIsComplete && State->ClosedResult->Error.Contains(TEXT("closed or another was opened")));
			TestTrue(TEXT("The player stays closed"), Player->GetUrl().IsEmpty() && !Player->HasError());
			MediaModule->SetPlayerLifecycleManagerDelegate(State->PreviousLifecycleDelegate);

			Player->CleanUpBeforeDestroy();
			Player->MarkAsGarbage();
			State->MediaPlayer.Reset();
			MediaModule->UnregisterPlayerFactory(*State->Factory);
			return true;
		}));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
