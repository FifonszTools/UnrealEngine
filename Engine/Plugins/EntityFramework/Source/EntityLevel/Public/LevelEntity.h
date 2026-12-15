// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Entity.h"
#include "EntityContainerInterface.h"
#include "EntityReplicationSupport.h"
#include "TransformElements.h"
#include "GameFramework/Actor.h"
#include "SimulationEntity.h"
#include "Subsystems/WorldSubsystem.h"
#include "SceneGraphUtil.h"

#include "SceneGraph.level_entity.gen.h"
#include "SceneGraph.level_subsim_component.gen.h"
#include "LevelEntity.generated.h"

#define UE_API ENTITYLEVEL_API

ENTITYLEVEL_API DECLARE_LOG_CATEGORY_EXTERN(LogEntityLevel, Log, All);

class AEntityProxyActor;
class IConsoleVariable;
class ULevelEntityReregisterSubsystem;
#if defined(WITH_TEDS_PREFAB_INTEGRATION)
namespace UE::Editor::DataStorage
{
	class ICompatibilityProvider;
} // namespace UE::Editor::DataStorage
#endif // WITH_TEDS_PREFAB_INTEGRATION
class UEntityPrefab;

struct FTransactionContext;
struct FSolBuildResults;
struct FUniversallyUniqueObjectNameGenerator;

namespace UE::SceneGraph::Private
{
	// Forward declaration of handler for the proxy actor cvar, so that it
	//  can be friended to use RemoveAllProxies and SyncEntityProxies
	void OnProxyActorsEnabledChanged(IConsoleVariable* InVariable);
}

/** True to preve */
extern UE_API bool GPreventTemporaryActorCreation;
namespace UE::LevelEntityStatics
{
	extern UE_API bool bShowLevelEntityInOutliner;
	extern UE_API bool bAllowLevelEntityPrefabs;
}

namespace verse
{

class level_entity : public entity
{
	LEVEL_ENTITY_DEF();

public:
	virtual bool IsNameStableForNetworking() const override
	{
		// There is always a level_entity in every level and it is created using a deterministic name.
		return true;
	}

#if WITH_EDITOR
protected:
	UE_INTERNAL UE_API virtual void OnPreEditChange(const FChangeInfo& Info) override;
	UE_INTERNAL UE_API virtual void OnPostEditChange(const FChangeInfo& Info) override;
#endif // WITH_EDITOR

public:
	UE_API virtual void ValidateParent(TNotNull<entity*> InParent) const override;
	UE_API virtual bool IsRootEntity() const override;
	UE_API virtual entity* GetParentInternal() const override;
	UE_API virtual void SetParentInternal(entity* InParent) override;
	UE_API virtual void AddedToScene(TNotNull<UWorld*> InWorld) override;

private:

	// The parent entity of this level. Will differ from the Outer since the Outer is the ALevelEntity
	// Is replicated to clients via the NetEntityFactory
	TWeakObjectPtr<entity> ParentAttachedTo;
};

class level_subsim_component : public component
{
	LEVEL_SUBSIM_COMPONENT_DEF();

public:
	TVal<verse::subtype<verse::simulation_entity>> SimulationEntityPrefab{ EDefaultConstructNativeType::UnsafeDoNotUse };
};

} // verse

/*
 * Temporary class which hold all the logic for the entities and components in worlds, 
 * Ultimately this code could be moved into the world itself.
 * But since the entity and components is in a plugin, we are building this inside an actor that can be added to the world later.
 */
UCLASS(MinimalAPI, NotBlueprintable, hidecategories = (Rendering, Replication, Collision, Input, HLOD, Actor, LOD, Cooking, WorldPartition, Networking, Physics, DataLayers), notplaceable)
class ALevelEntity : public AActor, public IEntityContainerInterface, public IEntityReplicationSupport
{
	GENERATED_BODY()

public:
	UE_API ALevelEntity();

#if WITH_EDITOR
	virtual bool CanChangeIsSpatiallyLoadedFlag() const override { return false; }
	virtual bool ActorTypeSupportsDataLayer() const override { return false; }
	virtual bool ActorTypeSupportsExternalDataLayer() const override { return false; }
	virtual bool SupportsExternalPackaging() const override { return false; }
#endif

	UE_API virtual void PostInitProperties() override;
	UE_API virtual void BeginDestroy() override;

	UE_API virtual void PreRegisterAllComponents() override;
	UE_API virtual void UnregisterAllComponents(bool bForReregister = false) override;

	UE_API virtual void Serialize(FArchive& Ar) override;

