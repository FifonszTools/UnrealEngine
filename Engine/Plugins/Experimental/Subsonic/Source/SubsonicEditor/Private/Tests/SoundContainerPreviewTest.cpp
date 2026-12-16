// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioDeviceManager.h"
#include "CQTest.h"
#include "Editor.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"
#include "StructUtils/InstancedStruct.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicSoundContainer.h"
#include "SubsonicSoundContainerPreview.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"


namespace UE::Subsonic::Editor::Test
{
	namespace SoundContainerPreviewTestPrivate
	{
		USoundWave* MakeWave(float Seconds)
		{
			USoundWave* Wave = NewObject<USoundWave>(GetTransientPackage());
			Wave->Duration = Seconds;
			return Wave;
		}

		bool HasAudioDevice()
		{
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			return GEditor && DeviceManager && DeviceManager->IsValidAudioDevice(GEditor->GetMainAudioDeviceID());
		}

		// A Random selector of two waves, the second quieter than the first, with a release of its own.
		FSoundContainer MakeTwoWaves(USoundWave& FirstWave, USoundWave& SecondWave)
		{
			FSoundContainer Sounds;
			Sounds.Mode = TInstancedStruct<FSoundContainerMode>::Make<FSoundContainerMode_Random>();
			Sounds.SoundData.AddDefaulted_GetRef().SoundWave = &FirstWave;
			FSoundContainerEntry& Second = Sounds.SoundData.AddDefaulted_GetRef();
			Second.SoundWave = &SecondWave;
			FSoundContainerEntryPlaybackData* SecondValues = Second.EntryData.GetMutablePtr<FSoundContainerEntryPlaybackData>();
			SecondValues->Volume = -6.0f;
			SecondValues->ReleaseTime = 0.5f;
			return Sounds;
		}

		const Core::FSubsonicEventActionDefinition* FindEventAction(const USubsonicEventCollection& Collection, FName EventName)
		{
			const Core::FSubsonicEvent* Event = Collection.GetDefinition().FindEvent(EventName);
			return Event && !Event->GetActionCollection().IsEmpty() ? &Event->GetActionCollection()[0] : nullptr;
		}

