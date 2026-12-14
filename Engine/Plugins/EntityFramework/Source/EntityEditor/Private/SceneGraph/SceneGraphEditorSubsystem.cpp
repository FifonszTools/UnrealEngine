// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SceneGraph/SceneGraphEditorSubsystem.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Component.h"
#include "Components/AssetComponentHelpers.h"
#include "CoreGlobals.h"
#include "DataStorage/Features.h"
#include "Editor.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Framework/TypedElementHandle.h"
#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementSelectionInterface.h"
#include "Engine/BlueprintCompileOptions.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityEditorUtils/EntityVerseTagHolderWrapper.h"
#include "EntityNameHelpers.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "Interfaces/IPluginManager.h"
#include "Internationalization/Text.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorBridge.h"
#include "LevelEntity.h"
#include "Math/Box.h"
#include "Math/BoxSphereBounds.h"
#include "Misc/ITransaction.h"
#include "Misc/NotNull.h"
#include "Misc/Optional.h"
#include "Prefabs/EntityPrefabEditorMode.h"
#include "SceneGraph/Scripting/SceneGraphScripting.h"
#include "SceneGraph/Scripting/SceneGraphScriptingArchetypes.h"
#include "SceneGraph/Scripting/SceneGraphScriptingOverrides.h"
#include "SceneGraph/Scripting/SceneGraphScriptingPrefabs.h"
#include "SceneGraph/Scripting/SceneGraphScriptingSelection.h"
#include "SceneGraph/Scripting/SceneGraphScriptingTags.h"
#include "SceneGraphEditorUtil.h"
#include "SceneGraphUtil.h"
#include "ScopedTransaction.h"
#include "SimulationEntity.h"
#include "TagRegistrationHandler.h"
#include "Templates/SharedPointer.h"
#include "Templates/SubclassOf.h"
#include "Templates/UniquePtr.h"
#include "TransformEntityComponent.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "VerseTagScriptUtils.h"
#include "VerseTagTypeInfo.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SceneGraphEditorSubsystem)

#define LOCTEXT_NAMESPACE "SceneGraphEditorSubsystem"

UObject* USceneGraphEditorSubsystem::ResolveToolDispatchTarget() const
{
	return GEditor ? GEditor->GetEditorSubsystem<USceneGraphEditorSubsystem>() : nullptr;
}

FSceneGraphEntityList USceneGraphEditorSubsystem::ListEntities(UBaseEntity* RootEntity, const FString& NameFilter,
	UEntityPrefab* InstanceOfPrefabFilter, bool bRecursive, int32 MaxResults, const FString& TagFilter) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityList Out;

	const UEntityPrefab* Prefab = nullptr;
	if (InstanceOfPrefabFilter)
	{
		Prefab = ResolvePrefab(InstanceOfPrefabFilter);
		if (!Prefab)
		{
			return Out;
		}
	}

	// The roots to walk under: a specific entity when given, else the root of every
	// loaded level (persistent + streaming sublevels each have their own ALevelEntity).
	TArray<verse::entity*> Roots;
	if (RootEntity)
	{
		verse::entity* VerseRoot = ResolveEditableEntity(RootEntity);
		if (!VerseRoot)
		{
			return Out;
		}
		Roots.Add(VerseRoot);
	}
	else
	{
		UWorld* World = GetEditorWorld();
		if (!World)
		{
			return Out;
		}
		// A level with no Scene Graph simply has none.
		for (const FLevelRoot& LevelRoot : GatherLevelRoots(*World))
		{
			Roots.Add(LevelRoot.Root);
		}
	}

	TOptional<FVerseTagTypeInfo> Tag;
	if (!TagFilter.IsEmpty())
	{
		// As the tag picker does, the tags offered depend on what references them: the root when given, else the level.
		const UObject* Referencer = RootEntity ? static_cast<const UObject*>(Roots[0]) : GetEditorWorld();
		const FString Scope = RootEntity
			? FString::Printf(TEXT("under entity '%s'"), *Roots[0]->GetPathName())
			: FString(TEXT("in the current level"));
		TArray<TSharedRef<FVerseTagNode>> RootTags;
		const TSharedPtr<FVerseTagNode> TagNode = Referencer && UE::VerseTagsEditor::Script::GetSelectableRootTags(Referencer, RootTags)
			? UE::VerseTagsEditor::Script::FindSelectableTag(RootTags, TagFilter, Scope, /*bRequireInstantiable=*/ false)
			: nullptr;
		if (!TagNode.IsValid())
		{
			return Out;
		}
		Tag = TagNode->GetCompleteTag();
	}

	auto Collect = [&Out, &NameFilter, MaxResults, Prefab, &Tag](verse::entity* Entity)
	{
		if (Prefab && GetGeneratingPrefab(Entity->GetClass()) != Prefab)
		{
			return;
		}
		if (Tag && !UE::SceneGraphEditorUIUtil::FEntityVerseTagHolderWrapper(Entity).ContainsTag(*Tag))
		{
			return;
		}
		FSceneGraphEntityInfo Info = MakeEntityInfo(Entity);
		if (!NameFilter.IsEmpty() && !Info.UniqueName.Contains(NameFilter))
		{
			return;
		}
		++Out.NumMatchingEntities;
		if (MaxResults >= 0 && Out.Entities.Num() >= MaxResults)
		{
			return;
		}
		Out.Entities.Add(MoveTemp(Info));
	};

	for (verse::entity* Root : Roots)
	{
		if (bRecursive)
		{
			// The root is the scope of the search, not one of its results.
			VisitEntitySubtree(Root, Out.CoverageGaps, [Root, &Collect](verse::entity* Entity)
			{
				if (Entity != Root)
				{
					Collect(Entity);
				}
			});
		}
		else
		{
			TArray<TNonNullPtr<verse::entity>> Children;
			Root->GetEntities(Children);
			for (TNonNullPtr<verse::entity> Child : Children)
			{
				Collect(Child);
			}
		}
	}

	return Out;
}

FSceneGraphWorldTree USceneGraphEditorSubsystem::DescribeWorld(UBaseEntity* RootEntity, int32 MaxDepth, int32 MaxEntities,
	bool bIncludeOverrides, bool bDescendIntoNestedInstances, bool bIncludeProperties, bool bIncludeSubobjects) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphWorldTree Tree;

	const FWalkOptions Options = MakeWalkOptions(MaxDepth, MaxEntities, bIncludeOverrides, bDescendIntoNestedInstances, bIncludeProperties, bIncludeSubobjects, /*bWorld=*/ true);

	TArray<FLevelRoot> Roots;
	if (RootEntity == nullptr)
	{
		if (!RequireEditorLevelRoots(Roots))
		{
			return Tree;
		}
	}
	else
	{
		verse::entity* Selected = ResolveEntity(RootEntity);
		if (Selected == nullptr)
		{
			return Tree;
		}
		FLevelRoot SelectedRoot;
		if (!ResolveEditorSubtree(GatherEditorLevelRoots(), Selected, SelectedRoot))
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("Root is not an entity in the loaded editor scene: ") + Selected->GetPathName());
			return Tree;
		}
		Roots.Add(SelectedRoot);
	}

	TSet<const UEntityPrefab*> DistinctPrefabs;
	const TSet<const UEntityPrefab*> NoChain;
	FWalkCounters Counters;

	TArray<TNonNullPtr<verse::entity>> Children;
	for (const FLevelRoot& LevelRoot : Roots)
	{
		FSceneGraphWorldLevelInfo& Info = Tree.Levels.AddDefaulted_GetRef();
		Info.LevelPackage = GetLevelPackageName(LevelRoot);
		Info.Root = MakeEntityInfo(LevelRoot.Root);

		Children.Reset();
		LevelRoot.Root->GetEntities(Children);
		Info.NumChildren = Children.Num();

		// Expanded counts ignore the walk's limits on purpose: they are the size of the thing, whatever slice was asked
		// for. Gathered for every level even after the walk has stopped, so truncating the entities does not also shrink
		// the world the caller is told about.
		CountSubtree(LevelRoot.Root, Info.NumEntitiesExpanded, Info.NumComponentsExpanded, Info.NumPrefabInstanceRoots, &DistinctPrefabs, Tree.CoverageGaps);
		Tree.NumEntitiesExpanded += Info.NumEntitiesExpanded;

		if (Counters.bTruncated == false)
		{
			const UPackage* HomePackage = LevelRoot.Level ? LevelRoot.Level->GetPackage() : LevelRoot.Root->GetPackage();
			WalkEntityTree(LevelRoot.Root, nullptr, NoChain, HomePackage, Options, Tree.Entities, Counters);
		}
	}

	EmitClassCounts(Counters, Tree.ObjectClassCounts, Tree.NumObjectsTotal);

	Tree.NumEntitiesReturned = Tree.Entities.Num();
	Tree.bTruncated = Counters.bTruncated;
	AppendCoverageGaps(Tree.CoverageGaps, Counters.CoverageGaps);
	Tree.NumAuthoredInLevel = Counters.NumAuthoredHere;
	Tree.NumPrefabInstanceRoots = Counters.NumPrefabInstanceRoots;
	Tree.NumDistinctPrefabs = DistinctPrefabs.Num();
	Tree.NumOverriddenProperties = Counters.NumOverriddenProperties;
	Tree.NumEntitiesInExternalPackages = Counters.NumEntitiesInExternalPackages;

	return Tree;
}