	virtual bool IsNameStableForNetworking() const override
	{
		// There is always a level_entity in every level and it is created using a deterministic name.
		return true;
	}


protected:
	UE_API TArray<TObjectPtr<verse::entity>> GetEntities(bool bSkipInvalid = false) const;

#if	WITH_EDITOR
	UE_API virtual void PreRenameFromRoot(const FWorldRenameFromRootContext& RenameContext) override;
	UE_API virtual void PostRenameFromRoot(const FWorldRenameFromRootContext& RenameContext) override;
#endif
	UE_API virtual void PreDuplicateFromRoot(FObjectDuplicationParameters& DupParams) override;
	UE_API virtual void PreSaveFromRoot(FObjectPreSaveRootContext ObjectSaveContext) override;
	UE_API virtual void PostSaveFromRoot(FObjectPostSaveRootContext ObjectSaveContext) override;

public:
	// Gets a reference to a previously created entity level or a nullptr if none was found.
	static UE_API ALevelEntity* GetLevelEntityActor(TNotNull<const ULevel*> InLevel);
	static UE_API TNotNull<ALevelEntity*> GetOrCreateLevelEntityActor(TNotNull<ULevel*> InLevel);

	static UE_API ALevelEntity* GetLevelEntityActor(TNotNull<const verse::entity*> InEnitty);
	static UE_API TNotNull<ALevelEntity*> GetLevelEntityActorChecked(TNotNull<const verse::entity*> InEtntity);

#if	WITH_EDITOR
	static UE_API AEntityProxyActor* GetEntityProxyFromUObject(const UObject* InPossibleEntity);
#endif // WITH_EDITOR

	// Returns the relevant simulation entity from the context of a particular level.
	static UE_API verse::simulation_entity* GetSimulationEntity(TNotNull<ULevel*> InLevel);

	inline TNotNull<verse::entity*> GetLevelEntity() const
	{
		// Hack until UHT supports the verse objects
		return CastChecked<verse::entity>(LevelEntity);
	}

	// IEntityContainerInterface interface
	virtual TNotNull<const UObject*> GetContainerObject() const override
	{
		return this;
	}

	virtual TNotNull<verse::entity*> GetContainedEntity() const override
	{
		return GetLevelEntity();
	}

	// Entity manipulation methods
	UE_API TNotNull<verse::entity*> CreateEntity(const UE::SceneGraphUtil::FCreateEntityParams& InParams);
	UE_API TNotNull<verse::entity*> DuplicateEntity(TNotNull<const verse::entity*> SourceEntity, AEntityProxyActor* DestProxy = nullptr, FName NameOverride = NAME_None);
	/**
	 * Duplicates an entity and adds the copy under its parent. For a top-level entity: the level's root entity.
	 * This includes a prefab's contents outside the prefab editor, which belong to no level.
	 * Expects a source that UE::SceneGraphUtil::CanDuplicateEntity accepts.
	 */
	static UE_API TNotNull<verse::entity*> DuplicateEntityAsSibling(TNotNull<const verse::entity*> SourceEntity, FName NameOverride = NAME_None);
	UE_API void AssignDuplicatedEntity(TNotNull<verse::entity*> Entity, AEntityProxyActor* DestProxy = nullptr);
	UE_API void AddEntity(TNotNull<verse::entity*> Entity, AEntityProxyActor* Proxy = nullptr);
	UE_API void DestroyEntity(TNotNull<verse::entity*> Entity, AEntityProxyActor* Proxy = nullptr, bool bKeepProxy = false, UE::SceneGraphAPI::FScopedEntityReferenceCleanup* ReferenceCleanup = nullptr);
	UE_API void SetEntityParent(TNotNull<verse::entity*> Entity, verse::entity* NewParent);
	
	UE_API void NotifyEntityChanged();

	// Setup prefab asset from entity and replace entity with the prefab instance
	UE_API verse::entity* CreatePrefabFromEntity(TNotNull<verse::entity*> SourceEntity, TNotNull<UEntityPrefab*> Prefab);

	// Create an entity and re-parent entities under it. Caller is expected to take care that Entities list is valid to group
	UE_API verse::entity* GroupEntities(TArrayView<const TNotNull<verse::entity*>> SourceEntities);

	/** Cleanup all entities in a level and removes them from the level. */
	UE_API void CleanupAllEntities();

	// Returns true if the entities are currently in the scene.
	UE_API bool AreEntitiesInScene();

	// Add all entities to the simulation if not already done.
	UE_API void AddEntitiesToScene();

