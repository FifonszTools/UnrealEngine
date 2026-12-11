// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Async.h"
#include "CoreGlobals.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformAtomics.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTLS.h"
#include "IMediaCache.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaModule.h"
#include "IMediaPlayer.h"
#include "IMediaPlayerFactory.h"
#include "IMediaTextureSample.h"
#include "IMediaTracks.h"
#include "IMediaView.h"
#include "Math/Color.h"
#include "Math/RangeSet.h"
#include "MediaMovieStreamer.h"
#include "MediaPlayer.h"
#include "MediaPlayerFacade.h"
#include "MediaSamples.h"
#include "MediaSoundComponent.h"
#include "MediaTexture.h"
#include "Misc/App.h"
#include "Misc/Guid.h"
#include "Modules/ModuleManager.h"
#include "RenderingThread.h"
#include "StreamMediaSource.h"
#include "Templates/Function.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

// FMediaMovieStreamer's detached hold (IGameMoviePlayer::SetDetachedBackgroundPresent): the movie's thread updates only the
// streamer's player, texture and sound component while the game thread runs the engine loop and its global media clock.
// The movie player's own side (granting the hold, presenting, travel) is not covered.
namespace UE::MediaMovieStreamer::Tests::DetachedHold
{
	/** No real player plug-in accepts this scheme, so only the fake factory can open it. */
	const FString FakeUrl(TEXT("mediamoviestreamerholdtest://clip"));
	const FName FakePlayerName(TEXT("MediaMovieStreamerHoldTestPlayer"));

	/** A solid frame in a CPU buffer. */
	class FFakeVideoSample : public IMediaTextureSample
	{
	public:

		FFakeVideoSample(const FIntPoint& InDim, const FTimespan& InTime, const FTimespan& InDuration)
			: Dim(InDim)
			, Time(InTime)
			, Duration(InDuration)
		{
			Pixels.Init(FColor::Red, InDim.X * InDim.Y);
		}

		virtual const void* GetBuffer() override { return Pixels.GetData(); }
		virtual FIntPoint GetDim() const override { return Dim; }
		virtual FTimespan GetDuration() const override { return Duration; }
		virtual EMediaTextureSampleFormat GetFormat() const override { return EMediaTextureSampleFormat::CharBGRA; }
		virtual FIntPoint GetOutputDim() const override { return Dim; }
		virtual uint32 GetStride() const override { return Dim.X * sizeof(FColor); }
		virtual FRHITexture* GetTexture() const override { return nullptr; }
		virtual FMediaTimeStamp GetTime() const override { return FMediaTimeStamp(Time); }
		virtual bool IsCacheable() const override { return false; }
		virtual bool IsOutputSrgb() const override { return true; }

	private:

		TArray<FColor> Pixels;
		FIntPoint Dim;
		FTimespan Time;
		FTimespan Duration;
	};