TArray<FSceneGraphEntityComponentInfo> USceneGraphEditorSubsystem::GetComponents(UBaseEntity* Entity) const
{
	using namespace UE::SceneGraphScripting;

	TArray<FSceneGraphEntityComponentInfo> Out;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return Out;
	}

	TArray<TNonNullPtr<verse::component>> Components;
	VerseEntity->GetComponents(Components);
	for (TNonNullPtr<verse::component> Component : Components)
	{
		Out.Add(MakeComponentInfo(Component));
	}

	return Out;
}

FSceneGraphEntityInfo USceneGraphEditorSubsystem::GetEntityForComponent(UBaseComponent* Component) const
{
	using namespace UE::SceneGraphScripting;

	if (!Component)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("No component was provided."));
		return FSceneGraphEntityInfo();
	}
	verse::component* VerseComponent = Cast<verse::component>(Component);
	// A removed component keeps pointing at the entity it was removed from.
	verse::entity* Entity = IsValid(VerseComponent) && VerseComponent->IsInEntity() ? VerseComponent->GetEntity() : nullptr;
	if (!Entity)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a component attached to a Verse Scene Graph entity."), *Component->GetPathName()));
		return FSceneGraphEntityInfo();
	}
	return MakeEntityInfo(Entity);
}

FSceneGraphClassList USceneGraphEditorSubsystem::ListEntityClasses(const FString& NameFilter, int32 MaxResults) const
{
	return UE::SceneGraphScripting::ListSceneGraphClasses(verse::entity::StaticClass(), NameFilter, MaxResults);
}

FSceneGraphClassList USceneGraphEditorSubsystem::ListComponentClasses(const FString& NameFilter, int32 MaxResults) const
{
	return UE::SceneGraphScripting::ListSceneGraphClasses(verse::component::StaticClass(), NameFilter, MaxResults);
}

TArray<FAssetComponentType> USceneGraphEditorSubsystem::ListAssetComponentTypes() const
{
	return FAssetComponentHelpers::GetAssetComponentTypes();
}

bool USceneGraphEditorSubsystem::IsSceneGraphEnabled(const FString& ContentPath) const
{
	FString Path = ContentPath;
	if (Path.IsEmpty())
	{
		const UWorld* World = UE::SceneGraphScripting::GetEditorWorld();
		if (!World)
		{
			return false;
		}
		Path = World->GetPackage()->GetName();
	}
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPluginFromPath(Path);
	return Plugin.IsValid() && Plugin->IsSceneGraphEnabled();
}

FSceneGraphEntityInfo USceneGraphEditorSubsystem::CreateEntity(
	TSubclassOf<UBaseEntity> EntityClass,
	const FTransform& Transform,
	const FString& Name,
	UBaseEntity* ParentEntity,
	bool bWorldSpace,
	bool bTransient)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityInfo Out;

	const TSubclassOf<verse::entity> VerseEntityClass = ResolveClass<verse::entity>(EntityClass.Get(), TEXT("entity"), EClassUse::New);
	if (!VerseEntityClass)
	{
		return Out;
	}

	// Resolve parent/level and pre-validate parenting. The engine create path check()-crashes on
	// a bad combination, so surface CanParentInstance's reason as a tool error instead.
	verse::entity* Parent = nullptr;
	ULevel* Level = nullptr;
	if (ParentEntity)
	{
		Parent = ResolveEditableEntity(ParentEntity);
		if (!Parent)
		{
			return Out;
		}
		FText Error;
		if (!UE::SceneGraphUtil::CanParentInstance(TNotNull<const verse::entity*>(Parent), VerseEntityClass, &Error))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Cannot create entity under '%s': %s"), *Parent->GetPathName(), *Error.ToString()));
			return Out;
		}
		if (bTransient && IsVersePrefabTemplate(Parent))
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("A transient entity cannot be created inside a prefab."));
			return Out;
		}
		if (!bTransient && Parent->HasAnyFlags(RF_Transient))
		{
			// A transient parent is never saved, and neither is anything under it.
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Cannot create a saved entity under '%s' (transient): Set bTransient=true"), *Parent->GetPathName()));
			return Out;
		}
	}
	else
	{
		UWorld* World = GetEditorWorld();
		if (!World)
		{
			return Out;
		}
		Level = World->PersistentLevel;
		if (!Level)
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("The editor world has no persistent level."));
			return Out;
		}
		FText Error;
		if (!UE::SceneGraphUtil::CanParentInstance(TNotNull<const ULevel*>(Level), VerseEntityClass, &Error))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Cannot create entity in the level: %s"), *Error.ToString()));
			return Out;
		}
	}

	// One undoable action: the engine create path Modify()s / notifies but opens no transaction itself.
	FScopedTransaction Transaction(LOCTEXT("CreateEntity", "Create Entity"));
	// A prefab template belongs to no level, and the level-based create path resolves the parent's level unconditionally.
	// Build the child directly under the template parent instead. Name is a prefix here (the engine uniquifies it).
	// A global transform inside a template means relative to the prefab root.
	if (Parent && IsVersePrefabTemplate(Parent))
	{
		const TNotNull<verse::entity*> NewTemplateEntity = UE::SceneGraphAPI::CreateEntity(
			TNotNull<verse::entity*>(Parent), VerseEntityClass, FName(*Name));
		if (bWorldSpace)
		{
			UE::SceneGraphAPI::SetGlobalFTransform(NewTemplateEntity, Transform);
		}
		else
		{
			UE::SceneGraphAPI::SetLocalFTransform(NewTemplateEntity, Transform);
		}
		return MakeEntityInfo(NewTemplateEntity);
	}

	UE::SceneGraphUtil::FCreateEntityParams Params = Parent
		? UE::SceneGraphUtil::FCreateEntityParams(TNotNull<verse::entity*>(Parent), VerseEntityClass)
		: UE::SceneGraphUtil::FCreateEntityParams(Level, VerseEntityClass);
	// The engine applies the initial transform relative to the parent, so convert it as SetGlobalFTransform does.
	const FTransform InitialTransform = (Parent && bWorldSpace)
		? Transform.GetRelativeTransform(UE::SceneGraphAPI::GetGlobalFTransform(TNotNull<const verse::entity*>(Parent)))
		: Transform;
	Params.SetInitialTransform(InitialTransform)
		  .SetEntityName(FName(*Name))
		  .SetEntityFlags(bTransient ? RF_Transient : RF_NoFlags);

	// SceneGraphUtil::CreateEntity returns a guaranteed-non-null handle; carry the TNotNull through.
	const TNotNull<verse::entity*> NewEntity = UE::SceneGraphUtil::CreateEntity(Params);
	return MakeEntityInfo(NewEntity);
}

FSceneGraphEntityComponentInfo USceneGraphEditorSubsystem::AddComponent(UBaseEntity* Entity, TSubclassOf<UBaseComponent> ComponentClass)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityComponentInfo Out;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return Out;
	}
	const TSubclassOf<verse::component> VerseComponentClass = ResolveClass<verse::component>(ComponentClass.Get(), TEXT("component"), EClassUse::New);
	if (!VerseComponentClass)
	{
		return Out;
	}

	// The engine keeps one component per key type, so a sibling class is refused too: name the holder rather
	// than surface the engine's reasonless refusal. (Probe only after the class is validated: both calls check() on null.)
	const TSubclassOf<verse::component> KeyType = verse::component::GetComponentKeyType(VerseComponentClass);
	if (verse::component* Existing = VerseEntity->GetComponentByType(KeyType))
	{
		if (Existing->IsA(VerseComponentClass))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("A component of class '%s' already exists at '%s'."), *ComponentClass->GetPathName(), *Existing->GetPathName()));
		}
		else
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Cannot add '%s': '%s' (class '%s') already holds its component key type '%s'. An entity has one component per key type; remove the existing one first."),
				*ComponentClass->GetPathName(), *Existing->GetPathName(), *Existing->GetClass()->GetPathName(), *KeyType->GetPathName()));
		}
		return Out;
	}

	FScopedTransaction Transaction(LOCTEXT("AddComponent", "Add Component"));
	verse::component* NewComponent =
		UE::SceneGraphAPI::GetOrCreateComponentByType(TNotNull<verse::entity*>(VerseEntity), VerseComponentClass);
	if (!NewComponent)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Could not attach component '%s'."), *ComponentClass->GetPathName()));
		return Out;
	}

	return MakeComponentInfo(NewComponent);
}

