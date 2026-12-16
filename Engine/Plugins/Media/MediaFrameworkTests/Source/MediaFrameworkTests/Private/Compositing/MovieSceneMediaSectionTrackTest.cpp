// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Evaluation/MovieSceneCompletionMode.h"
#include "Misc/FrameRate.h"
#include "Misc/QualifiedFrameTime.h"
#include "MediaPlayer.h"
#include "MediaPlayerTestFakes.h"
#include "MediaSampleQueue.h"
#include "MovieScene.h"
#include "MovieSceneMediaData.h"
#include "MovieSceneMediaSection.h"
#include "MovieSceneMediaTrack.h"
#include "MovieSceneObjectBindingID.h"
#include "StreamMediaSource.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace UE::MediaFrameworkTests::CompositingSectionTrack
{
	const FFrameRate TickRate(24, 1);

	/** A movie scene at 24 ticks per second, kept alive for the test. */
	UMovieScene* MakeMovieScene(TStrongObjectPtr<UMovieScene>& OutKeepAlive)
	{
		UMovieScene* MovieScene = NewObject<UMovieScene>(GetTransientPackage(), NAME_None, RF_Transient);
		MovieScene->SetTickResolutionDirectly(TickRate);
		MovieScene->SetDisplayRate(TickRate);
		OutKeepAlive.Reset(MovieScene);
		return MovieScene;
	}

	UMovieSceneMediaSection* AddSection(UMovieSceneMediaTrack& InTrack, int32 InStart, int32 InEnd, int32 InRow = 0)
	{
		UMovieSceneMediaSection* Section = CastChecked<UMovieSceneMediaSection>(InTrack.CreateNewSection());
		Section->SetRange(TRange<FFrameNumber>(FFrameNumber(InStart), FFrameNumber(InEnd)));
		Section->SetRowIndex(InRow);
		InTrack.AddSection(*Section);
		return Section;
	}

	UStreamMediaSource* MakeUnplayableSource()
	{
		UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
		Source->StreamUrl = TEXT("compositing-test-unplayable://clip");
		return Source;
	}
}

// A new section plays media the way Sequencer expects: looping hint on, can open, half a second of preroll, restores state.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingSectionDefaultsTest, "Media.Compositing.Contract.Section.Defaults", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingSectionDefaultsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingSectionTrack;

	TStrongObjectPtr<UMovieScene> KeepAlive;
	UMovieScene* MovieScene = MakeMovieScene(KeepAlive);
	MovieScene->SetTickResolutionDirectly(FFrameRate(24000, 1));
	UMovieSceneMediaTrack* Track = MovieScene->AddTrack<UMovieSceneMediaTrack>();
	UMovieSceneMediaSection* Section = CastChecked<UMovieSceneMediaSection>(Track->CreateNewSection());

	TestTrue(TEXT("Looping hint is on"), Section->bLooping);
	TestEqual(TEXT("No start frame offset"), Section->StartFrameOffset, FFrameNumber(0));
	TestEqual(TEXT("Proxy index is zero"), Section->MediaSourceProxyIndex, 0);
	TestFalse(TEXT("No external player"), Section->bUseExternalMediaPlayer);
	TestEqual(TEXT("Frame rate alignment defaults to 24 fps"), Section->FrameRateAlignment, FFrameRate(24, 1));
	TestEqual(TEXT("Preroll is half a second of the movie scene's tick resolution"), Section->GetPreRollFrames(), 12000);
	TestEqual(TEXT("Completion restores state"), Section->EvalOptions.CompletionMode, EMovieSceneCompletionMode::RestoreState);
	TestEqual(TEXT("Blend type is absolute"), Section->GetBlendType().Get(), EMovieSceneBlendType::Absolute);

	bool bCanBeOpen = false;
	TestTrue(TEXT("The can-be-open channel has a value without keys"), Section->ChannelCanPlayerBeOpen.Evaluate(FFrameTime(100), bCanBeOpen));
	TestTrue(TEXT("The player can be open by default"), bCanBeOpen);

	UMovieSceneMediaSection* LooseSection = NewObject<UMovieSceneMediaSection>(GetTransientPackage());
	TestEqual(TEXT("Outside a movie scene, preroll is half a second at 24 fps"), LooseSection->GetPreRollFrames(), 12);
	return true;
}

