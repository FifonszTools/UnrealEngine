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
#include "MediaTexture.h"
#include "Misc/FrameRate.h"
#include "MovieScene.h"
#include "MovieSceneMediaPlayerPropertySection.h"
#include "MovieSceneMediaPlayerPropertyTrack.h"
#include "StreamMediaSource.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

namespace UE::MediaFrameworkTests::CompositingPlayerProperty
{
	using namespace UE::MediaTestSupport;

	const FFrameRate TickRate(24, 1);

	/** A Sequencer player that resolves one possessable binding to an object the test owns. */
	struct FBindingTestPlayer : public IMovieScenePlayer
	{
		FMovieSceneRootEvaluationTemplateInstance RootInstance;
		EMovieScenePlayerStatus::Type Status = EMovieScenePlayerStatus::Stopped;
		FGuid BoundGuid;
		TWeakObjectPtr<UObject> BoundObject;

		virtual FMovieSceneRootEvaluationTemplateInstance& GetEvaluationTemplate() override { return RootInstance; }
		virtual EMovieScenePlayerStatus::Type GetPlaybackStatus() const override { return Status; }
		virtual void SetPlaybackStatus(EMovieScenePlayerStatus::Type InStatus) override { Status = InStatus; }

		using IMovieScenePlayer::ResolveBoundObjects;
		virtual void ResolveBoundObjects(UE::UniversalObjectLocator::FResolveParams& ResolveParams, const FGuid& InBindingId, FMovieSceneSequenceID SequenceID, UMovieSceneSequence& Sequence, TArray<UObject*, TInlineAllocator<1>>& OutObjects) const override
		{
			if (InBindingId == BoundGuid && BoundObject.IsValid())
			{
				OutObjects.Add(BoundObject.Get());
			}
		}
	};

	/**
	 * A level sequence with a media player property track on a bound media texture: the section drives the media player
	 * stored in the texture's MediaPlayer property. Configure the section, then evaluate (the sequence compiles at the first evaluation).
	 */
	class FPropertyTrackFixture
	{
	public:
		FPropertyTrackFixture(FAutomationTestBase& InTest, const FString& InScheme, bool bInBindPlayer = true)
			: Url(InScheme + TEXT("clip"))
			, Rig(InTest)
		{
			if (!Rig.IsReady())
			{
				return;
			}
			Factory = &Rig.AddFactory(FName(*(TEXT("PlayerProperty_") + InScheme.LeftChop(3))), InScheme);
			MediaPlayer = Rig.CreateMediaPlayer(false);

			Texture.Reset(NewObject<UMediaTexture>(GetTransientPackage(), NAME_None, RF_Transient));
			PlayerProperty = FindFProperty<FObjectProperty>(UMediaTexture::StaticClass(), TEXT("MediaPlayer"));
			if (PlayerProperty == nullptr)
			{
				InTest.AddError(TEXT("UMediaTexture has no MediaPlayer object property to bind the track to."));
				return;
			}
			if (bInBindPlayer)
			{
				PlayerProperty->SetObjectPropertyValue_InContainer(Texture.Get(), MediaPlayer);
			}

			Sequence.Reset(NewObject<ULevelSequence>(GetTransientPackage(), NAME_None, RF_Transient));
			Sequence->Initialize();
			UMovieScene* MovieScene = Sequence->GetMovieScene();
			MovieScene->SetTickResolutionDirectly(TickRate);
			MovieScene->SetDisplayRate(TickRate);
			MovieScene->SetPlaybackRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(960)));

