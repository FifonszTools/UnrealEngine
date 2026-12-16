// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicEventCollectionEdits.h"

#include "AssetRegistry/IAssetRegistry.h"
#include "Sound/SoundWave.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicAudioHandleTypes.h"
#include "SubsonicBindingMenu.h"
#include "SubsonicCollectionUtilities.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicParameterStore.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicSoundContainer.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/UObjectIterator.h"

namespace UE::Subsonic::Editor
{
	void CallOnPostDuplicate(USubsonicEventCollection& Collection, TConstArrayView<Core::FSubsonicEventActionDefinition*> CopiedActions)
	{
		for (Core::FSubsonicEventActionDefinition* CopiedAction : CopiedActions)
		{
			Core::FSubsonicEventActionBase* Action = CopiedAction->GetMutableActionBase();
			if (Action)
			{
				Action->OnPostDuplicate(CopiedActions, &Collection);
			}
		}
	}

	namespace EventCollectionEdits
	{
		TInstancedStruct<Core::FSubsonicEventActionBase> MakeDefaultAction(const UScriptStruct& ActionType, const Core::FEventHandle& EventHandle)
		{
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			Action.InitializeAsScriptStruct(&ActionType);

			const TArray<AudioHandleTypes::FAudioHandleSlot> ShownSlots = AudioHandleTypes::FindUsedAudioHandleSlots(ActionType, Action.Get());
			if (ShownSlots.IsEmpty())
			{
				Core::FSubsonicEventActionBase::InitializeDefaultActionName(Action, EventHandle);
			}
			return Action;
		}

		void AdoptCopiedActions(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, TConstArrayView<Core::FSubsonicEventActionDefinition*> CopiedActions)
		{
			AudioHandleTypes::RebindClashingNames(Definition, CopiedActions);

			// Declares the copies' handles first, so a copy that picks a new name, such as an instanced mix, avoids them.
			Definition.SyncAudioHandles();
			CallOnPostDuplicate(Collection, CopiedActions);
		}

		int32 MoveAction(Core::FSubsonicEventCollectionDefinition& Definition, const Core::FActionHandle& SourceAction, const Core::FEventHandle& TargetEvent, int32 TargetIndex)
		{
			Core::FSubsonicEvent* MutableSourceEvent = Definition.FindMutableEvent(SourceAction.Event);
			Core::FSubsonicEvent* MutableTargetEvent = Definition.FindMutableEvent(TargetEvent);
			if (!MutableSourceEvent || !MutableTargetEvent)
			{
				return INDEX_NONE;
			}

			TArray<Core::FSubsonicEventActionDefinition>& SourceActions = MutableSourceEvent->GetMutableActionCollection();
			if (!SourceActions.IsValidIndex(SourceAction.Index))
			{
				return INDEX_NONE;
			}

			Core::FSubsonicEventActionDefinition MovedAction = MoveTemp(SourceActions[SourceAction.Index]);
			SourceActions.RemoveAt(SourceAction.Index);

			TArray<Core::FSubsonicEventActionDefinition>& TargetActions = MutableTargetEvent->GetMutableActionCollection();
			const int32 MovedIndex = FMath::Clamp(TargetIndex, 0, TargetActions.Num());
			TargetActions.Insert(MoveTemp(MovedAction), MovedIndex);
			return MovedIndex;
		}

		void OverrideInheritedEvent(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, FName EventName)
		{
			const Core::FSubsonicEvent* InheritedEvent = Definition.FindEffectiveEvent(EventName);
			if (!InheritedEvent)
			{
				return;
			}

			// Reads false for a private event, so writing it back drops a stale auto-audition entry.
			const bool bAutoAudition = Definition.GetAutoAudition(EventName);
			Core::FSubsonicEvent* OverrideEvent = Definition.AddEvent(EventName, Core::CollectionUtilities::DuplicateEvent(*InheritedEvent));
			if (OverrideEvent)
			{
				TArray<Core::FSubsonicEventActionDefinition*> CopiedActions;
				for (Core::FSubsonicEventActionDefinition& Action : OverrideEvent->GetMutableActionCollection())
				{
					CopiedActions.Add(&Action);
				}
				CallOnPostDuplicate(Collection, CopiedActions);
			}
			Definition.SetAutoAudition(EventName, bAutoAudition);
		}