	/**
	 * A player that opens the fake URL, delivers the frames it is given and counts how often it is asked for its time. With
	 * V2 timing it is paused and accepts a block on range, so the facade delivers the frame in that range. It allows
	 * shutdown on close, as ElectraPlayer does after an error.
	 */
	class FFakeHoldPlayer
		: public IMediaPlayer
		, public IMediaCache
		, public IMediaControls
		, public IMediaTracks
		, public IMediaView
	{
	public:

		FFakeHoldPlayer(IMediaEventSink& InEventSink, const FGuid& InPluginGuid, bool bInUsePlaybackTimingV2)
			: EventSink(InEventSink)
			, PluginGuid(InPluginGuid)
			, bUsePlaybackTimingV2(bInUsePlaybackTimingV2)
		{
		}

		void AddVideoFrame(const FIntPoint& InDim, const FTimespan& InTime, const FTimespan& InDuration)
		{
			Samples.AddVideo(MakeShared<FFakeVideoSample, ESPMode::ThreadSafe>(InDim, InTime, InDuration));
		}

		/** Fails the open asynchronously, as ElectraPlayer does when it can't read the media. */
		void FailOpen()
		{
			Url.Empty();
			EventSink.ReceiveMediaEvent(EMediaEvent::MediaOpenFailed);
			EventSink.ReceiveMediaEvent(EMediaEvent::MediaClosed);
		}

		using IMediaPlayer::Open;

		virtual void Close() override
		{
			if (!Url.IsEmpty())
			{
				Url.Empty();
				EventSink.ReceiveMediaEvent(EMediaEvent::MediaClosed);
			}
		}

		virtual IMediaCache& GetCache() override { return *this; }
		virtual IMediaControls& GetControls() override { return *this; }
		virtual FString GetInfo() const override { return FString(); }
		virtual FGuid GetPlayerPluginGUID() const override { return PluginGuid; }
		virtual IMediaSamples& GetSamples() override { return Samples; }
		virtual IMediaTracks& GetTracks() override { return *this; }
		virtual FString GetUrl() const override { return Url; }
		virtual IMediaView& GetView() override { return *this; }

		virtual bool Open(const FString& InUrl, const IMediaOptions* Options) override
		{
			Url = InUrl;
			EventSink.ReceiveMediaEvent(EMediaEvent::TracksChanged);
			EventSink.ReceiveMediaEvent(EMediaEvent::MediaOpened);
			return true;
		}

		virtual bool Open(const TSharedRef<FArchive, ESPMode::ThreadSafe>& Archive, const FString& OriginalUrl, const IMediaOptions* Options) override
		{
			return false;
		}

		virtual bool GetPlayerFeatureFlag(EFeatureFlag Flag) const override
		{
			return (Flag == EFeatureFlag::UsePlaybackTimingV2 && bUsePlaybackTimingV2) || Flag == EFeatureFlag::AllowShutdownOnClose;
		}

		virtual bool CanControl(EMediaControl Control) const override
		{
			return Control == EMediaControl::BlockOnFetch && bUsePlaybackTimingV2;
		}

		virtual FTimespan GetDuration() const override { return FTimespan::FromSeconds(10.0); }
		virtual float GetRate() const override { return 0.0f; }

		virtual EMediaState GetState() const override
		{
			return Url.IsEmpty() ? EMediaState::Closed : (bUsePlaybackTimingV2 ? EMediaState::Paused : EMediaState::Stopped);
		}

		virtual EMediaStatus GetStatus() const override { return EMediaStatus::None; }
		virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning Thinning) const override { return TRangeSet<float>(); }

		virtual FTimespan GetTime() const override
		{
			++NumGetTimeCalls;
			return FTimespan::Zero();
		}

		virtual bool IsLooping() const override { return false; }
		virtual bool Seek(const FTimespan& Time) override { return false; }
		virtual bool SetLooping(bool Looping) override { return false; }
		virtual bool SetRate(float Rate) override { return false; }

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

		/** Read and written from the game thread and the hold's worker, never at the same time: the tests join it. */
		mutable int32 NumGetTimeCalls = 0;

	private:

