// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicSoundContainerPreview.h"

#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Math/UnrealMathUtility.h"
#include "StandardDataStores/SubsonicActiveSoundDataStore.h"
#include "StandardDataStores/SubsonicActiveSoundInstance.h"
#include "StructUtils/InstancedStruct.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicEditorSubsystem.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicExecutor.h"
#include "SubsonicHandles.h"
#include "SubsonicParameterStore.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"


namespace UE::Subsonic::Editor
{
	namespace SoundContainerPreviewPrivate
	{
		const FName PlayEventName = "Play";
		const FName StopEventName = "Stop";

		// The name the preview's sound plays under, by which the Stop event's Stop Sound finds it.
		const FName SoundName = "Preview";

		// The member through which both actions name their sound.
		const FName HandleMemberName = "Handle";

		// Play Sound and Stop Sound are private to SubsonicEngine, so the preview finds them by name and reaches their members
		// by path, as the engine's own tests do.
		const UScriptStruct* FindPlaySoundType()
		{
			return FindObject<UScriptStruct>(nullptr, TEXT("/Script/SubsonicEngine.SubsonicEventAction_ActiveSoundPlay"));
		}

		const UScriptStruct* FindStopSoundType()
		{
			return FindObject<UScriptStruct>(nullptr, TEXT("/Script/SubsonicEngine.SubsonicEventAction_ActiveSoundStop"));
		}

		Core::BindingUtils::FResolvedActionProperty ResolveMember(Core::FSubsonicEventActionDefinition& ActionDefinition, const FName Path)
		{
			Core::FSubsonicEventActionBase* Action = ActionDefinition.GetMutableActionBase();
			return Action
				? Core::BindingUtils::ResolvePropertyByPath(Action, ActionDefinition.GetAction().GetScriptStruct(), Path)
				: Core::BindingUtils::FResolvedActionProperty();
		}

		// The one action of the collection's event EventName.
		Core::FSubsonicEventActionDefinition* FindEventAction(USubsonicEventCollection& Collection, const FName EventName)
		{
			const Core::FActionHandle ActionHandle{ .Event = { .Collection = Collection.GetHandle(), .EventName = EventName }, .Index = 0 };
			return Collection.GetMutableDefinition().FindMutableAction(ActionHandle);
		}

		// The container Play Sound plays, at its consumer's path, with the consumer that names the path.
		TPair<FSoundContainer*, const FSoundContainerConsumer*> FindPlayedSounds(USubsonicEventCollection& Collection)
		{
			Core::FSubsonicEventActionDefinition* PlayAction = FindEventAction(Collection, PlayEventName);
			const UScriptStruct* PlayType = PlayAction ? PlayAction->GetAction().GetScriptStruct() : nullptr;
			const FSoundContainerConsumer* Consumer = PlayType ? SoundContainer::FindConsumer(*PlayType) : nullptr;
			if (!Consumer || !Consumer->Rules)
			{
				return {};
			}

			const Core::BindingUtils::FResolvedActionProperty Resolved = ResolveMember(*PlayAction, Consumer->ContainerPath);
			const FStructProperty* ContainerProperty = CastField<FStructProperty>(Resolved.Property);
			FSoundContainer* Sounds = ContainerProperty && ContainerProperty->Struct == FSoundContainer::StaticStruct() ? static_cast<FSoundContainer*>(const_cast<void*>(Resolved.ValueAddress)) : nullptr;
			return { Sounds, Consumer };
		}

		// Adds the public event EventName to Collection, holding one action of ActionType that names the preview's sound.
		bool AddEvent(USubsonicEventCollection& Collection, const FName EventName, const UScriptStruct& ActionType)
		{
			Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetMutableDefinition();
			Core::FSubsonicEvent* Event = Definition.AddEvent(EventName);
			if (!Event)
			{
				return false;
			}
			Event->SetAccess(ESubsonicMemberAccess::Public);

			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction(Core::FEventHandle{ .Collection = Collection.GetHandle(), .EventName = EventName });
			if (!ActionDefinition)
			{
				return false;
			}

			// Through reflection, as the actions' virtuals are not exported.
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			Action.InitializeAsScriptStruct(&ActionType);
			Action.GetMutable().SetAudioHandleName(HandleMemberName, SoundName);
			ActionDefinition->SetAction(MoveTemp(Action));
			return true;
		}