void USceneGraphEditorSubsystem::DeleteEntity(UBaseEntity* Entity)
{
	using namespace UE::SceneGraphScripting;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return;
	}

	// Refuse what the editor refuses: UEntityElementWorldInterface::CanDeleteElement rejects every
	// level_entity, nested or not, so match it rather than only catching the level's own root. The other
	// two arms cover roots it leaves to us that DestroyEntity does not guard: an ALevelEntity whose root
	// is some other type, and the parentless world simulation_entity, which owns no ALevelEntity. Neither
	// is reachable in a bare editor world, so neither has a spec. A root the engine does not own
	// (a placed simulation prefab) falls through.
	ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(VerseEntity);
	if (IsEngineOwnedRoot(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' is a root entity the engine created and owns; it cannot be deleted."),
			*VerseEntity->GetPathName()));
		return;
	}

	// A prefab's template root is the generated class's default object, and it is what the prefab's
	// contents hang off, so deleting it would gut the asset. IsRootEntity() is false for it (that is only
	// level_entity / simulation_entity), so the check above does not cover this case.
	if (VerseEntity->HasAnyFlags(RF_ClassDefaultObject))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot delete '%s': it is a prefab's root entity. Delete the prefab asset instead."),
			*VerseEntity->GetPathName()));
		return;
	}

	// A prefab instance's inherited descendant is defined by the prefab archetype (a non-CDO), not the
	// level, and the editor forbids editing/deleting these individually (mirrors CanRenameEntity's
	// archetype check). The instance root itself has the class CDO as its archetype, so it stays deletable.
	if (IsInheritedPrefabMember(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' belongs to a prefab instance and can't be deleted on its own; delete the prefab-instance root instead."),
			*VerseEntity->GetPathName()));
		return;
	}

	// A template has no level entity actor to destroy through; detach it from its owning entity instead.
	// The archetype check above still refuses an inherited member, which a parent prefab defines and
	// which cannot be removed here.
	if (IsVersePrefabTemplate(VerseEntity))
	{
		verse::entity* TemplateParent = VerseEntity->GetParentNative();
		if (!TemplateParent)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Entity '%s' has no parent entity to be removed from."), *VerseEntity->GetPathName()));
			return;
		}

		FScopedTransaction Transaction(LOCTEXT("DeleteEntity", "Delete Entity"));
		if (!UE::SceneGraphAPI::RemoveOwnedEntity(
			TNotNull<verse::entity*>(TemplateParent), TNotNull<verse::entity*>(VerseEntity)))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Failed to delete entity '%s'."), *VerseEntity->GetPathName()));
		}
		return;
	}

	if (!LevelEntityActor)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' is not in a level with a LevelEntity actor."), *VerseEntity->GetPathName()));
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("DeleteEntity", "Delete Entity"));
	// Cascades to child entities and all components; Entity is invalid after this.
	LevelEntityActor->DestroyEntity(VerseEntity, LevelEntityActor->GetEntityProxyFromEntity(VerseEntity));
}

void USceneGraphEditorSubsystem::RemoveComponent(UBaseEntity* Entity, TSubclassOf<UBaseComponent> ComponentClass)
{
	using namespace UE::SceneGraphScripting;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return;
	}
	const TSubclassOf<verse::component> VerseComponentClass = ResolveClass<verse::component>(ComponentClass.Get(), TEXT("component"), EClassUse::Existing);
	if (!VerseComponentClass)
	{
		return;
	}

	// Resolve the instance to remove (validated class keeps GetComponentByType crash-free).
	verse::component* Component = VerseEntity->GetComponentByType(VerseComponentClass);
	if (!Component)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' has no component of class '%s'."), *VerseEntity->GetPathName(), *ComponentClass->GetPathName()));
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("RemoveComponent", "Remove Component"));
	// Notification-aware removal (marks the component garbage); plain RemoveComponent would not.
	if (!UE::SceneGraphAPI::DestroyComponent(TNotNull<verse::entity*>(VerseEntity), TNotNull<verse::component*>(Component)))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to remove component '%s'."), *ComponentClass->GetPathName()));
	}
}

TArray<FString> USceneGraphEditorSubsystem::GetEntityTags(UBaseEntity* Entity) const
{
	using namespace UE::SceneGraphScripting;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return {};
	}
	return GetStoredTagPaths(UE::SceneGraphEditorUIUtil::FEntityVerseTagHolderWrapper(VerseEntity));
}

TArray<FString> USceneGraphEditorSubsystem::AddEntityTags(UBaseEntity* Entity, const TArray<FString>& Tags)
{
	using namespace UE::SceneGraphScripting;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	TArray<TSharedRef<FVerseTagNode>> RootTags;
	if (!VerseEntity
		|| !UE::VerseTagsEditor::Script::RequireTags(Tags)
		|| !UE::VerseTagsEditor::Script::GetSelectableRootTags(VerseEntity, RootTags))
	{
		return {};
	}

	TArray<FVerseTagTypeInfo> TagsToAdd;
	for (const FString& VersePath : Tags)
	{
		const TSharedPtr<FVerseTagNode> TagNode = UE::VerseTagsEditor::Script::FindSelectableTag(RootTags, VersePath,
			FString::Printf(TEXT("to entity '%s'"), *VerseEntity->GetPathName()), /*bRequireInstantiable=*/ true);
		if (!TagNode.IsValid())
		{
			return {};
		}
		TagsToAdd.Add(TagNode->GetCompleteTag());
	}

	UE::SceneGraphEditorUIUtil::FEntityVerseTagHolderWrapper TagHolder(VerseEntity);
	TOptional<FScopedTransaction> Transaction;
	for (const FVerseTagTypeInfo& Tag : TagsToAdd)
	{
		// ContainsTag also matches descendants, which the picker shows as already checking this tag.
		if (TagHolder.ContainsTag(Tag))
		{
			continue;
		}
		if (!Transaction)
		{
			Transaction.Emplace(LOCTEXT("AddEntityTags", "Add Verse Tag"));
			TagHolder.InitializeTagData();
			if (!TagHolder.HasTagData())
			{
				UKismetSystemLibrary::RaiseScriptError(FString::Printf(
					TEXT("Failed to create the tag data of entity '%s'."), *VerseEntity->GetPathName()));
				return {};
			}
			TagHolder.MarkAsTransactionalForTagChange();
		}
		// AddTag reports success even when the insert fails, so check the result instead.
		if (!TagHolder.AddTag(Tag) || !TagHolder.ContainsTag(Tag))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add the Verse tag '%s' to entity '%s'."),
				*Tag.GetTagVersePath().ToString(), *VerseEntity->GetPathName()));
			return {};
		}
	}
	return GetStoredTagPaths(TagHolder);
}

TArray<FString> USceneGraphEditorSubsystem::RemoveEntityTags(UBaseEntity* Entity, const TArray<FString>& Tags)
{
	using namespace UE::SceneGraphScripting;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	UTagRegistrationHandler* TagRegistrationHandler = VerseEntity && UE::VerseTagsEditor::Script::RequireTags(Tags)
		? UE::VerseTagsEditor::Script::GetTagRegistrationHandler()
		: nullptr;
	TArray<TSharedRef<FVerseTagNode>> RootTags;
	if (!TagRegistrationHandler || !UE::VerseTagsEditor::Script::GetSelectableRootTags(VerseEntity, RootTags))
	{
		return {};
	}

	// A held tag can always be removed, even one since made abstract or hidden; one only implied by a descendant must
	// be one the picker would let a user uncheck.
	UE::SceneGraphEditorUIUtil::FEntityVerseTagHolderWrapper TagHolder(VerseEntity);
	const TArray<FVerseTagTypeInfo> StoredTags = GetStoredTags(TagHolder);
	const FString Owner = FString::Printf(TEXT("entity '%s'"), *VerseEntity->GetPathName());
	TArray<TSharedRef<FVerseTagNode>> TagNodes;
	for (const FString& VersePath : Tags)
	{
		const TSharedPtr<FVerseTagNode> TagNode = UE::VerseTagsEditor::Script::FindRegisteredTag(*TagRegistrationHandler, VersePath);
		if (!TagNode.IsValid())
		{
			return {};
		}
		if (!TagHolder.ContainsTag(TagNode->GetCompleteTag()))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Entity '%s' does not have the Verse tag '%s'."), *VerseEntity->GetPathName(), *VersePath));
			return {};
		}
		if (!StoredTags.Contains(TagNode->GetCompleteTag())
			&& !UE::VerseTagsEditor::Script::RequireUncheckableTag(RootTags, *TagNode, Owner))
		{
			return {};
		}
		TagNodes.Add(TagNode.ToSharedRef());
	}

	FScopedTransaction Transaction(LOCTEXT("RemoveEntityTags", "Remove Verse Tag"));
	TagHolder.MarkAsTransactionalForTagChange();
	for (const TSharedRef<FVerseTagNode>& TagNode : TagNodes)
	{
		const FVerseTagTypeInfo& Tag = TagNode->GetCompleteTag();
		// Also skips a tag an earlier one in this call removed as a descendant.
		if (!TagHolder.ContainsTag(Tag))
		{
			continue;
		}

		// As the picker's checkbox does: RemoveTag also removes descendants, then the parent comes back unless a
		// remaining tag implies it.
		if (!TagHolder.RemoveTag(Tag))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to remove the Verse tag '%s' from entity '%s'."),
				*Tag.GetTagVersePath().ToString(), *VerseEntity->GetPathName()));
			return {};
		}
		const TSharedPtr<FVerseTagNode> ParentNode = TagNode->GetParentTagNode();
		if (ParentNode.IsValid()
			&& ParentNode->GetCompleteTag().IsInstantiable()
			&& !TagHolder.ContainsTag(ParentNode->GetCompleteTag())
			&& (!TagHolder.AddTag(ParentNode->GetCompleteTag()) || !TagHolder.ContainsTag(ParentNode->GetCompleteTag())))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add the Verse tag '%s' to entity '%s'."),
				*ParentNode->GetTagVersePath().ToString(), *VerseEntity->GetPathName()));
			return {};
		}
	}
	return GetStoredTagPaths(TagHolder);
}