		IMediaEventSink& EventSink;
		FGuid PluginGuid;
		bool bUsePlaybackTimingV2;
		FMediaSamples Samples;
		FString Url;
	};

	/** Creates FFakeHoldPlayer for FakeUrl and refuses everything else. Keeps the last player it created. */
	class FFakeHoldPlayerFactory : public IMediaPlayerFactory
	{
	public:

		explicit FFakeHoldPlayerFactory(bool bInUsePlaybackTimingV2)
			: Guid(FGuid::NewGuid())
			, bUsePlaybackTimingV2(bInUsePlaybackTimingV2)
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
			LastPlayer = MakeShared<FFakeHoldPlayer, ESPMode::ThreadSafe>(EventSink, Guid, bUsePlaybackTimingV2);
			return LastPlayer;
		}

		virtual FText GetDisplayName() const override { return FText::FromName(FakePlayerName); }
		virtual FName GetPlayerName() const override { return FakePlayerName; }
		virtual FGuid GetPlayerPluginGUID() const override { return Guid; }
		virtual const TArray<FString>& GetSupportedPlatforms() const override { return Platforms; }
		virtual bool SupportsFeature(EMediaFeature Feature) const override { return false; }

		TSharedPtr<FFakeHoldPlayer, ESPMode::ThreadSafe> LastPlayer;

	private:

		FGuid Guid;
		bool bUsePlaybackTimingV2;
		TArray<FString> Platforms;
	};

	/**
	 * Takes each open and submits it when asked, as a game's lifecycle manager does (one that declines an open hears no more
	 * about that player), and records on which thread a player's destroy reached it.
	 */
	class FRecordingLifecycleManager : public IMediaPlayerLifecycleManagerDelegate
	{
	public:

		virtual bool OnMediaPlayerOpen(IControlRef InControl, IOpenRequestRef InOpenRequest) override
		{
			Control = InControl;
			OpenRequest = InOpenRequest;
			return true;
		}

		bool Submit()
		{
			return Control.IsValid() && Control->SubmitOpenRequest(MoveTemp(OpenRequest));
		}

		virtual void OnMediaPlayerCreated(IControlRef InControl) override {}
		virtual void OnMediaPlayerCreateFailed(IControlRef InControl) override {}
		virtual void OnMediaPlayerClosed(IControlRef InControl) override {}

		virtual void OnMediaPlayerDestroyed(IControlRef InControl) override
		{
			++NumDestroyed;
			bDestroyedOnGameThread = IsInGameThread();
		}

		virtual void OnMediaPlayerResourcesReleased(IControlRef InControl, uint32 InResourceFlags) override {}

		int32 NumDestroyed = 0;
		bool bDestroyedOnGameThread = false;

	private:

		IControlRef Control;
		IOpenRequestRef OpenRequest;
	};

	/** Registers the fake factory and opens a UMediaPlayer on the fake URL; tears both down in the right order. */
	class FOpenFakePlayer
	{
	public:

		FOpenFakePlayer(FAutomationTestBase& InTest, bool bInUsePlaybackTimingV2, FRecordingLifecycleManager* InLifecycleManager = nullptr)
			: MediaModule(FModuleManager::LoadModulePtr<IMediaModule>("Media"))
			, Factory(bInUsePlaybackTimingV2)
		{
			if (MediaModule == nullptr)
			{
				InTest.AddError(TEXT("The Media module is not loaded."));
				return;
			}

			// A project's lifecycle manager may defer the open, and the close test installs its own.
			if (MediaModule->GetPlayerLifecycleManagerDelegate() != nullptr)
			{
				InTest.AddInfo(TEXT("A media player lifecycle manager is installed: skipped."));
				MediaModule = nullptr;
				bSkipped = true;
				return;
			}

			// The facade reports a player to the lifecycle manager installed when it opens.
			if (InLifecycleManager != nullptr)
			{
				MediaModule->SetPlayerLifecycleManagerDelegate(InLifecycleManager);
				bInstalledLifecycleManager = true;
			}

			MediaModule->RegisterPlayerFactory(Factory);
			MediaPlayer.Reset(NewObject<UMediaPlayer>(GetTransientPackage()));
			UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
			Source->StreamUrl = FakeUrl;
			const bool bOpened = MediaPlayer->OpenSource(Source) && (InLifecycleManager == nullptr || InLifecycleManager->Submit());
			if (!bOpened || !Factory.LastPlayer.IsValid())
			{
				InTest.AddError(TEXT("The fake player did not open the fake URL."));
				return;
			}
			bIsOpen = true;
		}

		~FOpenFakePlayer()
		{
			if (MediaModule == nullptr)
			{
				return;
			}

			if (MediaPlayer.IsValid())
			{
				MediaPlayer->CleanUpBeforeDestroy();
				MediaPlayer->MarkAsGarbage();
			}
			MediaModule->UnregisterPlayerFactory(Factory);
			if (bInstalledLifecycleManager)
			{
				MediaModule->SetPlayerLifecycleManagerDelegate(nullptr);
			}
		}

		IMediaModule* MediaModule;
		FFakeHoldPlayerFactory Factory;
		TStrongObjectPtr<UMediaPlayer> MediaPlayer;
		bool bIsOpen = false;
		bool bSkipped = false;
		bool bInstalledLifecycleManager = false;
	};

	/** The streamer set up as a game sets it up for a detached hold, holding the media until destroyed. */
	class FHeldStreamer
	{
	public:

		FHeldStreamer(UMediaPlayer* InPlayer, UMediaTexture* InTexture, UMediaSoundComponent* InSoundComponent)
		{
			Streamer.SetIsMediaControlledExternally(true);
			Streamer.SetMediaPlayer(InPlayer);
			Streamer.SetMediaTexture(InTexture);
			Streamer.SetMediaSoundComponent(InSoundComponent);
			bInitialized = Streamer.Init(TArray<FString>(), MT_Normal);
			bHolding = bInitialized && Streamer.SupportsDetachedHold() && Streamer.BeginDetachedHold();
		}

		~FHeldStreamer()
		{
			EndHold();
			Streamer.SetMediaPlayer(nullptr);
			Streamer.SetMediaTexture(nullptr);
			Streamer.SetMediaSoundComponent(nullptr);
		}

		/**
		 * Movie frames, as the movie player's loading thread runs them during the hold: on another thread, which registers as
		 * the Slate loading thread as FSlateLoadingThreadTask does. Returns once they are done.
		 */
		void TickOnMovieThread(int32 InNumFrames)
		{
			Async(EAsyncExecution::Thread, [this, InNumFrames]()
			{
				check(!IsInGameThread());
				const uint32 ThreadId = FPlatformTLS::GetCurrentThreadId();
				bRegisteredAsSlateLoadingThread = FPlatformAtomics::InterlockedCompareExchange((int32*)&GSlateLoadingThreadId, ThreadId, 0) == 0;
				{
					FTaskTagScope Scope(ETaskTag::ESlateThread);
					for (int32 Frame = 0; Frame < InNumFrames; ++Frame)
					{
						Streamer.TickPreEngine();
						Streamer.TickPostEngine();
						Streamer.TickPostRender();
					}
				}
				if (bRegisteredAsSlateLoadingThread)
				{
					FPlatformAtomics::InterlockedCompareExchange((int32*)&GSlateLoadingThreadId, 0, ThreadId);
				}
			}).Wait();
		}

		/** Whether the last TickOnMovieThread could register as the Slate loading thread (none other was registered). */
		bool bRegisteredAsSlateLoadingThread = false;

		/** The movie ends: the movie player cleans up the streamer on the game thread. */
		void EndHold()
		{
			if (bHolding)
			{
				Streamer.Cleanup();
				bHolding = false;
			}
		}

		FMediaMovieStreamer Streamer;
		bool bInitialized = false;
		bool bHolding = false;
	};

	/** One engine frame of the global clock, as the engine loop runs it while the movie holds. */
	void TickGlobalClock(IMediaModule& InMediaModule)
	{
		InMediaModule.TickPreEngine();
		InMediaModule.TickPostEngine();
		InMediaModule.TickPostRender();
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaMovieStreamerDetachedHoldTextureTest, "System.Plugins.MediaMovieStreamer.DetachedHold.Texture", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMediaMovieStreamerDetachedHoldTextureTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaMovieStreamer::Tests::DetachedHold;

	if (!FPlatformProcess::SupportsMultithreading())
	{
		AddInfo(TEXT("No multithreading: there is no movie thread."));
		return true;
	}

	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Rendering is off: a media texture renders no frames to check."));
		return true;
	}

	FOpenFakePlayer Open(*this, /*bInUsePlaybackTimingV2*/ true);
	if (!Open.bIsOpen)
	{
		return Open.bSkipped;
	}
	UMediaPlayer* MediaPlayer = Open.MediaPlayer.Get();
	FFakeHoldPlayer& FakePlayer = *Open.Factory.LastPlayer;
	const FTimespan FrameDuration = FTimespan::FromSeconds(1.0 / 30.0);

	TStrongObjectPtr<UMediaTexture> MediaTexture(NewObject<UMediaTexture>(GetTransientPackage()));
	MediaTexture->SetMediaPlayer(MediaPlayer);
	MediaTexture->UpdateResource();

	// Before the movie: the engine loop's global clock brings the texture its player's frame. The size reaches the texture
	// from the render thread, so a second frame reads it.
	auto ShowFrame = [&FakePlayer, MediaPlayer, FrameDuration](int32 InIndex, const FIntPoint& InDim)
	{
		MediaPlayer->SetBlockOnTimeRange(TRange<FTimespan>(FrameDuration * InIndex, FrameDuration * (InIndex + 1)));
		FakePlayer.AddVideoFrame(InDim, FrameDuration * InIndex, FrameDuration);
	};
	auto TickEngine = [&Open]()
	{
		for (int32 Frame = 0; Frame < 2; ++Frame)
		{
			TickGlobalClock(*Open.MediaModule);
			FlushRenderingCommands();
		}
	};
	ShowFrame(0, FIntPoint(64, 32));
	TickEngine();
	TestEqual(TEXT("Before the hold, the global clock brings the texture its player's frame"), MediaTexture->GetSurfaceWidth(), 64.0f);

	{
		FHeldStreamer Held(MediaPlayer, MediaTexture.Get(), nullptr);
		TestTrue(TEXT("The streamer grants the detached hold"), Held.bHolding);
		if (!Held.bHolding)
		{
			MediaTexture->SetMediaPlayer(nullptr);
			return false;
		}

		// The engine loop keeps running during the hold, and its global clock must not update the held media.
		ShowFrame(1, FIntPoint(128, 64));
		TickEngine();
		TestEqual(TEXT("During the hold, the global clock does not bring the texture a frame"), MediaTexture->GetSurfaceWidth(), 64.0f);

		Held.TickOnMovieThread(2);
		FlushRenderingCommands();
		TestEqual(TEXT("During the hold, the movie's thread brings the texture its player's frame (width)"), MediaTexture->GetSurfaceWidth(), 128.0f);
		TestEqual(TEXT("During the hold, the movie's thread brings the texture its player's frame (height)"), MediaTexture->GetSurfaceHeight(), 64.0f);

		// Game code attaching the texture to its player again, or recreating its resource, must not put it back on a clock.
		MediaTexture->SetMediaPlayer(MediaPlayer);
		MediaTexture->UpdateResource();
		ShowFrame(2, FIntPoint(256, 128));
		TickEngine();
		TestNotEqual(TEXT("Attaching the player again during the hold does not put the texture back on the global clock"), MediaTexture->GetSurfaceWidth(), 256.0f);
		Held.TickOnMovieThread(2);
		FlushRenderingCommands();
		TestEqual(TEXT("The movie's thread still updates the texture after it was attached again"), MediaTexture->GetSurfaceWidth(), 256.0f);
	}

	// The movie ended: the engine loop updates the media again.
	ShowFrame(3, FIntPoint(512, 256));
	TickEngine();
	TestEqual(TEXT("After the hold, the global clock brings the texture its player's frame (width)"), MediaTexture->GetSurfaceWidth(), 512.0f);
	TestEqual(TEXT("After the hold, the global clock brings the texture its player's frame (height)"), MediaTexture->GetSurfaceHeight(), 256.0f);

	MediaTexture->SetMediaPlayer(nullptr);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaMovieStreamerDetachedHoldSoundComponentTest, "System.Plugins.MediaMovieStreamer.DetachedHold.SoundComponent", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)