		bool IsPrivateInAncestor(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName)
		{
			for (const Core::FSubsonicEventCollectionDefinition* Ancestor : Definition.GetEffectiveAncestors())
			{
				const Core::FSubsonicEvent* AncestorEvent = Ancestor->FindEvent(EventName);
				if (AncestorEvent)
				{
					return AncestorEvent->GetAccess() == ESubsonicMemberAccess::Private;
				}
			}
			return false;
		}

		void SetEventPublic(Core::FSubsonicEventCollectionDefinition& Definition, const Core::FEventHandle& EventHandle, bool bIsPublic)
		{
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent(EventHandle);
			if (!Event)
			{
				return;
			}

			Event->SetAccess(bIsPublic ? ESubsonicMemberAccess::Public : ESubsonicMemberAccess::Private);
			if (!bIsPublic)
			{
				Definition.SetAutoAudition(EventHandle.EventName, false);
				Definition.ClearStaleBrowserPreviewEvent();
			}
		}

		void ChangeParameterDescs(FSubsonicParameterStore& Store, TFunctionRef<void(TArray<FPropertyBagPropertyDesc>&)> Edit)
		{
			FInstancedPropertyBag& Bag = Store.GetParameters();
			const UPropertyBag* BagStruct = Bag.GetPropertyBagStruct();
			TArray<FPropertyBagPropertyDesc> Descs;
			if (BagStruct)
			{
				Descs = BagStruct->GetPropertyDescs();
			}

			Edit(Descs);

			// Migrates the bag to the new layout.
			const UPropertyBag* NewBagStruct = UPropertyBag::GetOrCreateFromDescs(Descs);
			Bag.MigrateToNewBagStruct(NewBagStruct);
		}

		const FSubsonicParameterStore* FindInheritedParameterSource(const Core::FSubsonicEventCollectionDefinition& Definition, FName ParameterName)
		{
			for (const Core::FSubsonicEventCollectionDefinition* Ancestor : Definition.GetEffectiveAncestors())
			{
				if (Ancestor && Ancestor->GetParameters().FindPropertyDescByName(ParameterName))
				{
					return &Ancestor->GetParameters();
				}
			}
			return nullptr;
		}

		void OverrideInheritedParameter(Core::FSubsonicEventCollectionDefinition& Definition, FName ParameterName)
		{
			const FSubsonicParameterStore* Source = FindInheritedParameterSource(Definition, ParameterName);
			if (!Source)
			{
				return;
			}

			FSubsonicParameterStore& LocalStore = Definition.GetMutableParameters();
			Core::CollectionUtilities::CopyParameterInto(LocalStore, *Source, ParameterName);
			LocalStore.SetMemberAccess(ParameterName, Source->GetMemberAccess(ParameterName));
		}

		void BindActionProperty(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName ParameterName, FName PropertyPath)
		{
			Action.AddPropertyBinding(ParameterName, PropertyPath);
			BindingMenu::SeedBoundValues(Definition, EventName, Action, ActionStruct);
		}

		bool IsSoundContainerPath(const Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName PropertyPath)
		{
			const TOptional<PlayActionCardModel::FCardAction> CardAction = PlayActionCardModel::FindCardAction(Action, ActionStruct);
			if (!CardAction)
			{
				return false;
			}

			const FName ContainerPath = CardAction->Consumer.ContainerPath;
			if (PropertyPath == ContainerPath)
			{
				return true;
			}

			// An entry's wave, as a lane's bind button and the Inspector bind it.
			for (int32 EntryIndex = 0; EntryIndex < CardAction->Sounds.SoundData.Num(); ++EntryIndex)
			{
				if (PropertyPath == SoundContainer::MakeWavePropertyPath(ContainerPath, EntryIndex))
				{
					return true;
				}
			}
			return false;
		}