FTransform USceneGraphEditorSubsystem::GetEntityTransform(UBaseEntity* Entity, bool bWorldSpace) const
{
	verse::entity* VerseEntity = UE::SceneGraphScripting::ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return FTransform::Identity;
	}
	return bWorldSpace
		? UE::SceneGraphAPI::GetGlobalFTransform(TNotNull<const verse::entity*>(VerseEntity))
		: UE::SceneGraphAPI::GetLocalFTransform(TNotNull<const verse::entity*>(VerseEntity));
}

FSceneGraphEntityBounds USceneGraphEditorSubsystem::GetEntityBounds(UBaseEntity* Entity, bool bIncludeDescendants,
	bool bIncludeTransformLocations) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityBounds Out;
	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return Out;
	}

	UE::SceneGraphUtil::FGetEntityBoundsOptions Options;
	Options.bIncludeOwnedEntities = bIncludeDescendants;
	Options.bIncludeTransformComponents = bIncludeTransformLocations;
	FBoxSphereBounds Bounds(ForceInitToZero);
	if (!UE::SceneGraphUtil::GetEntityBounds(TNotNull<const verse::entity*>(VerseEntity), Bounds, Options))
	{
		return Out;
	}

	const FBox Box = Bounds.GetBox();
	Out.bHasBounds = true;
	Out.Min = Box.Min;
	Out.Max = Box.Max;
	Out.Center = Bounds.Origin;
	Out.Extent = Bounds.BoxExtent;
	return Out;
}

void USceneGraphEditorSubsystem::SetEntityTransform(UBaseEntity* Entity, const FTransform& Transform, bool bWorldSpace)
{
	verse::entity* VerseEntity = UE::SceneGraphScripting::ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("SetEntityTransform", "Set Entity Transform"));
	// Both obtain or create the transform component, notify and propagate to children.
	if (bWorldSpace)
	{
		UE::SceneGraphAPI::SetGlobalFTransform(TNotNull<verse::entity*>(VerseEntity), Transform);
	}
	else
	{
		UE::SceneGraphAPI::SetLocalFTransform(TNotNull<verse::entity*>(VerseEntity), Transform);
	}
}

FSceneGraphEntityInfo USceneGraphEditorSubsystem::ReparentEntity(UBaseEntity* Entity, UBaseEntity* NewParent)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityInfo Out;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return Out;
	}

	// The three populations DeleteEntity also refuses. The outliner never offers these rows at all.
	if (IsEngineOwnedRoot(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' is a root entity the engine created and owns; it cannot be moved."),
			*VerseEntity->GetPathName()));
		return Out;
	}
	if (VerseEntity->HasAnyFlags(RF_ClassDefaultObject))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot move '%s': it is a prefab's root entity."), *VerseEntity->GetPathName()));
		return Out;
	}
	if (IsInheritedPrefabMember(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' belongs to a prefab instance and can't be moved on its own; move the prefab-instance root instead."),
			*VerseEntity->GetPathName()));
		return Out;
	}

	// An omitted parent means the hierarchy top, as the outliner resolves a drop on empty space.
	verse::entity* Target = nullptr;
	if (NewParent)
	{
		Target = ResolveEditableEntity(NewParent);
		if (!Target)
		{
			return Out;
		}
	}
	else
	{
		Target = GetHierarchyRoot(VerseEntity);
		if (!Target)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Entity '%s' has no root entity to be moved to."), *VerseEntity->GetPathName()));
			return Out;
		}
	}

	// Entities in two different worlds cannot own each other. Both sides of a move within one prefab
	// template report the same world, whichever it is, so it passes.
	if (Target->GetWorld() != VerseEntity->GetWorld())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot move '%s' under '%s': they belong to different worlds."),
			*VerseEntity->GetPathName(), *Target->GetPathName()));
		return Out;
	}

	// While a prefab is open for edit in place, the editor accepts only targets inside that prefab.
	FText Error;
	if (!UEntityPrefabEditorMode::IsValidEditInPlaceDropTarget(TNotNull<const verse::entity*>(Target), &Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot move '%s' under '%s': %s"),
			*VerseEntity->GetPathName(), *Target->GetPathName(), *Error.ToString()));
		return Out;
	}

	// Refused rather than reported as success, as the outliner refuses the same drop.
	verse::entity* OldParent = VerseEntity->GetParentNative();
	if (Target == OldParent)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' is already a child of '%s'."),
			*VerseEntity->GetPathName(), *Target->GetPathName()));
		return Out;
	}
	if (!OldParent)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' has no parent entity to be moved from."), *VerseEntity->GetPathName()));
		return Out;
	}

	if (!UE::SceneGraphUtil::CanParent(
		TNotNull<const verse::entity*>(Target), TNotNull<const verse::entity*>(VerseEntity), &Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot move '%s' under '%s': %s"),
			*VerseEntity->GetPathName(), *Target->GetPathName(), *Error.ToString()));
		return Out;
	}
	if (!VerseEntity->HasAnyFlags(RF_Transient) && Target->HasAnyFlags(RF_Transient))
	{
		// A transient parent is never saved, and neither is anything under it.
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Cannot move a saved entity '%s' under '%s' (transient): it would never be saved."), *VerseEntity->GetPathName(), *Target->GetPathName()));
		return Out;
	}

	FScopedTransaction Transaction(LOCTEXT("ReparentEntity", "Reparent Entity"));
	{
		// Detach explicitly before attaching: attaching alone detaches through a path that notifies
		// neither the old parent nor undo. Both calls notify only the parent given, so record the child.
		UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope{ TNotNull<verse::entity*>(VerseEntity) };
		VerseEntity->Modify();

		if (!UE::SceneGraphAPI::RemoveOwnedEntity(
			TNotNull<verse::entity*>(OldParent), TNotNull<verse::entity*>(VerseEntity)))
		{
			Transaction.Cancel();
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Failed to detach entity '%s' from '%s'."),
				*VerseEntity->GetPathName(), *OldParent->GetPathName()));
			return Out;
		}
		// Put the entity back if the attach fails, rather than leave it parentless. Cancelling the
		// transaction discards the record without replaying it, so it would strand the entity instead.
		if (!UE::SceneGraphAPI::AddEntity(
			TNotNull<verse::entity*>(Target), TNotNull<verse::entity*>(VerseEntity)))
		{
			UE::SceneGraphAPI::AddEntity(
				TNotNull<verse::entity*>(OldParent), TNotNull<verse::entity*>(VerseEntity));
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Failed to move entity '%s' under '%s'."),
				*VerseEntity->GetPathName(), *Target->GetPathName()));
			return Out;
		}
	}

	return MakeEntityInfo(VerseEntity);
}

