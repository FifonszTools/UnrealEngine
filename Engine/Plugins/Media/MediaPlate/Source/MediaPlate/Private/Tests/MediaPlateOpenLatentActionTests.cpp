// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/Engine.h"
#include "Engine/LatentActionManager.h"
#include "Engine/World.h"
#include "HAL/PlatformProperties.h"
#include "IMediaCache.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaModule.h"
#include "IMediaPlayer.h"
#include "IMediaPlayerFactory.h"
#include "IMediaTracks.h"
#include "IMediaView.h"
#include "LatentActions.h"
#include "Math/RangeSet.h"
#include "MediaPlate.h"
#include "MediaPlateComponent.h"
#include "MediaPlateOpenLatentAction.h"
#include "MediaPlayer.h"
#include "MediaSamples.h"
#include "MediaTexture.h"
#include "Misc/Guid.h"
#include "Misc/Timespan.h"
#include "Modules/ModuleManager.h"
#include "StreamMediaSource.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#include <atomic>

namespace UE::MediaPlate::OpenLatentTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** URLs with this scheme are opened by the fake player below and by no real player. */
	const TCHAR* const FakeUrl = TEXT("mfplatelatent://clip");

	/** Resume point and function the latent action reports when it finishes. */
	constexpr int32 TestLinkage = 7;
	const TCHAR* const TestFunctionName = TEXT("OnPlateOpened");

	/**
	 * A native player whose state the test sets. It sends no events: the tests broadcast the media player events
	 * themselves, so each update of the latent action sees exactly the state the test chose.
	 */
	class FFakePlayer
		: public IMediaPlayer
		, public IMediaCache
		, public IMediaControls
		, public IMediaTracks
		, public IMediaView
	{
	public:

		FFakePlayer(const FGuid& InGuid, EMediaState InStateAfterOpen, FTimespan InDuration)
			: Guid(InGuid)
			, StateAfterOpen(InStateAfterOpen)
			, Duration(InDuration)
		{
		}

		using IMediaPlayer::Open;
		using IMediaControls::Seek;

		//~ IMediaPlayer interface

		virtual void Close() override
		{
			State = EMediaState::Closed;
		}

		virtual IMediaCache& GetCache() override { return *this; }
		virtual IMediaControls& GetControls() override { return *this; }
		virtual FString GetInfo() const override { return FString(); }
		virtual FGuid GetPlayerPluginGUID() const override { return Guid; }
		virtual IMediaSamples& GetSamples() override { return Samples; }
		virtual IMediaTracks& GetTracks() override { return *this; }
		virtual FString GetUrl() const override { return Url; }
		virtual IMediaView& GetView() override { return *this; }

		virtual bool Open(const FString& InUrl, const IMediaOptions* InOptions) override
		{
			Url = InUrl;
			State = StateAfterOpen;
			return true;
		}

		virtual bool Open(const TSharedRef<FArchive, ESPMode::ThreadSafe>& InArchive, const FString& InOriginalUrl, const IMediaOptions* InOptions) override
		{
			return false;
		}

		//~ IMediaControls interface

		virtual bool CanControl(EMediaControl InControl) const override { return InControl == EMediaControl::Seek; }
		virtual FTimespan GetDuration() const override { return Duration; }
		virtual float GetRate() const override { return 0.0f; }
		virtual EMediaState GetState() const override { return State.load(); }
		virtual EMediaStatus GetStatus() const override { return EMediaStatus::None; }

		virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning InThinning) const override
		{
			TRangeSet<float> Rates;
			Rates.Add(TRange<float>::Inclusive(0.0f, 1.0f));
			return Rates;
		}

		virtual FTimespan GetTime() const override { return FTimespan::Zero(); }
		virtual bool IsLooping() const override { return false; }

		virtual bool Seek(const FTimespan& InTime) override
		{
			SeekRequests.Add(InTime);
			return true;
		}

		virtual bool SetLooping(bool bInLooping) override { return true; }
		virtual bool SetRate(float InRate) override { return false; }

		//~ IMediaTracks interface

		virtual bool GetAudioTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaAudioTrackFormat& OutFormat) const override { return false; }
		virtual int32 GetNumTracks(EMediaTrackType TrackType) const override { return 0; }
		virtual int32 GetNumTrackFormats(EMediaTrackType TrackType, int32 TrackIndex) const override { return 0; }
		virtual int32 GetSelectedTrack(EMediaTrackType TrackType) const override { return INDEX_NONE; }
		virtual FText GetTrackDisplayName(EMediaTrackType TrackType, int32 TrackIndex) const override { return FText::GetEmpty(); }
		virtual int32 GetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex) const override { return INDEX_NONE; }
		virtual FString GetTrackLanguage(EMediaTrackType TrackType, int32 TrackIndex) const override { return FString(); }
		virtual FString GetTrackName(EMediaTrackType TrackType, int32 TrackIndex) const override { return FString(); }
		virtual bool GetVideoTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaVideoTrackFormat& OutFormat) const override { return false; }
		virtual bool SelectTrack(EMediaTrackType TrackType, int32 TrackIndex) override { return false; }
		virtual bool SetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex, int32 FormatIndex) override { return false; }

		/** State the player reports; the media ticker thread may read it. */
		std::atomic<EMediaState> State{EMediaState::Closed};

		/** Every seek the player received, in order (game thread only). */
		TArray<FTimespan> SeekRequests;

	private:

		FGuid Guid;
		EMediaState StateAfterOpen;
		FTimespan Duration;
		FString Url;
		FMediaSamples Samples;
	};

	/** Creates fake players for the fake URL scheme. */
	class FFakeFactory : public IMediaPlayerFactory
	{
	public:

		FFakeFactory()
			: Guid(FGuid::NewGuid())
		{
			Platforms.Add(FString(FPlatformProperties::IniPlatformName()));
		}

		virtual bool CanPlayUrl(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url.StartsWith(TEXT("mfplatelatent://"));
		}

		virtual int32 GetPlayabilityConfidenceScore(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url.StartsWith(TEXT("mfplatelatent://")) ? 100 : 0;
		}

		virtual TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> CreatePlayer(IMediaEventSink& EventSink) override
		{
			const TSharedRef<FFakePlayer, ESPMode::ThreadSafe> NewPlayer = MakeShared<FFakePlayer, ESPMode::ThreadSafe>(Guid, StateAfterOpen, Duration);
			LastPlayer = NewPlayer;
			return NewPlayer;
		}

		virtual FText GetDisplayName() const override { return FText::FromString(TEXT("MediaPlateOpenLatentFake")); }
		virtual FName GetPlayerName() const override { return FName(TEXT("MediaPlateOpenLatentFake")); }
		virtual FGuid GetPlayerPluginGUID() const override { return Guid; }
		virtual const TArray<FString>& GetSupportedPlatforms() const override { return Platforms; }
		virtual bool SupportsFeature(EMediaFeature Feature) const override { return false; }

		/** Settings of the players created from now on. */
		EMediaState StateAfterOpen = EMediaState::Preparing;
		FTimespan Duration = FTimespan::FromSeconds(10.0);

		TWeakPtr<FFakePlayer, ESPMode::ThreadSafe> LastPlayer;

	private:

		FGuid Guid;
		TArray<FString> Platforms;
	};

	/**
	 * A game world with one media plate, plus the fake player factory. Undoes all of it when the scope ends:
	 * the plate's player is retired while the factory is still registered.
	 */
	struct FLatentPlateWorld
	{
		UWorld* World = nullptr;
		UMediaPlateComponent* Component = nullptr;
		IMediaModule* MediaModule = nullptr;
		IMediaPlayerLifecycleManagerDelegate* SavedLifecycleManager = nullptr;
		FFakeFactory Factory;
		TStrongObjectPtr<UStreamMediaSource> Source;

		explicit FLatentPlateWorld(FAutomationTestBase& InTest)
		{
			MediaModule = FModuleManager::LoadModulePtr<IMediaModule>("Media");
			if (!GEngine || !MediaModule)
			{
				InTest.AddError(TEXT("The engine or the Media module is not initialized."));
				return;
			}
			// A lifecycle manager may defer opens, while these tests need the native player as soon as Open returns.
			SavedLifecycleManager = MediaModule->GetPlayerLifecycleManagerDelegate();
			MediaModule->SetPlayerLifecycleManagerDelegate(nullptr);
			MediaModule->RegisterPlayerFactory(Factory);

			// Without shader compilation the plate material reports no texture parameters; that is not what these tests check.
			InTest.AddExpectedMessagePlain(TEXT("doesn't have any texture parameters"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			AMediaPlate* Plate = World->SpawnActor<AMediaPlate>();
			Component = Plate ? Plate->MediaPlateComponent.Get() : nullptr;
			if (!Component || !Component->GetMediaPlayer())
			{
				InTest.AddError(TEXT("Could not spawn a media plate with a component and a media player."));
				Component = nullptr;
			}
		}

		~FLatentPlateWorld()
		{
			if (Component && Component->GetMediaPlayer())
			{
				Component->GetMediaPlayer()->CleanUpBeforeDestroy();
			}
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
			if (MediaModule)
			{
				MediaModule->UnregisterPlayerFactory(Factory);
				MediaModule->SetPlayerLifecycleManagerDelegate(SavedLifecycleManager);
			}
		}

		bool IsReady() const
		{
			return Component != nullptr;
		}

		/** Makes the plate open the fake URL. */
		void SelectFakeSource()
		{
			Source.Reset(NewObject<UStreamMediaSource>(GetTransientPackage()));
			Source->StreamUrl = FakeUrl;
			Component->SelectMediaSourceAsset(Source.Get());
		}

		TSharedPtr<FFakePlayer, ESPMode::ThreadSafe> GetFakePlayer() const
		{
			return Factory.LastPlayer.Pin();
		}

		void Broadcast(EMediaEvent InEvent) const
		{
			Component->GetMediaPlayer()->OnMediaEvent().Broadcast(InEvent);
		}
	};

	/** Exposes what the latent action asked the latent action manager to do. */
	struct FProbeResponse : public FLatentResponse
	{
		explicit FProbeResponse(float InDeltaTime)
			: FLatentResponse(InDeltaTime)
		{
		}

		bool IsDone() const
		{
			return bRemoveAction;
		}

		/** True when the action finished and resumes exactly the latent function it was started from. */
		bool TriggeredTestLink() const
		{
			return LinksToExecute.Num() == 1
				&& LinksToExecute[0].LinkID == TestLinkage
				&& LinksToExecute[0].ExecutionFunction == FName(TestFunctionName);
		}
	};

	TUniquePtr<FMediaPlateOpenLatentAction> MakeAction(UMediaPlateComponent* InComponent, float InTimeout, bool bInWaitForTexture, bool& InOutSuccess)
	{
		const FLatentActionInfo LatentInfo(TestLinkage, 1, TestFunctionName, nullptr);
		return MakeUnique<FMediaPlateOpenLatentAction>(LatentInfo, InComponent, InTimeout, bInWaitForTexture, InOutSuccess);
	}

	FString Describe(const FMediaPlateOpenLatentAction& InAction)
	{
#if WITH_EDITOR
		return InAction.GetDescription();
#else
		return FString();
#endif
	}
}

// Without a component the action cannot open anything: it ends at its first update, reports failure and resumes the caller.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentNoComponentTest, "Media.Plate.Contract.OpenLatent.NoComponentFailsAtFirstUpdate", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentNoComponentTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	AddExpectedMessagePlain(TEXT("Failed initial open because no media source given"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("Media Plate Component object was deleted"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	bool bSuccess = true;
	TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(nullptr, 5.0f, false, bSuccess);
#if WITH_EDITOR
	TestTrue(TEXT("The description says the component is gone"), Describe(*Action).Contains(TEXT("Media Plate Component object was deleted.")));
#endif

	FProbeResponse Response(0.1f);
	Action->UpdateOperation(Response);
	TestTrue(TEXT("The action ends at its first update"), Response.IsDone());
	TestTrue(TEXT("The action resumes the latent function it was started from"), Response.TriggeredTestLink());
	TestFalse(TEXT("The action reports failure"), bSuccess);
	return true;
}