		USubsonicEventCollection* MakeCollection()
		{
			const UScriptStruct* PlayType = FindPlaySoundType();
			const UScriptStruct* StopType = FindStopSoundType();
			if (!ensureMsgf(PlayType && StopType, TEXT("Play Sound or Stop Sound is missing, so no sound container preview can play")))
			{
				return nullptr;
			}

			UPackage* Package = GetTransientPackage();
			USubsonicEventCollection* NewCollection = NewObject<USubsonicEventCollection>(Package, MakeUniqueObjectName(Package, USubsonicEventCollection::StaticClass(), "SoundContainerPreview"), RF_Transient);
			if (!AddEvent(*NewCollection, PlayEventName, *PlayType) || !AddEvent(*NewCollection, StopEventName, *StopType))
			{
				return nullptr;
			}

			// Declares the sound the actions name.
			NewCollection->GetMutableDefinition().SyncAudioHandles();
			return NewCollection;
		}

		// The entry at EntryIndex of Sounds alone, with the rest of the container as it is.
		FSoundContainer MakeEntrySounds(const FSoundContainer& Sounds, const int32 EntryIndex)
		{
			FSoundContainer EntrySounds = Sounds;
			EntrySounds.SoundData = { Sounds.SoundData[EntryIndex] };
			return EntrySounds;
		}
	} // namespace SoundContainerPreviewPrivate

	FSoundContainerPreview::~FSoundContainerPreview()
	{
		// Unregistering stops what the executor plays.
		if (IsValid(Executor))
		{
			Executor->Unregister();
		}
	}

	int32 FSoundContainerPreview::Play(const FSoundContainer& Sounds, const int32 EntryIndex)
	{
		using namespace SoundContainerPreviewPrivate;

		if (!Sounds.SoundData.IsValidIndex(EntryIndex) || Sounds.SoundData[EntryIndex].SoundWave.IsNull() || !PrepareExecutor())
		{
			return INDEX_NONE;
		}

		// The stop also cuts short an earlier preview that still fades out after Stop, since that sound plays under the same
		// name, and the check after the play would otherwise take it for one this play started.
		ExecuteStop(0.0f);
		PlayingId = INDEX_NONE;

		if (!WritePlayedSounds(MakeEntrySounds(Sounds, EntryIndex)) || !Executor->GetExecutor().ExecuteEvent(PlayEventName, FSubsonicParameterStore()))
		{
			return INDEX_NONE;
		}

		// The event runs whatever Play Sound makes of the entry, which can start nothing, as for a wave that fails to load or a
		// sound a selector does not play.
		PlayingId = ++LastId;
		PlayingEntryIndex = EntryIndex;
		if (!IsPlaying(PlayingId))
		{
			PlayingId = INDEX_NONE;
		}
		return PlayingId;
	}

	void FSoundContainerPreview::Stop()
	{
		if (IsPlaying(PlayingId))
		{
			ExecuteStop(ReleaseTime);
		}

		// The fade out plays on, but the preview has ended.
		PlayingId = INDEX_NONE;
	}

