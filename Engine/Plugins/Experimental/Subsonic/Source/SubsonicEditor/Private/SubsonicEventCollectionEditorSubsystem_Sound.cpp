// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicEventCollectionEditorSubsystem.h"

#include "AssetRegistry/AssetData.h"
#include "AudioEditorScriptingUtils.h"
#include "MetasoundSource.h"
#include "Misc/Optional.h"
#include "Sound/SoundWave.h"
#include "SoundControlBusMix.h"
#include "StandardActions/SubsonicAction_ControlBusMix.h"
#include "SubsonicControlBusMixActionEventViewCustomization.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionEditorSubsystemPrivate.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicSoundContainer.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "SubsonicEventCollectionEditorSubsystem"

namespace UE::Subsonic::EventCollectionEditorSubsystemPrivate
{
	void DescribeInstancedMix(const Core::FSubsonicEventActionDefinition& ActionDefinition, FSubsonicActionDescription& OutDescription)
	{
		const FSubsonicEventAction_ControlBusMixActivate* Activate = ActionDefinition.GetAction().GetPtr<FSubsonicEventAction_ControlBusMixActivate>();
		if (!Activate || !Activate->IsInstanced())
		{
			return;
		}

		const USoundControlBusMix* Mix = Activate->GetMix();
		if (!Mix)
		{
			return;
		}

		for (TFieldIterator<FProperty> It(Mix->GetClass()); It; ++It)
		{
			const FProperty* Property = *It;
			if (IsEditableProperty(*Property))
			{
				FString Value;
				Property->ExportText_InContainer(0, Value, Mix, Mix, nullptr, PPF_None);
				OutDescription.InstancedMixProperties.Add(Property->GetFName(), MoveTemp(Value));
			}
		}
	}
} // namespace UE::Subsonic::EventCollectionEditorSubsystemPrivate

namespace UE::Subsonic::EventCollectionEditorSubsystemSoundPrivate
{
	using namespace EventCollectionEditorSubsystemPrivate;
	using Editor::PlayActionCardModel::FCardAction;
	using Editor::PlayActionCardModel::FCardMetaSound;

	// The action at ActionIndex of a local event, raising when the index is out of range or the action failed to load.
	const TInstancedStruct<Core::FSubsonicEventActionBase>* FindLocalAction(const TCHAR* FunctionName, USubsonicEventCollection& Collection, FName EventName, int32 ActionIndex)
	{
		const Core::FSubsonicEvent* Event = FindLocalEvent(FunctionName, Collection, EventName);
		if (!Event || !ValidateActionIndex(FunctionName, *Event, EventName, ActionIndex))
		{
			return nullptr;
		}

		if (!ValidateActionLoaded(FunctionName, *Event, EventName, ActionIndex))
		{
			return nullptr;
		}
		return &Event->GetActionCollection()[ActionIndex].GetAction();
	}

	// What the action at ActionIndex of a local event plays: its card while it plays a sound container, or its MetaSound kind
	// (see FSoundContainerConsumer::MetaSoundPath), one of the two for a Play Source or a Play Sound.
	struct FLocalSoundAction
	{
		const UScriptStruct* ActionStruct = nullptr;
		TOptional<FCardAction> Card;
		TOptional<FCardMetaSound> MetaSound;

		explicit operator bool() const
		{
			return Card.IsSet() || MetaSound.IsSet();
		}
	};