// Adding media places a one second section at the requested time, on a free row when the time is taken.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingTrackAddMediaSourceTest, "Media.Compositing.Contract.Track.AddMediaSourcePlacesSection", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingTrackAddMediaSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingSectionTrack;

	using namespace UE::MediaTestSupport;

	// The track probes the media duration with its own player; a fake plug-in lets that open succeed quietly.
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.AddFactory(FName("CompositingTrackAddPlayer"), TEXT("comp-track-add://"));

	TStrongObjectPtr<UMovieScene> KeepAlive;
	UMovieScene* MovieScene = MakeMovieScene(KeepAlive);
	UMovieSceneMediaTrack* Track = MovieScene->AddTrack<UMovieSceneMediaTrack>();
	UStreamMediaSource* Source = Rig.MakeSource(TEXT("comp-track-add://clip"));

	UMovieSceneMediaSection* First = Cast<UMovieSceneMediaSection>(Track->AddNewMediaSource(*Source, FFrameNumber(48)));
	if (!TestNotNull(TEXT("First section"), First))
	{
		return false;
	}
	TestEqual(TEXT("First section starts at the requested time"), First->GetInclusiveStartFrame(), FFrameNumber(48));
	TestEqual(TEXT("First section lasts one second"), First->GetExclusiveEndFrame(), FFrameNumber(72));
	TestEqual(TEXT("First section plays the source"), First->GetMediaSource(), static_cast<UMediaSource*>(Source));
	TestEqual(TEXT("First section is on row 0"), First->GetRowIndex(), 0);
	TestTrue(TEXT("The track owns the first section"), Track->HasSection(*First));

	UMovieSceneMediaSection* Overlapping = Cast<UMovieSceneMediaSection>(Track->AddNewMediaSource(*Source, FFrameNumber(60)));
	if (!TestNotNull(TEXT("Overlapping section"), Overlapping))
	{
		return false;
	}
	TestEqual(TEXT("A section over a taken time goes to the next row"), Overlapping->GetRowIndex(), 1);

	UMovieSceneMediaSection* Later = Cast<UMovieSceneMediaSection>(Track->AddNewMediaSourceOnRow(*Source, FFrameNumber(200), 0));
	if (!TestNotNull(TEXT("Later section"), Later))
	{
		return false;
	}
	TestEqual(TEXT("A free time on a requested row keeps that row"), Later->GetRowIndex(), 0);
	TestEqual(TEXT("The track holds three sections"), Track->GetAllSections().Num(), 3);

	// A proxy section without a source has nothing to measure; the probe player says so.
	AddExpectedMessagePlain(TEXT("OpenSource called with null MediaSource"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	const FMovieSceneObjectBindingID NoBinding;
	UMovieSceneMediaSection* ProxySection = Cast<UMovieSceneMediaSection>(Track->AddNewMediaSourceProxy(nullptr, NoBinding, 2, FFrameNumber(300)));
	if (TestNotNull(TEXT("Proxy section"), ProxySection))
	{
		TestNull(TEXT("A proxy section has no media source of its own"), ProxySection->GetMediaSource());
		TestEqual(TEXT("A proxy section keeps the proxy index"), ProxySection->MediaSourceProxyIndex, 2);
	}
	return true;
}

// Removing sections, by reference or by index, leaves the track consistent; only media sections are supported.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingTrackRemoveSectionTest, "Media.Compositing.Contract.Track.RemoveSectionsAndSupportedType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingTrackRemoveSectionTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingSectionTrack;

	TStrongObjectPtr<UMovieScene> KeepAlive;
	UMovieScene* MovieScene = MakeMovieScene(KeepAlive);
	UMovieSceneMediaTrack* Track = MovieScene->AddTrack<UMovieSceneMediaTrack>();

	TestTrue(TEXT("A new track is empty"), Track->IsEmpty());
	TestTrue(TEXT("Media sections are supported"), Track->SupportsType(UMovieSceneMediaSection::StaticClass()));
	TestFalse(TEXT("Other section types are not supported"), Track->SupportsType(UMovieSceneSection::StaticClass()));
	TestTrue(TEXT("The track supports rows"), Track->SupportsMultipleRows());

	UMovieSceneMediaSection* A = AddSection(*Track, 0, 24);
	UMovieSceneMediaSection* B = AddSection(*Track, 24, 48);
	UMovieSceneMediaSection* C = AddSection(*Track, 48, 72);
	TestFalse(TEXT("A track with sections is not empty"), Track->IsEmpty());

	Track->RemoveSection(*B);
	TestFalse(TEXT("A removed section is gone"), Track->HasSection(*B));
	TestEqual(TEXT("Two sections remain"), Track->GetAllSections().Num(), 2);

	Track->RemoveSectionAt(0);
	TestFalse(TEXT("The section at index 0 is gone"), Track->HasSection(*A));
	TestTrue(TEXT("The last section is kept"), Track->HasSection(*C));

	Track->RemoveSection(*C);
	TestTrue(TEXT("A track without sections is empty"), Track->IsEmpty());
	return true;
}

