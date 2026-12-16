// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AIAssistantActorLink.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "DragAndDrop/ActorDragDropOp.h"
#include "DragAndDrop/CompositeDragDropOp.h"
#include "Editor.h"
#include "Elements/Framework/EngineElementsLibrary.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementAssetDataInterface.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "ScopedTransaction.h"
#include "Selection.h"
#include "Subsystems/BrowseToAssetOverrideSubsystem.h"
#include "UObject/SoftObjectPath.h"

#include "AIAssistantHostServices.h"

namespace UE::AIAssistant
{
	namespace
	{
		UWorld* GetEditorWorld()
		{
			return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		}

		FSoftObjectPath Redirect(const FSoftObjectPath& ObjectPath)
		{
			return IAssetRegistry::GetChecked().GetRedirectedObjectPath(ObjectPath);
		}

		// Whether the editor's world has the map Path is in open, as its persistent level or a sublevel.
		bool IsLevelOpen(const FSoftObjectPath& Path)
		{
			const UWorld* World = GetEditorWorld();
			if (!World)
			{
				return false;
			}
			for (const ULevel* Level : World->GetLevels())
			{
				if (Level && Level->GetPackage()->GetFName() == Path.GetLongPackageFName())
				{
					return true;
				}
			}
			return false;
		}

		// The copy of Actor that Play In Editor made in the play world: the actor of the same name and actor GUID, in any
		// of its levels, since a World Partition streaming cell's level is made from a package of its own. Every level
		// object is named PersistentLevel, the name EditorUtilities::GetSimWorldCounterpartActor matches levels by, so
		// that could return a same-named actor of another level.
		AActor* FindPlayWorldCounterpart(const AActor& Actor)
		{
			const UWorld* PlayWorld = GEditor->PlayWorld;
			const FGuid& ActorGuid = Actor.GetActorInstanceGuid();
			if (!PlayWorld || !ActorGuid.IsValid())
			{
				return nullptr;
			}
			for (ULevel* Level : PlayWorld->GetLevels())
			{
				AActor* Counterpart = Level ? FindObject<AActor>(Level, *Actor.GetName()) : nullptr;
				if (Counterpart && Counterpart->GetActorInstanceGuid() == ActorGuid)
				{
					return Counterpart;
				}
			}
			return nullptr;
		}

		// The names in a path's subobject, as in PersistentLevel and StaticMeshActor_3.
		TArray<FString> GetSubobjectNames(const FSoftObjectPath& Path)
		{
			TArray<FString> Names;
			Path.GetSubPathString().ParseIntoArray(Names, TEXT("."));
			return Names;
		}
	}

	AActor* FindLinkedActor(const FSoftObjectPath& ObjectPath)
	{
		const UWorld* World = GetEditorWorld();
		const FSoftObjectPath Path = Redirect(ObjectPath);
		if (!World || Path.GetSubPathString().IsEmpty())
		{
			return nullptr;
		}
		// A component's outer is its actor.
		UObject* Object = Path.ResolveObject();
		AActor* Actor = Object ? (Object->IsA<AActor>() ? CastChecked<AActor>(Object) : Object->GetTypedOuter<AActor>()) : nullptr;
		// An actor still names its world while the editor removes its level, which LevelRemovedFromWorld reports before the
		// actor is marked as garbage.
		return IsValid(Actor) && Actor->GetWorld() == World && World->ContainsLevel(Actor->GetLevel()) ? Actor : nullptr;
	}

	bool NamesActorInLevel(const FSoftObjectPath& ObjectPath)
	{
		const FSoftObjectPath Path = Redirect(ObjectPath);
		// A path that stops at the level, such as L_Main.L_Main:PersistentLevel, names the level, not an actor.
		if (GetSubobjectNames(Path).Num() < 2)
		{
			return false;
		}
		// A loaded level can tell an actor from its other contents, such as its BSP model.
		if (const UObject* Object = Path.ResolveObject())
		{
			return Object->IsA<AActor>() || Object->GetTypedOuter<AActor>() != nullptr;
		}
		// The registry also describes a loaded map, such as an open level that was never saved.
		return IAssetRegistry::GetChecked().GetAssetByObjectPath(Path.GetWithoutSubPath()).IsInstanceOf<UWorld>();
	}

	bool IsLinkedLevelOpen(const FSoftObjectPath& ObjectPath)
	{
		return IsLevelOpen(Redirect(ObjectPath));
	}

	FString GetActorTypeName(const AActor& Actor)
	{
		return Actor.GetClass()->GetDisplayNameText().ToString();
	}

	TArray<FAssetData> GetBrowseToAssets(const AActor& Actor)
	{
		TArray<FAssetData> Assets;
		FAssetData OverrideAsset;
		const UBrowseToAssetOverrideSubsystem* const Overrides = UBrowseToAssetOverrideSubsystem::Get();
		if (Overrides && Overrides->TryGetBrowseToAssetOverride(&Actor, OverrideAsset))
		{
			Assets.Add(MoveTemp(OverrideAsset));
		}
		else if (const TTypedElement<ITypedElementAssetDataInterface> Element = UTypedElementRegistry::GetInstance()
			->GetElement<ITypedElementAssetDataInterface>(UEngineElementsLibrary::AcquireEditorActorElementHandle(&Actor)))
		{
			Assets = Element.GetAllReferencedAssetDatas(FTypedElementAssetDataReferencedOptions().SetOnlyTopLevelAsset(true));
		}
		const IAssetTools& AssetTools = FAssetToolsModule::GetModule().Get();
		Assets.RemoveAll([&AssetTools](const FAssetData& Data) { return !AssetTools.IsAssetVisible(Data); });
		return Assets;
	}

