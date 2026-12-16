// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"

#include "ActiveSound.h"
#include "Audio/ActiveSoundCompletion.h"
#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "AudioThread.h"
#include "Components/ActorTestSpawner.h"
#include "Components/AudioComponent.h"
#include "Containers/Set.h"
#include "Components/SceneComponent.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Internationalization/Internationalization.h"
#include "Interfaces/MetasoundOutputFormatInterfaces.h"
#include "MetasoundBuilderBase.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundSource.h"
#include "Misc/ScopeExit.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundConcurrency.h"
#include "Sound/SoundWave.h"
#include "StandardDataStores/SubsonicActiveSoundDataStore.h"
#include "StandardDataStores/SubsonicActiveSoundInstance.h"
#include "StructUtils/InstancedStruct.h"
#include "SubsonicActiveSoundTestOwner.h"
#include "SubsonicDeviceUtils.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicExecutor.h"
#include "SubsonicExecutorHost.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicHandles.h"
#include "SubsonicParameterStore.h"
#include "SubsonicPlayModes.h"
#include "SubsonicSoundContainer.h"
#include "SubsonicValidation.h"
#include "Templates/Function.h"
#include "Templates/Tuple.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

/**
 * Coverage of the Sound actions run by an executor: Play Sound playing under its handle with no UAudioComponent, a
 * released sound kept until its completion, stopped ones included, Execute On Finished running its event once and not
 * for a start the device rejected, a sound stopping with its owner or its executor even while still held, and a restart
 * giving way when its owner's actor sound parameters hand the name to a new sound. Completions are reported by hand, as
 * the device reports them, and settled by ticking the data store, so the tests do not depend on when the device ends a
 * sound.
 */
namespace UE::Subsonic::Test
{
	namespace ActiveSoundActionsTestPrivate
	{
		using FActionStruct = TInstancedStruct<Core::FSubsonicEventActionBase>;

		// The Sound actions are private to SubsonicEngine, so they are found, built and configured through reflection.
		const UScriptStruct* FindEngineStruct(const TCHAR* StructName)
		{
			return FindObject<UScriptStruct>(nullptr, *FString::Printf(TEXT("/Script/SubsonicEngine.%s"), StructName));
		}

		template <typename ValueType>
		ValueType* FindMember(const UScriptStruct& Struct, void* StructMemory, const FName MemberName)
		{
			const FProperty* Property = Struct.FindPropertyByName(MemberName);
			return Property ? Property->ContainerPtrToValuePtr<ValueType>(StructMemory) : nullptr;
		}

		// A Sound action addressing the sound under HandleName.
		FActionStruct MakeAction(const TCHAR* StructName, const FName HandleName)
		{
			FActionStruct Action;
			if (const UScriptStruct* Struct = FindEngineStruct(StructName))
			{
				Action.InitializeAsScriptStruct(Struct);
				Action.GetMutable().SetAudioHandleName("Handle", HandleName);
			}
			return Action;
		}

		// The instanced struct that holds the sound kind of a Play Sound action of Struct at Memory, its Context's Sound,
		// reached through reflection. Null for an action of another type.
		FInstancedStruct* FindPlaySoundKind(const UScriptStruct* Struct, void* Memory)
		{
			const FStructProperty* ContextProperty = Struct && Memory ? CastField<FStructProperty>(Struct->FindPropertyByName("Context")) : nullptr;
			return ContextProperty ? FindMember<FInstancedStruct>(*ContextProperty->Struct, ContextProperty->ContainerPtrToValuePtr<void>(Memory), "Sound") : nullptr;
		}

		// The sound container of a Play Sound action of Struct at Memory, held by its Sound Container kind as a new action
		// holds it. Null in the MetaSound kind.
		FSoundContainer* FindPlaySounds(const UScriptStruct* Struct, void* Memory)
		{
			FInstancedStruct* Kind = FindPlaySoundKind(Struct, Memory);
			const UScriptStruct* KindStruct = Kind ? Kind->GetScriptStruct() : nullptr;
			return KindStruct ? FindMember<FSoundContainer>(*KindStruct, Kind->GetMutableMemory(), "Container") : nullptr;
		}

		FSoundContainer* FindPlaySounds(FActionStruct& PlayAction)
		{
			return FindPlaySounds(PlayAction.GetScriptStruct(), PlayAction.GetMutableMemory());
		}

		// A Play Sound action playing Sound under HandleName, from its container's one Single mode entry, in PlaybackMode and
		// TriggerMode. Limit plays at most MaxCount sounds at once, or the action's own default when unset. Each play is a
		// new sound, which takes the name.
		FActionStruct MakePlayAction(const FName HandleName, USoundWave* Sound, const ESoundContainerPlaybackMode PlaybackMode = ESoundContainerPlaybackMode::OneShot
			, const ESubsonicTriggerMode TriggerMode = ESubsonicTriggerMode::Limit, const TOptional<int32> MaxCount = {})
		{
			FActionStruct Action = MakeAction(TEXT("SubsonicEventAction_ActiveSoundPlay"), HandleName);
			const UScriptStruct* Struct = Action.GetScriptStruct();
			if (!Struct)
			{
				return Action;
			}

			if (FSoundContainer* Sounds = FindPlaySounds(Action))
			{
				if (Sounds->SoundData.Num() == 1)
				{
					Sounds->SoundData[0].SoundWave = Sound;
				}
				Sounds->PlaybackMode = PlaybackMode;
			}
			if (ESubsonicTriggerMode* TriggerModeValue = FindMember<ESubsonicTriggerMode>(*Struct, Action.GetMutableMemory(), "TriggerMode"))
			{
				*TriggerModeValue = TriggerMode;
			}
			if (int32* MaxCountValue = FindMember<int32>(*Struct, Action.GetMutableMemory(), "MaxCount"); MaxCountValue && MaxCount.IsSet())
			{
				*MaxCountValue = MaxCount.GetValue();
			}
			return Action;
		}

		// A Play Sound action playing MetaSound under HandleName in its MetaSound kind, which has no container and so no
		// playback mode, under TriggerMode and MaxCount as MakePlayAction takes them. The kind is set through reflection, as
		// the switch that the editors make is editor-only.
		FActionStruct MakeMetaSoundPlayAction(const FName HandleName, UMetaSoundSource* MetaSound, const ESubsonicTriggerMode TriggerMode = ESubsonicTriggerMode::Limit, const TOptional<int32> MaxCount = {})
		{
			FActionStruct Action = MakePlayAction(HandleName, nullptr, ESoundContainerPlaybackMode::OneShot, TriggerMode, MaxCount);
			FInstancedStruct* Kind = FindPlaySoundKind(Action.GetScriptStruct(), Action.GetMutableMemory());
			const UScriptStruct* MetaSoundKind = FindEngineStruct(TEXT("ActiveSoundPlaySound_MetaSound"));
			const FSoftObjectProperty* MetaSoundProperty = MetaSoundKind ? CastField<FSoftObjectProperty>(MetaSoundKind->FindPropertyByName("MetaSound")) : nullptr;
			if (Kind && MetaSoundProperty)
			{
				Kind->InitializeAs(MetaSoundKind);
				MetaSoundProperty->SetObjectPropertyValue(MetaSoundProperty->ContainerPtrToValuePtr<void>(Kind->GetMutableMemory()), MetaSound);
			}
			return Action;
		}

