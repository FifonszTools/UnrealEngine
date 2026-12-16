// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "MediaPlate.h"
#include "MediaPlateComponent.h"
#include "MediaPlateResource.h"
#include "MediaPlayer.h"
#include "MediaPlaylist.h"
#include "MediaSource.h"
#include "Misc/ScopeExit.h"
#include "StreamMediaSource.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaPlate::Tests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A game world with one media plate in it, destroyed when the scope ends. */
	struct FPlateWorld
	{
		UWorld* World = nullptr;
		AMediaPlate* Plate = nullptr;
		UMediaPlateComponent* Component = nullptr;

		explicit FPlateWorld(FAutomationTestBase& InTest)
		{
			if (!GEngine)
			{
				InTest.AddError(TEXT("The engine is not initialized."));
				return;
			}
			// Without shader compilation the plate material reports no texture parameters; that is not what these tests check.
			InTest.AddExpectedMessagePlain(TEXT("doesn't have any texture parameters"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			Plate = World->SpawnActor<AMediaPlate>();
			Component = Plate ? Plate->MediaPlateComponent.Get() : nullptr;
			if (!Component)
			{
				InTest.AddError(TEXT("Could not spawn a media plate with a component."));
			}
		}

		~FPlateWorld()
		{
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}

		bool IsReady() const
		{
			return Component != nullptr;
		}
	};

	UStreamMediaSource* MakeStreamSource(const FString& InUrl)
	{
		UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
		Source->StreamUrl = InUrl;
		return Source;
	}
}

// The resource remembers what the user picked; each selection sets the matching type.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateResourceSelectionTest, "Media.Plate.Contract.Resource.SelectionSetsTypeAndValue", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlateResourceSelectionTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UStreamMediaSource> Source(UE::MediaPlate::Tests::MakeStreamSource(TEXT("https://example.com/clip.m3u8")));
	TStrongObjectPtr<UMediaPlaylist> Playlist(NewObject<UMediaPlaylist>(GetTransientPackage()));

	FMediaPlateResource Resource;
	TestEqual(TEXT("A new resource is an asset resource"), Resource.GetResourceType(), EMediaPlateResourceType::Asset);
	TestNull(TEXT("A new resource has no asset"), Resource.GetMediaAsset());
	TestNull(TEXT("A new resource has no play list"), Resource.GetSourcePlaylist());
	TestTrue(TEXT("A new resource has no external path"), Resource.GetExternalMediaPath().IsEmpty());

	Resource.LoadExternalMedia(TEXT("/media/clip.mov"));
	TestEqual(TEXT("Loading external media selects the external type"), Resource.GetResourceType(), EMediaPlateResourceType::External);
	TestEqual(TEXT("The external path is kept"), FString(Resource.GetExternalMediaPath()), FString(TEXT("/media/clip.mov")));

	Resource.SelectPlaylist(Playlist.Get());
	TestEqual(TEXT("Selecting a play list selects the play list type"), Resource.GetResourceType(), EMediaPlateResourceType::Playlist);
	TestTrue(TEXT("The play list is kept"), Resource.GetSourcePlaylist() == Playlist.Get());

	Resource.SelectAsset(Source.Get());
	TestEqual(TEXT("Selecting an asset selects the asset type"), Resource.GetResourceType(), EMediaPlateResourceType::Asset);
	TestTrue(TEXT("The asset is kept"), Resource.GetMediaAsset() == Source.Get());
	TestTrue(TEXT("Switching type keeps the earlier play list for a later switch back"), Resource.GetSourcePlaylist() == Playlist.Get());
	TestEqual(TEXT("Switching type keeps the earlier external path"), FString(Resource.GetExternalMediaPath()), FString(TEXT("/media/clip.mov")));

	Resource.SetResourceType(EMediaPlateResourceType::External);
	TestEqual(TEXT("SetResourceType changes only the type"), Resource.GetResourceType(), EMediaPlateResourceType::External);
	TestTrue(TEXT("SetResourceType keeps the asset"), Resource.GetMediaAsset() == Source.Get());
	return true;
}

