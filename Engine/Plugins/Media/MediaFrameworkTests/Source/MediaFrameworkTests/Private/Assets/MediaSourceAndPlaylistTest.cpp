// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "FileMediaSource.h"
#include "HAL/PlatformProperties.h"
#include "MediaPlaylist.h"
#include "Misc/Paths.h"
#include "PlatformMediaSource.h"
#include "StreamMediaSource.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaFrameworkTests::AssetSources
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	UStreamMediaSource* MakeStream(const FString& InUrl)
	{
		UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
		Source->StreamUrl = InUrl;
		return Source;
	}

	/** The project file always exists while the editor runs, so it serves as an existing file without adding one. */
	FString GetExistingFile()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
	}
}

// A stream source plays its URL as given and is valid only when the URL has a scheme.
// System.Media.Assets.SourceValidation covers an https URL, a URL without a scheme and an empty URL.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsStreamSourceTest, "Media.Assets.Contract.StreamSource.ValidateRequiresScheme", UE::MediaFrameworkTests::AssetSources::TestFlags)
bool FMediaAssetsStreamSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::AssetSources;
	TStrongObjectPtr<UStreamMediaSource> Source(MakeStream(TEXT("https://example.com/a.m3u8?token=1")));
	TestEqual(TEXT("GetUrl returns the URL unchanged"), Source->GetUrl(), FString(TEXT("https://example.com/a.m3u8?token=1")));

	Source->StreamUrl = TEXT("rtsp://camera.local/stream");
	TestTrue(TEXT("Any scheme is valid"), Source->Validate());
	Source->StreamUrl = FString();
	TestTrue(TEXT("An empty URL gives an empty GetUrl"), Source->GetUrl().IsEmpty());
	return true;
}

// A file source with no path or a missing file is invalid; its URL still has the file scheme.
// System.Media.Assets.SourceValidation covers an empty path and a missing absolute file.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsFileSourceMissingTest, "Media.Assets.Contract.FileSource.EmptyOrMissingPathIsInvalid", UE::MediaFrameworkTests::AssetSources::TestFlags)
bool FMediaAssetsFileSourceMissingTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UFileMediaSource> Source(NewObject<UFileMediaSource>(GetTransientPackage()));
	TestEqual(TEXT("A file source without a path has a bare file URL"), Source->GetUrl(), FString(TEXT("file://")));

	Source->SetFilePath(TEXT("./NoSuchFolder/no_such_clip.mp4"));
	TestFalse(TEXT("A missing relative file is invalid"), Source->Validate());

	const FString Missing = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()), TEXT("NoSuchFolder/no_such_clip.mp4"));
	Source->SetFilePath(Missing);
	TestEqual(TEXT("The URL of a missing absolute file is still its path"), Source->GetUrl(), FString(TEXT("file://")) + Missing);
	return true;
}

// A file source that points at an existing file is valid and resolves to the absolute path, also after a path change.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsFileSourceExistingTest, "Media.Assets.Contract.FileSource.ExistingFileResolvesToFullPath", UE::MediaFrameworkTests::AssetSources::TestFlags)
bool FMediaAssetsFileSourceExistingTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::AssetSources;
	const FString Existing = GetExistingFile();
	if (!TestTrue(TEXT("The project file exists"), FPaths::FileExists(Existing)))
	{
		return false;
	}

	TStrongObjectPtr<UFileMediaSource> Source(NewObject<UFileMediaSource>(GetTransientPackage()));
	Source->SetFilePath(TEXT("./NoSuchFolder/no_such_clip.mp4"));
	TestFalse(TEXT("The missing file is invalid"), Source->Validate());

	// The resolved path is cached, so a new path must replace the earlier result.
	Source->SetFilePath(Existing);
	TestTrue(TEXT("An existing absolute file is valid"), Source->Validate());
	TestEqual(TEXT("GetFullPath is the absolute path"), Source->GetFullPath(), Existing);
	TestEqual(TEXT("GetUrl adds the file scheme"), Source->GetUrl(), FString(TEXT("file://")) + Existing);

	// A path starting with ./ is tried in the content folder first, then in the project folder.
	Source->SetFilePath(FString(TEXT("./")) + FPaths::GetCleanFilename(Existing));
	TestTrue(TEXT("A ./ path to a project folder file is valid"), Source->Validate());
	TestEqual(TEXT("A ./ path resolves to the file in the project folder"), Source->GetFullPath(), Existing);
	return true;
}

