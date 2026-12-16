// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/StaticMeshComponent.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/PlatformProperties.h"
#include "IMediaCache.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaModule.h"
#include "IMediaOptions.h"
#include "IMediaPlayer.h"
#include "IMediaPlayerFactory.h"
#include "IMediaSamples.h"
#include "IMediaTracks.h"
#include "IMediaView.h"
#include "Math/RangeSet.h"
#include "MediaPlate.h"
#include "MediaPlateComponent.h"
#include "MediaPlayer.h"
#include "MediaPlayerFacade.h"
#include "MediaPlayerOptions.h"
#include "MediaPlaylist.h"
#include "MediaTexture.h"
#include "Misc/Guid.h"
#include "Misc/Timespan.h"
#include "Modules/ModuleManager.h"
#include "StreamMediaSource.h"
#include "Templates/SharedPointer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaPlate::PlaybackTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Duration of one plate tick. */
	constexpr float PlateTickSeconds = 1.0f / 60.0f;

	/**
	 * A player plug-in that opens at once and records what the media plate asks of it. It has one 64x32 video track at
	 * 30 frames per second, lasts 10 seconds and accepts rates from -2 to 2. Game thread only.
	 */
	class FPlateFakePlayer
		: public IMediaPlayer
		, public IMediaCache
		, public IMediaControls
		, public IMediaSamples
		, public IMediaTracks
		, public IMediaView
	{
	public:
		FPlateFakePlayer(IMediaEventSink& InEventSink, const FGuid& InPluginGuid)
			: EventSink(InEventSink)
			, PluginGuid(InPluginGuid)
		{
			SupportedRates.Add(TRange<float>::Inclusive(-2.0f, 2.0f));
		}

		/** Playback reaches the end: a looping player starts over without an event, others stop and report it. */
		void ReachEnd()
		{
			if (bLooping)
			{
				Time = FTimespan::Zero();
				return;
			}
			Time = Duration;
			Rate = 0.0f;
			State = EMediaState::Stopped;
			EventSink.ReceiveMediaEvent(EMediaEvent::PlaybackEndReached);
		}

		TArray<FString> OpenedUrls;
		TArray<float> RateRequests;
		TArray<FTimespan> SeekRequests;
		int32 NumCloseCalls = 0;

		//~ IMediaPlayer

		virtual void Close() override
		{
			++NumCloseCalls;
			if (Url.IsEmpty())
			{
				return;
			}
			Url.Empty();
			State = EMediaState::Closed;
			Rate = 0.0f;
			Time = FTimespan::Zero();
			EventSink.ReceiveMediaEvent(EMediaEvent::TracksChanged);
			EventSink.ReceiveMediaEvent(EMediaEvent::MediaClosed);
		}

		virtual IMediaCache& GetCache() override { return *this; }
		virtual IMediaControls& GetControls() override { return *this; }
		virtual FString GetInfo() const override { return FString(); }
		virtual FGuid GetPlayerPluginGUID() const override { return PluginGuid; }
		virtual IMediaSamples& GetSamples() override { return *this; }
		virtual IMediaTracks& GetTracks() override { return *this; }
		virtual FString GetUrl() const override { return Url; }
		virtual IMediaView& GetView() override { return *this; }

		virtual bool Open(const FString& InUrl, const IMediaOptions* Options) override
		{
			OpenedUrls.Add(InUrl);
			Url = InUrl;
			State = EMediaState::Stopped;
			Rate = 0.0f;
			Time = FTimespan::Zero();
			SelectedVideoTrack = INDEX_NONE;
			EventSink.ReceiveMediaEvent(EMediaEvent::TracksChanged);
			EventSink.ReceiveMediaEvent(EMediaEvent::MediaOpened);
			return true;
		}

		virtual bool Open(const TSharedRef<FArchive, ESPMode::ThreadSafe>& Archive, const FString& OriginalUrl, const IMediaOptions* Options) override
		{
			return false;
		}

		//~ IMediaControls

		virtual bool CanControl(EMediaControl Control) const override
		{
			switch (Control)
			{
			case EMediaControl::Pause:
				return State == EMediaState::Playing;
			case EMediaControl::Resume:
				return (State == EMediaState::Paused) || (State == EMediaState::Stopped);
			case EMediaControl::Scrub:
			case EMediaControl::Seek:
				return IsOpen();
			default:
				return false;
			}
		}

		virtual FTimespan GetDuration() const override { return Url.IsEmpty() ? FTimespan::Zero() : Duration; }
		virtual float GetRate() const override { return Rate; }
		virtual EMediaState GetState() const override { return State; }
		virtual EMediaStatus GetStatus() const override { return EMediaStatus::None; }
		virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning Thinning) const override { return SupportedRates; }
		virtual FTimespan GetTime() const override { return Time; }
		virtual bool IsLooping() const override { return bLooping; }

		virtual bool Seek(const FTimespan& InTime) override
		{
			if (!IsOpen())
			{
				return false;
			}
			SeekRequests.Add(InTime);
			Time = InTime;
			EventSink.ReceiveMediaEvent(EMediaEvent::SeekCompleted);
			return true;
		}

		virtual bool SetLooping(bool bInLooping) override
		{
			bLooping = bInLooping;
			return true;
		}

		virtual bool SetRate(float InRate) override
		{
			RateRequests.Add(InRate);
			if (!IsOpen() || ((InRate != 0.0f) && !SupportedRates.Contains(InRate)))
			{
				return false;
			}
			const bool bWasPlaying = (State == EMediaState::Playing);
			Rate = InRate;
			if (InRate != 0.0f)
			{
				State = EMediaState::Playing;
				if (!bWasPlaying)
				{
					EventSink.ReceiveMediaEvent(EMediaEvent::PlaybackResumed);
				}
			}
			else if (bWasPlaying)
			{
				State = EMediaState::Paused;
				EventSink.ReceiveMediaEvent(EMediaEvent::PlaybackSuspended);
			}
			return true;
		}

		//~ IMediaSamples

		virtual bool PeekVideoSampleTime(FMediaTimeStamp& TimeStamp) override
		{
			return false;
		}

		//~ IMediaTracks

		virtual bool GetAudioTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaAudioTrackFormat& OutFormat) const override { return false; }

		virtual int32 GetNumTracks(EMediaTrackType TrackType) const override
		{
			return (IsOpen() && (TrackType == EMediaTrackType::Video)) ? 1 : 0;
		}

		virtual int32 GetNumTrackFormats(EMediaTrackType TrackType, int32 TrackIndex) const override
		{
			return (GetNumTracks(TrackType) > 0 && TrackIndex == 0) ? 1 : 0;
		}

		virtual int32 GetSelectedTrack(EMediaTrackType TrackType) const override
		{
			return (TrackType == EMediaTrackType::Video) ? SelectedVideoTrack : INDEX_NONE;
		}

		virtual FText GetTrackDisplayName(EMediaTrackType TrackType, int32 TrackIndex) const override { return FText::GetEmpty(); }
		virtual int32 GetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex) const override { return 0; }
		virtual FString GetTrackLanguage(EMediaTrackType TrackType, int32 TrackIndex) const override { return FString(); }
		virtual FString GetTrackName(EMediaTrackType TrackType, int32 TrackIndex) const override { return FString(); }

		virtual bool GetVideoTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaVideoTrackFormat& OutFormat) const override
		{
			if (!IsOpen() || TrackIndex != 0 || FormatIndex != 0)
			{
				return false;
			}
			OutFormat.Dim = VideoDim;
			OutFormat.FrameRate = FrameRate;
			OutFormat.FrameRates = TRange<float>(FrameRate);
			OutFormat.TypeName = TEXT("Fake");
			return true;
		}

		virtual bool SelectTrack(EMediaTrackType TrackType, int32 TrackIndex) override
		{
			if (TrackType != EMediaTrackType::Video)
			{
				return TrackIndex == INDEX_NONE;
			}
			if (TrackIndex != INDEX_NONE && TrackIndex != 0)
			{
				return false;
			}
			SelectedVideoTrack = TrackIndex;
			return true;
		}

		virtual bool SetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex, int32 FormatIndex) override
		{
			return FormatIndex == 0;
		}

		const FTimespan Duration = FTimespan::FromSeconds(10.0);
		const FIntPoint VideoDim = FIntPoint(64, 32);
		const float FrameRate = 30.0f;

	private:
		bool IsOpen() const
		{
			return (State == EMediaState::Stopped) || (State == EMediaState::Paused) || (State == EMediaState::Playing);
		}

		IMediaEventSink& EventSink;
		FGuid PluginGuid;
		FString Url;
		EMediaState State = EMediaState::Closed;
		TRangeSet<float> SupportedRates;
		float Rate = 0.0f;
		FTimespan Time;
		int32 SelectedVideoTrack = INDEX_NONE;
		bool bLooping = false;
	};

	/** Creates fake players for URLs with its scheme. */
	class FPlateFakeFactory : public IMediaPlayerFactory
	{
	public:
		explicit FPlateFakeFactory(const FString& InScheme)
			: Scheme(InScheme)
			, Guid(FGuid::NewGuid())
		{
			Platforms.Add(FString(FPlatformProperties::IniPlatformName()));
		}

		virtual bool CanPlayUrl(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url.StartsWith(Scheme);
		}

		virtual int32 GetPlayabilityConfidenceScore(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url.StartsWith(Scheme) ? 100 : 0;
		}

		virtual TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> CreatePlayer(IMediaEventSink& EventSink) override
		{
			TSharedRef<FPlateFakePlayer, ESPMode::ThreadSafe> NewPlayer = MakeShared<FPlateFakePlayer, ESPMode::ThreadSafe>(EventSink, Guid);
			LastPlayer = NewPlayer;
			++NumCreatedPlayers;
			return NewPlayer;
		}

		virtual FText GetDisplayName() const override { return FText::FromString(TEXT("MediaPlateTestFake")); }
		virtual FName GetPlayerName() const override { return FName(TEXT("MediaPlateTestFake")); }
		virtual FGuid GetPlayerPluginGUID() const override { return Guid; }
		virtual const TArray<FString>& GetSupportedPlatforms() const override { return Platforms; }
		virtual bool SupportsFeature(EMediaFeature Feature) const override { return false; }

		TWeakPtr<FPlateFakePlayer, ESPMode::ThreadSafe> LastPlayer;
		int32 NumCreatedPlayers = 0;

	private:
		FString Scheme;
		FGuid Guid;
		TArray<FString> Platforms;
	};

	/**
	 * A game world with one media plate whose player opens URLs of the test's scheme with a fake player. The engine does not
	 * tick while a test runs, so Tick runs the media module's clock stages and the plate tick: a test decides what happens
	 * in each frame. The media module is reached through its interface only, as the plate module does not link it.
	 * Undoes all of it when the scope ends.
	 */
	class FPlaybackPlate
	{
	public:
		FPlaybackPlate(FAutomationTestBase& InTest, const FString& InScheme)
			: Scheme(InScheme)
			, Factory(InScheme)
		{
			MediaModule = FModuleManager::LoadModulePtr<IMediaModule>("Media");
			if (!GEngine || !MediaModule)
			{
				InTest.AddError(TEXT("The engine or the Media module is not initialized."));
				return;
			}
			// Without shader compilation the plate material reports no texture parameters; that is not what these tests check.
			InTest.AddExpectedMessagePlain(TEXT("doesn't have any texture parameters"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

			// A lifecycle manager may defer opens, while these tests need the fake player as soon as Open returns.
			SavedLifecycleManager = MediaModule->GetPlayerLifecycleManagerDelegate();
			MediaModule->SetPlayerLifecycleManagerDelegate(nullptr);
			MediaModule->RegisterPlayerFactory(Factory);
			bFactoryRegistered = true;

			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			AMediaPlate* Plate = World->SpawnActor<AMediaPlate>();
			Component = Plate ? Plate->MediaPlateComponent.Get() : nullptr;
			Player = Component ? Component->GetMediaPlayer() : nullptr;
			if (!Component || !Player)
			{
				InTest.AddError(TEXT("Could not spawn a media plate with a component and a player."));
				return;
			}
		}

		~FPlaybackPlate()
		{
			if (Component)
			{
				Component->Close();
			}
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
			if (MediaModule)
			{
				if (bFactoryRegistered)
				{
					MediaModule->UnregisterPlayerFactory(Factory);
				}
				MediaModule->SetPlayerLifecycleManagerDelegate(SavedLifecycleManager);
			}
		}

		bool IsReady() const
		{
			return Component != nullptr && Player != nullptr;
		}

		FString Url(const TCHAR* InName) const
		{
			return Scheme + InName;
		}

		UStreamMediaSource* MakeSource(const FString& InUrl)
		{
			UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
			Source->StreamUrl = InUrl;
			KeptObjects.Emplace(Source);
			return Source;
		}

		UMediaPlaylist* MakePlaylist(TConstArrayView<FString> InUrls)
		{
			UMediaPlaylist* Playlist = NewObject<UMediaPlaylist>(GetTransientPackage());
			for (const FString& EntryUrl : InUrls)
			{
				Playlist->Add(MakeSource(EntryUrl));
			}
			KeptObjects.Emplace(Playlist);
			return Playlist;
		}

		/** Runs media frames, then ticks the plate once so it applies the intended playback state, then one more media frame. */
		void Tick(int32 InNumFrames = 2)
		{
			for (int32 Frame = 0; Frame < InNumFrames; ++Frame)
			{
				TickMedia();
			}
			Component->TickComponent(PlateTickSeconds, LEVELTICK_All, nullptr);
			TickMedia();
		}

		void TickMedia()
		{
			MediaModule->TickPreEngine();
			MediaModule->TickPostEngine();
			MediaModule->TickPostRender();
		}

		/** The fake player of the latest open, or null if nothing was opened. */
		TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake() const
		{
			return Factory.LastPlayer.Pin();
		}

		float LastRate() const
		{
			const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return (FakePlayer.IsValid() && FakePlayer->RateRequests.Num() > 0) ? FakePlayer->RateRequests.Last() : NAN;
		}

		bool HasSeekTo(const FTimespan& InTime) const
		{
			const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return FakePlayer.IsValid() && FakePlayer->SeekRequests.ContainsByPredicate([&InTime](const FTimespan& Seek)
			{
				return FMath::Abs((Seek - InTime).GetTicks()) <= 1;
			});
		}

		FString DescribeSeeks() const
		{
			FString Out;
			if (const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> FakePlayer = Fake())
			{
				for (const FTimespan& Seek : FakePlayer->SeekRequests)
				{
					Out += FString::Printf(TEXT("%.4f "), Seek.GetTotalSeconds());
				}
			}
			return Out;
		}

		const FString Scheme;
		FPlateFakeFactory Factory;
		UWorld* World = nullptr;
		UMediaPlateComponent* Component = nullptr;
		UMediaPlayer* Player = nullptr;

	private:
		IMediaModule* MediaModule = nullptr;
		IMediaPlayerLifecycleManagerDelegate* SavedLifecycleManager = nullptr;
		bool bFactoryRegistered = false;
		TArray<TStrongObjectPtr<UObject>> KeptObjects;
	};
}

// Open plays the first play list entry with the plate's options: preview environment, play on open, no metadata track.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackOpenTest, "Media.Plate.Contract.Playback.OpenPlaysFirstPlaylistEntry", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackOpenTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-open://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	const FString First = Plate.Url(TEXT("first"));
	Plate.Component->SelectMediaPlaylistAsset(Plate.MakePlaylist({ First, Plate.Url(TEXT("second")) }));
	Plate.Component->PlaylistIndex = 1;
	Plate.Component->Open();
	Plate.Tick();

	const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake = Plate.Fake();
	if (!TestTrue(TEXT("Open created a player for the play list"), Fake.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Only the first entry was opened"), Fake->OpenedUrls == TArray<FString>({ First }));
	TestEqual(TEXT("The media player plays the first entry"), Plate.Player->GetUrl(), First);
	TestTrue(TEXT("Play on open started the player"), Plate.Player->IsPlaying());
	TestEqual(TEXT("The player plays forwards at normal speed"), Plate.Player->GetRate(), 1.0f);

	const TOptional<FMediaPlayerOptions>& Options = Plate.Player->GetPlayerFacade()->ActivePlayerOptions;
	if (TestTrue(TEXT("The plate opened with player options"), Options.IsSet()))
	{
		const FVariant* Environment = Options->InternalCustomOptions.Find(MediaPlayerOptionValues::Environment());
		TestTrue(TEXT("The plate opens in the preview environment"), Environment != nullptr && Environment->GetValue<FName>() == MediaPlayerOptionValues::Environment_Preview());
		TestEqual(TEXT("The plate selects no metadata track"), Options->Tracks.Metadata, 0);
		TestTrue(TEXT("The plate passes its cache settings"), Options->InternalCustomOptions.Contains(MediaPlayerOptionValues::ImgMediaSmartCacheEnabled()));
	}
	return true;
}

// Without play on open, Open readies the media but leaves the player paused.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackNoPlayOnOpenTest, "Media.Plate.Contract.Playback.OpenWithoutPlayOnOpenStaysPaused", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackNoPlayOnOpenTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-paused://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->bPlayOnOpen = false;
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick(3);

	TestEqual(TEXT("The media is open"), Plate.Player->GetUrl(), Plate.Url(TEXT("clip")));
	TestEqual(TEXT("The plate intends rate 0"), Plate.Component->GetProxyRate(), 0.0f);
	TestFalse(TEXT("The player is not playing"), Plate.Player->IsPlaying());
	const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake = Plate.Fake();
	if (TestTrue(TEXT("The media was opened"), Fake.IsValid()))
	{
		TestFalse(TEXT("No rate other than 0 was asked for"), Fake->RateRequests.ContainsByPredicate([](float Rate) { return Rate != 0.0f; }));
	}

	// Play afterwards starts the player on the next tick.
	Plate.Component->Play();
	Plate.Tick();
	TestTrue(TEXT("Play starts the opened media"), Plate.Player->IsPlaying());
	TestEqual(TEXT("The player plays at normal speed"), Plate.LastRate(), 1.0f);
	return true;
}

// The start time is where playback begins when the media opens.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackStartTimeTest, "Media.Plate.Contract.Playback.StartTimeSeeksOnOpen", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackStartTimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-start://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->StartTime = 2.5f;
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	TestTrue(*FString::Printf(TEXT("The player seeks to the 2.5 s start time (seeks: %s)"), *Plate.DescribeSeeks()), Plate.HasSeekTo(FTimespan::FromSeconds(2.5)));
	TestTrue(TEXT("The player plays"), Plate.Player->IsPlaying());
	return true;
}