FSceneGraphEntityInfo USceneGraphEditorSubsystem::RenameEntity(UBaseEntity* Entity, const FString& NewName)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityInfo Out;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return Out;
	}

	// The rename widget trims and validates before committing; a tool call does not. An empty name
	// would become a generated one, and the engine reserves "None".
	const FString TrimmedName = NewName.TrimStartAndEnd();
	if (TrimmedName.IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("A new name is required."));
		return Out;
	}
	if (TrimmedName.Compare(TEXT("None"), ESearchCase::IgnoreCase) == 0)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("'None' is a reserved name and cannot be used."));
		return Out;
	}
	// Always refuse characters an object name can't hold (e.g. '/', '.', ':'), even when Verse.EnforceIdentifierNames is
	// off. The Verse naming rules are checked by SceneGraphUtil::RenameEntity below.
	FText Reason;
	if (!FName::IsValidXName(TrimmedName, GetInvalidEntityNameChars(), &Reason))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' is not a valid entity name: %s"), *TrimmedName, *Reason.ToString()));
		return Out;
	}

	// CanRenameEntity does not cover the engine's own roots, whose names are structural.
	if (IsEngineOwnedRoot(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' is a root entity the engine created and owns; it cannot be renamed."),
			*VerseEntity->GetPathName()));
		return Out;
	}

	// CanRenameEntity reports no reason, so name what it refuses; the last arm catches later additions.
	if (!UE::SceneGraphUtil::CanRenameEntity(TNotNull<const verse::entity*>(VerseEntity)))
	{
		if (VerseEntity->HasAnyFlags(RF_ClassDefaultObject))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Cannot rename '%s': it is a prefab's root entity. Rename the prefab asset instead."),
				*VerseEntity->GetPathName()));
		}
		else if (IsInheritedPrefabMember(VerseEntity))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Entity '%s' belongs to a prefab instance and can't be renamed on its own; rename it in the prefab asset instead."),
				*VerseEntity->GetPathName()));
		}
		else
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Entity '%s' cannot be renamed."), *VerseEntity->GetPathName()));
		}
		return Out;
	}

	// The outliner edits only the part before the uniquifying suffix, so re-append the existing suffix.
	FString FullNewName = TrimmedName;
	const FName CurrentName = VerseEntity->GetFName();
	UE::EntityNameHelpers::FUniversallyUniqueObjectNameResult SplitName;
	if (UE::EntityNameHelpers::IsUniversallyUniqueObjectName(CurrentName, &SplitName))
	{
		const FString CurrentLabel = CurrentName.ToString();
		FullNewName += CurrentLabel.RightChop(SplitName.SuffixIndex);
	}

	// Checked after the suffix is appended, which is what carries an otherwise legal name over the
	// limit. An over-long name asserts inside FName, and a dry run misses it: lookup has no limit.
	if (FullNewName.Len() >= NAME_SIZE)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("An entity name must be shorter than %d characters, including its uniquifying suffix."),
			NAME_SIZE));
		return Out;
	}

	// Opens its own transaction, so this tool does not; a dry run rejects a name already taken.
	FText RenameError;
	if (!UE::SceneGraphUtil::RenameEntity(TNotNull<verse::entity*>(VerseEntity), FullNewName, &RenameError))
	{
		if (!RenameError.IsEmpty())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("'%s' is not a valid entity name: %s"), *TrimmedName, *RenameError.ToString()));
			return Out;
		}
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' could not be renamed to '%s'; the name may already be in use alongside it."),
			*VerseEntity->GetPathName(), *FullNewName));
		return Out;
	}

	return MakeEntityInfo(VerseEntity);
}

FSceneGraphEntityInfo USceneGraphEditorSubsystem::DuplicateEntity(UBaseEntity* Entity)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityInfo Out;

	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return Out;
	}

	FText Error;
	if (!UE::SceneGraphEditorUtil::CanDuplicateEntity(TNotNull<const verse::entity*>(VerseEntity), &Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot duplicate '%s': %s"), *VerseEntity->GetPathName(), *Error.ToString()));
		return Out;
	}

	verse::entity* Parent = VerseEntity->GetParentNative();
	if (!Parent)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' has no parent entity to be duplicated under."), *VerseEntity->GetPathName()));
		return Out;
	}
	// The engine duplicate places a root's child at the level root, so a simulation entity's child would land there.
	if (Parent->IsRootEntity() && !IsEngineOwnedRoot(Parent))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot duplicate '%s': duplicating a direct child of the simulation entity '%s' is not supported yet."),
			*VerseEntity->GetPathName(), *Parent->GetPathName()));
		return Out;
	}

	// Both editor Duplicates apply it; past the checks above, only its console variables can refuse.
	if (!UE::SceneGraphUtil::CanExportEntity(TNotNull<const verse::entity*>(VerseEntity)))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' cannot be duplicated: SceneGraph.EntityExport does not allow copying it."),
			*VerseEntity->GetPathName()));
		return Out;
	}

	// Outside a prefab, the engine duplicate asserts on a level without a LevelEntity actor.
	if (!IsVersePrefabTemplate(VerseEntity) && !ALevelEntity::GetLevelEntityActor(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' is not in a level with a LevelEntity actor."), *VerseEntity->GetPathName()));
		return Out;
	}

	const FName BaseName = UE::EntityNameHelpers::GetEntityNameWithoutGuid(VerseEntity->GetFName());
	const FName DuplicateName = UE::EntityNameHelpers::MakeIncrementedEntityName(Parent, BaseName.ToString());

	// DuplicateEntity does not transact; the prefab editor's Duplicate wraps it the same way.
	FScopedTransaction Transaction(LOCTEXT("DuplicateEntity", "Duplicate Entity"));
	verse::entity* Copy = UE::SceneGraphUtil::DuplicateEntity(TNotNull<const verse::entity*>(VerseEntity), DuplicateName);
	if (!Copy)
	{
		Transaction.Cancel();
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Failed to duplicate entity '%s'."), *VerseEntity->GetPathName()));
		return Out;
	}
	return MakeEntityInfo(Copy);
}

void USceneGraphEditorSubsystem::SaveEntities(const TArray<UBaseEntity*>& Entities)
{
	using namespace UE::SceneGraphScripting;

	if (!ValidateNoPlaySession())
	{
		return; // Already raised an error.
	}
	if (Entities.IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("No entities were provided."));
		return;
	}

	TArray<UPackage*> Packages;
	for (UBaseEntity* Entity : Entities)
	{
		verse::entity* VerseEntity = ResolveEditableEntity(Entity);
		if (!VerseEntity)
		{
			return; // Already raised an error.
		}
		UPackage* EntityPackage = VerseEntity->GetExternalPackage();
		if (EntityPackage == nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("Entity '%s' has no file of its own. It is stored in '%s': save that level, prefab or entity instead."),
				*VerseEntity->GetPathName(), *GetNameSafe(VerseEntity->GetPackage())));
			return;
		}
		Packages.AddUnique(EntityPackage);
	}

	if (!UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty=*/ false))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to save the entities. Check the editor log for the reason."));
	}
}

TArray<UObject*> USceneGraphEditorSubsystem::GetSelectedEntities(UObject* Asset) const
{
	using namespace UE::SceneGraphScripting;

	const UTypedElementSelectionSet* SelectionSet = (Asset ? FindAssetEditorSelection(*Asset) : FindLevelEditorSelection()).SelectionSet;
	if (!SelectionSet)
	{
		return {}; // Already raised an error.
	}
	TArray<UObject*> SelectedObjects = SelectionSet->GetSelectedObjects(nullptr);
	SelectedObjects.RemoveAll([](const UObject* Object) { return !Object || (!Object->IsA<verse::entity>() && !Object->IsA<verse::component>()); });
	return SelectedObjects;
}

void USceneGraphEditorSubsystem::SelectEntities(const TArray<UObject*>& Entities, UObject* Asset)
{
	using namespace UE::SceneGraphScripting;

	const FEditorSelection EditorSelection = Asset ? FindAssetEditorSelection(*Asset) : FindLevelEditorSelection();
	if (!EditorSelection.SelectionSet)
	{
		return; // Already raised an error.
	}

	// Every element is resolved before the selection changes, so an object that can't be selected leaves it untouched.
	TArray<FTypedElementHandle> ElementHandles;
	ElementHandles.Reserve(Entities.Num());
	for (const UObject* Object : Entities)
	{
		FTypedElementHandle ElementHandle = AcquireSelectionElement(Object, EditorSelection.World);
		if (!ElementHandle)
		{
			const FString Place = Asset ? FString::Printf(TEXT("shown in the editor of '%s'"), *Asset->GetPathName()) : FString(TEXT("placed in a level"));
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not an entity or an entity component %s."), *GetPathNameSafe(Object), *Place));
			return;
		}
		ElementHandles.Add(MoveTemp(ElementHandle));
	}

	EditorSelection.SelectionSet->SetSelection(ElementHandles, FTypedElementSelectionOptions());
	EditorSelection.SelectionSet->NotifyPendingChanges();
}

bool USceneGraphEditorSubsystem::IsEntityVisibleInEditor(UBaseEntity* Entity) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::SceneGraphScripting;

	const verse::entity* VerseEntity = ResolveEntity(Entity);
	const RowHandle Row = VerseEntity ? ResolveVisibilityRow(*VerseEntity) : InvalidRowHandle;
	const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (Row == InvalidRowHandle || !Storage)
	{
		return false; // Already raised an error.
	}
	const FVisibleInEditorColumn* VisibilityColumn = Storage->GetColumn<FVisibleInEditorColumn>(Row);
	return !VisibilityColumn || VisibilityColumn->bIsVisibleInEditor;
}

void USceneGraphEditorSubsystem::SetEntitiesVisibleInEditor(const TArray<UBaseEntity*>& Entities, bool bVisible)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::SceneGraphScripting;

	// Every given entity is resolved before any row is written, so one that can't be hidden leaves the others untouched.
	TArray<verse::entity*> GivenEntities;
	for (UBaseEntity* BaseEntity : Entities)
	{
		verse::entity* Entity = ResolveEntity(BaseEntity);
		if (!Entity || ResolveVisibilityRow(*Entity) == InvalidRowHandle)
		{
			return; // Already raised an error.
		}
		GivenEntities.Add(Entity);
	}

	// Gather the rows of each entity and of everything below it.
	FRowHandleArray Rows;
	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!Storage || !GatherVisibilityRows(GivenEntities, Rows))
	{
		return; // Already raised an error.
	}

	// Write the rows that differ. The tag is what makes the next editor tick push the state to the world.
	const FScopedTransaction Transaction(LOCTEXT("SetEntitiesVisibleInEditor", "Set Entity Visibility"));
	FRowHandleArray ChangedRows;
	for (const RowHandle Row : Rows.GetRows())
	{
		FVisibleInEditorColumn* VisibilityColumn = Storage->GetColumn<FVisibleInEditorColumn>(Row);
		if (VisibilityColumn && VisibilityColumn->bIsVisibleInEditor != bVisible)
		{
			VisibilityColumn->bIsVisibleInEditor = bVisible;
			Storage->AddColumn<FVisibilityChangedTag>(Row);
			ChangedRows.Add(Row);
		}
	}

	if (GUndo && !ChangedRows.IsEmpty())
	{
		GUndo->StoreUndo(GivenEntities[0]->GetWorld(), MakeUnique<FVisibilityColumnChange>(MoveTemp(ChangedRows), bVisible));
	}
}

