// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Compilation/MovieSceneCompiledDataManager.h"
#include "Containers/Array.h"
#include "Evaluation/MovieSceneEvaluationTemplateInstance.h"
#include "Evaluation/MovieScenePlayback.h"
#include "IMovieScenePlayer.h"
#include "LevelSequence.h"
#include "MediaPlayer.h"
#include "MediaPlayerTestFakes.h"
#include "MediaSoundComponent.h"
#include "MediaTexture.h"
#include "Misc/FrameRate.h"
#include "MovieScene.h"
#include "MovieSceneMediaSection.h"
#include "MovieSceneMediaTrack.h"
#include "StreamMediaSource.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaFrameworkTests::CompositingPlayback
{
	using namespace UE::MediaTestSupport;

	const FFrameRate TickRate(24, 1);

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** The smallest Sequencer player: it owns the root evaluation and reports the status the test sets. */
	struct FPlaybackSequencePlayer : public IMovieScenePlayer
	{
		FMovieSceneRootEvaluationTemplateInstance RootInstance;
		EMovieScenePlayerStatus::Type Status = EMovieScenePlayerStatus::Stopped;

		virtual FMovieSceneRootEvaluationTemplateInstance& GetEvaluationTemplate() override { return RootInstance; }
		virtual EMovieScenePlayerStatus::Type GetPlaybackStatus() const override { return Status; }
		virtual void SetPlaybackStatus(EMovieScenePlayerStatus::Type InStatus) override { Status = InStatus; }
	};

	/**
	 * A level sequence with one media track at 24 fps. Sections either drive the rig's media player as their external
	 * player, or make their own player. Configure the factory and add sections first: the sequence compiles at the first
	 * evaluation.
	 */
	class FPlaybackFixture
	{
	public:
		FPlaybackFixture(FAutomationTestBase& InTest, const FString& InScheme)
			: Scheme(InScheme)
			, Rig(InTest)
		{
			if (!Rig.IsReady())
			{
				return;
			}
			Factory = &Rig.AddFactory(FName(*(TEXT("CompositingPlayback_") + InScheme.LeftChop(3))), InScheme);
			MediaPlayer = Rig.CreateMediaPlayer(false);

			Sequence.Reset(NewObject<ULevelSequence>(GetTransientPackage(), NAME_None, RF_Transient));
			Sequence->Initialize();
			UMovieScene* MovieScene = Sequence->GetMovieScene();
			MovieScene->SetTickResolutionDirectly(TickRate);
			MovieScene->SetDisplayRate(TickRate);
			MovieScene->SetPlaybackRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(960)));
			Track = MovieScene->AddTrack<UMovieSceneMediaTrack>();
			bIsReady = (Track != nullptr);
		}

		~FPlaybackFixture()
		{
			// Ends the evaluation first, so the sections let go of their players while the rig still owns the factory.
			Player.Reset();
		}

		bool IsReady() const { return bIsReady; }

		FString Url(const TCHAR* InName) const { return Scheme + InName; }

		/** Adds a section over [InStart, InEnd) on the given row that plays InUrl. */
		UMovieSceneMediaSection& AddSection(const FString& InUrl, int32 InStart, int32 InEnd, bool bInUseExternalPlayer = true, int32 InRow = 0)
		{
			UMovieSceneMediaSection* Section = CastChecked<UMovieSceneMediaSection>(Track->CreateNewSection());
			Section->SetRange(TRange<FFrameNumber>(FFrameNumber(InStart), FFrameNumber(InEnd)));
			Section->SetMediaSource(Rig.MakeSource(InUrl));
			Section->SetRowIndex(InRow);
			Section->bUseExternalMediaPlayer = bInUseExternalPlayer;
			Section->ExternalMediaPlayer = bInUseExternalPlayer ? MediaPlayer : nullptr;
			Track->AddSection(*Section);
			return *Section;
		}

		UMovieSceneMediaTrack& MediaTrack() { return *Track; }
		FFakePlayerFactory& GetFactory() { return *Factory; }
		UMediaPlayer& GetMediaPlayer() { return *MediaPlayer; }
		FPlayerTestRig& GetRig() { return Rig; }

		/** Evaluates one frame, then runs media frames so the player handles what the evaluation asked. */
		void Evaluate(int32 InFrame, EMovieScenePlayerStatus::Type InStatus, EPlayDirection InDirection = EPlayDirection::Forwards, bool bInHasJumped = false, int32 InMediaFrames = 2)
		{
			if (!Player.IsValid())
			{
				Player = MakeUnique<FPlaybackSequencePlayer>();
				Player->RootInstance.Initialize(*Sequence, *Player, UMovieSceneCompiledDataManager::GetPrecompiledData());
			}
			Player->Status = InStatus;
			const FMovieSceneEvaluationRange Range(TRange<FFrameTime>(FFrameTime(InFrame)), TickRate, InDirection);
			FMovieSceneContext Context(Range, InStatus);
			Context.SetHasJumped(bInHasJumped);
			Player->RootInstance.EvaluateSynchronousBlocking(Context);
			Rig.Tick(InMediaFrames);
		}

		/** The fake player behind the rig's media player, or null if no media was opened. */
		TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Fake() const
		{
			return Factory ? Factory->LastPlayer.Pin() : nullptr;
		}

		float LastRate() const
		{
			const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return (FakePlayer.IsValid() && FakePlayer->RateRequests.Num() > 0) ? FakePlayer->RateRequests.Last() : NAN;
		}

		int32 NumSeeksTo(const FTimespan& InTime) const
		{
			int32 Count = 0;
			if (const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake())
			{
				for (const FTimespan& Seek : FakePlayer->SeekRequests)
				{
					Count += (FMath::Abs((Seek - InTime).GetTicks()) <= 1) ? 1 : 0;
				}
			}
			return Count;
		}

		int32 NumSeeks() const
		{
			const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return FakePlayer.IsValid() ? FakePlayer->SeekRequests.Num() : 0;
		}

		bool HasPlayingRate() const
		{
			const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return FakePlayer.IsValid() && FakePlayer->RateRequests.ContainsByPredicate([](float Rate) { return Rate != 0.0f; });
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

		FString DescribeRates() const
		{
			FString Out;
			if (const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake())
			{
				for (float Rate : FakePlayer->RateRequests)
				{
					Out += FString::Printf(TEXT("%.1f "), Rate);
				}
			}
			return Out;
		}

		/**
		 * Media time of Sequencer frame InFrame once the media is open: the evaluation aligns the time down to the start of
		 * the media frame that holds it, at the 30 fps of the fake video track.
		 */
		static FTimespan MediaFrameTime(int32 InFrame, double InMediaFrameRate = 30.0)
		{
			return FTimespan::FromSeconds(FMath::FloorToDouble(static_cast<double>(InFrame) * InMediaFrameRate / 24.0) / InMediaFrameRate);
		}

	private:
		const FString Scheme;
		FPlayerTestRig Rig;
		FFakePlayerFactory* Factory = nullptr;
		UMediaPlayer* MediaPlayer = nullptr;
		TStrongObjectPtr<ULevelSequence> Sequence;
		UMovieSceneMediaTrack* Track = nullptr;
		TUniquePtr<FPlaybackSequencePlayer> Player;
		bool bIsReady = false;
	};
}