	// Removes all entities from the simulation if not already done.
	UE_API void RemoveEntitiesFromScene();

	// Called by the level entity when it enters the scene.
	UE_API void NotifyLevelEntityAddedToScene();

#if WITH_EDITOR
public:
	/**
	 * Broadcast when CreateEntity or DuplicateEntity adds a new entity to a level: placement, duplication, paste and new
	 * child entities. Not for entities that are loaded or restored by undo. Lets editor tools set up the entities users make.
	 */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnEntityCreated, verse::entity* /*Entity*/);
	static UE_API FOnEntityCreated& OnEntityCreated();

	UE_API AEntityProxyActor* GetEntityProxyFromEntity(TNotNull<const verse::entity*> Entity);

	/** Retrieves the name for the table in the data storage that holds the core entity information. */
	static UE_API FName GetEntityDataStorageTableName();

	/** Calls destroy on all entities in a level and removes them from the level. */
	UE_API void DestroyAllEntities();

	UE_API void SyncEntityProxies();

	UE_API bool CanReplaceLevelEntity(FText* OutReason = nullptr) const;

	/**
	 * Replaces the level_entity with a new instance of NewClass, keeping its name and the entities added under it.
	 * Its components and the entities that belong to its prefab's template are not carried over.
	 * Not undoable: do not call it from within a transaction.
	 */
	UE_API TNotNull<verse::level_entity*> ReplaceLevelEntity(TNotNull<TSubclassOf<verse::level_entity>> NewClass);
protected:
	UE_API virtual void PreEditChange(FProperty* PropertyAboutToChange) override;
	UE_API virtual void PreEditChange(FEditPropertyChain& PropertyChainAboutToChange) override;
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	UE_API virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent) override;
	UE_API virtual void PreEditUndo() override;
	UE_API virtual void PostEditUndo() override;

	UE_API void SyncProxyForEntity(TNotNull<verse::entity*> Entity, const AEntityProxyActor* OwnerProxy, TNotNull<UWorld*> World, TMap<TObjectPtr<verse::entity>, TObjectPtr<AEntityProxyActor>>& ExistingEntityProxies);
	UE_API void RemoveProxiesForEntityAndDescendants(TNotNull<verse::entity*> Entity, bool bKeepProxy, bool bResetNotificationState);
	UE_API void HandleObjectsReplaced(const TMap<UObject*, UObject*>& OldToNewInstanceMap);
	UE_API void HandleObjectsReInstantiated(const TMap<UObject*, UObject*>& OldToNewInstanceMap);
	UE_API void HandleCopiedActors(TArray<AActor*>& ActorToCopy);
	UE_API void BeforeUndoRedo(const FTransactionContext& TransactionContext);
	UE_API void AfterUndoRedo(const FTransactionContext& TransactionContext, const bool bSucceeded);
	UE_API void MarkEntityAndOwnedObjectsAsGarbage(TNotNull<verse::entity*> Entity, bool bKeepProxy, UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup);
	static UE_API void HandleDeadObjectReferences(const TSet<UClass*>& DeadClasses, const TSet<UObject*>& ActiveInstances, const TSet<UObject*>& TemplateInstances);
	static UE_API void HandleOnVerseBuildStarted(const TSharedRef<FSolBuildResults>&);
private:
	bool IsVerseObjectInLevel(const UObject* ObjectIn) const;

protected:
	static UE_API void UnregisterEntitiesFromTeds(TArrayView<TObjectPtr<verse::entity>> Entities);

	friend AEntityProxyActor;
	friend void UE::SceneGraph::Private::OnProxyActorsEnabledChanged(IConsoleVariable* InVariable);

	// Set of old objects that were determined to be in this level during HandleObjectsReplaced.
	// Used by HandleObjectsReInstantiated to avoid walking the entity parent chain on
	// newly created objects whose parent pointer hasn't been established yet.
	TSet<UObject*> ObjectsInLevelPendingReInstantiation;

	FDelegateHandle ObjectReplaceHandle;
	FDelegateHandle ObjectsReInstantiatedHandle;
	FDelegateHandle CopiedActorsHandle;
	FDelegateHandle BeforeRedoUndoHandle;
	FDelegateHandle UndoHandle;
	FDelegateHandle RedoHandle;
	static UE_API FDelegateHandle DeadObjectReferenceHandle;
	static UE_API FDelegateHandle OnVerseBuildStartedHandle;