FSceneGraphPrefabInfo USceneGraphEditorSubsystem::CreatePrefab(
	const FString& FolderPath, const FString& AssetName, TSubclassOf<UBaseEntity> ParentClass)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphPrefabInfo Out;
	if (!ValidateNoPlaySession())
	{
		return Out;
	}
	const TSubclassOf<verse::entity> BaseClass = ResolvePrefabParentClass(ParentClass);
	if (!BaseClass)
	{
		return Out;
	}
	const FString PackageName = MakeNewPrefabPackageName(FolderPath, AssetName);
	if (PackageName.IsEmpty())
	{
		return Out;
	}

	// Not transacted: creating the asset compiles the new class, and an undone compile leaves the class
	// invalid, so the engine's own prefab creation path transacts only the scene-side swap.
	FText PrefabError;
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(BaseClass, AssetName, PackageName, &PrefabError);
	if (!Prefab || !Prefab->GeneratedClass)
	{
		RaisePrefabCreationError(AssetName, PackageName, PrefabError);
		return Out;
	}
	return MakePrefabInfo(Prefab);
}

FSceneGraphPrefabConversion USceneGraphEditorSubsystem::CreatePrefabFromEntities(
	const TArray<UBaseEntity*>& Entities, const FString& FolderPath, const FString& AssetName)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphPrefabConversion Out;
	if (!ValidateNoPlaySession())
	{
		return Out;
	}
	if (Entities.IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("No entities were provided."));
		return Out;
	}

	TArray<TNotNull<verse::entity*>> VerseEntities;
	VerseEntities.Reserve(Entities.Num());
	for (UBaseEntity* Entity : Entities)
	{
		verse::entity* VerseEntity = ResolveEntity(Entity);
		if (!VerseEntity)
		{
			return Out;
		}
		VerseEntities.Emplace(VerseEntity);
	}

	// The entities are grouped under a new parent before being converted, so the grouping has to be
	// possible too. It is checked first because it is the only one of the two that explains itself.
	FText Reason;
	if (!UE::SceneGraphUtil::CanGroupEntities(VerseEntities, &Reason)
		|| !UE::SceneGraphUtil::CanCreatePrefabFromEntities(VerseEntities))
	{
		UKismetSystemLibrary::RaiseScriptError(Reason.IsEmpty()
			? TEXT("A prefab can't be created from these entities.")
			: FString::Printf(TEXT("A prefab can't be created from these entities: %s"), *Reason.ToString()));
		return Out;
	}

	const FString PackageName = MakeNewPrefabPackageName(FolderPath, AssetName);
	if (PackageName.IsEmpty())
	{
		return Out;
	}

	FText PrefabError;
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(AssetName, PackageName, &PrefabError);
	if (!Prefab)
	{
		RaisePrefabCreationError(AssetName, PackageName, PrefabError);
		return Out;
	}

	// Moves the entities into the prefab and swaps an instance in for them; opens its own transaction
	// for the scene-side swap only.
	verse::entity* Instance = UE::SceneGraphUtil::CreatePrefabFromEntities(VerseEntities, Prefab);
	if (!Instance)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Created the prefab '%s' but failed to move the entities into it."), *PackageName));
		return Out;
	}
	if (!Prefab->GeneratedClass)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("The prefab '%s' has no generated class after conversion."), *PackageName));
		return Out;
	}
	Out.Prefab = MakePrefabInfo(Prefab);
	Out.Instance = MakeEntityInfo(Instance);
	return Out;
}

FSceneGraphPrefabList USceneGraphEditorSubsystem::ListPrefabs(const FString& NameFilter, int32 MaxResults) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphPrefabList Result;
	IAssetRegistry& Registry = IAssetRegistry::GetChecked();
	if (Registry.IsLoadingAssets())
	{
		Result.CoverageGaps.AddUnique(ESceneGraphCoverageGap::AssetRegistryLoading);
	}
	TArray<FAssetData> Assets;
	Registry.GetAssets(MakePrefabFilter(), Assets);
	Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.GetObjectPathString() < B.GetObjectPathString(); });
	for (const FAssetData& Asset : Assets)
	{
		const FString AssetName = Asset.AssetName.ToString();
		if (!NameFilter.IsEmpty() && !AssetName.Contains(NameFilter, ESearchCase::IgnoreCase))
		{
			continue;
		}
		++Result.NumMatchingPrefabs;
		if (MaxResults >= 0 && Result.Prefabs.Num() >= MaxResults)
		{
			continue;
		}
		FSceneGraphPrefabSummary& Summary = Result.Prefabs.AddDefaulted_GetRef();
		Summary.PrefabPath = Asset.GetSoftObjectPath();
		Summary.Name = AssetName;
		Summary.PackageName = Asset.PackageName.ToString();
		FString ParentClassPath;
		ReadParentClassTag(Asset, ParentClassPath, Summary.bDerivesFromPrefab);
		if (ParentClassPath.IsEmpty())
		{
			Result.CoverageGaps.AddUnique(ESceneGraphCoverageGap::MissingParentMetadata);
		}
		Summary.ParentClassPath = FSoftClassPath(ParentClassPath);
	}
	return Result;
}

FSceneGraphPrefabInfo USceneGraphEditorSubsystem::GetPrefab(UEntityPrefab* Prefab) const
{
	using namespace UE::SceneGraphScripting;

	UEntityPrefab* Resolved = ResolvePrefab(Prefab);
	return Resolved ? MakePrefabInfo(Resolved) : FSceneGraphPrefabInfo();
}

FSceneGraphPrefabInfo USceneGraphEditorSubsystem::GetPrefabForEntity(UBaseEntity* Entity) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphPrefabInfo Out;
	verse::entity* VerseEntity = ResolveEntity(Entity);
	if (!VerseEntity)
	{
		return Out;
	}

	// bSearchNested walks the archetype chain, which is what reaches the owning prefab from an
	// inherited descendant or from an entity inside another prefab's contents; without it only a
	// prefab's own root resolves.
	UEntityPrefab* Prefab = UE::SceneGraphUtil::GetPrefab(
		TNotNull<const verse::entity*>(VerseEntity), /*bSearchNested=*/ true);
	if (!Prefab)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' does not come from a prefab."), *VerseEntity->GetPathName()));
		return Out;
	}
	UEntityPrefab* Resolved = ResolvePrefab(Prefab);
	return Resolved ? MakePrefabInfo(Resolved) : Out;
}

FSceneGraphPrefabDescription USceneGraphEditorSubsystem::DescribePrefab(UEntityPrefab* Prefab, int32 MaxDepth, int32 MaxEntities,
	bool bIncludeOverrides, bool bDescendIntoNestedInstances, bool bIncludeProperties, bool bIncludeSubobjects) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphPrefabDescription Description;

	UEntityPrefab* Resolved = ResolvePrefab(Prefab);
	verse::entity* RootEntity = Resolved ? Resolved->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (RootEntity == nullptr)
	{
		if (Resolved)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("\"%s\" has no entity default object; it may need compiling."), *Resolved->GetPathName()));
		}
		return Description;
	}

	const UPackage* PrefabPackage = Resolved->GetPackage();

	Description.Prefab = MakePrefabInfo(Resolved);
	Description.PackageName = GetNameSafe(PrefabPackage);
	Description.AccessSpecifier = GetAccessSpecifierString(Resolved);

	TSet<const UEntityPrefab*> ChainSet;
	BuildParentChain(Resolved, Description.ParentChain, ChainSet);
	ReadPrefabVerseData(Resolved, IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(Resolved), /*bIncludeOnlyOnDiskAssets*/ false), Description);

	// The expanded count ignores the walk's limits on purpose: it is the size of the thing, whatever slice of it the
	// caller asked to see
	VisitEntitySubtree(RootEntity, Description.CoverageGaps, [&Description](verse::entity*) { ++Description.NumEntitiesExpanded; });

	const FWalkOptions Options = MakeWalkOptions(MaxDepth, MaxEntities, bIncludeOverrides, bDescendIntoNestedInstances, bIncludeProperties, bIncludeSubobjects, /*bWorld=*/ false);

	FWalkCounters Counters;
	WalkEntityTree(RootEntity, Resolved, ChainSet, PrefabPackage, Options, Description.Entities, Counters);
	EmitClassCounts(Counters, Description.ObjectClassCounts, Description.NumObjectsTotal);

	Description.NumEntitiesReturned = Description.Entities.Num();
	Description.bTruncated = Counters.bTruncated;
	AppendCoverageGaps(Description.CoverageGaps, Counters.CoverageGaps);
	Description.NumAuthoredHere = Counters.NumAuthoredHere;
	Description.NumInheritedFromBase = Counters.NumInheritedFromBase;
	Description.NumNestedPrefabInstanceRoots = Counters.NumPrefabInstanceRoots;
	Description.NumOverriddenProperties = Counters.NumOverriddenProperties;
	Description.NumEntitiesInExternalPackages = Counters.NumEntitiesInExternalPackages;

	LintPrefabDescription(Resolved, Description);

	return Description;
}