		void BindSoundContainerPath(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName ParameterName, FName PropertyPath)
		{
			const FSoundContainerConsumer* Consumer = nullptr;
			FSoundContainer* Sounds = PlayActionCardModel::FindMutableCardSounds(Action, ActionStruct, Consumer);
			if (!Sounds || !Consumer)
			{
				return;
			}

			const FName ContainerPath = Consumer->ContainerPath;
			Action.AddPropertyBinding(ParameterName, PropertyPath);
			SoundContainer::RemoveBindingsUnderBoundContainer(Action, ContainerPath);
			SoundContainer::ResetValuesOfBoundWaves(Action, *Sounds, ContainerPath);
			BindingMenu::SeedBoundValues(Definition, EventName, Action, ActionStruct);

			// The default can give Single mode another sound, which offers parameters of its own.
			if (Consumer->RemoveStaleParameters)
			{
				Consumer->RemoveStaleParameters(Action);
			}
		}

		void BindMetaSoundPath(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName ParameterName)
		{
			const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Action, ActionStruct);
			if (!MetaSound)
			{
				return;
			}

			const FSoundContainerConsumer& Consumer = *MetaSound->Consumer;
			BindActionProperty(Definition, EventName, Action, ActionStruct, ParameterName, Consumer.MetaSoundPath);

			// The default can be another MetaSound, whose parameters a MetaSound Source reports only once initialized, and
			// pruning against a partial set would drop parameters it still offers.
			const TOptional<PlayActionCardModel::FCardMetaSound> BoundMetaSound = PlayActionCardModel::FindCardMetaSound(Action, ActionStruct);
			if (USoundWave* Sound = BoundMetaSound ? Cast<USoundWave>(BoundMetaSound->Path.TryLoad()) : nullptr)
			{
				Sound->InitResources();
			}
			if (Consumer.RemoveStaleParameters)
			{
				Consumer.RemoveStaleParameters(Action);
			}
		}