// A stopped Sequencer (stepping with the transport stopped) pauses the playing media and seeks it to the frame.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlaybackStoppedTest, "Media.Compositing.Contract.Playback.StoppedPausesAndSeeksToFrame", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPlaybackStoppedTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-stopped://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 96);
	Fixture.Evaluate(6, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestEqual(TEXT("The player plays first"), Fixture.LastRate(), 1.0f))
	{
		return false;
	}
	Fixture.Evaluate(36, EMovieScenePlayerStatus::Stopped);
	TestEqual(TEXT("Stopping pauses the player"), Fixture.LastRate(), 0.0f);
	TestFalse(TEXT("The player is not playing"), Fixture.GetMediaPlayer().IsPlaying());
	TestTrue(*FString::Printf(TEXT("The stopped frame 36 seeks to 1.5 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(1.5)) > 0);

	// Each stopped frame seeks again, as stepping does, to the start of the media frame that holds it.
	Fixture.Evaluate(37, EMovieScenePlayerStatus::Stopped);
	TestTrue(*FString::Printf(TEXT("The next stopped frame seeks to media frame 46 (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FPlaybackFixture::MediaFrameTime(37)) > 0);
	TestFalse(TEXT("Stepping does not restart playback"), Fixture.GetMediaPlayer().IsPlaying());
	return true;
}

// Scrubbing with the default asynchronous scrubbing pauses the player and lands on the start of the media frame that
// holds the scrubbed time.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlaybackAsyncScrubTest, "Media.Compositing.Contract.Playback.AsyncScrubSnapsToMediaFrameStart", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPlaybackAsyncScrubTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-asyncscrub://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	TestFalse(TEXT("A new media track scrubs asynchronously"), Fixture.MediaTrack().bSynchronousScrubbing);
	Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 96);
	Fixture.Evaluate(6, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(30, EMovieScenePlayerStatus::Scrubbing);
	// 1.25 s is half way into media frame 37 of the 30 fps video: the seek goes to the start of that frame.
	TestTrue(*FString::Printf(TEXT("Scrubbing to frame 30 (1.25 s) seeks to media frame 37 (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(37.0 / 30.0)) > 0);
	TestEqual(*FString::Printf(TEXT("The unaligned time is not sought (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(1.25)), 0);
	Fixture.Evaluate(42, EMovieScenePlayerStatus::Scrubbing);
	TestTrue(*FString::Printf(TEXT("Scrubbing on to frame 42 (1.75 s) seeks to media frame 52 (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(52.0 / 30.0)) > 0);
	return true;
}

// With manual frame rate alignment, the media time is aligned to that rate instead of the media's own frame rate.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlaybackManualAlignTest, "Media.Compositing.Contract.Playback.ManualFrameRateAlignmentSnapsSeek", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPlaybackManualAlignTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-manualalign://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	UMovieSceneMediaSection& Section = Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 96);
	Section.bManualFrameRateAlignment = true;
	Section.FrameRateAlignment = FFrameRate(10, 1);
	Fixture.Evaluate(6, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(31, EMovieScenePlayerStatus::Scrubbing);
	// Frame 31 at 24 fps is 1.2917 s: at 10 fps that is inside frame 12, which starts at 1.2 s.
	TestTrue(*FString::Printf(TEXT("Scrubbing to frame 31 seeks to the 10 fps frame start, 1.2 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(1.2)) > 0);
	TestEqual(*FString::Printf(TEXT("The media's own 30 fps frame is not used (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(38.0 / 30.0)), 0);
	return true;
}

// A player that cannot play backwards is driven by a seek on every frame instead.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlaybackReverseFallbackTest, "Media.Compositing.Contract.Playback.UnsupportedReverseRateSeeksEachFrame", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPlaybackReverseFallbackTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-noreverse://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	// The default fake plays rates 0 to 2 only.
	Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 96);
	Fixture.Evaluate(46, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(48, EMovieScenePlayerStatus::Playing);
	if (!TestEqual(TEXT("The player plays forwards first"), Fixture.GetMediaPlayer().GetRate(), 1.0f))
	{
		return false;
	}
	Fixture.Evaluate(47, EMovieScenePlayerStatus::Playing, EPlayDirection::Backwards);
	// The player facade pauses a player asked for a rate it does not support.
	TestEqual(*FString::Printf(TEXT("The refused reverse rate leaves the player paused (rates: %s)"), *Fixture.DescribeRates()), Fixture.LastRate(), 0.0f);
	TestFalse(TEXT("The player is not playing"), Fixture.GetMediaPlayer().IsPlaying());
	TestTrue(*FString::Printf(TEXT("The refused rate makes frame 47 a seek (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FPlaybackFixture::MediaFrameTime(47)) > 0);
	Fixture.Evaluate(45, EMovieScenePlayerStatus::Playing, EPlayDirection::Backwards);
	TestTrue(*FString::Printf(TEXT("The next backwards frame is a seek too (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FPlaybackFixture::MediaFrameTime(45)) > 0);
	TestFalse(TEXT("The player still does not play"), Fixture.GetMediaPlayer().IsPlaying());
	return true;
}

// While playing, a jump of the play head seeks the media; continuous frames do not.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlaybackJumpTest, "Media.Compositing.Contract.Playback.JumpWhilePlayingSeeksOnlyOnJump", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPlaybackJumpTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-jump://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 192);
	Fixture.Evaluate(6, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestTrue(TEXT("The player plays"), Fixture.GetMediaPlayer().IsPlaying()))
	{
		return false;
	}
	Fixture.Evaluate(13, EMovieScenePlayerStatus::Playing);
	const int32 SeeksBefore = Fixture.NumSeeks();
	Fixture.Evaluate(14, EMovieScenePlayerStatus::Playing);
	TestEqual(*FString::Printf(TEXT("A continuous playing frame does not seek (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeks(), SeeksBefore);

	Fixture.Evaluate(120, EMovieScenePlayerStatus::Playing, EPlayDirection::Forwards, true);
	TestTrue(*FString::Printf(TEXT("A jump to frame 120 seeks to 5 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(5.0)) > 0);
	TestTrue(TEXT("The player keeps playing after the jump"), Fixture.GetMediaPlayer().IsPlaying());
	return true;
}

// While the media is still opening, the evaluation keeps the latest frame and seeks there once the media is open.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlaybackDeferredOpenTest, "Media.Compositing.Contract.Playback.SlowOpenSeeksToLatestFrame", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPlaybackDeferredOpenTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-slowopen://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetFactory().PlayerConfig.OpenMode = EFakeOpenMode::Deferred;
	Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 96);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Fake = Fixture.Fake();
	if (!TestTrue(TEXT("The evaluation started opening the media"), Fake.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("The player is still preparing"), Fixture.GetMediaPlayer().IsPreparing());

	Fixture.Evaluate(18, EMovieScenePlayerStatus::Playing);
	TestEqual(TEXT("Nothing is opened twice while preparing"), Fake->NumOpenCalls, 1);
	TestEqual(TEXT("No seek happens before the media is open"), Fake->SeekRequests.Num(), 0);
	TestFalse(TEXT("No playback starts before the media is open"), Fixture.HasPlayingRate());

	Fake->CompleteOpen();
	Fixture.GetRig().Tick(2);
	TestTrue(*FString::Printf(TEXT("The open media seeks to the latest frame, 0.75 s (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(0.75)) > 0);
	TestEqual(*FString::Printf(TEXT("The older frame is not sought (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(0.5)), 0);

	Fixture.Evaluate(19, EMovieScenePlayerStatus::Playing);
	TestTrue(TEXT("Playback starts once the media is open"), Fixture.GetMediaPlayer().IsPlaying());
	return true;
}

// Media that reports no length is opened but never sought or started.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlaybackZeroLengthTest, "Media.Compositing.Contract.Playback.ZeroLengthMediaIsNotDriven", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPlaybackZeroLengthTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-nolength://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetFactory().PlayerConfig.Duration = FTimespan::Zero();
	Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 96);
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(13, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(30, EMovieScenePlayerStatus::Scrubbing);
	if (!TestTrue(TEXT("The media was opened"), Fixture.Fake().IsValid()))
	{
		return false;
	}
	TestEqual(*FString::Printf(TEXT("Media without length is never sought (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeks(), 0);
	TestFalse(TEXT("Media without length is never started"), Fixture.HasPlayingRate());
	return true;
}

// In pre-roll, once the media is open, a stopped or jumping Sequencer seeks the media back to the section start.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlaybackPreRollReseekTest, "Media.Compositing.Contract.Playback.PreRollOnOpenMediaSeeksToStart", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPlaybackPreRollReseekTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-prereseek://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	UMovieSceneMediaSection& Section = Fixture.AddSection(Fixture.Url(TEXT("clip")), 24, 72);
	Section.StartFrameOffset = FFrameNumber(12);
	Fixture.Evaluate(16, EMovieScenePlayerStatus::Playing);
	const int32 OpenSeeks = Fixture.NumSeeksTo(FTimespan::FromSeconds(0.5));
	if (!TestTrue(*FString::Printf(TEXT("Pre-roll opened the media at the offset (seeks: %s)"), *Fixture.DescribeSeeks()), OpenSeeks > 0))
	{
		return false;
	}
	Fixture.Evaluate(17, EMovieScenePlayerStatus::Playing);
	TestEqual(*FString::Printf(TEXT("Continuous playing pre-roll does not seek again (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(0.5)), OpenSeeks);

	Fixture.Evaluate(20, EMovieScenePlayerStatus::Stopped);
	TestEqual(*FString::Printf(TEXT("A stopped pre-roll frame seeks to the start again (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(0.5)), OpenSeeks + 1);
	Fixture.Evaluate(14, EMovieScenePlayerStatus::Playing, EPlayDirection::Forwards, true);
	TestEqual(*FString::Printf(TEXT("A jump into pre-roll seeks to the start again (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(0.5)), OpenSeeks + 2);
	TestFalse(TEXT("Pre-roll never starts playback"), Fixture.HasPlayingRate());
	return true;
}

// A section with its own player gives that player to its media texture while it evaluates, and takes it back after.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingBindingTextureTest, "Media.Compositing.Contract.Binding.OwnPlayerDrivesMediaTexture", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingBindingTextureTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-texture://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	TStrongObjectPtr<UMediaTexture> Texture(NewObject<UMediaTexture>(GetTransientPackage()));
	UMovieSceneMediaSection& Section = Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 48, false);
	Section.MediaTexture = Texture.Get();

	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	UMediaPlayer* SectionPlayer = Texture->GetMediaPlayer();
	if (!TestNotNull(TEXT("The evaluating section gives its player to the texture"), SectionPlayer))
	{
		return false;
	}
	TestTrue(TEXT("The section uses its own player, not the external one"), SectionPlayer != &Fixture.GetMediaPlayer());
	TestEqual(TEXT("The section's player opened the section's media"), SectionPlayer->GetUrl(), Fixture.Url(TEXT("clip")));

	Fixture.Evaluate(24, EMovieScenePlayerStatus::Playing);
	TestTrue(TEXT("The texture keeps the same player while the section evaluates"), Texture->GetMediaPlayer() == SectionPlayer);

	Fixture.Evaluate(60, EMovieScenePlayerStatus::Playing);
	TestNull(TEXT("After the section ends the texture has no player"), Texture->GetMediaPlayer());
	return true;
}

// Two overlapping sections that share a media texture: the section on the top row keeps the texture.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPriorityTopRowTest, "Media.Compositing.Contract.Priority.TopRowKeepsSharedTexture", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingPriorityTopRowTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-rows://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	TStrongObjectPtr<UMediaTexture> Texture(NewObject<UMediaTexture>(GetTransientPackage()));
	// The lower row is added first and starts earlier, so neither the order nor the start decides.
	UMovieSceneMediaSection& Lower = Fixture.AddSection(Fixture.Url(TEXT("lower")), 0, 96, false, 1);
	UMovieSceneMediaSection& Upper = Fixture.AddSection(Fixture.Url(TEXT("upper")), 12, 96, false, 0);
	Lower.MediaTexture = Texture.Get();
	Upper.MediaTexture = Texture.Get();

	Fixture.Evaluate(6, EMovieScenePlayerStatus::Playing);
	UMediaPlayer* First = Texture->GetMediaPlayer();
	if (!TestNotNull(TEXT("Before the overlap the lower row has the texture"), First))
	{
		return false;
	}
	TestEqual(TEXT("Before the overlap the texture shows the lower row"), First->GetUrl(), Fixture.Url(TEXT("lower")));

	Fixture.Evaluate(24, EMovieScenePlayerStatus::Playing);
	UMediaPlayer* Overlap = Texture->GetMediaPlayer();
	if (TestNotNull(TEXT("In the overlap a section has the texture"), Overlap))
	{
		TestEqual(TEXT("In the overlap the top row has the texture"), Overlap->GetUrl(), Fixture.Url(TEXT("upper")));
	}
	Fixture.Evaluate(25, EMovieScenePlayerStatus::Playing);
	Overlap = Texture->GetMediaPlayer();
	TestTrue(TEXT("The lower row does not take the texture back on the next frame"), Overlap != nullptr && Overlap->GetUrl() == Fixture.Url(TEXT("upper")));
	return true;
}

// A section's media sound component plays the section's player while it evaluates and is released after.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingBindingSoundTest, "Media.Compositing.Contract.Binding.SoundComponentFollowsSection", UE::MediaFrameworkTests::CompositingPlayback::TestFlags)
bool FMediaCompositingBindingSoundTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayback;
	FPlaybackFixture Fixture(*this, TEXT("comp-path-sound://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	TStrongObjectPtr<UMediaSoundComponent> Sound(NewObject<UMediaSoundComponent>(GetTransientPackage()));
	UMovieSceneMediaSection& Section = Fixture.AddSection(Fixture.Url(TEXT("clip")), 0, 48);
	Section.MediaSoundComponent = Sound.Get();

	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	TestTrue(TEXT("The evaluating section gives its player to the sound component"), Sound->GetMediaPlayer() == &Fixture.GetMediaPlayer());
	Fixture.Evaluate(60, EMovieScenePlayerStatus::Playing);
	TestNull(TEXT("After the section ends the sound component has no player"), Sound->GetMediaPlayer());

	// A sound component that plays another player is left alone when the section ends.
	TStrongObjectPtr<UMediaPlayer> Other(NewObject<UMediaPlayer>(GetTransientPackage()));
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	Sound->SetMediaPlayer(Other.Get());
	Fixture.Evaluate(60, EMovieScenePlayerStatus::Playing);
	TestTrue(TEXT("The section does not release a player it did not set"), Sound->GetMediaPlayer() == Other.Get());
	Sound->SetMediaPlayer(nullptr);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