// On a track bound to an object, overlapping sections get distinct texture indices and a finished section frees its index.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingTrackTextureIndicesTest, "Media.Compositing.Contract.Track.TextureIndicesFollowOverlap", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingTrackTextureIndicesTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingSectionTrack;

	TStrongObjectPtr<UMovieScene> KeepAlive;
	UMovieScene* MovieScene = MakeMovieScene(KeepAlive);
	const FGuid Binding = MovieScene->AddPossessable(TEXT("MediaPlate"), UObject::StaticClass());
	UMovieSceneMediaTrack* Track = MovieScene->AddTrack<UMovieSceneMediaTrack>(Binding);
	if (!TestNotNull(TEXT("Bound media track"), Track))
	{
		return false;
	}

	UMovieSceneMediaSection* A = AddSection(*Track, 0, 48, 0);
	UMovieSceneMediaSection* B = AddSection(*Track, 24, 72, 1);
	UMovieSceneMediaSection* C = AddSection(*Track, 48, 96, 0);
	UMovieSceneMediaSection* D = AddSection(*Track, 60, 100, 2);

	TestEqual(TEXT("A uses texture 0"), A->TextureIndex, 0);
	TestEqual(TEXT("B overlaps A and uses texture 1"), B->TextureIndex, 1);
	TestEqual(TEXT("C starts where A ends and reuses texture 0"), C->TextureIndex, 0);
	TestEqual(TEXT("D overlaps B and C and uses texture 2"), D->TextureIndex, 2);

	Track->RemoveSection(*B);
	TestEqual(TEXT("After removing B, A keeps texture 0"), A->TextureIndex, 0);
	TestEqual(TEXT("After removing B, C keeps texture 0"), C->TextureIndex, 0);
	TestEqual(TEXT("After removing B, D moves to texture 1"), D->TextureIndex, 1);
	return true;
}

// Trimming the left edge moves the media offset with it, so the frame under the play head does not change.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingSectionTrimTest, "Media.Compositing.Contract.Section.TrimKeepsMediaUnderPlayhead", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingSectionTrimTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingSectionTrack;

	TStrongObjectPtr<UMovieScene> KeepAlive;
	UMovieScene* MovieScene = MakeMovieScene(KeepAlive);
	UMovieSceneMediaTrack* Track = MovieScene->AddTrack<UMovieSceneMediaTrack>();
	UMovieSceneMediaSection* Section = AddSection(*Track, 24, 72);
	Section->StartFrameOffset = FFrameNumber(6);
	UMovieSceneSection* BaseSection = Section;

	BaseSection->TrimSection(FQualifiedFrameTime(FFrameTime(36), TickRate), true, false);
	TestEqual(TEXT("Left trim moves the start"), Section->GetInclusiveStartFrame(), FFrameNumber(36));
	TestEqual(TEXT("Left trim adds the trimmed frames to the offset"), Section->StartFrameOffset, FFrameNumber(18));
	TestEqual(TEXT("The offset time reports the offset"), BaseSection->GetOffsetTime().Get(FFrameTime(-1)), FFrameTime(18));

	BaseSection->TrimSection(FQualifiedFrameTime(FFrameTime(60), TickRate), false, false);
	TestEqual(TEXT("Right trim moves the end"), Section->GetExclusiveEndFrame(), FFrameNumber(60));
	TestEqual(TEXT("Right trim keeps the offset"), Section->StartFrameOffset, FFrameNumber(18));
	return true;
}

