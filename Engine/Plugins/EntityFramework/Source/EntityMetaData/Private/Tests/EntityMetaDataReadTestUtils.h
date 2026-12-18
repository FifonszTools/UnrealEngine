// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Build.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Tests/EntityMetaDataTestUtils.h"
#include "EntityMetaDataTestHooksPrivate.h"
#include "EntityWorldMetaData.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/Read/TransformComponentMetaData.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataResolve.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Compose/EntityMetaDataCompose.h"
#include "MetaData/MeshComponentMetaDataMaterials.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Tests/Compose/EntityMetaDataComposeTestHooks.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"

/**
 * Helpers shared by the entity metadata tests that read composed metadata: a scanned store composed, the resolved entity tree of a store or a
 * world and what its nodes read, and the component readers over a composed record. The record and scan helpers are in
 * EntityMetaDataTestUtils.h.
 */
namespace UE::EntityMetaData::Tests::Utils
{

/** The class of the record's mesh component, or an empty path. */
inline FTopLevelAssetPath GetMeshComponentClassOfRecord(const FEntityMetaDataComposedRecord& InRecord)
{
	const FEntityMetaDataComposedComponent* Component = InRecord.FindComponentOfKeyType<verse::mesh_component>();
	return Component != nullptr ? Component->ClassPath : FTopLevelAssetPath();
}

/**
 * The status a dev tool counts a read under: InStatus itself when it is one of the statuses EReadStatus declares, Unavailable for
 * any other value (a status added later), which the tool does not know how to show.
 */
inline UE::EntityMetaData::Read::EReadStatus GetKnownReadStatus(UE::EntityMetaData::Read::EReadStatus InStatus)
{
	using UE::EntityMetaData::Read::EReadStatus;
	switch (InStatus)
	{
	case EReadStatus::Valid:
	case EReadStatus::Stale:
	case EReadStatus::Unavailable:
	case EReadStatus::NotPresent:
		return InStatus;
	default:
		return EReadStatus::Unavailable;
	}
}

/** The values of a live mesh component (UE::EntityMetaData::Read::ReadLiveMeshComponentValues). */
inline FEntityMetaDataMeshComponentValues ReadLiveMeshValues(const verse::mesh_component& InMesh)
{
	FEntityMetaDataMeshComponentValues Values;
	UE::EntityMetaData::Read::ReadLiveMeshComponentValues(InMesh, Values);
	return Values;
}

/**
 * The materials the record's mesh component draws InMeshAsset with: its material values
 * (UE::EntityMetaData::Read::BuildMeshComponentMaterials) built into instances (UE::EntityMetaData::Read::BuildMaterialInstances).
 *
 * @return BuildMaterialInstances' result: whether any slot is overridden. False, OutMaterials empty, when the record has no material values.
 */
inline bool BuildRecordMaterials(const FEntityMetaDataComposedRecord& InRecord, const UObject& InMeshAsset, UObject* InMIDOuter, TArray<TObjectPtr<UMaterialInterface>>& OutMaterials)
{
	OutMaterials.Reset();
	FEntityMetaDataMeshComponentMaterials Materials;
	return UE::EntityMetaData::Read::BuildMeshComponentMaterials(InRecord, Materials) && UE::EntityMetaData::Read::BuildMaterialInstances(Materials, InMeshAsset, InMIDOuter, OutMaterials);
}

/**
 * BuildRecordMaterials over the record's own mesh asset (UE::EntityMetaData::Read::GetMeshAssetPathFromRecord), loaded. False when it does not
 * load.
 */
inline bool BuildRecordMaterials(const FEntityMetaDataComposedRecord& InRecord, UObject* InMIDOuter, TArray<TObjectPtr<UMaterialInterface>>& OutMaterials)
{
	OutMaterials.Reset();
	const FSoftObjectPath MeshPath = UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(InRecord);
	const UObject* MeshAsset = MeshPath.IsNull() ? nullptr : MeshPath.TryLoad();
	return MeshAsset != nullptr && BuildRecordMaterials(InRecord, *MeshAsset, InMIDOuter, OutMaterials);
}

/** Scans the map saved at InMapPath (a long package name) and the packages its entities are saved in into OutStore, then composes it. */
inline void ScanAndComposeMap(const FString& InMapPath, UEntityClassMetaData* InClassMetaData, FEntityMetaDataStore& OutStore)
{
	FScanOptions Options;
	Options.ClassProvider = InClassMetaData;
	ScanPackageMetaData(FPackageName::LongPackageNameToFilename(InMapPath, FPackageName::GetMapPackageExtension()), FName(*InMapPath), Options, OutStore);
	Compose::ComposeDirtyEntities(InClassMetaData, OutStore);
}

/**
 * For every record of InStore (a world's store or a prefab template store, composed), compares the level's operations computed from its saved
 * record alone (UE::EntityMetaData::Tests::Hooks::GetLevelComponentOperations) with the operations the fold decodes for it, in the fold's report
 * of the record folded again with the inputs compose used (UE::EntityMetaData::Compose::Private::ComposeRecord). InLabel names the store in the
 * test's messages. A record that has a
 * components delta but was read without its package's classes is left out (compose refuses such a record). A level whose operations cannot be
 * computed (its base is unavailable, so compose reads the level over nothing) must have no operation decoded either, and is not counted.
 * Adds each compared record's operations to InOutNumByOperation; returns the number of records compared. Defined with the test it was made
 * for (EntityMetaDataComposedRecordTest.cpp), which includes the module-private headers of compose and the test hooks (EntityMetaDataComposePrivate.h, EntityMetaDataTestHooksPrivate.h).
 */
int32 CompareLevelComponentOperations(FAutomationTestBase& InTest, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, const FString& InLabel, TMap<EOverriddenPropertyOperation, int32>& InOutNumByOperation);

/**
 * A resolved entity tree of InStore, built: what a test reads an entity through, a record or a template-only entity alike (its node, with the
 * node readers of EntityMetaDataNodeReaders.h). Make it once the store is composed; after the store changes, make it again (or give it the
 * store's changes and flush it, as UEntityWorldMetaData does for a world).
 *
 * Example: a hand-made store with the record Truck_1, an instance of a prefab P_Truck whose template has a child Trailer:
 * MakeBuiltTree(Store, ClassMetaData)->FindByStoreEntity(Truck_1's id) is Truck_1's node, and FindChild of it named Trailer is Trailer's.
 */
inline TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> MakeBuiltTree(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData)
{
	TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = MakeUnique<UE::EntityMetaData::Read::FResolvedEntityTree>(InStore, InClassMetaData);
	UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(*Tree);
	return Tree;
}

/**
 * The resolved entity tree of InWorld's store (UEntityWorldMetaData::GetResolvedTree), built and flushed: the store's changes since the last
 * frame are applied first, so the nodes are those of the store as it is. Null when the world has no world metadata, or when a listener of the
 * tree turned the metadata off during the build or the flush (the tree went with its world metadata).
 */
inline UE::EntityMetaData::Read::FResolvedEntityTree* GetFlushedWorldTree(const UWorld* InWorld)
{
	UEntityWorldMetaData* MetaData = UEntityWorldMetaData::Get(InWorld);
	if (MetaData == nullptr || !MetaData->HasResolvedTree())
	{
		return nullptr;
	}
	UE::EntityMetaData::Read::FResolvedEntityTree* Tree = MetaData->GetResolvedTree();
	if (Tree != nullptr)
	{
		Tree->FlushPendingChanges();
	}
	return MetaData->HasResolvedTree() ? Tree : nullptr;
}

/** What a template-only entity reads from metadata (GetTemplateOnlyEntities). */
struct FTemplateOnlyEntity
{
	/**
	 * The composed record the entity reads its values from (its class chain's), or null when it has none. Valid while the FMetaDataUseScope the
	 * caller of GetTemplateOnlyEntities holds is.
	 */
	const FEntityMetaDataComposedRecord* Record = nullptr;