			BindingGuid = MovieScene->AddPossessable(TEXT("Texture"), UMediaTexture::StaticClass());
			Track = MovieScene->AddTrack<UMovieSceneMediaPlayerPropertyTrack>(BindingGuid);
			Track->SetPropertyNameAndPath(FName(TEXT("MediaPlayer")), TEXT("MediaPlayer"));
			Section = CastChecked<UMovieSceneMediaPlayerPropertySection>(Track->CreateNewSection());
			Section->SetRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(48)));
			Section->MediaSource = Rig.MakeSource(Url);
			Track->AddSection(*Section);
			bIsReady = true;
		}

		~FPropertyTrackFixture()
		{
			// Ends the evaluation first, so the section restores the player while the rig still owns it.
			Player.Reset();
		}

		bool IsReady() const { return bIsReady; }
		UMovieSceneMediaPlayerPropertySection& GetSection() { return *Section; }
		FFakePlayerConfig& GetPlayerConfig() { return Factory->PlayerConfig; }
		UMediaPlayer& GetMediaPlayer() { return *MediaPlayer; }

		/** The media player the bound texture holds in its MediaPlayer property. */
		UObject* GetBoundPlayerValue() const
		{
			return PlayerProperty->GetObjectPropertyValue_InContainer(Texture.Get());
		}

		/** Evaluates one frame, then runs media frames so the player handles what the evaluation asked. */
		void Evaluate(int32 InFrame, EMovieScenePlayerStatus::Type InStatus, bool bInJumped = false, int32 InMediaFrames = 2)
		{
			if (!Player.IsValid())
			{
				Player = MakeUnique<FBindingTestPlayer>();
				Player->BoundGuid = BindingGuid;
				Player->BoundObject = Texture.Get();
				Player->RootInstance.Initialize(*Sequence, *Player, UMovieSceneCompiledDataManager::GetPrecompiledData());
			}
			Player->Status = InStatus;
			const FMovieSceneEvaluationRange Range(TRange<FFrameTime>(FFrameTime(InFrame)), TickRate, EPlayDirection::Forwards);
			FMovieSceneContext Context(Range, InStatus);
			Context.SetHasJumped(bInJumped);
			Player->RootInstance.EvaluateSynchronousBlocking(Context);
			Rig.Tick(InMediaFrames);
		}

		/** The fake player behind the media player, or null if the media was never opened. */
		TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Fake() const
		{
			return Factory ? Factory->LastPlayer.Pin() : nullptr;
		}

		int32 NumSeeks() const
		{
			const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return FakePlayer.IsValid() ? FakePlayer->SeekRequests.Num() : 0;
		}

		int32 NumSeeksTo(const FTimespan& InTime) const
		{
			const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			int32 Count = 0;
			if (FakePlayer.IsValid())
			{
				for (const FTimespan& Seek : FakePlayer->SeekRequests)
				{
					Count += (Seek == InTime) ? 1 : 0;
				}
			}
			return Count;
		}

		/** Last rate the evaluation asked for, or NaN if none. */
		float LastRate() const
		{
			const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake();
			return (FakePlayer.IsValid() && FakePlayer->RateRequests.Num() > 0) ? FakePlayer->RateRequests.Last() : NAN;
		}

		void SetPlayerTime(const FTimespan& InTime)
		{
			if (const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fake())
			{
				FakePlayer->SetPlayerTime(InTime);
			}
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
		FObjectProperty* PlayerProperty = nullptr;
		TStrongObjectPtr<UMediaTexture> Texture;
		TStrongObjectPtr<ULevelSequence> Sequence;
		UMovieSceneMediaPlayerPropertyTrack* Track = nullptr;
		UMovieSceneMediaPlayerPropertySection* Section = nullptr;
		FGuid BindingGuid;
		TUniquePtr<FBindingTestPlayer> Player;
		bool bIsReady = false;
	};
}

