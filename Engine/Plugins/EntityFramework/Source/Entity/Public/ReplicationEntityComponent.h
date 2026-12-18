// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Component.h"

#include "Containers/Array.h"

#include "UObject/CoreNetTypes.h"
#include "UObject/ObjectKey.h"
#include "UObject/ObjectPtr.h"

#include "UpdateConnector.h"

#include "Logging/LogMacros.h"

#include "SceneGraph.replication_component.gen.h"

#include "VerseField.h"

#include "ReplicationEntityComponent.generated.h"

class ASimulationEntity;
class UNetEntityFactory;

struct FEntityAutomationAccess;

namespace UE::Net
{
	class FEntityNetAccess;
	class FEntityReplicationAPI;
	class FRootSimNetAccess;
}

namespace verse
{
	class transform_component;
}

ENTITY_API DECLARE_LOG_CATEGORY_EXTERN(LogNetEntity, Log, All);

namespace UE::Net::Private
{

USTRUCT()
struct FSubObjectEntry
{
	GENERATED_BODY()
public:

	UPROPERTY(Transient)
	TObjectPtr<UObject> SubObject;

	// Store the ELifetimeCondition inside a uint8 to pack more data in the padding bytes
	uint8 NetCondition = 0;

	ELifetimeCondition GetNetCondition() const
	{
		return static_cast<ELifetimeCondition>(NetCondition);
	}

	void SetNetCondition(ELifetimeCondition InNewCondition)
	{
		static_assert(COND_Max <= UINT8_MAX, "ELifetimeCondition is expected to fit inside a uint8 here");
		NetCondition = static_cast<uint8>(InNewCondition);
	}

	bool operator==(const UObject* rhs) const
	{
		return SubObject == rhs;
	}
};

/**
 * Contains the list of direct subobjects of a given parent
 */
USTRUCT()
struct FSubObjectsOfParent
{
	GENERATED_BODY()
public:

	FObjectKey ParentKey;

	UPROPERTY(Transient)
	TArray<FSubObjectEntry> Children;

	bool operator==(FObjectKey rhs) const
	{
		return ParentKey == rhs;
	}
};

/**
* Stores the data sub objects to replicate and the network condition dictating to which connection they can replicate to.
*/
USTRUCT()
struct FReplicatedDataRegistry
{
	GENERATED_BODY()

public:

	bool AddOwnedSubObject(const UObject* Parent, UObject* SubObject, ELifetimeCondition NetCondition);
	bool RemoveOwnedSubObject(const UObject* SubObject);

	void RemoveSubObjectFromParent(const UObject* SubObject);

	/** Returns COND_Max if the subobject is not registered. */
	ELifetimeCondition GetSubObjectNetCondition(const UObject* SubObject) const;

	bool IsRegistered(const UObject* SubObject) const
	{
		return SubObjectToParentMap.Find(SubObject) != nullptr;
	}

	// Returns true if the netcondition was different from the one previously stored
	bool SetSubObjectNetCondition(const UObject* SubObject, ELifetimeCondition NetCondition);

	// Each entry holds a parent and it's direct subobjects 
	// The Entity will have an entry in this list too.
	UPROPERTY(Transient)
	TArray<FSubObjectsOfParent> ChildrenLists;

	// Map of subobjects and the parent that directly owns them.
	// TODO: Will be a list of parent when shared subobjects support is added.
	TMap<FObjectKey /*SubObject*/, FObjectKey /*Parent*/> SubObjectToParentMap;
};

} // end namespace UE::Net::Private


namespace verse 
{

/**
 * Core component that is in charge of adding the entity and it's components to the ReplicationSystem when the game simulation is started.
 * It stores replication settings, filter options, etc.
 * A replication component is auto-created before any component gets initialized in an entity.
 * Note that the component is itself not replicated but auto-created on both the server and client.
 */
class replication_component : public component
{
	REPLICATION_COMPONENT_DEF();

public:

	/** Returns the component classes that were part of the entity but removed during it's lifetime */
	TConstArrayView<UClass*> GetComponentClassesRemoved() const
	{
		return MakeConstArrayView(StableComponentClassesRemoved);
	}