// Splitting gives the right half an offset that continues the media; the left half keeps its offset.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingSectionSplitTest, "Media.Compositing.Contract.Section.SplitContinuesMedia", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingSectionSplitTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingSectionTrack;

	TStrongObjectPtr<UMovieScene> KeepAlive;
	UMovieScene* MovieScene = MakeMovieScene(KeepAlive);
	UMovieSceneMediaTrack* Track = MovieScene->AddTrack<UMovieSceneMediaTrack>();
	UMovieSceneMediaSection* Section = AddSection(*Track, 24, 72);
	Section->StartFrameOffset = FFrameNumber(6);
	Section->bLooping = false;

	UMovieSceneSection* BaseSection = Section;
	UMovieSceneMediaSection* Right = Cast<UMovieSceneMediaSection>(BaseSection->SplitSection(FQualifiedFrameTime(FFrameTime(48), TickRate), false));
	if (!TestNotNull(TEXT("Split returns the right half"), Right))
	{
		return false;
	}
	TestEqual(TEXT("Left half ends at the split"), Section->GetExclusiveEndFrame(), FFrameNumber(48));
	TestEqual(TEXT("Left half keeps its offset"), Section->StartFrameOffset, FFrameNumber(6));
	TestEqual(TEXT("Right half starts at the split"), Right->GetInclusiveStartFrame(), FFrameNumber(48));
	TestEqual(TEXT("Right half ends where the section ended"), Right->GetExclusiveEndFrame(), FFrameNumber(72));
	TestEqual(TEXT("Right half continues the media"), Right->StartFrameOffset, FFrameNumber(30));
	TestFalse(TEXT("Right half copies the looping setting"), Right->bLooping);
	TestTrue(TEXT("The track owns the right half"), Track->HasSection(*Right));
	return true;
}

// Changing the tick resolution converts the media offset to the new rate, rounding down.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingSectionMigrateTest, "Media.Compositing.Contract.Section.MigrateFrameTimesConvertsOffset", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingSectionMigrateTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingSectionTrack;

	UMovieSceneMediaSection* Section = NewObject<UMovieSceneMediaSection>(GetTransientPackage());
	UMovieSceneSection* BaseSection = Section;

	Section->StartFrameOffset = FFrameNumber(10);
	BaseSection->MigrateFrameTimes(FFrameRate(24, 1), FFrameRate(60, 1));
	TestEqual(TEXT("10 frames at 24 fps are 25 frames at 60 fps"), Section->StartFrameOffset, FFrameNumber(25));

	Section->StartFrameOffset = FFrameNumber(7);
	BaseSection->MigrateFrameTimes(FFrameRate(24, 1), FFrameRate(10, 1));
	TestEqual(TEXT("7 frames at 24 fps round down to 2 frames at 10 fps"), Section->StartFrameOffset, FFrameNumber(2));

	Section->StartFrameOffset = FFrameNumber(0);
	BaseSection->MigrateFrameTimes(FFrameRate(24, 1), FFrameRate(60, 1));
	TestEqual(TEXT("A zero offset stays zero"), Section->StartFrameOffset, FFrameNumber(0));
	return true;
}

// The proxy binding and index are stored as given; the media source getter never substitutes the proxy.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingSectionProxySettingsTest, "Media.Compositing.Contract.Section.ProxySettingsKeepMediaSource", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingSectionProxySettingsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::CompositingSectionTrack;

	UMovieSceneMediaSection* Section = NewObject<UMovieSceneMediaSection>(GetTransientPackage());
	UStreamMediaSource* Source = MakeUnplayableSource();
	Section->SetMediaSource(Source);
	TestFalse(TEXT("No proxy binding by default"), Section->GetMediaSourceProxy().IsValid());

	const FGuid ProxyGuid = FGuid::NewGuid();
	const FMovieSceneObjectBindingID ProxyBinding = UE::MovieScene::FRelativeObjectBindingID(ProxyGuid);
	Section->SetMediaSourceProxy(ProxyBinding, 3);
	TestTrue(TEXT("The proxy binding is valid"), Section->GetMediaSourceProxy().IsValid());
	TestEqual(TEXT("The proxy binding is the one set"), Section->GetMediaSourceProxy().GetGuid(), ProxyGuid);
	TestEqual(TEXT("The proxy index is the one set"), Section->MediaSourceProxyIndex, 3);
	TestEqual(TEXT("The media source getter returns the section's own source"), Section->GetMediaSource(), static_cast<UMediaSource*>(Source));

	Section->SetMediaSourceProxy(FMovieSceneObjectBindingID(), 0);
	TestFalse(TEXT("An invalid binding clears the proxy"), Section->GetMediaSourceProxy().IsValid());
	return true;
}