	bool FSoundContainerPreview::IsPlaying(const int32 PreviewId) const
	{
		using namespace SoundContainerPreviewPrivate;

		if (PreviewId == INDEX_NONE || PreviewId != PlayingId || !IsValid(Executor) || !Executor->IsValid())
		{
			return false;
		}

		const Core::FExecutorScopeKey ScopeKey(Executor->GetExecutor());
		FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
		const FAudioDevice* AudioDevice = DeviceManager ? DeviceManager->GetAudioDeviceRaw(ScopeKey.DeviceId) : nullptr;
		USubsonicActiveSoundDataStore* DataStore = AudioDevice ? AudioDevice->GetSubsystem<USubsonicActiveSoundDataStore>() : nullptr;
		const TSharedPtr<FSubsonicActiveSoundInstance> Sound = DataStore ? DataStore->FindActiveSound(ScopeKey, SoundName) : nullptr;
		return Sound.IsValid() && Sound->IsPlaying();
	}

	void FSoundContainerPreview::Update(const int32 PreviewId, const FSoundContainer& Sounds)
	{
		using namespace SoundContainerPreviewPrivate;

		if (!IsPlaying(PreviewId) || !Sounds.SoundData.IsValidIndex(PlayingEntryIndex))
		{
			return;
		}

		// Compared before conforming, as the last write kept it, so an unchanged entry costs no conform and sends nothing.
		FSoundContainer EntrySounds = MakeEntrySounds(Sounds, PlayingEntryIndex);
		if (FSoundContainer::StaticStruct()->CompareScriptStruct(&EntrySounds, &PlayedSounds, PPF_None) || !WritePlayedSounds(MoveTemp(EntrySounds)))
		{
			return;
		}

		const Core::FSubsonicEventActionDefinition* PlayAction = FindEventAction(*Collection, PlayEventName);
		const Core::FSubsonicEventActionBase* Action = PlayAction ? PlayAction->GetAction().GetPtr() : nullptr;
		const FSoundContainerConsumer* Consumer = Action ? SoundContainer::FindConsumer(*PlayAction->GetAction().GetScriptStruct()) : nullptr;
		if (Consumer && Consumer->PushAuditionValues)
		{
			Consumer->PushAuditionValues(Executor->GetExecutor(), *Action);
		}
	}

	const USubsonicEventCollection* FSoundContainerPreview::GetCollection() const
	{
		return Collection;
	}

	void FSoundContainerPreview::AddReferencedObjects(FReferenceCollector& Collector)
	{
		Collector.AddReferencedObject(Collection);
		Collector.AddReferencedObject(Executor);
	}

	FString FSoundContainerPreview::GetReferencerName() const
	{
		return TEXT("UE::Subsonic::Editor::FSoundContainerPreview");
	}

	bool FSoundContainerPreview::PrepareExecutor()
	{
		using namespace SoundContainerPreviewPrivate;

		const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
		const ::Audio::FDeviceId DeviceId = GEditor ? GEditor->GetMainAudioDeviceID() : INDEX_NONE;
		if (!DeviceManager || !DeviceManager->IsValidAudioDevice(DeviceId))
		{
			return false;
		}

		if (IsValid(Executor) && Executor->IsValid() && Executor->GetExecutor().GetDeviceId() == DeviceId)
		{
			return true;
		}

		if (IsValid(Executor))
		{
			Executor->Unregister();
		}
		Executor = nullptr;
		PlayingId = INDEX_NONE;

		if (!Collection)
		{
			Collection = MakeCollection();
		}

		// A preview world plays nothing until audio playback is allowed. It needs no lights or physics.
		if (!PreviewScene.IsValid())
		{
			PreviewScene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues()
				.AllowAudioPlayback(true)
				.SetCreateDefaultLighting(false)
				.SetCreatePhysicsScene(false)
				.SetTransactional(false));
		}

