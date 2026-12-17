// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Blueprint/ScriptExceptionCapture.h"
#include "Editor.h"
#include "FileMediaOutput.h"
#include "FileMediaSource.h"
#include "MediaPlayer.h"
#include "Profile/MediaProfile.h"
#include "Profile/MediaProfilePlaybackManager.h"
#include "Templates/Function.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaProfile::Tests
{
	/** Runs InCall in a script frame, as a Python call does, and returns the errors it raised. */
	FString CaptureRaisedErrors(TFunction<void()>&& InCall)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(InCall));
		return Capture.GetCapturedMessage();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaProfileScriptEditsTest, "Plugins.MediaProfile.ScriptEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaProfileScriptEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaProfile::Tests;

	// A raised script error is also logged.
	AddExpectedErrorPlain(TEXT("is out of range: the media profile has"), EAutomationExpectedErrorFlags::Contains, 4);
	AddExpectedErrorPlain(TEXT("was given."), EAutomationExpectedErrorFlags::Contains, 2);

	// Transactional, as a profile asset is, so that its changes can be undone.
	const TStrongObjectPtr<UMediaProfile> Profile(NewObject<UMediaProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
	UFileMediaSource* SourceA = NewObject<UFileMediaSource>(Profile.Get(), TEXT("SourceA"));
	UFileMediaSource* SourceB = NewObject<UFileMediaSource>(Profile.Get(), TEXT("SourceB"));
	UFileMediaSource* SourceC = NewObject<UFileMediaSource>(Profile.Get(), TEXT("SourceC"));
	UFileMediaSource* SourceD = NewObject<UFileMediaSource>(Profile.Get(), TEXT("SourceD"));
	UFileMediaOutput* OutputA = NewObject<UFileMediaOutput>(Profile.Get(), TEXT("OutputA"));
	UFileMediaOutput* OutputB = NewObject<UFileMediaOutput>(Profile.Get(), TEXT("OutputB"));

	// The items are added with the functions the Media Profile editor uses; the script functions change them.
	const int32 FirstSource = Profile->NumMediaSources();
	Profile->AddMediaSource(SourceA);
	Profile->AddMediaSource(SourceB);
	Profile->AddMediaSource(SourceC);
	const int32 NumSources = Profile->NumMediaSources();
	TestEqual(TEXT("Three sources were added"), NumSources, FirstSource + 3);
	TestTrue(TEXT("A source is read at its index"), Profile->GetMediaSource(FirstSource + 1) == SourceB);
	TestTrue(TEXT("Reading past the end gives no source"), Profile->GetMediaSource(NumSources) == nullptr);
	TestEqual(TEXT("A source's label is its name until it is set"), Profile->GetLabelForMediaSource(FirstSource), SourceA->GetName());

	// Labels
	FString RaisedErrors = CaptureRaisedErrors([&Profile, FirstSource]()
	{
		Profile->SetLabelForMediaSourceWithUndo(FirstSource, TEXT("Camera"));
		Profile->SetLabelForMediaSourceWithUndo(FirstSource + 1, TEXT("Camera"));
		Profile->SetLabelForMediaSourceWithUndo(FirstSource + 2, TEXT("Camera"));
	});
	TestTrue(TEXT("Setting labels raises nothing"), RaisedErrors.IsEmpty());
	TestEqual(TEXT("A label that was set is read back"), Profile->GetLabelForMediaSource(FirstSource), FString(TEXT("Camera")));
	TestEqual(TEXT("A label another source has gets a number"), Profile->GetLabelForMediaSource(FirstSource + 1), FString(TEXT("Camera_1")));
	TestEqual(TEXT("and the next number when that one is taken too"), Profile->GetLabelForMediaSource(FirstSource + 2), FString(TEXT("Camera_2")));

	Profile->SetLabelForMediaSourceWithUndo(FirstSource, TEXT("Camera"));
	TestEqual(TEXT("Setting the label a source already has leaves it"), Profile->GetLabelForMediaSource(FirstSource), FString(TEXT("Camera")));

	// Set, and undo it
	Profile->SetMediaSourceWithUndo(FirstSource + 1, SourceD);
	TestTrue(TEXT("A source that was set is read back"), Profile->GetMediaSource(FirstSource + 1) == SourceD);
	TestEqual(TEXT("A label the user set stays when the source is replaced"), Profile->GetLabelForMediaSource(FirstSource + 1), FString(TEXT("Camera_1")));
	if (GEditor != nullptr && GEditor->Trans != nullptr)
	{
		TestTrue(TEXT("Setting a source can be undone"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo puts the previous source back"), Profile->GetMediaSource(FirstSource + 1) == SourceB);
	}
	else
	{
		AddInfo(TEXT("No transaction buffer: undo is not checked."));
	}

	// Refusals
	RaisedErrors = CaptureRaisedErrors([&Profile, NumSources, SourceD]() { Profile->SetMediaSourceWithUndo(NumSources, SourceD); });
	TestTrue(TEXT("Setting a source past the end raises"), RaisedErrors.Contains(TEXT("is out of range")));
	RaisedErrors = CaptureRaisedErrors([&Profile]() { Profile->SetLabelForMediaSourceWithUndo(-1, TEXT("Nowhere")); });
	TestTrue(TEXT("Labelling a source at a negative index raises"), RaisedErrors.Contains(TEXT("is out of range")));
	RaisedErrors = CaptureRaisedErrors([&Profile, FirstSource]() { Profile->SetMediaSourceWithUndo(FirstSource, nullptr); });
	TestTrue(TEXT("Setting no source raises"), RaisedErrors.Contains(TEXT("No media source was given.")));
	TestTrue(TEXT("A refused change leaves the source as it was"), Profile->GetMediaSource(FirstSource) == SourceA);

	// Outputs: the same functions on the other list
	const int32 FirstOutput = Profile->NumMediaOutputs();
	Profile->AddMediaOutput(OutputA);
	const int32 NumOutputs = Profile->NumMediaOutputs();
	TestEqual(TEXT("One output was added"), NumOutputs, FirstOutput + 1);
	Profile->SetMediaOutputWithUndo(FirstOutput, OutputA);
	TestEqual(TEXT("Setting the output an index already has leaves its label"), Profile->GetLabelForMediaOutput(FirstOutput), OutputA->GetName());
	Profile->SetLabelForMediaOutputWithUndo(FirstOutput, TEXT("Program"));
	TestEqual(TEXT("An output label that was set is read back"), Profile->GetLabelForMediaOutput(FirstOutput), FString(TEXT("Program")));
	Profile->SetMediaOutputWithUndo(FirstOutput, OutputB);
	TestTrue(TEXT("An output that was set is read back"), Profile->GetMediaOutput(FirstOutput) == OutputB);
	RaisedErrors = CaptureRaisedErrors([&Profile, NumOutputs, OutputB]() { Profile->SetMediaOutputWithUndo(NumOutputs, OutputB); });
	TestTrue(TEXT("Setting an output past the end raises"), RaisedErrors.Contains(TEXT("is out of range")));
	RaisedErrors = CaptureRaisedErrors([&Profile, NumOutputs]() { Profile->SetLabelForMediaOutputWithUndo(NumOutputs, TEXT("Nowhere")); });
	TestTrue(TEXT("Labelling an output past the end raises"), RaisedErrors.Contains(TEXT("is out of range")));
	RaisedErrors = CaptureRaisedErrors([&Profile, FirstOutput]() { Profile->SetMediaOutputWithUndo(FirstOutput, nullptr); });
	TestTrue(TEXT("Setting no output raises"), RaisedErrors.Contains(TEXT("No media output was given.")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaProfileScriptPlaybackTest, "Plugins.MediaProfile.ScriptPlayback", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaProfileScriptPlaybackTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaProfile::Tests;

	// A raised script error is also logged.
	AddExpectedErrorPlain(TEXT("is not a media source of media profile"), EAutomationExpectedErrorFlags::Contains, 5);

	const TStrongObjectPtr<UMediaProfile> Profile(NewObject<UMediaProfile>(GetTransientPackage()));
	UFileMediaSource* Source = NewObject<UFileMediaSource>(Profile.Get(), TEXT("Source"));
	UFileMediaSource* OtherSource = NewObject<UFileMediaSource>(GetTransientPackage(), TEXT("OtherSource"));
	Profile->AddMediaSource(Source);

	UMediaProfilePlaybackManager* Manager = Profile->GetPlaybackManager();
	if (Manager == nullptr)
	{
		AddError(TEXT("The profile has no playback manager."));
		return false;
	}

	// A source of the profile that was never opened
	bool bIsOpen = true;
	UMediaPlayer* Player = nullptr;
	FString RaisedErrors = CaptureRaisedErrors([Manager, Source, &bIsOpen, &Player]()
	{
		bIsOpen = Manager->IsSourceOpenForScript(Source);
		Player = Manager->GetSourceMediaPlayerForScript(Source);
		Manager->CloseSourceForScript(Source);
	});
	TestTrue(TEXT("Asking about a source that was never opened, and closing it, raise nothing"), RaisedErrors.IsEmpty());
	TestFalse(TEXT("A source that was never opened is not open"), bIsOpen);
	TestTrue(TEXT("A source that was never opened has no media player"), Player == nullptr);

	// A source that is not in the profile, and no source
	for (UMediaSource* NotInProfile : { static_cast<UMediaSource*>(OtherSource), static_cast<UMediaSource*>(nullptr) })
	{
		UAsyncFunctionResultVoid* Result = nullptr;
		RaisedErrors = CaptureRaisedErrors([Manager, NotInProfile, &Result]() { Result = Manager->OpenSourceAsync(NotInProfile); });
		TestTrue(TEXT("Opening a source that is not in the profile raises"), RaisedErrors.Contains(TEXT("is not a media source of media profile")));
		TestTrue(TEXT("and returns nothing to wait for"), Result == nullptr);
	}
	RaisedErrors = CaptureRaisedErrors([Manager, OtherSource]() { Manager->CloseSourceForScript(OtherSource); });
	TestTrue(TEXT("Closing a source that is not in the profile raises"), RaisedErrors.Contains(OtherSource->GetName()));
	RaisedErrors = CaptureRaisedErrors([Manager, OtherSource]() { Manager->IsSourceOpenForScript(OtherSource); });
	TestTrue(TEXT("Asking whether a source that is not in the profile is open raises"), RaisedErrors.Contains(OtherSource->GetName()));
	RaisedErrors = CaptureRaisedErrors([Manager, OtherSource]() { Manager->GetSourceMediaPlayerForScript(OtherSource); });
	TestTrue(TEXT("Asking for the media player of a source that is not in the profile raises"), RaisedErrors.Contains(OtherSource->GetName()));
	TestTrue(TEXT("A source that is not in the profile has no media texture"), Manager->GetSourceMediaTexture(OtherSource) == nullptr);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