// Selecting a media source asset gives the plate a play list with exactly that source.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateAssetSelectionTest, "Media.Plate.Contract.Component.AssetSelectionBuildsSingleEntryPlaylist", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlateAssetSelectionTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;
	TStrongObjectPtr<UStreamMediaSource> Source(UE::MediaPlate::Tests::MakeStreamSource(TEXT("https://example.com/a.m3u8")));

	Component->SelectMediaSourceAsset(Source.Get());
	TestTrue(TEXT("The selected source is the asset"), Component->GetSelectedMediaSource() == Source.Get());
	UMediaPlaylist* Playlist = Component->GetMediaPlaylist();
	if (!TestNotNull(TEXT("The plate has an active play list"), Playlist))
	{
		return false;
	}
	TestEqual(TEXT("The play list has one entry"), Playlist->Num(), 1);
	TestTrue(TEXT("The entry is the asset"), Playlist->Get(0) == Source.Get());
	TestTrue(TEXT("The proxy reports the asset at index 0"), Component->ProxyGetMediaSourceFromIndex(0) == Source.Get());
	TestNull(TEXT("The proxy reports nothing past the end"), Component->ProxyGetMediaSourceFromIndex(1));
	TestNull(TEXT("The proxy reports nothing for a negative index"), Component->ProxyGetMediaSourceFromIndex(-1));
	return true;
}

// Selecting a play list asset makes it the active play list; no single source is selected then.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaylistSelectionTest, "Media.Plate.Contract.Component.PlaylistSelectionUsesPlaylistAsset", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlatePlaylistSelectionTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;
	TStrongObjectPtr<UMediaPlaylist> Playlist(NewObject<UMediaPlaylist>(GetTransientPackage()));
	UStreamMediaSource* First = UE::MediaPlate::Tests::MakeStreamSource(TEXT("https://example.com/1.m3u8"));
	UStreamMediaSource* Second = UE::MediaPlate::Tests::MakeStreamSource(TEXT("https://example.com/2.m3u8"));
	Playlist->Add(First);
	Playlist->Add(Second);

	Component->SelectMediaPlaylistAsset(Playlist.Get());
	TestTrue(TEXT("The active play list is the play list asset"), Component->GetMediaPlaylist() == Playlist.Get());
	TestNull(TEXT("No single source is selected for a play list"), Component->GetSelectedMediaSource());
	TestTrue(TEXT("The proxy reports the second entry"), Component->ProxyGetMediaSourceFromIndex(1) == Second);

	// Going back to an asset replaces the play list with a new one-entry play list and leaves the asset untouched.
	Component->SelectMediaSourceAsset(First);
	UMediaPlaylist* Active = Component->GetMediaPlaylist();
	TestTrue(TEXT("The play list asset is no longer active"), Active != Playlist.Get());
	TestEqual(TEXT("The play list asset keeps its entries"), Playlist->Num(), 2);
	if (TestNotNull(TEXT("The plate has an active play list"), Active))
	{
		TestEqual(TEXT("The new play list has one entry"), Active->Num(), 1);
	}
	return true;
}

// External media given as a URL becomes a stream source owned by the plate; a path nobody can open gives no source.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateExternalSelectionTest, "Media.Plate.Contract.Component.ExternalMediaSpawnsOwnedSource", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlateExternalSelectionTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;

	const FString Url(TEXT("https://example.com/live/stream.m3u8"));
	Component->SelectExternalMedia(Url);
	UStreamMediaSource* Stream = Cast<UStreamMediaSource>(Component->GetSelectedMediaSource());
	if (TestNotNull(TEXT("A URL gives a stream media source"), Stream))
	{
		TestEqual(TEXT("The stream source plays the URL"), Stream->GetUrl(), Url);
		TestTrue(TEXT("The plate owns the spawned source"), Stream->GetOuter() == Component);
	}
	UMediaPlaylist* Playlist = Component->GetMediaPlaylist();
	if (TestNotNull(TEXT("The plate has an active play list"), Playlist))
	{
		TestEqual(TEXT("The play list has the external source only"), Playlist->Num(), 1);
		TestTrue(TEXT("The play list entry is the external source"), Playlist->Get(0) == Stream);
	}

	// No player registers this extension, so no source can be made and the old source must not stay selected.
	Component->SelectExternalMedia(TEXT("/no/such/folder/clip.unknownmediaext"));
	TestNull(TEXT("An unknown file type gives no source"), Component->GetSelectedMediaSource());
	Playlist = Component->GetMediaPlaylist();
	if (TestNotNull(TEXT("The plate still has an active play list"), Playlist))
	{
		TestEqual(TEXT("The play list is empty, the earlier source is gone"), Playlist->Num(), 0);
	}
	return true;
}