		// Parented to the preview world, which gives the sound a world but no position, so it plays unattenuated.
		UWorld* PreviewWorld = PreviewScene->GetWorld();
		Executor = Collection && PreviewWorld ? USubsonicEventCollectionExecutor::Create(*PreviewWorld, "SoundContainerPreview", *Collection, DeviceId) : nullptr;
		return IsValid(Executor) && Executor->IsValid();
	}

	bool FSoundContainerPreview::WritePlayedSounds(FSoundContainer EntrySounds)
	{
		using namespace SoundContainerPreviewPrivate;

		const TPair<FSoundContainer*, const FSoundContainerConsumer*> Played = Collection ? FindPlayedSounds(*Collection) : TPair<FSoundContainer*, const FSoundContainerConsumer*>();
		if (!Played.Key)
		{
			return false;
		}

		PlayedSounds = MoveTemp(EntrySounds);
		*Played.Key = PlayedSounds;
		Played.Key->Conform(*Played.Value->Rules);

		const FSoundContainerEntryPlaybackData* Entry = Played.Key->GetEntryData<FSoundContainerEntryPlaybackData>(0);
		ReleaseTime = Entry ? FMath::Max(0.0f, Entry->ReleaseTime) : 0.0f;
		return true;
	}

	void FSoundContainerPreview::ExecuteStop(const float FadeOutTime)
	{
		using namespace SoundContainerPreviewPrivate;

		Core::FSubsonicEventActionDefinition* StopAction = Collection ? FindEventAction(*Collection, StopEventName) : nullptr;
		if (!StopAction || !IsValid(Executor))
		{
			return;
		}

		static const FName OverrideReleaseTimeName = "bOverrideReleaseTime";
		static const FName ReleaseTimeName = "ReleaseTime";
		const Core::BindingUtils::FResolvedActionProperty OverrideReleaseTime = ResolveMember(*StopAction, OverrideReleaseTimeName);
		const Core::BindingUtils::FResolvedActionProperty Release = ResolveMember(*StopAction, ReleaseTimeName);
		const FBoolProperty* OverrideReleaseTimeProperty = CastField<FBoolProperty>(OverrideReleaseTime.Property);
		const FFloatProperty* ReleaseProperty = CastField<FFloatProperty>(Release.Property);
		if (OverrideReleaseTimeProperty && ReleaseProperty)
		{
			OverrideReleaseTimeProperty->SetPropertyValue(const_cast<void*>(OverrideReleaseTime.ValueAddress), true);
			ReleaseProperty->SetPropertyValue(const_cast<void*>(Release.ValueAddress), FadeOutTime);
		}

		Executor->GetExecutor().ExecuteEvent(StopEventName, FSubsonicParameterStore());
	}

	namespace SoundContainerPreviewPrivate
	{
		// The owner of the sound container preview a lane's Play button plays; null once the editor shuts down.
		USubsonicEditorSubsystem* FindEditorSubsystem()
		{
			return GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
		}
	} // namespace SoundContainerPreviewPrivate

	int32 FSubsystemSoundContainerPreview::Play(const FSoundContainer& Sounds, const int32 EntryIndex)
	{
		USubsonicEditorSubsystem* Subsystem = SoundContainerPreviewPrivate::FindEditorSubsystem();
		return Subsystem ? Subsystem->PlaySoundContainerPreview(Sounds, EntryIndex) : INDEX_NONE;
	}

	bool FSubsystemSoundContainerPreview::IsPlaying(const int32 PreviewId) const
	{
		const USubsonicEditorSubsystem* Subsystem = SoundContainerPreviewPrivate::FindEditorSubsystem();
		return Subsystem && Subsystem->IsSoundContainerPreviewPlaying(PreviewId);
	}

	void FSubsystemSoundContainerPreview::Update(const int32 PreviewId, const FSoundContainer& Sounds)
	{
		if (USubsonicEditorSubsystem* Subsystem = SoundContainerPreviewPrivate::FindEditorSubsystem())
		{
			Subsystem->UpdateSoundContainerPreview(PreviewId, Sounds);
		}
	}

	void FSubsystemSoundContainerPreview::Stop()
	{
		if (USubsonicEditorSubsystem* Subsystem = SoundContainerPreviewPrivate::FindEditorSubsystem())
		{
			Subsystem->StopSoundContainerPreview();
		}
	}
} // namespace UE::Subsonic::Editor