// Section data seeks a looping player to the requested time wrapped into the media duration once the media opens.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingDataSeekOnOpenLoopTest, "Media.Compositing.Contract.Data.SeekOnOpenWrapsWhenLooping", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingDataSeekOnOpenLoopTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("CompositingDataLoopPlayer"), TEXT("comp-data-loop://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(true);
	{
		FMovieSceneMediaPlaybackParams PlaybackParams;
		PlaybackParams.bIsLooping = true;
		PlaybackParams.FrameDuration = FTimespan::FromSeconds(1.0 / 30.0);

		FMovieSceneMediaData Data;
		Data.Setup(nullptr, nullptr, MediaPlayer, nullptr, 0, 0, PlaybackParams);
		TestEqual(TEXT("The section data uses the external player"), Data.GetMediaPlayer(), MediaPlayer);
		TestFalse(TEXT("The section data turns play on open off"), MediaPlayer->PlayOnOpen);

		Data.SeekOnOpen(FTimespan::FromSeconds(12.0));
		MediaPlayer->OpenSource(Rig.MakeSource(TEXT("comp-data-loop://clip")));
		Rig.Tick(2);

		const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Fake = Factory.LastPlayer.Pin();
		if (TestTrue(TEXT("The fake player was created"), Fake.IsValid()))
		{
			TestEqual(TEXT("One seek on open"), Fake->SeekRequests.Num(), 1);
			if (Fake->SeekRequests.Num() > 0)
			{
				TestEqual(TEXT("12 s in 10 s of looping media is 2 s"), Fake->SeekRequests[0], FTimespan::FromSeconds(2.0));
			}
			TestTrue(TEXT("The player is paused for the seek"), Fake->RateRequests.Contains(0.0f));
			TestFalse(TEXT("The player is not started"), Fake->RateRequests.ContainsByPredicate([](float Rate) { return Rate != 0.0f; }));
		}
		TestTrue(TEXT("The player loops as the section asks"), MediaPlayer->IsLooping());
	}
	return true;
}

// Without looping, a time past the end is clamped to just before the end, within half a frame.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingDataSeekOnOpenClampTest, "Media.Compositing.Contract.Data.SeekOnOpenClampsWithoutLooping", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingDataSeekOnOpenClampTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("CompositingDataClampPlayer"), TEXT("comp-data-clamp://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);
	{
		FMovieSceneMediaPlaybackParams PlaybackParams;
		PlaybackParams.bIsLooping = false;
		PlaybackParams.FrameDuration = FTimespan::FromSeconds(1.0 / 30.0);

		FMovieSceneMediaData Data;
		Data.Setup(nullptr, nullptr, MediaPlayer, nullptr, 0, 0, PlaybackParams);
		Data.SeekOnOpen(FTimespan::FromSeconds(12.0));
		MediaPlayer->OpenSource(Rig.MakeSource(TEXT("comp-data-clamp://clip")));
		Rig.Tick(2);

		const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Fake = Factory.LastPlayer.Pin();
		if (TestTrue(TEXT("The fake player was created"), Fake.IsValid()) && TestEqual(TEXT("One seek on open"), Fake->SeekRequests.Num(), 1))
		{
			const FTimespan Seek = Fake->SeekRequests[0];
			TestTrue(TEXT("The seek is before the end of the media"), Seek < FTimespan::FromSeconds(10.0));
			TestTrue(TEXT("The seek is within half a frame of the end"), Seek >= FTimespan::FromSeconds(10.0 - 0.5 / 30.0) - FTimespan(1));
		}
		TestFalse(TEXT("The player does not loop"), MediaPlayer->IsLooping());
	}
	return true;
}

