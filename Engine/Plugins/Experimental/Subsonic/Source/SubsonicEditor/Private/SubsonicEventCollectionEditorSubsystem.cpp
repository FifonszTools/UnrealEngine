// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicEventCollectionEditorSubsystem.h"

#include "AssetToolsModule.h"
#include "AudioEditorScriptingUtils.h"
#include "Editor.h"
#include "FileHelpers.h"
#include "Misc/Char.h"
#include "Misc/StringOutputDevice.h"
#include "ScopedTransaction.h"
#include "SSubsonicSelectActionMenu.h"
#include "SubsonicBindingMenu.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicCollectionUtilities.h"
#include "SubsonicCoreLog.h"
#include "SubsonicEditorSubsystem.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionEditorSubsystemPrivate.h"
#include "SubsonicEventCollectionEdits.h"
#include "SubsonicEventCollectionFactory.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicAudioHandleTypes.h"
#include "SubsonicDataStoreHandle.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicSoundContainer.h"
#include "Sound/SoundWave.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "UObject/PropertyAccessUtil.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SubsonicEventCollectionEditorSubsystem)

#define LOCTEXT_NAMESPACE "SubsonicEventCollectionEditorSubsystem"

namespace UE::Subsonic::EventCollectionEditorSubsystemPrivate
{
	using namespace UE::Audio::EditorScripting;

	USubsonicEditorSubsystem* GetSubsonicEditorSubsystem()
	{
		return GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>();
	}

	bool ValidateCollection(const TCHAR* FunctionName, const USubsonicEventCollection* Collection, EAssetAccess Access)
	{
		if (!Collection)
		{
			RaiseError(FunctionName, TEXT("Collection must not be null"));
			return false;
		}

		return Access == EAssetAccess::Write ? CheckCanWriteAsset(FunctionName, Collection) : CheckCanReadAsset(FunctionName, Collection);
	}

	bool ValidateEventName(const TCHAR* FunctionName, const TCHAR* ArgumentName, FName EventName)
	{
		if (EventName.IsNone())
		{
			RaiseError(FunctionName, FString::Printf(TEXT("%s must not be None"), ArgumentName));
			return false;
		}
		return true;
	}

	Core::FEventHandle MakeEventHandle(const USubsonicEventCollection& Collection, FName EventName)
	{
		return Core::FEventHandle { .Collection = Collection.GetHandle(), .EventName = EventName };
	}

	bool IsDefinedByAny(TConstArrayView<const Core::FSubsonicEventCollectionDefinition*> Ancestors, FName EventName)
	{
		for (const Core::FSubsonicEventCollectionDefinition* Ancestor : Ancestors)
		{
			if (Ancestor->FindEvent(EventName))
			{
				return true;
			}
		}
		return false;
	}

	void RaiseMissingEventError(const TCHAR* FunctionName, const USubsonicEventCollection& Collection, FName EventName)
	{
		RaiseError(FunctionName, FString::Printf(TEXT("'%s' has no event '%s' (see DescribeEventCollection)"), *ToDisplayPath(&Collection), *EventName.ToString()));
	}

	void RaiseInheritedEventError(const TCHAR* FunctionName, const USubsonicEventCollection& Collection, FName EventName)
	{
		const UObject* Source = Collection.GetDefinition().FindEffectiveEventSourceObject(EventName);
		RaiseError(FunctionName, FString::Printf(TEXT("event '%s' is inherited from '%s'; call OverrideInheritedEvent to edit it in '%s'"),
			*EventName.ToString(), *ToDisplayPath(Source), *ToDisplayPath(&Collection)));
	}

	// Returns the event Collection defines itself, raising when it is inherited or missing.
	Core::FSubsonicEvent* FindLocalEvent(const TCHAR* FunctionName, USubsonicEventCollection& Collection, FName EventName)
	{
		Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetMutableDefinition();
		Core::FSubsonicEvent* Event = Definition.FindMutableEvent(MakeEventHandle(Collection, EventName));
		if (Event)
		{
			return Event;
		}

		if (Definition.FindEffectiveEvent(EventName))
		{
			RaiseInheritedEventError(FunctionName, Collection, EventName);
		}
		else
		{
			RaiseMissingEventError(FunctionName, Collection, EventName);
		}
		return nullptr;
	}