	FText GetActorLinkNotice(const FSoftObjectPath& ObjectPath)
	{
		if (!NamesActorInLevel(ObjectPath))
		{
			return FText::GetEmpty();
		}
		// The link holds the actor's object name, which in a World Partition level is a generated one the user doesn't see,
		// so the notice names only the level.
		const FSoftObjectPath Path = Redirect(ObjectPath);
		const FText LevelName = FText::FromString(Path.GetAssetName());
		return IsLevelOpen(Path)
			? FText::Format(
				NSLOCTEXT("AIAssistantActorLink", "ActorNotFound", "Couldn't select this actor in {0}. It may have been deleted, or it may not be loaded."),
				LevelName)
			: FText::Format(NSLOCTEXT("AIAssistantActorLink", "LevelNotOpen", "Open {0} to select this actor."), LevelName);
	}

	bool ShowLinkedActor(const FSoftObjectPath& ObjectPath)
	{
		if (AActor* Actor = FindLinkedActor(ObjectPath))
		{
			// During a play session the Outliner lists the play world, so its counterpart is selected, as a click there does.
			if (AActor* PlayActor = FindPlayWorldCounterpart(*Actor))
			{
				Actor = PlayActor;
			}
			// Selects as a click in the Outliner does: one change, undoable outside a play world, which can select an actor
			// inside a level instance.
			UTypedElementSelectionSet* SelectionSet = GEditor->GetSelectedActors()->GetElementSelectionSet();
			const FTypedElementHandle Handle = UEngineElementsLibrary::AcquireEditorActorElementHandle(Actor);
			const FTypedElementSelectionOptions SelectionOptions = FTypedElementSelectionOptions()
				.SetAllowHidden(true)
				.SetWarnIfLocked(false)
				.SetAllowLegacyNotifications(false)
				.SetAllowSubRootSelection(true);
			// Checked first, so an actor the editor doesn't let users select leaves the current selection alone.
			if (SelectionSet && Handle && SelectionSet->CanSelectElement(Handle, SelectionOptions))
			{
				const FScopedTransaction Transaction(NSLOCTEXT("UnrealEd", "ClickingOnActors", "Clicking on Actors"), Actor->GetWorld() != GEditor->PlayWorld);
				FTypedElementList::FScopedClearNewPendingChange ClearNewPendingChange = SelectionSet->GetScopedClearNewPendingChange();
				SelectionSet->SetSelection(TArray<FTypedElementHandle>{ Handle }, SelectionOptions);
				SelectionSet->NotifyPendingChanges();
			}
			else
			{
				ShowNotice(FText::Format(
					NSLOCTEXT("AIAssistantActorLink", "ActorNotSelectable", "'{0}' can't be selected."),
					FText::FromString(Actor->GetActorLabel())));
			}
			return true;
		}
		const FText Notice = GetActorLinkNotice(ObjectPath);
		if (Notice.IsEmpty())
		{
			return false;
		}
		ShowNotice(Notice);
		// The caller also shows a level that isn't open in the Content Browser, where the user can open it. That covers a
		// link to the level's other contents too, which can't be told from an actor until the level loads.
		return IsLinkedLevelOpen(ObjectPath);
	}

	TOptional<TArray<FAssistantAssetRef>> GetDraggedActors(const FDragDropOperation& Operation)
	{
		const FActorDragDropOp* ActorOperation = nullptr;
		if (Operation.IsOfType<FActorDragDropOp>())
		{
			ActorOperation = static_cast<const FActorDragDropOp*>(&Operation);
		}
		// An Outliner drag of actors and folders together wraps the actors in a composite operation, which owns them.
		else if (Operation.IsOfType<FCompositeDragDropOp>())
		{
			ActorOperation = static_cast<const FCompositeDragDropOp&>(Operation).GetSubOp<FActorDragDropOp>().Get();
		}
		if (!ActorOperation)
		{
			return TOptional<TArray<FAssistantAssetRef>>();
		}

		// An Outliner showing a play session drags its actors, which a chip couldn't select once the session ends.
		const UWorld* EditorWorld = GetEditorWorld();
		TArray<FAssistantAssetRef> Actors;
		for (const TWeakObjectPtr<AActor>& WeakActor : ActorOperation->Actors)
		{
			const AActor* Actor = WeakActor.Get();
			if (Actor && Actor->GetWorld() == EditorWorld)
			{
				FAssistantAssetRef& Ref = Actors.AddDefaulted_GetRef();
				Ref.Name = Actor->GetActorLabel();
				Ref.Path = FSoftObjectPath(Actor).ToString();
				Ref.AssetType = GetActorTypeName(*Actor);
			}
		}
		// The panel accepts any drag this describes, so a drag left with no actors isn't one.
		return Actors.IsEmpty() ? TOptional<TArray<FAssistantAssetRef>>() : TOptional<TArray<FAssistantAssetRef>>(MoveTemp(Actors));
	}
}
