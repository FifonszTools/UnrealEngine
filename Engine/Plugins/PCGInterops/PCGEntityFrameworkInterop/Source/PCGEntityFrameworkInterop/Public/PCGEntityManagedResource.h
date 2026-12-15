// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PCGManagedResource.h"
#include "Graph/PCGSourceDataContainer.h"

#include "Entity.h"

#include "PCGEntityManagedResource.generated.h"

class UPCGNode;

UCLASS(MinimalAPI, BlueprintType)
class UPCGManagedEntities : public UPCGManagedResource
{
	GENERATED_BODY()

public:
	//~Begin UPCGManagedResource interface
	virtual bool Release(bool bHardRelease, TSet<TSoftObjectPtr<AActor>>& OutActorsToDelete) override;
	virtual bool ReleaseIfUnused(TSet<TSoftObjectPtr<AActor>>& OutActorsToDelete) override;
	virtual bool MoveResource(const FPCGMoveResourceParams& Params) override;
	virtual void MarkAsUsed() override;
	virtual bool IsManaging(const UObject* InObject) const override;
	virtual bool IsManagingAny(TConstArrayView<const UObject*> InObjects) const override;
	virtual void GetManagedMask(TConstArrayView<const UObject*> InObjects, TBitArray<>& InOutManaged) const override;

#if WITH_EDITOR
	virtual void ChangeTransientState(EPCGEditorDirtyMode NewEditingMode) override;
	virtual void MarkTransientOnLoad() override;
#endif
	//~End UPCGManagedResource interface

#if WITH_EDITOR
	/** Returns the index of Entity in GeneratedEntities, or INDEX_NONE. */
	PCGENTITYFRAMEWORKINTEROP_API int32 FindGeneratedEntityIndex(const verse::entity& Entity) const;
#endif

public:
	UPROPERTY(BlueprintReadOnly, VisibleAnywhere, Category = GeneratedData)
	TArray<TSoftObjectPtr<UObject>> GeneratedEntities; // change to verse::entity when that's possible

	/** Standalone assets generated alongside GeneratedEntities (such as entity-owned UPackedMesh assets) and cleaned up on Release. */
	UPROPERTY(BlueprintReadOnly, VisibleAnywhere, Category = GeneratedData)
	TArray<TSoftObjectPtr<UObject>> GeneratedAssets;

	UPROPERTY(BlueprintReadOnly, VisibleAnywhere, Category = GeneratedData)
	TSoftObjectPtr<UObject> RootEntity; // change to verse::entity when that's possible

	/** When true, soft Release marks this resource unused so a subsequent execute can reuse its entities and standalone assets in place instead of recreating them. */
	UPROPERTY(VisibleAnywhere, Category = GeneratedData)
	bool bSupportsReset = false;
};

/** Entities spawned by Spawn Static Mesh Entities, with the record that maps each one back to the input point it came from. */
UCLASS(MinimalAPI)
class UPCGManagedSpawnedEntities : public UPCGManagedEntities
{
	GENERATED_BODY()

public:
	//~Begin UPCGManagedResource interface
	virtual bool Release(bool bHardRelease, TSet<TSoftObjectPtr<AActor>>& OutActorsToDelete) override;
	//~End UPCGManagedResource interface

#if WITH_EDITORONLY_DATA
	// NOTE: The tracking here is the cheapest way to associate entities with spawnings, is Editor only, and relatively cheap.
	/** The node that spawned GeneratedEntities. Null when there is no record. */
	UPROPERTY()
	TSoftObjectPtr<const UPCGNode> SpawnerNode;

	/** The storage key of the deltas on the spawner input points. */
	UPROPERTY()
	FPCGSourceDataStorageKey SpawnerInputStorageKey;

	/** The world transform of the point each entity in GeneratedEntities was spawned from, at the same index. */
	UPROPERTY()
	TArray<FTransform> SpawnTransforms;

	/** The index in its input data of the point each entity in GeneratedEntities was spawned from, at the same index. */
	UPROPERTY()
	TArray<int32> SpawnPointIndices;
#endif
};