// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "FileMediaOutput.h"
#include "FileMediaSource.h"
#include "Profile/MediaProfile.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaProfileLabelsTest, "Plugins.MediaProfile.Labels", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaProfileLabelsTest::RunTest(const FString& Parameters)
{
	const TStrongObjectPtr<UMediaProfile> Profile(NewObject<UMediaProfile>(GetTransientPackage()));

	// Sources
	const int32 FirstSource = Profile->NumMediaSources();
	Profile->AddMediaSource(NewObject<UFileMediaSource>(Profile.Get(), TEXT("SourceA")));
	Profile->AddMediaSource(NewObject<UFileMediaSource>(Profile.Get(), TEXT("SourceB")));
	Profile->AddMediaSource(NewObject<UFileMediaSource>(Profile.Get(), TEXT("SourceC")));
	TestEqual(TEXT("A source's label is its name until it is set"), Profile->GetLabelForMediaSource(FirstSource), FString(TEXT("SourceA")));

	Profile->SetLabelForMediaSource(FirstSource, TEXT("Camera"));
	Profile->SetLabelForMediaSource(FirstSource + 1, TEXT("Camera"));
	Profile->SetLabelForMediaSource(FirstSource + 2, TEXT("Camera"));
	TestEqual(TEXT("A source label that was set is read back"), Profile->GetLabelForMediaSource(FirstSource), FString(TEXT("Camera")));
	TestEqual(TEXT("A label another source has gets a number"), Profile->GetLabelForMediaSource(FirstSource + 1), FString(TEXT("Camera_1")));
	TestEqual(TEXT("A label two other sources have gets the next number"), Profile->GetLabelForMediaSource(FirstSource + 2), FString(TEXT("Camera_2")));

	Profile->SetLabelForMediaSource(FirstSource, TEXT("Camera"));
	TestEqual(TEXT("Setting the label a source already has leaves it"), Profile->GetLabelForMediaSource(FirstSource), FString(TEXT("Camera")));
	Profile->SetLabelForMediaSource(FirstSource + 1, TEXT("Camera_1"));
	TestEqual(TEXT("Setting the numbered label a source already has leaves it"), Profile->GetLabelForMediaSource(FirstSource + 1), FString(TEXT("Camera_1")));
	Profile->SetLabelForMediaSource(FirstSource + 1, TEXT("Camera"));
	TestEqual(TEXT("A source keeps its number when it is given the label again"), Profile->GetLabelForMediaSource(FirstSource + 1), FString(TEXT("Camera_1")));

	Profile->SetLabelForMediaSource(FirstSource, TEXT("Wide"));
	Profile->SetLabelForMediaSource(FirstSource + 2, TEXT("Camera"));
	TestEqual(TEXT("A label no other source has any more is given as is"), Profile->GetLabelForMediaSource(FirstSource + 2), FString(TEXT("Camera")));

	// Outputs
	const int32 FirstOutput = Profile->NumMediaOutputs();
	Profile->AddMediaOutput(NewObject<UFileMediaOutput>(Profile.Get(), TEXT("OutputA")));
	Profile->AddMediaOutput(NewObject<UFileMediaOutput>(Profile.Get(), TEXT("OutputB")));
	Profile->AddMediaOutput(NewObject<UFileMediaOutput>(Profile.Get(), TEXT("OutputC")));
	TestEqual(TEXT("An output's label is its name until it is set"), Profile->GetLabelForMediaOutput(FirstOutput), FString(TEXT("OutputA")));

	Profile->SetLabelForMediaOutput(FirstOutput, TEXT("Program"));
	Profile->SetLabelForMediaOutput(FirstOutput + 1, TEXT("Program"));
	Profile->SetLabelForMediaOutput(FirstOutput + 2, TEXT("Program"));
	TestEqual(TEXT("An output label that was set is read back"), Profile->GetLabelForMediaOutput(FirstOutput), FString(TEXT("Program")));
	TestEqual(TEXT("A label another output has gets a number"), Profile->GetLabelForMediaOutput(FirstOutput + 1), FString(TEXT("Program_1")));
	TestEqual(TEXT("A label two other outputs have gets the next number"), Profile->GetLabelForMediaOutput(FirstOutput + 2), FString(TEXT("Program_2")));

	Profile->SetLabelForMediaOutput(FirstOutput + 1, TEXT("Program"));
	TestEqual(TEXT("An output keeps its number when it is given the label again"), Profile->GetLabelForMediaOutput(FirstOutput + 1), FString(TEXT("Program_1")));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