// Seek goes to the player; Rewind is a seek to zero; both fail when nothing is open.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackSeekTest, "Media.Plate.Contract.Playback.SeekAndRewindReachPlayer", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackSeekTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-seek://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	TestFalse(TEXT("Seek fails with no media"), Plate.Component->Seek(FTimespan::FromSeconds(1.0)));
	TestFalse(TEXT("Rewind fails with no media"), Plate.Component->Rewind());

	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	TestTrue(TEXT("Seek succeeds on open media"), Plate.Component->Seek(FTimespan::FromSeconds(3.0)));
	Plate.Tick();
	TestTrue(*FString::Printf(TEXT("The player seeked to 3 s (seeks: %s)"), *Plate.DescribeSeeks()), Plate.HasSeekTo(FTimespan::FromSeconds(3.0)));
	TestTrue(TEXT("Rewind succeeds on open media"), Plate.Component->Rewind());
	Plate.Tick();
	const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake = Plate.Fake();
	if (TestTrue(TEXT("The media was opened"), Fake.IsValid() && Fake->SeekRequests.Num() > 0))
	{
		TestEqual(TEXT("Rewind seeks to zero last"), Fake->SeekRequests.Last(), FTimespan::Zero());
	}
	return true;
}

// Next and Previous open the neighbour entry, play it and move the play list index.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackNextPreviousTest, "Media.Plate.Contract.Playback.NextAndPreviousOpenNeighbourEntries", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackNextPreviousTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-next://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	const FString A = Plate.Url(TEXT("a"));
	const FString B = Plate.Url(TEXT("b"));
	const FString C = Plate.Url(TEXT("c"));
	Plate.Component->SetLoop(false);
	Plate.Component->SelectMediaPlaylistAsset(Plate.MakePlaylist({ A, B, C }));
	Plate.Component->Open();
	Plate.Tick();

	TestTrue(TEXT("Next from the first entry plays something"), Plate.Component->Next());
	Plate.Tick();
	TestEqual(TEXT("Next moves to index 1"), Plate.Component->PlaylistIndex, 1);
	TestEqual(TEXT("Next opens the second entry"), Plate.Player->GetUrl(), B);
	TestTrue(TEXT("The second entry plays"), Plate.Player->IsPlaying());

	TestTrue(TEXT("Next from the second entry plays something"), Plate.Component->Next());
	Plate.Tick();
	TestEqual(TEXT("Next moves to index 2"), Plate.Component->PlaylistIndex, 2);
	TestEqual(TEXT("Next opens the third entry"), Plate.Player->GetUrl(), C);

	TestTrue(TEXT("Previous from the last entry plays something"), Plate.Component->Previous());
	Plate.Tick();
	TestEqual(TEXT("Previous moves back to index 1"), Plate.Component->PlaylistIndex, 1);
	TestEqual(TEXT("Previous opens the second entry"), Plate.Player->GetUrl(), B);
	return true;
}