// When the plate's media player is deleted while the action waits, the action fails instead of waiting for its time out.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentDeletedPlayerTest, "Media.Plate.Contract.OpenLatent.DeletedPlayerFails", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentDeletedPlayerTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	FLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	PlateWorld.Component->SelectMediaSourceAsset(nullptr);
	AddExpectedMessagePlain(TEXT("Open Failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("Media Plate Open Latent: Media player object was deleted"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	bool bSuccess = true;
	TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 5.0f, false, bSuccess);
	UMediaPlayer* MediaPlayer = PlateWorld.Component->GetMediaPlayer();

	// A player marked as garbage is what the action sees once the player is deleted; the flag is cleared again below.
	MediaPlayer->MarkAsGarbage();
#if WITH_EDITOR
	TestTrue(TEXT("The description says the player is gone"), Describe(*Action).Contains(TEXT("Media player object was deleted.")));
#endif
	FProbeResponse Response(0.1f);
	Action->UpdateOperation(Response);
	MediaPlayer->ClearGarbage();

	TestTrue(TEXT("A deleted player ends the action at once"), Response.IsDone());
	TestTrue(TEXT("The action resumes the latent function it was started from"), Response.TriggeredTestLink());
	TestFalse(TEXT("A deleted player reports failure"), bSuccess);
	return true;
}

