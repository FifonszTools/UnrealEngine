// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Evaluation/MovieSceneEvalTemplate.h"
#include "Evaluation/MovieSceneEvaluationTrack.h"
#include "Misc/FrameNumber.h"
#include "MovieScene.h"
#include "../MovieScene/MovieSceneMediaPlayerPropertyTemplate.h"
#include "MovieSceneMediaPlayerPropertySection.h"
#include "MovieSceneMediaPlayerPropertyTrack.h"
#include "MovieSceneMediaSection.h"
#include "MovieSceneSection.h"
#include "StreamMediaSource.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::MovieSceneMediaPlayerPropertyTrackTest::Private
{
	UMovieSceneMediaPlayerPropertyTrack* MakeTrack()
	{
		UMovieScene* MovieScene = NewObject<UMovieScene>(GetTransientPackage());
		return MovieScene->AddTrack<UMovieSceneMediaPlayerPropertyTrack>();
	}

	/** Reads a reflected member of the media player property template, or returns nullptr when the member is missing. */
	template<typename ValueType>
	const ValueType* FindTemplateMember(const FMovieSceneEvalTemplate& Template, const TCHAR* MemberName)
	{
		const FProperty* Property = FMovieSceneMediaPlayerPropertySectionTemplate::StaticStruct()->FindPropertyByName(MemberName);
		return Property ? Property->ContainerPtrToValuePtr<ValueType>(&Template) : nullptr;
	}
}

// The track hosts only media player property sections: Sequencer must not let a user add a media section or a plain
// section to it, because the track template cast assumes the player property section type.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieSceneMediaPlayerPropertyTrackSupportsTypeTest, "Media.Compositing.Contract.PlayerPropertyTrack.SupportsOnlyPlayerPropertySections", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMovieSceneMediaPlayerPropertyTrackSupportsTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::MovieSceneMediaPlayerPropertyTrackTest::Private;

	UMovieSceneMediaPlayerPropertyTrack* Track = MakeTrack();
	if (!Track)
	{
		AddError(TEXT("The test setup failed: no media player property track"));
		return false;
	}

	TestTrue(TEXT("The media player property section type is supported"), Track->SupportsType(UMovieSceneMediaPlayerPropertySection::StaticClass()));
	TestFalse(TEXT("The media section type is not supported"), Track->SupportsType(UMovieSceneMediaSection::StaticClass()));
	TestFalse(TEXT("The base section type is not supported"), Track->SupportsType(UMovieSceneSection::StaticClass()));
	return true;
}

// A new section belongs to the track. The section template carries the section's media source, loop flag and start frame plus the track's property binding,
// and asks for Setup so the property section data is initialized before the first evaluation.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieSceneMediaPlayerPropertyTrackCreateTemplateTest, "Media.Compositing.Contract.PlayerPropertyTrack.NewSectionTemplateCarriesSectionAndBindingAndRequestsSetup", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMovieSceneMediaPlayerPropertyTrackCreateTemplateTest::RunTest(const FString& Parameters)
{
	using namespace UE::MovieSceneMediaPlayerPropertyTrackTest::Private;

	UMovieSceneMediaPlayerPropertyTrack* Track = MakeTrack();
	if (!Track)
	{
		AddError(TEXT("The test setup failed: no media player property track"));
		return false;
	}
	Track->SetPropertyNameAndPath(TEXT("MediaPlayer"), TEXT("Component.MediaPlayer"));

	UMovieSceneMediaPlayerPropertySection* Section = Cast<UMovieSceneMediaPlayerPropertySection>(Track->CreateNewSection());
	if (!TestNotNull(TEXT("CreateNewSection returns a media player property section"), Section))
	{
		return false;
	}
	// A new section is owned by the track and transactional, so it is saved with the sequence and can be undone in the editor.
	TestTrue(TEXT("The new section is outered to the track"), Section->GetOuter() == Track);
	TestTrue(TEXT("The new section is transactional"), Section->HasAnyFlags(RF_Transactional));
	TestFalse(TEXT("Creating a section does not add it to the track"), Track->HasSection(*Section));

	UStreamMediaSource* MediaSource = NewObject<UStreamMediaSource>(GetTransientPackage());
	Section->MediaSource = MediaSource;
	Section->bLoop = true;
	Section->SetRange(TRange<FFrameNumber>(FFrameNumber(120), FFrameNumber(240)));
	Track->AddSection(*Section);

	FMovieSceneEvalTemplatePtr TemplatePtr = Track->CreateTemplateForSection(*Section);
	if (!TestTrue(TEXT("CreateTemplateForSection returns a template"), TemplatePtr.IsValid()))
	{
		return false;
	}
	if (!TestTrue(TEXT("The template reports the media player property template struct"), &TemplatePtr->GetScriptStruct() == FMovieSceneMediaPlayerPropertySectionTemplate::StaticStruct()))
	{
		return false;
	}

	const FMovieSceneEvalTemplate& Template = TemplatePtr.GetValue();
	const TObjectPtr<UMediaSource>* TemplateSource = FindTemplateMember<TObjectPtr<UMediaSource>>(Template, TEXT("MediaSource"));
	const bool* TemplateLoop = FindTemplateMember<bool>(Template, TEXT("bLoop"));
	const FFrameNumber* TemplateStart = FindTemplateMember<FFrameNumber>(Template, TEXT("SectionStartFrame"));
	const FMovieScenePropertySectionData* TemplateBinding = FindTemplateMember<FMovieScenePropertySectionData>(Template, TEXT("PropertyData"));
	if (!TemplateSource || !TemplateLoop || !TemplateStart || !TemplateBinding)
	{
		AddError(TEXT("The test setup failed: a media player property template member is not reflected"));
		return false;
	}

	TestTrue(TEXT("The template plays the section's media source"), TemplateSource->Get() == MediaSource);
	TestTrue(TEXT("The template keeps the section's loop flag"), *TemplateLoop);
	TestEqual(TEXT("The template starts at the section's start frame"), TemplateStart->Value, 120);
	TestEqual(TEXT("The template binds the track's property name"), TemplateBinding->PropertyName, FName(TEXT("MediaPlayer")));
	TestEqual(TEXT("The template binds the track's property path"), TemplateBinding->PropertyPath, FString(TEXT("Component.MediaPlayer")));

	// The evaluation track compiler calls SetupOverrides on every child template it hosts.
	FMovieSceneEvaluationTrack EvaluationTrack(FGuid::NewGuid());
	const int32 TemplateIndex = EvaluationTrack.AddChildTemplate(MoveTemp(TemplatePtr));
	TestFalse(TEXT("A new template does not request Setup before its overrides are set up"), EvaluationTrack.GetChildTemplate(TemplateIndex).RequiresSetup());
	EvaluationTrack.SetupOverrides();
	TestTrue(TEXT("The template requests Setup once its overrides are set up"), EvaluationTrack.GetChildTemplate(TemplateIndex).RequiresSetup());
	TestFalse(TEXT("The template does not request TearDown"), EvaluationTrack.GetChildTemplate(TemplateIndex).RequiresTearDown());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