// A looping play list goes from the last entry back to the first; the player itself does not loop the entry.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackPlaylistLoopTest, "Media.Plate.Contract.Playback.LoopingPlaylistWrapsToFirstEntry", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackPlaylistLoopTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-wrap://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	const FString A = Plate.Url(TEXT("a"));
	const FString B = Plate.Url(TEXT("b"));
	Plate.Component->SelectMediaPlaylistAsset(Plate.MakePlaylist({ A, B }));
	Plate.Component->SetLoop(true);
	Plate.Component->Open();
	Plate.Tick();
	TestTrue(TEXT("Next plays the second entry"), Plate.Component->Next());
	Plate.Tick();
	TestEqual(TEXT("The second entry is open"), Plate.Player->GetUrl(), B);
	TestFalse(TEXT("The player does not loop a play list entry"), Plate.Player->IsLooping());

	TestTrue(TEXT("Next on the last entry of a looping play list plays something"), Plate.Component->Next());
	Plate.Tick();
	TestEqual(TEXT("Next wraps to index 0"), Plate.Component->PlaylistIndex, 0);
	TestEqual(TEXT("Next wraps to the first entry"), Plate.Player->GetUrl(), A);
	TestTrue(TEXT("The first entry plays again"), Plate.Player->IsPlaying());
	return true;
}