		// Adds to Play Sound's routing a modifier of ModifierStructName, whose types are private to SubsonicEngine too, that
		// Author sets values on. The property system sees each TInstancedStruct as the FInstancedStruct it wraps.
		void AddPlayModifier(FActionStruct& PlayAction, const TCHAR* ModifierStructName, TFunctionRef<void(const UScriptStruct& ModifierStruct, void* ModifierMemory)> Author)
		{
			const UScriptStruct* Struct = PlayAction.GetScriptStruct();
			TArray<FInstancedStruct>* Modifiers = Struct ? FindMember<TArray<FInstancedStruct>>(*Struct, PlayAction.GetMutableMemory(), "Modifiers") : nullptr;
			const UScriptStruct* ModifierStruct = FindEngineStruct(ModifierStructName);
			if (Modifiers && ModifierStruct)
			{
				FInstancedStruct& Modifier = Modifiers->AddDefaulted_GetRef();
				Modifier.InitializeAs(ModifierStruct);
				Author(*ModifierStruct, Modifier.GetMutableMemory());
			}
		}

		// Adds Attenuation to Play Sound's routing.
		void AddPlayAttenuation(FActionStruct& PlayAction, USoundAttenuation* Attenuation)
		{
			AddPlayModifier(PlayAction, TEXT("ActiveSoundPlayModifier_Attenuation"), [Attenuation](const UScriptStruct& ModifierStruct, void* ModifierMemory)
			{
				if (TObjectPtr<USoundAttenuation>* Value = FindMember<TObjectPtr<USoundAttenuation>>(ModifierStruct, ModifierMemory, "Attenuation"))
				{
					*Value = Attenuation;
				}
			});
		}

		// A Modify Sound action whose one Execute On Finished modifier executes EventName once the sound under HandleName finishes.
		FActionStruct MakeExecuteOnFinishedAction(const FName HandleName, const FName EventName)
		{
			FActionStruct Action = MakeAction(TEXT("SubsonicEventAction_ActiveSoundModify"), HandleName);
			const UScriptStruct* Struct = Action.GetScriptStruct();
			const UScriptStruct* ModifierStruct = FindEngineStruct(TEXT("SubsonicEventAction_ActiveSoundModifier_ExecuteOnFinished"));
			const FArrayProperty* ModifiersProperty = Struct ? CastField<FArrayProperty>(Struct->FindPropertyByName("Modifiers")) : nullptr;
			const FStructProperty* ModifierProperty = ModifiersProperty ? CastField<FStructProperty>(ModifiersProperty->Inner) : nullptr;
			if (!ModifierStruct || !ModifierProperty || ModifierProperty->Struct != FInstancedStruct::StaticStruct())
			{
				return Action;
			}

			// The property system sees each TInstancedStruct element as the FInstancedStruct it wraps.
			FScriptArrayHelper Modifiers(ModifiersProperty, ModifiersProperty->ContainerPtrToValuePtr<void>(Action.GetMutableMemory()));
			FInstancedStruct& Modifier = *reinterpret_cast<FInstancedStruct*>(Modifiers.GetRawPtr(Modifiers.AddValue()));
			Modifier.InitializeAs(ModifierStruct);
			if (FName* Event = FindMember<FName>(*ModifierStruct, Modifier.GetMutableMemory(), "Event"))
			{
				*Event = EventName;
			}
			return Action;
		}

		// The number of modifiers on a Modify Sound action, to check MakeExecuteOnFinishedAction built one.
		int32 CountModifiers(FActionStruct& Action)
		{
			const UScriptStruct* Struct = Action.GetScriptStruct();
			const FArrayProperty* ModifiersProperty = Struct ? CastField<FArrayProperty>(Struct->FindPropertyByName("Modifiers")) : nullptr;
			if (!ModifiersProperty)
			{
				return 0;
			}
			FScriptArrayHelper Modifiers(ModifiersProperty, ModifiersProperty->ContainerPtrToValuePtr<void>(Action.GetMutableMemory()));
			return Modifiers.Num();
		}