// A plate with nothing to open never becomes ready: the action waits and fails once the time out has elapsed, not before.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentTimeoutTest, "Media.Plate.Contract.OpenLatent.NothingToOpenTimesOut", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentTimeoutTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	FLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	PlateWorld.Component->SelectMediaSourceAsset(nullptr);
	AddExpectedMessagePlain(TEXT("Open Failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("Media Plate Open Latent: Timed out"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	bool bSuccess = true;
	TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 1.0f, false, bSuccess);

	FProbeResponse First(0.25f);
	Action->UpdateOperation(First);
	TestFalse(TEXT("The action keeps waiting while time remains"), First.IsDone());
	TestTrue(TEXT("Waiting leaves the result untouched"), bSuccess);
#if WITH_EDITOR
	const FString Description = Describe(*Action);
	TestTrue(TEXT("The description says the action waits for the player"), Description.Contains(TEXT("Waiting for IsReady() ...")));
	TestTrue(TEXT("The description counts down the elapsed time"), Description.Contains(TEXT("(Time out in 0.750000 seconds)")));
#endif

	FProbeResponse Second(0.5f);
	Action->UpdateOperation(Second);
	TestFalse(TEXT("The action still waits with a quarter second left"), Second.IsDone());

	FProbeResponse Last(0.25f);
	Action->UpdateOperation(Last);
	TestTrue(TEXT("The action ends when no time remains"), Last.IsDone());
	TestTrue(TEXT("The action resumes the latent function it was started from"), Last.TriggeredTestLink());
	TestFalse(TEXT("A time out reports failure"), bSuccess);
	return true;
}