// Clearing the asset must also clear the play list, so the plate does not keep playing the earlier source.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateNullAssetTest, "Media.Plate.Contract.Component.NullAssetClearsPreviousSource", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlateNullAssetTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;
	TStrongObjectPtr<UStreamMediaSource> Source(UE::MediaPlate::Tests::MakeStreamSource(TEXT("https://example.com/a.m3u8")));

	Component->SelectMediaSourceAsset(Source.Get());
	Component->SelectMediaSourceAsset(nullptr);
	TestNull(TEXT("No source is selected"), Component->GetSelectedMediaSource());
	UMediaPlaylist* Playlist = Component->GetMediaPlaylist();
	if (TestNotNull(TEXT("The plate has an active play list"), Playlist))
	{
		TestEqual(TEXT("The play list is empty"), Playlist->Num(), 0);
	}
	TestNull(TEXT("The proxy reports no source"), Component->ProxyGetMediaSourceFromIndex(0));
	return true;
}

// Next and Previous only move within a play list of more than one entry, and Next stops at the end unless looping.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlatePlaylistNavigationTest, "Media.Plate.Contract.Component.PlaylistNavigationGuards", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlatePlaylistNavigationTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;
	TStrongObjectPtr<UStreamMediaSource> Source(UE::MediaPlate::Tests::MakeStreamSource(TEXT("https://example.com/a.m3u8")));

	Component->SelectMediaSourceAsset(Source.Get());
	TestFalse(TEXT("Next does nothing with a single source"), Component->Next());
	TestFalse(TEXT("Previous does nothing with a single source"), Component->Previous());
	TestEqual(TEXT("The play list index stays at 0"), Component->PlaylistIndex, 0);

	TStrongObjectPtr<UMediaPlaylist> Playlist(NewObject<UMediaPlaylist>(GetTransientPackage()));
	Playlist->Add(UE::MediaPlate::Tests::MakeStreamSource(TEXT("https://example.com/1.m3u8")));
	Playlist->Add(UE::MediaPlate::Tests::MakeStreamSource(TEXT("https://example.com/2.m3u8")));
	Component->SelectMediaPlaylistAsset(Playlist.Get());

	Component->PlaylistIndex = 0;
	TestFalse(TEXT("Previous does nothing on the first entry"), Component->Previous());
	TestEqual(TEXT("Previous on the first entry keeps the index"), Component->PlaylistIndex, 0);

	Component->SetLoop(false);
	TestFalse(TEXT("GetLoop reports the loop setting"), Component->GetLoop());
	Component->PlaylistIndex = 1;
	TestFalse(TEXT("Next does nothing on the last entry when not looping"), Component->Next());
	TestEqual(TEXT("Next on the last entry keeps the index"), Component->PlaylistIndex, 1);

	Component->SetLoop(true);
	TestTrue(TEXT("GetLoop reports the loop setting"), Component->GetLoop());
	TestFalse(TEXT("A play list plate does not loop the single source in the player"), Component->GetMediaPlayer() && Component->GetMediaPlayer()->IsLooping());
	return true;
}

// The plate stores its aspect ratio in the mesh scale: width over height, with 0 meaning square.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateAspectRatioTest, "Media.Plate.Contract.Component.AspectRatioRoundTrip", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlateAspectRatioTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;
	if (!TestNotNull(TEXT("The plate has a mesh"), Component->StaticMeshComponent.Get()))
	{
		return false;
	}

	Component->SetAspectRatio(16.0f / 9.0f);
	TestEqual(TEXT("A 16:9 ratio is read back"), Component->GetAspectRatio(), 16.0f / 9.0f, 1.0e-4f);
	const FVector Scale = Component->StaticMeshComponent->GetRelativeScale3D();
	TestEqual(TEXT("The width scale stays 1"), Scale.Y, 1.0, 1.0e-6);
	TestEqual(TEXT("The height scale is the inverse ratio"), Scale.Z, 9.0 / 16.0, 1.0e-4);

	Component->SetAspectRatio(0.5f);
	TestEqual(TEXT("A portrait ratio is read back"), Component->GetAspectRatio(), 0.5f, 1.0e-5f);

	Component->SetAspectRatio(0.0f);
	TestEqual(TEXT("A ratio of 0 gives a square plate"), Component->GetAspectRatio(), 1.0f, 1.0e-6f);

	Component->SetIsAspectRatioAuto(false);
	TestFalse(TEXT("Automatic aspect ratio can be turned off"), Component->GetIsAspectRatioAuto());
	Component->SetIsAspectRatioAuto(true);
	TestTrue(TEXT("Automatic aspect ratio can be turned on"), Component->GetIsAspectRatioAuto());
	return true;
}