		void AddAction(USubsonicEventCollection& Collection, const FName EventName, FActionStruct&& Action)
		{
			Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetMutableDefinition();
			if (!Definition.ContainsEvent(EventName))
			{
				Definition.AddEvent(EventName);
			}

			if (Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection.GetHandle(), .EventName = EventName }))
			{
				ActionDefinition->SetAction(MoveTemp(Action));
			}
		}

		// A wave of Duration seconds that needs no asset. A looping one plays until stopped; the other is a one-shot, which a
		// release leaves playing to its end. A plain wave, as Play Sound plays. It holds no audio, which the device never
		// renders within a test.
		USoundWave* MakeSound(const bool bLooping, const float Duration = 60.0f)
		{
			USoundWave* Sound = NewObject<USoundWave>(GetTransientPackage());
			Sound->NumChannels = 1;
			Sound->SetSampleRate(48000);
			Sound->Duration = Duration;
			Sound->bLooping = bLooping;
			return Sound;
		}

		// Whether the main device loops the sound under AudioComponentID, read as CountSoundsPlayingOnDevice reads it.
		bool IsLoopingOnDevice(const uint64 AudioComponentID)
		{
			const TSharedRef<bool> bLooping = MakeShared<bool>(false);
			FAudioDeviceManager::Get()->GetMainAudioDeviceRaw()->SendCommandToActiveSounds(AudioComponentID, [bLooping](FActiveSound& ActiveSound)
			{
				*bLooping = *bLooping || ActiveSound.IsLooping();
			});
			return *bLooping;
		}

		bool HasMainAudioDevice()
		{
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			return DeviceManager && DeviceManager->GetMainAudioDeviceHandle().IsValid();
		}

		int32 CountAudioComponents()
		{
			int32 NumAudioComponents = 0;
			for (TObjectIterator<UAudioComponent> It; It; ++It)
			{
				++NumAudioComponents;
			}
			return NumAudioComponents;
		}

		// Whether the main device fades the sound under AudioComponentID out, read as CountSoundsPlayingOnDevice reads it.
		bool IsFadingOutOnDevice(const uint64 AudioComponentID)
		{
			const TSharedRef<bool> bFadingOut = MakeShared<bool>(false);
			FAudioDeviceManager::Get()->GetMainAudioDeviceRaw()->SendCommandToActiveSounds(AudioComponentID, [bFadingOut](FActiveSound& ActiveSound)
			{
				*bFadingOut = *bFadingOut || ActiveSound.FadeOut != FActiveSound::EFadeOut::None;
			});
			return *bFadingOut;
		}

		// A Stop Sound action stopping the sound under HandleName, over ReleaseTime when set.
		FActionStruct MakeStopAction(const FName HandleName, const TOptional<float> ReleaseTime = {})
		{
			FActionStruct Action = MakeAction(TEXT("SubsonicEventAction_ActiveSoundStop"), HandleName);
			const UScriptStruct* Struct = Action.GetScriptStruct();
			if (Struct && ReleaseTime.IsSet())
			{
				if (bool* bOverrideReleaseTime = FindMember<bool>(*Struct, Action.GetMutableMemory(), "bOverrideReleaseTime"))
				{
					*bOverrideReleaseTime = true;
				}
				if (float* ReleaseTimeValue = FindMember<float>(*Struct, Action.GetMutableMemory(), "ReleaseTime"))
				{
					*ReleaseTimeValue = ReleaseTime.GetValue();
				}
			}
			return Action;
		}

		// A MetaSound a source builder builds, declaring the OneShot interface when bIsOneShot, so it can play: one with no
		// graph fails to register. Its builder and it take names nothing else in the transient package has: a MetaSound
		// built under its builder's name collides with it, which is fatal.
		UMetaSoundSource* MakeMetaSound(const bool bIsOneShot)
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			FMetaSoundBuilderNodeOutputHandle OnPlayOutput;
			FMetaSoundBuilderNodeInputHandle OnFinishedInput;
			TArray<FMetaSoundBuilderNodeInputHandle> AudioOutInputs;
			const FName BuilderName = MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSourceBuilder::StaticClass(), "SubsonicOneShotSoundBuilder");
			const UMetaSoundSourceBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreateSourceBuilder(
				BuilderName, OnPlayOutput, OnFinishedInput, AudioOutInputs, Result, EMetaSoundOutputAudioFormat::Mono, bIsOneShot);
			if (!Builder)
			{
				return nullptr;
			}

			const FName SourceName = MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSource::StaticClass(), "SubsonicOneShotSound");
			return Cast<UMetaSoundSource>(Builder->BuildNewMetaSound(SourceName).GetObject());
		}

		// The sounds the main device plays under AudioComponentID and has not been asked to stop. Only answered at once
		// with the audio thread suspended, which runs the device's commands, this query included, on the calling thread.
		int32 CountSoundsPlayingOnDevice(const uint64 AudioComponentID)
		{
			FAudioDevice* AudioDevice = FAudioDeviceManager::Get()->GetMainAudioDeviceRaw();
			const TSharedRef<int32> NumSounds = MakeShared<int32>(0);
			AudioDevice->SendCommandToActiveSounds(AudioComponentID, [AudioDevice, NumSounds](FActiveSound& ActiveSound)
			{
				if (!AudioDevice->IsPendingStop(&ActiveSound))
				{
					++*NumSounds;
				}
			});
			return *NumSounds;
		}

		// A collection running on an executor on the main device, and the data store its sounds live in.
		class FSoundExecutor
		{
		public:
			~FSoundExecutor()
			{
				Host.Stop();

				// A completion reported by hand leaves its sound believing nothing plays, so dropping it stops nothing.
				// Whatever the device still plays under an id this test saw is stopped here instead.
				if (FAudioDevice* AudioDevice = FAudioDeviceManager::Get() ? FAudioDeviceManager::Get()->GetMainAudioDeviceRaw() : nullptr)
				{
					for (const uint64 AudioComponentID : SeenAudioComponentIDs)
					{
						AudioDevice->StopActiveSound(AudioComponentID);
					}
				}
			}

			// Starts Collection, its executor parented to Owner, or to the transient package when null.
			bool Start(USubsonicEventCollection& Collection, UObject* Owner = nullptr)
			{
				Collection.GetMutableDefinition().SyncAudioHandles();
				if (!Host.Start(Owner ? *Owner : *GetTransientPackage(), Spawner.GetWorld(), Collection))
				{
					return false;
				}

				Key = Core::FExecutorScopeKey(Host.GetExecutor()->GetExecutor());
				DataStore = FindDeviceSubsystem<USubsonicActiveSoundDataStore>(Key);
				return DataStore != nullptr;
			}

			void Execute(const FName EventName)
			{
				Host.GetExecutor()->ExecuteEvent(EventName, FSubsonicParameterStore());
			}

			// The sound actions address under Name, or null. Held, it outlives its removal from the data store.
			TSharedPtr<FSubsonicActiveSoundInstance> Find(const FName Name)
			{
				TSharedPtr<FSubsonicActiveSoundInstance> Sound = DataStore->FindActiveSound(Key, Name);
				if (Sound)
				{
					SeenAudioComponentIDs.Add(Sound->GetAudioComponentID());
				}
				return Sound;
			}

			// The sounds under Name this executor's data store entries track, addressable and released.
			int32 CountSounds(const FName Name)
			{
				int32 NumSounds = 0;
				DataStore->ForEachActiveSound(Key, [this, Name, &NumSounds](const FSubsonicActiveSoundInstance& Sound)
				{
					if (Sound.GetName() == Name)
					{
						SeenAudioComponentIDs.Add(Sound.GetAudioComponentID());
						++NumSounds;
					}
				});
				return NumSounds;
			}

			// The sounds under Name that Max Count counts: those playing to an end of their own, addressable or released. A
			// stopped sound is left out, though the data store tracks it until its completion.
			int32 CountPlayingSounds(const FName Name) const
			{
				return DataStore->CountPlayingSounds(Key, Name);
			}

			// Reports the completion of one playback of Sound, as the device does, and settles it, as the data store's
			// tick does. Sound leaves the data store when that was its last playback.
			// Reports the sound's completion as the device would, which the data store records until its next tick.
			void Report(const FSubsonicActiveSoundInstance& Sound, const bool bFailedToStart = false)
			{
				// The report is the audio thread's to make. Suspended, its work runs here, and the report reaches the data
				// store at once.
				FAudioThreadSuspendContext AudioThreadSuspend;
				::Audio::ReportActiveSoundComplete(Sound.GetAudioComponentID(), bFailedToStart);
			}

			// Reports the sound's completion and settles it, as the data store's next tick does.
			void Complete(const FSubsonicActiveSoundInstance& Sound, const bool bFailedToStart = false)
			{
				Report(Sound, bFailedToStart);
				Tick();
			}

			void Tick()
			{
				DataStore->Tick(0.0f);
			}

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			USubsonicActiveSoundDataStore* DataStore = nullptr;
			Core::FExecutorScopeKey Key;
			TSet<uint64> SeenAudioComponentIDs;
		};
	} // namespace ActiveSoundActionsTestPrivate

	TEST_CLASS_WITH_FLAGS(SubsonicActiveSoundActionsTest, "Audio.Subsonic.Engine.ActiveSoundActions",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(PlaySoundPlaysUnderItsHandleWithNoAudioComponent)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so a sound it took is found under the id at once.
			FAudioThreadSuspendContext AudioThreadSuspend;
			const int32 NumAudioComponentsBefore = CountAudioComponents();

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestMusic", MakeSound(/*bLooping*/ false)));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");

			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = Executor.Find("TestMusic");
			ASSERT_THAT(IsNotNull(Sound));
			ASSERT_THAT(IsTrue(Sound->IsPlaying()));

			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Sound->GetAudioComponentID())));
			ASSERT_THAT(AreEqual(NumAudioComponentsBefore, CountAudioComponents()));
		}

		TEST_METHOD(APlayingSoundFollowsAPublicCollectionParameterItsPitchIsBoundTo)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// The collection's public Pitch and private Detune, each bound to the pitch of a Play Sound of its own. The first
			// randomizes its pitch, so its play moves it by an amount of its own.
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			FSubsonicParameterStore& Parameters = Collection->GetMutableDefinition().GetMutableParameters();
			Parameters.GetParameters().AddProperty("Pitch", EPropertyBagPropertyType::Float);
			Parameters.GetParameters().AddProperty("Detune", EPropertyBagPropertyType::Float);
			Parameters.SetMemberAccess("Pitch", ESubsonicMemberAccess::Public);

			const FName PitchPath("Context.Sound.Container.ContainerData.PitchShift");
			FActionStruct Bound = MakePlayAction("TestBoundPitch", MakeSound(/*bLooping*/ false));
			FSoundContainer* BoundSounds = FindPlaySounds(Bound);
			FSoundContainerPlaybackData* BoundShared = BoundSounds ? BoundSounds->ContainerData.GetMutablePtr<FSoundContainerPlaybackData>() : nullptr;
			ASSERT_THAT(IsNotNull(BoundShared));
			CA_ASSUME(BoundShared);
			BoundShared->PitchShiftRandomOffset = 2.0f;
			Bound.GetMutable().AddPropertyBinding("Pitch", PitchPath);
			AddAction(*Collection, "Play", MoveTemp(Bound));
			FActionStruct Constant = MakePlayAction("TestConstantPitch", MakeSound(/*bLooping*/ false));
			Constant.GetMutable().AddPropertyBinding("Detune", PitchPath);
			AddAction(*Collection, "Play", MoveTemp(Constant));
			Collection->GetMutableDefinition().BindAllParameters();

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> BoundSound = Executor.Find("TestBoundPitch");
			const TSharedPtr<FSubsonicActiveSoundInstance> ConstantSound = Executor.Find("TestConstantPitch");
			ASSERT_THAT(IsTrue(BoundSound.IsValid() && BoundSound->IsPlaying()));
			ASSERT_THAT(IsTrue(ConstantSound.IsValid() && ConstantSound->IsPlaying()));
			const float PlayedRate = BoundSound->GetPlaybackRate();

			// Script raises Pitch an octave: the playing sound follows, moved by the amount its play picked, with no new pick.
			const auto Write = [&Executor](const FName Name, const float Value)
			{
				FSubsonicParameterStore Written;
				Written.GetParameters().AddProperty(Name, EPropertyBagPropertyType::Float);
				Written.GetParameters().SetValueFloat(Name, Value);
				Executor.Host.GetExecutor()->SetParameters(MoveTemp(Written));
			};
			Write("Pitch", 12.0f);
			ASSERT_THAT(IsNear(2.0f * PlayedRate, BoundSound->GetPlaybackRate(), 1.0e-3f));

			// A write of the private Detune is dropped, as no script writes a Private parameter, so no sound follows it.
			TestRunner->AddExpectedMessagePlain(TEXT("script writes only those"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			Write("Detune", 12.0f);
			ASSERT_THAT(IsNear(1.0f, ConstantSound->GetPlaybackRate(), 1.0e-3f));

			// Clearing the executor's Pitch brings the collection's back.
			ASSERT_THAT(IsTrue(Executor.Host.GetExecutor()->ClearParameter("Pitch")));
			ASSERT_THAT(IsNear(PlayedRate, BoundSound->GetPlaybackRate(), 1.0e-3f));
		}

		TEST_METHOD(AReleasedSoundStaysTrackedUntilItsCompletion)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestReleased", MakeSound(/*bLooping*/ false)));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> First = Executor.Find("TestReleased");
			ASSERT_THAT(IsNotNull(First));

			// The second play takes the name, and the first, a one-shot, plays on to its end.
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> Second = Executor.Find("TestReleased");
			ASSERT_THAT(IsTrue(Second.IsValid() && Second != First));
			ASSERT_THAT(IsTrue(First->IsPlaying()));
			ASSERT_THAT(AreEqual(2, Executor.CountSounds("TestReleased")));

			Executor.Complete(*First);
			ASSERT_THAT(AreEqual(1, Executor.CountSounds("TestReleased")));
			ASSERT_THAT(IsTrue(Executor.Find("TestReleased") == Second));
		}

		TEST_METHOD(AStoppedSoundStillFinishesWhenItsNameIsReused)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestStopped", MakeSound(/*bLooping*/ true)));
			AddAction(*Collection, "Stop", MakeAction(TEXT("SubsonicEventAction_ActiveSoundStop"), "TestStopped"));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> First = Executor.Find("TestStopped");
			ASSERT_THAT(IsNotNull(First));

			bool bFirstFinished = false;
			First->SetFinishedListener(&bFirstFinished, FSubsonicActiveSoundInstance::FOnActiveSoundFinished::FDelegate::CreateLambda(
				[&bFirstFinished](FSubsonicActiveSoundInstance&, bool)
				{
					bFirstFinished = true;
				}));

			// Stopped, the first still owes its completion when the next play takes the name.
			Executor.Execute("Stop");
			ASSERT_THAT(IsFalse(First->IsPlaying()));
			ASSERT_THAT(IsTrue(First->IsAwaitingCompletion()));

			Executor.Execute("Play");
			ASSERT_THAT(AreEqual(2, Executor.CountSounds("TestStopped")));

			Executor.Complete(*First);
			ASSERT_THAT(IsTrue(bFirstFinished));
			ASSERT_THAT(AreEqual(1, Executor.CountSounds("TestStopped")));
		}

		TEST_METHOD(ExecuteOnFinishedRunsItsEventOnce)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			FActionStruct ListenAction = MakeExecuteOnFinishedAction("TestListened", "Done");
			ASSERT_THAT(AreEqual(1, CountModifiers(ListenAction)));

			// Done plays a new sound each time it runs, so the sounds under its name count its runs.
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestListened", MakeSound(/*bLooping*/ false)));
			AddAction(*Collection, "Listen", MoveTemp(ListenAction));
			AddAction(*Collection, "Done", MakePlayAction("TestDone", MakeSound(/*bLooping*/ false)));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");

			// Executed twice on the same sound, the action is still heard once.
			Executor.Execute("Listen");
			Executor.Execute("Listen");

			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = Executor.Find("TestListened");
			ASSERT_THAT(IsNotNull(Sound));
			Executor.Complete(*Sound);

			ASSERT_THAT(IsNull(Executor.Find("TestListened")));
			ASSERT_THAT(AreEqual(1, Executor.CountSounds("TestDone")));
		}

		TEST_METHOD(AStartTheDeviceRejectedRunsNoExecuteOnFinished)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestRejected", MakeSound(/*bLooping*/ false)));
			AddAction(*Collection, "Listen", MakeExecuteOnFinishedAction("TestRejected", "Done"));
			AddAction(*Collection, "Done", MakePlayAction("TestRejectedDone", MakeSound(/*bLooping*/ false)));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");
			Executor.Execute("Listen");

			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = Executor.Find("TestRejected");
			ASSERT_THAT(IsNotNull(Sound));
			ASSERT_THAT(IsTrue(Sound->OnFinished().IsBound()));

			// The rejected sound settles and leaves the store, but never played, so it never finished either.
			Executor.Complete(*Sound, /*bFailedToStart*/ true);
			ASSERT_THAT(IsNull(Executor.Find("TestRejected")));
			ASSERT_THAT(AreEqual(0, Executor.CountSounds("TestRejectedDone")));
		}

		TEST_METHOD(ASoundStopsWhenItsOwnerIsDestroyed)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sound at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestOwned", MakeSound(/*bLooping*/ true)));

			// An actor with no root component still owns the sounds an executor under it plays.
			FSoundExecutor Executor;
			AActor& Owner = Executor.Spawner.SpawnActor<AActor>();
			ASSERT_THAT(IsTrue(Executor.Start(*Collection, &Owner)));
			Executor.Execute("Play");

			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = Executor.Find("TestOwned");
			ASSERT_THAT(IsNotNull(Sound));
			ASSERT_THAT(IsTrue(Sound->IsPlaying()));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Sound->GetAudioComponentID())));

			Owner.Destroy();
			Executor.Tick();
			ASSERT_THAT(IsFalse(Sound->IsPlaying()));
			ASSERT_THAT(AreEqual(0, CountSoundsPlayingOnDevice(Sound->GetAudioComponentID())));

			// Stopped, it stays tracked until the device reports the stop.
			ASSERT_THAT(IsTrue(Sound->IsAwaitingCompletion()));
		}

		TEST_METHOD(UnregisteringTheExecutorStopsItsSounds)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sound at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestUnregistered", MakeSound(/*bLooping*/ true)));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");

			// Held across the unregistration, as an action still using the sound may hold it: unregistering stops it all the
			// same, rather than leaving that to whoever drops it last.
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = Executor.Find("TestUnregistered");
			ASSERT_THAT(IsNotNull(Sound));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Sound->GetAudioComponentID())));

			Executor.Host.Stop();
			ASSERT_THAT(AreEqual(0, Executor.CountSounds("TestUnregistered")));
			ASSERT_THAT(IsFalse(Sound->IsPlaying()));
			ASSERT_THAT(AreEqual(0, CountSoundsPlayingOnDevice(Sound->GetAudioComponentID())));

			// Released with its name, it never plays again.
			Sound->Play(0.0f);
			ASSERT_THAT(IsFalse(Sound->IsPlaying()));
			ASSERT_THAT(AreEqual(0, CountSoundsPlayingOnDevice(Sound->GetAudioComponentID())));
		}

		TEST_METHOD(AReplacementFromTheOwnersSoundParametersOvertakesThePlay)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sounds at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestReentrant", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::Loop));
			AddAction(*Collection, "Replace", MakePlayAction("TestReentrant", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::Loop));

			FSoundExecutor Executor;
			ASubsonicActiveSoundTestOwner& Owner = Executor.Spawner.SpawnActor<ASubsonicActiveSoundTestOwner>();
			ASSERT_THAT(IsTrue(Executor.Start(*Collection, &Owner)));

			// While the play gathers its owner's actor sound parameters, the owner hands the name to a new sound, as an owner's
			// Blueprint can. The sound being started is the one under the name then, and a loop, which taking its name stops.
			TSharedPtr<FSubsonicActiveSoundInstance> Overtaken;
			Owner.OnGetActorSoundParams = [&Executor, &Overtaken]()
			{
				if (!Overtaken)
				{
					Overtaken = Executor.Find("TestReentrant");
					Executor.Execute("Replace");
				}
			};
			Executor.Execute("Play");
			Owner.OnGetActorSoundParams = nullptr;
			ASSERT_THAT(IsNotNull(Overtaken));

			// The overtaken play gave way, so no looping sound is left playing with no handle to reach it.
			ASSERT_THAT(IsFalse(Overtaken->IsPlaying()));
			ASSERT_THAT(AreEqual(0, CountSoundsPlayingOnDevice(Overtaken->GetAudioComponentID())));

			const TSharedPtr<FSubsonicActiveSoundInstance> Replacement = Executor.Find("TestReentrant");
			ASSERT_THAT(IsTrue(Replacement.IsValid() && Replacement != Overtaken));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Replacement->GetAudioComponentID())));

			// The overtaken play settles as a start the device rejected, which takes it out of the store.
			Executor.Tick();
			ASSERT_THAT(AreEqual(1, Executor.CountSounds("TestReentrant")));
		}

		TEST_METHOD(LoopLoopsAWaveThatEndsByItselfAndPlayingAgainStopsTheLoop)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sounds at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestLoop", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::Loop));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");

			// A wave that ends by itself loops on the device all the same (FActiveSound::LoopOverride).
			const TSharedPtr<FSubsonicActiveSoundInstance> First = Executor.Find("TestLoop");
			ASSERT_THAT(IsNotNull(First));
			ASSERT_THAT(IsTrue(First->IsLooping()));
			ASSERT_THAT(IsTrue(IsLoopingOnDevice(First->GetAudioComponentID())));

			// Playing again starts another loop, which takes the name, and stops the first, which would never end.
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> Second = Executor.Find("TestLoop");
			ASSERT_THAT(IsTrue(Second.IsValid() && Second != First));
			ASSERT_THAT(IsFalse(First->IsPlaying()));
			ASSERT_THAT(AreEqual(0, CountSoundsPlayingOnDevice(First->GetAudioComponentID())));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Second->GetAudioComponentID())));
		}

		TEST_METHOD(LimitPlaysNoMoreSoundsThanItsMaxCount)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestMaxCount", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Limit, /*MaxCount*/ 2));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));

			// Two one-shots play together, the first released to play out; a third would exceed the count, so it is ignored.
			Executor.Execute("Play");
			Executor.Execute("Play");
			ASSERT_THAT(AreEqual(2, Executor.CountSounds("TestMaxCount")));

			TestRunner->AddExpectedMessagePlain(TEXT("which is its Max Count"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Executor.Execute("Play");
			ASSERT_THAT(AreEqual(2, Executor.CountSounds("TestMaxCount")));

			// Once one of them has finished, the name has room for another, before the data store's tick settles the report,
			// as Play Source releases its finished sounds before it counts.
			const TSharedPtr<FSubsonicActiveSoundInstance> Addressable = Executor.Find("TestMaxCount");
			ASSERT_THAT(IsNotNull(Addressable));
			Executor.Report(*Addressable);
			Executor.Execute("Play");
			Executor.Tick();
			ASSERT_THAT(AreEqual(2, Executor.CountSounds("TestMaxCount")));
		}

		TEST_METHOD(PlaySoundStartsWithItsAttenuationAndConcurrency)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sound at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// The routing is Play Sound's own, its modifiers' values set before the sound starts, as only then do whether it is
			// spatialized and its concurrency take effect. A later modifier of a kind replaces an earlier one.
			USoundAttenuation* Attenuation = NewObject<USoundAttenuation>(GetTransientPackage());
			USoundConcurrency* Concurrency = NewObject<USoundConcurrency>(GetTransientPackage());
			FActionStruct PlayAction = MakePlayAction("TestRouted", MakeSound(/*bLooping*/ false));
			AddPlayAttenuation(PlayAction, NewObject<USoundAttenuation>(GetTransientPackage()));
			AddPlayAttenuation(PlayAction, Attenuation);
			AddPlayModifier(PlayAction, TEXT("ActiveSoundPlayModifier_Concurrency"), [Concurrency](const UScriptStruct& ModifierStruct, void* ModifierMemory)
			{
				if (TSet<TObjectPtr<USoundConcurrency>>* Value = FindMember<TSet<TObjectPtr<USoundConcurrency>>>(ModifierStruct, ModifierMemory, "Concurrency"))
				{
					Value->Add(Concurrency);
				}
			});
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MoveTemp(PlayAction));

			// An owner with a scene component in a world places the sound, so the attenuation spatializes it.
			FSoundExecutor Executor;
			AActor& Owner = Executor.Spawner.SpawnActor<AActor>();
			USceneComponent* Root = NewObject<USceneComponent>(&Owner);
			Owner.SetRootComponent(Root);
			Root->RegisterComponent();
			ASSERT_THAT(IsTrue(Executor.Start(*Collection, &Owner)));
			Executor.Execute("Play");

			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = Executor.Find("TestRouted");
			ASSERT_THAT(IsNotNull(Sound));
			ASSERT_THAT(IsTrue(Sound->IsSpatialized()));
			ASSERT_THAT(IsTrue(Sound->GetAttenuationSettings() == Attenuation));

			const TSharedRef<bool> bRouted = MakeShared<bool>(false);
			FAudioDeviceManager::Get()->GetMainAudioDeviceRaw()->SendCommandToActiveSounds(Sound->GetAudioComponentID(), [bRouted, Concurrency](FActiveSound& ActiveSound)
			{
				*bRouted = ActiveSound.bAllowSpatialization && ActiveSound.ConcurrencySet.Contains(Concurrency);
			});
			ASSERT_THAT(IsTrue(*bRouted));
		}

		TEST_METHOD(ALoopStartsOutOfRangeWhereAShortOneShotDoesNot)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sounds at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// A wave shorter than au.SoundDistanceOptimizationLength, which the device turns away out of range unless it
			// loops, as a looping sound may come into range (FActiveSound::LoopOverride).
			const IConsoleVariable* ShortSoundLength = IConsoleManager::Get().FindConsoleVariable(TEXT("au.SoundDistanceOptimizationLength"));
			if (!ShortSoundLength || ShortSoundLength->GetFloat() <= 0.0f)
			{
				TestRunner->AddWarning(TEXT("au.SoundDistanceOptimizationLength is off, so the device turns no short sound away; skipping."));
				return;
			}
			USoundWave* ShortSound = MakeSound(/*bLooping*/ false, /*Duration*/ 0.5f * ShortSoundLength->GetFloat());
			USoundAttenuation* Attenuation = NewObject<USoundAttenuation>(GetTransientPackage());
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			for (const TPair<FName, ESoundContainerPlaybackMode>& Play : { TPair<FName, ESoundContainerPlaybackMode>("OneShot", ESoundContainerPlaybackMode::OneShot), TPair<FName, ESoundContainerPlaybackMode>("Loop", ESoundContainerPlaybackMode::Loop) })
			{
				FActionStruct PlayAction = MakePlayAction(Play.Key, ShortSound, Play.Value);
				AddPlayAttenuation(PlayAction, Attenuation);
				AddAction(*Collection, Play.Key, MoveTemp(PlayAction));
			}

			// An owner far past the attenuation's reach from any listener.
			FSoundExecutor Executor;
			AActor& Owner = Executor.Spawner.SpawnActor<AActor>();
			USceneComponent* Root = NewObject<USceneComponent>(&Owner);
			Owner.SetRootComponent(Root);
			Root->RegisterComponent();
			Root->SetWorldLocation(FVector(1.0e7, 0.0, 0.0));
			ASSERT_THAT(IsTrue(Executor.Start(*Collection, &Owner)));
			Executor.Execute("OneShot");
			Executor.Execute("Loop");
			Executor.Tick();

			// The device turned the one-shot away, which settled as a start it rejected, and took the loop.
			const TSharedPtr<FSubsonicActiveSoundInstance> OneShot = Executor.Find("OneShot");
			ASSERT_THAT(IsTrue(!OneShot || !OneShot->IsPlaying()));
			const TSharedPtr<FSubsonicActiveSoundInstance> Loop = Executor.Find("Loop");
			ASSERT_THAT(IsTrue(Loop.IsValid() && Loop->IsPlaying() && Loop->IsSpatialized()));
			Loop->Stop();
		}

		TEST_METHOD(OneShotPlaysAWaveThatLoopsByItselfOnce)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sounds at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// One Shot plays a wave once whether or not it loops by itself (FActiveSound::LoopOverride), as Play Source's One
			// Shot does, so playing it again leaves the first to play out.
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestLoopingWave", MakeSound(/*bLooping*/ true)));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> First = Executor.Find("TestLoopingWave");
			ASSERT_THAT(IsNotNull(First));
			ASSERT_THAT(IsFalse(First->IsLooping()));
			ASSERT_THAT(IsFalse(IsLoopingOnDevice(First->GetAudioComponentID())));

			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> Second = Executor.Find("TestLoopingWave");
			ASSERT_THAT(IsTrue(Second.IsValid() && Second != First));
			ASSERT_THAT(IsTrue(First->IsPlaying()));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(First->GetAudioComponentID())));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Second->GetAudioComponentID())));
		}

		TEST_METHOD(AMetaSoundFollowsTheTriggerModeOnlyWhenItDeclaresTheOneShotInterface)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			UMetaSoundSource* OneShotMetaSound = MakeMetaSound(/*bIsOneShot*/ true);
			ASSERT_THAT(IsNotNull(OneShotMetaSound));
			ASSERT_THAT(IsTrue(OneShotMetaSound->IsOneShot()));
			UMetaSoundSource* EndlessMetaSound = MakeMetaSound(/*bIsOneShot*/ false);
			ASSERT_THAT(IsNotNull(EndlessMetaSound));
			ASSERT_THAT(IsFalse(EndlessMetaSound->IsOneShot()));

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "OneShot", MakeMetaSoundPlayAction("TestOneShotMetaSound", OneShotMetaSound, ESubsonicTriggerMode::Limit, /*MaxCount*/ 2));
			AddAction(*Collection, "Steal", MakeMetaSoundPlayAction("TestStolenMetaSound", OneShotMetaSound, ESubsonicTriggerMode::Steal, /*MaxCount*/ 1));
			AddAction(*Collection, "Endless", MakeMetaSoundPlayAction("TestEndlessMetaSound", EndlessMetaSound, ESubsonicTriggerMode::Limit, /*MaxCount*/ 1));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));

			// One that declares the OneShot interface follows Limit: earlier ones play out, up to its Max Count.
			Executor.Execute("OneShot");
			Executor.Execute("OneShot");
			ASSERT_THAT(AreEqual(2, Executor.CountSounds("TestOneShotMetaSound")));
			TestRunner->AddExpectedMessagePlain(TEXT("which is its Max Count"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Executor.Execute("OneShot");
			ASSERT_THAT(AreEqual(2, Executor.CountSounds("TestOneShotMetaSound")));

			// And Steal: it ends by itself, but at a Max Count of 1 the next play stops it.
			Executor.Execute("Steal");
			const TSharedPtr<FSubsonicActiveSoundInstance> Stolen = Executor.Find("TestStolenMetaSound");
			ASSERT_THAT(IsTrue(Stolen.IsValid() && !Stolen->IsLooping() && !Stolen->IsReplacedByNextPlay()));
			Executor.Execute("Steal");
			ASSERT_THAT(IsFalse(Stolen->IsPlaying()));

			// One that does not plays until stopped, so the next play stops it, whatever the trigger mode, and Limit's Max
			// Count does not hold that play back.
			Executor.Execute("Endless");
			const TSharedPtr<FSubsonicActiveSoundInstance> Endless = Executor.Find("TestEndlessMetaSound");
			ASSERT_THAT(IsTrue(Endless.IsValid() && Endless->IsReplacedByNextPlay()));
			Executor.Execute("Endless");
			ASSERT_THAT(IsFalse(Endless->IsPlaying()));
			const TSharedPtr<FSubsonicActiveSoundInstance> Replacement = Executor.Find("TestEndlessMetaSound");
			ASSERT_THAT(IsTrue(Replacement.IsValid() && Replacement != Endless && Replacement->IsPlaying()));
		}

		TEST_METHOD(TheMetaSoundKindPlaysItsMetaSoundSourceOnTheDevice)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so a sound it took is found under the id at once.
			FAudioThreadSuspendContext AudioThreadSuspend;
			UMetaSoundSource* MetaSound = MakeMetaSound(/*bIsOneShot*/ true);
			ASSERT_THAT(IsNotNull(MetaSound));

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "PlayMetaSound", MakeMetaSoundPlayAction("TestMetaSoundSource", MetaSound));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));

			// The kind has no container to pick from, so the play plays its MetaSound Source.
			Executor.Execute("PlayMetaSound");
			const TSharedPtr<FSubsonicActiveSoundInstance> Played = Executor.Find("TestMetaSoundSource");
			ASSERT_THAT(IsTrue(Played.IsValid() && Played->IsPlaying() && Played->GetSound() == MetaSound));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Played->GetAudioComponentID())));
		}

		TEST_METHOD(StealAtAMaxCountOfOneStopsTheLastSoundThoughItEndsByItself)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sounds at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestStealOne", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Steal, /*MaxCount*/ 1));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> First = Executor.Find("TestStealOne");
			ASSERT_THAT(IsNotNull(First));
			ASSERT_THAT(IsFalse(First->IsLooping()));

			// One sound at a time: the next play stops the one before, though it would end by itself.
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> Second = Executor.Find("TestStealOne");
			ASSERT_THAT(IsTrue(Second.IsValid() && Second != First));
			ASSERT_THAT(IsFalse(First->IsPlaying()));
			ASSERT_THAT(AreEqual(0, CountSoundsPlayingOnDevice(First->GetAudioComponentID())));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Second->GetAudioComponentID())));
		}

		TEST_METHOD(StealStopsTheOldestSoundsPastItsMaxCount)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sounds at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestSteal", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Steal, /*MaxCount*/ 2));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));

			// Two one-shots play together, the first released to play out.
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> First = Executor.Find("TestSteal");
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> Second = Executor.Find("TestSteal");
			ASSERT_THAT(IsTrue(First.IsValid() && Second.IsValid() && First != Second));
			ASSERT_THAT(AreEqual(2, Executor.CountPlayingSounds("TestSteal")));

			// A third play still plays, and stops the oldest to stay within the count.
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> Third = Executor.Find("TestSteal");
			ASSERT_THAT(IsTrue(Third.IsValid() && Third != Second));
			ASSERT_THAT(IsFalse(First->IsPlaying()));
			ASSERT_THAT(IsTrue(Second->IsPlaying()));
			ASSERT_THAT(IsTrue(Third->IsPlaying()));
			ASSERT_THAT(AreEqual(0, CountSoundsPlayingOnDevice(First->GetAudioComponentID())));
			ASSERT_THAT(AreEqual(2, Executor.CountPlayingSounds("TestSteal")));

			// A fourth stops the next oldest, not the one already stopped.
			Executor.Execute("Play");
			ASSERT_THAT(IsFalse(Second->IsPlaying()));
			ASSERT_THAT(IsTrue(Third->IsPlaying()));
			ASSERT_THAT(AreEqual(2, Executor.CountPlayingSounds("TestSteal")));
		}

		TEST_METHOD(ALimitBelowThePlayingCountStopsTheOldestSoundsBeforeItIgnoresThePlay)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sounds at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// Two actions play one-shots under one name under Limit: Fill at a Max Count of 3, and PlayOne at 1.
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Fill", MakePlayAction("TestReform", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Limit, /*MaxCount*/ 3));
			AddAction(*Collection, "PlayOne", MakePlayAction("TestReform", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Limit, /*MaxCount*/ 1));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));

			// Three plays fill the name.
			Executor.Execute("Fill");
			const TSharedPtr<FSubsonicActiveSoundInstance> First = Executor.Find("TestReform");
			Executor.Execute("Fill");
			const TSharedPtr<FSubsonicActiveSoundInstance> Second = Executor.Find("TestReform");
			Executor.Execute("Fill");
			const TSharedPtr<FSubsonicActiveSoundInstance> Third = Executor.Find("TestReform");
			ASSERT_THAT(IsTrue(First.IsValid() && Second.IsValid() && Third.IsValid()));
			ASSERT_THAT(AreEqual(3, Executor.CountPlayingSounds("TestReform")));

			// A play at a Max Count of 1 stops the two oldest, so no more sounds play than it allows, and then, at its Max Count,
			// plays nothing itself: the newest sound plays on and keeps the name.
			TestRunner->AddExpectedMessagePlain(TEXT("which is its Max Count"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Executor.Execute("PlayOne");
			ASSERT_THAT(IsFalse(First->IsPlaying()));
			ASSERT_THAT(IsFalse(Second->IsPlaying()));
			ASSERT_THAT(IsTrue(Third->IsPlaying()));
			ASSERT_THAT(AreEqual(1, Executor.CountPlayingSounds("TestReform")));
			ASSERT_THAT(IsTrue(Executor.Find("TestReform") == Third));
		}

		TEST_METHOD(AContainerWithNoWaveToPickStopsNoneOfTheNamesSoundsUnderLimit)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sounds at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// Two actions play under one name under Limit: Fill plays a one-shot at a Max Count of 3, and PlayNothing, whose
			// Single mode entry holds no wave, has a Max Count of 1.
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Fill", MakePlayAction("TestNoWave", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Limit, /*MaxCount*/ 3));
			AddAction(*Collection, "PlayNothing", MakePlayAction("TestNoWave", nullptr, ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Limit, /*MaxCount*/ 1));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));

			// Three plays fill the name.
			Executor.Execute("Fill");
			Executor.Execute("Fill");
			Executor.Execute("Fill");
			ASSERT_THAT(AreEqual(3, Executor.CountPlayingSounds("TestNoWave")));

			// If the container has no wave to pick, then the play starts nothing and stops nothing, since only a play that can
			// start brings the name within its Max Count: all three sounds play on.
			Executor.Execute("PlayNothing");
			ASSERT_THAT(AreEqual(3, Executor.CountPlayingSounds("TestNoWave")));
		}

		TEST_METHOD(LimitLetsAtLeastOneSoundPlay)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// A Max Count below one, as an action authored before its clamp may hold, lets one sound play.
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestOneAtATime", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Limit, /*MaxCount*/ 0));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");
			ASSERT_THAT(AreEqual(1, Executor.CountSounds("TestOneAtATime")));
			TestRunner->AddExpectedMessagePlain(TEXT("which is its Max Count"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Executor.Execute("Play");
			ASSERT_THAT(AreEqual(1, Executor.CountSounds("TestOneAtATime")));
		}

		TEST_METHOD(ModifySoundsHeaderShowsWhetherSetPausedPauses)
		{
			using namespace ActiveSoundActionsTestPrivate;

			// A Modify Sound action with one Set Paused modifier, built through reflection, as the types are private to
			// SubsonicEngine.
			FActionStruct Action = MakeAction(TEXT("SubsonicEventAction_ActiveSoundModify"), "TestPaused");
			const UScriptStruct* Struct = Action.GetScriptStruct();
			const UScriptStruct* ModifierStruct = FindEngineStruct(TEXT("SubsonicEventAction_ActiveSoundModifier_SetPaused"));
			const FArrayProperty* ModifiersProperty = Struct ? CastField<FArrayProperty>(Struct->FindPropertyByName("Modifiers")) : nullptr;
			ASSERT_THAT(IsNotNull(ModifierStruct));
			ASSERT_THAT(IsNotNull(ModifiersProperty));
			CA_ASSUME(ModifierStruct);
			CA_ASSUME(ModifiersProperty);
			FScriptArrayHelper Modifiers(ModifiersProperty, ModifiersProperty->ContainerPtrToValuePtr<void>(Action.GetMutableMemory()));
			FInstancedStruct& Modifier = *reinterpret_cast<FInstancedStruct*>(Modifiers.GetRawPtr(Modifiers.AddValue()));
			Modifier.InitializeAs(ModifierStruct);
			bool* bPaused = FindMember<bool>(*ModifierStruct, Modifier.GetMutableMemory(), "bPaused");
			ASSERT_THAT(IsNotNull(bPaused));
			CA_ASSUME(bPaused);

			// The row header reads the modifier's name with the value it sets, in English, which the expected text is in,
			// whatever the editor's culture.
			FInternationalization& I18N = FInternationalization::Get();
			FInternationalization::FCultureStateSnapshot OriginalCultureState;
			I18N.BackupCultureState(OriginalCultureState);
			I18N.SetCurrentCulture(TEXT("en"));
			ON_SCOPE_EXIT
			{
				I18N.RestoreCultureState(OriginalCultureState);
			};
			const FString ModifierName = ModifierStruct->GetDisplayNameText().ToString();
			*bPaused = true;
			ASSERT_THAT(AreEqual(FString::Printf(TEXT("%s (true)"), *ModifierName), Action.Get().GetDisplayInfo().ToString()));
			*bPaused = false;
			ASSERT_THAT(AreEqual(FString::Printf(TEXT("%s (false)"), *ModifierName), Action.Get().GetDisplayInfo().ToString()));
		}

		TEST_METHOD(StopSoundReleasesTheSoundOverItsReleaseTime)
		{
			using namespace ActiveSoundActionsTestPrivate;

			if (!HasMainAudioDevice())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// Runs the commands the device sends to the audio thread inline, so the device answers for the sound at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			AddAction(*Collection, "Play", MakePlayAction("TestStopped", MakeSound(/*bLooping*/ false)));
			AddAction(*Collection, "Release", MakeStopAction("TestStopped", /*ReleaseTime*/ 0.5f));
			AddAction(*Collection, "Stop", MakeStopAction("TestStopped"));

			FSoundExecutor Executor;
			ASSERT_THAT(IsTrue(Executor.Start(*Collection)));
			Executor.Execute("Play");
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = Executor.Find("TestStopped");
			ASSERT_THAT(IsNotNull(Sound));

			// A release fades the sound to silence, at which the device ends it, so it plays on for now.
			Executor.Execute("Release");
			ASSERT_THAT(IsTrue(IsFadingOutOnDevice(Sound->GetAudioComponentID())));
			ASSERT_THAT(AreEqual(1, CountSoundsPlayingOnDevice(Sound->GetAudioComponentID())));

			// Without one, the sound stops at once.
			Executor.Execute("Stop");
			ASSERT_THAT(IsFalse(Sound->IsPlaying()));
			ASSERT_THAT(AreEqual(0, CountSoundsPlayingOnDevice(Sound->GetAudioComponentID())));
		}

		// Inspector visibility is an editor-only hook.
#if WITH_EDITOR
		TEST_METHOD(PlaySoundShowsTheModesItsSoundFollows)
		{
			using namespace ActiveSoundActionsTestPrivate;

			UMetaSoundSource* OneShotMetaSound = MakeMetaSound(/*bIsOneShot*/ true);
			ASSERT_THAT(IsNotNull(OneShotMetaSound));

			const FName TriggerModeName = "TriggerMode";
			const FName MaxCountName = "MaxCount";

			// The playback mode is the container's, so the action holds none of its own.
			const FActionStruct PlayWave = MakePlayAction("TestVisible", MakeSound(/*bLooping*/ true));
			ASSERT_THAT(IsNull(PlayWave.GetScriptStruct()->FindPropertyByName("PlaybackMode")));

			// A wave shows both modes, Max Count under either trigger mode, and neither while its container loops, as the next
			// play stops a loop.
			ASSERT_THAT(IsTrue(PlayWave.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsTrue(PlayWave.Get().IsPropertyVisible(MaxCountName)));
			ASSERT_THAT(IsTrue(MakePlayAction("TestVisible", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::OneShot, ESubsonicTriggerMode::Steal).Get().IsPropertyVisible(MaxCountName)));
			const FActionStruct LoopWave = MakePlayAction("TestVisible", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::Loop);
			ASSERT_THAT(IsFalse(LoopWave.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsFalse(LoopWave.Get().IsPropertyVisible(MaxCountName)));

			// A binding on the sounds can give a play a sound that plays once, so both modes show whatever its default plays.
			FActionStruct BoundLoopWave = MakePlayAction("TestVisible", MakeSound(/*bLooping*/ false), ESoundContainerPlaybackMode::Loop);
			BoundLoopWave.GetMutable().AddPropertyBinding("Sounds", "Context.Sound.Container");
			ASSERT_THAT(IsTrue(BoundLoopWave.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsTrue(BoundLoopWave.Get().IsPropertyVisible(MaxCountName)));

			// A MetaSound plays as its graph does, with no container and so no playback mode: one that declares the OneShot
			// interface shows the trigger mode, and one that plays until stopped shows neither.
			const FActionStruct PlayOneShotMetaSound = MakeMetaSoundPlayAction("TestVisible", OneShotMetaSound);
			ASSERT_THAT(IsNull(FindPlaySounds(PlayOneShotMetaSound.GetScriptStruct(), const_cast<uint8*>(PlayOneShotMetaSound.GetMemory()))));
			ASSERT_THAT(IsTrue(PlayOneShotMetaSound.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsTrue(PlayOneShotMetaSound.Get().IsPropertyVisible(MaxCountName)));
			UMetaSoundSource* EndlessMetaSound = MakeMetaSound(/*bIsOneShot*/ false);
			ASSERT_THAT(IsNotNull(EndlessMetaSound));
			const FActionStruct PlayEndlessMetaSound = MakeMetaSoundPlayAction("TestVisible", EndlessMetaSound);
			ASSERT_THAT(IsFalse(PlayEndlessMetaSound.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsFalse(PlayEndlessMetaSound.Get().IsPropertyVisible(MaxCountName)));

			// One with no MetaSound set warns that it plays nothing.
			const FActionStruct PlayNoMetaSound = MakeMetaSoundPlayAction("TestVisible", nullptr);
			TArray<Core::Validation::FSubsonicDataValidationContext> Findings;
			PlayNoMetaSound.Get().IsDataValid(Core::FSubsonicEventCollectionDefinition(), Core::FSubsonicEvent(), 0, Findings);
			ASSERT_THAT(AreEqual(1, Findings.Num()));
			ASSERT_THAT(AreEqual(FString(TEXT("ActiveSoundPlay_NoMetaSound")), FTextInspector::GetKey(Findings[0].Message).Get(FString())));
			Findings.Reset();
			PlayEndlessMetaSound.Get().IsDataValid(Core::FSubsonicEventCollectionDefinition(), Core::FSubsonicEvent(), 0, Findings);
			ASSERT_THAT(AreEqual(0, Findings.Num()));
		}

		TEST_METHOD(PlaySoundWarnsOfAMetaSoundPathThatLoadsNoMetaSoundSource)
		{
			using namespace ActiveSoundActionsTestPrivate;

			// A path that loads no MetaSound Source, here a SoundWave's, as a path to another class or a deleted asset does,
			// plays nothing, so validation warns, as Single mode's does for a wave that doesn't load. The soft reference is
			// written directly, past the class an edit checks.
			FActionStruct Play = MakeMetaSoundPlayAction("TestOtherClass", nullptr);
			FInstancedStruct* Kind = FindPlaySoundKind(Play.GetScriptStruct(), Play.GetMutableMemory());
			const UScriptStruct* KindStruct = Kind ? Kind->GetScriptStruct() : nullptr;
			const FSoftObjectProperty* MetaSoundProperty = KindStruct ? CastField<FSoftObjectProperty>(KindStruct->FindPropertyByName("MetaSound")) : nullptr;
			ASSERT_THAT(IsNotNull(MetaSoundProperty));
			CA_ASSUME(Kind && MetaSoundProperty);
			MetaSoundProperty->SetPropertyValue(MetaSoundProperty->ContainerPtrToValuePtr<void>(Kind->GetMutableMemory()), FSoftObjectPtr(NewObject<USoundWave>(GetTransientPackage())));

			TArray<Core::Validation::FSubsonicDataValidationContext> Findings;
			Play.Get().IsDataValid(Core::FSubsonicEventCollectionDefinition(), Core::FSubsonicEvent(), 0, Findings);
			ASSERT_THAT(AreEqual(1, Findings.Num()));

			// A formatted message carries the key of its pattern, the last format data.
			TArray<FHistoricTextFormatData> FormatData;
			FTextInspector::GetHistoricFormatData(Findings[0].Message, FormatData);
			ASSERT_THAT(IsFalse(FormatData.IsEmpty()));
			ASSERT_THAT(AreEqual(FString(TEXT("ActiveSoundPlay_MetaSoundNotLoaded")), FTextInspector::GetKey(FormatData.Last().SourceFmt.GetSourceText()).Get(FString())));

			// A binding on the MetaSound can supply one validation cannot see, so it warns of nothing.
			Play.GetMutable().AddPropertyBinding("MetaSoundParameter", "Context.Sound.MetaSound");
			Findings.Reset();
			Play.Get().IsDataValid(Core::FSubsonicEventCollectionDefinition(), Core::FSubsonicEvent(), 0, Findings);
			ASSERT_THAT(AreEqual(0, Findings.Num()));
		}
#endif // WITH_EDITOR
	};
} // namespace UE::Subsonic::Test
