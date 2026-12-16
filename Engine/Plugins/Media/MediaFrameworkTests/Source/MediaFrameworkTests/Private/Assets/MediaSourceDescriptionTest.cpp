// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "FileMediaSource.h"
#include "HAL/PlatformProperties.h"
#include "Misc/Paths.h"
#include "PlatformMediaSource.h"
#include "StreamMediaSource.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

// UMediaSource::GetDescriptionString sums up a media source for the editor UI (the media profile source list shows it).
// The base class describes a source by its media URL, so a source that does not override it must show exactly its
// current URL, and a platform source must show the description of the source it plays on the running platform.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsSourceDescriptionTest, "Media.Assets.Contract.MediaSource.DescriptionIsTheCurrentUrl", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaAssetsSourceDescriptionTest::RunTest(const FString& Parameters)
{
	const FString FirstUrl(TEXT("https://127.0.0.1/live/main.m3u8"));
	const FString SecondUrl(TEXT("rtsp://127.0.0.1:8554/camera"));

	TStrongObjectPtr<UStreamMediaSource> Stream(NewObject<UStreamMediaSource>(GetTransientPackage()));
	TestTrue(TEXT("A stream source without a URL has an empty description"), Stream->GetDescriptionString().IsEmpty());

	Stream->StreamUrl = FirstUrl;
	TestEqual(TEXT("A stream source is described by its URL"), Stream->GetDescriptionString(), FirstUrl);

	Stream->StreamUrl = SecondUrl;
	TestEqual(TEXT("The description follows a changed URL"), Stream->GetDescriptionString(), SecondUrl);

	// The project file always exists while the editor runs, so it serves as an existing file without adding one.
	const FString ExistingFile = FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
	TStrongObjectPtr<UFileMediaSource> File(NewObject<UFileMediaSource>(GetTransientPackage()));
	File->SetFilePath(ExistingFile);
	TestEqual(TEXT("A file source is described by its file URL"), File->GetDescriptionString(), FString(TEXT("file://")) + ExistingFile);

	TStrongObjectPtr<UPlatformMediaSource> Platform(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	TestTrue(TEXT("A platform source without entries has an empty description"), Platform->GetDescriptionString().IsEmpty());

	UStreamMediaSource* RunningStream = NewObject<UStreamMediaSource>(Platform.Get());
	RunningStream->StreamUrl = FirstUrl;
	Platform->PlatformMediaSources.Add(FString(FPlatformProperties::IniPlatformName()), RunningStream);
	TestEqual(TEXT("A platform source shows the description of the running platform's source"), Platform->GetDescriptionString(), FirstUrl);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
