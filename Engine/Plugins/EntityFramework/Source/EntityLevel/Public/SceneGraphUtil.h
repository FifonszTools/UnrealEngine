// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SubclassOf.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Entity.h" // GetComponentByType, FForEachEntityHelper
#include "Engine/World.h"
#include "Logging/LogMacros.h"
#include "Misc/Iteration.h"
#include "TransformElements.h"

// TODO: This is a place to place scene graph and entity helper functions that do not have editor 
// module dependencies and therefore could be called from a runtime module

class AActor;
class FString;
class UEntityPrefab;
class AEntityProxyActor;
class ULevel;
class UStaticMesh;
class UWorld;
struct FAssetIdentifier;
struct FUniversallyUniqueObjectNameGenerator;

namespace verse
{
	class entity;
}

namespace UE::SceneGraphUtil
{
	static constexpr FStringView DefaultClassPrefix(TEXTVIEW("Prefab_"));
	static constexpr FStringView DefaultGroupPrefix(TEXTVIEW("Group_"));

	/**
	 * Calls the provided function on each component of a specific type in the subtree rooted at given entity.
	 */
	template <typename ComponentType>
	void ForEachComponentInSubtreeOfType(verse::entity* Entity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<ComponentType*> Component)> FunctionToCall)
	{
		if (!Entity)
		{
			return;
		}

		FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [&FunctionToCall](TNotNull<verse::entity*> Entity)
		{
			if (ComponentType* Component = Entity->GetComponentByType<ComponentType>())
			{
				FunctionToCall(Component);
			}
			return true;
		});
	}
	template <typename ComponentType>
	void ForEachComponentInSubtreeOfType(const verse::entity* Entity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<const ComponentType*> Component)> FunctionToCall)
	{
		// Route to the non-const version because we know that FunctionToCall will not modify it
		ForEachComponentInSubtreeOfType(const_cast<verse::entity*>(static_cast<const verse::entity*>(Entity)), FunctionToCall);
	}

	/* Struct of  parameters passed to the CreateEntity function. */
	struct FCreateEntityParams
	{
		ENTITYLEVEL_API FCreateEntityParams(const UWorld* InWorld, TSubclassOf<verse::entity> InEntityType = verse::entity::StaticClass());

		FCreateEntityParams(ULevel* InLevel, TSubclassOf<verse::entity> InEntityType = verse::entity::StaticClass())
			: EntityType(InEntityType)
			, Level(InLevel)
		{}
		
		FCreateEntityParams(TNotNull<verse::entity*> InParent, TSubclassOf<verse::entity> InEntityType = verse::entity::StaticClass())
			: EntityType(InEntityType)
			, Level(InParent->GetLevel())
			, ParentEntity(InParent)
		{}

		/** Required: EntityType of the new entity to create */
		TSubclassOf<verse::entity> EntityType;

		/** Required: level where to create this entity in */
		ULevel* Level = nullptr;

		/** Optional: the initial transform if any */
		TOptional<FTransform> InitialTransform;

		/** Optional: the elements of the transform to set/overrides */
		ETransformElements TransformedElements = ETransformElements::All;

		/** Optional: proxy actor of this created entity if any */
		AEntityProxyActor* ProxyActor = nullptr;

		/** Optional: entity name to use when creating the entity and when the proxy is null, otherwise it will be ignored and use the proxy name */
		FName EntityName = NAME_None;

		/** Optional: parent entity of this created entity if any */
		verse::entity* ParentEntity = nullptr;

		/** Optional: entity flags to use when creating the object */
		EObjectFlags EntityFlags = RF_NoFlags;

		/** Optional: enable entity replication */
		TOptional<bool> EnableReplication;

		/** Optional: generator session for deterministic universally unique entity names; nullptr uses default naming */
		const FUniversallyUniqueObjectNameGenerator* NameGenerator = nullptr;

		// Optional parameters setters
		FCreateEntityParams& SetInitialTransform(const FTransform& InInitialTransform) { InitialTransform = InInitialTransform; return *this; }
		FCreateEntityParams& SetTransformedElements(ETransformElements InTransformedElements) { TransformedElements = InTransformedElements; return *this; }
		FCreateEntityParams& SetProxyActor(AEntityProxyActor* InProxyActor) { ProxyActor = InProxyActor; return *this; }
		FCreateEntityParams& SetEntityName(FName InEntityName) { EntityName = InEntityName; return *this; }
		FCreateEntityParams& SetEntityFlags(EObjectFlags InEntityFlags) { EntityFlags = InEntityFlags; return *this; }
		FCreateEntityParams& SetParentEntity(verse::entity* InParentEntity) { ParentEntity = InParentEntity; return *this; }
		FCreateEntityParams& SetReplicates(bool InReplicates) { EnableReplication = InReplicates; return *this; }
		FCreateEntityParams& SetNameGenerator(const FUniversallyUniqueObjectNameGenerator* InNameGenerator) { NameGenerator = InNameGenerator; return *this; }
	};

	/**
	 * Create a new entity into the specified world
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Creation parameters
	 * @return the created entity
	 */
	ENTITYLEVEL_API TNotNull<verse::entity*> CreateEntity(const FCreateEntityParams& InParams);

	/**
	 * Gets the transform of the component if it has a transform component. Game thread only. Use GetEntityTransformDirect if this can be called from other threads.
	 *
	 * @param bFallBackToParentTransform If true and the input entity does not have a transform component,
	 *  goes up the hierarchy to find the closest parent transform (i.e. falls back to GetParentTransform).
	 * @return true if a transform was found
	 */
	ENTITYLEVEL_API bool GetEntityTransform(TNotNull<const verse::entity*> Entity, FTransform& OutTransform, bool bFallBackToParentTransform = true);

	 /**
	 * Gets the transform of the closest parent of the entity in its hierarchy that has a transform. Game thread only. Use GetParentTransformDirect if this can be called from other threads.
	 *
	 * @param Entity to start the search from
	 * @param OutParentTransform the resulting transform if it found one
	 * @return true if an ancestor with a transform existed, false otherwise
	 */
	ENTITYLEVEL_API bool GetParentTransform(TNotNull<const verse::entity*> Entity, FTransform& OutParentTransform);

	/**
	 * Gets the last computed transform of the component if it has a transform component. Threadsafe.
	 *
	 * @param bFallBackToParentTransform If true and the input entity does not have a transform component,
	 *  goes up the hierarchy to find the closest parent transform (i.e. falls back to GetParentTransform).
	 * @return true if a transform was found
	 */
	ENTITYLEVEL_API bool GetEntityTransformDirect(TNotNull<const verse::entity*> Entity, FTransform& OutTransform, bool bFallBackToParentTransform = true);

	/**
	* Gets the last computed transform of the closest parent of the entity in its hierarchy that has a transform. Threadsafe
	*
	* @param Entity to start the search from
	* @param OutParentTransform the resulting transform if it found one
	* @return true if an ancestor with a transform existed, false otherwise
	*/
	ENTITYLEVEL_API bool GetParentTransformDirect(TNotNull<const verse::entity*> Entity, FTransform& OutParentTransform);

	class FGetEntityBoundsOptions
	{
	public:
		bool bIncludeOwnedEntities = true;
		// If true, bounds are expanded to include transform component locations
		bool bIncludeTransformComponents = false;
	};
	ENTITYLEVEL_API bool GetEntityBounds(TNotNull<const verse::entity*> Entity, FBoxSphereBounds& OutBounds, const FGetEntityBoundsOptions& Options = FGetEntityBoundsOptions());

	/**
	 * Given an entity, traverse up its hierarchy and grab pointers to all the entities in the hierarchy that are prefabs
	 * (either verse or blueprint).
	 *
	 * @param Entity to start the gathering from
	 * @return the pointers of the entities that have an associated prefab
	 */
	ENTITYLEVEL_API TArray<TObjectPtr<verse::entity>> GetOwningPrefabsUpHierarchy(TNotNull<verse::entity*> Entity);

	/**
	 * Given an entity, traverse up its hierarchy and check if any entities in the hierarchy are prefabs
	 * (either verse or blueprint).
	 *
	 * @param Entity to start the gathering from
	 * @return true if there is any prefab in the hierarchy, false if not
	 */
	ENTITYLEVEL_API bool HasPrefabUpHierarchy(TNotNull<verse::entity*> Entity);

	/**
	 * Check whether it is possible to create a prefab from the given entity
	 *
	 * @param Entity to check if it is possible to create a prefab from
	 * @return true if it is allow to create a prefab from
	 */
	ENTITYLEVEL_API bool CanCreatePrefabFromEntity(TNotNull<const verse::entity*> Entity);

	/**
	 * Check whether it is possible to create a prefab from the given array of entities
	 */
	ENTITYLEVEL_API bool CanCreatePrefabFromEntities(TArrayView<const TNotNull<verse::entity*>> Entities);

	/**
	 * Find out if it's possible to group Entities with GroupEntities
	 * Entities should be non-empty list, are expected to be siblings(i.e. all are at root or nested under same parent entity). Added to the same World and non-null  
	 * @param Reason pointer to a string to receive if textual justification is needed
	 * @return True  if a group can be created from the provided array of entities
	 */
	ENTITYLEVEL_API bool CanGroupEntities(TArrayView<const TNotNull<verse::entity*>> Entities, FText* Reason=nullptr);
	
	/**
     * Find out if it's possible to group Entities with GroupEntities
     * Entities should be non-empty list, are expected to be siblings(i.e. all are at root or nested under same parent entity). Added to the same World and non-null
     * @param OutTopLevelEntities array that will have the highest-level entities added to it (used in grouping functions) to avoid duplicating functionality
     * @param Reason pointer to a string to receive if textual justification is needed
     * @return True  if a group can be created from the provided array of entities
     */
	ENTITYLEVEL_API bool CanGroupEntities(TArrayView<const TNotNull<verse::entity*>> Entities, TArray<const TNotNull<verse::entity*>>& OutTopLevelEntities, FText* Reason=nullptr);

	/**
	 * If the call to CanGroupEntities on the array of entities is true, create a new entity owning the provided array of entities. Then create a prefab from the newly created parent entity. Replace entities with the prefab instance.
	 * @param Entities Array of Entities to group and create prefab from
	 * @param Prefab Empty prefab asset, use CreateEmptyPrefab to create it
	 * @return Prefab instance entity which replaced Entities
	 * @see CanGroupEntities 
	 */
	ENTITYLEVEL_API verse::entity* CreatePrefabFromEntities(TArrayView<const TNotNull<verse::entity*>> Entities, TNotNull<UEntityPrefab*> Prefab);

	/**
	 * Create prefab from the Entity and its children then replace the Entity with the prefab instance
	 * @param Entity Entity to make prefab from
	 * @param Prefab Empty prefab asset, use CreateEmptyPrefab to create it
	 * @return Prefab asset instance which replaced the entity
	 */
	ENTITYLEVEL_API verse::entity* CreatePrefabFromEntity(TNotNull<verse::entity*> Entity, TNotNull<UEntityPrefab*> Prefab);

	/**
	 * Create a new entity owning the provided array of entities.
	 * @param Entities Array of entities to own under a new entity.
	 * @return Return nullptr if a call to CanGroupEntities with Entities return false. Otherwise, the new parent entity.
	 * @see CanGroupEntities 
	 */
	ENTITYLEVEL_API verse::entity* GroupEntities(TArrayView<const TNotNull<verse::entity*>> Entities);

	/**
	 * Creates prefab asset to pass to ConvertEntitiesToPrefab
	 * @param ClassName Must be a legal Verse identifier, as a prefab is a Verse class
	 * @param OutErrorMessage [optional] Set to a user-facing reason when the prefab can't be created
	 * @return Empty asset inherited from entity, or nullptr if ClassName isn't a legal Verse identifier
	 */
	ENTITYLEVEL_API UEntityPrefab* CreateEmptyPrefab(const FStringView ClassName, const FString& PackagePath, FText* OutErrorMessage = nullptr);

	/**
	* Creates prefab asset of base type PrefabBaseType to pass to ConvertEntitiesToPrefab
	* @param ClassName Must be a legal Verse identifier, as a prefab is a Verse class
	* @param OutErrorMessage [optional] Set to a user-facing reason when the prefab can't be created
	* @return Empty asset inherited from PrefabBaseType, or nullptr if ClassName isn't a legal Verse identifier
	*/
	ENTITYLEVEL_API UEntityPrefab* CreatePrefabOfType(const TSubclassOf<verse::entity> PrefabBaseType, FStringView ClassName, const FString& PackagePath, FText* OutErrorMessage = nullptr);

	enum class EPrefabType
	{
		NotPrefab,
		BluePrint,
		Verse
	};
	/**
	 * @return true if the provided entity is a prefab.
	 */
	ENTITYLEVEL_API EPrefabType GetPrefabType(TSubclassOf<verse::entity> EntityClass);

	/**
	 * Returns the prefab blueprint if this entity is a prefab instance.
	 * @param Entity The entity to check for a prefab blueprint.
	 * @param bSearchNested Set to true to search deep for nested prefabs.
	 * @returns The prefab blueprint if this entity is a prefab instance.
	 */
	ENTITYLEVEL_API UEntityPrefab* GetPrefab(TNotNull<const verse::entity*> Entity, bool bSearchNested = false);

	/**
	 * Recursively searches the "SearchIn" asset for any references to the "SearchFor" asset. If any are found
	 * this function returns true, otherwise false.
	 */
	ENTITYLEVEL_API bool IsReferencedBy(const FAssetIdentifier& SearchFor, const FAssetIdentifier& SearchIn);
	/**
	 * Recursively searches the "SearchIn" prefab for any references to the "SearchFor" prefab. If any are found
	 * this function returns true, otherwise false.
	 */
	ENTITYLEVEL_API bool PrefabIsReferencedBy(TNotNull<const UClass*> SearchFor, TNotNull<const UClass*> SearchIn);

	/**
	 * Set this entity to have its owned entities saved in external files.
	 * 
	 * @param Entity								The entity that will have its owned entities storage strategy changed.
	 * @param bSaveOwnedEntitiesAsExternalFiles		Whether to change the owned entities as external or internal files.
	 */
	ENTITYLEVEL_API void SetOwnedEntitiesAsExternalFiles(TNotNull<verse::entity*> Entity, bool bSaveOwnedEntitiesAsExternalFiles);

	/*
	 * Check if an entity can be renamed
	 * @return true if the entity supports being renamed, false otherwise
	 */
	ENTITYLEVEL_API bool CanRenameEntity(TNotNull<const verse::entity*> Entity);
	
	/*
	 * Rename an entity with the given new name, which must be a legal entity name (see UE::EntityNameHelpers::IsValidEntityName).
	 * @param OutErrorMessage [optional] Set to a user-facing reason when the name is rejected
	 * @return true if the rename was successful, false otherwise
	 */
	ENTITYLEVEL_API bool RenameEntity(TNotNull<verse::entity*> Entity, const FString& NewName, FText* OutErrorMessage = nullptr);

	/*
	 * Tests if an entity can be duplicated.
	 * @param Entity The entity that should be duplicated.
	 * @param OutError [optional] If the entity cannot be duplicated, the reason will be written to this parameter.
	 */
	ENTITYLEVEL_API bool CanDuplicateEntity(TNotNull<const verse::entity*> Entity, FText* OutError = nullptr);

	/*
	 * Duplicates an entity next to it, see ALevelEntity::DuplicateEntityAsSibling.
	 * @return nullptr if CanDuplicateEntity refuses the entity, otherwise the copy.
	 */
	ENTITYLEVEL_API verse::entity* DuplicateEntity(TNotNull<const verse::entity*> InEntity, FName NameOverride = NAME_None);

	ENTITYLEVEL_API bool IsEntityOwnedBy(TNotNull<const verse::entity*> Entity, TNotNull<const verse::entity*> PossibleParent);

	/**
	 * Helper that takes a list of entities and splits it based on whether each entry has some owner
	 *  in the given list. Avoids retraversing hierarchies when possible.
	 *
	 * @param InputToSplit The input we're partitioning
	 * @param ListToCheck The list we're checking against, can be same as InputToSplit if we're looking for top level elements
	 * @param OutHasOwnerInSet If not null, included items are placed here (function resets it before use)
	 * @param OutNoOwnerInSet If not null, excluded items are placed here (function resets it before use)
	 * @param bIncludeSelfAsOwner When true, self is considered an owner to include. You'd use false when
	 *   looking for top level entities, for example, and true when just getting anything covered by subtrees.
	 */
	ENTITYLEVEL_API void SplitByHasOwnerInList(
		TConstArrayView<TNotNull<const verse::entity*>> InputToSplit,
		TConstArrayView<TNotNull<const verse::entity*>> ListToCheck,
		TArray<TNotNull<const verse::entity*>>* OutHasOwnerInSet,
		TArray<TNotNull<const verse::entity*>>* OutNoOwnerInSet,
		bool bIncludeSelfAsOwner);
	ENTITYLEVEL_API void SplitByHasOwnerInList(
		TConstArrayView<TNotNull<verse::entity*>> InputToSplit,
		TConstArrayView<TNotNull<verse::entity*>> ListToCheck,
		TArray<TNotNull<verse::entity*>>* OutHasOwnerInSet,
		TArray<TNotNull<verse::entity*>>* OutNoOwnerInSet,
		bool bIncludeSelfAsOwner);

	/** Returns true if the given entity is the root entity in a prefab. */
	ENTITYLEVEL_API bool IsPrefabRoot(TNotNull<const verse::entity*> Entity);
	/** Returns true if the given entity is the root entity in a prefab or prefab instance. */
	ENTITYLEVEL_API bool IsPrefabRootNested(TNotNull<const verse::entity*> Entity);
	
	/** Returns true if the given entity is a prefab instance. */
	ENTITYLEVEL_API bool IsPrefabInstance(TNotNull<const verse::entity*> Entity);
	/** Returns true if the given entity is the root entity in a prefab instance. */
	ENTITYLEVEL_API bool IsPrefabInstanceRoot(TNotNull<const verse::entity*> Entity);
	/** Returns true if the given entity is a nested root entity in a prefab instance. */
	ENTITYLEVEL_API bool IsPrefabInstanceRootNested(TNotNull<const verse::entity*> Entity);
	/** Returns true if the given entity is an inherited descendant in a prefab instance. */
	ENTITYLEVEL_API bool IsPrefabInstanceDescendant(TNotNull<const verse::entity*> Entity);

	/** Returns the root of a prefab, if the entity is part of one. */
	verse::entity* FindPrefabRoot(TNotNull<verse::entity*> Entity);
	/** Returns the top root of the prefab instance, if the entity is part of one. */
	verse::entity* FindPrefabInstanceRoot(TNotNull<verse::entity*> Entity);
	/** Returns the nested root of the prefab instance, if the entity is part of one. */
	verse::entity* FindPrefabInstanceRootNested(TNotNull<verse::entity*> Entity);
	/** Loops over all entities in the whole prefab instance. Only considers entities that are part of the top-most prefab hierarchy. */
	EIteration ForEachEntityInPrefabInstance(TNotNull<verse::entity*> Root, TFunction<EIteration(TNotNull<verse::entity*>)> Callback);
	/** Loops over all entities in the nested prefab instance. Only considers entities that are part of the bottom-most prefab hierarchy. */
	EIteration ForEachEntityInPrefabInstanceNested(TNotNull<verse::entity*> Root, TFunction<EIteration(TNotNull<verse::entity*>)> Callback);

	/*
	 * Add the default components we expect any entity that is a child of another entity to have
	 */
	ENTITYLEVEL_API void AddChildEntityComponents(TNotNull<verse::entity*> InEntity);

	/*
	 * Check if InEntity can be exported (cut/copy/duplicate)
	 */
	ENTITYLEVEL_API bool CanExportEntity(TNotNull<const verse::entity*> InEntity);

	/*
	 * Tests if the given entity can be added to the level (i.e. parented to its level entity).
	 * @param Level The level to test if the entity can be added.
	 * @param Child The entity to test if it can be added to the level.
	 * @param OutError [optional] If the entity cannot be added, the reason will be written to this parameter.
	 */
	ENTITYLEVEL_API bool CanParent(TNotNull<const ULevel*> Level, TNotNull<const verse::entity*> Child, FText* OutError = nullptr);
	/*
	 * Tests if the given entities can be parented to each other.
	 * @param Parent The parent entity the child should be added to.
	 * @param Child The child entity that should be reparented.
	 * @param OutError [optional] If the entity cannot be parented, the reason will be written to this parameter.
	 */
	ENTITYLEVEL_API bool CanParent(TNotNull<const verse::entity*> Parent, TNotNull<const verse::entity*> Child, FText* OutError = nullptr);
	/*
	 * Tests if an instance of the given entity class can potentially be added to the level (i.e. parented to its level entity).
	 * @param Level The level to test if the instance can be added.
	 * @param ChildClass The entity class to test if an instance of it could be added to the level.
	 * @param OutError [optional] If the instance cannot be added, the reason will be written to this parameter.
	 */
	ENTITYLEVEL_API bool CanParentInstance(TNotNull<const ULevel*> Level, TNotNull<TSubclassOf<verse::entity>> ChildClass, FText* OutError = nullptr);
	/*
	 * Tests if an instance of the given entity class can be parented to the given entity.
	 * @param Parent The parent entity the instance should be added to.
	 * @param ChildClass The entity class to test if an instance of it could be added to the parent.
	 * @param OutError [optional] If the instance cannot be added, the reason will be written to this parameter.
	 */
	ENTITYLEVEL_API bool CanParentInstance(TNotNull<const verse::entity*> Parent, TNotNull<TSubclassOf<verse::entity>> ChildClass, FText* OutError = nullptr);
	/*
	 * Tests if the given entity can potentially be parented to an instance of the given class.
	 * @param ParentClass The entity class of the parent entity instance the child should be added to.
	 * @param Child The child entity that should be reparented.
	 * @param OutError [optional] If the entity cannot be parented, the reason will be written to this parameter.
	 */
	ENTITYLEVEL_API bool CanParentInstance(TNotNull<TSubclassOf<verse::entity>> ParentClass, TNotNull<const verse::entity*> Child, FText* OutError = nullptr);
	/*
	 * Tests if instances of the given entity classes can potentially be parented to each other.
	 * @param ParentClass The entity class of the parent instance the child should be added to.
	 * @param ChildClass The entity class of the child instance to be added to the parent.
	 * @param OutError [optional] If the entity cannot be parented, the reason will be written to this parameter.
	 */
	ENTITYLEVEL_API bool CanParentInstance(TNotNull<TSubclassOf<verse::entity>> ParentClass, TNotNull<TSubclassOf<verse::entity>> ChildClass, FText* OutError = nullptr);
	/*
	 * Tests if the given entity can be deparented.
	 * @param Entity The entity that should be deparented.
	 * @param OutError [optional] If the entity cannot be deparented, the reason will be written to this parameter.
	 */
	ENTITYLEVEL_API bool CanDeparent(TNotNull<const verse::entity*> Entity, FText* OutError = nullptr);

	/** Returns whether this entity is a root entity at the very top in a world, i.e. it is either the topmost simulation or level entity. */
	ENTITYLEVEL_API bool IsTopRootEntityInWorld(TNotNull<const verse::entity*> Entity);
	
#if WITH_EDITOR
	/** Updates the entity's render state to its current selection status. */
	ENTITYLEVEL_API void UpdateSelectionRenderData(TNotNull<verse::entity*> Entity);
#endif
}//end UE::SceneGraphUtil

ENTITYLEVEL_API DECLARE_LOG_CATEGORY_EXTERN(LogSceneGraph, Log, All);