// When an entry plays to its end, the plate plays the next entry; at the end of a non-looping list it stops.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackEndTest, "Media.Plate.Contract.Playback.EndOfMediaPlaysNextEntry", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackEndTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-end://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	const FString A = Plate.Url(TEXT("a"));
	const FString B = Plate.Url(TEXT("b"));
	Plate.Component->SetLoop(false);
	Plate.Component->SelectMediaPlaylistAsset(Plate.MakePlaylist({ A, B }));
	Plate.Component->Open();
	Plate.Tick();
	TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake = Plate.Fake();
	if (!TestTrue(TEXT("The first entry was opened"), Fake.IsValid()))
	{
		return false;
	}
	Fake->ReachEnd();
	Plate.Tick();
	TestEqual(TEXT("The end of the first entry opens the second"), Plate.Player->GetUrl(), B);
	TestEqual(TEXT("The play list index follows"), Plate.Component->PlaylistIndex, 1);
	TestTrue(TEXT("The second entry plays"), Plate.Player->IsPlaying());

	Fake = Plate.Fake();
	if (!TestTrue(TEXT("The second entry has a player"), Fake.IsValid()))
	{
		return false;
	}
	Fake->ReachEnd();
	Plate.Tick();
	TestEqual(TEXT("The end of the last entry keeps the last entry"), Plate.Player->GetUrl(), B);
	TestEqual(TEXT("The play list index stays on the last entry"), Plate.Component->PlaylistIndex, 1);
	TestFalse(TEXT("Nothing plays after the end of a non-looping list"), Plate.Player->IsPlaying());
	return true;
}