	/** Should the entity by relevant to everyone all the time */
	ENTITY_API bool IsAlwaysRelevant() const;

	/** Does the entity possess a location in the world */
	ENTITY_API bool HasLocation() const;

	/** The level the entity is a part of*/
	ENTITY_API ULevel* GetLevel() const;

	/** The replication component is not replicated. */
	ENTITY_API virtual bool IsSupportedForNetworking() const override;

	/** Enable or disable replication. Can only be called before the entity is part of the scene */
	ENTITY_API void SetReplicationEnabled(bool InEnable);
	
	/** 
	 * Can this entity be replicated or not.
	 * Note that an entity will not replicate if any of it's parents has EnableReplication set to false.
	 * This means that this function might no longer return true once an entity has been AddedToScene.
	 */
	bool IsReplicationEnabled() const
	{
		return EnableReplication && bAreAllParentsReplicating;
	}

	/** Has this entity changed parents during it's lifetime. */
	bool WasEntityReparented() const
	{
		return bWasEntityReparented;
	}

	/** Enable or disable replication */
	ENTITY_API void SetAlwaysRelevant(bool InAlwaysRelevant);

	/**
	 * Make this entity and every descendant always relevant, even when they have a transform.
	 * Descendants pick it up when they start replicating, so it must be set before this entity replicates.
	 * The subtree doesn't keep its ancestors relevant, so it should sit under entities that aren't spatially culled.
	 */
	ENTITY_API void SetSubtreeAlwaysRelevant(bool bInSubtreeAlwaysRelevant);

	/** The list of subobjects replicated with the entity */
	const UE::Net::Private::FReplicatedDataRegistry& GetReplicatedSubObjects() const
	{
		return ReplicatedDataRegistry;
	}

	/** Change the distance at which a spatial entity will no longer be relevant.*/
	ENTITY_API void SetNetCullDistance(double NewValue);
	ENTITY_API void SetNetCullDistance(Eaccessor Accessor, const double NewValue);
	
	/** Returns the current default distance at which a spatial entity will no longer be relevant */
	double GetNetCullDistance() const
	{
		return NetCullDistanceInternal.Get();
	}

	/** Apply a temporary netculldistance on the entity that has priority over the default cull distance. Note that the entity must already be replicating for the overide to be applied. */
	ENTITY_API void SetNetCullDistanceOverride(double NetCullOverride);

	/** Remove the net cull distance override to restore the cull distance of the entity back to it's default value. */
	ENTITY_API void ClearNetCullDistanceOverride();

	/** Apply a static replication priority to an already replicating entity.  Higher values mean the entity is considered for replication more often (default is 1.0). */
	ENTITY_API void SetStaticReplicationPriority(float Priority);

	ENTITY_API void PushReplicatedComponent(TNotNull<verse::component*> StartedComponent);
	ENTITY_API void PopReplicatedComponent(TNotNull<verse::component*> StoppedComponent);

	// Temp until AddReplicatedData is deprecated
	const UObject* GetLastReplicatedComponent() const
	{
		return LastReplicatedComponent.Get();
	}

protected:

	ENTITY_API virtual void OnUninitializing() override;

private:

	friend UNetEntityFactory;

	/** 
	 * Called on the client when a static or dynamic replicated entity has applied all it's initial replicated properties and instantiated it's replicated subobjects. 
	 */
	void OnEntityPostNetInit();

	/**
	 * Called on the client when the entity is no longer replicated and relevant.
	 * For stable entities they might become relevant again and get PostNetInit called on them again. 
	 * For dynamic entities this is a final state.
	 */
	void OnEntityDetached();
	
	//TODO: Deprecate this along with Entity.Net.AddComponentsInBatch
	void OnDynamicComponentNetInit(verse::component* Component);

	/** 
	 * Called from NetEntityFactory::PostInitSubObjects. 
	 * The newly instantiated components in the list have received their replicated properties but no OnReps has been triggered yet.
	 * If the entity is also newly instantiated this is called before OnEntityPostNetInit.
	 */
	void OnComponentsNetInit(TArrayView<const TNotNull<component*>> NewComponents);