		void BindPickedProperty(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName ParameterName, FName PropertyPath)
		{
			const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Action, ActionStruct);
			if (IsSoundContainerPath(Action, ActionStruct, PropertyPath))
			{
				BindSoundContainerPath(Definition, EventName, Action, ActionStruct, ParameterName, PropertyPath);
			}
			else if (MetaSound && PropertyPath == MetaSound->Consumer->MetaSoundPath)
			{
				BindMetaSoundPath(Definition, EventName, Action, ActionStruct, ParameterName);
			}
			else
			{
				BindActionProperty(Definition, EventName, Action, ActionStruct, ParameterName, PropertyPath);
			}
		}

		void UnbindActionProperty(Core::FSubsonicEventActionBase& Action, FName PropertyPath)
		{
			Action.RemovePropertyBinding(PropertyPath);
		}

		TArray<Core::FSubsonicEventActionDefinition*> PasteActions(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, const Core::FEventHandle& EventHandle, int32 InsertIndex, TConstArrayView<Core::FSubsonicEventActionDefinition> Actions)
		{
			TArray<Core::FSubsonicEventActionDefinition*> PastedActions;
			const Core::FSubsonicEvent* TargetEvent = Definition.FindEvent(EventHandle);
			if (!TargetEvent)
			{
				return PastedActions;
			}

			const int32 NumExistingActions = TargetEvent->GetActionCollection().Num();
			const int32 FirstPastedIndex = (InsertIndex >= 0 && InsertIndex < NumExistingActions) ? InsertIndex : NumExistingActions;
			int32 NumPasted = 0;
			for (const Core::FSubsonicEventActionDefinition& SourceAction : Actions)
			{
				Core::FSubsonicEventActionDefinition* PastedAction = Definition.AddAction(EventHandle, FirstPastedIndex + NumPasted);
				if (!PastedAction)
				{
					break;
				}

				*PastedAction = SourceAction;
				Core::FSubsonicEventActionBase* ActionBase = PastedAction->GetMutableActionBase();
				if (ActionBase)
				{
					ActionBase->OnPostLoad();
				}
				++NumPasted;
			}

			// Gathered after the inserts, which can reallocate the action array.
			Core::FSubsonicEvent* PastedToEvent = Definition.GetMutableEvents().Find(EventHandle.EventName);
			if (PastedToEvent)
			{
				TArray<Core::FSubsonicEventActionDefinition>& PastedToActions = PastedToEvent->GetMutableActionCollection();
				for (int32 PastedIndex = FirstPastedIndex; PastedIndex < FirstPastedIndex + NumPasted; ++PastedIndex)
				{
					PastedActions.Add(&PastedToActions[PastedIndex]);
				}
			}
			AdoptCopiedActions(Collection, Definition, PastedActions);
			return PastedActions;
		}

		TArray<Core::FSubsonicEventActionDefinition*> GetMutableEventActions(Core::FSubsonicEventCollectionDefinition& Definition, TConstArrayView<FName> EventNames)
		{
			TArray<Core::FSubsonicEventActionDefinition*> Actions;
			for (const FName EventName : EventNames)
			{
				Core::FSubsonicEvent* Event = Definition.GetMutableEvents().Find(EventName);
				if (!Event)
				{
					continue;
				}

				for (Core::FSubsonicEventActionDefinition& Action : Event->GetMutableActionCollection())
				{
					Actions.Add(&Action);
				}
			}
			return Actions;
		}

		FName MakeUniqueEventName(const Core::FSubsonicEventCollectionDefinition& Definition, FName BaseName, TConstArrayView<FName> ReservedNames)
		{
			// Checks the effective set (local + inherited) so a new name can't collide with an inherited one, which would
			// silently make the new event an override, nor with a collection parameter.
			TSet<FName> ExistingNames;
			TSet<FName> ParameterNames;
			Definition.ForEachEffectiveEvent([&ExistingNames](FName ExistingName, const Core::FSubsonicEvent&, bool, const Core::FEventCollectionAncestorMetadata&)
			{
				ExistingNames.Add(ExistingName);
			});
			Definition.ForEachEffectiveParameter([&ParameterNames](const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess, bool, const Core::FEventCollectionAncestorMetadata&)
			{
				ParameterNames.Add(Desc.Name);
			});

			// Audio objects share the namespace too, so a name one of them holds is taken (see FindParameterInUse). Another
			// event takes only its own name, not one that sanitizes to the same bag name.
			const auto IsFree = [&Definition, &ExistingNames, &ParameterNames, ReservedNames](FName Candidate)
			{
				const FName BagName = FInstancedPropertyBag::SanitizePropertyName(Candidate);
				if (ExistingNames.Contains(Candidate) || ParameterNames.Contains(BagName) || ReservedNames.Contains(BagName))
				{
					return false;
				}
				const Core::CollectionUtilities::FNameInUse Use = Core::CollectionUtilities::FindParameterInUse(Definition, BagName);
				return !Use.IsSet();
			};

			// A named base (e.g. a picked event's name) is used as-is when free; the generic blank-add base always takes a
			// numeric suffix.
			if (!BaseName.IsNone() && IsFree(BaseName))
			{
				return BaseName;
			}

			const FString BaseString = BaseName.IsNone() ? TEXT("NewEvent") : BaseName.ToString();
			for (int32 Suffix = 1; ; ++Suffix)
			{
				// The base gives up its tail to make room for the suffix. A base already at the FName limit plus a suffix is
				// NAME_SIZE or longer, which is a fatal check rather than a soft failure.
				const FString SuffixString = FString::Printf(TEXT("_%d"), Suffix);
				const FName Candidate = *(BaseString.Left(NAME_SIZE - 1 - SuffixString.Len()) + SuffixString);
				if (IsFree(Candidate))
				{
					return Candidate;
				}
			}
		}

		TArray<FName> GetBoundNames(const Core::FSubsonicEvent& Event)
		{
			TArray<FName> BoundNames;
			for (const Core::FSubsonicEventActionDefinition& ActionDefinition : Event.GetActionCollection())
			{
				AudioHandleTypes::AppendBoundNames(ActionDefinition, BoundNames);
			}
			return BoundNames;
		}

		void AddDuplicatedEvent(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, FName NewEventName, Core::FSubsonicEvent&& Instance)
		{
			Definition.AddEvent(NewEventName, MoveTemp(Instance));
			CallOnPostDuplicate(Collection, GetMutableEventActions(Definition, { NewEventName }));
		}

		void AddEventFromCollection(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, FName NewEventName, Core::FSubsonicEvent&& Instance)
		{
			Definition.AddEvent(NewEventName, MoveTemp(Instance));
			const TArray<Core::FSubsonicEventActionDefinition*> CopiedActions = GetMutableEventActions(Definition, { NewEventName });
			AdoptCopiedActions(Collection, Definition, CopiedActions);
		}

		FSoftObjectPath GetFavoriteCollection(const USubsonicEventCollection& Collection, FName EventName)
		{
			// Inherited events favorite against their authoring ancestor, so the same star reflects on the ancestor's picker
			// leaf; local and overridden events key against this collection.
			const Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetDefinition();
			const bool bIsLocal = Definition.ContainsEvent(EventName);
			const bool bIsInherited = !bIsLocal && Definition.FindEffectiveEvent(EventName) != nullptr;
			UObject* SourceObject = bIsInherited ? Definition.FindEffectiveEventSourceObject(EventName) : nullptr;
			if (SourceObject)
			{
				return FSoftObjectPath(SourceObject);
			}
			return FSoftObjectPath(&Collection);
		}

		void ClearStaleBrowserPreviewEventsOfDescendants(const USubsonicEventCollection& Collection)
		{
			const Core::FSubsonicEventCollectionDefinition* EditedDefinition = &Collection.GetDefinition();
			for (TObjectIterator<USubsonicEventCollection> CollectionIt; CollectionIt; ++CollectionIt)
			{
				USubsonicEventCollection* Descendant = *CollectionIt;
				if (Descendant == &Collection || !IsValid(Descendant) || Descendant->HasAnyFlags(RF_ClassDefaultObject))
				{
					continue;
				}

				// The ancestor walk last, as most collections have no preview event, or one that still plays.
				const Core::FSubsonicEventCollectionDefinition& Definition = Descendant->GetDefinition();
				const FName PreviewEventName = Definition.GetBrowserPreviewSettings().EventName;
				if (PreviewEventName.IsNone() || Definition.CanBrowserPreviewEvent(PreviewEventName) || !Definition.GetEffectiveAncestors().Contains(EditedDefinition))
				{
					continue;
				}

				Descendant->Modify();
				Descendant->GetMutableDefinition().ClearStaleBrowserPreviewEvent();
				UpdateBrowserPreviewTag(*Descendant);
			}
		}

		FName GetTaggedBrowserPreviewEvent(const Core::FSubsonicEventCollectionDefinition& Definition)
		{
			const FName EventName = Definition.GetBrowserPreviewSettings().EventName;
			return Definition.CanBrowserPreviewEvent(EventName) ? EventName : NAME_None;
		}

		void UpdateBrowserPreviewTag(USubsonicEventCollection& Collection)
		{
			IAssetRegistry* AssetRegistry = IAssetRegistry::Get();
			if (AssetRegistry && Collection.IsAsset())
			{
				AssetRegistry->AssetUpdateTags(&Collection, EAssetRegistryTagsCaller::FullUpdate);
			}
		}

		void RenameBrowserPreviewEvent(Core::FSubsonicEventCollectionDefinition& Definition, FName OldName, FName NewName)
		{
			Core::FSubsonicBrowserPreviewSettings Settings = Definition.GetBrowserPreviewSettings();
			if (Settings.EventName == OldName && !OldName.IsNone())
			{
				Settings.EventName = NewName;
				Definition.SetBrowserPreviewSettings(Settings);
			}
		}
	} // namespace EventCollectionEdits

	namespace EventCollectionEditsPrivate
	{
		const void* FindActionMemory(const Core::FSubsonicEventCollectionDefinition& Definition, const Core::FActionHandle& Selection)
		{
			const Core::FSubsonicEvent* Event = Definition.FindEffectiveEvent(Selection.Event.EventName);
			if (!Event)
			{
				return nullptr;
			}

			const TArray<Core::FSubsonicEventActionDefinition>& Actions = Event->GetActionCollection();
			if (!Actions.IsValidIndex(Selection.Index))
			{
				return nullptr;
			}
			return Actions[Selection.Index].GetAction().GetMemory();
		}

		TArray<FName> GetEventNames(const Core::FSubsonicEventCollectionDefinition& Definition)
		{
			TArray<FName> EventNames;
			Definition.ForEachEffectiveEvent([&EventNames](FName EventName, const Core::FSubsonicEvent&, bool, const Core::FEventCollectionAncestorMetadata&)
			{
				EventNames.Add(EventName);
			});
			return EventNames;
		}

		// The ancestor that defines EventName, or null when Definition defines it itself.
		const UObject* FindEventSource(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName)
		{
			return Definition.ContainsEvent(EventName) ? nullptr : Definition.FindEffectiveEventSourceObject(EventName);
		}

		// The one event name the edit added, or None when it added none or several.
		FName FindAddedEventName(const TArray<FName>& EventNames, const FEventCollectionSelectionSnapshot& Snapshot)
		{
			const TArray<FName> AddedNames = EventNames.FilterByPredicate([&Snapshot](FName EventName) { return !Snapshot.EventNames.Contains(EventName); });
			return AddedNames.Num() == 1 ? AddedNames[0] : NAME_None;
		}
	} // namespace EventCollectionEditsPrivate

	FEventCollectionSelectionSnapshot SnapshotSelection(const Core::FSubsonicEventCollectionDefinition& Definition, const Core::FActionHandle& Selection)
	{
		using namespace EventCollectionEditsPrivate;

		FEventCollectionSelectionSnapshot Snapshot;
		Snapshot.Selection = Selection;
		Snapshot.ActionMemory = FindActionMemory(Definition, Selection);
		Snapshot.EventSource = FindEventSource(Definition, Selection.Event.EventName);
		Snapshot.EventNames = GetEventNames(Definition);
		return Snapshot;
	}

	Core::FActionHandle ResolveSelection(const Core::FSubsonicEventCollectionDefinition& Definition, const FEventCollectionSelectionSnapshot& Snapshot)
	{
		using namespace EventCollectionEditsPrivate;

		const Core::FActionHandle& Selection = Snapshot.Selection;
		if (Selection.Event.EventName.IsNone())
		{
			return Selection;
		}

		if (Snapshot.ActionMemory)
		{
			Core::FActionHandle MovedTo;
			Definition.ForEachEffectiveEvent([&Snapshot, &Selection, &MovedTo](FName EventName, const Core::FSubsonicEvent& Event, bool, const Core::FEventCollectionAncestorMetadata&)
			{
				const TArray<Core::FSubsonicEventActionDefinition>& Actions = Event.GetActionCollection();
				for (int32 ActionIndex = 0; ActionIndex < Actions.Num(); ++ActionIndex)
				{
					const void* ActionMemory = Actions[ActionIndex].GetAction().GetMemory();
					if (ActionMemory == Snapshot.ActionMemory)
					{
						MovedTo = { .Event = { .Collection = Selection.Event.Collection, .EventName = EventName }, .Index = ActionIndex };
					}
				}
			});
			if (!MovedTo.Event.EventName.IsNone())
			{
				return MovedTo;
			}
		}

		// A rename: the event's name is gone, or a renamed override left an ancestor's event under it, and one name is new.
		FName EventName = Selection.Event.EventName;
		const Core::FSubsonicEvent* Event = Definition.FindEffectiveEvent(EventName);
		const bool bExisted = Snapshot.EventNames.Contains(EventName);
		const bool bSourceChanged = Event && FindEventSource(Definition, EventName) != Snapshot.EventSource;
		if (bExisted && (!Event || bSourceChanged))
		{
			const FName RenamedTo = FindAddedEventName(GetEventNames(Definition), Snapshot);
			if (!RenamedTo.IsNone())
			{
				EventName = RenamedTo;
				Event = Definition.FindEffectiveEvent(EventName);
			}
		}

		if (!Event)
		{
			return { };
		}

		if (Selection.Index == INDEX_NONE)
		{
			return { .Event = { .Collection = Selection.Event.Collection, .EventName = EventName }, .Index = INDEX_NONE };
		}

		const int32 NumActions = Event->GetActionCollection().Num();
		const int32 ActionIndex = NumActions > 0 ? FMath::Min(Selection.Index, NumActions - 1) : INDEX_NONE;
		return { .Event = { .Collection = Selection.Event.Collection, .EventName = EventName }, .Index = ActionIndex };
	}
} // namespace UE::Subsonic::Editor