// A single source loops in the player when the plate loops, and stops looping when the plate stops looping.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackSingleLoopTest, "Media.Plate.Contract.Playback.SingleSourceLoopsInPlayer", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackSingleLoopTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-loop://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->SetLoop(true);
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	TestTrue(TEXT("The open media loops in the player"), Plate.Player->IsLooping());
	const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake = Plate.Fake();
	if (TestTrue(TEXT("The media was opened"), Fake.IsValid()))
	{
		Fake->ReachEnd();
		Plate.Tick();
		TestEqual(TEXT("A looping single source is not reopened at its end"), Fake->OpenedUrls.Num(), 1);
		TestEqual(TEXT("A looping single source keeps the plate on index 0"), Plate.Component->PlaylistIndex, 0);
	}
	Plate.Component->SetLoop(false);
	TestFalse(TEXT("Turning looping off reaches the open player"), Plate.Player->IsLooping());
	return true;
}

// Each plate tick applies the intended rate to the player: pause, play and a supported slower rate.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackRateTest, "Media.Plate.Contract.Playback.TickAppliesIntendedRate", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackRateTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-rate://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	if (!TestTrue(TEXT("The media plays after open"), Plate.Player->IsPlaying()))
	{
		return false;
	}

	Plate.Component->Pause();
	Plate.Tick();
	TestFalse(TEXT("Pause stops the player on the next tick"), Plate.Player->IsPlaying());
	TestEqual(TEXT("Pause asks the player for rate 0"), Plate.LastRate(), 0.0f);

	Plate.Component->SetProxyRate(0.5f);
	Plate.Tick();
	TestEqual(TEXT("A supported rate reaches the player"), Plate.Player->GetRate(), 0.5f);

	Plate.Component->PlayReverse();
	Plate.Tick();
	TestEqual(TEXT("Reverse play reaches the player"), Plate.Player->GetRate(), -1.0f);
	return true;
}