	/** Keep a reference to this entity in the parent's replication_component. Then flag that it is stored there */
	void StoreEntityInParent();

private:

	friend UE::Net::FEntityNetAccess;

	// Management methods called in core classes

	/** Callback used to start replication before we trigger BeginSimulation on every component */
	void PreBeginSimulation();

	/** Callback used to stop replication after we triggered EndSimulation on every component */
	void PostEndSimulation();

	/** Register a replicated component during it's initializing step */
	void AddReplicatedComponent(component* Component);
	 	 
	 /** Manage a uninitialized replicated component just before it's fully removed from the entity's component list */
	void UnregisterReplicatedComponent(component* Component);

	/** Start replicating a component during it's begin simulation step */
	void StartReplicatingComponent(component* Component);

	/** Stop replicating a component during it's end simulation step */
	void StopReplicatingComponent(component* ReplicatedComponent);

	bool AddOwnedSubObject(const UObject* Parent, UObject* SubObject, ELifetimeCondition NetCondition);
	void RemoveOwnedSubObject(UObject* SubObject);

	/** Mark the entity has having changed parents. */
	void SetEntityReparented()
	{
		bWasEntityReparented = true;
	}

private:

	friend UE::Net::FRootSimNetAccess;
	friend FEntityAutomationAccess;

	/** 
	 * Used to start replication of an entity well after the entity is Simulating.
	 * This happens when BeginSimulation is triggered before the NetDriver exists.
	 */
	ENTITY_API void StartReplicationPostBeginSim();

	/** Removes simulating entities from the replication system and resets internal state. */
	ENTITY_API void StopReplicationDuringSim();

private:
	
	// Add garbage collection references via this function.
	ENTITY_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
	ENTITY_API virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;

	// component interface
	ENTITY_API virtual void OnInitializedInternal() override;
	ENTITY_API virtual void OnAddedToSceneInternal() override;
	ENTITY_API virtual void OnRemovingFromSceneInternal() override;

	/** Try to start replication of the entity, can fail if the NetDriver does not exist. */
	void StartReplication();

	/** Try to stop replication of the entity if it is currently replicating. */
	void StopReplication();

	/** Temporarely store a stable child entity while it is parentless to prevent it from being GC'd */
	void StoreStableChildEntity(verse::entity* ChildEntity);
	/** Remove a stored stable child entity from the cache */
	void RemoveStoredStableChildEntity(verse::entity* ChildEntity);

	/** Add a component in the entity (client only) */
	bool RegisterComponentToEntity(verse::component* Component);
	bool RegisterComponentsToEntity(TArrayView<const TNotNull<component*>> Components);

	void RegisterTransformConnector();
	void UnregisterTransformConnector();

	/** Callback triggered when the entity's transform_component was updated */
	void OnTransformChanged(float DeltaTime);

	/** Find all VerseAssets owned by the entity and request to async load them before the entity can be Simulated.  */
	bool PreloadAllAssets();
	
	/** 
	 * Find all VerseAssets of a set of component and queue an async load request to preload them before the components can start Simulating.
	 * All the components in the set will be delayed from simulating even if one individual component is preloading.
	 * This preserves the group relationship so we prevent inter-dependency problems between the components
	 * @return True if a preloading request was queued. False if the components can be added immediately
	 */
	bool PreloadComponentsAssets(TArrayView<const TNotNull<component*>> Components);

	/* Remove this subobject from the registry and all children he owns. Optionally returns the list of subobjects that have been removed */
	void DestroySubObjectTreeOf(UObject* Parent, TArray<UObject*>& OutSubObjectsRemoved);

	/* Build the list of subobjects owned by the Parent and it's children. */
	void BuildSubObjectTreeRecursive(FObjectKey ParentKey, TArray<UObject*>& OutSubObjects, TArray<int32>& OutChildrenListIndexes) const;

private:

	/** Cached pointer of this entity's transform component */
	TObjectPtr<transform_component> CachedTransformComponent;
	FUpdateConnector OnTransformChangedConnector;