void USceneGraphEditorSubsystem::ApplyPrefabEdits(UEntityPrefab* Prefab)
{
	using namespace UE::SceneGraphScripting;

	if (!ValidateNoPlaySession())
	{
		return;
	}

	// The handle alone: a prefab with no generated class is what recompiling is for.
	UEntityPrefab* Resolved = ResolvePrefabHandle(Prefab);
	if (!Resolved)
	{
		return;
	}

	// FKismetEditorUtilities::CompileBlueprint forwards to this same bridge call. Checked before
	// dirtying, so a refusal changes nothing.
	IBlueprintEditorBridge* BlueprintEditorBridge = GetBlueprintEditorBridge();
	if (BlueprintEditorBridge == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("The Blueprint editor is not loaded, so the prefab cannot be compiled."));
		return;
	}

	// Not transacted: an undone compile leaves the class invalid, which is why the engine's own prefab
	// paths keep the compile outside their transactions. SkipSave leaves saving to the caller, as they do.
	Resolved->MarkPackageDirty();
	BlueprintEditorBridge->CompileSynchronously(Resolved, EBlueprintCompileOptions::SkipSave, nullptr);

	// The compile reports through editor UI a tool call cannot see, so read the outcome off the asset.
	if (Resolved->Status == BS_Error || !Resolved->GeneratedClass)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Prefab '%s' failed to compile, so its placed instances were not updated."),
			*Resolved->GetPathName()));
	}
}

void USceneGraphEditorSubsystem::ResetPrefabInstance(UBaseEntity* Entity)
{
	using namespace UE::SceneGraphScripting;

	if (!ValidateNoPlaySession())
	{
		return;
	}
	verse::entity* Instance = ResolvePlacedPrefabInstance(Entity);
	if (!Instance)
	{
		return;
	}

	// ResetEntity does not transact; the editor's own Reset Prefab action wraps it the same way.
	FScopedTransaction Transaction(LOCTEXT("ResetPrefabInstance", "Reset Prefab Instance"));
	if (!UE::SceneGraphEditorUtil::ResetEntity(Instance, /*bExcludeDescendants=*/ false))
	{
		Transaction.Cancel();
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Failed to reset the prefab instance '%s'."), *Instance->GetPathName()));
	}
}

FSceneGraphEntityInfo USceneGraphEditorSubsystem::BreakPrefabInstance(UBaseEntity* Entity)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityInfo Out;
	if (!ValidateNoPlaySession())
	{
		return Out;
	}
	verse::entity* Instance = ResolvePlacedPrefabInstance(Entity);
	if (!Instance)
	{
		return Out;
	}
	// BreakPrefab recreates the entity under a new class, so the path is read while it is still valid.
	const FString InstancePath = Instance->GetPathName();

	// BreakPrefab does not transact; the editor's own Break Prefab action wraps it the same way.
	FScopedTransaction Transaction(LOCTEXT("BreakPrefabInstance", "Break Prefab Instance"));
	verse::entity* Broken = UE::SceneGraphEditorUtil::BreakPrefab(Instance);
	if (!Broken)
	{
		Transaction.Cancel();
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Failed to detach the prefab instance '%s' from its prefab."), *InstancePath));
		return Out;
	}

	// Reported like any other entity this API hands back, so a broken-off instance is interchangeable
	// with the rest. The class differs from the passed entity's: it is now the plain base.
	return MakeEntityInfo(Broken);
}

FSceneGraphEntityInfo USceneGraphEditorSubsystem::ReplaceEntity(UBaseEntity* Entity, TSubclassOf<UBaseEntity> NewClass)
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphEntityInfo Out;
	verse::entity* VerseEntity = ResolveEditableEntity(Entity);
	if (!VerseEntity)
	{
		return Out;
	}
	const TSubclassOf<verse::entity> VerseEntityClass = ResolveClass<verse::entity>(NewClass.Get(), TEXT("entity"), EClassUse::New);
	if (!VerseEntityClass)
	{
		return Out;
	}

	// A replacement destroys the entity first, so it refuses exactly what DeleteEntity refuses.
	if (IsEngineOwnedRoot(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' is a root entity the engine created and owns; it cannot be replaced."), *VerseEntity->GetPathName()));
		return Out;
	}
	if (VerseEntity->HasAnyFlags(RF_ClassDefaultObject))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot replace '%s': it is a prefab's root entity."), *VerseEntity->GetPathName()));
		return Out;
	}
	if (IsInheritedPrefabMember(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Entity '%s' belongs to a prefab instance and can't be replaced on its own; replace the prefab-instance root instead."),
			*VerseEntity->GetPathName()));
		return Out;
	}
	// The editor's replace path destroys through the level entity actor, which a prefab's contents do not have.
	if (IsVersePrefabTemplate(VerseEntity))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' is a prefab's own contents; replacing is available for entities placed in a level."), *VerseEntity->GetPathName()));
		return Out;
	}

	// ReplaceEntity destroys the entity, so the path is read while it is still valid.
	const FString EntityPath = VerseEntity->GetPathName();

	// ReplaceEntity does not transact; the editor's own Replace With Prefab action wraps it the same way.
	FScopedTransaction Transaction(LOCTEXT("ReplaceEntity", "Replace Entity"));
	const TValueOrError<TNotNull<verse::entity*>, FText> Result = UE::SceneGraphEditorUtil::ReplaceEntity(TNotNull<verse::entity*>(VerseEntity), VerseEntityClass);
	if (Result.HasError())
	{
		Transaction.Cancel();
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("Cannot replace entity '%s' with an instance of '%s': %s"), *EntityPath, *VerseEntityClass->GetPathName(), *Result.GetError().ToString()));
		return Out;
	}
	return MakeEntityInfo(Result.GetValue());
}

FSceneGraphOverrideList USceneGraphEditorSubsystem::GetPrefabOverrides(UBaseEntity* Entity, int32 MaxResults) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphOverrideList Out;
	verse::entity* Instance = ResolvePlacedPrefabInstance(Entity);
	if (!Instance)
	{
		return Out;
	}

	// Uncapped on purpose: the cap applies to the creator-facing entries kept below, not to the raw descriptors, some
	// of which are dropped as bookkeeping. The helper walks everything regardless, its count only truncates its output.
	TArray<UE::SceneGraphEditorUtil::FOverrideDesc> OverrideDescriptors;
	UE::SceneGraphEditorUtil::GetUserFacingOverrideDescriptors(Instance, OverrideDescriptors, MAX_int32);

	TArray<const FProperty*> EntryProperties;
	for (const UE::SceneGraphEditorUtil::FOverrideDesc& OverrideDescriptor : OverrideDescriptors)
	{
		if (!OverrideDescriptor.Property || !OverrideDescriptor.Object.Get())
		{
			continue;
		}
		const TOptional<ESceneGraphOverrideOperation> Operation = ToSceneGraphOverrideOperation(OverrideDescriptor.Operation);
		if (!Operation.IsSet() || IsSerializationBookkeeping(Operation.GetValue()))
		{
			continue;
		}
		++Out.NumOverrides;
		if (MaxResults >= 0 && Out.Overrides.Num() >= MaxResults)
		{
			continue;
		}
		// The descriptor names the changed property itself, a struct member included, so the entry describes that property
		// rather than the top-level one its path would start at.
		FSceneGraphOverrideEntry& Override = Out.Overrides.AddDefaulted_GetRef();
		EntryProperties.Add(OverrideDescriptor.Property);
		Override.Object = OverrideDescriptor.Object.Get();
		Override.PropertyPath = OverrideDescriptor.Property->GetName();
		Override.TopLevelProperty = Override.PropertyPath;
		Override.Operation = Operation.GetValue();
		Override.SubObject = OverrideDescriptor.SubObject.Get();
		SetTopLevelProperty(Override, *OverrideDescriptor.Property);
	}
	MarkIntermediateOverrides(Out.Overrides, EntryProperties);
	return Out;
}

