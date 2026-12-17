// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "MediaPlayer.h"
#include "MovieScene/MovieSceneMediaPlayerStore.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MovieSceneMediaPlayerStoreTest::Private
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A player rooted the way section data roots the players it makes. */
	UMediaPlayer* MakeRootedPlayer()
	{
		UMediaPlayer* MediaPlayer = NewObject<UMediaPlayer>(GetTransientPackage());
		MediaPlayer->AddToRoot();
		return MediaPlayer;
	}

	/** Undoes MakeRootedPlayer for players the store did not release. */
	void ReleasePlayer(UMediaPlayer* InMediaPlayer)
	{
		if (InMediaPlayer && InMediaPlayer->IsRooted())
		{
			InMediaPlayer->RemoveFromRoot();
		}
	}
}

// A player handed back by a torn down section goes only to that section again, and only once.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieSceneMediaPlayerStoreReuseTest, "Media.Compositing.Contract.PlayerStore.ReleasedPlayerReturnsOnlyToItsSection", UE::MovieSceneMediaPlayerStoreTest::Private::TestFlags)
bool FMovieSceneMediaPlayerStoreReuseTest::RunTest(const FString& Parameters)
{
	using namespace UE::MovieSceneMediaPlayerStoreTest::Private;
	TStrongObjectPtr<UMediaPlayer> SectionA(NewObject<UMediaPlayer>(GetTransientPackage()));
	TStrongObjectPtr<UMediaPlayer> SectionB(NewObject<UMediaPlayer>(GetTransientPackage()));
	UMediaPlayer* MediaPlayer = MakeRootedPlayer();
	{
		FMovieSceneMediaPlayerStore Store;
		Store.ScheduleMediaPlayerForRelease(FObjectKey(SectionA.Get()), MediaPlayer);
		TestNull(TEXT("Another section does not get the player"), Store.TryAcquireMediaPlayer(FObjectKey(SectionB.Get())));
		TestTrue(TEXT("The same section gets its player back"), Store.TryAcquireMediaPlayer(FObjectKey(SectionA.Get())) == MediaPlayer);
		TestNull(TEXT("The player is handed back only once"), Store.TryAcquireMediaPlayer(FObjectKey(SectionA.Get())));
		TestTrue(TEXT("Acquiring keeps the player rooted for the section"), MediaPlayer->IsRooted());
	}
	TestTrue(TEXT("A store does not close a player that was acquired"), MediaPlayer->IsRooted());
	ReleasePlayer(MediaPlayer);
	return true;
}

// Players nobody acquires are closed and unrooted when the store finishes; a second player for the same section
// replaces the first at once.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieSceneMediaPlayerStoreCloseTest, "Media.Compositing.Contract.PlayerStore.UnclaimedPlayersAreClosed", UE::MovieSceneMediaPlayerStoreTest::Private::TestFlags)
bool FMovieSceneMediaPlayerStoreCloseTest::RunTest(const FString& Parameters)
{
	using namespace UE::MovieSceneMediaPlayerStoreTest::Private;
	TStrongObjectPtr<UMediaPlayer> Section(NewObject<UMediaPlayer>(GetTransientPackage()));
	UMediaPlayer* First = MakeRootedPlayer();
	UMediaPlayer* Second = MakeRootedPlayer();
	TStrongObjectPtr<UMediaPlayer> KeepFirst(First);
	TStrongObjectPtr<UMediaPlayer> KeepSecond(Second);
	{
		TSharedPtr<FMovieSceneMediaPlayerStore> Store = MakeShared<FMovieSceneMediaPlayerStore>();
		Store->ScheduleMediaPlayerForRelease(FObjectKey(Section.Get()), First);
		Store->ScheduleMediaPlayerForRelease(FObjectKey(Section.Get()), First);
		TestTrue(TEXT("Handing back the same player twice keeps it"), First->IsRooted());

		Store->ScheduleMediaPlayerForRelease(FObjectKey(Section.Get()), Second);
		TestFalse(TEXT("A replaced player is unrooted at once"), First->IsRooted());
		TestTrue(TEXT("The replacing player stays rooted until the store finishes"), Second->IsRooted());

		FMovieSceneMediaPlayerPriority Priority;
		Priority.Priority = 3;
		Store->SetMediaPlayerPriority(Second, Priority);
		Store.Reset();
	}
	TestFalse(TEXT("An unclaimed player is unrooted when the store finishes"), Second->IsRooted());
	TestTrue(TEXT("An unclaimed player has no media"), Second->IsClosed() || Second->GetUrl().IsEmpty());
	ReleasePlayer(First);
	ReleasePlayer(Second);
	return true;
}