	// What the action at ActionIndex of a local event plays, raising unless it plays a sound container or a MetaSound, as
	// Play Source and Play Sound do.
	FLocalSoundAction FindLocalSoundAction(const TCHAR* FunctionName, USubsonicEventCollection& Collection, FName EventName, int32 ActionIndex)
	{
		FLocalSoundAction Found;
		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = FindLocalAction(FunctionName, Collection, EventName, ActionIndex);
		if (!Action)
		{
			return Found;
		}

		Found.ActionStruct = Action->GetScriptStruct();
		Found.Card = Editor::PlayActionCardModel::FindCardAction(Action->Get(), *Found.ActionStruct);
		if (!Found.Card)
		{
			Found.MetaSound = Editor::PlayActionCardModel::FindCardMetaSound(Action->Get(), *Found.ActionStruct);
		}

		if (!Found)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("action %d of event '%s' is a %s, which plays no sounds of its own; use a Play Source or a Play Sound"),
				ActionIndex, *EventName.ToString(), *Found.ActionStruct->GetDisplayNameText().ToString()));
		}
		return Found;
	}

	// Raises when a binding drives the MetaSound of an action in the MetaSound kind, which then takes no edit of what it
	// plays.
	bool ValidateMetaSoundUnbound(const TCHAR* FunctionName, const FCardMetaSound& MetaSound)
	{
		const FName BoundParameter = Editor::PlayActionCardModel::FindMetaSoundParameter(MetaSound);
		if (BoundParameter.IsNone())
		{
			return true;
		}

		RaiseError(FunctionName, FString::Printf(TEXT("the MetaSound is bound to parameter '%s' (at '%s'), which supplies what the action plays; remove the binding in the Event Collection Editor first"),
			*BoundParameter.ToString(), *MetaSound.Consumer->MetaSoundPath.ToString()));
		return false;
	}

	// Raises when a binding supplies the whole container, which then takes no edit of its sounds.
	bool ValidateContainerUnbound(const TCHAR* FunctionName, const FCardAction& Action)
	{
		if (!Editor::PlayActionCardModel::IsContainerBound(Action))
		{
			return true;
		}

		const FName ContainerPath = Action.Consumer.ContainerPath;
		const Core::FSubsonicEventActionBase* ActionBase = Action.Action;
		const FName BoundParameter = ActionBase ? ActionBase->GetBoundParameterForProperty(ContainerPath) : NAME_None;
		RaiseError(FunctionName, FString::Printf(TEXT("the sounds are bound to parameter '%s' (at '%s'), which supplies all of them; change the parameter's value instead"),
			*BoundParameter.ToString(), *ContainerPath.ToString()));
		return false;
	}

	// Raises when a binding drives the Single mode sound, the first entry's wave: a selector would hide it, and no sound may
	// be set over it. Reason says which.
	bool ValidateSoundUnbound(const TCHAR* FunctionName, const FCardAction& Action, const TCHAR* Reason)
	{
		FName BoundPath;
		const FName BoundParameter = Editor::PlayActionCardModel::FindBoundParameter(Action, Editor::CardModel::GetSoundPropertyPath(Action), &BoundPath);
		if (BoundParameter.IsNone())
		{
			return true;
		}

		RaiseError(FunctionName, FString::Printf(TEXT("the sound is bound to parameter '%s' (at '%s'), %s; remove the binding in the Event Collection Editor first"),
			*BoundParameter.ToString(), *BoundPath.ToString(), Reason));
		return false;
	}

	FString JoinSoundModeNames(TConstArrayView<UScriptStruct*> Modes)
	{
		TArray<FString> Names;
		for (const UScriptStruct* Mode : Modes)
		{
			Names.Add(Mode->GetName());
		}
		return FString::Join(Names, TEXT(", "));
	}

	// Runs Edit on the action ActionHandle names, then FinishActionEdit, in one undoable edit.
	void TransactSoundEdit(USubsonicEventCollection& Collection, const Core::FActionHandle& ActionHandle, const FText& Description, TFunctionRef<void(Core::FSubsonicEventActionBase&, const UScriptStruct&)> Edit)
	{
		TransactCollection(Collection, Description, [&Collection, &ActionHandle, Edit](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
			Core::FSubsonicEventActionBase* Action = ActionDefinition ? ActionDefinition->GetMutableActionBase() : nullptr;
			const UScriptStruct* ActionStruct = ActionDefinition ? ActionDefinition->GetAction().GetScriptStruct() : nullptr;
			if (Action && ActionStruct)
			{
				Edit(*Action, *ActionStruct);
				FinishActionEdit(Collection, Definition, ActionHandle);
			}
		});
	}

	// The instanced mix of the Activate Mix at ActionIndex of a local event, raising when the action is another, uses an asset
	// or has no mix yet.
	USoundControlBusMix* FindInstancedMix(const TCHAR* FunctionName, USubsonicEventCollection& Collection, FName EventName, int32 ActionIndex)
	{
		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = FindLocalAction(FunctionName, Collection, EventName, ActionIndex);
		if (!Action)
		{
			return nullptr;
		}

		const FSubsonicEventAction_ControlBusMixActivate* Activate = Action->GetPtr<FSubsonicEventAction_ControlBusMixActivate>();
		if (!Activate)
		{
			const UScriptStruct* ActionStruct = Action->GetScriptStruct();
			RaiseError(FunctionName, FString::Printf(TEXT("action %d of event '%s' is a %s, not an Activate Mix"),
				ActionIndex, *EventName.ToString(), *ActionStruct->GetDisplayNameText().ToString()));
			return nullptr;
		}

		if (!Activate->IsInstanced())
		{
			RaiseError(FunctionName, FString::Printf(TEXT("action %d of event '%s' uses a mix asset ('%s'), not an instanced mix; edit the asset, or call SetMixInstanced first"),
				ActionIndex, *EventName.ToString(), *ToDisplayPath(Activate->GetMix())));
			return nullptr;
		}

		USoundControlBusMix* Mix = Activate->GetMix();
		if (!Mix)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("action %d of event '%s' has no instanced mix yet; pass GetAction's copy of it to SetAction, which gives it one"),
				ActionIndex, *EventName.ToString()));
			return nullptr;
		}
		return Mix;
	}
} // namespace UE::Subsonic::EventCollectionEditorSubsystemSoundPrivate