// The open failed and closed events end the action at once, long before the time out, and the action stops listening when destroyed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentFailureEventsTest, "Media.Plate.Contract.OpenLatent.FailureEventsEndAtOnce", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentFailureEventsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	FLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	PlateWorld.Component->SelectMediaSourceAsset(nullptr);
	AddExpectedMessagePlain(TEXT("Open Failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("Media Plate Open Latent: Saw media open failed event"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("Media Plate Open Latent: Media player is closed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	UMediaPlayer* MediaPlayer = PlateWorld.Component->GetMediaPlayer();
	{
		bool bSuccess = true;
		TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 100.0f, false, bSuccess);
		const FMediaPlateOpenLatentAction* const ActionAddress = Action.Get();
		TestTrue(TEXT("The action listens to the plate's media player"), MediaPlayer->OnMediaEvent().IsBoundToObject(ActionAddress));

		PlateWorld.Broadcast(EMediaEvent::MediaOpenFailed);
#if WITH_EDITOR
		TestTrue(TEXT("The description reports the open failed event"), Describe(*Action).Contains(TEXT("Media open failed event.")));
#endif
		FProbeResponse Response(0.1f);
		Action->UpdateOperation(Response);
		TestTrue(TEXT("Open failed ends the action at once"), Response.IsDone());
		TestTrue(TEXT("Open failed resumes the latent function"), Response.TriggeredTestLink());
		TestFalse(TEXT("Open failed reports failure"), bSuccess);

		Action.Reset();
		TestFalse(TEXT("A destroyed action no longer listens to the media player"), MediaPlayer->OnMediaEvent().IsBoundToObject(ActionAddress));
	}
	{
		bool bSuccess = true;
		TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 100.0f, false, bSuccess);
		PlateWorld.Broadcast(EMediaEvent::MediaClosed);
		FProbeResponse Response(0.1f);
		Action->UpdateOperation(Response);
		TestTrue(TEXT("Media closed ends the action at once"), Response.IsDone());
		TestFalse(TEXT("Media closed reports failure"), bSuccess);
	}
	return true;
}

