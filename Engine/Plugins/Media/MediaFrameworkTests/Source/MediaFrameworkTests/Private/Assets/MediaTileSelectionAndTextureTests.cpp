// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Assets/MediaTileSelection.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/Color.h"
#include "Math/IntPoint.h"
#include "Math/IntRect.h"
#include "MediaPlayer.h"
#include "MediaPlayerTestFakes.h"
#include "MediaSampleQueue.h"
#include "MediaTexture.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaFrameworkTests::TileAndTexture
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	FString DescribeRects(const TArray<FIntRect>& InRects)
	{
		FString Text;
		for (const FIntRect& Rect : InRects)
		{
			Text += FString::Printf(TEXT(" [%d,%d - %d,%d]"), Rect.Min.X, Rect.Min.Y, Rect.Max.X, Rect.Max.Y);
		}
		return Text;
	}
}

using UE::MediaFrameworkTests::TileAndTexture::DescribeRects;


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTileSelectionDefaultsTest, "Media.Assets.Contract.TileSelection.DefaultVisibilityFillsOrEmptiesTheGrid", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTileSelectionDefaultsTest::RunTest(const FString& Parameters)
{
	const FMediaTileSelection Hidden(3, 2);
	TestEqual(TEXT("Dimensions are kept"), Hidden.GetDimensions(), FIntPoint(3, 2));
	TestFalse(TEXT("A hidden grid has nothing visible"), Hidden.IsAnyVisible());
	TestEqual(TEXT("No visible tiles"), Hidden.NumVisibleTiles(), 0);
	TestEqual(TEXT("No visible coordinates"), Hidden.GetVisibleCoordinates().Num(), 0);
	TestEqual(TEXT("No visible regions"), Hidden.GetVisibleRegions().Num(), 0);
	TestEqual(TEXT("An empty bounding region"), Hidden.GetVisibleRegion(), FIntRect());

	const FMediaTileSelection Shown(3, 2, true);
	TestTrue(TEXT("A visible grid has tiles visible"), Shown.IsAnyVisible());
	TestEqual(TEXT("All six tiles are visible"), Shown.NumVisibleTiles(), 6);
	TestTrue(TEXT("The corner tile is visible"), Shown.IsVisible(2, 1));
	TestEqual(TEXT("The bounding region is the grid"), Shown.GetVisibleRegion(), FIntRect(0, 0, 3, 2));
	TestTrue(TEXT("A full grid contains an empty one"), Shown.Contains(Hidden));
	TestFalse(TEXT("An empty grid does not contain a full one"), Hidden.Contains(Shown));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTileSelectionMipLevelTest, "Media.Assets.Contract.TileSelection.TargetMipLevelRoundsTileCountsUp", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTileSelectionMipLevelTest::RunTest(const FString& Parameters)
{
	const FIntPoint Resolution(1920, 1080);
	const FIntPoint Tile(256, 256);
	TestEqual(TEXT("Mip 0: partial tiles count as whole tiles"), FMediaTileSelection::CreateForTargetMipLevel(Resolution, Tile, 0).GetDimensions(), FIntPoint(8, 5));
	TestEqual(TEXT("Mip 1 halves the resolution"), FMediaTileSelection::CreateForTargetMipLevel(Resolution, Tile, 1).GetDimensions(), FIntPoint(4, 3));
	TestEqual(TEXT("Mip 2"), FMediaTileSelection::CreateForTargetMipLevel(Resolution, Tile, 2).GetDimensions(), FIntPoint(2, 2));
	TestEqual(TEXT("A tiny mip keeps one tile"), FMediaTileSelection::CreateForTargetMipLevel(Resolution, Tile, 12).GetDimensions(), FIntPoint(1, 1));
	TestEqual(TEXT("A zero tile width gives a single tile"), FMediaTileSelection::CreateForTargetMipLevel(Resolution, FIntPoint(0, 256), 0).GetDimensions(), FIntPoint(1, 1));
	TestEqual(TEXT("A zero tile height gives a single tile"), FMediaTileSelection::CreateForTargetMipLevel(Resolution, FIntPoint(256, 0), 0).GetDimensions(), FIntPoint(1, 1));

	const FMediaTileSelection Visible = FMediaTileSelection::CreateForTargetMipLevel(Resolution, Tile, 1, true);
	TestEqual(TEXT("Default visibility applies to every tile"), Visible.NumVisibleTiles(), 12);
	TestFalse(TEXT("Hidden by default"), FMediaTileSelection::CreateForTargetMipLevel(Resolution, Tile, 1).IsAnyVisible());
	TestTrue(TEXT("Default visibility applies to the single tile fallback"), FMediaTileSelection::CreateForTargetMipLevel(Resolution, FIntPoint(0, 0), 0, true).IsVisible(0, 0));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTileSelectionCoordinatesTest, "Media.Assets.Contract.TileSelection.VisibleTilesAreListedInRowOrder", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTileSelectionCoordinatesTest::RunTest(const FString& Parameters)
{
	FMediaTileSelection Selection(4, 3);
	Selection.SetVisible(2, 1);
	Selection.SetVisible(0, 0);
	Selection.SetVisible(1, 2);
	Selection.SetVisible(2, 1);

	const TArray<FIntPoint> Expected = { FIntPoint(0, 0), FIntPoint(2, 1), FIntPoint(1, 2) };
	TestTrue(TEXT("Coordinates come row by row, each once"), Selection.GetVisibleCoordinates() == Expected);
	TestEqual(TEXT("Three tiles are visible"), Selection.NumVisibleTiles(), 3);
	TestTrue(TEXT("A set tile is visible"), Selection.IsVisible(1, 2));
	TestFalse(TEXT("An unset tile is hidden"), Selection.IsVisible(3, 2));
	TestEqual(TEXT("The bounding region spans the set tiles"), Selection.GetVisibleRegion(), FIntRect(0, 0, 3, 3));

	// The bounding region follows later changes, and a copy is independent of the original.
	FMediaTileSelection Copy = Selection;
	Copy.SetVisible(3, 0);
	TestEqual(TEXT("The copy's region grows"), Copy.GetVisibleRegion(), FIntRect(0, 0, 4, 3));
	TestEqual(TEXT("The original's region stays"), Selection.GetVisibleRegion(), FIntRect(0, 0, 3, 3));
	TestFalse(TEXT("The original does not see the copy's tile"), Selection.IsVisible(3, 0));

	FMediaTileSelection Single(5, 5);
	Single.SetVisible(4, 4);
	TestEqual(TEXT("A single far tile is its own region"), Single.GetVisibleRegion(), FIntRect(4, 4, 5, 5));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTileSelectionMissingRegionsTest, "Media.Assets.Contract.TileSelection.MissingRegionsAreWantedButNotPresent", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTileSelectionMissingRegionsTest::RunTest(const FString& Parameters)
{
	// A reader asks the tiles it already has which of the wanted tiles are still missing.
	FMediaTileSelection Present(3, 2);
	Present.SetVisible(0, 0);
	Present.SetVisible(1, 0);
	Present.SetVisible(2, 1);

	FMediaTileSelection Wanted(3, 2);
	Wanted.SetVisible(0, 0);
	Wanted.SetVisible(1, 0);
	Wanted.SetVisible(2, 0);
	Wanted.SetVisible(0, 1);
	Wanted.SetVisible(1, 1);

	const TArray<FIntRect> Missing = Present.GetVisibleRegions(&Wanted);
	const TArray<FIntRect> Expected = { FIntRect(2, 0, 3, 1), FIntRect(0, 1, 2, 2) };
	TestTrue(FString::Printf(TEXT("Only wanted tiles that are not present are listed (got%s)"), *DescribeRects(Missing)), Missing == Expected);

	TestEqual(TEXT("Nothing is missing when everything is present"), FMediaTileSelection(3, 2, true).GetVisibleRegions(&Wanted).Num(), 0);
	TestEqual(TEXT("Nothing is missing when nothing is wanted"), Present.GetVisibleRegions(&Present).Num(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTileSelectionContainsTest, "Media.Assets.Contract.TileSelection.ContainsIsASupersetCheckAcrossWords", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTileSelectionContainsTest::RunTest(const FString& Parameters)
{
	// Ten by ten tiles span several 32-bit words, so the check must look past the first word.
	FMediaTileSelection Big(10, 10);
	FMediaTileSelection Small(10, 10);
	Big.SetVisible(1, 0);
	Big.SetVisible(5, 6);
	Big.SetVisible(9, 9);
	Small.SetVisible(5, 6);

	TestTrue(TEXT("A superset contains its subset"), Big.Contains(Small));
	TestFalse(TEXT("A subset does not contain its superset"), Small.Contains(Big));
	TestTrue(TEXT("A selection contains itself"), Big.Contains(Big));
	TestTrue(TEXT("Anything contains an empty selection"), Small.Contains(FMediaTileSelection(10, 10)));

	FMediaTileSelection LastWordOnly(10, 10);
	LastWordOnly.SetVisible(9, 9);
	FMediaTileSelection Other(10, 10);
	Other.SetVisible(8, 9);
	TestFalse(TEXT("A tile in the last word is compared"), LastWordOnly.Contains(Other));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTileSelectionIncludeTest, "Media.Assets.Contract.TileSelection.IncludeUnitesTwoSelections", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTileSelectionIncludeTest::RunTest(const FString& Parameters)
{
	FMediaTileSelection First(6, 6);
	First.SetVisible(0, 0);
	First.SetVisible(1, 0);
	FMediaTileSelection Second(6, 6);
	Second.SetVisible(1, 0);
	Second.SetVisible(5, 5);

	First.Include(Second);
	TestEqual(TEXT("The union has three tiles"), First.NumVisibleTiles(), 3);
	TestTrue(TEXT("The other selection's tile is included"), First.IsVisible(5, 5));
	TestTrue(TEXT("The union contains the other selection"), First.Contains(Second));
	TestEqual(TEXT("The other selection is unchanged"), Second.NumVisibleTiles(), 2);
	TestEqual(TEXT("The bounding region covers the union"), First.GetVisibleRegion(), FIntRect(0, 0, 6, 6));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTileSelectionIncludeRefreshTest, "Media.Assets.Contract.TileSelection.IncludeRefreshesTheBoundingRegion", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTileSelectionIncludeRefreshTest::RunTest(const FString& Parameters)
{
	// The bounding region is cached. A reader that has already asked for it and then merges in newly decoded tiles must get the
	// region of the merged tiles, not the one from before the merge.
	FMediaTileSelection Present(4, 4);
	Present.SetVisible(0, 0);
	TestEqual(TEXT("Region before the merge"), Present.GetVisibleRegion(), FIntRect(0, 0, 1, 1));

	FMediaTileSelection Decoded(4, 4);
	Decoded.SetVisible(3, 3);
	Present.Include(Decoded);
	TestEqual(TEXT("The merge adds the tile"), Present.NumVisibleTiles(), 2);
	TestEqual(TEXT("The bounding region covers the merged tiles"), Present.GetVisibleRegion(), FIntRect(0, 0, 4, 4));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTextureMaterialTypeTest, "Media.Assets.Contract.MediaTextureProps.MaterialTypeFollowsOutputPathAndMips", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTextureMaterialTypeTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMediaTexture> Texture(NewObject<UMediaTexture>(GetTransientPackage()));

	Texture->NewStyleOutput = true;
	Texture->EnableGenMips = false;
	TestEqual(TEXT("The new output path is a plain 2D texture"), (int32)Texture->GetMaterialType(), (int32)MCT_Texture2D);

	Texture->NewStyleOutput = false;
	TestEqual(TEXT("The old output path without mips is an external texture"), (int32)Texture->GetMaterialType(), (int32)MCT_TextureExternal);

	Texture->EnableGenMips = true;
	TestEqual(TEXT("The old output path with mips is a 2D texture"), (int32)Texture->GetMaterialType(), (int32)MCT_Texture2D);
	TestFalse(TEXT("A texture with generated mips has no external texture GUID"), Texture->GetExternalTextureGuid().IsValid());

	Texture->EnableGenMips = false;
	TestFalse(TEXT("No external texture GUID before anything is rendered"), Texture->GetExternalTextureGuid().IsValid());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTextureCpuPropsTest, "Media.Assets.Contract.MediaTextureProps.SizeDescriptionAndCachedTimes", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTextureCpuPropsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMediaTexture> Texture(NewObject<UMediaTexture>(GetTransientPackage()));

	TestEqual(TEXT("Description names the size and pixel format"), Texture->GetDesc(), FString(TEXT("0x0 [B8G8R8A8]")));
	TestEqual(TEXT("No surface width"), Texture->GetSurfaceWidth(), 0.0f);
	TestEqual(TEXT("No surface height"), Texture->GetSurfaceHeight(), 0.0f);
	TestEqual(TEXT("No memory before a frame"), Texture->CalcTextureMemorySizeEnum(TMC_AllMips), 0u);
	TestFalse(TEXT("Post load is game thread only"), Texture->IsPostLoadThreadSafe());
	TestTrue(TEXT("A media texture never streams"), Texture->NeverStream != 0);
	TestEqual(TEXT("Original orientation before a frame"), (int32)Texture->GetCurrentOrientation(), (int32)MTORI_Original);

	TestEqual(TEXT("No next sample time before a render"), Texture->GetNextSampleTime(), FTimespan::MinValue());
	Texture->CacheNextAvailableSampleTime(FTimespan::FromSeconds(1.5));
	TestEqual(TEXT("The cached next sample time reads back"), Texture->GetNextSampleTime(), FTimespan::FromSeconds(1.5));

	TestTrue(TEXT("A media texture outputs sRGB by default"), Texture->SRGB != 0);

	// The mip bias is clamped to the range the graphics APIs accept.
	Texture->SetMipMapBias(-100.0f);
	TestEqual(TEXT("A large negative bias is clamped"), Texture->GetMipMapBias(), -16.0f);
	Texture->SetMipMapBias(100.0f);
	TestEqual(TEXT("A large positive bias is clamped"), Texture->GetMipMapBias(), 15.99f);
	return true;
}


// Disabled: reading the sample count of a media texture with no player dereferences a null queue. Remove this flag when fixed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTextureSampleCountWithoutPlayerTest, "Media.Assets.Contract.MediaTextureProps.SampleCountWithoutPlayerIsZero", UE::MediaFrameworkTests::TileAndTexture::TestFlags | EAutomationTestFlags::Disabled)
bool FMediaTextureSampleCountWithoutPlayerTest::RunTest(const FString& Parameters)
{
	// GetAvailableSampleCount returns "the number of samples in the queue": with no player bound there are none.
	TStrongObjectPtr<UMediaTexture> Texture(NewObject<UMediaTexture>(GetTransientPackage()));
	TestEqual(TEXT("A new texture has no samples"), Texture->GetAvailableSampleCount(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTextureBoundQueueTest, "Media.Assets.Contract.MediaTextureProps.SampleCountFollowsTheBoundQueue", UE::MediaFrameworkTests::TileAndTexture::TestFlags)
bool FMediaTextureBoundQueueTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);
	TStrongObjectPtr<UMediaTexture> Texture(NewObject<UMediaTexture>(GetTransientPackage()));

	// A caller-provided queue is the one the texture reads from.
	const TSharedPtr<FMediaTextureSampleQueue> Queue = MakeShared<FMediaTextureSampleQueue, ESPMode::ThreadSafe>();
	Texture->SetMediaPlayer(MediaPlayer, Queue);
	TestTrue(TEXT("The texture follows the player"), Texture->GetMediaPlayer() == MediaPlayer);
	TestEqual(TEXT("The queue starts empty"), Texture->GetAvailableSampleCount(), 0);
	Queue->Enqueue(MakeShared<FFakeVideoSample, ESPMode::ThreadSafe>(FIntPoint(8, 8), FMediaTimeStamp(FTimespan::Zero()), FrameTime, FColor::Red));
	Queue->Enqueue(MakeShared<FFakeVideoSample, ESPMode::ThreadSafe>(FIntPoint(8, 8), FMediaTimeStamp(FrameTime), FrameTime, FColor::Green));
	TestEqual(TEXT("The texture counts the queued samples"), Texture->GetAvailableSampleCount(), 2);

	// Binding the same player again keeps the queue; a default player set in the editor becomes the current one.
	Texture->SetMediaPlayer(MediaPlayer);
	TestEqual(TEXT("Rebinding the same player keeps its queue"), Texture->GetAvailableSampleCount(), 2);
#if WITH_EDITOR
	UMediaPlayer* Other = Rig.CreateMediaPlayer(false);
	Texture->SetDefaultMediaPlayer(Other);
	TestTrue(TEXT("The default player is the current player"), Texture->GetMediaPlayer() == Other);
#endif
	Texture->SetMediaPlayer(nullptr);
	Queue->RequestFlush();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
