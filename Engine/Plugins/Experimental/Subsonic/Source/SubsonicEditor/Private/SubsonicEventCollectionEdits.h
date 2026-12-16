// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicEventCollection.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPath.h"

class UObject;
class UScriptStruct;

namespace UE::Subsonic
{
	class USubsonicEventCollection;
}

// Collection edits shared by the Event Collection Editor and its scripting subsystem. Call each inside a transaction.
namespace UE::Subsonic::Editor
{
	// Calls OnPostDuplicate on each action an edit copied into Collection. Call it inside that edit's transaction.
	void CallOnPostDuplicate(USubsonicEventCollection& Collection, TConstArrayView<Core::FSubsonicEventActionDefinition*> CopiedActions);

	namespace EventCollectionEdits
	{
		// A new action of ActionType; it gets a default name unless it shows an audio handle member, which the user names.
		TInstancedStruct<Core::FSubsonicEventActionBase> MakeDefaultAction(const UScriptStruct& ActionType, const Core::FEventHandle& EventHandle);

		// Fits actions copied into Collection: renames handle names it already holds and gives each instanced mix its own copy.
		void AdoptCopiedActions(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, TConstArrayView<Core::FSubsonicEventActionDefinition*> CopiedActions);

		// Moves an action so it lands at TargetIndex in TargetEvent, clamped to the target's range. Returns where it landed, or
		// INDEX_NONE when either event or the action is missing.
		int32 MoveAction(Core::FSubsonicEventCollectionDefinition& Definition, const Core::FActionHandle& SourceAction, const Core::FEventHandle& TargetEvent, int32 TargetIndex);

		// Copies the inherited event EventName into Collection, if it isn't local already.
		void OverrideInheritedEvent(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, FName EventName);

		// Whether the nearest ancestor that defines EventName has it private, so an override of it can't be made public.
		bool IsPrivateInAncestor(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName);

		// Makes a local event public or private; making it private clears its auto-audition, and the Content Browser's preview
		// event if it names the event.
		void SetEventPublic(Core::FSubsonicEventCollectionDefinition& Definition, const Core::FEventHandle& EventHandle, bool bIsPublic);

		// The preview event the collection's asset tag names: its preview event while the preview can play it, else None.
		FName GetTaggedBrowserPreviewEvent(const Core::FSubsonicEventCollectionDefinition& Definition);

		// Brings the asset registry's tags for Collection in line with it, so the Content Browser's item for it names the
		// preview event as it is now, for an edit that changes it and tells no one else, as a property change would.
		// Nothing for a collection that is not an asset.
		void UpdateBrowserPreviewTag(USubsonicEventCollection& Collection);

		// Clears the Content Browser's preview event of each loaded collection inheriting from Collection whose preview event no
		// longer resolves, as after Collection removed the event or made it private, for an edit that does not refresh them
		// (see USubsonicEventCollection::RefreshInheritedContent). Call it inside that edit's transaction.
		void ClearStaleBrowserPreviewEventsOfDescendants(const USubsonicEventCollection& Collection);

		// Points the Content Browser's preview event at NewName if it names OldName, for an event renamed from OldName.
		void RenameBrowserPreviewEvent(Core::FSubsonicEventCollectionDefinition& Definition, FName OldName, FName NewName);
		// Gives Store the parameters Edit makes of its descriptors, keeping the value of each that keeps its ID.
		void ChangeParameterDescs(FSubsonicParameterStore& Store, TFunctionRef<void(TArray<FPropertyBagPropertyDesc>&)> Edit);

		// The store of the nearest ancestor that defines the collection parameter ParameterName, or null.
		const FSubsonicParameterStore* FindInheritedParameterSource(const Core::FSubsonicEventCollectionDefinition& Definition, FName ParameterName);

		// Copies an inherited collection parameter, its type, value and access, into Definition's own store. Does nothing when
		// no ancestor defines it.
		void OverrideInheritedParameter(Core::FSubsonicEventCollectionDefinition& Definition, FName ParameterName);

		// Binds PropertyPath of Action, an ActionStruct of the event EventName, to ParameterName and copies in the value the
		// binding reads.
		void BindActionProperty(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName ParameterName, FName PropertyPath);