// Letterbox bars fill the space between the plate and the screen ratio, and go away when not needed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateLetterboxTest, "Media.Plate.Contract.Component.LetterboxBarsMatchScreenRatio", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlateLetterboxTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;

	// A 2:1 plate on a 1:1 screen: the plate is 50 high (half extent 25), the screen 100 (half extent 50), so each bar has a
	// half extent of 12.5 and sits 37.5 above or below the center.
	Component->SetAspectRatio(2.0f);
	Component->SetLetterboxAspectRatio(1.0f);
	TestEqual(TEXT("The screen ratio is stored"), Component->GetLetterboxAspectRatio(), 1.0f);
	if (!TestEqual(TEXT("Two letterbox bars are made"), Component->Letterboxes.Num(), 2))
	{
		return false;
	}
	TArray<double> BarHeights;
	for (const TObjectPtr<UStaticMeshComponent>& Bar : Component->Letterboxes)
	{
		if (!TestNotNull(TEXT("The bar exists"), Bar.Get()))
		{
			return false;
		}
		TestTrue(TEXT("The bar is visible"), Bar->IsVisible());
		TestEqual(TEXT("The bar height scale is a quarter"), Bar->GetRelativeScale3D().Z, 0.25, 1.0e-4);
		BarHeights.Add(Bar->GetRelativeLocation().Z);
	}
	BarHeights.Sort();
	TestEqual(TEXT("One bar is below the plate"), BarHeights[0], -37.5, 1.0e-3);
	TestEqual(TEXT("One bar is above the plate"), BarHeights[1], 37.5, 1.0e-3);

	// A screen wider than the plate needs no bars.
	Component->SetLetterboxAspectRatio(4.0f);
	for (const TObjectPtr<UStaticMeshComponent>& Bar : Component->Letterboxes)
	{
		TestFalse(TEXT("The bar is hidden when the screen is wider than the plate"), Bar && Bar->IsVisible());
	}

	// A negative ratio means no letterbox, as 0 does.
	Component->SetLetterboxAspectRatio(-3.0f);
	TestEqual(TEXT("A negative screen ratio is stored as 0"), Component->GetLetterboxAspectRatio(), 0.0f);
	TestEqual(TEXT("The bars are removed"), Component->Letterboxes.Num(), 0);
	return true;
}

// Play, reverse, pause and the proxy rate all record the intended rate that the plate then applies to its player.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateControlsTest, "Media.Plate.Contract.Component.ControlsRecordIntendedRate", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlateControlsTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;

	Component->Play();
	TestEqual(TEXT("Play asks for rate 1"), Component->GetProxyRate(), 1.0f);
	Component->PlayReverse();
	TestEqual(TEXT("PlayReverse asks for rate -1"), Component->GetProxyRate(), -1.0f);
	Component->Pause();
	TestEqual(TEXT("Pause asks for rate 0"), Component->GetProxyRate(), 0.0f);
	TestTrue(TEXT("SetProxyRate is accepted"), Component->SetProxyRate(0.5f));
	TestEqual(TEXT("SetProxyRate sets the rate"), Component->GetProxyRate(), 0.5f);

	// With no media, the fast forward and rewind buttons start from normal speed.
	UMediaPlayer* Player = Component->GetMediaPlayer();
	if (TestNotNull(TEXT("The plate has a player"), Player))
	{
		TestEqual(TEXT("Fast forward from a stopped player is double speed"), UMediaPlateComponent::GetForwardRate(Player), 2.0f);
		TestEqual(TEXT("Rewind from a stopped player is normal reverse speed"), UMediaPlateComponent::GetReverseRate(Player), -1.0f);
	}
	return true;
}

// Open records the wish to play and starts at the first play list entry; Close clears every wish to play.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenCloseTest, "Media.Plate.Contract.Component.CloseClearsPlayIntent", UE::MediaPlate::Tests::TestFlags)
bool FMediaPlateOpenCloseTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::Tests::FPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;
	Component->SelectMediaSourceAsset(nullptr);

	// The plate has nothing to open, which it reports when it is visible.
	AddExpectedMessagePlain(TEXT("Open Failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	Component->PlaylistIndex = 1;
	Component->Open();
	TestTrue(TEXT("Open marks the plate as playing"), Component->IsMediaPlatePlaying());
	TestEqual(TEXT("Open starts at the first entry"), Component->PlaylistIndex, 0);

	Component->PlaylistIndex = 1;
	Component->Close();
	TestFalse(TEXT("Close marks the plate as not playing"), Component->IsMediaPlatePlaying());
	TestFalse(TEXT("Close drops the wish to play when visible"), Component->GetWantsToPlayWhenVisible());
	TestEqual(TEXT("Close resets the play list index"), Component->PlaylistIndex, 0);
	TestFalse(TEXT("The player plays nothing"), Component->GetMediaPlayer() && Component->GetMediaPlayer()->IsPlaying());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
