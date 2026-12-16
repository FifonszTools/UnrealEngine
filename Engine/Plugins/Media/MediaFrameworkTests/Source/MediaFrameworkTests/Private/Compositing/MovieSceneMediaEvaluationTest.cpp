// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Compilation/MovieSceneCompiledDataManager.h"
#include "Evaluation/MovieSceneEvaluationTemplateInstance.h"
#include "Evaluation/MovieScenePlayback.h"
#include "IMovieScenePlayer.h"
#include "LevelSequence.h"
#include "MediaPlayer.h"
#include "MediaPlayerTestFakes.h"
#include "Misc/FrameRate.h"
#include "MovieScene.h"
#include "MovieSceneMediaSection.h"
#include "MovieSceneMediaTrack.h"
#include "MovieSceneObjectBindingID.h"
#include "MovieSceneSequenceID.h"
#include "StreamMediaSource.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaFrameworkTests::CompositingEvaluation
{
	using namespace UE::MediaTestSupport;

	const FFrameRate TickRate(24, 1);

	/** The smallest Sequencer player: it owns the root evaluation and reports the status the test sets. */
	struct FTestSequencePlayer : public IMovieScenePlayer
	{
		FMovieSceneRootEvaluationTemplateInstance RootInstance;
		EMovieScenePlayerStatus::Type Status = EMovieScenePlayerStatus::Stopped;

		virtual FMovieSceneRootEvaluationTemplateInstance& GetEvaluationTemplate() override { return RootInstance; }
		virtual EMovieScenePlayerStatus::Type GetPlaybackStatus() const override { return Status; }
		virtual void SetPlaybackStatus(EMovieScenePlayerStatus::Type InStatus) override { Status = InStatus; }
	};

	/**
	 * A level sequence with one media section that drives a rig media player as its external player.
	 * Build the section with Section(), then call Start() before evaluating: the section is compiled at start.
	 */
	class FMediaTrackFixture
	{
	public:
		FMediaTrackFixture(FAutomationTestBase& InTest, const FString& InScheme)
			: Url(InScheme + TEXT("clip"))
			, Rig(InTest)
		{
			if (!Rig.IsReady())
			{
				return;
			}
			Factory = &Rig.AddFactory(FName(*(TEXT("Compositing_") + InScheme.LeftChop(3))), InScheme);
			MediaPlayer = Rig.CreateMediaPlayer(false);

			Sequence.Reset(NewObject<ULevelSequence>(GetTransientPackage(), NAME_None, RF_Transient));
			Sequence->Initialize();
			UMovieScene* MovieScene = Sequence->GetMovieScene();
			MovieScene->SetTickResolutionDirectly(TickRate);
			MovieScene->SetDisplayRate(TickRate);
			MovieScene->SetPlaybackRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(960)));

			Track = MovieScene->AddTrack<UMovieSceneMediaTrack>();
			MediaSection = CastChecked<UMovieSceneMediaSection>(Track->CreateNewSection());
			MediaSection->SetRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(48)));
			MediaSection->SetMediaSource(Rig.MakeSource(Url));
			MediaSection->bUseExternalMediaPlayer = true;
			MediaSection->ExternalMediaPlayer = MediaPlayer;
			Track->AddSection(*MediaSection);
			bIsReady = true;
		}

		~FMediaTrackFixture()
		{
			// Ends the evaluation first, so the section lets go of the player while the rig still owns it.
			Player.Reset();
		}

		bool IsReady() const { return bIsReady; }
		UMovieSceneMediaSection& Section() { return *MediaSection; }
		UMovieSceneMediaTrack& MediaTrack() { return *Track; }
		FFakePlayerFactory& GetFactory() { return *Factory; }
		UMediaPlayer& GetMediaPlayer() { return *MediaPlayer; }
		FPlayerTestRig& GetRig() { return Rig; }
		FTestSequencePlayer& GetPlayer() { return *Player; }

		void Start()
		{
			Player = MakeUnique<FTestSequencePlayer>();
			Player->RootInstance.Initialize(*Sequence, *Player, UMovieSceneCompiledDataManager::GetPrecompiledData());
		}

		/** Evaluates one frame, then runs media frames so the player handles what the evaluation asked. */
		void Evaluate(int32 InFrame, EMovieScenePlayerStatus::Type InStatus, EPlayDirection InDirection = EPlayDirection::Forwards, int32 InMediaFrames = 2)
		{
			if (!Player.IsValid())
			{
				Start();
			}
			Player->Status = InStatus;
			const FMovieSceneEvaluationRange Range(TRange<FFrameTime>(FFrameTime(InFrame)), TickRate, InDirection);
			Player->RootInstance.EvaluateSynchronousBlocking(FMovieSceneContext(Range, InStatus));
			Rig.Tick(InMediaFrames);
		}

		/** The fake player behind the media player, or null if the media was never opened. */
		TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Fake() const
		{
			return Factory ? Factory->LastPlayer.Pin() : nullptr;
		}

		/** Last rate the evaluation asked for, or NaN if none. */
		float LastRate() const
		{
			const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return (FakePlayer.IsValid() && FakePlayer->RateRequests.Num() > 0) ? FakePlayer->RateRequests.Last() : NAN;
		}

		bool HasSeekTo(const FTimespan& InTime) const
		{
			const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return FakePlayer.IsValid() && FakePlayer->SeekRequests.Contains(InTime);
		}

		FString DescribeSeeks() const
		{
			FString Out;
			if (const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake())
			{
				for (const FTimespan& Seek : FakePlayer->SeekRequests)
				{
					Out += FString::Printf(TEXT("%.4f "), Seek.GetTotalSeconds());
				}
			}
			return Out;
		}

		const FString Url;

	private:
		FPlayerTestRig Rig;
		FFakePlayerFactory* Factory = nullptr;
		UMediaPlayer* MediaPlayer = nullptr;
		TStrongObjectPtr<ULevelSequence> Sequence;
		UMovieSceneMediaTrack* Track = nullptr;
		UMovieSceneMediaSection* MediaSection = nullptr;
		TUniquePtr<FTestSequencePlayer> Player;
		bool bIsReady = false;
	};
}