		// Whether PropertyPath of an ActionStruct is its sound container or an entry's wave, which BindSoundContainerPath binds.
		bool IsSoundContainerPath(const Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName PropertyPath);

		// Binds the sound container, or an entry's wave, at PropertyPath: drops the bindings the new one supplies, holds a bound
		// wave's entry values at their defaults and drops the parameters no sound offers.
		void BindSoundContainerPath(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName ParameterName, FName PropertyPath);

		// Binds the MetaSound of an action in the MetaSound kind (see FSoundContainerConsumer::MetaSoundPath) to
		// ParameterName, copies in the parameter's default and drops the parameters that MetaSound does not offer.
		void BindMetaSoundPath(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName ParameterName);

		// Binds PropertyPath to ParameterName: BindSoundContainerPath for a whole sound container or a wave, BindMetaSoundPath
		// for the MetaSound kind's MetaSound, else BindActionProperty.
		void BindPickedProperty(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName ParameterName, FName PropertyPath);

		// Removes the binding of PropertyPath. The property keeps the value the binding gave it.
		void UnbindActionProperty(Core::FSubsonicEventActionBase& Action, FName PropertyPath);

		// Inserts copies of Actions into the local event EventHandle at InsertIndex, or at the end when it is out of range: each
		// copy runs OnPostLoad, then AdoptCopiedActions fits them to Collection. Returns the copies. The caller then drops the
		// bindings no parameter of Collection drives and rebinds.
		TArray<Core::FSubsonicEventActionDefinition*> PasteActions(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, const Core::FEventHandle& EventHandle, int32 InsertIndex, TConstArrayView<Core::FSubsonicEventActionDefinition> Actions);

		// Every action of the named events. Call after the edit's inserts, which can reallocate action arrays.
		TArray<Core::FSubsonicEventActionDefinition*> GetMutableEventActions(Core::FSubsonicEventCollectionDefinition& Definition, TConstArrayView<FName> EventNames);

		// An event name that no effective event, collection parameter, audio object or entry of ReservedNames holds: a named base
		// as-is when free, else suffixed "_N"; an unnamed base gives "NewEvent_N". Events compare by name; parameters, audio
		// objects and ReservedNames in bag form.
		FName MakeUniqueEventName(const Core::FSubsonicEventCollectionDefinition& Definition, FName BaseName = NAME_None, TConstArrayView<FName> ReservedNames = {});

		// The audio object names the actions of Event bind, which a copy of it in another collection must not be named.
		TArray<FName> GetBoundNames(const Core::FSubsonicEvent& Event);

		// Adds Instance, a DuplicateEvent copy of an event of Collection, as NewEventName.
		void AddDuplicatedEvent(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, FName NewEventName, Core::FSubsonicEvent&& Instance);

		// Adds Instance, a DuplicateEventForReuse copy of another collection's event, as NewEventName.
		void AddEventFromCollection(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, FName NewEventName, Core::FSubsonicEvent&& Instance);

		// The collection a favorite of EventName is kept under: the ancestor that defines an inherited event, else Collection.
		FSoftObjectPath GetFavoriteCollection(const USubsonicEventCollection& Collection, FName EventName);
	} // namespace EventCollectionEdits

	// What a selection pointed at before an edit.
	struct FEventCollectionSelectionSnapshot
	{
		// An event row when Index is INDEX_NONE, nothing when the event name is None.
		Core::FActionHandle Selection;

		// The selected action's memory, compared after the edit and never read.
		const void* ActionMemory = nullptr;

		// The ancestor that defined the selected event, null for a local one; compared after the edit and never read.
		const UObject* EventSource = nullptr;

		TArray<FName> EventNames;
	};

	FEventCollectionSelectionSnapshot SnapshotSelection(const Core::FSubsonicEventCollectionDefinition& Definition, const Core::FActionHandle& Selection);

	// Where a snapshot's selection is after an edit: the same action wherever it moved, else the action now at its index (the
	// next one after a removal, the last one when it was last), else its event. Either follows its event's rename, including
	// the rename of an override, which leaves an ancestor's event under the old name.
	Core::FActionHandle ResolveSelection(const Core::FSubsonicEventCollectionDefinition& Definition, const FEventCollectionSelectionSnapshot& Snapshot);
} // namespace UE::Subsonic::Editor