// A preparing player keeps the action waiting; a player that then goes to the error state fails it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentPreparingTest, "Media.Plate.Contract.OpenLatent.PreparingWaitsAndErrorFails", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentPreparingTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	FLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	PlateWorld.SelectFakeSource();
	AddExpectedMessagePlain(TEXT("Media Plate Open Latent: Media player is in Error state"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	bool bSuccess = true;
	TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 5.0f, false, bSuccess);
	const TSharedPtr<FFakePlayer, ESPMode::ThreadSafe> FakePlayer = PlateWorld.GetFakePlayer();
	if (!TestTrue(TEXT("Starting the action opens the plate's source with the fake player"), FakePlayer.IsValid()))
	{
		return false;
	}

	FProbeResponse First(0.5f);
	Action->UpdateOperation(First);
	TestFalse(TEXT("A preparing player keeps the action waiting"), First.IsDone());
#if WITH_EDITOR
	const FString Description = Describe(*Action);
	TestTrue(TEXT("The description says the player is preparing"), Description.Contains(TEXT("Is preparing ...")));
	TestTrue(TEXT("The description names the opened URL"), Description.Contains(FakeUrl));
#endif

	FakePlayer->State = EMediaState::Error;
#if WITH_EDITOR
	TestTrue(TEXT("The description reports the error state"), Describe(*Action).Contains(TEXT("Media player is in Error state.")));
#endif
	FProbeResponse Second(0.5f);
	Action->UpdateOperation(Second);
	TestTrue(TEXT("The error state ends the action"), Second.IsDone());
	TestTrue(TEXT("The error state resumes the latent function"), Second.TriggeredTestLink());
	TestFalse(TEXT("The error state reports failure"), bSuccess);
	return true;
}

// A player that reports the closed state fails the action even without a closed event.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentClosedStateTest, "Media.Plate.Contract.OpenLatent.ClosedPlayerFails", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentClosedStateTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	FLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	PlateWorld.Factory.StateAfterOpen = EMediaState::Closed;
	PlateWorld.SelectFakeSource();
	AddExpectedMessagePlain(TEXT("Media Plate Open Latent: Media player is closed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	bool bSuccess = true;
	TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 5.0f, false, bSuccess);
	if (!TestTrue(TEXT("Starting the action opens the plate's source with the fake player"), PlateWorld.GetFakePlayer().IsValid()))
	{
		return false;
	}
#if WITH_EDITOR
	TestTrue(TEXT("The description says the player is closed"), Describe(*Action).Contains(TEXT("Media player is closed.")));
#endif

	FProbeResponse Response(0.1f);
	Action->UpdateOperation(Response);
	TestTrue(TEXT("A closed player ends the action"), Response.IsDone());
	TestFalse(TEXT("A closed player reports failure"), bSuccess);
	return true;
}

// A ready player completes the action only after the opened event; other events do not count. Start time zero needs no seek.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentReadyTest, "Media.Plate.Contract.OpenLatent.ReadyCompletesAfterOpenedEvent", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentReadyTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	FLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	PlateWorld.Factory.StateAfterOpen = EMediaState::Stopped;
	PlateWorld.Component->StartTime = 0.0f;
	PlateWorld.SelectFakeSource();

	bool bSuccess = false;
	TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 5.0f, false, bSuccess);
	const TSharedPtr<FFakePlayer, ESPMode::ThreadSafe> FakePlayer = PlateWorld.GetFakePlayer();
	if (!TestTrue(TEXT("Starting the action opens the plate's source with the fake player"), FakePlayer.IsValid()))
	{
		return false;
	}
	const int32 SeeksAfterOpen = FakePlayer->SeekRequests.Num();
#if WITH_EDITOR
	TestTrue(TEXT("The description says the player is ready"), Describe(*Action).Contains(TEXT("Is Ready.")));
#endif

	FProbeResponse First(0.1f);
	Action->UpdateOperation(First);
	TestFalse(TEXT("A ready player without the opened event keeps the action waiting"), First.IsDone());

	PlateWorld.Broadcast(EMediaEvent::TracksChanged);
	FProbeResponse Second(0.1f);
	Action->UpdateOperation(Second);
	TestFalse(TEXT("An event other than opened does not complete the action"), Second.IsDone());

	PlateWorld.Broadcast(EMediaEvent::MediaOpened);
	FProbeResponse Third(0.1f);
	Action->UpdateOperation(Third);
	TestTrue(TEXT("The opened event completes the action"), Third.IsDone());
	TestTrue(TEXT("Completion resumes the latent function it was started from"), Third.TriggeredTestLink());
	TestTrue(TEXT("Completion reports success"), bSuccess);
	TestEqual(TEXT("Start time zero without waiting for the texture issues no seek"), FakePlayer->SeekRequests.Num(), SeeksAfterOpen);
	return true;
}