// A rate the player cannot play is replaced by normal speed rather than leaving the player stopped.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackUnsupportedRateTest, "Media.Plate.Contract.Playback.UnsupportedRateFallsBackToNormal", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackUnsupportedRateTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-badrate://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	Plate.Component->SetProxyRate(0.5f);
	Plate.Tick();

	Plate.Component->SetProxyRate(8.0f);
	Plate.Tick();
	TestEqual(TEXT("The plate replaces an unsupported rate with 1"), Plate.Component->GetProxyRate(), 1.0f);
	TestEqual(TEXT("The player plays at normal speed"), Plate.Player->GetRate(), 1.0f);
	const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake = Plate.Fake();
	if (TestTrue(TEXT("The media was opened"), Fake.IsValid()))
	{
		TestFalse(TEXT("The unsupported rate never reached the player"), Fake->RateRequests.Contains(8.0f));
	}
	return true;
}

// Close closes the player's media and the plate stops wanting to play.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaybackCloseTest, "Media.Plate.Contract.Playback.CloseReleasesMedia", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlatePlaybackCloseTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-close://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake = Plate.Fake();
	if (!TestTrue(TEXT("The media was opened"), Fake.IsValid()))
	{
		return false;
	}
	Plate.Component->Close();
	Plate.Tick();
	TestTrue(TEXT("The player has no media"), Plate.Player->GetUrl().IsEmpty());
	TestTrue(TEXT("The player is closed"), Plate.Player->IsClosed());
	TestTrue(TEXT("The plug-in player was closed or released"), !Plate.Fake().IsValid() || Fake->NumCloseCalls > 0);
	return true;
}

// Fast forward doubles the current forward rate and rewind doubles the current reverse rate.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateEventsRateStepTest, "Media.Plate.Contract.Events.ForwardAndReverseScaleRate", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlateEventsRateStepTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-ffwd://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	TestEqual(TEXT("Fast forward at rate 1 is rate 2"), UMediaPlateComponent::GetForwardRate(Plate.Player), 2.0f);

	Plate.Component->SwitchStates(EMediaPlateEventState::Forward);
	TestEqual(TEXT("The forward event asks for rate 2"), Plate.Component->GetProxyRate(), 2.0f);
	Plate.Tick();
	TestEqual(TEXT("The player plays at rate 2"), Plate.Player->GetRate(), 2.0f);

	Plate.Component->SwitchStates(EMediaPlateEventState::PlayReverse);
	Plate.Tick();
	TestEqual(TEXT("The play reverse event plays at -1"), Plate.Player->GetRate(), -1.0f);
	TestEqual(TEXT("Rewind at rate -1 is rate -2"), UMediaPlateComponent::GetReverseRate(Plate.Player), -2.0f);
	Plate.Component->SwitchStates(EMediaPlateEventState::Reverse);
	TestEqual(TEXT("The reverse event asks for rate -2"), Plate.Component->GetProxyRate(), -2.0f);
	Plate.Component->SwitchStates(EMediaPlateEventState::Pause);
	TestEqual(TEXT("The pause event asks for rate 0"), Plate.Component->GetProxyRate(), 0.0f);
	return true;
}