	/** Collection of replicated subobjects of this entity */
	UE::Net::Private::FReplicatedDataRegistry ReplicatedDataRegistry;

	/** List of stable component classes that used to be part of this entity.  */
	TArray<TObjectPtr<UClass>> StableComponentClassesRemoved;

	/** *Client Only* Cache of removed stable components kept alive on the client in case they get added back by the server later. */
	TArray<TObjectPtr<UObject>> StableComponentsRemovedCache;
	/** *Client Only* Cache of parentles stable children entities we want to keep alive until they are relevant again */
	TArray<TObjectPtr<UObject>> StableChildEntitiesCache;

	TPtr<double> NetCullDistanceInternal;

	/** Store the last component added to Iris. This is used to replicate components in their Added order.*/
	FWeakObjectPtr LastReplicatedComponent;

	/** *Client only* has the entity and it's subobject received all it's initial replicated properties */
	bool bIsEntityNetInit:1 = false;

	/** 
	 * When true it means all the parents of the entity has replication enabled on them. 
	 * When false it means this entity cannot be replicated due to it's parent. 
	 * Defaults to true when the entity is uninitialized and parent-less. 
	 */
	bool bAreAllParentsReplicating:1 = true;

	/** *Client only* Set to true if this stable entity was detached when it was no longer relevant and is stored in it's parent replication_component */
	bool bIsDetachedStableEntity:1 = false;

	/** *Server only* Becomes true when a stable entity gets added to a different parent and becomes dynamic. */
	bool bWasEntityReparented:1 = false;

	/** *Server only* Is the entity added to Iris and considered actively replicating */
	bool bIsAddedToIris:1 = false;

	/** If we have an async load request for this entity's assets. */
	bool bRunningAsyncLoadRequests:1 = false;

	/** *Server only* This entity and its descendants are always relevant. */
	bool bSubtreeAlwaysRelevant:1 = false;

	//TODO: Would be nice if these were bitfields...
	/** Defaults to true, users can set to false to prevent the entity from replicating.  */
	TVal<bool> EnableReplication;
	TVal<bool> AlwaysRelevant;
};

} // verse

namespace UE::Net
{

/** Utility class to allow private methods to be called by core entity and component code. */
class FEntityNetAccess
{
private:
	friend class verse::entity;
	friend class verse::component;
	friend class FSceneGraphNetAPI;

	static void PreBeginSimulation(verse::replication_component* RepComp)
	{
		RepComp->PreBeginSimulation();
	}

	static void PostEndSimulation(verse::replication_component* RepComp)
	{
		RepComp->PostEndSimulation();
	}

	static void AddReplicatedComponent(verse::replication_component* RepComp, verse::component* NewReplicatedComponent)
	{
		RepComp->AddReplicatedComponent(NewReplicatedComponent);
	}

	static void StartReplicatingComponent(verse::replication_component* RepComp, verse::component* Component)
	{
		RepComp->StartReplicatingComponent(Component);
	}

	static void StopReplicatingComponent(verse::replication_component* RepComp, verse::component* Component)
	{
		RepComp->StopReplicatingComponent(Component);
	}

	static bool AddSubObject(verse::replication_component* RepComp, const UObject* Parent, UObject* SubObject, ELifetimeCondition NetCondition)
	{
		return RepComp->AddOwnedSubObject(Parent, SubObject, NetCondition);
	}

	static void RemoveSubObject(verse::replication_component* RepComp, UObject* SubObject)
	{
		RepComp->RemoveOwnedSubObject(SubObject);
	}

	static void SetEntityReparented(verse::replication_component* RepComp)
	{
		RepComp->SetEntityReparented();
	}

	static void UnregisterReplicatedComponents(verse::entity* Entity, const TArray<TNotNull<verse::component*>>& RemovedComponents);
};

class FRootSimNetAccess
{
private:
	friend ASimulationEntity;

	static void StartReplicationPostBeginSim(verse::replication_component* RepComp)
	{
		RepComp->StartReplicationPostBeginSim();
	}

	static void StopReplicationDuringSim(verse::replication_component* RepComp)
	{
		RepComp->StopReplicationDuringSim();
	}
};

} // end namespace UE::Net