// A start time before zero or past the media duration cannot be reached: the action fails instead of waiting for a seek.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentStartTimeBoundsTest, "Media.Plate.Contract.OpenLatent.StartTimeOutsideDurationFails", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentStartTimeBoundsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	FLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	PlateWorld.Factory.StateAfterOpen = EMediaState::Stopped;
	PlateWorld.Factory.Duration = FTimespan::FromSeconds(10.0);
	PlateWorld.SelectFakeSource();
	AddExpectedMessagePlain(TEXT("Media player seeking to time out of bounds"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	const float StartTimes[] = { 20.0f, -1.0f };
	for (const float StartTime : StartTimes)
	{
		PlateWorld.Component->StartTime = StartTime;
		bool bSuccess = true;
		TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 5.0f, false, bSuccess);
		PlateWorld.Broadcast(EMediaEvent::MediaOpened);
		FProbeResponse Response(0.1f);
		Action->UpdateOperation(Response);
		TestTrue(*FString::Printf(TEXT("Start time %.1f s ends the action at once"), StartTime), Response.IsDone());
		TestFalse(*FString::Printf(TEXT("Start time %.1f s reports failure"), StartTime), bSuccess);
	}
	return true;
}

// Waiting for the texture: the action seeks once to the start time, then completes only when the texture has shown a sample.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentWaitForTextureTest, "Media.Plate.Contract.OpenLatent.WaitForTextureSeeksOnceAndWaitsForSample", UE::MediaPlate::OpenLatentTests::TestFlags)
bool FMediaPlateOpenLatentWaitForTextureTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::OpenLatentTests;

	FLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaTexture* Texture = PlateWorld.Component->GetMediaTexture();
	if (!TestNotNull(TEXT("A registered plate has a media texture"), Texture))
	{
		return false;
	}
	PlateWorld.Factory.StateAfterOpen = EMediaState::Stopped;
	PlateWorld.Component->StartTime = 3.0f;
	PlateWorld.SelectFakeSource();

	// A texture that showed an earlier sample must not count as ready for this open.
	Texture->CurrentAspectRatio = 1.5f;
	bool bSuccess = false;
	TUniquePtr<FMediaPlateOpenLatentAction> Action = MakeAction(PlateWorld.Component, 5.0f, true, bSuccess);
	const TSharedPtr<FFakePlayer, ESPMode::ThreadSafe> FakePlayer = PlateWorld.GetFakePlayer();
	if (!TestTrue(TEXT("Starting the action opens the plate's source with the fake player"), FakePlayer.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Starting the action clears the texture aspect ratio"), Texture->CurrentAspectRatio, 0.0f);
#if WITH_EDITOR
	TestTrue(TEXT("The description says the action waits for the texture"), Describe(*Action).Contains(TEXT("Is Ready - Waiting for Texture Render ...")));
#endif
	const int32 SeeksAfterOpen = FakePlayer->SeekRequests.Num();

	PlateWorld.Broadcast(EMediaEvent::MediaOpened);
	FProbeResponse First(0.1f);
	Action->UpdateOperation(First);
	TestFalse(TEXT("The action waits for the seek to complete"), First.IsDone());
	if (TestEqual(TEXT("The action issues one seek after the opened event"), FakePlayer->SeekRequests.Num(), SeeksAfterOpen + 1))
	{
		TestEqual(TEXT("The seek goes to the plate's start time"), FakePlayer->SeekRequests.Last(), FTimespan::FromSeconds(3.0));
	}

	FProbeResponse Second(0.1f);
	Action->UpdateOperation(Second);
	TestFalse(TEXT("The action still waits for the seek to complete"), Second.IsDone());
	TestEqual(TEXT("The action does not seek again while it waits"), FakePlayer->SeekRequests.Num(), SeeksAfterOpen + 1);

	PlateWorld.Broadcast(EMediaEvent::SeekCompleted);
	FProbeResponse Third(0.1f);
	Action->UpdateOperation(Third);
	TestFalse(TEXT("The action waits until the texture has shown a sample"), Third.IsDone());
	TestFalse(TEXT("Waiting leaves the result untouched"), bSuccess);

	// The texture sets its aspect ratio when it renders a sample; no GPU here, so the test sets it.
	Texture->CurrentAspectRatio = 2.0f;
	FProbeResponse Fourth(0.1f);
	Action->UpdateOperation(Fourth);
	TestTrue(TEXT("A rendered sample completes the action"), Fourth.IsDone());
	TestTrue(TEXT("Completion resumes the latent function it was started from"), Fourth.TriggeredTestLink());
	TestTrue(TEXT("Completion reports success"), bSuccess);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
