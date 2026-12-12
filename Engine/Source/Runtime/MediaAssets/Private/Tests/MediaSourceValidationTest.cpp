// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "FileMediaSource.h"
#include "MediaErrorInfo.h"
#include "MediaSourcePathValidation.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "PlatformMediaSource.h"
#include "StreamMediaSource.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSourceValidationTest, "System.Media.Assets.SourceValidation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)


namespace UE::MediaAssets::Private
{
	/** Checks that the media source fails validation with exactly one reason, of the expected code, whose message contains InExpectedText, and that Validate agrees. */
	void TestValidationFails(FAutomationTestBase& InTest, const FString& InWhat, const UMediaSource& InMediaSource, EMediaErrorCode InExpectedCode, const TCHAR* InExpectedText)
	{
		TArray<FMediaErrorInfo> Errors;
		InTest.TestFalse(InWhat + TEXT(": ValidateWithErrors fails"), InMediaSource.ValidateWithErrors(Errors));
		InTest.TestFalse(InWhat + TEXT(": Validate fails"), InMediaSource.Validate());
		if (InTest.TestEqual(InWhat + TEXT(": one reason"), Errors.Num(), 1))
		{
			InTest.TestEqual(InWhat + TEXT(": code"), static_cast<int32>(Errors[0].Code), static_cast<int32>(InExpectedCode));
			InTest.TestTrue(InWhat + TEXT(": message '") + Errors[0].Message + TEXT("' contains '") + InExpectedText + TEXT("'"), Errors[0].Message.Contains(InExpectedText));
		}
	}
}


bool FMediaSourceValidationTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Private;

	UFileMediaSource* FileSource = NewObject<UFileMediaSource>(GetTransientPackage());
	TestValidationFails(*this, TEXT("File source without a path"), *FileSource, EMediaErrorCode::InvalidSettings, TEXT("No file path"));

	const FString MissingFilePath = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectIntermediateDir(), TEXT("MediaSourceValidationTest_NoSuchFile.mp4")));
	if (UE::MediaAssets::IsSourcePathAllowed(MissingFilePath))
	{
		FileSource->SetFilePath(MissingFilePath);
		TestValidationFails(*this, TEXT("File source with a missing file"), *FileSource, EMediaErrorCode::SourceNotFound, TEXT("does not exist"));
	}

	UStreamMediaSource* StreamSource = NewObject<UStreamMediaSource>(GetTransientPackage());
	TestValidationFails(*this, TEXT("Stream source without a URL"), *StreamSource, EMediaErrorCode::InvalidSettings, TEXT("No stream URL"));

	StreamSource->StreamUrl = TEXT("example.com/stream.mp4");
	TestValidationFails(*this, TEXT("Stream source without a scheme"), *StreamSource, EMediaErrorCode::InvalidSettings, TEXT("has no scheme"));

	StreamSource->StreamUrl = TEXT("https://example.com/stream.mp4");
	TArray<FMediaErrorInfo> Errors;
	TestTrue(TEXT("Stream source with a URL: ValidateWithErrors passes"), StreamSource->ValidateWithErrors(Errors));
	TestTrue(TEXT("Stream source with a URL: no reason"), Errors.IsEmpty());
	TestTrue(TEXT("Stream source with a URL: Validate passes"), StreamSource->Validate());

#if WITH_EDITORONLY_DATA
	UPlatformMediaSource* PlatformSource = NewObject<UPlatformMediaSource>(GetTransientPackage());
	TestValidationFails(*this, TEXT("Platform source without sources"), *PlatformSource, EMediaErrorCode::InvalidSettings, TEXT("has no media source"));

	UStreamMediaSource* InvalidStreamSource = NewObject<UStreamMediaSource>(GetTransientPackage());
	InvalidStreamSource->StreamUrl = TEXT("example.com/stream.mp4");
	PlatformSource->PlatformMediaSources.Add(TEXT("Windows"), InvalidStreamSource);
	TestValidationFails(*this, TEXT("Platform source with a source that is not valid"), *PlatformSource, EMediaErrorCode::InvalidSettings, TEXT("has no scheme"));
#endif

	return true;
}


#endif //WITH_DEV_AUTOMATION_TESTS