	void RaiseIndexError(const TCHAR* FunctionName, const TCHAR* ArgumentName, int32 Index, FName EventName, int32 MaxIndex)
	{
		if (MaxIndex < 0)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("%s %d is out of range; event '%s' has no actions"), ArgumentName, Index, *EventName.ToString()));
			return;
		}
		RaiseError(FunctionName, FString::Printf(TEXT("%s %d is out of range for event '%s'; it must be from 0 to %d"), ArgumentName, Index, *EventName.ToString(), MaxIndex));
	}

	bool ValidateActionIndex(const TCHAR* FunctionName, const Core::FSubsonicEvent& Event, FName EventName, int32 ActionIndex)
	{
		const int32 NumActions = Event.GetActionCollection().Num();
		if (!Event.GetActionCollection().IsValidIndex(ActionIndex))
		{
			RaiseIndexError(FunctionName, TEXT("ActionIndex"), ActionIndex, EventName, NumActions - 1);
			return false;
		}
		return true;
	}

	bool ValidateActionLoaded(const TCHAR* FunctionName, const Core::FSubsonicEvent& Event, FName EventName, int32 ActionIndex)
	{
		const Core::FSubsonicEventActionDefinition& ActionDefinition = Event.GetActionCollection()[ActionIndex];
		const UScriptStruct* ActionType = ActionDefinition.GetAction().GetScriptStruct();
		if (!ActionType)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("action %d of event '%s' failed to load, as its type no longer exists; replace it with SetAction or remove it with RemoveAction"),
				ActionIndex, *EventName.ToString()));
			return false;
		}
		return true;
	}

	// CurrentType is the type being replaced, which may stay even when the Add Action menu hides it.
	bool ValidateActionType(const TCHAR* FunctionName, const UScriptStruct* ActionType, const UScriptStruct* CurrentType = nullptr)
	{
		if (!ActionType || !ActionType->IsChildOf(Core::FSubsonicEventActionBase::StaticStruct()))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' is not a Subsonic action type (see GetActionTypes)"), *GetNameSafe(ActionType)));
			return false;
		}

		if (ActionType != CurrentType && !Editor::SelectActionMenu::IsListed(*ActionType))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' can't be added to an event (see GetActionTypes)"), *ActionType->GetName()));
			return false;
		}
		return true;
	}

	// One undoable edit. Child collections hold copies of the values they inherit, so they are refreshed in the same transaction.
	void TransactCollection(USubsonicEventCollection& Collection, const FText& Description, TFunctionRef<void(Core::FSubsonicEventCollectionDefinition&)> Edit)
	{
		USubsonicEditorSubsystem* EditorSubsystem = GetSubsonicEditorSubsystem();
		if (EditorSubsystem)
		{
			EditorSubsystem->BeginCollectionEdit(Collection);
		}

		{
			const FScopedTransaction Transaction(Description);

			// The editor makes every collection it opens transactional; a script may edit one no editor has opened.
			Collection.SetFlags(RF_Transactional);
			Collection.Modify();
			const FName TaggedPreviewEventBefore = Editor::EventCollectionEdits::GetTaggedBrowserPreviewEvent(Collection.GetDefinition());
			Edit(Collection.GetMutableDefinition());

			// Tells the Content Browser when the preview event it shows changes.
			if (Editor::EventCollectionEdits::GetTaggedBrowserPreviewEvent(Collection.GetDefinition()) != TaggedPreviewEventBefore)
			{
				Editor::EventCollectionEdits::UpdateBrowserPreviewTag(Collection);
			}

			// An edit that adds, removes or retypes actions changes which audio handles the collection declares.
			Collection.GetMutableDefinition().SyncAudioHandles();
			Collection.PropagateChangeToLoadedDescendants();
			Collection.PostEditChange();
		}

		if (!EditorSubsystem)
		{
			return;
		}
		EditorSubsystem->EndCollectionEdit(Collection);

		// The registry lists saved collections, which the event pickers offer.
		if (Collection.IsAsset())
		{
			EditorSubsystem->UpdateCollection(Collection);
		}
		EditorSubsystem->GetOnCollectionEditedDelegate().Broadcast(Collection);
	}

	// Removes stale bindings without prompting, logging each, and returns them.
	Core::BindingUtils::FStaleBindingsMap RemoveAndLogStaleBindings(const USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition)
	{
		Definition.SyncAudioHandles();
		const TMap<FName, TArray<Core::BindingUtils::FStalePropertyHandle>> StaleBindings = Core::BindingUtils::FindStaleBindings(Definition, Collection.GetHandle());
		for (const TPair<FName, TArray<Core::BindingUtils::FStalePropertyHandle>>& Pair : StaleBindings)
		{
			for (const Core::BindingUtils::FStalePropertyHandle& Entry : Pair.Value)
			{
				UE_LOGF(LogSubsonic, Warning, "Subsonic: removed the binding from property '%ls' of action index %d in event '%ls' ('%ls') to parameter '%ls': the parameter can't drive that property, or the property no longer exists.",
					*Entry.Property.ToString(), Entry.Action.Index, *Entry.Action.Event.EventName.ToString(), *ToDisplayPath(&Collection), *Pair.Key.ToString());
			}
		}
		Definition.RemoveStaleBindings(Collection.GetHandle(), false /* bPromptRemoval */);
		return StaleBindings;
	}

	// Lets the action react to the edit, then drops bindings the edit left without a target and rebinds the rest.
	void FinishActionEdit(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, const Core::FActionHandle& ActionHandle)
	{
		// As a card edit does: the hook sees the action with its bound values in place, and a change it reports gets another pass.
		RemoveAndLogStaleBindings(Collection, Definition);
		Definition.BindAllParameters();

		Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
		Core::FSubsonicEventActionBase* Action = ActionDefinition->GetMutableActionBase();
		const bool bHookChangedAction = Action && Action->OnPostEditChange(ActionHandle, false /* bInIsInteractive */, &Collection);
		if (bHookChangedAction)
		{
			RemoveAndLogStaleBindings(Collection, Definition);
			Definition.BindAllParameters();
		}

		// Only the edited action reaches the audition.
		PushActionToOpenAudition(Collection, ActionHandle);
	}

	// A local audio handle entry's type, tags and description, kept across an edit that frees its name.
	struct FFreedAudioHandle
	{
		const UScriptStruct* Type = nullptr;
		Core::FDataStoreHandle Value;
	};

	void RecordAudioHandle(const Core::FSubsonicEventCollectionDefinition& Definition, FName Name, TMap<FName, FFreedAudioHandle>& OutHandles)
	{
		const FSubsonicParameterStore& Parameters = Definition.GetParameters();
		const FPropertyBagPropertyDesc* Desc = Name.IsNone() ? nullptr : Parameters.FindPropertyDescByName(Name);
		const Core::FDataStoreHandle* Value = Desc ? Core::DataStoreNames::FindAudioHandle(Parameters, *Desc) : nullptr;
		if (Value)
		{
			OutHandles.Add(Name, { .Type = Core::DataStoreNames::GetAudioHandleType(*Desc), .Value = *Value });
		}
	}

	// Gives each handle that came back under its name and type the tags and description it had.
	void RestoreAudioHandles(Core::FSubsonicEventCollectionDefinition& Definition, const TMap<FName, FFreedAudioHandle>& Handles)
	{
		FSubsonicParameterStore& Parameters = Definition.GetMutableParameters();
		uint8* BagMemory = Parameters.GetParameters().GetMutableValue().GetMemory();
		for (const TPair<FName, FFreedAudioHandle>& Handle : Handles)
		{
			const FPropertyBagPropertyDesc* Desc = Parameters.FindPropertyDescByName(Handle.Key);
			const bool bIsSameType = Desc && Desc->CachedProperty && Core::DataStoreNames::GetAudioHandleType(*Desc) == Handle.Value.Type;
			if (BagMemory && bIsSameType)
			{
				Core::FDataStoreHandle* Value = Desc->CachedProperty->ContainerPtrToValuePtr<Core::FDataStoreHandle>(BagMemory);
				Value->Tags = Handle.Value.Value.Tags;
				Value->Description = Handle.Value.Value.Description;
			}
		}
	}

	TInstancedStruct<Core::FSubsonicEventActionBase> MakeAction(const UScriptStruct& ActionType, const uint8* Memory)
	{
		TInstancedStruct<Core::FSubsonicEventActionBase> Action;
		Action.InitializeAsScriptStruct(&ActionType, Memory);
		return Action;
	}

	bool IsEditableProperty(const FProperty& Property)
	{
		const bool bIsEditable = Property.HasAnyPropertyFlags(CPF_Edit) && !Property.HasAnyPropertyFlags(CPF_Deprecated | CPF_Transient);
		const EPropertyAccessResultFlags GetAccess = PropertyAccessUtil::CanGetPropertyValue(&Property);
		return bIsEditable && !EnumHasAnyFlags(GetAccess, EPropertyAccessResultFlags::PermissionDenied);
	}

	ESubsonicParameterLevel ToParameterLevel(Editor::BindingMenu::EParameterLevel Level)
	{
		switch (Level)
		{
			case Editor::BindingMenu::EParameterLevel::Event:
				return ESubsonicParameterLevel::Event;
			case Editor::BindingMenu::EParameterLevel::Collection:
				return ESubsonicParameterLevel::Collection;
			case Editor::BindingMenu::EParameterLevel::None:
				return ESubsonicParameterLevel::None;
		}
		return ESubsonicParameterLevel::None;
	}

	// Describes an action of the event EventName, local or inherited, of Definition.
	FSubsonicActionDescription DescribeAction(const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName, const Core::FSubsonicEventActionDefinition& ActionDefinition)
	{
		FSubsonicActionDescription Description;
		Description.bIsEnabled = ActionDefinition.IsEnabled();

		const TInstancedStruct<Core::FSubsonicEventActionBase>& Action = ActionDefinition.GetAction();
		const UScriptStruct* ActionType = Action.GetScriptStruct();
		if (!ActionType)
		{
			Description.bFailedToLoad = true;
			return Description;
		}

		Description.Type = const_cast<UScriptStruct*>(ActionType);
		Description.DisplayName = ActionType->GetDisplayNameText();
		const uint8* Memory = Action.GetMemory();
		for (TFieldIterator<FProperty> It(ActionType); It; ++It)
		{
			const FProperty* Property = *It;

			// A handle member's value is never read; AudioHandles reports its handle.
			const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
			const bool bIsAudioHandle = StructProperty && StructProperty->Struct->IsChildOf(Core::FDataStoreHandle::StaticStruct());
			if (IsEditableProperty(*Property) && !bIsAudioHandle)
			{
				FString Value;
				Property->ExportText_InContainer(0, Value, Memory, Memory, nullptr, PPF_None);
				Description.Properties.Add(Property->GetFName(), MoveTemp(Value));
			}
		}

		const TArray<Editor::AudioHandleTypes::FAudioHandleSlot> HandleSlots = Editor::AudioHandleTypes::FindUsedAudioHandleSlots(*ActionType, Action.Get());
		for (const Editor::AudioHandleTypes::FAudioHandleSlot& Slot : HandleSlots)
		{
			FSubsonicAudioHandleSlotDescription& SlotDescription = Description.AudioHandles.AddDefaulted_GetRef();
			SlotDescription.MemberPath = Slot.MemberPath;
			SlotDescription.HandleType = const_cast<UScriptStruct*>(Slot.HandleType);
			SlotDescription.HandleName = Action.Get().GetAudioHandleName(Slot.MemberPath);
		}

		// A handle member binds by its handle's name, which AudioHandles reports.
		for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.Get().GetBindings())
		{
			for (const FName PropertyPath : Binding.Value.Properties)
			{
				const bool bIsHandleSlot = HandleSlots.ContainsByPredicate([PropertyPath](const Editor::AudioHandleTypes::FAudioHandleSlot& Slot) { return Slot.MemberPath == PropertyPath; });
				if (bIsHandleSlot)
				{
					continue;
				}

				Description.Bindings.Add(PropertyPath, Binding.Key);

				// The level that holds the bound parameter, resolved against the bound property.
				const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(Memory, ActionType, PropertyPath);
				const Editor::BindingMenu::EParameterLevel Level = Resolved.Property
					? Editor::BindingMenu::FindParameterLevel(Definition, EventName, Binding.Key, Resolved.Property)
					: Editor::BindingMenu::EParameterLevel::None;
				Description.BindingLevels.Add(PropertyPath, ToParameterLevel(Level));
			}
		}

		DescribeInstancedMix(ActionDefinition, Description);
		return Description;
	}

	bool IsAudioHandleType(const UScriptStruct* Struct)
	{
		return Struct && Struct->IsChildOf(Core::FDataStoreHandle::StaticStruct());
	}

	// The paths Path passes through: "A", "A.B" and "A.B[0]" for "A.B[0].C".
	TArray<FString> GetEnclosingPaths(const FString& Path)
	{
		TArray<FString> EnclosingPaths;
		for (int32 Index = 0; Index < Path.Len(); ++Index)
		{
			const TCHAR Character = Path[Index];
			if (Character == TEXT('.') || Character == TEXT('['))
			{
				EnclosingPaths.Add(Path.Left(Index));
			}
		}
		return EnclosingPaths;
	}

	// Whether every array index in Path is spelled as bindings spell it, "[N]" with no spaces or leading zeros and followed by
	// a '.' or the end, as no property holds an array of arrays, so a bound path can't be reached under another spelling.
	bool HasCanonicalIndices(const FString& Path)
	{
		int32 OpenIndex = INDEX_NONE;
		for (int32 Index = 0; Index < Path.Len(); ++Index)
		{
			const TCHAR Character = Path[Index];
			if (Character == TEXT('['))
			{
				if (OpenIndex != INDEX_NONE)
				{
					return false;
				}
				OpenIndex = Index;
			}
			else if (Character == TEXT(']'))
			{
				const int32 NumDigits = Index - OpenIndex - 1;
				constexpr int32 MaxIndexDigits = 9;
				const bool bIsLast = Index + 1 == Path.Len();
				const bool bIsFollowedBySeparator = !bIsLast && Path[Index + 1] == TEXT('.');
				if (OpenIndex == INDEX_NONE || NumDigits == 0 || NumDigits > MaxIndexDigits || (NumDigits > 1 && Path[OpenIndex + 1] == TEXT('0')) || !(bIsLast || bIsFollowedBySeparator))
				{
					return false;
				}
				OpenIndex = INDEX_NONE;
			}
			else if (OpenIndex != INDEX_NONE && !FChar::IsDigit(Character))
			{
				return false;
			}
		}
		return OpenIndex == INDEX_NONE;
	}

	bool IsWithinPath(const FString& Path, const FString& OuterPath)
	{
		// Property lookup ignores case, so a differently cased path reaches the same property.
		if (!Path.StartsWith(OuterPath, ESearchCase::IgnoreCase))
		{
			return false;
		}
		if (Path.Len() == OuterPath.Len())
		{
			return true;
		}
		const TCHAR Separator = Path[OuterPath.Len()];
		return Separator == TEXT('.') || Separator == TEXT('[');
	}

	// Finds a binding that overlaps Path, which would overwrite the edit.
	bool FindOverlappingBinding(const Core::FSubsonicEventActionBase& Action, const FString& Path, FName& OutParameter, FString& OutBoundPath)
	{
		for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
		{
			for (const FName BoundPathName : Binding.Value.Properties)
			{
				const FString BoundPath = BoundPathName.ToString();
				if (IsWithinPath(Path, BoundPath) || IsWithinPath(BoundPath, Path))
				{
					OutParameter = Binding.Key;
					OutBoundPath = BoundPath;
					return true;
				}
			}
		}
		return false;
	}

	bool IsGeneratorSourceContext(const UScriptStruct* Struct)
	{
		return Struct && (Struct == FGeneratorSourceContext::StaticStruct() || Struct == FGeneratorSourcePlayContext::StaticStruct());
	}

	bool IsSoundContainer(const UScriptStruct* Struct)
	{
		return Struct && Struct->IsChildOf(FSoundContainer::StaticStruct());
	}

	const UScriptStruct* GetStructType(const FProperty* Property)
	{
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		return StructProperty ? StructProperty->Struct.Get() : nullptr;
	}

	// Whether writing a value of Struct whole would replace what decides which sound plays.
	bool HoldsSoundChoice(const UScriptStruct& Struct, TSet<const UScriptStruct*>& VisitedStructs)
	{
		if (IsSoundContainer(&Struct) || Struct.IsChildOf(FSoundContainerEntry::StaticStruct()) || IsGeneratorSourceContext(&Struct))
		{
			return true;
		}

		bool bIsAlreadyVisited = false;
		VisitedStructs.Add(&Struct, &bIsAlreadyVisited);
		if (bIsAlreadyVisited)
		{
			return false;
		}

		for (TFieldIterator<FProperty> It(&Struct); It; ++It)
		{
			const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(*It);
			const FProperty* ElementProperty = ArrayProperty ? ArrayProperty->Inner : *It;
			const UScriptStruct* MemberStruct = GetStructType(ElementProperty);
			if (MemberStruct && HoldsSoundChoice(*MemberStruct, VisitedStructs))
			{
				return true;
			}
		}
		return false;
	}

	// The segment of Path that follows EnclosingPath: "Sound" for "Context" in "Context.Sound.X".
	FString GetNextSegment(const FString& Path, const FString& EnclosingPath)
	{
		const int32 SegmentStart = EnclosingPath.Len() + 1;
		int32 SegmentEnd = SegmentStart;
		while (SegmentEnd < Path.Len() && Path[SegmentEnd] != TEXT('.') && Path[SegmentEnd] != TEXT('['))
		{
			++SegmentEnd;
		}
		return Path.Mid(SegmentStart, SegmentEnd - SegmentStart);
	}

	// Whether what follows a container's SoundData only reaches an entry's playback values: "[N].EntryData", then the
	// end or a member.
	bool IsEntryDataPath(const FString& PathAfterSoundData)
	{
		static const FString EntryDataSegment = FString(TEXT(".")) + GET_MEMBER_NAME_STRING_CHECKED(FSoundContainerEntry, EntryData);
		int32 CloseBracketIndex = INDEX_NONE;
		if (!PathAfterSoundData.StartsWith(TEXT("[")) || !PathAfterSoundData.FindChar(TEXT(']'), CloseBracketIndex))
		{
			return false;
		}

		const FString PathAfterIndex = PathAfterSoundData.Mid(CloseBracketIndex + 1);
		return PathAfterIndex == EntryDataSegment || PathAfterIndex.StartsWith(EntryDataSegment + TEXT("."));
	}

	// Whether writing Path changes which sound plays: a container's mode or entries other than their playback values, or the
	// Sound of a Generator Source context that is not a play's (see ChangesSoundKind for a play's). The editor changes those
	// only through pickers that also conform the sounds and prune parameters.
	bool ChangesSound(const FString& Path, const FString& EnclosingPath, const FProperty* EnclosingProperty)
	{
		static const FString ModeName = GET_MEMBER_NAME_STRING_CHECKED(FSoundContainer, Mode);
		static const FString SoundDataName = GET_MEMBER_NAME_STRING_CHECKED(FSoundContainer, SoundData);
		static const FString SoundName = GET_MEMBER_NAME_STRING_CHECKED(FGeneratorSourceContext, Sound);

		const UScriptStruct* EnclosingStruct = GetStructType(EnclosingProperty);
		const FString NextSegment = GetNextSegment(Path, EnclosingPath);
		if (IsSoundContainer(EnclosingStruct))
		{
			if (NextSegment.Equals(SoundDataName, ESearchCase::IgnoreCase))
			{
				const FString PathAfterSoundData = Path.Mid(EnclosingPath.Len() + 1 + NextSegment.Len());
				return !IsEntryDataPath(PathAfterSoundData);
			}
			return NextSegment.Equals(ModeName, ESearchCase::IgnoreCase);
		}
		return EnclosingStruct == FGeneratorSourceContext::StaticStruct() && NextSegment.Equals(SoundName, ESearchCase::IgnoreCase);
	}

	// Whether writing Path of an action of ActionType switches the sound kind of a play that holds a MetaSound or a
	// container (see FSoundContainerConsumer::MetaSoundPath), or sets the MetaSound, which only the card's Source menu and
	// SetMetaSound do: Path is the MetaSound, or the member that holds the kind, as "Context.Sound" holds it, or a member
	// around that. Inside the container, ChangesSound applies.
	bool ChangesSoundKind(const UScriptStruct& ActionType, const FString& Path)
	{
		const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(ActionType);
		if (!Consumer || Consumer->MetaSoundPath.IsNone())
		{
			return false;
		}

		const FString MetaSoundPath = Consumer->MetaSoundPath.ToString();
		int32 KindPathEnd = INDEX_NONE;
		const FString KindPath = MetaSoundPath.FindLastChar(TEXT('.'), KindPathEnd) ? MetaSoundPath.Left(KindPathEnd) : MetaSoundPath;
		return IsWithinPath(Path, MetaSoundPath) || IsWithinPath(KindPath, Path);
	}

	// The index of the entry whose playback values Path writes, inside the container at EnclosingPath, or INDEX_NONE for any
	// other path.
	int32 FindEntryDataIndex(const FString& Path, const FString& EnclosingPath, const FProperty* EnclosingProperty)
	{
		static const FString SoundDataName = GET_MEMBER_NAME_STRING_CHECKED(FSoundContainer, SoundData);
		if (!IsSoundContainer(GetStructType(EnclosingProperty)))
		{
			return INDEX_NONE;
		}

		const FString NextSegment = GetNextSegment(Path, EnclosingPath);
		if (!NextSegment.Equals(SoundDataName, ESearchCase::IgnoreCase))
		{
			return INDEX_NONE;
		}

		const FString PathAfterSoundData = Path.Mid(EnclosingPath.Len() + 1 + NextSegment.Len());
		int32 CloseBracketIndex = INDEX_NONE;
		if (!IsEntryDataPath(PathAfterSoundData) || !PathAfterSoundData.FindChar(TEXT(']'), CloseBracketIndex))
		{
			return INDEX_NONE;
		}
		return FCString::Atoi(*PathAfterSoundData.Mid(1, CloseBracketIndex - 1));
	}

	void RaiseSoundEditError(const TCHAR* FunctionName, const FString& Path)
	{
		RaiseError(FunctionName, FString::Printf(TEXT("'%s' changes which sound plays; SetMetaSound sets a Play Source's or Play Sound's MetaSound, SetContainerSound its Single mode wave, AddContainerSounds and RemoveContainerSound a selector's waves, SetContainerSoundMode the mode, and the Event Collection Editor does the rest"), *Path));
	}

	// Events, collection parameters and audio objects share one namespace, as the editor's event rename enforces.
	bool ValidateEventNameIsFree(const TCHAR* FunctionName, const Core::FSubsonicEventCollectionDefinition& Definition, FName EventName)
	{
		const Core::CollectionUtilities::FNameInUse Use = Core::CollectionUtilities::FindParameterInUse(Definition, EventName);
		if (Use.IsSet())
		{
			const FString UseText = Core::CollectionUtilities::DescribeNameInUse(Use).ToString();
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' is already %s; events, collection parameters and audio objects need different names"), *EventName.ToString(), *UseText));
			return false;
		}
		return true;
	}

	// Whether the details panel edits Property. A property bag entry or a container's element has no flags of its own, and
	// follows the member that holds it.
	bool IsEditableInEditor(const FProperty& Property)
	{
		if (Property.HasAnyPropertyFlags(CPF_EditConst))
		{
			return false;
		}

		const UStruct* OwnerStruct = Property.GetOwner<UStruct>();
		const bool bIsDeclaredMember = OwnerStruct && !OwnerStruct->IsA<UPropertyBag>();
		return !bIsDeclaredMember || Property.HasAnyPropertyFlags(CPF_Edit);
	}

	// The property whose metadata governs Property: the container for an element, which carries no metadata of its own.
	const FProperty& GetMetadataProperty(const FProperty& Property)
	{
		const FProperty* ContainerProperty = Property.GetOwner<FProperty>();
		return ContainerProperty ? *ContainerProperty : Property;
	}

	// Runs Validate on each element of the array Property, with the element it replaces when OldAddress holds the array
	// as it was.
	bool ValidateArrayElements(const FArrayProperty& ArrayProperty, const void* Address, const void* OldAddress, const FString& Path, TFunctionRef<bool(const FProperty&, const void*, const void*, const FString&)> Validate)
	{
		FScriptArrayHelper ArrayHelper(&ArrayProperty, Address);
		const int32 OldNum = OldAddress ? FScriptArrayHelper(&ArrayProperty, OldAddress).Num() : 0;
		for (int32 Index = 0; Index < ArrayHelper.Num(); ++Index)
		{
			const void* OldElement = Index < OldNum ? FScriptArrayHelper(&ArrayProperty, OldAddress).GetRawPtr(Index) : nullptr;
			const FString ElementPath = FString::Printf(TEXT("%s[%d]"), *Path, Index);
			if (!Validate(*ArrayProperty.Inner, ArrayHelper.GetRawPtr(Index), OldElement, ElementPath))
			{
				return false;
			}
		}
		return true;
	}

	// The struct a struct property's value holds and its memory, unwrapping an instanced struct. Null for anything else.
	const UScriptStruct* GetStructValue(const FProperty& Property, const void* Address, const void*& OutMemory)
	{
		OutMemory = Address;
		const UScriptStruct* Struct = GetStructType(&Property);
		if (Struct == TBaseStructure<FInstancedStruct>::Get())
		{
			const FInstancedStruct* InstancedStruct = static_cast<const FInstancedStruct*>(Address);
			Struct = InstancedStruct->GetScriptStruct();
			OutMemory = InstancedStruct->GetMemory();
		}
		return Struct;
	}

	// An instanced struct the details panel edits picks only from its BaseStruct's children, leaves out the base itself
	// under ExcludeBaseStruct, and can't be cleared under NoClear; a script import must keep to the same choices. Struct
	// members and array elements are checked too, as importing a whole value sets them all.
	bool ValidateInstancedStructType(const TCHAR* FunctionName, const FProperty& Property, const void* Address, const FString& Path)
	{
		static const FName BaseStructName = "BaseStruct";
		static const FName ExcludeBaseStructName = "ExcludeBaseStruct";

		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property);
		if (ArrayProperty)
		{
			return ValidateArrayElements(*ArrayProperty, Address, nullptr, Path, [FunctionName](const FProperty& Element, const void* ElementAddress, const void*, const FString& ElementPath)
			{
				return ValidateInstancedStructType(FunctionName, Element, ElementAddress, ElementPath);
			});
		}

		const bool bIsInstancedStruct = GetStructType(&Property) == TBaseStructure<FInstancedStruct>::Get();
		if (bIsInstancedStruct)
		{
			const FProperty& MetadataProperty = GetMetadataProperty(Property);
			const FInstancedStruct* InstancedStruct = static_cast<const FInstancedStruct*>(Address);
			const UScriptStruct* ValueStruct = InstancedStruct->GetScriptStruct();
			if (!ValueStruct && MetadataProperty.HasAnyPropertyFlags(CPF_NoClear))
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' can't be cleared; set it to one of its kinds (see the exported value in DescribeEventCollection)"), *Path));
				return false;
			}

			const FString& BaseStructPath = MetadataProperty.GetMetaData(BaseStructName);
			const UScriptStruct* BaseStruct = BaseStructPath.IsEmpty() ? nullptr : FindObject<UScriptStruct>(nullptr, *BaseStructPath);
			if (ValueStruct && BaseStruct)
			{
				const FString BaseName = BaseStruct->GetDisplayNameText().ToString();
				if (!ValueStruct->IsChildOf(BaseStruct))
				{
					RaiseError(FunctionName, FString::Printf(TEXT("'%s' must hold a %s, not a %s"), *Path, *BaseName, *ValueStruct->GetDisplayNameText().ToString()));
					return false;
				}

				if (ValueStruct == BaseStruct && MetadataProperty.HasMetaData(ExcludeBaseStructName))
				{
					RaiseError(FunctionName, FString::Printf(TEXT("'%s' must hold a kind of %s, not %s itself"), *Path, *BaseName, *BaseName));
					return false;
				}
			}
		}

		const void* StructMemory = nullptr;
		const UScriptStruct* Struct = GetStructValue(Property, Address, StructMemory);
		if (!Struct)
		{
			return true;
		}

		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			const FString MemberPath = FString::Printf(TEXT("%s.%s"), *Path, *It->GetName());
			if (!ValidateInstancedStructType(FunctionName, **It, It->ContainerPtrToValuePtr<void>(StructMemory), MemberPath))
			{
				return false;
			}
		}
		return true;
	}

	// The editor's details panel keeps a number within its ClampMin and ClampMax, so a script must too. A struct or array
	// value is checked member by member, skipping what the import left as it was (OldAddress, when known).
	bool ValidateClampedValue(const TCHAR* FunctionName, const FProperty& Property, const void* Address, const void* OldAddress, const FString& Path)
	{
		static const FName ClampMinName = "ClampMin";
		static const FName ClampMaxName = "ClampMax";

		if (OldAddress && Property.Identical(OldAddress, Address))
		{
			return true;
		}

		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property);
		if (ArrayProperty)
		{
			return ValidateArrayElements(*ArrayProperty, Address, OldAddress, Path, [FunctionName](const FProperty& Element, const void* ElementAddress, const void* OldElementAddress, const FString& ElementPath)
			{
				return ValidateClampedValue(FunctionName, Element, ElementAddress, OldElementAddress, ElementPath);
			});
		}

		const void* StructMemory = nullptr;
		const UScriptStruct* Struct = GetStructValue(Property, Address, StructMemory);
		if (Struct)
		{
			const void* OldStructMemory = nullptr;
			const UScriptStruct* OldStruct = OldAddress ? GetStructValue(Property, OldAddress, OldStructMemory) : nullptr;
			const bool bHasOldMembers = OldStruct == Struct;
			for (TFieldIterator<FProperty> It(Struct); It; ++It)
			{
				const void* OldMember = bHasOldMembers ? It->ContainerPtrToValuePtr<void>(OldStructMemory) : nullptr;
				const FString MemberPath = FString::Printf(TEXT("%s.%s"), *Path, *It->GetName());
				if (!ValidateClampedValue(FunctionName, **It, It->ContainerPtrToValuePtr<void>(StructMemory), OldMember, MemberPath))
				{
					return false;
				}
			}
			return true;
		}

		const FNumericProperty* NumericProperty = CastField<FNumericProperty>(&Property);
		if (!NumericProperty || NumericProperty->IsEnum())
		{
			return true;
		}

		const double Value = NumericProperty->IsFloatingPoint()
			? NumericProperty->GetFloatingPointPropertyValue(Address)
			: static_cast<double>(NumericProperty->GetSignedIntPropertyValue(Address));

		const FProperty& MetadataProperty = GetMetadataProperty(Property);
		if (MetadataProperty.HasMetaData(ClampMinName))
		{
			const FString& MinText = MetadataProperty.GetMetaData(ClampMinName);
			const double Min = FCString::Atod(*MinText);
			if (Value < Min)
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' must be at least %s"), *Path, *MinText));
				return false;
			}
		}

		if (MetadataProperty.HasMetaData(ClampMaxName))
		{
			const FString& MaxText = MetadataProperty.GetMetaData(ClampMaxName);
			const double Max = FCString::Atod(*MaxText);
			if (Value > Max)
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' must be at most %s"), *Path, *MaxText));
				return false;
			}
		}
		return true;
	}

	// The members of a struct or instanced struct value, each with the member it replaces when OldAddress holds a value of
	// the same type. False when Validate fails on any.
	bool ValidateStructMembers(const FProperty& Property, const void* Address, const void* OldAddress, const FString& Path, TFunctionRef<bool(const FProperty&, const void*, const void*, const FString&)> Validate)
	{
		const void* StructMemory = nullptr;
		const UScriptStruct* Struct = GetStructValue(Property, Address, StructMemory);
		if (!Struct)
		{
			return true;
		}

		const void* OldStructMemory = nullptr;
		const UScriptStruct* OldStruct = OldAddress ? GetStructValue(Property, OldAddress, OldStructMemory) : nullptr;
		const bool bHasOldMembers = OldStruct == Struct;
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			const void* OldMember = bHasOldMembers ? It->ContainerPtrToValuePtr<void>(OldStructMemory) : nullptr;
			const FString MemberPath = FString::Printf(TEXT("%s.%s"), *Path, *It->GetName());
			if (!Validate(**It, It->ContainerPtrToValuePtr<void>(StructMemory), OldMember, MemberPath))
			{
				return false;
			}
		}
		return true;
	}

	// Importing a whole value sets members the details panel never edits; refuse when it changes one.
	bool ValidateUneditableMembersUnchanged(const TCHAR* FunctionName, const FProperty& Property, const void* Address, const void* OldAddress, const FString& Path)
	{
		if (!OldAddress || Property.Identical(OldAddress, Address))
		{
			return true;
		}

		if (!IsEditableInEditor(Property))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' is read-only"), *Path));
			return false;
		}

		const auto Recurse = [FunctionName](const FProperty& Member, const void* MemberAddress, const void* OldMemberAddress, const FString& MemberPath)
		{
			return ValidateUneditableMembersUnchanged(FunctionName, Member, MemberAddress, OldMemberAddress, MemberPath);
		};
		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property);
		if (ArrayProperty)
		{
			return ValidateArrayElements(*ArrayProperty, Address, OldAddress, Path, Recurse);
		}
		return ValidateStructMembers(Property, Address, OldAddress, Path, Recurse);
	}

	// A script may only point an action at assets the user can read, as the editor's asset pickers only offer those. Values
	// left as they were (OldAddress, when known) aren't checked.
	bool ValidateReferencedAssetsReadable(const TCHAR* FunctionName, const FProperty& Property, const void* Address, const void* OldAddress, const FString& Path)
	{
		if (OldAddress && Property.Identical(OldAddress, Address))
		{
			return true;
		}

		const FSoftObjectProperty* SoftObjectProperty = CastField<FSoftObjectProperty>(&Property);
		if (SoftObjectProperty)
		{
			// Loaded, so a path imported as text is checked too.
			const UObject* Asset = SoftObjectProperty->GetPropertyValue(Address).LoadSynchronous();
			return !Asset || CheckCanReadAsset(FunctionName, Asset);
		}

		const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(&Property);
		if (ObjectProperty)
		{
			const UObject* Asset = ObjectProperty->GetObjectPropertyValue(Address);
			return !Asset || CheckCanReadAsset(FunctionName, Asset);
		}

		const FInterfaceProperty* InterfaceProperty = CastField<FInterfaceProperty>(&Property);
		if (InterfaceProperty)
		{
			const UObject* Asset = InterfaceProperty->GetPropertyValue(Address).GetObject();
			return !Asset || CheckCanReadAsset(FunctionName, Asset);
		}

		const auto Recurse = [FunctionName](const FProperty& Member, const void* MemberAddress, const void* OldMemberAddress, const FString& MemberPath)
		{
			return ValidateReferencedAssetsReadable(FunctionName, Member, MemberAddress, OldMemberAddress, MemberPath);
		};

		// Set and map elements have no stable order to pair with the old value, so each is checked.
		const FSetProperty* SetProperty = CastField<FSetProperty>(&Property);
		if (SetProperty)
		{
			FScriptSetHelper SetHelper(SetProperty, Address);
			for (FScriptSetHelper::FIterator It(SetHelper); It; ++It)
			{
				if (!Recurse(*SetProperty->ElementProp, SetHelper.GetElementPtr(It), nullptr, Path))
				{
					return false;
				}
			}
			return true;
		}

		const FMapProperty* MapProperty = CastField<FMapProperty>(&Property);
		if (MapProperty)
		{
			FScriptMapHelper MapHelper(MapProperty, Address);
			for (FScriptMapHelper::FIterator It(MapHelper); It; ++It)
			{
				if (!Recurse(*MapProperty->KeyProp, MapHelper.GetKeyPtr(It), nullptr, Path))
				{
					return false;
				}
				if (!Recurse(*MapProperty->ValueProp, MapHelper.GetValuePtr(It), nullptr, Path))
				{
					return false;
				}
			}
			return true;
		}

		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property);
		if (ArrayProperty)
		{
			return ValidateArrayElements(*ArrayProperty, Address, OldAddress, Path, Recurse);
		}
		return ValidateStructMembers(Property, Address, OldAddress, Path, Recurse);
	}

	// Whether the value at Address holds an instanced subobject, which must belong to one action of one collection.
	bool HoldsInstancedObject(const FProperty& Property, const void* Address)
	{
		if (Property.HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference))
		{
			return true;
		}

		const UScriptStruct* Struct = GetStructType(&Property);
		const void* StructMemory = Address;
		if (Struct == TBaseStructure<FInstancedStruct>::Get())
		{
			const FInstancedStruct* InstancedStruct = static_cast<const FInstancedStruct*>(Address);
			Struct = InstancedStruct->GetScriptStruct();
			StructMemory = InstancedStruct->GetMemory();
		}
		if (!Struct)
		{
			return false;
		}

		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			if (HoldsInstancedObject(**It, It->ContainerPtrToValuePtr<void>(StructMemory)))
			{
				return true;
			}
		}
		return false;
	}

	FString JoinEditablePropertyNames(const UScriptStruct& ActionType)
	{
		TArray<FString> Names;
		for (TFieldIterator<FProperty> It(&ActionType); It; ++It)
		{
			if (IsEditableProperty(**It))
			{
				Names.Add(It->GetName());
			}
		}
		return FString::Join(Names, TEXT(", "));
	}
}