FSceneGraphArchetypeReport USceneGraphEditorSubsystem::DescribeArchetypeChain(UObject* Object, int32 MaxChainDepth, bool bIncludeOverrides,
	bool bIncludeProperties) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphArchetypeReport Report;
	if (!Object)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("No object was provided."));
		return Report;
	}
	if (!IsValid(Object))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Object '%s' is pending deletion or otherwise invalid."), *Object->GetPathName()));
		return Report;
	}
	if (!ValidateMaxChainDepth(MaxChainDepth))
	{
		return Report;
	}

	verse::entity* Entity = Cast<verse::entity>(Object);
	ESceneGraphArchetypeSourceRole Role = ESceneGraphArchetypeSourceRole::Entity;
	if (!Entity)
	{
		Entity = Object->GetTypedOuter<verse::entity>();
		if (Object->IsA<verse::component>())
		{
			Role = ESceneGraphArchetypeSourceRole::Component;
		}
		else
		{
			Role = Entity ? ESceneGraphArchetypeSourceRole::Subobject : ESceneGraphArchetypeSourceRole::Object;
		}
	}

	FArchetypeGraphBuilder Builder{ Report, MaxChainDepth, MaxChainDepth, bIncludeOverrides, bIncludeProperties };
	Builder.AddSource(Object, Entity, Role);
	Builder.Finish();
	return Report;
}

FSceneGraphArchetypeReport USceneGraphEditorSubsystem::DescribeArchetypeGraph(UBaseEntity* RootEntity, int32 MaxEntities, int32 MaxObjects,
	int32 MaxChainDepth, bool bIncludeComponents, bool bIncludeSubobjects, bool bIncludeOverrides, bool bIncludeProperties) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphArchetypeReport Report;
	if (!ValidateMaxChainDepth(MaxChainDepth))
	{
		return Report;
	}

	TArray<verse::entity*> Roots;
	if (RootEntity == nullptr)
	{
		TArray<FLevelRoot> LevelRoots;
		if (!RequireEditorLevelRoots(LevelRoots))
		{
			return Report;
		}
		for (const FLevelRoot& LevelRoot : LevelRoots)
		{
			Roots.Add(LevelRoot.Root);
		}
	}
	else
	{
		verse::entity* Selected = ResolveEntity(RootEntity);
		if (Selected == nullptr)
		{
			return Report;
		}
		FLevelRoot SelectedRoot;
		if (!IsVersePrefabTemplate(Selected) && !ResolveEditorSubtree(GatherEditorLevelRoots(), Selected, SelectedRoot))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("'%s' is neither placed in a loaded level nor part of a prefab's contents."), *Selected->GetPathName()));
			return Report;
		}
		Roots.Add(Selected);
	}

	BuildArchetypeGraph(Roots, Report, MaxEntities, MaxObjects, MaxChainDepth, bIncludeComponents, bIncludeSubobjects, bIncludeOverrides, bIncludeProperties);
	return Report;
}

FSceneGraphPrefabPackingContext USceneGraphEditorSubsystem::DescribePrefabPackingContext(UEntityPrefab* Prefab, int32 MaxResults) const
{
	using namespace UE::SceneGraphScripting;

	FSceneGraphPrefabPackingContext Context;
	UEntityPrefab* Resolved = ResolvePrefab(Prefab);
	if (!Resolved)
	{
		return Context;
	}
	IAssetRegistry& Registry = IAssetRegistry::GetChecked();
	const FName PrefabPackageName = Resolved->GetPackage()->GetFName();
	const UClass* GeneratedClass = Resolved->GeneratedClass;
	Context.Prefab = MakePrefabInfo(Resolved);
	Context.AccessSpecifier = GetAccessSpecifierString(Resolved);
	Context.Package = DescribePackingPackage(Registry, PrefabPackageName);
	if (Registry.IsLoadingAssets())
	{
		Context.CoverageGaps.AddUnique(ESceneGraphCoverageGap::AssetRegistryLoading);
	}

	// Derived prefabs: every prefab asset's parent class tag, followed up until it reaches this prefab's class or leaves the registry.
	const FString GeneratedClassPath = GeneratedClass->GetPathName();
	TArray<FAssetData> Assets;
	Registry.GetAssets(MakePrefabFilter(), Assets);
	Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.GetObjectPathString() < B.GetObjectPathString(); });
	TArray<FString> Parents;
	TArray<bool> Inferred;
	TMap<FString, int32> ClassToAsset;
	for (const FAssetData& Asset : Assets)
	{
		FString Parent;
		bool bDerivesFromPrefab = false;
		ReadParentClassTag(Asset, Parent, bDerivesFromPrefab);
		Context.NumPrefabsMissingParentTags += Parent.IsEmpty() ? 1 : 0;
		Parents.Add(Parent);
		FString ClassPath;
		bool bInferred = false;
		ReadGeneratedClassTag(Asset, ClassPath, bInferred);
		Inferred.Add(bInferred);
		Context.NumInferredGeneratedClassPaths += bInferred ? 1 : 0;
		ClassToAsset.Add(ClassPath, Parents.Num() - 1);
	}
	if (Context.NumPrefabsMissingParentTags > 0)
	{
		Context.CoverageGaps.AddUnique(ESceneGraphCoverageGap::MissingParentMetadata);
	}
	for (int32 Index = 0; Index < Assets.Num(); ++Index)
	{
		FString Parent = Parents[Index];
		TSet<FString> Seen;
		int32 Depth = 1;
		while (!Parent.IsEmpty())
		{
			if (Seen.Contains(Parent))
			{
				Context.CoverageGaps.AddUnique(ESceneGraphCoverageGap::ParentClassCycle);
				break;
			}
			if (Parent == GeneratedClassPath)
			{
				++Context.NumDerivedPrefabs;
				if (MaxResults < 0 || Context.DerivedPrefabs.Num() < MaxResults)
				{
					FSceneGraphDerivedPrefab& Derived = Context.DerivedPrefabs.AddDefaulted_GetRef();
					Derived.PrefabPath = Assets[Index].GetSoftObjectPath();
					Derived.ParentClassPath = FSoftClassPath(Parents[Index]);
					Derived.InheritanceDepth = Depth;
					Derived.bGeneratedClassPathInferred = Inferred[Index];
					Derived.Package = DescribePackingPackage(Registry, Assets[Index].PackageName);
				}
				break;
			}
			Seen.Add(Parent);
			const int32* ParentIndex = ClassToAsset.Find(Parent);
			if (!ParentIndex)
			{
				// A native parent, /Script/ or a Verse VNI class, ends a healthy chain; a prefab class the registry does not list does not.
				if (IsPrefabGeneratedClassPath(Parent))
				{
					Context.CoverageGaps.AddUnique(ESceneGraphCoverageGap::ParentClassUnresolved);
				}
				break;
			}
			Parent = Parents[*ParentIndex];
			++Depth;
		}
	}

	TArray<FName> Referencers;
	TArray<FName> Dependencies;
	const bool bReferencersKnown = Registry.GetReferencers(PrefabPackageName, Referencers);
	const bool bDependenciesKnown = Registry.GetDependencies(PrefabPackageName, Dependencies);
	if (!bReferencersKnown || !bDependenciesKnown)
	{
		Context.CoverageGaps.AddUnique(ESceneGraphCoverageGap::PackageReferencesUnavailable);
	}
	auto DescribePackages = [&Registry, MaxResults](TArray<FName>& Packages, TArray<FSceneGraphPackingPackage>& Output, int32& OutCount)
	{
		Packages.Sort(FNameLexicalLess());
		OutCount = Packages.Num();
		for (const FName Package : Packages)
		{
			if (MaxResults >= 0 && Output.Num() >= MaxResults)
			{
				break;
			}
			Output.Add(DescribePackingPackage(Registry, Package));
		}
	};
	DescribePackages(Referencers, Context.ReferencerPackages, Context.NumReferencerPackages);
	DescribePackages(Dependencies, Context.DependencyPackages, Context.NumDependencyPackages);

	TArray<TNonNullPtr<verse::component>> Components;
	for (const FLevelRoot& LevelRoot : GatherEditorLevelRoots())
	{
		VisitEntitySubtree(LevelRoot.Root, Context.CoverageGaps, [&Context, &Registry, &Components, GeneratedClass, MaxResults](verse::entity* Entity)
		{
			if (!Entity->IsA(GeneratedClass))
			{
				return;
			}
			++Context.NumLoadedPlacements;
			if (MaxResults >= 0 && Context.LoadedPlacements.Num() >= MaxResults)
			{
				return;
			}
			FSceneGraphPackingPlacement& Placement = Context.LoadedPlacements.AddDefaulted_GetRef();
			Placement.Entity = MakeEntityInfo(Entity);
			Placement.Archetype = Entity->GetArchetype();
			Placement.bDerivedClass = Entity->GetClass() != GeneratedClass;
			Placement.bNestedInPrefab = FindEnclosingInstanceRoot(Entity) != nullptr;
			Placement.Package = DescribePackingPackage(Registry, Entity->GetPackage()->GetFName());
			CountRootOverrides(Placement, Entity);
			Components.Reset();
			Entity->GetComponents(Components);
			for (const TNonNullPtr<verse::component>& Component : Components)
			{
				CountRootOverrides(Placement, Component);
			}
		});
	}
	return Context;
}

#undef LOCTEXT_NAMESPACE