// Jump to end seeks to the duration, rewind to zero, and frame steps move one video frame from the current time.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateEventsSeekStatesTest, "Media.Plate.Contract.Events.JumpRewindAndFrameSteps", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlateEventsSeekStatesTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-steps://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->bPlayOnOpen = false;
	// A looping player wraps a seek to the end back to the start, so these steps use a plate that does not loop.
	Plate.Component->SetLoop(false);
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	const TSharedPtr<FPlateFakePlayer, ESPMode::ThreadSafe> Fake = Plate.Fake();
	if (!TestTrue(TEXT("The media was opened"), Fake.IsValid()))
	{
		return false;
	}

	Plate.Component->SwitchStates(EMediaPlateEventState::JumpToEnd);
	Plate.Tick();
	TestTrue(*FString::Printf(TEXT("Jump to end seeks to the 10 s duration (seeks: %s)"), *Plate.DescribeSeeks()), Plate.HasSeekTo(FTimespan::FromSeconds(10.0)));

	Plate.Component->Seek(FTimespan::FromSeconds(3.0));
	Plate.Tick();
	const FTimespan Before = Plate.Player->GetTime();
	TestEqual(TEXT("The player reports the seek time"), Before, FTimespan::FromSeconds(3.0));
	const FTimespan OneFrame = FTimespan::FromSeconds(1.0 / 30.0);
	Plate.Component->SwitchStates(EMediaPlateEventState::StepForward);
	Plate.Tick();
	TestTrue(*FString::Printf(TEXT("Step forward seeks one 30 fps frame ahead (seeks: %s)"), *Plate.DescribeSeeks()), Plate.HasSeekTo(Before + OneFrame));
	const FTimespan AfterStep = Plate.Player->GetTime();
	Plate.Component->SwitchStates(EMediaPlateEventState::StepBackward);
	Plate.Tick();
	TestTrue(*FString::Printf(TEXT("Step backward seeks one frame back (seeks: %s)"), *Plate.DescribeSeeks()), Plate.HasSeekTo(AfterStep - OneFrame));

	Plate.Component->SwitchStates(EMediaPlateEventState::Rewind);
	Plate.Tick();
	TestEqual(TEXT("The rewind event seeks to zero"), Fake->SeekRequests.Last(), FTimespan::Zero());
	return true;
}

// A media texture lent to Sequencer closes the plate's own playback and blocks Open and Play until it is given back.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateProxyTextureTest, "Media.Plate.Contract.Proxy.TextureProxyClosesPlateAndBlocksOpen", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlateProxyTextureTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-proxy://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	TestTrue(TEXT("Open is allowed before any proxy"), Plate.Component->IsEventStateChangeAllowed(EMediaPlateEventState::Open));

	UMediaTexture* Texture = Plate.Component->ProxyGetMediaTexture(0, 0);
	TestTrue(TEXT("The proxy gets the plate's first texture"), Texture != nullptr && Texture == Plate.Component->GetMediaTexture(0));
	TestFalse(TEXT("Lending the texture closes the plate's playback"), Plate.Component->IsMediaPlatePlaying());
	TestTrue(TEXT("The plate's player is closed"), Plate.Player->GetUrl().IsEmpty());
	TestFalse(TEXT("Open is blocked while the texture is lent"), Plate.Component->IsEventStateChangeAllowed(EMediaPlateEventState::Open));
	TestFalse(TEXT("Play is blocked while the texture is lent"), Plate.Component->IsEventStateChangeAllowed(EMediaPlateEventState::Play));
	TestTrue(TEXT("Pause stays allowed"), Plate.Component->IsEventStateChangeAllowed(EMediaPlateEventState::Pause));

	// A second borrower of the same texture keeps it lent until both give it back.
	Plate.Component->ProxyGetMediaTexture(1, 0);
	Plate.Component->ProxyReleaseMediaTexture(0, 0);
	TestFalse(TEXT("Open stays blocked while one borrower remains"), Plate.Component->IsEventStateChangeAllowed(EMediaPlateEventState::Open));
	Plate.Component->ProxyReleaseMediaTexture(1, 0);
	TestTrue(TEXT("Open is allowed again once every borrower gave the texture back"), Plate.Component->IsEventStateChangeAllowed(EMediaPlateEventState::Open));

	// A texture index the plate does not have gives nothing and lends nothing.
	AddExpectedMessagePlain(TEXT("does not support texture index"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	TestNull(TEXT("An unknown texture index gives no texture"), Plate.Component->ProxyGetMediaTexture(0, 7));
	TestTrue(TEXT("An unknown texture index lends nothing"), Plate.Component->IsEventStateChangeAllowed(EMediaPlateEventState::Open));
	return true;
}

// With automatic aspect ratio the plate takes the ratio of the video track; with it off, or with plane-independent
// mip and tile selection, the proxy call is done at once and leaves the ratio alone.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateProxyAspectRatioTest, "Media.Plate.Contract.Proxy.AspectRatioFromVideoTrack", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlateProxyAspectRatioTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-aspect://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	Plate.Component->SetAspectRatio(1.0f);
	TestFalse(TEXT("A plate with automatic ratio waits for an open player"), Plate.Component->ProxySetAspectRatio(Plate.Player));
	TestFalse(TEXT("A plate with automatic ratio waits for a player"), Plate.Component->ProxySetAspectRatio(nullptr));

	Plate.Component->bPlayOnOpen = false;
	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	Plate.Tick();
	TestEqual(TEXT("Once open, the plate takes the 2:1 ratio of the video on its own"), Plate.Component->GetAspectRatio(), 2.0f, 1.0e-4f);
	Plate.Component->SetAspectRatio(1.0f);
	TestTrue(TEXT("The open player gives a ratio"), Plate.Component->ProxySetAspectRatio(Plate.Player));
	TestEqual(TEXT("The 64x32 video gives a 2:1 plate"), Plate.Component->GetAspectRatio(), 2.0f, 1.0e-4f);

	Plate.Component->SetAspectRatio(1.0f);
	Plate.Component->SetIsAspectRatioAuto(false);
	TestTrue(TEXT("Without automatic ratio the call is done"), Plate.Component->ProxySetAspectRatio(Plate.Player));
	TestEqual(TEXT("Without automatic ratio the ratio is kept"), Plate.Component->GetAspectRatio(), 1.0f, 1.0e-4f);

#if WITH_EDITOR
	// The mip and tile selection setter is editor only.
	Plate.Component->SetIsAspectRatioAuto(true);
	Plate.Component->SetVisibleMipsTilesCalculations(EMediaTextureVisibleMipsTiles::None);
	TestTrue(TEXT("The mip and tile selection is stored"), Plate.Component->GetVisibleMipsTilesCalculations() == EMediaTextureVisibleMipsTiles::None);
	TestTrue(TEXT("Without plane mip selection the call is done"), Plate.Component->ProxySetAspectRatio(Plate.Player));
	TestEqual(TEXT("Without plane mip selection the ratio is kept"), Plate.Component->GetAspectRatio(), 1.0f, 1.0e-4f);
#endif
	return true;
}