namespace UE::Subsonic
{
	USubsonicEventCollection* USubsonicEventCollectionEditorSubsystem::CreateEventCollection(const FString& PackagePath, const FString& AssetName)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		FString InternalPackagePath;
		if (!CheckCanCreateAssetClass(TEXT("CreateEventCollection"), USubsonicEventCollection::StaticClass())
			|| !CheckCanCreateAsset(TEXT("CreateEventCollection"), PackagePath, AssetName, InternalPackagePath))
		{
			return nullptr;
		}

		// AssetTools opens a modal dialog for these, which a script can't answer.
		IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
		const FString PackageName = InternalPackagePath / AssetName;
		FText Reason;
		if (FEditorFileUtils::IsMapPackageAsset(PackageName) || !AssetTools.IsObjectPathAllowed(PackageName, &Reason))
		{
			const FString ReasonText = Reason.IsEmpty() ? TEXT("a map in that folder already has the name") : Reason.ToString();
			RaiseError(TEXT("CreateEventCollection"), FString::Printf(TEXT("can't create '%s': %s"), *ToDisplayPath(PackageName), *ReasonText));
			return nullptr;
		}

		UObject* Asset = AssetTools.CreateAsset(AssetName, InternalPackagePath, USubsonicEventCollection::StaticClass(), NewObject<Editor::USubsonicEventCollectionFactory>());
		USubsonicEventCollection* Collection = Cast<USubsonicEventCollection>(Asset);
		if (!Collection)
		{
			RaiseError(TEXT("CreateEventCollection"), FString::Printf(TEXT("failed to create a Subsonic Event Collection at '%s'"), *ToDisplayPath(InternalPackagePath / AssetName)));
		}
		return Collection;
	}

	FSubsonicEventCollectionDescription USubsonicEventCollectionEditorSubsystem::DescribeEventCollection(USubsonicEventCollection* Collection)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		FSubsonicEventCollectionDescription Description;
		if (!ValidateCollection(TEXT("DescribeEventCollection"), Collection, EAssetAccess::Read))
		{
			return Description;
		}

		Description.Asset = ToDisplayPath(Collection);

		const Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetDefinition();
		Definition.IterateReferencedCollectionObjects([&Description](UObject& Reference)
		{
			USubsonicEventCollection* Parent = Cast<USubsonicEventCollection>(&Reference);
			if (Parent)
			{
				Description.Parents.Add(Parent);
			}
		});

		DescribeCollectionParameters(*Collection, Description.Parameters);
		DescribeAudioHandles(*Collection, Description.AudioHandles);

		const Core::FSubsonicBrowserPreviewSettings& PreviewSettings = Definition.GetBrowserPreviewSettings();
		Description.BrowserPreviewEvent = PreviewSettings.EventName;
		Description.bBrowserPreviewTimeoutEnabled = PreviewSettings.bEnableTimeout;
		Description.BrowserPreviewTimeout = PreviewSettings.Timeout;

		const TArray<const Core::FSubsonicEventCollectionDefinition*> Ancestors = Definition.GetEffectiveAncestors();
		Definition.ForEachEffectiveEvent([&Description, &Definition, &Ancestors](FName EventName, const Core::FSubsonicEvent& Event, bool bIsInherited, const Core::FEventCollectionAncestorMetadata&)
		{
			FSubsonicEventDescription& EventDescription = Description.Events.AddDefaulted_GetRef();
			EventDescription.Name = EventName;
			EventDescription.bIsPublic = Event.GetAccess() == ESubsonicMemberAccess::Public;
			EventDescription.bIsInherited = bIsInherited;
			EventDescription.bIsOverridden = !bIsInherited && IsDefinedByAny(Ancestors, EventName);
			if (bIsInherited)
			{
				EventDescription.InheritedFrom = ToDisplayPath(Definition.FindEffectiveEventSourceObject(EventName));
			}
			EventDescription.Description = Event.GetDescription();
			DescribeEventParameters(Event, EventDescription.InheritedFrom, EventDescription.Parameters);

			for (const Core::FSubsonicEventActionDefinition& ActionDefinition : Event.GetActionCollection())
			{
				EventDescription.Actions.Add(DescribeAction(Definition, EventName, ActionDefinition));
			}
		});

		Description.Events.Sort([](const FSubsonicEventDescription& A, const FSubsonicEventDescription& B)
		{
			return A.Name.LexicalLess(B.Name);
		});
		return Description;
	}

	void USubsonicEventCollectionEditorSubsystem::AddEvent(USubsonicEventCollection* Collection, FName EventName)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("AddEvent"), Collection, EAssetAccess::Write) || !ValidateEventName(TEXT("AddEvent"), TEXT("EventName"), EventName))
		{
			return;
		}

		const Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetDefinition();
		if (Definition.ContainsEvent(EventName))
		{
			RaiseError(TEXT("AddEvent"), FString::Printf(TEXT("'%s' already has an event '%s'"), *ToDisplayPath(Collection), *EventName.ToString()));
			return;
		}

		if (Definition.FindEffectiveEvent(EventName))
		{
			RaiseInheritedEventError(TEXT("AddEvent"), *Collection, EventName);
			return;
		}

		if (!ValidateEventNameIsFree(TEXT("AddEvent"), Definition, EventName))
		{
			return;
		}

		TransactCollection(*Collection, LOCTEXT("AddEvent", "Add Subsonic Event"), [EventName](Core::FSubsonicEventCollectionDefinition& MutableDefinition)
		{
			MutableDefinition.AddEvent(EventName);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::RenameEvent(USubsonicEventCollection* Collection, FName EventName, FName NewEventName)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("RenameEvent"), Collection, EAssetAccess::Write)
			|| !FindLocalEvent(TEXT("RenameEvent"), *Collection, EventName)
			|| !ValidateEventName(TEXT("RenameEvent"), TEXT("NewEventName"), NewEventName))
		{
			return;
		}

		if (NewEventName == EventName)
		{
			return;
		}

		const Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetDefinition();
		if (Definition.ContainsEvent(NewEventName))
		{
			RaiseError(TEXT("RenameEvent"), FString::Printf(TEXT("'%s' already has an event '%s'"), *ToDisplayPath(Collection), *NewEventName.ToString()));
			return;
		}

		if (Definition.FindEffectiveEvent(NewEventName))
		{
			const UObject* Source = Definition.FindEffectiveEventSourceObject(NewEventName);
			RaiseError(TEXT("RenameEvent"), FString::Printf(TEXT("'%s' already inherits an event '%s' from '%s'"), *ToDisplayPath(Collection), *NewEventName.ToString(), *ToDisplayPath(Source)));
			return;
		}

		if (!ValidateEventNameIsFree(TEXT("RenameEvent"), Definition, NewEventName))
		{
			return;
		}

		TransactCollection(*Collection, LOCTEXT("RenameEvent", "Rename Subsonic Event"), [EventName, NewEventName](Core::FSubsonicEventCollectionDefinition& MutableDefinition)
		{
			// Auto-audition is keyed by name, so it moves with the event. Read first: once the event leaves, the name may
			// find a private inherited event, which reads false.
			const bool bAutoAudition = MutableDefinition.GetAutoAudition(EventName);

			// The actions move rather than copy, as FSubsonicEvent has no move constructor, so they keep their memory and an
			// open editor's selection finds them.
			TMap<FName, Core::FSubsonicEvent>& Events = MutableDefinition.GetMutableEvents();
			Core::FSubsonicEvent& RenamedEvent = Events.Add(NewEventName);
			Core::FSubsonicEvent& OriginalEvent = Events.FindChecked(EventName);
			TArray<Core::FSubsonicEventActionDefinition> Actions = MoveTemp(OriginalEvent.GetMutableActionCollection());
			RenamedEvent = OriginalEvent;
			RenamedEvent.GetMutableActionCollection() = MoveTemp(Actions);
			Events.Remove(EventName);

			MutableDefinition.SetAutoAudition(EventName, false);
			MutableDefinition.SetAutoAudition(NewEventName, bAutoAudition);
			Editor::EventCollectionEdits::RenameBrowserPreviewEvent(MutableDefinition, EventName, NewEventName);
		});

		USubsonicEditorSubsystem* EditorSubsystem = GetSubsonicEditorSubsystem();
		if (EditorSubsystem)
		{
			EditorSubsystem->RenameFavorite(FSoftObjectPath(Collection), EventName, NewEventName);
		}
	}

	void USubsonicEventCollectionEditorSubsystem::RemoveEvent(USubsonicEventCollection* Collection, FName EventName)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("RemoveEvent"), Collection, EAssetAccess::Write) || !FindLocalEvent(TEXT("RemoveEvent"), *Collection, EventName))
		{
			return;
		}

		const Core::FEventHandle EventHandle = MakeEventHandle(*Collection, EventName);
		TransactCollection(*Collection, LOCTEXT("RemoveEvent", "Remove Subsonic Event"), [&EventHandle](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Definition.RemoveEvent(EventHandle);
			Definition.SetAutoAudition(EventHandle.EventName, false);
		});

		USubsonicEditorSubsystem* EditorSubsystem = GetSubsonicEditorSubsystem();
		if (EditorSubsystem)
		{
			EditorSubsystem->RemoveFavorite(FSoftObjectPath(Collection), EventName);
		}
	}

	void USubsonicEventCollectionEditorSubsystem::OverrideInheritedEvent(USubsonicEventCollection* Collection, FName EventName)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("OverrideInheritedEvent"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetDefinition();
		if (Definition.ContainsEvent(EventName))
		{
			RaiseError(TEXT("OverrideInheritedEvent"), FString::Printf(TEXT("'%s' already has an event '%s'"), *ToDisplayPath(Collection), *EventName.ToString()));
			return;
		}

		const Core::FSubsonicEvent* InheritedEvent = Definition.FindEffectiveEvent(EventName);
		if (!InheritedEvent)
		{
			RaiseMissingEventError(TEXT("OverrideInheritedEvent"), *Collection, EventName);
			return;
		}

		TransactCollection(*Collection, LOCTEXT("OverrideInheritedEvent", "Override Inherited Subsonic Event"), [Collection, EventName](Core::FSubsonicEventCollectionDefinition& MutableDefinition)
		{
			Editor::EventCollectionEdits::OverrideInheritedEvent(*Collection, MutableDefinition, EventName);

			// The copied actions hold the parent's parameter values, which this collection's may override; drop the bindings no
			// parameter here can drive, then rebind.
			RemoveAndLogStaleBindings(*Collection, MutableDefinition);
			MutableDefinition.BindAllParameters();
		});
	}

	void USubsonicEventCollectionEditorSubsystem::SetEventPublic(USubsonicEventCollection* Collection, FName EventName, bool bIsPublic)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("SetEventPublic"), Collection, EAssetAccess::Write) || !FindLocalEvent(TEXT("SetEventPublic"), *Collection, EventName))
		{
			return;
		}

		if (bIsPublic && Editor::EventCollectionEdits::IsPrivateInAncestor(Collection->GetDefinition(), EventName))
		{
			const UObject* Source = Collection->GetDefinition().FindEffectiveEventSourceObject(EventName);
			RaiseError(TEXT("SetEventPublic"), FString::Printf(TEXT("'%s' is private in '%s', so an override of it can't be public"), *EventName.ToString(), *ToDisplayPath(Source)));
			return;
		}

		const FText TransactionDescription = bIsPublic
			? LOCTEXT("MakeEventPublic", "Make Subsonic Event Public")
			: LOCTEXT("MakeEventPrivate", "Make Subsonic Event Private");
		const Core::FEventHandle EventHandle = MakeEventHandle(*Collection, EventName);
		TransactCollection(*Collection, TransactionDescription, [&EventHandle, bIsPublic](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Editor::EventCollectionEdits::SetEventPublic(Definition, EventHandle, bIsPublic);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::SetEventDescription(USubsonicEventCollection* Collection, FName EventName, const FText& Description)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("SetEventDescription"), Collection, EAssetAccess::Write) || !FindLocalEvent(TEXT("SetEventDescription"), *Collection, EventName))
		{
			return;
		}

		const Core::FEventHandle EventHandle = MakeEventHandle(*Collection, EventName);
		TransactCollection(*Collection, LOCTEXT("SetEventDescription", "Set Subsonic Event Description"), [&EventHandle, &Description](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent(EventHandle);
			Event->SetDescription(Description);
		});
	}

	TArray<FSubsonicActionTypeDescription> USubsonicEventCollectionEditorSubsystem::GetActionTypes()
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		TArray<FSubsonicActionTypeDescription> ActionTypes;
		USubsonicEditorSubsystem* EditorSubsystem = GetSubsonicEditorSubsystem();
		if (!EditorSubsystem)
		{
			return ActionTypes;
		}

		EditorSubsystem->ForEachActionStruct([&ActionTypes](const UScriptStruct& ActionType)
		{
			if (Editor::SelectActionMenu::IsListed(ActionType))
			{
				FSubsonicActionTypeDescription& Description = ActionTypes.AddDefaulted_GetRef();
				Description.Type = const_cast<UScriptStruct*>(&ActionType);
				Description.DisplayName = ActionType.GetDisplayNameText();
				Description.Category = Editor::SelectActionMenu::GetCategory(ActionType);
			}
		});
		return ActionTypes;
	}

	int32 USubsonicEventCollectionEditorSubsystem::AddAction(USubsonicEventCollection* Collection, FName EventName, UScriptStruct* ActionType, int32 InsertIndex)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("AddAction"), Collection, EAssetAccess::Write) || !ValidateActionType(TEXT("AddAction"), ActionType))
		{
			return INDEX_NONE;
		}

		const Core::FSubsonicEvent* Event = FindLocalEvent(TEXT("AddAction"), *Collection, EventName);
		if (!Event)
		{
			return INDEX_NONE;
		}

		const int32 NumActions = Event->GetActionCollection().Num();
		if (InsertIndex < INDEX_NONE || InsertIndex > NumActions)
		{
			RaiseError(TEXT("AddAction"), FString::Printf(TEXT("InsertIndex %d is out of range for event '%s'; it must be from 0 to %d, or -1 to append"),
				InsertIndex, *EventName.ToString(), NumActions));
			return INDEX_NONE;
		}

		const Core::FEventHandle EventHandle = MakeEventHandle(*Collection, EventName);
		TInstancedStruct<Core::FSubsonicEventActionBase> NewAction = Editor::EventCollectionEdits::MakeDefaultAction(*ActionType, EventHandle);
		TransactCollection(*Collection, LOCTEXT("AddAction", "Add Subsonic Action"), [&EventHandle, InsertIndex, &NewAction](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction(EventHandle, InsertIndex);
			ActionDefinition->SetAction(MoveTemp(NewAction));
		});

		return InsertIndex == INDEX_NONE ? NumActions : InsertIndex;
	}

	FInstancedStruct USubsonicEventCollectionEditorSubsystem::GetAction(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		FInstancedStruct ActionCopy;
		if (!ValidateCollection(TEXT("GetAction"), Collection, EAssetAccess::Read))
		{
			return ActionCopy;
		}

		const Core::FSubsonicEvent* Event = Collection->GetDefinition().FindEffectiveEvent(EventName);
		if (!Event)
		{
			RaiseMissingEventError(TEXT("GetAction"), *Collection, EventName);
			return ActionCopy;
		}

		if (ValidateActionIndex(TEXT("GetAction"), *Event, EventName, ActionIndex))
		{
			const TInstancedStruct<Core::FSubsonicEventActionBase>& Action = Event->GetActionCollection()[ActionIndex].GetAction();
			ActionCopy.InitializeAs(Action.GetScriptStruct(), Action.GetMemory());
		}
		return ActionCopy;
	}

	void USubsonicEventCollectionEditorSubsystem::SetAction(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, const FInstancedStruct& Action)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("SetAction"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const Core::FSubsonicEvent* Event = FindLocalEvent(TEXT("SetAction"), *Collection, EventName);
		if (!Event || !ValidateActionIndex(TEXT("SetAction"), *Event, EventName, ActionIndex))
		{
			return;
		}

		const UScriptStruct* CurrentType = Event->GetActionCollection()[ActionIndex].GetAction().GetScriptStruct();
		if (!ValidateActionType(TEXT("SetAction"), Action.GetScriptStruct(), CurrentType))
		{
			return;
		}

		const UScriptStruct* NewType = Action.GetScriptStruct();
		const uint8* CurrentMemory = CurrentType == NewType ? Event->GetActionCollection()[ActionIndex].GetAction().GetMemory() : nullptr;
		for (TFieldIterator<FProperty> It(NewType); It; ++It)
		{
			const void* OldMember = CurrentMemory ? It->ContainerPtrToValuePtr<void>(CurrentMemory) : nullptr;
			const void* NewMember = It->ContainerPtrToValuePtr<void>(Action.GetMemory());
			if (!ValidateInstancedStructType(TEXT("SetAction"), **It, NewMember, It->GetName()))
			{
				return;
			}
			if (!ValidateClampedValue(TEXT("SetAction"), **It, NewMember, OldMember, It->GetName()))
			{
				return;
			}
			if (!ValidateReferencedAssetsReadable(TEXT("SetAction"), **It, NewMember, OldMember, It->GetName()))
			{
				return;
			}
		}

		// A sound container consumer's Single mode wave must be one the container holds, and the MetaSound of its MetaSound kind
		// one it plays (see FSoundContainerConsumer::IsMetaSoundAsset), as SetContainerSound and SetMetaSound check, unless a
		// binding can supply it, since a play takes the binding's in its place, and validation leaves a bound one to the play.
		const Core::FSubsonicEventActionBase* SuppliedAction = Action.GetPtr<Core::FSubsonicEventActionBase>();
		const UScriptStruct* SuppliedStruct = Action.GetScriptStruct();
		if (SuppliedAction && SuppliedStruct)
		{
			const TOptional<Editor::PlayActionCardModel::FCardAction> SuppliedCard = Editor::PlayActionCardModel::FindCardAction(*SuppliedAction, *SuppliedStruct);
			const bool bIsSingleMode = SuppliedCard && SuppliedCard->Sounds.IsMode<FSoundContainerMode_Single>() && !SuppliedCard->Sounds.SoundData.IsEmpty();
			const USoundWave* SuppliedWave = bIsSingleMode ? SuppliedCard->Sounds.SoundData[0].SoundWave.LoadSynchronous() : nullptr;
			if (SuppliedWave && !UE::SoundContainer::CanHoldWave(*SuppliedWave) && !SoundContainer::IsEntryWaveBound(*SuppliedAction, SuppliedCard->Consumer.ContainerPath, 0))
			{
				RaiseError(TEXT("SetAction"), FString::Printf(TEXT("'%s' is a %s, which a sound container doesn't hold; use a SoundWave whose class is exactly SoundWave"),
					*ToDisplayPath(SuppliedWave), *SuppliedWave->GetClass()->GetName()));
				return;
			}

			// If the copy's MetaSound is set and unbound, then it is loaded to check, since Play Sound's soft reference can name
			// any asset, such as a MetaSound Patch, and Play Source's interface any MetaSound document.
			const TOptional<Editor::PlayActionCardModel::FCardMetaSound> SuppliedMetaSound = SuppliedCard
				? TOptional<Editor::PlayActionCardModel::FCardMetaSound>()
				: Editor::PlayActionCardModel::FindCardMetaSound(*SuppliedAction, *SuppliedStruct);
			const bool bIsMetaSoundUnbound = SuppliedMetaSound && Editor::PlayActionCardModel::FindMetaSoundParameter(*SuppliedMetaSound).IsNone();
			UObject* SuppliedMetaSoundObject = bIsMetaSoundUnbound ? SuppliedMetaSound->Path.TryLoad() : nullptr;
			const FSoundContainerConsumer* MetaSoundConsumer = SuppliedMetaSound ? SuppliedMetaSound->Consumer : nullptr;
			if (SuppliedMetaSoundObject && MetaSoundConsumer && MetaSoundConsumer->IsMetaSoundAsset && !MetaSoundConsumer->IsMetaSoundAsset(FAssetData(SuppliedMetaSoundObject)))
			{
				RaiseError(TEXT("SetAction"), FString::Printf(TEXT("'%s' is a %s, which a %s can't play; Play Sound plays a MetaSound Source, and Play Source a MetaSound Source or Patch that declares the UE.Source interface and an output format"),
					*ToDisplayPath(SuppliedMetaSoundObject), *SuppliedMetaSoundObject->GetClass()->GetName(), *SuppliedStruct->GetDisplayNameText().ToString()));
				return;
			}
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TInstancedStruct<Core::FSubsonicEventActionBase> NewAction = MakeAction(*Action.GetScriptStruct(), Action.GetMemory());
		TransactCollection(*Collection, LOCTEXT("SetAction", "Set Subsonic Action"), [Collection, &ActionHandle, &NewAction](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);

			// Frees the names only the replaced action declared, so the clash check below doesn't count them. Their tags and
			// descriptions are kept for a replacement that declares the same name and type again.
			TMap<FName, FFreedAudioHandle> FreedHandles;
			Core::FSubsonicEventActionBase* ReplacedAction = ActionDefinition->GetMutableActionBase();
			const UScriptStruct* ReplacedType = ActionDefinition->GetAction().GetScriptStruct();
			if (ReplacedAction && ReplacedType)
			{
				for (const Editor::AudioHandleTypes::FAudioHandleSlot& Slot : Editor::AudioHandleTypes::FindAudioHandleSlots(*ReplacedType))
				{
					RecordAudioHandle(Definition, ReplacedAction->GetAudioHandleName(Slot.MemberPath), FreedHandles);
					Editor::AudioHandleTypes::SetSlotName(*ReplacedAction, Slot.MemberPath, NAME_None);
				}
				Definition.SyncAudioHandles();
			}

			ActionDefinition->SetAction(MoveTemp(NewAction));

			Editor::EventCollectionEdits::AdoptCopiedActions(*Collection, Definition, { ActionDefinition });
			RestoreAudioHandles(Definition, FreedHandles);

			const UScriptStruct* NewType = ActionDefinition->GetAction().GetScriptStruct();
			const bool bIsPlaySource = NewType == FSubsonicEventAction_GeneratorSourcePlay::StaticStruct();
			if (bIsPlaySource)
			{
				FSubsonicEventAction_GeneratorSourcePlay* PlayAction = static_cast<FSubsonicEventAction_GeneratorSourcePlay*>(ActionDefinition->GetMutableActionBase());
				Editor::PlayActionCardModel::ConformSounds(*PlayAction, *FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			}

			FinishActionEdit(*Collection, Definition, ActionHandle);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::SetActionAudioHandle(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, const FString& HandleName, FName MemberPath)
	{
		using namespace EventCollectionEditorSubsystemPrivate;
		using namespace Editor::AudioHandleTypes;

		if (!ValidateCollection(TEXT("SetActionAudioHandle"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const Core::FSubsonicEvent* Event = FindLocalEvent(TEXT("SetActionAudioHandle"), *Collection, EventName);
		if (!Event || !ValidateActionIndex(TEXT("SetActionAudioHandle"), *Event, EventName, ActionIndex))
		{
			return;
		}

		if (!ValidateActionLoaded(TEXT("SetActionAudioHandle"), *Event, EventName, ActionIndex))
		{
			return;
		}

		const TInstancedStruct<Core::FSubsonicEventActionBase>& Action = Event->GetActionCollection()[ActionIndex].GetAction();
		const UScriptStruct* ActionType = Action.GetScriptStruct();
		const TArray<FAudioHandleSlot> Slots = ActionType ? FindUsedAudioHandleSlots(*ActionType, Action.Get()) : TArray<FAudioHandleSlot>();
		if (Slots.IsEmpty())
		{
			RaiseError(TEXT("SetActionAudioHandle"), FString::Printf(TEXT("action %d of event '%s' has no audio handle"), ActionIndex, *EventName.ToString()));
			return;
		}

		const FAudioHandleSlot* Slot = nullptr;
		if (MemberPath.IsNone())
		{
			if (Slots.Num() > 1)
			{
				RaiseError(TEXT("SetActionAudioHandle"), FString::Printf(TEXT("action %d of event '%s' has several audio handles; name one with MemberPath (see DescribeEventCollection)"),
					ActionIndex, *EventName.ToString()));
				return;
			}
			Slot = &Slots[0];
		}
		else
		{
			Slot = Slots.FindByPredicate([MemberPath](const FAudioHandleSlot& Candidate) { return Candidate.MemberPath == MemberPath; });
			if (!Slot)
			{
				RaiseError(TEXT("SetActionAudioHandle"), FString::Printf(TEXT("action %d of event '%s' has no audio handle at '%s' (see DescribeEventCollection)"),
					ActionIndex, *EventName.ToString(), *MemberPath.ToString()));
				return;
			}
		}

		// Blank unbinds the member; any other name must be free or already a handle of the member's type.
		const FName Name = ParseName(HandleName);
		const bool bIsBlank = HandleName.TrimStartAndEnd().IsEmpty();
		FText NameError;
		if (!Name.IsNone())
		{
			NameError = GetNewNameError(Collection->GetDefinition(), *Slot->HandleType, HandleName);
		}
		else if (!bIsBlank)
		{
			NameError = GetNameError(HandleName);
		}

		if (!NameError.IsEmpty())
		{
			RaiseError(TEXT("SetActionAudioHandle"), FString::Printf(TEXT("can't name a %s: %s"), *GetDisplayName(Slot->HandleType).ToString(), *NameError.ToString()));
			return;
		}

		const FName SlotPath = Slot->MemberPath;
		const FName CurrentName = Action.Get().GetAudioHandleName(SlotPath);
		if (CurrentName.IsEqual(Name, ENameCase::CaseSensitive))
		{
			return;
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactCollection(*Collection, LOCTEXT("SetActionAudioHandle", "Set Subsonic Action Audio Handle"), [Collection, &ActionHandle, SlotPath, Name](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
			SetSlotName(*ActionDefinition->GetMutableActionBase(), SlotPath, Name);
			FinishActionEdit(*Collection, Definition, ActionHandle);
		});

		if (!Name.IsNone())
		{
			NoteNameUsed(*Slot->HandleType, Name);
		}
	}

	TArray<FName> USubsonicEventCollectionEditorSubsystem::GetAudioHandleNames(USubsonicEventCollection* Collection, UScriptStruct* HandleType)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		TArray<FName> Names;
		if (!ValidateCollection(TEXT("GetAudioHandleNames"), Collection, EAssetAccess::Read))
		{
			return Names;
		}

		if (!IsAudioHandleType(HandleType))
		{
			RaiseError(TEXT("GetAudioHandleNames"), FString::Printf(TEXT("'%s' is not an audio handle type (see AudioHandles in DescribeEventCollection)"), *GetNameSafe(HandleType)));
			return Names;
		}

		Names = Editor::AudioHandleTypes::CollectNames(Collection->GetDefinition(), *HandleType);
		Names.Sort(FNameLexicalLess());
		return Names;
	}

	void USubsonicEventCollectionEditorSubsystem::SetActionProperty(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName PropertyPath, const FString& Value)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("SetActionProperty"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const Core::FSubsonicEvent* Event = FindLocalEvent(TEXT("SetActionProperty"), *Collection, EventName);
		if (!Event || !ValidateActionIndex(TEXT("SetActionProperty"), *Event, EventName, ActionIndex))
		{
			return;
		}

		if (!ValidateActionLoaded(TEXT("SetActionProperty"), *Event, EventName, ActionIndex))
		{
			return;
		}

		const TInstancedStruct<Core::FSubsonicEventActionBase>& Action = Event->GetActionCollection()[ActionIndex].GetAction();
		const UScriptStruct* ActionType = Action.GetScriptStruct();
		if (!ActionType)
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("action %d of event '%s' is empty; set it with SetAction"), ActionIndex, *EventName.ToString()));
			return;
		}

		const FString Path = PropertyPath.ToString();
		if (!HasCanonicalIndices(Path))
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' must index arrays with plain numbers, as in 'SoundData[0]'"), *Path));
			return;
		}

		const TArray<FString> EnclosingPaths = GetEnclosingPaths(Path);
		const FString RootName = EnclosingPaths.IsEmpty() ? Path : EnclosingPaths[0];
		const FProperty* RootProperty = FindFProperty<FProperty>(ActionType, FName(RootName));
		const EPropertyAccessResultFlags SetAccess = RootProperty
			? PropertyAccessUtil::CanSetPropertyValue(RootProperty, PropertyAccessUtil::EditorReadOnlyFlags, false /* bOwnerIsTemplate */)
			: EPropertyAccessResultFlags::PermissionDenied;
		if (EnumHasAnyFlags(SetAccess, EPropertyAccessResultFlags::PermissionDenied))
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' has no editable property '%s'; its editable properties are: %s"),
				*ActionType->GetName(), *RootName, *JoinEditablePropertyNames(*ActionType)));
			return;
		}

		// A handle member's value is never read; its handle is the name it binds, which SetActionAudioHandle sets.
		const Core::BindingUtils::FResolvedActionProperty CurrentLeaf = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), ActionType, PropertyPath);
		if (IsAudioHandleType(GetStructType(CurrentLeaf.Property)))
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' is an audio handle; set it with SetActionAudioHandle"), *Path));
			return;
		}

		FName BoundParameter;
		FString BoundPath;
		if (FindOverlappingBinding(Action.Get(), Path, BoundParameter, BoundPath))
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' is bound to parameter '%s' (at '%s'); change the parameter's value instead"),
				*Path, *BoundParameter.ToString(), *BoundPath));
			return;
		}

		// Imported into a copy so a value that fails leaves the action and the undo history untouched.
		TInstancedStruct<Core::FSubsonicEventActionBase> EditedAction = Action;
		const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(EditedAction.GetMemory(), ActionType, PropertyPath);
		if (!Resolved.Property || !Resolved.ValueAddress)
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' has no property at '%s' (see the exported value of '%s' in DescribeEventCollection)"),
				*ActionType->GetName(), *Path, *RootName));
			return;
		}

		if (ChangesSoundKind(*ActionType, Path))
		{
			RaiseSoundEditError(TEXT("SetActionProperty"), Path);
			return;
		}

		for (const FString& EnclosingPath : EnclosingPaths)
		{
			const Core::BindingUtils::FResolvedActionProperty Enclosing = Core::BindingUtils::ResolvePropertyByPath(EditedAction.GetMemory(), ActionType, FName(EnclosingPath));
			const FProperty* EnclosingProperty = Enclosing.Property;
			if (ChangesSound(Path, EnclosingPath, EnclosingProperty))
			{
				RaiseSoundEditError(TEXT("SetActionProperty"), Path);
				return;
			}

			// If the path writes an entry's playback values while a binding supplies the entry's wave, then it is refused, since
			// the values stay at their defaults for whatever wave the binding passes (see SoundContainer::ResetValuesOfBoundWaves).
			const int32 EntryIndex = FindEntryDataIndex(Path, EnclosingPath, EnclosingProperty);
			if (EntryIndex != INDEX_NONE)
			{
				const FName WavePath = SoundContainer::MakeWavePropertyPath(FName(EnclosingPath), EntryIndex);
				const FName WaveParameter = Action.Get().GetBoundParameterForProperty(WavePath);
				if (!WaveParameter.IsNone())
				{
					RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' stays at its default while the entry's wave is bound to parameter '%s' (at '%s')"),
						*Path, *WaveParameter.ToString(), *WavePath.ToString()));
					return;
				}
			}

			if (EnclosingProperty && !IsEditableInEditor(*EnclosingProperty))
			{
				RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' is read-only"), *EnclosingPath));
				return;
			}
		}

		const UScriptStruct* LeafStruct = GetStructType(Resolved.Property);
		TSet<const UScriptStruct*> VisitedStructs;
		if (LeafStruct && HoldsSoundChoice(*LeafStruct, VisitedStructs))
		{
			RaiseSoundEditError(TEXT("SetActionProperty"), Path);
			return;
		}

		if (!IsEditableInEditor(*Resolved.Property))
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' is read-only"), *Path));
			return;
		}

		FStringOutputDevice ImportErrors;
		const TCHAR* ValueEnd = Resolved.Property->ImportText_Direct(*Value, const_cast<void*>(Resolved.ValueAddress), nullptr, PPF_None, &ImportErrors);
		if (!ValueEnd)
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' is not a valid %s for '%s'. %s"), *Value, *Resolved.Property->GetCPPType(), *Path, *ImportErrors));
			return;
		}

		while (FChar::IsWhitespace(*ValueEnd))
		{
			++ValueEnd;
		}
		if (*ValueEnd != TEXT('\0'))
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' is not a valid %s for '%s'; '%s' was left over"), *Value, *Resolved.Property->GetCPPType(), *Path, ValueEnd));
			return;
		}

		if (!ValidateInstancedStructType(TEXT("SetActionProperty"), *Resolved.Property, Resolved.ValueAddress, Path))
		{
			return;
		}

		if (!ValidateClampedValue(TEXT("SetActionProperty"), *Resolved.Property, Resolved.ValueAddress, CurrentLeaf.ValueAddress, Path))
		{
			return;
		}

		if (!ValidateUneditableMembersUnchanged(TEXT("SetActionProperty"), *Resolved.Property, Resolved.ValueAddress, CurrentLeaf.ValueAddress, Path))
		{
			return;
		}

		if (!ValidateReferencedAssetsReadable(TEXT("SetActionProperty"), *Resolved.Property, Resolved.ValueAddress, CurrentLeaf.ValueAddress, Path))
		{
			return;
		}

		if (HoldsInstancedObject(*Resolved.Property, Resolved.ValueAddress))
		{
			RaiseError(TEXT("SetActionProperty"), FString::Printf(TEXT("'%s' holds an instanced object, which only SetAction or the Event Collection Editor can set"), *Path));
			return;
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactCollection(*Collection, LOCTEXT("SetActionProperty", "Set Subsonic Action Property"), [Collection, &ActionHandle, &EditedAction](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			// Copied into the action in place, as a card edit writes, so what plays it still finds it.
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
			const UScriptStruct* ActionType = EditedAction.GetScriptStruct();
			ActionType->CopyScriptStruct(ActionDefinition->GetMutableActionBase(), EditedAction.GetMemory());
			FinishActionEdit(*Collection, Definition, ActionHandle);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::MoveAction(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName TargetEventName, int32 TargetIndex)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("MoveAction"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const Core::FSubsonicEvent* SourceEvent = FindLocalEvent(TEXT("MoveAction"), *Collection, EventName);
		if (!SourceEvent || !ValidateActionIndex(TEXT("MoveAction"), *SourceEvent, EventName, ActionIndex))
		{
			return;
		}

		const Core::FSubsonicEvent* TargetEvent = FindLocalEvent(TEXT("MoveAction"), *Collection, TargetEventName);
		if (!TargetEvent)
		{
			return;
		}

		// Moving within an event leaves one slot fewer to land in.
		const bool bIsSameEvent = EventName == TargetEventName;
		const int32 NumTargetActions = TargetEvent->GetActionCollection().Num();
		const int32 MaxTargetIndex = bIsSameEvent ? NumTargetActions - 1 : NumTargetActions;
		if (TargetIndex < 0 || TargetIndex > MaxTargetIndex)
		{
			RaiseIndexError(TEXT("MoveAction"), TEXT("TargetIndex"), TargetIndex, TargetEventName, MaxTargetIndex);
			return;
		}

		if (bIsSameEvent && TargetIndex == ActionIndex)
		{
			return;
		}

		const Core::FEventHandle SourceHandle = MakeEventHandle(*Collection, EventName);
		const Core::FEventHandle TargetHandle = MakeEventHandle(*Collection, TargetEventName);
		TransactCollection(*Collection, LOCTEXT("MoveAction", "Move Subsonic Action"), [Collection, &SourceHandle, &TargetHandle, ActionIndex, TargetIndex](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			const Core::FActionHandle SourceAction { .Event = SourceHandle, .Index = ActionIndex };
			Editor::EventCollectionEdits::MoveAction(Definition, SourceAction, TargetHandle, TargetIndex);

			// The target event lacks the source event's own parameters, and its own may give the bindings other values.
			RemoveAndLogStaleBindings(*Collection, Definition);
			Definition.BindAllParameters();
		});
	}

	void USubsonicEventCollectionEditorSubsystem::RemoveAction(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("RemoveAction"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const Core::FSubsonicEvent* Event = FindLocalEvent(TEXT("RemoveAction"), *Collection, EventName);
		if (!Event || !ValidateActionIndex(TEXT("RemoveAction"), *Event, EventName, ActionIndex))
		{
			return;
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactCollection(*Collection, LOCTEXT("RemoveAction", "Remove Subsonic Action"), [&ActionHandle](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Definition.RemoveAction(ActionHandle);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::SetActionEnabled(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, bool bIsEnabled)
	{
		using namespace EventCollectionEditorSubsystemPrivate;

		if (!ValidateCollection(TEXT("SetActionEnabled"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const Core::FSubsonicEvent* Event = FindLocalEvent(TEXT("SetActionEnabled"), *Collection, EventName);
		if (!Event || !ValidateActionIndex(TEXT("SetActionEnabled"), *Event, EventName, ActionIndex))
		{
			return;
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactCollection(*Collection, LOCTEXT("SetActionEnabled", "Set Subsonic Action Enabled"), [&ActionHandle, bIsEnabled](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
			ActionDefinition->SetEnabled(bIsEnabled);
		});
	}
} // namespace UE::Subsonic

#undef LOCTEXT_NAMESPACE