namespace UE::Subsonic
{
	TArray<UScriptStruct*> USubsonicEventCollectionEditorSubsystem::GetContainerSoundModes()
	{
		// Selector rules only; SetContainerSound sets Single mode.
		TArray<UScriptStruct*> Modes;
		for (const UScriptStruct* RuleType : Editor::CardModel::GetSelectorRuleTypes())
		{
			Modes.Add(const_cast<UScriptStruct*>(RuleType));
		}
		return Modes;
	}

	void USubsonicEventCollectionEditorSubsystem::SetContainerSound(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, USoundWave* Sound)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;
		using namespace Editor::PlayActionCardModel;
		using namespace Editor::CardModel;

		if (!ValidateCollection(TEXT("SetContainerSound"), Collection, EAssetAccess::Write))
		{
			return;
		}

		if (Sound && !CheckCanReadAsset(TEXT("SetContainerSound"), Sound))
		{
			return;
		}

		const FLocalSoundAction Action = FindLocalSoundAction(TEXT("SetContainerSound"), *Collection, EventName, ActionIndex);
		if (!Action)
		{
			return;
		}

		// A container holds only exact SoundWaves (see UE::SoundContainer::CanHoldWave). A MetaSound Source is a wave of
		// another class, which SetMetaSound plays.
		if (Sound && !UE::SoundContainer::CanHoldWave(*Sound))
		{
			const FString ActionTypeName = Action.ActionStruct->GetDisplayNameText().ToString();
			RaiseError(TEXT("SetContainerSound"), Sound->IsA<UMetaSoundSource>()
				? FString::Printf(TEXT("'%s' is a MetaSound, which a sound container doesn't hold; call SetMetaSound to make the %s play it"), *ToDisplayPath(Sound), *ActionTypeName)
				: FString::Printf(TEXT("'%s' is a %s, which a %s can't play; use a SoundWave whose class is exactly SoundWave"), *ToDisplayPath(Sound), *Sound->GetClass()->GetName(), *ActionTypeName));
			return;
		}

		if (Action.Card)
		{
			const FString SoundPath = GetSoundPropertyPath(*Action.Card).ToString();
			FName BoundParameter;
			FString BoundPath;
			const Core::FSubsonicEventActionBase* ActionBase = Action.Card->Action;
			if (ActionBase && FindOverlappingBinding(*ActionBase, SoundPath, BoundParameter, BoundPath))
			{
				RaiseError(TEXT("SetContainerSound"), FString::Printf(TEXT("the sound is bound to parameter '%s' (at '%s'); change the parameter's value instead"),
					*BoundParameter.ToString(), *BoundPath));
				return;
			}

			// By path, so a wave that fails to load can still be cleared.
			const TArray<FSoundContainerEntry>& Entries = Action.Card->Sounds.SoundData;
			const FSoftObjectPath HeldPath = Entries.IsEmpty() ? FSoftObjectPath() : Entries[0].SoundWave.ToSoftObjectPath();
			const bool bIsSingleMode = Action.Card->Sounds.IsMode<FSoundContainerMode_Single>();
			if (bIsSingleMode && Entries.Num() <= 1 && HeldPath == FSoftObjectPath(Sound))
			{
				return;
			}
		}
		else if (!ValidateMetaSoundUnbound(TEXT("SetContainerSound"), *Action.MetaSound))
		{
			return;
		}