// A section that does not loop pauses the player once the section time is past the end of the media, without seeking there.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlayerPropertyPastEndTest, "Media.Compositing.Contract.PlayerProperty.NotLoopingPausesPastMediaEnd", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingPlayerPropertyPastEndTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayerProperty;

	FPropertyTrackFixture Fixture(*this, TEXT("comp-prop-end://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetPlayerConfig().Duration = FTimespan::FromSeconds(1.0);
	Fixture.GetSection().SetRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(240)));

	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestTrue(TEXT("The player plays inside the media"), Fixture.GetMediaPlayer().IsPlaying()))
	{
		return false;
	}

	// Frame 48 is 2 s, past the 1 s media.
	Fixture.Evaluate(48, EMovieScenePlayerStatus::Playing);
	TestFalse(TEXT("Past the end of the media the player is paused"), Fixture.GetMediaPlayer().IsPlaying());
	TestEqual(TEXT("The pause is a rate 0 request"), Fixture.LastRate(), 0.0f);
	TestEqual(*FString::Printf(TEXT("No seek goes past the end of the media (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(2.0)), 0);
	return true;
}

// A looping section wraps the section time into the media duration before it seeks.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlayerPropertyLoopWrapTest, "Media.Compositing.Contract.PlayerProperty.LoopingWrapsSectionTimeIntoMedia", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingPlayerPropertyLoopWrapTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayerProperty;

	FPropertyTrackFixture Fixture(*this, TEXT("comp-prop-loop://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetPlayerConfig().Duration = FTimespan::FromSeconds(1.0);
	Fixture.GetSection().SetRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(240)));
	Fixture.GetSection().bLoop = true;

	Fixture.Evaluate(6, EMovieScenePlayerStatus::Scrubbing);
	TestTrue(TEXT("A looping section opens the media looping"), Fixture.GetMediaPlayer().IsLooping());

	// Frame 66 is 2.75 s: inside 1 s media that is 0.75 s.
	Fixture.Evaluate(66, EMovieScenePlayerStatus::Scrubbing);
	TestEqual(*FString::Printf(TEXT("The seek lands at the wrapped time (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(0.75)), 1);
	TestEqual(*FString::Printf(TEXT("No seek uses the unwrapped time (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(2.75)), 0);
	return true;
}

// While the player is already playing, only a jump of the sequence moves it; a normal playing frame leaves the media clock alone.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlayerPropertyJumpTest, "Media.Compositing.Contract.PlayerProperty.OnlyJumpSeeksPlayingPlayer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingPlayerPropertyJumpTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayerProperty;

	FPropertyTrackFixture Fixture(*this, TEXT("comp-prop-jump://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	// V1 timing: the media player reports the fake player's time, so the test can move it.
	Fixture.GetPlayerConfig().bUsePlaybackTimingV2 = false;
	Fixture.GetSection().SetRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(240)));
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestTrue(TEXT("The player plays"), Fixture.GetMediaPlayer().IsPlaying()))
	{
		return false;
	}

	Fixture.SetPlayerTime(FTimespan::FromSeconds(5.0));
	const int32 SeeksBefore = Fixture.NumSeeks();
	Fixture.Evaluate(24, EMovieScenePlayerStatus::Playing, false, 0);
	TestEqual(*FString::Printf(TEXT("A playing frame without a jump does not seek (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeks(), SeeksBefore);

	Fixture.SetPlayerTime(FTimespan::FromSeconds(5.0));
	Fixture.Evaluate(36, EMovieScenePlayerStatus::Playing, true, 0);
	TestEqual(*FString::Printf(TEXT("A jump seeks the playing player to the section time (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(1.5)), 1);
	TestTrue(TEXT("The player keeps playing after the jump"), Fixture.GetMediaPlayer().IsPlaying());
	return true;
}

// Pre-roll opens the media paused at the section start; once open, pre-roll keeps it at the start and paused.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlayerPropertyPreRollTest, "Media.Compositing.Contract.PlayerProperty.PreRollOpensPausedAtSectionStart", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingPlayerPropertyPreRollTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayerProperty;

	FPropertyTrackFixture Fixture(*this, TEXT("comp-prop-preroll://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetSection().SetRange(TRange<FFrameNumber>(FFrameNumber(24), FFrameNumber(72)));
	Fixture.GetSection().SetPreRollFrames(12);
	// V1 timing: the media player reports the fake player's time, so the test can move it.
	Fixture.GetPlayerConfig().bUsePlaybackTimingV2 = false;

	Fixture.Evaluate(16, EMovieScenePlayerStatus::Playing);
	if (!TestTrue(TEXT("Pre-roll opened the section's media"), Fixture.Fake().IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("The bound player opened the section's source"), Fixture.GetMediaPlayer().GetUrl(), Fixture.Url);
	TestFalse(TEXT("Pre-roll does not start playback, even while the sequence plays"), Fixture.GetMediaPlayer().IsPlaying());

	Fixture.SetPlayerTime(FTimespan::FromSeconds(3.0));
	const int32 SeeksToStart = Fixture.NumSeeksTo(FTimespan::Zero());
	Fixture.Evaluate(20, EMovieScenePlayerStatus::Playing);
	TestEqual(*FString::Printf(TEXT("Pre-roll seeks a player that drifted back to the section start (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::Zero()), SeeksToStart + 1);
	TestEqual(TEXT("Pre-roll asks for rate 0"), Fixture.LastRate(), 0.0f);
	TestFalse(TEXT("The player stays paused in pre-roll"), Fixture.GetMediaPlayer().IsPlaying());
	return true;
}

// The section restores state when it completes: leaving the section closes the media player it opened.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlayerPropertyRestoreTest, "Media.Compositing.Contract.PlayerProperty.LeavingSectionClosesPlayer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingPlayerPropertyRestoreTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayerProperty;

	FPropertyTrackFixture Fixture(*this, TEXT("comp-prop-restore://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	if (!TestEqual(TEXT("Inside the section the player has the section's media"), Fixture.GetMediaPlayer().GetUrl(), Fixture.Url))
	{
		return false;
	}

	Fixture.Evaluate(60, EMovieScenePlayerStatus::Playing);
	TestTrue(TEXT("After the section the player is closed"), Fixture.GetMediaPlayer().GetUrl().IsEmpty());
	TestFalse(TEXT("After the section the player is not playing"), Fixture.GetMediaPlayer().IsPlaying());
	return true;
}

// Media of unknown duration (zero) is opened, but the section neither seeks nor pauses it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlayerPropertyUnknownDurationTest, "Media.Compositing.Contract.PlayerProperty.UnknownDurationIsNotSought", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingPlayerPropertyUnknownDurationTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayerProperty;

	FPropertyTrackFixture Fixture(*this, TEXT("comp-prop-live://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetPlayerConfig().Duration = FTimespan::Zero();
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Scrubbing);
	TestEqual(TEXT("The bound player opened the section's source"), Fixture.GetMediaPlayer().GetUrl(), Fixture.Url);

	// Frame 36 is 1.5 s; a scrub of known media would seek there and pause.
	Fixture.Evaluate(36, EMovieScenePlayerStatus::Scrubbing);
	TestEqual(*FString::Printf(TEXT("No seek to the scrub time (seeks: %s)"), *Fixture.DescribeSeeks()), Fixture.NumSeeksTo(FTimespan::FromSeconds(1.5)), 0);
	const TSharedPtr<UE::MediaTestSupport::FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = Fixture.Fake();
	TestEqual(TEXT("No rate (pause) request reaches the player"), FakePlayer.IsValid() ? FakePlayer->RateRequests.Num() : -1, 0);
	return true;
}

// A section without a media source does nothing to the bound player.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlayerPropertyNoSourceTest, "Media.Compositing.Contract.PlayerProperty.NoSourceLeavesPlayerAlone", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingPlayerPropertyNoSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayerProperty;

	FPropertyTrackFixture Fixture(*this, TEXT("comp-prop-nosource://"));
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetSection().MediaSource = nullptr;
	Fixture.Evaluate(12, EMovieScenePlayerStatus::Playing);
	TestFalse(TEXT("No player was created for a section without media"), Fixture.Fake().IsValid());
	TestTrue(TEXT("The bound player has no media"), Fixture.GetMediaPlayer().GetUrl().IsEmpty());
	return true;
}

// A bound object whose media player property is empty is skipped, in pre-roll and in the section.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingPlayerPropertyNoPlayerTest, "Media.Compositing.Contract.PlayerProperty.EmptyPlayerPropertyIsSkipped", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingPlayerPropertyNoPlayerTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingPlayerProperty;

	FPropertyTrackFixture Fixture(*this, TEXT("comp-prop-noplayer://"), false);
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.GetSection().SetRange(TRange<FFrameNumber>(FFrameNumber(24), FFrameNumber(72)));
	Fixture.GetSection().SetPreRollFrames(12);
	Fixture.Evaluate(16, EMovieScenePlayerStatus::Playing);
	Fixture.Evaluate(36, EMovieScenePlayerStatus::Playing);
	TestFalse(TEXT("No media was opened without a bound player"), Fixture.Fake().IsValid());
	TestNull(TEXT("The empty property is not filled in"), Fixture.GetBoundPlayerValue());
	TestTrue(TEXT("The unbound media player is untouched"), Fixture.GetMediaPlayer().GetUrl().IsEmpty());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
