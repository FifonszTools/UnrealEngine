// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Sound/SoundWaveProcedural.h"
#include "UObject/UnrealType.h"
#include "WaveformTransformationFade.h"
#include "WaveformTransformationTrimFade.h"

BEGIN_DEFINE_SPEC(
	FWaveformTransformationTrimFadeSpec,
	TEXT("Audio.WaveformEditor.Transformations.TrimFade"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	UWaveformTransformationTrimFade* Trim = nullptr;
	float FadeInDuration = 0.f;
	float FadeOutDuration = 0.f;

	// Scripts edit through set_editor_property, which notifies the edited object only.
	void NotifyChanged(FName PropertyName)
	{
		FPropertyChangedEvent ChangedEvent(FindFProperty<FProperty>(UWaveformTransformationTrimFade::StaticClass(), PropertyName));
		Trim->PostEditChangeProperty(ChangedEvent);
	}

	void ExpectFadeDurationsUnchanged()
	{
		const FTransformationFadeFunctionData& Region = Trim->GetFadeRegion();
		TestEqual(TEXT("Fade-in duration"), Region.FadeIn->Duration, FadeInDuration);
		TestEqual(TEXT("Fade-out duration"), Region.FadeOut->Duration, FadeOutDuration);
	}

END_DEFINE_SPEC(FWaveformTransformationTrimFadeSpec)

void FWaveformTransformationTrimFadeSpec::Define()
{
	BeforeEach([this]()
	{
		Trim = NewObject<UWaveformTransformationTrimFade>();
		const FTransformationFadeFunctionData& Region = Trim->GetFadeRegion();
		FadeInDuration = Region.FadeIn->Duration;
		FadeOutDuration = Region.FadeOut->Duration;
	});

	Describe(TEXT("Editing before a sound wave configures it"), [this]()
	{
		It(TEXT("leaves the fades alone while EndTime is unset"), [this]()
		{
			Trim->StartTime = 0.25;
			NotifyChanged(GET_MEMBER_NAME_CHECKED(UWaveformTransformationTrimFade, StartTime));
			ExpectFadeDurationsUnchanged();
		});

		It(TEXT("leaves the fades alone when EndTime is before StartTime"), [this]()
		{
			Trim->StartTime = 0.75;
			Trim->EndTime = 0.25;
			NotifyChanged(GET_MEMBER_NAME_CHECKED(UWaveformTransformationTrimFade, EndTime));
			ExpectFadeDurationsUnchanged();
		});

		It(TEXT("still limits the fades to a valid trim range"), [this]()
		{
			Trim->EndTime = 0.1;
			NotifyChanged(GET_MEMBER_NAME_CHECKED(UWaveformTransformationTrimFade, EndTime));
			const FTransformationFadeFunctionData& Region = Trim->GetFadeRegion();
			TestTrue(TEXT("Fade-in fits the trim"), Region.FadeIn->Duration <= 0.1f);
			TestTrue(TEXT("Fade-out fits the trim"), Region.FadeOut->Duration <= 0.1f);
		});
	});

	Describe(TEXT("Loading a sound wave with a TrimFade saved before the fade functions existed"), [this]()
	{
		It(TEXT("migrates the fades before the wave builds its DDC key"), [this]()
		{
			constexpr float SavedFadeDuration = 0.05f;

			USoundWaveProcedural* Wave = NewObject<USoundWaveProcedural>();
			Trim = NewObject<UWaveformTransformationTrimFade>(Wave);
			PRAGMA_DISABLE_DEPRECATION_WARNINGS
			Trim->StartFadeTime = SavedFadeDuration;
			Trim->EndFadeTime = SavedFadeDuration;
			PRAGMA_ENABLE_DEPRECATION_WARNINGS
			Wave->Transformations.Add(Trim);

			// The loader can PostLoad the wave before the TrimFade it owns.
			Trim->SetFlags(RF_NeedPostLoad);
			Wave->SetFlags(RF_NeedPostLoad);
			Wave->ConditionalPostLoad();

			TestFalse(TEXT("TrimFade was post-loaded by the wave"), Trim->HasAnyFlags(RF_NeedPostLoad));
			const FTransformationFadeFunctionData& Region = Trim->GetFadeRegion();
			TestEqual(TEXT("Fade-in duration"), Region.FadeIn->Duration, SavedFadeDuration);
			TestEqual(TEXT("Fade-out duration"), Region.FadeOut->Duration, SavedFadeDuration);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