// Playing into a section opens its media, seeks to the section-relative time once open, then starts playback forwards.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalPlayTest, "Media.Compositing.Contract.Evaluation.PlayOpensSeeksAndStarts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalPlayTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-play://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestTrue(TEXT("Evaluation opened the media"), Fixture.Fake().IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("The section's source was opened"), Fixture.GetMediaPlayer().GetUrl(), Fixture.Url);
	TestTrue(*FString::Printf(TEXT("Frame 12 at 24 fps seeks to 0.5 s once open (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.HasSeekTo(FTimespan::FromSeconds(0.5)));

	Fixture.Evaluate(24, EMovieScenePlayerStatus::Playing);
	TestEqual(TEXT("The next playing frame starts the player forwards"), Fixture.LastRate(), 1.0f);
	TestTrue(TEXT("The player is playing"), Fixture.GetMediaPlayer().IsPlaying());
	TestTrue(TEXT("The section loops the player by default"), Fixture.GetMediaPlayer().IsLooping());
	return true;
}

// The media time is the time since the section start plus the start frame offset.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalOffsetTest, "Media.Compositing.Contract.Evaluation.SeekUsesSectionStartAndOffset", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalOffsetTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-offset://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Section().SetRange(TRange<FFrameNumber>(FFrameNumber(24), FFrameNumber(120)));
	Fixture.Section().StartFrameOffset = FFrameNumber(12);
	Fixture.Evaluate(36, EMovieScenePlayerStatus::Playing);
	TestTrue(*FString::Printf(TEXT("Frame 36 of a section at 24 with offset 12 seeks to 1 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.HasSeekTo(FTimespan::FromSeconds(1.0)));
	return true;
}

// A looping section past the media duration seeks to the time wrapped into the media.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalLoopTest, "Media.Compositing.Contract.Evaluation.LoopingWrapsSeekIntoMedia", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalLoopTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-loop://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Section().SetRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(480)));
	Fixture.Section().bLooping = true;
	Fixture.Evaluate(288, EMovieScenePlayerStatus::Playing);
	TestTrue(*FString::Printf(TEXT("12 s into 10 s of looping media seeks to 2 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.HasSeekTo(FTimespan::FromSeconds(2.0)));
	return true;
}

// A section that does not loop, past the media duration, seeks to just before the end instead of past it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalNoLoopTest, "Media.Compositing.Contract.Evaluation.NotLoopingClampsSeekToEnd", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalNoLoopTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-noloop://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Section().SetRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(480)));
	Fixture.Section().bLooping = false;
	Fixture.Evaluate(288, EMovieScenePlayerStatus::Playing);
	const TSharedPtr<UE::MediaTestSupport::FFakeMediaPlayer, ESPMode::ThreadSafe> Fake = Fixture.Fake();
	if (TestTrue(TEXT("Evaluation opened the media"), Fake.IsValid()) && TestTrue(TEXT("The player was seeked"), Fake->SeekRequests.Num() > 0))
	{
		const FTimespan Seek = Fake->SeekRequests[0];
		TestTrue(*FString::Printf(TEXT("The seek (%.4f s) is before the 10 s end"), Seek.GetTotalSeconds()), Seek < FTimespan::FromSeconds(10.0));
		TestTrue(*FString::Printf(TEXT("The seek (%.4f s) is close to the end"), Seek.GetTotalSeconds()), Seek > FTimespan::FromSeconds(9.9));
	}
	TestFalse(TEXT("The player does not loop"), Fixture.GetMediaPlayer().IsLooping());
	return true;
}

// Preroll opens the media and readies the first section frame without starting playback.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalPreRollTest, "Media.Compositing.Contract.Evaluation.PreRollOpensWithoutPlaying", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalPreRollTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-preroll://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Section().SetRange(TRange<FFrameNumber>(FFrameNumber(24), FFrameNumber(72)));
	Fixture.Section().StartFrameOffset = FFrameNumber(12);
	TestEqual(TEXT("The section has half a second of preroll"), Fixture.Section().GetPreRollFrames(), 12);
	Fixture.Evaluate(18, EMovieScenePlayerStatus::Playing);
	const TSharedPtr<UE::MediaTestSupport::FFakeMediaPlayer, ESPMode::ThreadSafe> Fake = Fixture.Fake();
	if (!TestTrue(TEXT("Preroll opened the media"), Fake.IsValid()))
	{
		return false;
	}
	TestTrue(*FString::Printf(TEXT("Preroll readies the offset frame, 0.5 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.HasSeekTo(FTimespan::FromSeconds(0.5)));
	TestFalse(TEXT("Preroll does not start playback"), Fake->RateRequests.ContainsByPredicate([](float Rate) { return Rate != 0.0f; }));
	return true;
}

// Scrubbing a playing section pauses the player and seeks it to the scrubbed time.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalScrubTest, "Media.Compositing.Contract.Evaluation.ScrubPausesAndSeeks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalScrubTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-scrub://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.MediaTrack().bSynchronousScrubbing = true;
	Fixture.Evaluate(6, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestEqual(TEXT("The player plays before the scrub"), Fixture.LastRate(), 1.0f))
	{
		return false;
	}
	Fixture.Evaluate(36, EMovieScenePlayerStatus::Scrubbing);
	TestEqual(TEXT("Scrubbing pauses the player"), Fixture.LastRate(), 0.0f);
	TestTrue(*FString::Printf(TEXT("Scrubbing to frame 36 seeks to 1.5 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.HasSeekTo(FTimespan::FromSeconds(1.5)));
	TestFalse(TEXT("The player is not playing after the scrub"), Fixture.GetMediaPlayer().IsPlaying());
	return true;
}

// Reaching the section's postroll pauses the player.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalPostRollTest, "Media.Compositing.Contract.Evaluation.PostRollPausesPlayer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalPostRollTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-postroll://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Section().SetPostRollFrames(12);
	Fixture.Evaluate(6, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestEqual(TEXT("The player plays inside the section"), Fixture.LastRate(), 1.0f))
	{
		return false;
	}
	Fixture.Evaluate(54, EMovieScenePlayerStatus::Playing);
	TestEqual(TEXT("Postroll pauses the player"), Fixture.LastRate(), 0.0f);
	return true;
}

// Keying the can-be-open channel to false closes the player while the section plays.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalCanBeOpenTest, "Media.Compositing.Contract.Evaluation.CanPlayerBeOpenFalseCloses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalCanBeOpenTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-canopen://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	// A single key holds for all time, so the channel is open until frame 24 and closed from there.
	Fixture.Section().ChannelCanPlayerBeOpen.GetData().AddKey(FFrameNumber(0), true);
	Fixture.Section().ChannelCanPlayerBeOpen.GetData().AddKey(FFrameNumber(24), false);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestEqual(TEXT("The media is open before the key"), Fixture.GetMediaPlayer().GetUrl(), Fixture.Url))
	{
		return false;
	}
	Fixture.Evaluate(30, EMovieScenePlayerStatus::Playing);
	TestTrue(TEXT("After the key the player has no media"), Fixture.GetMediaPlayer().GetUrl().IsEmpty());
	const TSharedPtr<UE::MediaTestSupport::FFakeMediaPlayer, ESPMode::ThreadSafe> Fake = Fixture.Fake();
	TestTrue(TEXT("After the key the plug-in player was closed or released"), !Fake.IsValid() || Fake->NumCloseCalls > 0);
	return true;
}

// Playing backwards through a playing section reverses the player.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalReverseTest, "Media.Compositing.Contract.Evaluation.ReversePlayReversesRate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalReverseTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-reverse://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetFactory().PlayerConfig.SupportedRates.Add(TRange<float>::Inclusive(-2.0f, 0.0f));
	Fixture.Evaluate(6, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestEqual(TEXT("The player plays forwards first"), Fixture.LastRate(), 1.0f))
	{
		return false;
	}
	Fixture.Evaluate(11, EMovieScenePlayerStatus::Playing, EPlayDirection::Backwards);
	TestEqual(TEXT("Playing backwards sets rate -1"), Fixture.LastRate(), -1.0f);
	return true;
}

// A section with neither a media source nor a proxy does not touch the player.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalNoSourceTest, "Media.Compositing.Contract.Evaluation.NoSourceLeavesPlayerAlone", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalNoSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-nosource://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Section().SetMediaSource(nullptr);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(24, EMovieScenePlayerStatus::Playing);
	TestEqual(TEXT("No player was created"), Fixture.GetFactory().NumCreatePlayerCalls, 0);
	TestTrue(TEXT("The player has no media"), Fixture.GetMediaPlayer().GetUrl().IsEmpty());
	return true;
}

// A section whose end is open (infinite) plays like a bounded one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalOpenEndedTest, "Media.Compositing.Contract.Evaluation.OpenEndedSectionPlays", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalOpenEndedTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-openend://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Section().SetRange(TRange<FFrameNumber>(TRangeBound<FFrameNumber>::Inclusive(FFrameNumber(0)), TRangeBound<FFrameNumber>::Open()));
	TestFalse(TEXT("The section has no end frame"), Fixture.Section().HasEndFrame());
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestTrue(TEXT("Evaluating inside an open-ended section opens the media"), Fixture.Fake().IsValid()))
	{
		return false;
	}
	TestTrue(*FString::Printf(TEXT("Frame 12 seeks to 0.5 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.HasSeekTo(FTimespan::FromSeconds(0.5)));
	Fixture.Evaluate(24, EMovieScenePlayerStatus::Playing);
	TestEqual(TEXT("The open-ended section starts the player"), Fixture.LastRate(), 1.0f);
	return true;
}

// With a proxy binding that resolves to nothing, the section falls back to its own media source.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingEvalProxyFallbackTest, "Media.Compositing.Contract.Section.UnresolvedProxyFallsBackToSource", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingEvalProxyFallbackTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingEvaluation;

	FMediaTrackFixture Fixture(*this, TEXT("comp-eval-proxy://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	UMediaSource* OwnSource = Fixture.Section().GetMediaSource();
	Fixture.Start();
	TestEqual(TEXT("Without a proxy the section's source is used"),
		Fixture.Section().GetMediaSourceOrProxy(Fixture.GetPlayer(), MovieSceneSequenceID::Root), OwnSource);

	Fixture.Section().SetMediaSourceProxy(UE::MovieScene::FRelativeObjectBindingID(FGuid::NewGuid()), 1);
	TestEqual(TEXT("A proxy binding that resolves to nothing falls back to the section's source"),
		Fixture.Section().GetMediaSourceOrProxy(Fixture.GetPlayer(), MovieSceneSequenceID::Root), OwnSource);
	TestNull(TEXT("Without a source and an unresolved proxy there is nothing to play"),
		UMovieSceneMediaSection::GetMediaSourceOrProxy(Fixture.GetPlayer(), MovieSceneSequenceID::Root, nullptr, Fixture.Section().GetMediaSourceProxy(), 1));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