// The row decides first, then the section start: a lower row and an earlier start come first. Only players given a
// priority have one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieSceneMediaPlayerStorePriorityTest, "Media.Compositing.Contract.PlayerStore.PriorityPrefersTopRowThenEarlierStart", UE::MovieSceneMediaPlayerStoreTest::Private::TestFlags)
bool FMovieSceneMediaPlayerStorePriorityTest::RunTest(const FString& Parameters)
{
	FMovieSceneMediaPlayerPriority TopLate;
	TopLate.Priority = 0;
	TopLate.SectionStartFrame = FFrameNumber(100);
	FMovieSceneMediaPlayerPriority LowEarly;
	LowEarly.Priority = 1;
	LowEarly.SectionStartFrame = FFrameNumber(0);
	FMovieSceneMediaPlayerPriority TopEarly;
	TopEarly.Priority = 0;
	TopEarly.SectionStartFrame = FFrameNumber(10);
	const FMovieSceneMediaPlayerPriority TopEarlyCopy = TopEarly;

	TestTrue(TEXT("A lower row is greater than the top row whatever the start"), LowEarly > TopLate);
	TestTrue(TEXT("The top row is less than a lower row"), TopLate < LowEarly);
	TestTrue(TEXT("On the same row the later start is greater"), TopLate > TopEarly);
	TestFalse(TEXT("A priority is not greater than itself"), TopEarly > TopEarlyCopy);
	TestTrue(TEXT("Equal row and start are equal"), TopEarly == TopEarlyCopy);
	TestFalse(TEXT("Different starts are not equal"), TopEarly == TopLate);

	TStrongObjectPtr<UMediaPlayer> First(NewObject<UMediaPlayer>(GetTransientPackage()));
	TStrongObjectPtr<UMediaPlayer> Second(NewObject<UMediaPlayer>(GetTransientPackage()));
	FMovieSceneMediaPlayerStore Store;
	TestFalse(TEXT("A null player has no priority"), Store.GetMediaPlayerPriority(nullptr).IsSet());
	TestFalse(TEXT("A player without a priority has none"), Store.GetMediaPlayerPriority(First.Get()).IsSet());

	Store.SetMediaPlayerPriority(First.Get(), LowEarly);
	Store.SetMediaPlayerPriority(Second.Get(), TopLate);
	const TOptional<FMovieSceneMediaPlayerPriority> FirstPriority = Store.GetMediaPlayerPriority(First.Get());
	const TOptional<FMovieSceneMediaPlayerPriority> SecondPriority = Store.GetMediaPlayerPriority(Second.Get());
	TestTrue(TEXT("The first player keeps its priority"), FirstPriority.IsSet() && FirstPriority.GetValue() == LowEarly);
	TestTrue(TEXT("The second player keeps its priority"), SecondPriority.IsSet() && SecondPriority.GetValue() == TopLate);

	Store.SetMediaPlayerPriority(First.Get(), TopEarly);
	const TOptional<FMovieSceneMediaPlayerPriority> Updated = Store.GetMediaPlayerPriority(First.Get());
	TestTrue(TEXT("Setting a priority again replaces it"), Updated.IsSet() && Updated.GetValue() == TopEarly);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