// Paths inside the content folder are stored relative to it, so projects can move.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsFileSourceContentPathTest, "Media.Assets.Contract.FileSource.ContentPathIsStoredRelative", UE::MediaFrameworkTests::AssetSources::TestFlags)
bool FMediaAssetsFileSourceContentPathTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UFileMediaSource> Source(NewObject<UFileMediaSource>(GetTransientPackage()));
	const FString ContentDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir());
	Source->SetFilePath(FPaths::Combine(ContentDir, TEXT("Movies/clip.mp4")));
	TestEqual(TEXT("A content folder path is stored as ./ relative"), Source->FilePath, FString(TEXT("./Movies/clip.mp4")));

	Source->SetFilePath(TEXT("./Movies/other.mp4"));
	TestEqual(TEXT("A ./ path is stored as given"), Source->FilePath, FString(TEXT("./Movies/other.mp4")));

	const FString Outside = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()), TEXT("clip.mp4"));
	Source->SetFilePath(Outside);
	TestEqual(TEXT("A path outside the content folder is stored absolute"), Source->FilePath, Outside);

	Source->SetFilePath(FString());
	TestTrue(TEXT("An empty path is stored empty"), Source->FilePath.IsEmpty());
	return true;
}

#if WITH_EDITORONLY_DATA // UPlatformMediaSource::PlatformMediaSources exists only with editor data.

// A platform source plays the source set for the running platform and is valid only when its sources are valid.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlatformSourceTest, "Media.Assets.Contract.PlatformSource.RunningPlatformEntryIsUsed", UE::MediaFrameworkTests::AssetSources::TestFlags)
bool FMediaAssetsPlatformSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::AssetSources;
	const FString Running(FPlatformProperties::IniPlatformName());
	const FString Other = (Running == TEXT("Windows")) ? FString(TEXT("Mac")) : FString(TEXT("Windows"));

	// System.Media.Assets.SourceValidation covers a platform source without entries failing validation.
	TStrongObjectPtr<UPlatformMediaSource> Source(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	TestTrue(TEXT("A platform source without entries has no URL"), Source->GetUrl().IsEmpty());

	UStreamMediaSource* OtherStream = MakeStream(TEXT("https://example.com/other.m3u8"));
	Source->PlatformMediaSources.Add(Other, OtherStream);
	TestTrue(TEXT("Another platform's source is not played here"), Source->GetUrl().IsEmpty());

	UStreamMediaSource* RunningStream = MakeStream(TEXT("https://example.com/here.m3u8"));
	Source->PlatformMediaSources.Add(Running, RunningStream);
	TestEqual(TEXT("The running platform's source is played"), Source->GetUrl(), FString(TEXT("https://example.com/here.m3u8")));
	TestTrue(TEXT("Valid sources make a valid platform source"), Source->Validate());

	OtherStream->StreamUrl = TEXT("not a url");
	TestFalse(TEXT("An invalid source for any platform makes the platform source invalid"), Source->Validate());
	return true;
}

// A platform source whose entries hold no source has nothing to play and must not pass validation.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlatformSourceEmptyEntryTest, "Media.Assets.Contract.PlatformSource.EntriesWithoutSourceAreInvalid", UE::MediaFrameworkTests::AssetSources::TestFlags)
bool FMediaAssetsPlatformSourceEmptyEntryTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UPlatformMediaSource> Source(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	Source->PlatformMediaSources.Add(FString(FPlatformProperties::IniPlatformName()), nullptr);
	TestTrue(TEXT("The platform source has no URL"), Source->GetUrl().IsEmpty());
	TestFalse(TEXT("A platform source with only empty entries is invalid"), Source->Validate());
	return true;
}

#endif // WITH_EDITORONLY_DATA