#endif // WITH_EDITOR

	static FDelegateHandle OnLevelAddedHandle;
	static UE_API void OnLevelAdded(ULevel* InLevel, UWorld* InWorld);

	// Delegates to synchronize the various transform change events
	UE_API void ApplyLevelTransform(const FTransform&);
	UE_API void OnTransformUpdated(USceneComponent* UpdatedComponent, EUpdateTransformFlags /*UpdateTransformFlags*/, ETeleportType /*Teleport*/);

	// 	Utility methods to create/update the level_entity
	UE_API void SyncLevelTransform();
	UE_API void CreateLevelEntity();

	// This is needed for the GC referencing table used in the FArchiveReplaceObjectRef used during reinstantiation
	static UE_API void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

protected:
	UE_API bool IsValidWorldForSimulation(TNotNull<const UWorld*> InWorld);
	UE_API void AddAllEntitiesAndCreateProxies();
	UE_API void RemoveAllEntitiesAndProxies();
	UE_API void RemoveAllProxies();

	UE_API TNotNull<verse::entity*> CreateEntityInternal(TNotNull<const UClass*> EntityClass, UObject* EntityOuter, const FTransform* CreationTransform, const ETransformElements TransformComponents, AEntityProxyActor* Proxy, const FName EntityName, EObjectFlags EntityFlags, bool bForceExactName = false, TOptional<bool> EnableReplication = {}, const FUniversallyUniqueObjectNameGenerator* NameGenerator = nullptr);
	UE_API void AddEntityInternal(TNotNull<verse::entity*> Entity, AEntityProxyActor* Proxy);
	UE_API void DestroyEntityInternal(TNotNull<verse::entity*> Entity, AEntityProxyActor* Proxy, bool bKeepProxy, UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup, bool bForce = false);
	UE_API void SyncEntityProxiesInternal();
	UE_API void RefreshOwnedObjects();
	UE_API void DestroyProxyActor(AEntityProxyActor* InProxyActor) const;

public:
	/**
	 * Gives each entity in the tree a universally unique name, except for inherited children.
	 * Inherited children need to keep the original name, otherwise the name-based archetype chain would break.
	 * @param Entity The (root) entity to start renaming from (inclusive).
	 * @param DestProxy The entity's proxy.
	 * @param Outer The entity's outer.
	 * @param NameOverride [optional] The name to use instead of the entity's.
	 */
	UE_API void RenameDuplicatedEntityTree(TNotNull<verse::entity*> Entity, AEntityProxyActor* DestProxy, UObject* Outer, FName NameOverride = NAME_None);
protected:
	
#if WITH_EDITORONLY_DATA
	UPROPERTY(Instanced)
	TArray<TObjectPtr<UObject>> Entities_DEPRECATED;
#endif // WITH_EDITORONLY_DATA

	UPROPERTY(Instanced)
	TObjectPtr<UObject> LevelEntity;

	bool bEntitiesAddedToScene = false;
	bool bSuspendWorldNotification = false;
	bool bSynchingProxies = false;

	// Save classes pointers, needed during re-instantiation as Cast isn't working on old instances because verse compiler replaces them completely.
	static UE_API TObjectPtr<UClass> PrevEntityClass;
	static UE_API TObjectPtr<UClass> PrevComponentClass;

#if WITH_EDITORONLY_DATA
	/** The mapping between entities and there corresponding proxy actors */
	TMap<TObjectPtr<verse::entity>, TObjectPtr<AEntityProxyActor>> EntityProxies;

	/** The complete list of all the entities/components managed by this entity level */
	TSet<TObjectPtr<UObject>> OwnedObjects;
#endif // WITH_EDITORONLY_DATA

	// This class is temporary (see class comment) and should not grow permanent public API for one external mechanism.
	// ULevelEntityReregisterSubsystem needs the same guard state AActor::(Un)RegisterAllComponents itself
	// uses, so it is a friend instead.
	friend class ULevelEntityReregisterSubsystem;

private:
	bool HasSaveableContent() const;
	void ClearTransientFlags();
};

UCLASS(MinimalAPI, collapsecategories, hidden, hidecategories = (Tags, Activation, Cooking, AssetUserData, Collision))
class ULevelEntitySceneComponent : public USceneComponent
{
	GENERATED_BODY()
};

// Obsolete but still referenced by too many assets to be removed. Keeping an empty shell.
UCLASS(MinimalAPI, collapsecategories, hidden, hidecategories = (Tags, Activation, Cooking, AssetUserData, Collision))
class ULevelEntityForwardNotificationComponent : public UActorComponent
{
	GENERATED_BODY()
};

#undef UE_API