	/** The entity's world transform (UE::EntityMetaData::Read::BuildWorldTransform); identity when it has none. */
	FTransform WorldTransform = FTransform::Identity;

	/**
	 * The status of the world transform read: WorldTransform is the metadata's answer when it is Valid, Stale or NotPresent (no transform of
	 * its own: identity), and not to be relied on when it is Unavailable.
	 */
	UE::EntityMetaData::Read::EReadStatus WorldTransformStatus = UE::EntityMetaData::Read::EReadStatus::Unavailable;
};

/**
 * The template-only entities of InStore (the template-only nodes of its resolved entity tree), by path (FResolvedEntityTree::GetPath): the
 * entities loading creates from a prefab that gained them after the placing package was saved, which have no record of their own. For a test
 * that walks a loaded world's live entities: a live entity without a record is one of these, or a failure.
 *
 * Example: the gym's Case43_UnsavedPrefabChild, an instance of the prefab Prefab_LateChild, whose child AddedAfterMapSave the prefab gained
 * after the gym map was saved.
 *
 * Edge case: Record points into the class metadata's cache; do not keep the map past a save or a deletion of a prefab, or a Verse build. The
 * caller holds a FMetaDataUseScope across the call and every use of the map's records.
 */
inline TMap<FSoftObjectPath, FTemplateOnlyEntity> GetTemplateOnlyEntities(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData)
{
	TMap<FSoftObjectPath, FTemplateOnlyEntity> Entities;
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = MakeBuiltTree(InStore, InClassMetaData);
	Tree->ForEachDepthFirst([&Tree, &Entities](UE::EntityMetaData::Read::FResolvedEntityId Node, int32 Depth)
	{
		if (Tree->HasStoreEntity(Node))
		{
			return;
		}
		FTemplateOnlyEntity& Out = Entities.Add(Tree->GetPath(Node));
		Out.Record = UE::EntityMetaData::Read::FindComposedRecord(*Tree, Node);
		Out.WorldTransformStatus = UE::EntityMetaData::Read::BuildWorldTransform(*Tree, Node, Out.WorldTransform).Status;
	});
	return Entities;
}

/**
 * The names of the components the own record of the entity InId of InStore is read over, exactly as compose reads it
 * (UE::EntityMetaData::Tests::Hooks::FindInheritedComponentNames): the inherited composed record's Components, ShadowedComponents and
 * UncomposedComponents, with the compose mode compose decides. What UE::EntityMetaData::Record::DecodeComponentsDelta needs to keep every
 * operation the record holds: a modification or a removal of a name no parent level has is dropped, as loading drops it. Empty when the
 * entity inherits no level, when its class is a placeholder (compose reads its own additions only), when it has no record, and when compose
 * reads nothing of its record (its base cannot be read).
 */
inline TArray<FName> GetInheritedComponentNames(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UE::EntityMetaData::FEntityMetaDataId InId, UEntityClassMetaData* InClassMetaData)
{
	TArray<FName> Names;
	UE::EntityMetaData::Tests::Hooks::FindInheritedComponentNames(InStore, InId, InClassMetaData, Names);
	return Names;
}

/**
 * The mesh component values a consumer reads from metadata alone: the mesh component's class defaults with the entity's composed
 * record applied (UE::EntityMetaData::Read::BuildMeshComponentValues), for the node InNode of InTree. False when the entity has no record or
 * no mesh component.
 */
inline bool ResolveMeshValues(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode, FEntityMetaDataMeshComponentValues& OutValues)
{
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(InTree, InNode);
	return Record != nullptr && UE::EntityMetaData::Read::BuildMeshComponentValues(*Record, OutValues);
}

/** The mesh asset the mesh component of the node InNode of InTree draws, from its composed record alone; empty when there is none. */
inline FSoftObjectPath ResolveMeshPath(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode)
{
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(InTree, InNode);
	return Record != nullptr ? UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(*Record) : FSoftObjectPath();
}

/** The local transform of the node InNode of InTree from its composed record alone; false when it has no transform component in the record. */
inline bool ResolveLocalTransform(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode, FTransform& OutLocal)
{
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(InTree, InNode);
	FEntityMetaDataTransformComponentValues Values;
	if (Record == nullptr || !UE::EntityMetaData::Read::BuildTransformComponentValues(*Record, Values))
	{
		return false;
	}
	OutLocal = Values.LocalTransform;
	return true;
}

/**
 * Checks every removal placeholder the scan read into InStore, and into the template store of every prefab class InStore's entities are
 * instances of (their parent classes and the prefabs nested in their templates included): the archetype path the metadata computes for
 * the child a placeholder names (UE::EntityMetaData::Tests::Hooks::GetRemovalPlaceholderArchetypePath, the path a placeholder is matched with) must
 * equal the placeholder's tag, which is the path the save wrote. Returns the number of placeholders checked; InLabel prefixes each error.
 */
inline int32 CheckRemovalPlaceholderArchetypePaths(FAutomationTestBase& InTest, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, const FString& InLabel)
{
	using namespace UE::EntityMetaData;
	// Stores and Classes keep pointers into the class metadata across lookups: no class is dropped until the end of the walk
	const FMetaDataUseScope UseScope;
	int32 NumChecked = 0;
	TArray<const FEntityMetaDataStore*> Stores = { &InStore };
	TSet<const FEntityClassMetaData*> Classes;
	for (int32 StoreIndex = 0; StoreIndex < Stores.Num(); ++StoreIndex)
	{
		const FEntityMetaDataStore& Current = *Stores[StoreIndex];
		Current.ForEachEntity([&](FEntityMetaDataId Id)
		{
			// The prefab classes to visit next: this entity's class and its parents
			for (const FEntityClassMetaData* Class = InClassMetaData != nullptr ? InClassMetaData->FindOrLoad(Current.GetClassPath(Id)) : nullptr; Class != nullptr && !Classes.Contains(Class); Class = InClassMetaData->FindOrLoad(Class->ParentClassPath))
			{
				Classes.Add(Class);
				Stores.AddUnique(&Class->Templates);
			}
			const TArray<FSoftObjectPath>* Placeholders = Current.FindRemovalPlaceholderPaths(Id);
			if (Placeholders == nullptr)
			{
				return;
			}
			for (const FSoftObjectPath& Tag : *Placeholders)
			{
				++NumChecked;
				const FSoftObjectPath Computed = Tests::Hooks::GetRemovalPlaceholderArchetypePath(Current, Id, Tag, InClassMetaData);
				InTest.TestEqual(*FString::Printf(TEXT("%s: the archetype path computed for the child a placeholder of '%s' names equals its saved tag"), *InLabel, *Current.GetEntityPath(Id).ToString()), Computed.ToString(), Tag.ToString());
			}
		});
	}
	return NumChecked;
}

} // namespace UE::EntityMetaData::Tests::Utils

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