bool FMediaMovieStreamerDetachedHoldSoundComponentTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaMovieStreamer::Tests::DetachedHold;

	if (!FPlatformProcess::SupportsMultithreading())
	{
		AddInfo(TEXT("No multithreading: there is no movie thread."));
		return true;
	}

	// A V1 player: its facade asks it for the time, so each UpdatePlayer of the sound component reads the player's time once,
	// as does the facade's input tick. No world or audio device is needed.
	FOpenFakePlayer Open(*this, /*bInUsePlaybackTimingV2*/ false);
	if (!Open.bIsOpen)
	{
		return Open.bSkipped;
	}
	UMediaPlayer* MediaPlayer = Open.MediaPlayer.Get();
	FFakeHoldPlayer& FakePlayer = *Open.Factory.LastPlayer;
	IMediaModule& MediaModule = *Open.MediaModule;

	auto CountTimeReads = [&FakePlayer](TFunctionRef<void()> InTick)
	{
		const int32 Before = FakePlayer.NumGetTimeCalls;
		InTick();
		return FakePlayer.NumGetTimeCalls - Before;
	};
	auto TickEngine = [&MediaModule]() { TickGlobalClock(MediaModule); };

	// Not registered, so it doesn't tick itself: its clock sink updates it, as the streamer requires for a hold.
	TStrongObjectPtr<UMediaSoundComponent> SoundComponent(NewObject<UMediaSoundComponent>(GetTransientPackage()));
	SoundComponent->SetMediaPlayer(MediaPlayer);
	const int32 PlayerOnly = CountTimeReads(TickEngine);
	SoundComponent->AddClockSink();
	const int32 GlobalBefore = CountTimeReads(TickEngine);
	TestEqual(TEXT("Before the hold, the global clock updates the sound component, which reads its player's time"), GlobalBefore, PlayerOnly + 1);

	{
		// The streamer refuses a hold without a texture.
		TStrongObjectPtr<UMediaTexture> MediaTexture(NewObject<UMediaTexture>(GetTransientPackage()));
		FHeldStreamer Held(MediaPlayer, MediaTexture.Get(), SoundComponent.Get());
		TestTrue(TEXT("The streamer grants the detached hold"), Held.bHolding);
		if (!Held.bHolding)
		{
			SoundComponent->SetMediaPlayer(nullptr);
			return false;
		}

		TestEqual(TEXT("During the hold, the global clock updates neither the player nor the sound component"), CountTimeReads(TickEngine), 0);
		TestEqual(TEXT("During the hold, the movie's thread updates the player and the sound component as the global clock did"),
			CountTimeReads([&Held]() { Held.TickOnMovieThread(1); }), GlobalBefore);

		SoundComponent->SetMediaPlayer(MediaPlayer);
		TestEqual(TEXT("Attaching the player again during the hold does not put the sound component back on the global clock"), CountTimeReads(TickEngine), 0);
	}

	TestEqual(TEXT("After the hold, the global clock updates the player and the sound component again"), CountTimeReads(TickEngine), GlobalBefore);

	SoundComponent->RemoveClockSink();
	SoundComponent->SetMediaPlayer(nullptr);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaMovieStreamerDetachedHoldOpenFailureTest, "System.Plugins.MediaMovieStreamer.DetachedHold.OpenFailureDuringHold", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)