// The seek on open is used once; media opened later, or without a request, is not seeked.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingDataSeekOnOpenOnceTest, "Media.Compositing.Contract.Data.SeekOnOpenIsUsedOnce", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingDataSeekOnOpenOnceTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("CompositingDataOncePlayer"), TEXT("comp-data-once://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);
	{
		FMovieSceneMediaPlaybackParams PlaybackParams;
		PlaybackParams.FrameDuration = FTimespan::FromSeconds(1.0 / 30.0);

		FMovieSceneMediaData Data;
		Data.Setup(nullptr, nullptr, MediaPlayer, nullptr, 0, 0, PlaybackParams);

		MediaPlayer->OpenSource(Rig.MakeSource(TEXT("comp-data-once://first")));
		Rig.Tick(2);
		TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Fake = Factory.LastPlayer.Pin();
		if (TestTrue(TEXT("The first fake player was created"), Fake.IsValid()))
		{
			TestEqual(TEXT("No seek without a request"), Fake->SeekRequests.Num(), 0);
		}

		Data.SeekOnOpen(FTimespan::FromSeconds(3.0));
		MediaPlayer->OpenSource(Rig.MakeSource(TEXT("comp-data-once://second")));
		Rig.Tick(2);
		Fake = Factory.LastPlayer.Pin();
		const int32 SeeksAfterSecondOpen = Fake.IsValid() ? Fake->SeekRequests.Num() : 0;
		if (TestTrue(TEXT("The second fake player was created"), Fake.IsValid()) && TestEqual(TEXT("One seek after the requested open"), SeeksAfterSecondOpen, 1))
		{
			TestEqual(TEXT("The seek goes to the requested time"), Fake->SeekRequests[0], FTimespan::FromSeconds(3.0));
		}

		// The facade may reuse the fake player for the next media, so count the seeks made from here on.
		MediaPlayer->OpenSource(Rig.MakeSource(TEXT("comp-data-once://third")));
		Rig.Tick(2);
		const bool bReused = (Factory.LastPlayer.Pin() == Fake);
		Fake = Factory.LastPlayer.Pin();
		if (TestTrue(TEXT("A fake player plays the third media"), Fake.IsValid()))
		{
			TestEqual(TEXT("The request is not used again"), Fake->SeekRequests.Num(), bReused ? SeeksAfterSecondOpen : 0);
		}
	}
	return true;
}

// Without a store or an external player, section data makes its own player, keeps it rooted while used, and lets it go.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCompositingDataOwnPlayerTest, "Media.Compositing.Contract.Data.OwnPlayerIsRootedThenReleased", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaCompositingDataOwnPlayerTest::RunTest(const FString& Parameters)
{
	TWeakObjectPtr<UMediaPlayer> WeakPlayer;
	{
		FMovieSceneMediaData Data;
		Data.Setup(nullptr, nullptr, nullptr, nullptr, 1, 2, FMovieSceneMediaPlaybackParams());
		UMediaPlayer* MediaPlayer = Data.GetMediaPlayer();
		if (!TestNotNull(TEXT("Section data creates a player"), MediaPlayer))
		{
			return false;
		}
		WeakPlayer = MediaPlayer;
		TestTrue(TEXT("The player is rooted while the section uses it"), MediaPlayer->IsRooted());
		TestFalse(TEXT("The player does not play on open"), MediaPlayer->PlayOnOpen);
		TestEqual(TEXT("Layer index is kept"), Data.GetProxyLayerIndex(), 1);
		TestEqual(TEXT("Texture index is kept"), Data.GetProxyTextureIndex(), 2);
		TestNull(TEXT("No proxy object"), Data.GetPlayerProxy());
		TestNull(TEXT("No proxy texture without a proxy"), Data.GetProxyMediaTexture());

		const TSharedPtr<FMediaTextureSampleQueue> Queue = Data.TransferSampleQueue();
		TestTrue(TEXT("The first transfer hands over the preroll sample queue"), Queue.IsValid());
		TestFalse(TEXT("The queue is handed over only once"), Data.TransferSampleQueue().IsValid());
	}
	if (TestTrue(TEXT("The player object still exists until garbage collection"), WeakPlayer.IsValid()))
	{
		TestFalse(TEXT("The player is no longer rooted after the section data is gone"), WeakPlayer->IsRooted());
		TestTrue(TEXT("The player has no media"), WeakPlayer->GetUrl().IsEmpty());
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