		Core::BindingUtils::FResolvedActionProperty ResolveMember(const Core::FSubsonicEventActionDefinition& ActionDefinition, FName Path)
		{
			const TInstancedStruct<Core::FSubsonicEventActionBase>& Action = ActionDefinition.GetAction();
			return Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), Action.GetScriptStruct(), Path);
		}

		// The container the preview's Play Sound plays, at the path its consumer names.
		const FSoundContainer* FindPlayedSounds(const USubsonicEventCollection& Collection)
		{
			const Core::FSubsonicEventActionDefinition* PlayAction = FindEventAction(Collection, "Play");
			const UScriptStruct* PlayType = PlayAction ? PlayAction->GetAction().GetScriptStruct() : nullptr;
			const FSoundContainerConsumer* Consumer = PlayType ? SoundContainer::FindConsumer(*PlayType) : nullptr;
			if (!Consumer)
			{
				return nullptr;
			}

			const Core::BindingUtils::FResolvedActionProperty Resolved = ResolveMember(*PlayAction, Consumer->ContainerPath);
			const FStructProperty* ContainerProperty = CastField<FStructProperty>(Resolved.Property);
			return ContainerProperty && ContainerProperty->Struct == FSoundContainer::StaticStruct() ? static_cast<const FSoundContainer*>(Resolved.ValueAddress) : nullptr;
		}

		// The fade out the Stop event's Stop Sound last stopped the sound with, if it overrides the release.
		TOptional<float> FindStopFadeOut(const USubsonicEventCollection& Collection)
		{
			const Core::FSubsonicEventActionDefinition* StopAction = FindEventAction(Collection, "Stop");
			if (!StopAction)
			{
				return {};
			}

			const Core::BindingUtils::FResolvedActionProperty Override = ResolveMember(*StopAction, "bOverrideReleaseTime");
			const Core::BindingUtils::FResolvedActionProperty Release = ResolveMember(*StopAction, "ReleaseTime");
			const FBoolProperty* OverrideProperty = CastField<FBoolProperty>(Override.Property);
			const FFloatProperty* ReleaseProperty = CastField<FFloatProperty>(Release.Property);
			if (!OverrideProperty || !ReleaseProperty || !OverrideProperty->GetPropertyValue(Override.ValueAddress))
			{
				return {};
			}
			return ReleaseProperty->GetPropertyValue(Release.ValueAddress);
		}
	} // namespace SoundContainerPreviewTestPrivate

	TEST_CLASS_WITH_FLAGS(SoundContainerPreviewTest, "Audio.Subsonic.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(APreviewPlaysItsEntryAloneThroughPlaySound)
		{
			using namespace SoundContainerPreviewTestPrivate;

			if (!HasAudioDevice())
			{
				TestRunner->AddInfo(TEXT("Skipped: no audio device (e.g. -nosound)."));
				return;
			}

			USoundWave* FirstWave = MakeWave(1.0f);
			USoundWave* SecondWave = MakeWave(2.0f);
			FSoundContainerPreview Preview;
			const int32 PreviewId = Preview.Play(MakeTwoWaves(*FirstWave, *SecondWave), 1);
			ASSERT_THAT(IsTrue(PreviewId != INDEX_NONE));
			ASSERT_THAT(IsTrue(Preview.IsPlaying(PreviewId)));

			// A Play event of a Play Sound and a Stop event of a Stop Sound.
			const USubsonicEventCollection* Collection = Preview.GetCollection();
			ASSERT_THAT(IsNotNull(Collection));
			CA_ASSUME(Collection);
			const Core::FSubsonicEventActionDefinition* PlayAction = FindEventAction(*Collection, "Play");
			const Core::FSubsonicEventActionDefinition* StopAction = FindEventAction(*Collection, "Stop");
			ASSERT_THAT(IsTrue(PlayAction && PlayAction->GetAction().GetScriptStruct()->GetName() == TEXT("SubsonicEventAction_ActiveSoundPlay")));
			ASSERT_THAT(IsTrue(StopAction && StopAction->GetAction().GetScriptStruct()->GetName() == TEXT("SubsonicEventAction_ActiveSoundStop")));

			// The selector holds the entry alone, so every play picks it, with its own values.
			const FSoundContainer* Played = FindPlayedSounds(*Collection);
			ASSERT_THAT(IsNotNull(Played));
			CA_ASSUME(Played);
			ASSERT_THAT(IsTrue(Played->IsMode<FSoundContainerMode_Random>()));
			ASSERT_THAT(AreEqual(1, Played->SoundData.Num()));
			ASSERT_THAT(IsTrue(Played->SoundData[0].SoundWave.Get() == SecondWave));
			const FSoundContainerEntryPlaybackData* PlayedValues = Played->GetEntryData<FSoundContainerEntryPlaybackData>(0);
			ASSERT_THAT(IsTrue(PlayedValues && PlayedValues->Volume == -6.0f));

			// A stop fades the sound out over the entry's release, as Play Sound has none of its own.
			Preview.Stop();
			ASSERT_THAT(IsFalse(Preview.IsPlaying(PreviewId)));
			const TOptional<float> FadeOut = FindStopFadeOut(*Collection);
			ASSERT_THAT(IsTrue(FadeOut.IsSet() && FadeOut.GetValue() == 0.5f));
		}

		TEST_METHOD(ANewPreviewTakesTheLastOnesPlace)
		{
			using namespace SoundContainerPreviewTestPrivate;

			if (!HasAudioDevice())
			{
				TestRunner->AddInfo(TEXT("Skipped: no audio device (e.g. -nosound)."));
				return;
			}

			const FSoundContainer Sounds = MakeTwoWaves(*MakeWave(1.0f), *MakeWave(2.0f));
			FSoundContainerPreview Preview;
			const int32 FirstId = Preview.Play(Sounds, 0);
			const int32 SecondId = Preview.Play(Sounds, 1);
			ASSERT_THAT(IsTrue(FirstId != INDEX_NONE && SecondId != INDEX_NONE && FirstId != SecondId));
			ASSERT_THAT(IsFalse(Preview.IsPlaying(FirstId)));
			ASSERT_THAT(IsTrue(Preview.IsPlaying(SecondId)));

			// The last one stopped at once to make way, with no fade out.
			const TOptional<float> FadeOut = FindStopFadeOut(*Preview.GetCollection());
			ASSERT_THAT(IsTrue(FadeOut.IsSet() && FadeOut.GetValue() == 0.0f));
		}

		TEST_METHOD(AnUpdateReachesOnlyThePreviewPlaying)
		{
			using namespace SoundContainerPreviewTestPrivate;

			if (!HasAudioDevice())
			{
				TestRunner->AddInfo(TEXT("Skipped: no audio device (e.g. -nosound)."));
				return;
			}

			FSoundContainer Sounds = MakeTwoWaves(*MakeWave(1.0f), *MakeWave(2.0f));
			FSoundContainerPreview Preview;
			const int32 PreviewId = Preview.Play(Sounds, 1);
			ASSERT_THAT(IsTrue(Preview.IsPlaying(PreviewId)));

			Sounds.GetMutableEntryData<FSoundContainerEntryPlaybackData>(1)->Volume = -12.0f;
			Preview.Update(PreviewId, Sounds);
			const FSoundContainer* Played = FindPlayedSounds(*Preview.GetCollection());
			ASSERT_THAT(IsNotNull(Played));
			CA_ASSUME(Played);
			const FSoundContainerEntryPlaybackData* PlayedValues = Played->GetEntryData<FSoundContainerEntryPlaybackData>(0);
			ASSERT_THAT(IsNotNull(PlayedValues));
			CA_ASSUME(PlayedValues);
			ASSERT_THAT(IsTrue(PlayedValues->Volume == -12.0f));

			// A preview that is not playing takes no update.
			Sounds.GetMutableEntryData<FSoundContainerEntryPlaybackData>(1)->Volume = -18.0f;
			Preview.Update(PreviewId + 1, Sounds);
			Preview.Stop();
			Preview.Update(PreviewId, Sounds);
			ASSERT_THAT(IsTrue(PlayedValues->Volume == -12.0f));
		}

		TEST_METHOD(AWaveTheContainerDoesNotHoldGivesNoPreview)
		{
			using namespace SoundContainerPreviewTestPrivate;

			if (!HasAudioDevice())
			{
				TestRunner->AddInfo(TEXT("Skipped: no audio device (e.g. -nosound)."));
				return;
			}

			// The Play event runs, but a container holds only exact SoundWaves, so Play Sound starts nothing for a procedural
			// wave.
			FSoundContainer Sounds;
			Sounds.Mode = TInstancedStruct<FSoundContainerMode>::Make<FSoundContainerMode_Random>();
			Sounds.SoundData.AddDefaulted_GetRef().SoundWave = NewObject<USoundWaveProcedural>(GetTransientPackage());

			FSoundContainerPreview Preview;
			ASSERT_THAT(AreEqual(INDEX_NONE, Preview.Play(Sounds, 0)));
			ASSERT_THAT(IsNotNull(Preview.GetCollection()));
		}

		TEST_METHOD(APlayThatStartsNothingCutsAnEarlierPreviewsFadeOutAndGivesNoPreview)
		{
			using namespace SoundContainerPreviewTestPrivate;

			if (!HasAudioDevice())
			{
				TestRunner->AddInfo(TEXT("Skipped: no audio device (e.g. -nosound)."));
				return;
			}

			// The second wave fades out over its release of 0.5 seconds after Stop, so it still plays at the next Play.
			FSoundContainerPreview Preview;
			ASSERT_THAT(IsTrue(Preview.Play(MakeTwoWaves(*MakeWave(1.0f), *MakeWave(2.0f)), 1) != INDEX_NONE));
			Preview.Stop();
			const TOptional<float> ReleaseFadeOut = FindStopFadeOut(*Preview.GetCollection());
			ASSERT_THAT(IsTrue(ReleaseFadeOut.IsSet() && ReleaseFadeOut.GetValue() == 0.5f));

			// A wave the container doesn't hold starts nothing, so the Play gives no preview rather than the sound still fading
			// out, which the Play stops at once.
			FSoundContainer Sounds;
			Sounds.Mode = TInstancedStruct<FSoundContainerMode>::Make<FSoundContainerMode_Random>();
			Sounds.SoundData.AddDefaulted_GetRef().SoundWave = NewObject<USoundWaveProcedural>(GetTransientPackage());
			ASSERT_THAT(AreEqual(INDEX_NONE, Preview.Play(Sounds, 0)));
			const TOptional<float> CutFadeOut = FindStopFadeOut(*Preview.GetCollection());
			ASSERT_THAT(IsTrue(CutFadeOut.IsSet() && CutFadeOut.GetValue() == 0.0f));
		}

		TEST_METHOD(AnEntryWithNoSoundPlaysNothing)
		{
			using namespace SoundContainerPreviewTestPrivate;

			FSoundContainer Sounds = MakeTwoWaves(*MakeWave(1.0f), *MakeWave(2.0f));
			Sounds.SoundData[0].SoundWave.Reset();

			FSoundContainerPreview Preview;
			ASSERT_THAT(AreEqual(INDEX_NONE, Preview.Play(Sounds, 0)));
			ASSERT_THAT(AreEqual(INDEX_NONE, Preview.Play(Sounds, 2)));
			ASSERT_THAT(IsFalse(Preview.IsPlaying(INDEX_NONE)));
			ASSERT_THAT(IsNull(Preview.GetCollection()));
		}
	};
} // namespace UE::Subsonic::Editor::Test