bool FMediaMovieStreamerDetachedHoldOpenFailureTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaMovieStreamer::Tests::DetachedHold;

	if (!FPlatformProcess::SupportsMultithreading())
	{
		AddInfo(TEXT("No multithreading: there is no movie thread."));
		return true;
	}

	FRecordingLifecycleManager LifecycleManager;
	FOpenFakePlayer Open(*this, /*bInUsePlaybackTimingV2*/ true, &LifecycleManager);
	if (!Open.bIsOpen)
	{
		return Open.bSkipped;
	}
	UMediaPlayer* MediaPlayer = Open.MediaPlayer.Get();
	FFakeHoldPlayer& FakePlayer = *Open.Factory.LastPlayer;

	// The streamer asks for the player's events to fire on any thread when they must arrive during the hold.
	MediaPlayer->GetPlayerFacade()->SetAreEventsSafeForAnyThread(true);

	TStrongObjectPtr<UMediaTexture> MediaTexture(NewObject<UMediaTexture>(GetTransientPackage()));
	MediaTexture->SetMediaPlayer(MediaPlayer);
	MediaTexture->UpdateResource();

	{
		FHeldStreamer Held(MediaPlayer, MediaTexture.Get(), nullptr);
		TestTrue(TEXT("The streamer grants the detached hold"), Held.bHolding);
		if (!Held.bHolding)
		{
			MediaTexture->SetMediaPlayer(nullptr);
			return false;
		}

		// The open fails while the movie plays, as an asynchronous ElectraPlayer open failure arrives: the movie's thread
		// handles MediaOpenFailed and MediaClosed, and the player allows shutting down on close.
		FakePlayer.FailOpen();
		Held.TickOnMovieThread(1);
		TestEqual(TEXT("A player that fails during the hold is not destroyed on the movie's thread"), LifecycleManager.NumDestroyed, 0);
	}

	// After the movie, the engine loop updates the player again, and its first frame destroys the player on the game thread.
	TickGlobalClock(*Open.MediaModule);
	TestEqual(TEXT("The game thread's next frame destroys the player that failed during the hold"), LifecycleManager.NumDestroyed, 1);
	TestTrue(TEXT("The player that failed during the hold is destroyed on the game thread"), LifecycleManager.bDestroyedOnGameThread);

	MediaPlayer->Close();
	TestEqual(TEXT("Closing the player afterwards does not destroy it again"), LifecycleManager.NumDestroyed, 1);

	MediaTexture->SetMediaPlayer(nullptr);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