		// An action playing a MetaSound switches to a new container first, as the card's Single entry does.
		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactSoundEdit(*Collection, ActionHandle, LOCTEXT("SetContainerSound", "Set Sound"), [Sound](Core::FSubsonicEventActionBase& MutableAction, const UScriptStruct& ActionStruct)
		{
			const FSoundContainerConsumer* Consumer = nullptr;
			if (FindOrSwitchToCardSounds(MutableAction, ActionStruct, Consumer))
			{
				ApplySound(MutableAction, ActionStruct, Sound);
			}
		});
	}

	void USubsonicEventCollectionEditorSubsystem::SetMetaSound(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, UObject* MetaSound)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;
		using namespace Editor::PlayActionCardModel;

		if (!ValidateCollection(TEXT("SetMetaSound"), Collection, EAssetAccess::Write))
		{
			return;
		}

		if (MetaSound && !CheckCanReadAsset(TEXT("SetMetaSound"), MetaSound))
		{
			return;
		}

		const FLocalSoundAction Action = FindLocalSoundAction(TEXT("SetMetaSound"), *Collection, EventName, ActionIndex);
		if (!Action)
		{
			return;
		}

		const FString ActionTypeName = Action.ActionStruct->GetDisplayNameText().ToString();
		const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*Action.ActionStruct);
		if (!Consumer || !Consumer->SwitchToMetaSound)
		{
			RaiseError(TEXT("SetMetaSound"), FString::Printf(TEXT("action %d of event '%s' is a %s, which plays no MetaSound"), ActionIndex, *EventName.ToString(), *ActionTypeName));
			return;
		}

		if (MetaSound && Consumer->IsMetaSoundAsset && !Consumer->IsMetaSoundAsset(FAssetData(MetaSound)))
		{
			RaiseError(TEXT("SetMetaSound"), FString::Printf(TEXT("'%s' is a %s, which a %s can't play; Play Sound plays a MetaSound Source, and Play Source a MetaSound Source or Patch that declares the UE.Source interface and an output format"),
				*ToDisplayPath(MetaSound), *MetaSound->GetClass()->GetName(), *ActionTypeName));
			return;
		}

		// A switch from a container would drop what a binding on it, or on Single mode's sound, supplies.
		if (Action.Card)
		{
			if (!ValidateContainerUnbound(TEXT("SetMetaSound"), *Action.Card))
			{
				return;
			}

			if (Action.Card->Sounds.IsMode<FSoundContainerMode_Single>() && !ValidateSoundUnbound(TEXT("SetMetaSound"), *Action.Card, TEXT("which a MetaSound would replace")))
			{
				return;
			}
		}
		else if (!ValidateMetaSoundUnbound(TEXT("SetMetaSound"), *Action.MetaSound) || Action.MetaSound->Path == FSoftObjectPath(MetaSound))
		{
			return;
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactSoundEdit(*Collection, ActionHandle, LOCTEXT("SetMetaSound", "Set MetaSound"), [MetaSound](Core::FSubsonicEventActionBase& MutableAction, const UScriptStruct& ActionStruct)
		{
			ApplyMetaSound(MutableAction, ActionStruct, MetaSound);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::SetContainerSoundMode(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, UScriptStruct* Mode)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;

		if (!ValidateCollection(TEXT("SetContainerSoundMode"), Collection, EAssetAccess::Write))
		{
			return;
		}

		if (Mode == FSoundContainerMode_Single::StaticStruct())
		{
			RaiseError(TEXT("SetContainerSoundMode"), TEXT("Single mode is set by SetContainerSound, as the card's drop-down reaches it only through its Single page; pass a selector rule of GetContainerSoundModes here"));
			return;
		}

		const TArray<UScriptStruct*> Modes = GetContainerSoundModes();
		if (!Modes.Contains(Mode))
		{
			RaiseError(TEXT("SetContainerSoundMode"), FString::Printf(TEXT("'%s' is not a sound mode; use one of %s (see GetContainerSoundModes)"),
				*GetNameSafe(Mode), *JoinSoundModeNames(Modes)));
			return;
		}

		const FLocalSoundAction Action = FindLocalSoundAction(TEXT("SetContainerSoundMode"), *Collection, EventName, ActionIndex);
		if (!Action)
		{
			return;
		}

		if (Action.Card)
		{
			if (!ValidateContainerUnbound(TEXT("SetContainerSoundMode"), *Action.Card) || Action.Card->Sounds.Mode.GetScriptStruct() == Mode)
			{
				return;
			}

			// Every mode it takes is a selector rule, which would hide Single mode's bound sound.
			const bool bIsSelector = Action.Card->Sounds.IsMode<FSoundContainerMode_Selector>();
			if (!bIsSelector && !ValidateSoundUnbound(TEXT("SetContainerSoundMode"), *Action.Card, TEXT("which a selector would hide")))
			{
				return;
			}
		}
		else if (!ValidateMetaSoundUnbound(TEXT("SetContainerSoundMode"), *Action.MetaSound))
		{
			return;
		}

		// An action playing a MetaSound switches to a new container first, as the card's Selector entry does.
		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactSoundEdit(*Collection, ActionHandle, LOCTEXT("SetContainerSoundMode", "Set Sound Mode"), [Mode](Core::FSubsonicEventActionBase& MutableAction, const UScriptStruct& ActionStruct)
		{
			const FSoundContainerConsumer* Consumer = nullptr;
			if (Editor::PlayActionCardModel::FindOrSwitchToCardSounds(MutableAction, ActionStruct, Consumer))
			{
				Editor::PlayActionCardModel::SwitchSoundMode(MutableAction, ActionStruct, *Mode);
			}
		});
	}

	void USubsonicEventCollectionEditorSubsystem::AddContainerSounds(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, const TArray<USoundWave*>& Sounds)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;
		using namespace Editor::PlayActionCardModel;
		using namespace Editor::CardModel;

		if (!ValidateCollection(TEXT("AddContainerSounds"), Collection, EAssetAccess::Write))
		{
			return;
		}

		if (Sounds.IsEmpty())
		{
			RaiseError(TEXT("AddContainerSounds"), TEXT("Sounds must hold at least one Sound Wave; to remove a wave, call RemoveContainerSound, and to clear Single mode's sound, call SetContainerSound with None"));
			return;
		}

		for (int32 Index = 0; Index < Sounds.Num(); ++Index)
		{
			const USoundWave* Sound = Sounds[Index];
			if (!Sound)
			{
				RaiseError(TEXT("AddContainerSounds"), FString::Printf(TEXT("Sounds[%d] is None; pass only Sound Waves"), Index));
				return;
			}

			if (!CheckCanReadAsset(TEXT("AddContainerSounds"), Sound))
			{
				return;
			}

			// A container holds only exact SoundWaves (see UE::SoundContainer::CanHoldWave). A MetaSound Source is a wave of
			// another class, which SetMetaSound plays in place of the container.
			if (!UE::SoundContainer::CanHoldWave(*Sound))
			{
				RaiseError(TEXT("AddContainerSounds"), Sound->IsA<UMetaSoundSource>()
					? FString::Printf(TEXT("'%s' is a MetaSound, which a sound container doesn't hold; call SetMetaSound to play a MetaSound in place of the waves"), *ToDisplayPath(Sound))
					: FString::Printf(TEXT("'%s' is a %s, which a sound container doesn't hold; pass SoundWaves whose class is exactly SoundWave"), *ToDisplayPath(Sound), *Sound->GetClass()->GetName()));
				return;
			}
		}

		const FLocalSoundAction Action = FindLocalSoundAction(TEXT("AddContainerSounds"), *Collection, EventName, ActionIndex);
		if (!Action)
		{
			return;
		}

		TArray<USoundWave*> NewWaves;
		if (Action.Card)
		{
			if (!ValidateContainerUnbound(TEXT("AddContainerSounds"), *Action.Card))
			{
				return;
			}

			const bool bIsSelector = Action.Card->Sounds.IsMode<FSoundContainerMode_Selector>();
			if (!bIsSelector && !ValidateSoundUnbound(TEXT("AddContainerSounds"), *Action.Card, TEXT("which a selector would hide")))
			{
				return;
			}

			// A selector that holds every wave already writes nothing, while Single mode still becomes a selector.
			NewWaves = FindNewWaves(*Action.Card, Sounds);
			if (NewWaves.IsEmpty() && bIsSelector)
			{
				return;
			}
		}
		else
		{
			if (!ValidateMetaSoundUnbound(TEXT("AddContainerSounds"), *Action.MetaSound))
			{
				return;
			}

			// The new container holds none of them yet.
			for (USoundWave* Sound : Sounds)
			{
				NewWaves.AddUnique(Sound);
			}
		}

		// An action playing a MetaSound switches to a new container first, as a drop of waves on its row does.
		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactSoundEdit(*Collection, ActionHandle, LOCTEXT("AddContainerSounds", "Add Waves"), [&NewWaves](Core::FSubsonicEventActionBase& MutableAction, const UScriptStruct& ActionStruct)
		{
			const FSoundContainerConsumer* Consumer = nullptr;
			if (FindOrSwitchToCardSounds(MutableAction, ActionStruct, Consumer))
			{
				AddWaves(MutableAction, ActionStruct, NewWaves);
			}
		});
	}

	void USubsonicEventCollectionEditorSubsystem::RemoveContainerSound(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, int32 SoundIndex)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;

		if (!ValidateCollection(TEXT("RemoveContainerSound"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const FLocalSoundAction Found = FindLocalSoundAction(TEXT("RemoveContainerSound"), *Collection, EventName, ActionIndex);
		if (!Found)
		{
			return;
		}

		if (!Found.Card)
		{
			RaiseError(TEXT("RemoveContainerSound"), FString::Printf(TEXT("action %d of event '%s' plays a MetaSound, which holds no waves; call SetContainerSound or AddContainerSounds to play waves instead"),
				ActionIndex, *EventName.ToString()));
			return;
		}

		const TOptional<FCardAction>& Action = Found.Card;
		if (!ValidateContainerUnbound(TEXT("RemoveContainerSound"), *Action))
		{
			return;
		}

		// Only a selector's entries can be removed; Single mode keeps its one entry, which a clear empties.
		if (!Action->Sounds.IsMode<FSoundContainerMode_Selector>())
		{
			RaiseError(TEXT("RemoveContainerSound"), FString::Printf(TEXT("action %d of event '%s' is in Single mode, which keeps its one entry; call SetContainerSound with None to clear its sound"),
				ActionIndex, *EventName.ToString()));
			return;
		}

		const int32 NumSounds = Action->Sounds.SoundData.Num();
		if (NumSounds == 0)
		{
			RaiseError(TEXT("RemoveContainerSound"), FString::Printf(TEXT("SoundIndex %d is out of range; action %d of event '%s' has no sounds"),
				SoundIndex, ActionIndex, *EventName.ToString()));
			return;
		}

		if (!Action->Sounds.SoundData.IsValidIndex(SoundIndex))
		{
			RaiseError(TEXT("RemoveContainerSound"), FString::Printf(TEXT("SoundIndex %d is out of range for action %d of event '%s'; it must be from 0 to %d"),
				SoundIndex, ActionIndex, *EventName.ToString(), NumSounds - 1));
			return;
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactSoundEdit(*Collection, ActionHandle, LOCTEXT("RemoveContainerSound", "Remove Wave"), [SoundIndex](Core::FSubsonicEventActionBase& MutableAction, const UScriptStruct& ActionStruct)
		{
			Editor::PlayActionCardModel::RemoveWave(MutableAction, ActionStruct, SoundIndex);
		});
	}

	USoundControlBusMix* USubsonicEventCollectionEditorSubsystem::GetInstancedMix(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;

		if (!ValidateCollection(TEXT("GetInstancedMix"), Collection, EAssetAccess::Write))
		{
			return nullptr;
		}
		return FindInstancedMix(TEXT("GetInstancedMix"), *Collection, EventName, ActionIndex);
	}

	void USubsonicEventCollectionEditorSubsystem::SetMixInstanced(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, bool bInstanced)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;

		if (!ValidateCollection(TEXT("SetMixInstanced"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = FindLocalAction(TEXT("SetMixInstanced"), *Collection, EventName, ActionIndex);
		if (!Action)
		{
			return;
		}

		const FSubsonicEventAction_ControlBusMixBase* MixAction = Action->GetPtr<FSubsonicEventAction_ControlBusMixActivate>();
		if (!MixAction)
		{
			MixAction = Action->GetPtr<FSubsonicEventAction_ControlBusMixDeactivate>();
		}
		if (!MixAction)
		{
			const UScriptStruct* ActionStruct = Action->GetScriptStruct();
			RaiseError(TEXT("SetMixInstanced"), FString::Printf(TEXT("action %d of event '%s' is a %s, not an Activate Mix or a Deactivate Mix"),
				ActionIndex, *EventName.ToString(), *ActionStruct->GetDisplayNameText().ToString()));
			return;
		}

		if (MixAction->IsInstanced() == bInstanced)
		{
			return;
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		const FText Description = bInstanced ? LOCTEXT("UseMixInstance", "Use Mix Instance") : LOCTEXT("UseMixAsset", "Use Mix Asset");
		TransactSoundEdit(*Collection, ActionHandle, Description, [Collection, bInstanced](Core::FSubsonicEventActionBase& MutableAction, const UScriptStruct& ActionStruct)
		{
			Editor::ControlBusMixCardModel::SetMixInstanced(*Collection, MutableAction, ActionStruct, bInstanced);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::CopyInstancedMixFromAsset(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, USoundControlBusMix* Asset)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;

		if (!ValidateCollection(TEXT("CopyInstancedMixFromAsset"), Collection, EAssetAccess::Write))
		{
			return;
		}

		if (!Asset)
		{
			RaiseError(TEXT("CopyInstancedMixFromAsset"), TEXT("Asset must not be null; pass the Control Bus Mix asset to copy"));
			return;
		}

		if (!CheckCanReadAsset(TEXT("CopyInstancedMixFromAsset"), Asset))
		{
			return;
		}

		USoundControlBusMix* InstancedMix = FindInstancedMix(TEXT("CopyInstancedMixFromAsset"), *Collection, EventName, ActionIndex);
		if (!InstancedMix)
		{
			return;
		}

		if (Editor::ControlBusMixCardModel::IsSubobjectMix(*Asset))
		{
			RaiseError(TEXT("CopyInstancedMixFromAsset"), FString::Printf(TEXT("'%s' is an instanced mix, not a mix asset; pass a Control Bus Mix asset"), *ToDisplayPath(Asset)));
			return;
		}

		// Refuses a mix that is engine content or locked by source control, before any edit opens.
		if (!Editor::ControlBusMixCardModel::IsMixWritable(*InstancedMix))
		{
			RaiseError(TEXT("CopyInstancedMixFromAsset"), FString::Printf(TEXT("the instanced mix of action %d of event '%s' can't be written, as engine content or a source-controlled file; check it out first"),
				ActionIndex, *EventName.ToString()));
			return;
		}

		// CopyFromAsset opens its own transaction, which the action edit takes in, so children follow in one undo step.
		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactSoundEdit(*Collection, ActionHandle, LOCTEXT("CopyInstancedMixFromAsset", "Copy Mix Settings From Asset"), [InstancedMix, Asset](Core::FSubsonicEventActionBase&, const UScriptStruct&)
		{
			Editor::ControlBusMixCardModel::CopyFromAsset(*InstancedMix, *Asset);
		});
	}

	USoundControlBusMix* USubsonicEventCollectionEditorSubsystem::SaveInstancedMixAsAsset(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, const FString& PackagePath, const FString& AssetName)
	{
		using namespace EventCollectionEditorSubsystemSoundPrivate;

		if (!ValidateCollection(TEXT("SaveInstancedMixAsAsset"), Collection, EAssetAccess::Read))
		{
			return nullptr;
		}

		const USoundControlBusMix* InstancedMix = FindInstancedMix(TEXT("SaveInstancedMixAsAsset"), *Collection, EventName, ActionIndex);
		FString InternalPackagePath;
		if (!InstancedMix
			|| !CheckCanCreateAssetClass(TEXT("SaveInstancedMixAsAsset"), USoundControlBusMix::StaticClass())
			|| !CheckCanCreateAsset(TEXT("SaveInstancedMixAsAsset"), PackagePath, AssetName, InternalPackagePath))
		{
			return nullptr;
		}

		// The package name in the form a save dialog returns.
		USoundControlBusMix* NewMix = Editor::ControlBusMixCardModel::CreateMixAsset(*InstancedMix, InternalPackagePath / AssetName);
		if (!NewMix)
		{
			RaiseError(TEXT("SaveInstancedMixAsAsset"), FString::Printf(TEXT("an object already exists at '%s'; pass another AssetName"), *ToDisplayPath(InternalPackagePath / AssetName)));
			return nullptr;
		}
		return NewMix;
	}
} // namespace UE::Subsonic

#undef LOCTEXT_NAMESPACE
