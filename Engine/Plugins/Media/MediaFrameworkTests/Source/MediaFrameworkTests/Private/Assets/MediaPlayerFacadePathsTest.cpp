// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "IMediaEventSink.h"
#include "IMediaTimeSource.h"
#include "MediaComponent.h"
#include "MediaPlayer.h"
#include "MediaPlayerTestEventRecorder.h"
#include "MediaPlayerTestFakes.h"
#include "MediaPlaylist.h"
#include "MediaTexture.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaFrameworkTests::AssetsFacadePaths
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

using namespace UE::MediaTestSupport;


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlaylistSkipInvalidTest, "Media.Assets.Contract.PlayerFacadePaths.NextAndPreviousSkipInvalidEntries", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsPlaylistSkipInvalidTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.AddFactory(FName("AssetsSkipPlayer"), TEXT("assets-skip://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);

	// The middle entry has no URL, so it fails validation and must be stepped over in both directions.
	const TArray<FString> Urls = { TEXT("assets-skip://a"), FString(), TEXT("assets-skip://c") };
	TestTrue(TEXT("The play list opens"), MediaPlayer->OpenPlaylist(Rig.MakePlaylist(Urls)));
	Rig.Tick(2);

	AddExpectedMessagePlain(TEXT("Skipped invalid playlist entry"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestTrue(TEXT("Next succeeds"), MediaPlayer->Next());
	Rig.Tick(2);
	TestEqual(TEXT("Next skips the invalid entry"), MediaPlayer->GetPlaylistIndex(), 2);
	TestEqual(TEXT("Next opens the entry after the invalid one"), MediaPlayer->GetUrl(), FString(TEXT("assets-skip://c")));

	TestTrue(TEXT("Previous succeeds"), MediaPlayer->Previous());
	Rig.Tick(2);
	TestEqual(TEXT("Previous skips the invalid entry"), MediaPlayer->GetPlaylistIndex(), 0);
	TestEqual(TEXT("Previous opens the entry before the invalid one"), MediaPlayer->GetUrl(), FString(TEXT("assets-skip://a")));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsNavigationWithoutPlaylistTest, "Media.Assets.Contract.PlayerFacadePaths.NavigationWithoutPlaylistFails", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsNavigationWithoutPlaylistTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("AssetsNoListPlayer"), TEXT("assets-nolist://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);

	TestFalse(TEXT("Next fails before any open"), MediaPlayer->Next());
	TestFalse(TEXT("Previous fails before any open"), MediaPlayer->Previous());
	TestFalse(TEXT("Reopen fails before any open"), MediaPlayer->Reopen());

	// An empty play list can be set without opening anything, and stepping through it does nothing.
	TStrongObjectPtr<UMediaPlaylist> Empty(NewObject<UMediaPlaylist>(GetTransientPackage()));
	TestTrue(TEXT("An empty play list is accepted with no index"), MediaPlayer->OpenPlaylistIndex(Empty.Get(), INDEX_NONE));
	TestFalse(TEXT("Next fails on an empty play list"), MediaPlayer->Next());
	TestFalse(TEXT("Previous fails on an empty play list"), MediaPlayer->Previous());
	Rig.Tick(2);
	TestEqual(TEXT("No native player is created"), Factory.CreatedPlayers.Num(), 0);
	TestTrue(TEXT("No URL is open"), MediaPlayer->GetUrl().IsEmpty());

	AddExpectedMessagePlain(TEXT("called with invalid PlaylistIndex"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("An index past the end of the play list fails"), MediaPlayer->OpenPlaylistIndex(Rig.MakePlaylist({ TEXT("assets-nolist://a") }), 3));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsReopenTest, "Media.Assets.Contract.PlayerFacadePaths.ReopenOpensTheCurrentEntryAgain", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsReopenTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("AssetsReopenPlayer"), TEXT("assets-reopen://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);

	const TArray<FString> Urls = { TEXT("assets-reopen://a"), TEXT("assets-reopen://b"), TEXT("assets-reopen://c") };
	TestTrue(TEXT("The second entry opens"), MediaPlayer->OpenPlaylistIndex(Rig.MakePlaylist(Urls), 1));
	Rig.Tick(2);
	UMediaPlayerTestEventRecorder& Events = Rig.GetEvents(MediaPlayer);
	TestEqual(TEXT("The second entry reports opened"), Events.Count(TEXT("Opened:assets-reopen://b")), 1);
	const TWeakPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FirstPlayer = Factory.LastPlayer;

	TestTrue(TEXT("Reopen succeeds"), MediaPlayer->Reopen());
	Rig.Tick(2);
	TestEqual(TEXT("The same entry is open"), MediaPlayer->GetUrl(), FString(TEXT("assets-reopen://b")));
	TestEqual(TEXT("The play list index is kept"), MediaPlayer->GetPlaylistIndex(), 1);
	TestEqual(TEXT("The entry reports opened a second time"), Events.Count(TEXT("Opened:assets-reopen://b")), 2);
	TestEqual(TEXT("The old media is closed first"), Events.Count(TEXT("Closed")), 1);
	TestTrue(TEXT("The play list is kept"), MediaPlayer->GetPlaylist() != nullptr && MediaPlayer->GetPlaylist()->Num() == 3);
	TestTrue(TEXT("The open media is ready"), MediaPlayer->IsReady());
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsLoopingWithPlaylistTest, "Media.Assets.Contract.PlayerFacadePaths.LoopingIsLeftToMultiEntryPlaylists", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsLoopingWithPlaylistTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("AssetsLoopPlayer"), TEXT("assets-loop://"));

	{
		// With several entries the play list loops by moving to the first entry, so the native player must not loop one entry.
		UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(true);
		const TArray<FString> Urls = { TEXT("assets-loop://a"), TEXT("assets-loop://b") };
		TestTrue(TEXT("Several entries: play list opens"), MediaPlayer->OpenPlaylist(Rig.MakePlaylist(Urls)));
		Rig.Tick(2);
		TestTrue(TEXT("Several entries: playing"), MediaPlayer->IsPlaying());
		MediaPlayer->SetLooping(true);
		const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Native = Factory.LastPlayer.Pin();
		TestTrue(TEXT("Several entries: the native player exists"), Native.IsValid());
		TestFalse(TEXT("Several entries: the native player does not loop"), Native.IsValid() && Native->IsLooping());
		TestFalse(TEXT("Several entries: the media player reports no native looping"), MediaPlayer->IsLooping());
	}
	{
		UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(true);
		TestTrue(TEXT("One entry: play list opens"), MediaPlayer->OpenPlaylist(Rig.MakePlaylist({ TEXT("assets-loop://solo") })));
		Rig.Tick(2);
		TestTrue(TEXT("One entry: playing"), MediaPlayer->IsPlaying());
		TestTrue(TEXT("One entry: looping on while playing is accepted"), MediaPlayer->SetLooping(true));
		const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Native = Factory.LastPlayer.Pin();
		TestTrue(TEXT("One entry: the native player loops"), Native.IsValid() && Native->IsLooping());
		TestTrue(TEXT("One entry: the media player reports looping"), MediaPlayer->IsLooping());
		TestTrue(TEXT("One entry: looping off while playing is accepted"), MediaPlayer->SetLooping(false));
		TestFalse(TEXT("One entry: the native player stops looping"), Native.IsValid() && Native->IsLooping());
		TestTrue(TEXT("One entry: still playing after the loop changes"), MediaPlayer->IsPlaying());
	}
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsQueriesBeforeOpenTest, "Media.Assets.Contract.PlayerFacadePaths.QueriesBeforeOpenAreNeutral", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsQueriesBeforeOpenTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMediaPlayer> MediaPlayer(NewObject<UMediaPlayer>(GetTransientPackage()));

	// Media.Utils.Contract.FacadeRate.QueriesWithoutMediaReportNothing covers time, rate, playing state and rate changes without media.
	TestEqual(TEXT("Duration is zero"), MediaPlayer->GetDuration(), FTimespan::Zero());
	TestFalse(TEXT("Not ready"), MediaPlayer->IsReady());
	TestFalse(TEXT("Rewind fails"), MediaPlayer->Rewind());
	TestFalse(TEXT("Seek fails"), MediaPlayer->Seek(FTimespan::FromSeconds(1.0)));
	TestFalse(TEXT("View field change fails"), MediaPlayer->SetViewField(90.0f, 60.0f, true));
	TestFalse(TEXT("View orientation change fails"), MediaPlayer->SetViewRotation(FRotator(10.0f, 20.0f, 0.0f), true));
	TestTrue(TEXT("No URL"), MediaPlayer->GetUrl().IsEmpty());
	TestEqual(TEXT("No play list index"), MediaPlayer->GetPlaylistIndex(), int32(INDEX_NONE));
	TestEqual(TEXT("No video tracks"), MediaPlayer->GetNumTracks(EMediaPlayerTrack::Video), 0);
	TestEqual(TEXT("No selected track"), MediaPlayer->GetSelectedTrack(EMediaPlayerTrack::Video), int32(INDEX_NONE));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsViewWithoutViewSupportTest, "Media.Assets.Contract.PlayerFacadePaths.ViewChangesFailWhenThePlayerHasNoView", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsViewWithoutViewSupportTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.AddFactory(FName("AssetsViewPlayer"), TEXT("assets-view://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);
	TestTrue(TEXT("The media opens"), MediaPlayer->OpenSource(Rig.MakeSource(TEXT("assets-view://flat"))));
	Rig.Tick(2);

	// A flat video player has no 360 view: the calls must report failure, not pretend the change was applied.
	TestFalse(TEXT("View field change fails"), MediaPlayer->SetViewField(90.0f, 60.0f, true));
	TestFalse(TEXT("View orientation change fails"), MediaPlayer->SetViewRotation(FRotator(0.0f, 45.0f, 0.0f), true));
	TestEqual(TEXT("Horizontal field of view reads zero"), MediaPlayer->GetHorizontalFieldOfView(), 0.0f);
	TestEqual(TEXT("Vertical field of view reads zero"), MediaPlayer->GetVerticalFieldOfView(), 0.0f);
	TestTrue(TEXT("The media stays open"), MediaPlayer->IsReady());
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsTimeDelayTest, "Media.Assets.Contract.PlayerFacadePaths.TimeDelayIsKeptAcrossOpenAndClose", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsTimeDelayTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.AddFactory(FName("AssetsDelayPlayer"), TEXT("assets-delay://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);

	const FTimespan Delay = FTimespan::FromMilliseconds(250.0);
	MediaPlayer->SetTimeDelay(Delay);
	TestEqual(TEXT("The delay is stored before open"), MediaPlayer->GetTimeDelay(), Delay);
	TestTrue(TEXT("The media opens"), MediaPlayer->OpenSource(Rig.MakeSource(TEXT("assets-delay://a"))));
	Rig.Tick(2);
	TestEqual(TEXT("The delay survives the open"), MediaPlayer->GetTimeDelay(), Delay);
	MediaPlayer->Close();
	Rig.Tick(1);
	TestEqual(TEXT("The delay survives the close"), MediaPlayer->GetTimeDelay(), Delay);
	MediaPlayer->SetTimeDelay(FTimespan::Zero());
	TestEqual(TEXT("The delay can be cleared"), MediaPlayer->GetTimeDelay(), FTimespan::Zero());
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsEventMappingTest, "Media.Assets.Contract.PlayerFacadePaths.NativeEventsReachTheMatchingDelegate", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsEventMappingTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("AssetsEventPlayer"), TEXT("assets-event://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);
	TestTrue(TEXT("The media opens"), MediaPlayer->OpenSource(Rig.MakeSource(TEXT("assets-event://a"))));
	Rig.Tick(2);
	const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> Native = Factory.LastPlayer.Pin();
	if (!TestTrue(TEXT("The native player exists"), Native.IsValid()))
	{
		return false;
	}

	struct FMapping
	{
		EMediaEvent Event;
		const TCHAR* Delegate;
	};
	const FMapping Mappings[] =
	{
		{ EMediaEvent::TracksChanged, TEXT("TracksChanged") },
		{ EMediaEvent::SeekCompleted, TEXT("SeekCompleted") },
	};

	UMediaPlayerTestEventRecorder& Events = Rig.GetEvents(MediaPlayer);
	for (const FMapping& Mapping : Mappings)
	{
		const int32 Before = Events.Count(Mapping.Delegate);
		Native->RaiseEvent(Mapping.Event);
		Rig.Tick(1);
		TestEqual(FString::Printf(TEXT("%s is broadcast once for its native event (events: %s)"), Mapping.Delegate, *Events.Join()), Events.Count(Mapping.Delegate) - Before, 1);
	}
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsMediaComponentTest, "Media.Assets.Contract.MediaComponent.OwnsAPausedNonLoopingPlayerAndATexture",
	// Disabled: the editor stopped responding during this test in some runs. Remove this flag when it is stable.
	UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags | EAutomationTestFlags::Disabled)
bool FMediaAssetsMediaComponentTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMediaComponent> First(NewObject<UMediaComponent>(GetTransientPackage()));
	TStrongObjectPtr<UMediaComponent> Second(NewObject<UMediaComponent>(GetTransientPackage()));

	UMediaPlayer* Player = First->GetMediaPlayer();
	UMediaTexture* Texture = First->GetMediaTexture();
	if (!TestNotNull(TEXT("The component creates a media player"), Player) || !TestNotNull(TEXT("The component creates a media texture"), Texture))
	{
		return false;
	}
	TestFalse(TEXT("The player does not play on open"), Player->PlayOnOpen);
	TestFalse(TEXT("The player does not loop"), Player->IsLooping());
	TestTrue(TEXT("The player is owned by the component"), Player->GetOuter() == First.Get());
	TestTrue(TEXT("The texture is owned by the component"), Texture->GetOuter() == First.Get());
	TestTrue(TEXT("Each component has its own player"), Second->GetMediaPlayer() != Player);
	TestTrue(TEXT("Each component has its own texture"), Second->GetMediaTexture() != Texture);
	TestTrue(TEXT("The component activates by itself"), First->bAutoActivate);

	const UMediaComponent* Default = GetDefault<UMediaComponent>();
	TestNull(TEXT("The class default object has no player"), Default->GetMediaPlayer());
	TestNull(TEXT("The class default object has no texture"), Default->GetMediaTexture());
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsTimeStampBeforeOpenTest, "Media.Assets.Contract.TimeSource.TimeStampIsInvalidUntilAFrameIsShown", UE::MediaFrameworkTests::AssetsFacadePaths::TestFlags)
bool FMediaAssetsTimeStampBeforeOpenTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.AddFactory(FName("AssetsStampPlayer"), TEXT("assets-stamp://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);

	// The time stamp is the time of the frame on screen: with no player, or before any frame, it is the invalid stamp,
	// so that Blueprint time sources can tell "no time yet" from "time zero".
	const FMediaTimeStamp Invalid;
	const UMediaTimeStampInfo* Before = MediaPlayer->GetTimeStamp();
	if (!TestNotNull(TEXT("A time stamp object is returned before open"), Before))
	{
		return false;
	}
	TestEqual(TEXT("Before open: the time is the invalid time"), Before->Time, Invalid.Time);
	TestEqual(TEXT("Before open: the sequence index is the invalid index"), Before->SequenceIndex, Invalid.GetIndexValue());

	TestTrue(TEXT("The media opens"), MediaPlayer->OpenSource(Rig.MakeSource(TEXT("assets-stamp://a"))));
	Rig.Tick(2);
	TestTrue(TEXT("The media is ready"), MediaPlayer->IsReady());
	const UMediaTimeStampInfo* Opened = MediaPlayer->GetTimeStamp();
	if (TestNotNull(TEXT("A time stamp object is returned after open"), Opened))
	{
		TestEqual(TEXT("Open without a frame: the time is still the invalid time"), Opened->Time, Invalid.Time);
		TestTrue(TEXT("Each call returns its own object"), Opened != Before);
	}
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