// A hidden plate does not let Sequencer control it and defers Open until it is visible.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateProxyHiddenTest, "Media.Plate.Contract.Proxy.HiddenPlateRefusesControlAndDefersOpen", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlateProxyHiddenTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-hidden://"));
	if (!Plate.IsReady() || !TestNotNull(TEXT("The plate has a mesh"), Plate.Component->StaticMeshComponent.Get()))
	{
		return false;
	}
	TestTrue(TEXT("A visible plate allows external control"), Plate.Component->IsExternalControlAllowed());
	Plate.Component->StaticMeshComponent->SetVisibility(false);
	TestFalse(TEXT("A hidden plate refuses external control"), Plate.Component->IsExternalControlAllowed());

	Plate.Component->SelectMediaSourceAsset(Plate.MakeSource(Plate.Url(TEXT("clip"))));
	Plate.Component->Open();
	TestTrue(TEXT("A hidden plate still records the wish to play"), Plate.Component->IsMediaPlatePlaying());
	TestTrue(TEXT("A hidden plate plays when it becomes visible"), Plate.Component->GetWantsToPlayWhenVisible());
	TestEqual(TEXT("A hidden plate opens nothing"), Plate.Factory.NumCreatedPlayers, 0);
	TestTrue(TEXT("The player has no media"), Plate.Player->GetUrl().IsEmpty());
	return true;
}

// The number of textures sets how many distinct media textures the plate offers; extra indices give nothing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateTexturesCountTest, "Media.Plate.Contract.Textures.NumberOfTexturesResizes", UE::MediaPlate::PlaybackTests::TestFlags)
bool FMediaPlateTexturesCountTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaPlate::PlaybackTests;
	FPlaybackPlate Plate(*this, TEXT("plate-textures://"));
	if (!Plate.IsReady())
	{
		return false;
	}
	UMediaTexture* First = Plate.Component->GetMediaTexture(0);
	TestNotNull(TEXT("A new plate has one texture"), First);

	Plate.Component->SetNumberOfTextures(3);
	UMediaTexture* Second = Plate.Component->GetMediaTexture(1);
	UMediaTexture* Third = Plate.Component->GetMediaTexture(2);
	TestTrue(TEXT("Growing keeps the first texture"), Plate.Component->GetMediaTexture(0) == First);
	TestTrue(TEXT("Growing adds a second texture"), Second != nullptr && Second != First);
	TestTrue(TEXT("Growing adds a third texture"), Third != nullptr && Third != Second && Third != First);
	TestTrue(TEXT("The plate owns the new textures"), Second != nullptr && Second->GetOuter() == Plate.Component);

	AddExpectedMessagePlain(TEXT("does not support texture index"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	Plate.Component->SetNumberOfTextures(1);
	TestTrue(TEXT("Shrinking keeps the first texture"), Plate.Component->GetMediaTexture(0) == First);
	TestNull(TEXT("Shrinking removes the extra textures"), Plate.Component->GetMediaTexture(2));
	TestNull(TEXT("A negative index gives no texture"), Plate.Component->GetMediaTexture(-1));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
