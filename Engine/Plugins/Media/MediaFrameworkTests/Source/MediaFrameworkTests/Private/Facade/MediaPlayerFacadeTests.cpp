// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaPlayer.h"
#include "IMediaTextureSample.h"
#include "IMediaTimeSource.h"
#include "Math/Color.h"
#include "Math/Range.h"
#include "Math/RangeSet.h"
#include "MediaPlayer.h"
#include "MediaPlayerFacade.h"
#include "MediaPlayerTestEventRecorder.h"
#include "MediaPlayerTestFakes.h"
#include "MediaSampleQueue.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/UObjectGlobals.h"

namespace UE::MediaFrameworkTests::Facade
{
	using namespace UE::MediaTestSupport;

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
	const FTimespan FrameDuration = FTimespan::FromSeconds(1.0 / 30.0);

	/** The fake player with the extra control these tests need: late frames while the facade blocks, refused seeks, and separate rate sets per thinning mode. */
	class FScriptedPlayer : public FFakeMediaPlayer
	{
	public:
		FScriptedPlayer(IMediaEventSink& InEventSink, const FGuid& InPluginGuid, const FFakePlayerConfig& InConfig)
			: FFakeMediaPlayer(InEventSink, InPluginGuid, InConfig)
		{
		}

		/** Delivers a frame at LateFrameTime on the given blocking tick, as a decoder that is behind does. */
		TOptional<FTimespan> LateFrameTime;
		int32 LateFrameOnBlockingTick = 3;
		int32 NumBlockingTicksForLateFrame = 0;

		bool bRejectSeeks = false;
		TArray<TOptional<int32>> SeekSequenceIndices;

		TOptional<TRangeSet<float>> ThinnedRates;
		TOptional<TRangeSet<float>> UnthinnedRates;

		virtual void TickInput(FTimespan DeltaTime, FTimespan Timecode) override
		{
			FFakeMediaPlayer::TickInput(DeltaTime, Timecode);
			if ((Timecode == FTimespan::MinValue()) && LateFrameTime.IsSet())
			{
				if (++NumBlockingTicksForLateFrame >= LateFrameOnBlockingTick)
				{
					AddVideoFrame(LateFrameTime.GetValue(), FrameDuration);
					LateFrameTime.Reset();
				}
			}
		}

		virtual bool Seek(const FTimespan& InTime, const FMediaSeekParams& InAdditionalParams) override
		{
			SeekSequenceIndices.Add(InAdditionalParams.NewSequenceIndex);
			if (bRejectSeeks)
			{
				return false;
			}
			return FFakeMediaPlayer::Seek(InTime, InAdditionalParams);
		}

		virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning Thinning) const override
		{
			const TOptional<TRangeSet<float>>& Rates = (Thinning == EMediaRateThinning::Thinned) ? ThinnedRates : UnthinnedRates;
			return Rates.IsSet() ? Rates.GetValue() : FFakeMediaPlayer::GetSupportedRates(Thinning);
		}
	};

	/** A factory of scripted players. Declare it before the rig so that it outlives the players the rig destroys. */
	class FScriptedPlayerFactory : public FFakePlayerFactory
	{
	public:
		FScriptedPlayerFactory(FName InPlayerName, const FString& InUrlScheme)
			: FFakePlayerFactory(InPlayerName, InUrlScheme, 100)
		{
		}

		virtual TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> CreatePlayer(IMediaEventSink& EventSink) override
		{
			++NumCreatePlayerCalls;
			const TSharedRef<FScriptedPlayer, ESPMode::ThreadSafe> NewPlayer = MakeShared<FScriptedPlayer, ESPMode::ThreadSafe>(EventSink, GetPlayerPluginGUID(), PlayerConfig);
			LastPlayer = NewPlayer;
			LastScriptedPlayer = NewPlayer;
			CreatedPlayers.Add(NewPlayer);
			return NewPlayer;
		}

		TWeakPtr<FScriptedPlayer, ESPMode::ThreadSafe> LastScriptedPlayer;
	};

	/** Opens InUrl and runs two frames; optional playback start. Returns the fake player or null after reporting why. */
	TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> OpenMedia(FAutomationTestBase& InTest, FPlayerTestRig& InRig, FFakePlayerFactory& InFactory, UMediaPlayer* InMediaPlayer, const FString& InUrl)
	{
		if (!InTest.TestTrue(TEXT("The open starts"), InMediaPlayer->OpenSource(InRig.MakeSource(InUrl))))
		{
			return nullptr;
		}
		InRig.Tick(2);
		TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = InFactory.LastPlayer.Pin();
		InTest.TestTrue(TEXT("The fake player was created and opened"), FakePlayer.IsValid() && (FakePlayer->GetState() != EMediaState::Preparing));
		return FakePlayer;
	}

	/** Takes every frame out of a video sink and returns the frame times. */
	TArray<FMediaTimeStamp> DrainSink(FMediaTextureSampleQueue& InSink)
	{
		TArray<FMediaTimeStamp> Times;
		TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Sample;
		while (InSink.Dequeue(Sample))
		{
			if (Sample.IsValid())
			{
				Times.Add(Sample->GetTime());
			}
		}
		return Times;
	}

	FString FormatStamps(const TArray<FMediaTimeStamp>& InStamps)
	{
		FString Result;
		for (const FMediaTimeStamp& Stamp : InStamps)
		{
			Result += FString::Printf(TEXT(" %.4f(seq %d)"), Stamp.Time.GetTotalSeconds(), Stamp.GetSequenceIndex());
		}
		return Result.IsEmpty() ? FString(TEXT(" none")) : Result;
	}

	bool ContainsTime(const TArray<FMediaTimeStamp>& InStamps, const FTimespan& InTime)
	{
		return InStamps.ContainsByPredicate([&InTime](const FMediaTimeStamp& Stamp) { return Stamp.Time == InTime; });
	}

	/** Sets the block on fetch timeout for the test and puts the previous value back at the end, as the landed block test does. */
	class FScopedBlockTimeout
	{
	public:
		FScopedBlockTimeout(FAutomationTestBase& InTest, float InSeconds)
		{
			Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("MediaUtils.BlockOnFetchTimeout"));
			if ((Variable == nullptr) || ((Variable->GetFlags() & ECVF_SetByMask) > ECVF_SetByCode))
			{
				InTest.AddError(TEXT("The block on fetch timeout cannot be set from code"));
				Variable = nullptr;
				return;
			}
			bHadValueFromCode = (Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByCode;
			ValueFromCode = Variable->GetFloat();
			Variable->Set(InSeconds, ECVF_SetByCode);
		}
		~FScopedBlockTimeout()
		{
			if (Variable == nullptr)
			{
				return;
			}
			if (bHadValueFromCode)
			{
				Variable->Set(*FString::Printf(TEXT("%.9g"), ValueFromCode), ECVF_SetByCode);
			}
			else
			{
				Variable->Unset(ECVF_SetByCode);
			}
		}
		bool IsSet() const
		{
			return Variable != nullptr;
		}
	private:
		IConsoleVariable* Variable = nullptr;
		bool bHadValueFromCode = false;
		float ValueFromCode = 0.0f;
	};
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeSeekBeforeOpenTest, "Media.Utils.Contract.FacadeSeek.SeekBeforeOpenCompletesIsRefusedAndUsesNoSequenceIndex", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeSeekBeforeOpenTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeSeekBeforeOpenPlayer"), TEXT("facade-seekbeforeopen://"));
	Factory.PlayerConfig.OpenMode = EFakeOpenMode::Deferred;
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ false);
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	TestFalse(TEXT("A seek without media is refused"), Facade->Seek(FTimespan::FromSeconds(1.0)));
	TestTrue(TEXT("The open starts"), MediaPlayer->OpenSource(Rig.MakeSource(TEXT("facade-seekbeforeopen://clip"))));
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Factory.LastPlayer.Pin();
	if (!TestTrue(TEXT("The fake player was created"), FakePlayer.IsValid()))
	{
		return false;
	}

	TestFalse(TEXT("A seek while the open is pending is refused"), Facade->Seek(FTimespan::FromSeconds(2.0)));
	TestFalse(TEXT("A refused seek leaves no seek in flight"), Facade->IsSeeking());

	FakePlayer->CompleteOpen();
	Rig.Tick(2);
	TestTrue(TEXT("A seek after the open is accepted"), Facade->Seek(FTimespan::FromSeconds(3.0)));
	TestEqual(TEXT("The refused seek did not use up a sequence index"), FakePlayer->GetSequenceIndex(), 1);
	TestEqual(TEXT("The seek target carries the new sequence index"), Facade->GetSeekTarget().GetSequenceIndex(), 1);
	TestEqual(TEXT("Only the accepted seek reached the player"), FakePlayer->SeekRequests.Num(), 1);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeLatestSeekWinsTest, "Media.Utils.Contract.FacadeSeek.LatestSeekWinsAndStaleFramesAreDropped", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeLatestSeekWinsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeLatestSeekPlayer"), TEXT("facade-latestseek://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	const TSharedRef<FMediaTextureSampleQueue, ESPMode::ThreadSafe> Sink = Rig.AddVideoSink(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-latestseek://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	TestTrue(TEXT("The first seek is accepted"), Facade->Seek(FTimespan::FromSeconds(2.0)));
	// A frame of the first seek is decoded before the second seek arrives.
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(2.0), FrameDuration, FColor::Blue);
	TestTrue(TEXT("The second seek is accepted while the first is in flight"), Facade->Seek(FTimespan::FromSeconds(5.0)));
	TestEqual(TEXT("The second seek flushed the frame of the first one"), FakePlayer->GetFakeSamples().NumVideoSamples(), 0);

	const FMediaTimeStamp Target = Facade->GetSeekTarget();
	TestEqual(TEXT("The seek target is the latest seek"), Target.Time, FTimespan::FromSeconds(5.0));
	TestEqual(TEXT("The latest seek has the latest sequence index"), Target.GetSequenceIndex(), 2);
	TestEqual(TEXT("The player got the latest sequence index"), FakePlayer->GetSequenceIndex(), 2);

	// A frame of the first seek that the decoder still delivers late, then the frame of the second seek.
	FakePlayer->GetFakeSamples().AddVideo(MakeShared<FFakeVideoSample, ESPMode::ThreadSafe>(FIntPoint(64, 32), FMediaTimeStamp(FTimespan::FromSeconds(2.0), 1, 0), FrameDuration, FColor::Blue));
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(5.0), FrameDuration, FColor::Green);
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(5.0) + FrameDuration, FrameDuration, FColor::Green);
	Rig.Tick(2);

	const TArray<FMediaTimeStamp> Delivered = DrainSink(*Sink);
	TestFalse(FString::Printf(TEXT("No frame of the replaced seek reaches the sink (delivered:%s)"), *FormatStamps(Delivered)), ContainsTime(Delivered, FTimespan::FromSeconds(2.0)));
	TestTrue(FString::Printf(TEXT("The frame at the latest target reaches the sink (delivered:%s)"), *FormatStamps(Delivered)), ContainsTime(Delivered, FTimespan::FromSeconds(5.0)));
	TestFalse(TEXT("The seek has landed"), Facade->IsSeeking());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeSeekPausedTest, "Media.Utils.Contract.FacadeSeek.SeekWhilePausedLandsAndStaysPaused", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeSeekPausedTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeSeekPausedPlayer"), TEXT("facade-seekpaused://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	const TSharedRef<FMediaTextureSampleQueue, ESPMode::ThreadSafe> Sink = Rig.AddVideoSink(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-seekpaused://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	TestTrue(TEXT("Pause is accepted"), MediaPlayer->Pause());
	Rig.Tick();
	DrainSink(*Sink);
	const int32 NumRateRequests = FakePlayer->RateRequests.Num();

	TestTrue(TEXT("A seek while paused is accepted"), Facade->Seek(FTimespan::FromSeconds(3.0)));
	TestTrue(TEXT("The seek is in flight"), Facade->IsSeeking());
	TestEqual(TEXT("While the seek is in flight the display time is the target"), Facade->GetDisplayTimeStamp().Time, FTimespan::FromSeconds(3.0));
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(3.0), FrameDuration);
	Rig.Tick(2);

	const TArray<FMediaTimeStamp> Delivered = DrainSink(*Sink);
	TestTrue(FString::Printf(TEXT("The frame at the target is shown while paused (delivered:%s)"), *FormatStamps(Delivered)), ContainsTime(Delivered, FTimespan::FromSeconds(3.0)));
	TestFalse(TEXT("The seek has landed"), Facade->IsSeeking());
	TestEqual(TEXT("The time is the seek target"), Facade->GetTime(), FTimespan::FromSeconds(3.0));
	TestTrue(TEXT("Playback is still paused"), MediaPlayer->IsPaused() && !MediaPlayer->IsPlaying());
	TestEqual(TEXT("The seek does not change the rate"), FakePlayer->RateRequests.Num(), NumRateRequests);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeSeekNeverPlayedTest, "Media.Utils.Contract.FacadeSeek.SeekBeforeFirstPlayShowsTheTargetFrame", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeSeekNeverPlayedTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	// A player opened without play-on-open (a thumbnail or a sequencer pre-roll) has rate zero and never played. A seek must
	// still land and show the frame at the target.
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeSeekNeverPlayedPlayer"), TEXT("facade-seeknotplayed://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ false);
	const TSharedRef<FMediaTextureSampleQueue, ESPMode::ThreadSafe> Sink = Rig.AddVideoSink(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-seeknotplayed://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();
	TestEqual(TEXT("The rate is zero"), Facade->GetRate(), 0.0f);

	TestTrue(TEXT("The seek is accepted"), Facade->Seek(FTimespan::FromSeconds(4.0)));
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(4.0), FrameDuration);
	Rig.Tick(3);

	const TArray<FMediaTimeStamp> Delivered = DrainSink(*Sink);
	TestTrue(FString::Printf(TEXT("The frame at the target is shown (delivered:%s)"), *FormatStamps(Delivered)), ContainsTime(Delivered, FTimespan::FromSeconds(4.0)));
	TestFalse(TEXT("The seek has landed"), Facade->IsSeeking());
	TestFalse(TEXT("Playback did not start"), MediaPlayer->IsPlaying());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeFailedSeekTest, "Media.Utils.Contract.FacadeSeek.RefusedSeekKeepsTargetSamplesAndSequenceIndex", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeFailedSeekTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FScriptedPlayerFactory Factory(FName("FacadeRefusedSeekPlayer"), TEXT("facade-refusedseek://"));
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.RegisterFactory(Factory);
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	Rig.AddVideoSink(MediaPlayer);
	OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-refusedseek://clip"));
	const TSharedPtr<FScriptedPlayer, ESPMode::ThreadSafe> Player = Factory.LastScriptedPlayer.Pin();
	if (!Player.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	TestTrue(TEXT("The first seek is accepted"), Facade->Seek(FTimespan::FromSeconds(1.0)));
	Player->AddVideoFrame(FTimespan::FromSeconds(1.0), FrameDuration);

	Player->bRejectSeeks = true;
	TestFalse(TEXT("The facade reports the refused seek"), Facade->Seek(FTimespan::FromSeconds(4.0)));
	TestEqual(TEXT("The target of the accepted seek is kept"), Facade->GetSeekTarget().Time, FTimespan::FromSeconds(1.0));
	TestEqual(TEXT("The frame of the accepted seek is not flushed"), Player->GetFakeSamples().NumVideoSamples(), 1);

	Player->bRejectSeeks = false;
	TestTrue(TEXT("The next seek is accepted"), Facade->Seek(FTimespan::FromSeconds(6.0)));
	if (TestEqual(TEXT("Three seeks reached the player"), Player->SeekSequenceIndices.Num(), 3))
	{
		TestEqual(TEXT("The first seek starts sequence 1"), Player->SeekSequenceIndices[0].Get(-1), 1);
		TestEqual(TEXT("The refused seek asked for sequence 2"), Player->SeekSequenceIndices[1].Get(-1), 2);
		TestEqual(TEXT("The seek after the refused one reuses sequence 2"), Player->SeekSequenceIndices[2].Get(-1), 2);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeSeekCompletedOrderTest, "Media.Utils.Contract.FacadeSeek.V1SeekCompletedOncePerSeekOnTheNextTick", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeSeekCompletedOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeSeekCompletedPlayer"), TEXT("facade-seekcompleted://"));
	Factory.PlayerConfig.bUsePlaybackTimingV2 = false;
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	UMediaPlayerTestEventRecorder& Recorder = Rig.GetEvents(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-seekcompleted://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}

	TArray<FTimespan> TimesAtSeekCompleted;
	Recorder.OnEvent = [MediaPlayer, &TimesAtSeekCompleted](const FString& InEvent)
	{
		if (InEvent == TEXT("SeekCompleted"))
		{
			TimesAtSeekCompleted.Add(MediaPlayer->GetTime());
		}
	};
	ON_SCOPE_EXIT
	{
		Recorder.OnEvent = nullptr;
	};
	Recorder.Reset();

	TestTrue(TEXT("The seek is accepted"), MediaPlayer->Seek(FTimespan::FromSeconds(2.0)));
	TestEqual(TEXT("SeekCompleted is not broadcast from inside Seek"), Recorder.Count(TEXT("SeekCompleted")), 0);
	Rig.Tick();
	TestEqual(TEXT("SeekCompleted is broadcast on the next tick"), Recorder.Count(TEXT("SeekCompleted")), 1);

	TestTrue(TEXT("A second seek is accepted"), MediaPlayer->Seek(FTimespan::FromSeconds(6.0)));
	TestTrue(TEXT("A third seek in the same frame is accepted"), MediaPlayer->Seek(FTimespan::FromSeconds(7.0)));
	Rig.Tick(2);
	TestEqual(FString::Printf(TEXT("One SeekCompleted per accepted seek (events: %s)"), *Recorder.Join()), Recorder.Count(TEXT("SeekCompleted")), 3);
	if (TestEqual(TEXT("A time was taken in each SeekCompleted handler"), TimesAtSeekCompleted.Num(), 3))
	{
		TestEqual(TEXT("At the first SeekCompleted the time is its target"), TimesAtSeekCompleted[0], FTimespan::FromSeconds(2.0));
		TestEqual(TEXT("At the last SeekCompleted the time is the latest target"), TimesAtSeekCompleted[2], FTimespan::FromSeconds(7.0));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeNextSeekTest, "Media.Utils.Contract.FacadeSeek.NextSeekIsDroppedByADirectSeek", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeNextSeekTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	// MediaPlayerFacade.h, SetNextSeek: "Set seek to be done after current seek is completed. This value is reset if Seek is called directly."
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeNextSeekPlayer"), TEXT("facade-nextseek://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	Rig.AddVideoSink(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-nextseek://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	TestTrue(TEXT("The seek is accepted"), Facade->Seek(FTimespan::FromSeconds(1.0)));
	Facade->SetNextSeek(FTimespan::FromSeconds(8.0));
	TestTrue(TEXT("A direct seek is accepted"), Facade->Seek(FTimespan::FromSeconds(3.0)));
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(3.0), FrameDuration);
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(3.0) + FrameDuration, FrameDuration);
	Rig.Tick(4);

	TestFalse(TEXT("The direct seek has landed"), Facade->IsSeeking());
	TestFalse(FString::Printf(TEXT("The dropped next seek never reaches the player (%d seeks)"), FakePlayer->SeekRequests.Num()), FakePlayer->SeekRequests.Contains(FTimespan::FromSeconds(8.0)));
	TestEqual(TEXT("Only the two direct seeks reached the player"), FakePlayer->SeekRequests.Num(), 2);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeRateBeforeOpenTest, "Media.Utils.Contract.FacadeRate.QueriesWithoutMediaReportNothing", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeRateBeforeOpenTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ false);
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	TestEqual(TEXT("The rate without media is zero"), Facade->GetRate(), 0.0f);
	TestTrue(TEXT("No thinned rates without media"), Facade->GetSupportedRates(false).IsEmpty());
	TestTrue(TEXT("No unthinned rates without media"), Facade->GetSupportedRates(true).IsEmpty());
	TestFalse(TEXT("Rate 1 is not supported without media"), Facade->SupportsRate(1.0f, true));
	TestFalse(TEXT("SetRate without media fails"), Facade->SetRate(1.0f));
	TestFalse(TEXT("Nothing plays"), Facade->IsPlaying());
	TestEqual(TEXT("The time without media is zero"), Facade->GetTime(), FTimespan::Zero());
	TestFalse(TEXT("The time stamp without media is invalid"), Facade->GetTimeStamp().IsValid());
	TestFalse(TEXT("The display time stamp without media is invalid"), Facade->GetDisplayTimeStamp().IsValid());
	TestFalse(TEXT("No seek without media"), Facade->IsSeeking());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeRateThinningTest, "Media.Utils.Contract.FacadeRate.RatesAreCheckedPerThinningMode", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeRateThinningTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FScriptedPlayerFactory Factory(FName("FacadeThinningPlayer"), TEXT("facade-thinning://"));
	// The fake player accepts what the facade passes on; the facade decides from the rate sets.
	Factory.PlayerConfig.SupportedRates.Add(TRange<float>::Inclusive(-8.0f, 8.0f));
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.RegisterFactory(Factory);
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	Rig.AddVideoSink(MediaPlayer);
	OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-thinning://clip"));
	const TSharedPtr<FScriptedPlayer, ESPMode::ThreadSafe> Player = Factory.LastScriptedPlayer.Pin();
	if (!Player.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	// Without thinning only normal speed; with thinning (dropping frames) up to 4x forward.
	Player->UnthinnedRates = TRangeSet<float>();
	Player->UnthinnedRates->Add(TRange<float>::Inclusive(0.0f, 1.0f));
	Player->ThinnedRates = TRangeSet<float>();
	Player->ThinnedRates->Add(TRange<float>::Inclusive(0.0f, 4.0f));

	TestTrue(TEXT("Rate 3 is supported with thinning"), Facade->SupportsRate(3.0f, false));
	TestFalse(TEXT("Rate 3 is not supported without thinning"), Facade->SupportsRate(3.0f, true));
	TestTrue(TEXT("Rate 3 is accepted because a thinning mode supports it"), Facade->SetRate(3.0f));
	TestEqual(TEXT("The rate is 3"), Facade->GetRate(), 3.0f);

	// A rate that no mode supports pauses the player. Media.Player.Contract.Rate.UnsupportedRatePausesAndReportsFailure checks that.
	Facade->SetRate(-1.0f);

	TestTrue(TEXT("Rate 1 resumes playback"), Facade->SetRate(1.0f));
	TestTrue(TEXT("Setting the same rate again is accepted"), Facade->SetRate(1.0f));
	TestEqual(TEXT("The rate is 1"), Facade->GetRate(), 1.0f);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeRateDirectionTest, "Media.Utils.Contract.FacadeRate.DirectionChangeFlushesV1PlayerSamplesOnlyOnce", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeRateDirectionTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeDirectionPlayer"), TEXT("facade-direction://"));
	Factory.PlayerConfig.bUsePlaybackTimingV2 = false;
	Factory.PlayerConfig.SupportedRates.Add(TRange<float>::Inclusive(-2.0f, 2.0f));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-direction://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	// Frames decoded for forward play are useless in reverse play.
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(5.0), FrameDuration);
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(5.0) + FrameDuration, FrameDuration);
	TestTrue(TEXT("Reverse play is accepted"), Facade->SetRate(-1.0f));
	TestEqual(TEXT("A direction change flushes the player's queued frames"), FakePlayer->GetFakeSamples().NumVideoSamples(), 0);

	// Pause and resume in the same direction keep the frames.
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(4.0), FrameDuration);
	TestTrue(TEXT("Pause is accepted"), Facade->SetRate(0.0f));
	TestTrue(TEXT("Resume in reverse is accepted"), Facade->SetRate(-2.0f));
	TestEqual(TEXT("Pause and resume in the same direction keep the queued frames"), FakePlayer->GetFakeSamples().NumVideoSamples(), 1);

	// Pause, then resume forward: a direction change relative to the last unpaused rate.
	TestTrue(TEXT("Pause is accepted"), Facade->SetRate(0.0f));
	TestTrue(TEXT("Forward play is accepted"), Facade->SetRate(1.0f));
	TestEqual(TEXT("Resuming in the other direction after a pause flushes the queued frames"), FakePlayer->GetFakeSamples().NumVideoSamples(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeLateFrameBlockTest, "Media.Utils.Contract.FacadeBlockOnTime.LateFrameEndsTheBlockAndBlockingStaysOn", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeLateFrameBlockTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	// MediaPlayerFacade.h, SetBlockOnTimeRange: "this player will block in TickFetch until the video sample for the specified time are actually available".
	FScopedBlockTimeout Timeout(*this, 2.0f);
	if (!Timeout.IsSet())
	{
		return false;
	}
	FScriptedPlayerFactory Factory(FName("FacadeLateFramePlayer"), TEXT("facade-lateframe://"));
	Factory.PlayerConfig.bCanBlockOnFetch = true;
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.RegisterFactory(Factory);
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	const TSharedRef<FMediaTextureSampleQueue, ESPMode::ThreadSafe> Sink = Rig.AddVideoSink(MediaPlayer);
	OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-lateframe://clip"));
	const TSharedPtr<FScriptedPlayer, ESPMode::ThreadSafe> Player = Factory.LastScriptedPlayer.Pin();
	if (!Player.IsValid() || !TestTrue(TEXT("Playback runs"), MediaPlayer->IsPlaying()))
	{
		return false;
	}

	const FTimespan BlockStart = FTimespan::FromSeconds(1.0);
	Player->LateFrameTime = BlockStart;
	Player->LateFrameOnBlockingTick = 3;
	MediaPlayer->SetBlockOnTimeRange(TRange<FTimespan>(BlockStart, BlockStart + FrameDuration));
	Rig.Tick();
	TestTrue(FString::Printf(TEXT("The facade blocked until the late frame came (%d blocking ticks)"), Player->NumBlockingTickInputs), Player->NumBlockingTickInputs >= 3);
	TestFalse(TEXT("The late frame was delivered"), Player->LateFrameTime.IsSet());
	const TArray<FMediaTimeStamp> Delivered = DrainSink(*Sink);
	TestTrue(FString::Printf(TEXT("The late frame reaches the sink in the blocked frame (delivered:%s)"), *FormatStamps(Delivered)), ContainsTime(Delivered, BlockStart));

	// The block ended because the frame came, not on timeout: blocking still works for the next range.
	const int32 NumBlockingBefore = Player->NumBlockingTickInputs;
	const FTimespan NextStart = BlockStart + FrameDuration;
	Player->LateFrameTime = NextStart;
	Player->NumBlockingTicksForLateFrame = 0;
	MediaPlayer->SetBlockOnTimeRange(TRange<FTimespan>(NextStart, NextStart + FrameDuration));
	Rig.Tick();
	TestTrue(TEXT("The facade blocks again on the next range"), Player->NumBlockingTickInputs > NumBlockingBefore);
	TestTrue(TEXT("The second late frame reaches the sink"), ContainsTime(DrainSink(*Sink), NextStart));
	MediaPlayer->SetBlockOnTimeRange(TRange<FTimespan>::Empty());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeClearBlockTest, "Media.Utils.Contract.FacadeBlockOnTime.ClearedOrUnsupportedBlockDoesNotBlock", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeClearBlockTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	// A short timeout: if the facade blocks by mistake, the test fails on the timeout error instead of hanging.
	FScopedBlockTimeout Timeout(*this, 0.5f);
	if (!Timeout.IsSet())
	{
		return false;
	}
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& BlockingFactory = Rig.AddFactory(FName("FacadeClearBlockPlayer"), TEXT("facade-clearblock://"));
	BlockingFactory.PlayerConfig.bCanBlockOnFetch = true;
	FFakePlayerFactory& NonBlockingFactory = Rig.AddFactory(FName("FacadeNoBlockPlayer"), TEXT("facade-noblock://"));

	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	Rig.AddVideoSink(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> BlockingPlayer = OpenMedia(*this, Rig, BlockingFactory, MediaPlayer, TEXT("facade-clearblock://clip"));
	if (!BlockingPlayer.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	// The deprecated single-time call: MinValue disables blocking.
	Facade->SetBlockOnTime(FTimespan::FromSeconds(1.0));
	Facade->SetBlockOnTime(FTimespan::MinValue());
	Rig.Tick(2);
	TestEqual(TEXT("SetBlockOnTime(MinValue) clears the block"), BlockingPlayer->NumBlockingTickInputs, 0);

	// The range call: an empty range disables blocking.
	Facade->SetBlockOnTimeRange(TRange<FTimespan>(FTimespan::FromSeconds(1.0), FTimespan::FromSeconds(1.0) + FrameDuration));
	Facade->SetBlockOnTimeRange(TRange<FTimespan>::Empty());
	Rig.Tick(2);
	TestEqual(TEXT("An empty range clears the block"), BlockingPlayer->NumBlockingTickInputs, 0);

	// A player that cannot block on fetch is never blocked on.
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> NonBlockingPlayer = OpenMedia(*this, Rig, NonBlockingFactory, MediaPlayer, TEXT("facade-noblock://clip"));
	if (!NonBlockingPlayer.IsValid())
	{
		return false;
	}
	Facade->SetBlockOnTimeRange(TRange<FTimespan>(FTimespan::FromSeconds(1.0), FTimespan::FromSeconds(1.0) + FrameDuration));
	Facade->SetBlockOnTime(FTimespan::FromSeconds(2.0));
	Rig.Tick(2);
	TestEqual(TEXT("A player without block on fetch is not blocked on"), NonBlockingPlayer->NumBlockingTickInputs, 0);
	Facade->SetBlockOnTimeRange(TRange<FTimespan>::Empty());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeCloseClearsBlockTest, "Media.Utils.Contract.FacadeBlockOnTime.CloseClearsTheBlockRange", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeCloseClearsBlockTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FScopedBlockTimeout Timeout(*this, 0.5f);
	if (!Timeout.IsSet())
	{
		return false;
	}
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeCloseBlockPlayer"), TEXT("facade-closeblock://"));
	Factory.PlayerConfig.bCanBlockOnFetch = true;
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	Rig.AddVideoSink(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FirstPlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-closeblock://first"));
	if (!FirstPlayer.IsValid())
	{
		return false;
	}

	// A block range set for the first media, then closed before any frame is fetched against it.
	MediaPlayer->SetBlockOnTimeRange(TRange<FTimespan>(FTimespan::FromSeconds(1.0), FTimespan::FromSeconds(1.0) + FrameDuration));
	MediaPlayer->Close();
	Rig.Tick();

	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> SecondPlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-closeblock://second"));
	if (!SecondPlayer.IsValid())
	{
		return false;
	}
	Rig.Tick(2);
	TestEqual(TEXT("The block range of the closed media does not block the next media"), SecondPlayer->NumBlockingTickInputs, 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeCloseInFlightTest, "Media.Utils.Contract.FacadeTeardown.CloseWithFramesInFlightDeliversNothingMore", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeCloseInFlightTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeCloseInFlightPlayer"), TEXT("facade-closeinflight://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	UMediaPlayerTestEventRecorder& Recorder = Rig.GetEvents(MediaPlayer);
	const TSharedRef<FMediaTextureSampleQueue, ESPMode::ThreadSafe> Sink = Rig.AddVideoSink(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-closeinflight://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	TestTrue(TEXT("A seek is in flight"), Facade->Seek(FTimespan::FromSeconds(2.0)));
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(2.0), FrameDuration);
	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(2.0) + FrameDuration, FrameDuration);
	DrainSink(*Sink);
	Recorder.Reset();

	MediaPlayer->Close();
	TestEqual(TEXT("The player's queued frames are dropped on close"), FakePlayer->GetFakeSamples().NumVideoSamples(), 0);
	TestFalse(TEXT("No seek is in flight after close"), Facade->IsSeeking());
	Rig.Tick(3);

	const TArray<FMediaTimeStamp> Delivered = DrainSink(*Sink);
	TestEqual(FString::Printf(TEXT("No frame reaches the sink after close (delivered:%s)"), *FormatStamps(Delivered)), Delivered.Num(), 0);
	TestEqual(FString::Printf(TEXT("Closed is reported once (events: %s)"), *Recorder.Join()), Recorder.Count(TEXT("Closed")), 1);
	TestEqual(TEXT("The time after close is zero"), Facade->GetTime(), FTimespan::Zero());
	TestTrue(TEXT("The close reached the native player"), FakePlayer->NumCloseCalls > 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeDestroyedWithEventTest, "Media.Utils.Contract.FacadeTeardown.MediaPlayerCollectedWithAPendingEvent", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeDestroyedWithEventTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadePendingEventPlayer"), TEXT("facade-pendingevent://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	UMediaPlayerTestEventRecorder& Recorder = Rig.GetEvents(MediaPlayer);
	TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-pendingevent://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}

	// The player reports the end of the media; the facade queues the event for its next tick. The media player is collected
	// before that tick.
	TWeakPtr<FMediaPlayerFacade, ESPMode::ThreadSafe> WeakFacade = MediaPlayer->GetPlayerFacade();
	FakePlayer->ReachEnd();
	FakePlayer.Reset();
	Recorder.Reset();
	Rig.ForgetMediaPlayer(MediaPlayer);
	MediaPlayer->MarkAsGarbage();
	MediaPlayer = nullptr;
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);

	TestFalse(TEXT("The facade is destroyed with its media player"), WeakFacade.IsValid());
	TestFalse(TEXT("The native player is released with the facade"), Factory.LastPlayer.IsValid());
	Rig.Tick(2);
	TestEqual(FString::Printf(TEXT("No event of the collected player is broadcast (events: %s)"), *Recorder.Join()), Recorder.Events.Num(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaFacadeSeekAcrossRateChangeTest, "Media.Utils.Contract.FacadeTime.SeekStaysInFlightAcrossADirectionChange", UE::MediaFrameworkTests::Facade::TestFlags)
bool FMediaFacadeSeekAcrossRateChangeTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::Facade;

	// MediaPlayerFacade.h, IsSeeking: "A seek has been requested, waiting to receive samples." A rate change does not cancel the
	// seek in the player, so the facade must still report it, and the display time must stay at the target until it lands.
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("FacadeSeekRatePlayer"), TEXT("facade-seekrate://"));
	Factory.PlayerConfig.SupportedRates.Add(TRange<float>::Inclusive(-2.0f, 2.0f));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	const TSharedRef<FMediaTextureSampleQueue, ESPMode::ThreadSafe> Sink = Rig.AddVideoSink(MediaPlayer);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenMedia(*this, Rig, Factory, MediaPlayer, TEXT("facade-seekrate://clip"));
	if (!FakePlayer.IsValid())
	{
		return false;
	}
	const TSharedRef<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MediaPlayer->GetPlayerFacade();

	TestTrue(TEXT("The seek is accepted"), Facade->Seek(FTimespan::FromSeconds(6.0)));
	TestTrue(TEXT("Reverse play is accepted while the seek is in flight"), Facade->SetRate(-1.0f));
	TestTrue(TEXT("The seek is still in flight after the rate change"), Facade->IsSeeking());
	TestEqual(TEXT("The display time is still the seek target"), Facade->GetDisplayTimeStamp().Time, FTimespan::FromSeconds(6.0));

	FakePlayer->AddVideoFrame(FTimespan::FromSeconds(6.0), FrameDuration);
	Rig.Tick(2);
	TestFalse(TEXT("The seek lands once its frame comes"), Facade->IsSeeking());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