// Play list edits clamp positions, reject out-of-range indices and remove every copy of a source.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlaylistEditTest, "Media.Assets.Contract.Playlist.EditsClampAndRejectOutOfRange", UE::MediaFrameworkTests::AssetSources::TestFlags)
bool FMediaAssetsPlaylistEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaFrameworkTests::AssetSources;
	TStrongObjectPtr<UMediaPlaylist> Playlist(NewObject<UMediaPlaylist>(GetTransientPackage()));
	UStreamMediaSource* A = MakeStream(TEXT("https://example.com/a.m3u8"));
	UStreamMediaSource* B = MakeStream(TEXT("https://example.com/b.m3u8"));
	UStreamMediaSource* C = MakeStream(TEXT("https://example.com/c.m3u8"));

	TestFalse(TEXT("Adding no source fails"), Playlist->Add(nullptr));
	Playlist->Add(A);
	Playlist->Insert(B, -5);
	Playlist->Insert(C, 100);
	if (!TestEqual(TEXT("Three entries"), Playlist->Num(), 3))
	{
		return false;
	}
	TestTrue(TEXT("A negative insert position puts the source first"), Playlist->Get(0) == B);
	TestTrue(TEXT("An insert position past the end puts the source last"), Playlist->Get(2) == C);

	int32 Index = 7;
	TestTrue(TEXT("GetNext from an index past the end wraps to the first entry"), Playlist->GetNext(Index) == B);
	TestEqual(TEXT("GetNext from an index past the end yields 0"), Index, 0);
	Index = 7;
	TestTrue(TEXT("GetPrevious from an index past the end gives the last entry"), Playlist->GetPrevious(Index) == C);
	TestEqual(TEXT("GetPrevious from an index past the end yields 2"), Index, 2);
	Index = -5;
	TestTrue(TEXT("GetPrevious from a negative index gives the last entry"), Playlist->GetPrevious(Index) == C);
	TestEqual(TEXT("GetPrevious from a negative index yields 2"), Index, 2);

	TestFalse(TEXT("Replace past the end fails"), Playlist->Replace(3, A));
	TestFalse(TEXT("Replace at a negative index fails"), Playlist->Replace(-1, A));
	TestTrue(TEXT("Replace in range succeeds"), Playlist->Replace(2, A));
	TestTrue(TEXT("The entry is replaced"), Playlist->Get(2) == A);

	TestFalse(TEXT("RemoveAt past the end fails"), Playlist->RemoveAt(3));
	TestTrue(TEXT("Remove of a source listed twice succeeds"), Playlist->Remove(A));
	TestEqual(TEXT("Remove takes out every copy"), Playlist->Num(), 1);
	TestFalse(TEXT("Remove of a source no longer listed fails"), Playlist->Remove(A));
	TestTrue(TEXT("RemoveAt in range succeeds"), Playlist->RemoveAt(0));
	TestEqual(TEXT("The play list is empty"), Playlist->Num(), 0);
	return true;
}

// AddUrl and AddFile make sources from strings and refuse strings that cannot be played.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlaylistAddTest, "Media.Assets.Contract.Playlist.AddUrlAndAddFileRejectBadInput", UE::MediaFrameworkTests::AssetSources::TestFlags)
bool FMediaAssetsPlaylistAddTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMediaPlaylist> Playlist(NewObject<UMediaPlaylist>(GetTransientPackage()));

	TestFalse(TEXT("AddUrl of an empty string fails"), Playlist->AddUrl(FString()));
	AddExpectedMessagePlain(TEXT("Media playlist entry failed validation"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("AddUrl of a URL without a scheme fails"), Playlist->AddUrl(TEXT("example.com/clip.mp4")));
	TestEqual(TEXT("Nothing was added"), Playlist->Num(), 0);

	TestTrue(TEXT("AddUrl of a valid URL succeeds"), Playlist->AddUrl(TEXT("https://example.com/clip.m3u8")));
	UStreamMediaSource* Stream = Cast<UStreamMediaSource>(Playlist->Get(0));
	if (TestNotNull(TEXT("AddUrl adds a stream source"), Stream))
	{
		TestEqual(TEXT("The stream source has the URL"), Stream->StreamUrl, FString(TEXT("https://example.com/clip.m3u8")));
	}

	TestFalse(TEXT("AddFile of an empty path fails"), Playlist->AddFile(FString()));
	TestTrue(TEXT("AddFile of a path succeeds"), Playlist->AddFile(TEXT("./Movies/intro_clip.mp4")));
	UFileMediaSource* File = Cast<UFileMediaSource>(Playlist->Get(1));
	if (TestNotNull(TEXT("AddFile adds a file source"), File))
	{
		TestEqual(TEXT("The file source keeps the path"), File->FilePath, FString(TEXT("./Movies/intro_clip.mp4")));
		TestTrue(TEXT("The file source is named after the file"), File->GetName().StartsWith(TEXT("intro_clip")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
