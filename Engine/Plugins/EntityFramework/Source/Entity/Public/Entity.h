// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Component.h"
#include "EntityTypes.h"
#include "HAL/ConsoleManager.h"
#include "TagKey.h"
#include "Templates/NonNullSubclassOf.h"
#include "UObject/UnrealType.h"
#include "VersePersistentVarWeakMapKey.h"
#include "VerseVM/VVMVerseSubobjectBase.h"

#if defined(WITH_TEDS_PREFAB_INTEGRATION)
#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#endif // WITH_TEDS_PREFAB_INTEGRATION

#include "SceneGraph.internal_access_specifier.gen.h"
#include "SceneGraph.entity.gen.h"
#include "SceneGraph.scene_event.gen.h"

#include <type_traits>
#include "Misc/VersePath.h"

#include "Entity.generated.h"

ENTITY_API DECLARE_LOG_CATEGORY_EXTERN(LogEntity, Log, All);

#if WITH_EDITOR
class ITransactionObjectAnnotation;
#endif

class FEntityExternalObjectsOverrideHelper;
class UNetEntityFactory;

struct FEntityAutomationAccess;
struct FEntityNetworkAccess;
struct FEntityOwnedEntitiesAccess;
struct FEntityPasteAccess;
struct FEntityPropertyArrayExternalOverrideHandler;
struct FEntitySerializedDataAccess;
struct FForEachEntityComponentHelper;
struct FForEachEntityHelper;
struct FUniversallyUniqueObjectNameGenerator;

namespace verse
{
	class replication_component;
	class tag;

	struct FScopedEntityOperation;

	extern ENTITY_API TAutoConsoleVariable<bool> CVarRestrictedEntityMoveIsRuntimeError;
	extern ENTITY_API TAutoConsoleVariable<bool> CVarEnforceAccessSpecifiers;

	namespace Assets
	{
		enum class EReferencedAssetsFlags : uint8;
		
		/**
		 * Delegate that is used by PreloadAssets to notify that the assets have been preloaded.
		 * @param EAsyncLoadingResult::Type Result of the preload request.
		 */
		DECLARE_DELEGATE_OneParam(FPreloadAssetsAsyncDelegate, EAsyncLoadingResult::Type /*Result*/);
	}
}

// The reference-cleanup scope used by the editor destroy path is defined in EntityReferenceCleanup.h.
namespace UE::SceneGraphAPI
{
	struct FScopedEntityReferenceCleanup;
}

namespace UE::SceneGraphAPI
{
#if WITH_EDITOR
	// Temporary helper needed in the editor while we still use proxy actors.
	ENTITY_API void NotifyLevelEntityOfEntityChange(TNotNull<UWorld*> InWorld);

	/**
	 * Return the collection of non-owned references to entities from the specified entity, including those from its composite objects.
	 */
	ENTITY_API bool GetReferencedEntities(TNotNull<const verse::entity*> InEntity, TArray<TNotNull<const verse::entity*>>& OutReferencedEntities);

#endif // WITH_EDITOR
} // UE::SceneGraphAPI

class ALevelEntity;
class ASimulationEntity;
class UWorld;
struct FWorldRenameFromRootContext;

#if WITH_EDITOR
namespace UE::EntityPackage
{
	ENTITY_API bool IsOneFilePerEntityEnabled();
	ENTITY_API bool IsOneFilePerPrefabEntityEnabled();
	ENTITY_API bool IsOneFilePerEntityEnabledOnAllInstances();
	ENTITY_API FString GetEntityPackageName(FName PackageName, FName EntityName);
	ENTITY_API FString GetEntityPackageName(TNotNull<const verse::entity*> Entity);
	ENTITY_API UPackage* CreateEntityPackage(const FString& EntityPackageName, bool bForTemplate);
	ENTITY_API UPackage* CreateEntityPackage(TNotNull<const verse::entity*> Entity);
	/** False for an entity in a PIE world, which never saves an entity package (like ULevel::ShouldCreateNewExternalActors). */
	ENTITY_API bool ShouldCreateEntityPackage(TNotNull<const verse::entity*> Entity);
	ENTITY_API FName GetDontLoadExternalEntitiesTag();
};
#endif

/**
 * Temporary base class to declare serializable member variables that are not yet possible to declare in verse or implement native UObject interfaces
 */
UCLASS(MinimalAPI, Abstract)
class UBaseEntity : public UBaseVerseSubobject, public IVersePersistentVarWeakMapKey
{
	GENERATED_BODY()

#if WITH_EDITORONLY_DATA
protected:
	// This editor-only state is only relevant when the entity is uninitialized between Pre/PostEditChange,
	// or between being deleted and that deletion being undone, since at those points NotificationState is
	// always Uninitialized, and we need some way to know how to bring the entity back.
	// Need to remember the owner it was added to
	// Note: Refrain from using this property directly and use GetRestoreParent/SetRestoreParent instead!
	UPROPERTY(Transient)
	TObjectPtr<UObject> RestoreParent;

	UPROPERTY(ExperimentalAlwaysOverriden)
	FString RestoreParentForPaste;

	UPROPERTY(ExperimentalAlwaysOverriden)
	bool bSaveOwnedEntitiesAsExternalFiles;

public:
	ENTITY_API virtual void PostInitProperties() override;

	static inline FName GetComponentsPropertyFName() { return GET_MEMBER_NAME_CHECKED(UBaseEntity, Components); }
	static inline FString GetComponentsPropertyName() { return GetComponentsPropertyFName().ToString(); }

	static inline FName GetOwnedEntitiesPropertyFName() { return GET_MEMBER_NAME_CHECKED(UBaseEntity, OwnedEntities); }
	static inline FString GetOwnedEntitiesPropertyName() { return GetOwnedEntitiesPropertyFName().ToString(); }

	static inline FName GetSaveOwnedEntitiesAsExternalFilesFName() { return GET_MEMBER_NAME_CHECKED(UBaseEntity, bSaveOwnedEntitiesAsExternalFiles); }

	inline bool GetSaveOwnedEntitiesAsExternalFiles() const { return HasAnyFlags(RF_HasDynamicImports) || bSaveOwnedEntitiesAsExternalFiles; }
	ENTITY_API void SetSaveOwnedEntitiesAsExternalFiles(bool bInSaveOwnedEntitiesAsExternalFiles);

#endif // WITH_EDITORONLY_DATA

private:
	// These rely on direct access to the entity's serialized data.
	friend FEntityAutomationAccess;
	friend FEntitySerializedDataAccess;
	friend FEntityOwnedEntitiesAccess;
	friend FEntityExternalObjectsOverrideHelper;

	/**
	 * Serialized list of component objects. This should not be accessed directly by entity internals. Instead, use FEntitySerializedDataAccess.
	 */
	UPROPERTY(Instanced, ExperimentalOverridableLogic, ForcePostConstructLink)
	TArray<TObjectPtr<UObject>> Components;

	/**
	 * Serialized list of owned entity objects. This should not be accessed directly by entity internals. Instead, use FEntitySerializedDataAccess.
	 */
	UPROPERTY(Instanced, ExperimentalOverridableLogic, ExperimentalExternalObjects, ForcePostConstructLink)
	TArray<TObjectPtr<UObject>> OwnedEntities;
};

/**
 * Flags to control entity-owned object iteration.
 */
enum class EEntityIterationFlags : uint8
{
	/** Use default iteration behavior. */
	None			= 0x00,
	/** Skip null, garbage, and class checks when iterating. This can return invalid objects. */
	SkipValidCheck	= 0x01,
	/** Include pending operations when iterating. */
	IncludePending	= 0x02,
};

ENUM_CLASS_FLAGS(EEntityIterationFlags);

class FPackageStructuredMetadataContext;
class UVerseAssetPtr;

namespace verse {

class component;
class diagnostic;
class transform_component;

//EC-TODO!!! Finish writing the E/C overview 
/**
 * entity is intended to be final and only composed of components
 * 
 * Entities/Components have a well-defined & symmetric lifecycle.
 * The EntitySystem guarantees that appropriate lifetime callbacks will
 * be invoked so that bring-up/teardown code can be written as easily
 * as possible.
 * 
 * Constructed: This is the initial state of the component after 
 * creation/loading.
 *  In this state, the owner entity of the component is not known yet.
 * 
 * Initialized: In this state the component has been added to the
 * entity and 
 * 
 * InScene:
 * Simulation:
 * 
 * Adding and removing components will be 
 * 
 * 
 * Order of notifications on components
 *	1. Initialize
 *	2. AddedToScene
 *	3. BeginSimulation
 *	4. EndSimulation
 *	5. RemovingFromScene
 *	6. Uninitialize
 *  
 */
class entity : public UBaseEntity
{
	ENTITY_DEF();

public:

	ENTITY_API entity();

	ENTITY_API virtual void BeginDestroy() override;
	ENTITY_API virtual void Serialize(FArchive& Ar) override;
	DECLARE_FSTRUCTUREDARCHIVE_SERIALIZER(entity, ENTITY_API)
	ENTITY_API virtual void PostLoad() override;
	ENTITY_API virtual void PostLoadSubobjects(FObjectInstancingGraph* OuterInstanceGraph) override;
	ENTITY_API virtual bool IsAsset() const override;
	ENTITY_API virtual bool Rename(const TCHAR* NewName=nullptr, UObject* NewOuter=nullptr, ERenameFlags Flags=REN_None) override;
	
	ENTITY_API virtual bool IsSupportedForNetworking() const override;
			   virtual void PreDestroyFromReplication() override final { /* Not supported for entities*/ };

	ENTITY_API void PreRenameFromRoot(const FWorldRenameFromRootContext& RenameContext);
	ENTITY_API void PostRenameFromRoot(const FWorldRenameFromRootContext& RenameContext);
	ENTITY_API void PreSaveFromRoot(FObjectPreSaveRootContext ObjectSaveContext);
	ENTITY_API void PostSaveFromRoot(FObjectPostSaveRootContext ObjectSaveContext);

	/**
	 * Returns the parent entity of Self.
	 * - The parent entity controls the scene lifetime for this entity. If the parent
	 *   is removed from the scene, it can remove all children as well.
  	 * @return Parent entity
	 */
	entity* GetParentNative() const
	{
		return GetParentInternal();
	}
	ENTITY_API virtual TOptional<TNonNullPtr<entity>> GetParent();

	/**
	 * Validates the parent is the one passed in parameter
	 * @note This method will do a check on invalid parent
	 * @param InParent
	 */
	ENTITY_API virtual void ValidateParent(TNotNull<entity*> InParent) const;

	/**
	 * To know if this entity is considered a root entity
	 * Example of root entity is the simulation_entity or the level_entity which are considered generic containers of entities
	 * @return true if this entity is considered a root entity
	 */
	ENTITY_API virtual bool IsRootEntity() const;

	/**
	 * Returns closest parent root entity. Returns self if this entity is a root entity.
	 * @return a pointer to the closest parent root entity, or this entity if it is a root entity.
	 */
	ENTITY_API entity* GetRootEntity();
	ENTITY_API const entity* GetRootEntity() const;

	/**
	 * Removes Self from the parent (and the scene).
	 * - Removed entity will run through OnEnd->OnRemovingFromScene
	 * - Removed entity can be added back later by calling Self.SetParent[NewParent]
	 */
	ENTITY_API virtual void RemoveFromParent();

	/**
	 * Returns the world this entity is associated to.
	 * @return a pointer to the world associated to this entity, nullptr if the entity is not added to the scene
	 */
	ENTITY_API virtual UWorld* GetWorld() const override;

	/**
	 * Returns the world this entity is in or fires a check.
	 * @return a reference to the world associated to this entity
	 */
	inline TNotNull<UWorld*> GetWorldChecked() const
	{
		UWorld* WorldPtr = GetWorld();
		checkf(WorldPtr, TEXT("The caller is expecting the entity to be added to a valid world"));
		return WorldPtr;
	}

	ENTITY_API ULevel* GetLevel() const;

	inline TNotNull<ULevel*> GetLevelChecked() const
	{
		ULevel* Level = GetLevel();
		checkf(Level, TEXT("The caller is expecting the Entity to be added to a valid Level."));
		return Level;
	}

	/** Attempts to add the provided entities to this entity
	 * - If child entity already has a parent, we remove the entity from its parent.
	 * - If child entity is associated with a playspace, this action also ties the child entity to that playspace.
	 * - Playspace rules regarding reparenting will be honored in this call.
	 *   For example, if an entity is not allowed to leave its playspace, this would fail if you reparent
	 *   to an entity from another playspace.
	 * @param NewChildEntities List of all the entities to add
	 * @param AccessLevel Optional Verse access applied to each added child's owning field before any lifetime notification runs
	 * @return true if all entities were successfully added
	 */
	ENTITY_API bool AddEntitiesNative(TArrayView<const TNotNull<entity*>> NewChildEntities, TOptional<EVerseAccessLevel> AccessLevel = {});
	ENTITY_API virtual void AddEntities(TArray<TNonNullPtr<entity>> const& NewChildEntities);
	ENTITY_API virtual void AddEntities(TArray<TNonNullPtr<verse::entity>> const& NewChildEntities, Einternal_access_specifier Specifier);

	/** Attempts to remove the provided entities from this entity
	 * @param ChildEntities List of all the entities to remove
	 * @return true if all entities were successfully removed
	 */
	ENTITY_API bool RemoveEntitiesNative(TArrayView<const TNotNull<entity*>> ChildEntities);

	/**
	 * Creates and adds a new entity of the specified type as a child of this entity.
	 * @note Method fires a check if the child entity couldn't be added
	 * @param EntityType The subclass of 'entity' representing the type of entity to create
	 * @return pointer to the created child entity, nullptr if the child entity can't be created.
	 */
	ENTITY_API entity* CreateEntityNative(const TSubclassOf<entity> EntityType, FName Name = NAME_None);
	template<typename T = entity> T* CreateEntityNative(FName Name = NAME_None)
	{
		static_assert(std::is_base_of_v<entity, T>, "Given class doesn't represent a valid entity type. Make sure to inherit from entity or one of its child-types.");
		return CastChecked<T>(CreateEntityNative(TSubclassOf<entity>(T::StaticClass()), Name), ECastCheckedType::NullAllowed);
	}

	/**
	 * Returns the child entities belonging to Self which are accessible from the calling Verse context.
	 * Native code should use the out-parameter overloads instead.
	 * @return list of child entities
	 */
	ENTITY_API TArray<TNonNullPtr<entity>> GetEntities() const;
	/** Unfiltered iteration for native callers. */
	ENTITY_API void GetEntities(TArray<TNonNullPtr<entity>>& OutResults, EEntityIterationFlags Flags = EEntityIterationFlags::IncludePending) const;
	/** Iteration filtered for CallerPath per Entity.EnforceAccessSpecifiers; a caller path the Verse path registry doesn't know, such as the invalid handle, is denied every child. */
	ENTITY_API void GetEntities(TArray<TNonNullPtr<entity>>& OutResults, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath& CallerPath) const;

	/** Returns the number of child entities belonging to this entity. */
	ENTITY_API int32 GetEntityNum() const;
	/** Returns whether this entity has child entities. */
	bool HasEntities() const
	{
		return GetEntityNum() > 0;
	}
	/** Returns whether this entity contains the specified entity as a child. */
	ENTITY_API bool ContainsEntity(TNotNull<const entity*> Entity) const;
	
	/**
	 * Removes Self from the parent (and the scene).
	 * If this is called while an operation is processing then the removal will get queued until the operation completes,
	 * otherwise the entity will be removed immediately.
	 * @return True if this entity was successfully removed, false otherwise (entity not in a valid state or provided entity is not a child)
	 */
	ENTITY_API bool RemoveFromParentNative();

	/**
	 * Adds a list of components to this entity, skipping the components CanAddComponent rejects.
	 *  A component should only be added to the entity it was constructed with. Adding the component to a different entity results in undefined behavior.
	 * @note When called during the Initialize, AddedToScene or BeginSimulation phase, it will make sure the added component has achieved the corresponding phase.
	 * @param NewComponents List of all the components to add
	 * @return true if all components were successfully added, false otherwise
	 */
	ENTITY_API virtual void AddComponents(TArray<TNonNullPtr<component>> const& NewComponents);
	ENTITY_API bool AddComponentsNative(TArrayView<const TNotNull<component*>> NewComponents, TOptional<EVerseAccessLevel> AccessLevel = {});
	ENTITY_API virtual void AddComponents(TArray<TNonNullPtr<verse::component>> const& Components, Einternal_access_specifier Specifier);

	/** Result of CanAddComponent. */
	enum class EAddComponentResult : uint8
	{
		Ok,
		/** Failure. The component is not valid, for example it was marked as garbage. */
		Invalid,
		/** Failure. The component is initialized, it can only be added while created or uninitialized. */
		Initialized,
		/** Failure. The component still points at another entity and Entity.ComponentReparentingBehavior rejects moving it. */
		Reparenting,
		/** Failure. This entity already has a component of the same key type. */
		TypeAlreadyPresent,
		/** Failure. A component of the same key type is already in the list being added alongside it. */
		TypeAlreadyInList
	};

	/**
	 * Tests if AddComponentsNative would accept the component right now.
	 * @param NewComponent The component that would be added
	 * @param OtherComponentsToAdd Components added in the same call ahead of this one, they count as present for the one component per key type rule
	 * @return Ok, or the reason the component would be rejected
	 */
	ENTITY_API EAddComponentResult CanAddComponent(TNotNull<const component*> NewComponent, TArrayView<const TNotNull<component*>> OtherComponentsToAdd = {}) const;

	/** Removes the provided components from the entity.
	  * Components are removed following these rules:
	  * 1. All components have `OnEndSimulation` called (if this entity is simulating)
	  * 2. All components have `OnRemovingFromScene` called (if this entity is in the scene).
	  * 3. All components are removed from the entity child list.
	*/
	ENTITY_API virtual void RemoveComponents(TArray<TNonNullPtr<component>> const& ComponentsToRemove);
	ENTITY_API bool RemoveComponentsNative(TArrayView<const TNotNull<component*>> ComponentsToRemove);

	/**
	 * Creates and adds a component of specified type to this entity, it will return null if the component type already exists.
	 * @note When called during the Initialize, AddedToScene or BeginSimulation phase, it will make sure the created component has achieved the corresponding phase.
	 * @param ComponentType The type of the component to create
	 * return a valid component if it was able to add the new component or null in the case the component already exist.
	 */
	ENTITY_API component* CreateComponentNative(TSubclassOf<component> ComponentType);
	template<typename T> T* CreateComponentNative()
	{
		static_assert(std::is_base_of_v<component, T>, "Given class doesn't represent a valid component type. Make sure to inherit from component or one of its child-types.");
		return CastChecked<T>(CreateComponentNative(TSubclassOf<component>(T::StaticClass())), ECastCheckedType::NullAllowed);
	}

	/**
	 * Returns a component that inherits from the specified castable subclass of 'component' if it exists.
	 * @note When called during the Initialize, AddedToScene or BeginSimulation phase, it will make sure the returned component has achieved the corresponding phase.
	 * @param ComponentType The subclass of 'component' representing the type of the component to retrieve.
	 * @return a valid component pointer or null in the case the component does not exist.
	 */
	ENTITY_API component* GetComponentByType(const TSubclassOf<component>& ComponentType) const;

	/**
	 * Templated version of above function which derives the type from the template argument.
	 */
	template<typename T> T* GetComponentByType() const
	{
		static_assert(std::is_base_of_v<component, T>, "Given class doesn't represent a valid component type. "
														 "Make sure to inherit from 'component' or one of its child-types.");
		// GetComponentByClass will never return an incompatible class
		return static_cast<T*>(GetComponentByClass(T::StaticClass()));
	}

	/** This entity's transform component, or null: GetComponentByType<transform_component>(), faster when asked again. */
	ENTITY_API transform_component* GetTransformComponent() const;

	/** 
	 * Version of GetComponentByType that takes a verse castable subtype.
	 * Filtered for the calling Verse context per Entity.EnforceAccessSpecifiers. Native code should use GetComponentByType instead.
	 */
	ENTITY_API TOptional<TNonNullPtr<component>> GetComponent(castable_subtype<component> ComponentType);
	/** GetComponent filtered for CallerPath per Entity.EnforceAccessSpecifiers; a caller path the Verse path registry doesn't know is denied every component. */
	ENTITY_API TOptional<TNonNullPtr<component>> GetComponent(castable_subtype<component> ComponentType, const UE::Core::FWeakVersePath& CallerPath);

	/**
	 * Returns the child components belonging to this entity which are accessible from the calling Verse context.
	 * Native code should use the out-parameter overloads instead.
	 * @return an array containing the valid child components belonging to this entity.
	 */
	ENTITY_API TArray<TNonNullPtr<component>> GetComponents() const;

	/**
	 * Fills out an array of child components belonging to this entity, unfiltered for native callers.
	 * @param OutResults Array to append child components to
	 * @param Flags Override behavior for specific use cases
	 */
	ENTITY_API void GetComponents(TArray<TNonNullPtr<component>>& OutResults, EEntityIterationFlags Flags = EEntityIterationFlags::IncludePending) const;
	/**
	 * Fills out an array of child components belonging to this entity filtered for CallerPath per Entity.EnforceAccessSpecifiers.
	 * If the CallerPath is unknown/invalid, all child components are filtered and OutResults will be Empty.
	 * @param OutResults Array to append child components to
	 * @param Flags Override behavior for specific use cases
	 */
	ENTITY_API void GetComponents(TArray<TNonNullPtr<component>>& OutResults, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath& CallerPath) const;
	
	/** Returns the number of components belonging to this entity. */
	ENTITY_API int32 GetComponentNum() const;
	/** Returns whether this entity has components. */
	bool HasComponents() const
	{
		return GetComponentNum() > 0;
	}
	/** Returns whether this entity contains the specified component. */
	ENTITY_API bool ContainsComponent(TNotNull<const component*> Component) const;
	
	/**
	 * Retrieves the first component that inherits from the specified subclass of 'component' or will create one if it can't be found.
	 * @note When called during the Initialize, AddedToScene or BeginSimulation phase, it will make sure the returned component has achieved the corresponding phase.
	 * @param Type The subclass of 'component' representing the type of the component to retrieve or create
	 * @return pointer to the existing component for the specified type or to the newly created component on success,
	 * nullptr otherwise.
	 */
	ENTITY_API component* GetOrCreateComponentByType(TSubclassOf<component> Type);
	template<typename T> T* GetOrCreateComponentByType()
	{
		static_assert(std::is_base_of_v<component, T>, "Given class doesn't represent a valid component type. "
														 "Make sure to inherit from component or one of its child-types.");
		return CastChecked<T>(GetOrCreateComponentByType(TSubclassOf<component>(T::StaticClass())), ECastCheckedType::NullAllowed);
	}

	/**
	 * Indicates if this entity owns a component that inherits from the specified subclass of 'component'.
	 * @param Type The subclass of 'component' representing the type of the component to look for
	 * @return true if this entity contains a component that inherits from 'Type', false otherwise
	 */
	ENTITY_API bool HasComponentOfType(TSubclassOf<component> Type) const;

	/**
	 * Indicates if the Components array contains a component that inherits from the specified subclass of 'component'.
	 * @param TestComponents The array of 'components' to test
	 * @param Type The subclass of 'component' representing the type of the component to look for
	 * @return true if this entity contains a component that inherits from 'Type', false otherwise
	 */
	ENTITY_API bool ComponentArrayHasComponentOfType(TArrayView<const TNotNull<component*>> TestComponents, TSubclassOf<component> Type) const;

	/**
	 * Indicates if this entity owns a component of the template type or a derived one.
	 * @note Method will statically assert if the template type is not a subclass of 'component'
	 * @return true if this entity contains a component that inherits from the template type, false otherwise
	 */
	template<typename T> bool HasComponentOfType() const
	{
		static_assert(std::is_base_of_v<component, T>, "Given class doesn't represent a valid component type. "
														 "Make sure to inherit from component or one of its child-types.");
		return GetComponentByType(TSubclassOf<component>(T::StaticClass())) != nullptr;
	}

	/**
	 * Removes a given type of component from this entity, it will fail if component can't be found.
	 * @return true if the component was successfully removed, false otherwise (e.g., entity is not in a valid state or provided component can't be found)
	 */
	template<typename T> bool RemoveComponentOfType()
	{
		static_assert(std::is_base_of_v<component, T>, "Given class doesn't represent a valid component type. "
														 "Make sure to inherit from component or one of its child-types.");
		if (T* Component = GetComponentByType<T>())
		{
			return RemoveComponent(Component);
		}
		return false;
	}

	/**
	 * Removes a given component or type of component from this entity, it will fail if component can't be found.
	 * @param Component The component to remove
	 * @return true if the component was successfully removed, false otherwise (e.g., entity is not in a valid state or provided component can't be found)
	 */
	bool RemoveComponent(TNotNull<component*> Component)
	{
		return RemoveComponentInternal(Component);
	}

	/**
	 * Sync this component to the current notification state of the entity
	 * This is used in the GetOrCreateComponentByType. It is to make sure the state of the returned
	 * component, if it existed, is at the right state just like if it did not exist and we created it.
	 * @param ComponentToSync The component for which to sync the notification state with the entity
	 */
	void SyncComponentNotificationState(TNotNull<component*> ComponentToSync);

	/**
	 * Indicates if this entity life cycle is currently between Initialized and UnInitialized.
	 * @return true if this entity is active in the simulation
	 */
	ENTITY_API bool IsInitialized() const;

	/** Indicates if this entity life cycle is currently between AddedToScene and RemovingFromScene
	*@return true if this entity is active in the scene
	*/
	ENTITY_API bool IsInScene() const;

	/**
	 * Indicates if this entity life cycle is currently between BeginSimulation and EndSimulation.
	 * @return true if this entity is active in the simulation
	 */
	ENTITY_API bool IsSimulating() const;

	/**
	 * Indicates if this entity life cycle is currently adding a component.
	 * @return true whether this entity is in the process of adding a component
	 */
	ENTITY_API bool IsAddingComponent() const;

	/**
	 * Indicates if this entity life cycle is currently removing a component.
	 * @return true whether this entity is in the process of removing a component
	 */
	ENTITY_API bool IsRemovingComponent() const;

	/**
	 * Indicates if this entity life cycle is in a valid state to manipulate.
	 * @return true if this entity is in a valid state
	 */
	ENTITY_API bool IsInValidState() const;

	/**
	 * Returns the current lifetime notification state. Either NotificationStateForReentrance or NotificationState
	 */
	inline EEntityNotificationState GetLifetimeState() const
	{
		return (NotificationStateForReentrance != EEntityNotificationState::Unset) ? NotificationStateForReentrance : NotificationState;
	}


	/** If this is called during a notification, the lambda will run after the notification is done, otherwise the lambda will run immediately*/
	ENTITY_API void RunOrPendOperation(TFunction<void(TNotNull<entity*> Entity, const bool bRanImmediately)>&& Lambda);

	ENTITY_API bool SendUp(TInterfaceInstance<verse::scene_event> SceneEvent);
	ENTITY_API bool SendDown(TInterfaceInstance<verse::scene_event> SceneEvent);

	ENTITY_API virtual bool SendDownNative(TInterfaceInstance<verse::scene_event> SceneEvent, const bool bOriginIsExternalSim);
	ENTITY_API virtual bool SendUpNative(TInterfaceInstance<verse::scene_event> SceneEvent, const bool bOriginIsExternalSim);

	// has_tags implementation.
	ENTITY_API FVerseTagKey AddTag(TNonNullPtr<tag> Tag);
	ENTITY_API void AddTag(TNonNullPtr<tag> Tag, FVerseTagKey& KeyOut);
	ENTITY_API TOptional<EVerseTrue> RemoveTag(const FVerseTagKey& Key);
	ENTITY_API TOptional<EVerseTrue> RemoveAllTags(castable_subtype<tag> tag_type);
	ENTITY_API TOptional<EVerseTrue> RemoveAllTagsExcept(castable_subtype<tag> tag_type);
	ENTITY_API TOptional<EVerseTrue> RemoveAllTagsExcept(TArray<castable_subtype<tag>> const& tag_types);
	ENTITY_API TOptional<EVerseTrue> ContainsTag(castable_subtype<tag> tag_type) const;
	ENTITY_API TOptional<EVerseTrue> ContainsAllTags(TArray<castable_subtype<tag>> const& tag_types) const;
	ENTITY_API TOptional<EVerseTrue> ContainsAnyTag(TArray<castable_subtype<tag>> const& tag_types) const;

	/**
	 * Gets the assets of every component on the entity and all of its children entities.
	 * @param OutReferencedAssets An array in which to append all found assets, will NOT be unique if entities have the same asset.
	 * @param Flags The flags that determine what assets to consider, @see EReferencedAssetsFlags.
	 */
	ENTITY_API void CollectReferencedAssets(TArray<TObjectPtr<UVerseAssetPtr>>& OutReferencedAssets, verse::Assets::EReferencedAssetsFlags Flags) const;

#if WITH_EDITOR
public:
	ENTITY_API virtual void OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override;
	ENTITY_API virtual void PreSave(FObjectPreSaveContext SaveContext) override;
	ENTITY_API virtual void PreEditChange(FEditPropertyChain& PropertyChainAboutToChange) override;
	ENTITY_API virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent) override;
	/** Never marks the package dirty inside an editor preview of the entity's world (FScopedEditorPreviewWrites). */
	ENTITY_API virtual bool Modify(bool bAlwaysMarkDirty = true) override;
	ENTITY_API virtual bool IsCapturingAsRootObjectForTransaction() const override;
	ENTITY_API virtual void PreEditUndo() override;
	ENTITY_API virtual void PostEditUndo() override;

	// Captures/restores the owning TEDS Field row's access state across undo
	ENTITY_API virtual TSharedPtr<ITransactionObjectAnnotation> FactoryTransactionAnnotation(const ETransactionAnnotationCreationMode InCreationMode) const override;
	ENTITY_API virtual void PostEditUndo(TSharedPtr<ITransactionObjectAnnotation> TransactionAnnotation) override;

	struct UE_INTERNAL FChangeInfo
	{
		EPropertyChangeType::Type ChangeType = EPropertyChangeType::Unspecified;

		// May be extended with other info as needed
	};
	UE_INTERNAL ENTITY_API virtual void OnPreEditChange(const FChangeInfo& Info);
	UE_INTERNAL ENTITY_API virtual void OnPostEditChange(const FChangeInfo& Info);
	
	static FEntityPropertyArrayExternalOverrideHandler* Handler;
	static void RegisterClassHandlers();
	static void UnregisterClassHandlers();

	static void OnObjectsReInstantiated(const TMap<UObject*, UObject*>& OldToNewInstanceMap);
	static FDelegateHandle ObjectsReInstantiatedHandle;

	ENTITY_API static void InjectDynamicImportsFor(const class FLinkerLoad& Linker, const struct FObjectExport& Export, TArray<struct FDynamicImport>& OutDynamicImports);

	ENTITY_API virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;

#endif // WITH_EDITOR
#if WITH_EDITORONLY_DATA
public:
	/**
	 * Stores this entity's entity metadata (what editor tools need to show it without loading its package) in the package's structured metadata:
	 * its override record and the package marker (UE::EntityMetaData::Write::ContributeEntityMetaData). The record says what this inheritance
	 * level added, removed and overrode on its components and child entities, including the transform component's local transform and the
	 * mesh component's materials and visualization; the marker goes on the package's outermost entities.
	 *
	 * Writes nothing unless Entity.PackageStructuredMetadataEnabled is set, nor off the game thread (SaveConcurrent / SaveAsync; a warning
	 * names each package skipped). Static hook dispatched through UClass::CallGetPackageStructuredMetadata; the entity is Context.GetObject().
	 */
	ENTITY_API static void GetPackageStructuredMetadata(FPackageStructuredMetadataContext& Context);

protected:
	ENTITY_API entity* GetRestoreParent() const;
	ENTITY_API void SetRestoreParent(entity* InRestoreParent);
#endif

protected:
	/** Optimized get component function, ComponentClass must be a subclass of verse::component */
	ENTITY_API component* GetComponentByClass(const UClass* ComponentClass) const;

	/** Can this entity be a valid child of Entity? */
	ENTITY_API virtual bool IsValidParent(TNonNullPtr<verse::entity> Entity) const;

	enum class EOperationResult : uint8
	{
		Succeeded,
		Failed,
		Queued
	};

	/**
	 * Initializes all components and child entities.
	 * @param InParent the parent entity of this entity; could be null
	 */
	ENTITY_API void Initialize(entity* InParent);

	/** Uninitialized all components and child entities */
	ENTITY_API void Uninitialize();

	/**
	 * Notifies all components and child entities that this entity was added to a scene.
	 * @param InWorld the world this entity is being added to
	 */
	ENTITY_API virtual void AddedToScene(TNotNull<UWorld*> InWorld);

	/**
	 * Notifies all components and child entities that this entity is about to be removed from the scene.
	 * @param InWorld the world this entity is being removed from
	 */
	ENTITY_API void RemovingFromScene(TNotNull<UWorld*> InWorld);

	/** Notifies all components and child entities that the simulation has started. */
	ENTITY_API void BeginSimulation();

	/** Notifies all components and child entities that the simulation has ended. */
	ENTITY_API void EndSimulation();

	/** Retrieve the parent for this entity */
	ENTITY_API virtual entity* GetParentInternal() const;

	/** Set the parent of this entity.
	 * Note: Calling this method might change the outer of this entity.
	 * @param InParent */
	ENTITY_API virtual void SetParentInternal(entity* InParent);

	/** If any add/remove operations happened during a notification, apply them here.
	 * @param Entity to flush pending operations for, null means flush operations of all the entities. 
	 */
	ENTITY_API static void ProcessPendingOperations(const entity* Entity);

	/**
	 * Indicates if this entity is processing an operation (e.g., state is EndingSimulation and will be set to EndedSimulation when done).
	 * This information is used by reentrant calls to queue operations when one is executing.
	 * @return true if this entity is actively processing an operation
	 */
	ENTITY_API bool IsProcessingOperation() const;

	/**
	 * Adds a given entity as a child of this entity.
	 * @param Entity The actual entity to add as a child
	 * @return true if the entity was successfully added
	 */
	bool AddEntityInternal(TNotNull<entity*> Entity, TOptional<EVerseAccessLevel> AccessLevel = {})
	{
		return AddEntitiesInternal({Entity}, AccessLevel);
	}

	/**
	 * Adds a list of entities as children of this entity.
	 * All entities will go through a given notification phase before they all go through the next phase.
	 * If this is called while an operation is processing then the add will get queued until the operation completes,
	 * otherwise the entities will be added immediately.
	 * @param Entities The list of entities to add as children
	 * @param AccessLevel Optional Verse access applied to each added child's owning field, carried through queued adds and pending moves
	 * @return true if all the entities were successfully added
	 */
	ENTITY_API bool AddEntitiesInternal(TArrayView<const TNotNull<entity*>> Entities, TOptional<EVerseAccessLevel> AccessLevel = {});

	/** Validates the Verse-facing entity list and forwards it to AddEntitiesNative with the requested access. */
	void AddEntitiesWithAccess(TArray<TNonNullPtr<entity>> const& NewChildEntities, TOptional<EVerseAccessLevel> AccessLevel);

	/**
	 * Removes a given child entity from this entity.
	 * If this is called while an operation is processing then the removal will get queued until the operation completes,
	 * otherwise the entity will be removed immediately.
	 * @param Entity The actual entity to remove
	 * @return Succeeded if this entity was successfully removed, Queued if the operation is pending or Failed otherwise
	 * (entity not in a valid state or provided entity is not a child)
	 */
	EOperationResult RemoveEntityInternal(TNotNull<entity*> Entity)
	{
		return RemoveEntitiesInternal({Entity});
	}

	/**
	 * Removes a list of child entities from this entity.
	 * All entities will go through a given notification phase before they all go through the next phase.
	 * If this is called while an operation is processing then the removal will get queued until the operation completes,
	 * otherwise the entities will be removed immediately.
	 * @param Entities The list of entities to remove
	 * @return Succeeded if all entities were successfully removed, Queued if the operation is pending or Failed otherwise
	 * (entity not in a valid state or provided entities are not children)
	 */
	ENTITY_API EOperationResult RemoveEntitiesInternal(TArrayView<const TNotNull<entity*>> Entities);

	/**
	 * Removes Self from the parent (and the scene).
	 * If this is called while an operation is processing then the removal will get queued until the operation completes,
	 * otherwise the entity will be removed immediately.
	 * @return Succeeded if this entity was successfully removed, Queued if the operation is pending or Failed otherwise
	 * (entity not in a valid state or provided entity is not a child)
	 */
	ENTITY_API EOperationResult RemoveFromParentInternal();

	/** Adds a batch of components to this entity, it will fail if it already contains a component of any component types being added. */
	void AddComponentsInternal(TArrayView<const TNotNull<component*>> NewComponents, TOptional<EVerseAccessLevel> AccessLevel = {});

	/** Converts the Verse-facing component list and forwards it to AddComponentsNative with the requested access. */
	void AddComponentsWithAccess(TArray<TNonNullPtr<component>> const& NewComponents, TOptional<EVerseAccessLevel> AccessLevel);

	/**
	 * Removes a given component or type of component from this entity, it will fail if component can't be found.
	 * @param Component The component to remove
	 * @return true if the component was successfully removed, false otherwise (e.g., entity is not in a valid state or provided component can't be found)
	 */
	bool RemoveComponentInternal(TNotNull<component*> Component)
	{
		return RemoveComponentsInternal({Component}) != EOperationResult::Failed;
	}
	ENTITY_API bool RemoveComponentInternal(const TSubclassOf<component> ComponentType);
	template<typename T> bool RemoveComponentInternal()
	{
		static_assert(std::is_base_of_v<component, T>, "Given class doesn't represent a valid component type. Make sure to inherit from component or one of its child-types.");
		return RemoveComponentInternal(TSubclassOf<component>(T::StaticClass()));
	}

	/**
	 * Removes a list of components from this entity.
	 * All components will go through a given notification phase before they all go through the next phase.
	 * If this is called while an operation is processing then the removal will get queued until the operation completes,
	 * otherwise the components will be removed immediately.
	 * @param Components The list of components to remove
	 * @return Succeeded if all components were successfully removed, Queued if the operation is pending or Failed otherwise
	 * (entity not in a valid state or provided components are not owned)
	 */	
	ENTITY_API EOperationResult RemoveComponentsInternal(TArrayView<const TNotNull<component*>> Components);

	/** Unfiltered by-value iteration for entity bookkeeping; never exposed to Verse. */
	TArray<TNonNullPtr<entity>> GetEntitiesInternal() const;
	TArray<TNonNullPtr<component>> GetComponentsInternal() const;
	/** Shared iteration bodies; a null CallerPath is a native caller and never filters. */
	void GetEntitiesImpl(TArray<TNonNullPtr<entity>>& OutResults, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath* CallerPath) const;
	void GetComponentsImpl(TArray<TNonNullPtr<component>>& OutResults, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath* CallerPath) const;

#if WITH_EDITOR
public:
	/** Tell this entity is about to be destroyed. References to it are nulled via the supplied cleanup
	 *  batch when that batch goes out of scope; pass a shared one to batch multi-entity deletes. */
	ENTITY_API void EditorDestroy(UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup);

private:
	ENTITY_API void NotifyEditorDestroy(UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup);

	/** Tears down this entity as it is about to be re-instantiated. */
	ENTITY_API void TearDownForReInstantiation(TNotNull<const UWorld*> InWorld);
#endif // WITH_EDITOR

	// Hypothetical cases of callback degeneration
	// Detection of whether the callback is implemented, see behavior tree component (macro in the derived)
	// How does that combine hierarchically
	// Init ordering 
	// Setup and requirements
	// Fast co-components access
	// Iterators for Entities/Components

	EEntityNotificationState NotificationState = EEntityNotificationState::Created;
	EEntityNotificationState NotificationStateForReentrance = EEntityNotificationState::Unset;

	/**
	 * Where GetTransformComponent last found the transform component among the components.
	 * Only a hint: every use checks that the slot still holds one, so nothing has to keep it current.
	 */
	mutable uint8 TransformComponentIndexHint = 0;

	TWeakObjectPtr<UWorld> World;

	friend FEntityAutomationAccess;
	friend ALevelEntity; // Temporary until the World handles the Entities
	friend ASimulationEntity;
	friend FScopedEntityOperation;
	friend FEntityNetworkAccess;

#if WITH_EDITOR
	// TODO: This serves as a temporary way to forward notifications from SceneGraphAPI to ALevelEntity,
	// which lives in a different plugin but is currently necessary in editor.
	// This should go away once we do not use proxy actors.
	ENTITY_API static TUniqueFunction<void(TNotNull<UWorld*>)> NotifyLevelEntityOfEntityChange_Connector;

	friend void UE::SceneGraphAPI::NotifyLevelEntityOfEntityChange(TNotNull<UWorld*> InWorld);

	static TUniqueFunction<void(TNotNull<UWorld*>)>& GetNotifyLevelEntityChangeConnector()
	{
		return NotifyLevelEntityOfEntityChange_Connector;
	}

	static void SetNotifyLevelEntityChangeConnector(TUniqueFunction<void(TNotNull<UWorld*>)>&& UpdateFunction)
	{
		NotifyLevelEntityOfEntityChange_Connector = MoveTemp(UpdateFunction);
	}

	friend FEntityPasteAccess;
#endif // WITH_EDITOR

	// diagnosable implementation.
	ENTITY_API TNonNullPtr<verse::diagnostic> GetDiagnostic();

#if WITH_EDITOR
protected:
	TWeakObjectPtr<entity> Parent;
	bool bSuppressReAdds = false;
#endif // WITH_EDITOR
};

} // verse

/** Gives replication classes access to some private entity functions */
struct FEntityNetworkAccess
{
private:

	friend verse::replication_component;
	friend UNetEntityFactory;

	static void SetParent(verse::entity* Entity, verse::entity* InParent)
	{
		Entity->SetParentInternal(InParent);
	}

	/**
	 * Returns true if the entity is inside it's begin simulation callback.
	 * Used to distinguish if the component's beginning simulation is at the same time as the entity or after the entity is already simulating.
	 */
	static bool IsInsideBeginSimulation(const verse::entity* Entity)
	{
		return Entity->NotificationState == EEntityNotificationState::BeginningSimulation;
	}
};

#if WITH_EDITOR
/** Gives limited access to entity internals needed for paste */
struct FEntityPasteAccess
{
private:
	// Classes granted this access
	friend class AEntityProxyActor;
	friend struct FEntityElementEditorPasteImporter;
	friend class UEntityElementWorldInterface;

	static FString GetRestoreParentForPaste(const verse::entity& Entity)
	{
		return Entity.RestoreParentForPaste;
	};
	static void SetRestoreParentForPaste(verse::entity& Entity, const FString& StringIn)
	{
		Entity.RestoreParentForPaste = StringIn;
	}
	static void ResetRestoreParentForPaste(verse::entity& Entity)
	{
		Entity.RestoreParentForPaste.Reset();
	}
};
#endif // WITH_EDITOR

/**
 * Utility to allow iteration of the components on an entity.
 * @note This is a temporary solution until we have a formal public API for iterating components on an entity,
 *       and should *NOT* be exposed to non-internal/non-editor use-cases (e.g., do *NOT* expose this to Verse).
 */
struct FForEachEntityComponentHelper
{
	/**
	 * Iterates all the components that exist on the specified entity.
	 *
	 * @param Entity Non-null entity whose components to iterate
	 * @param Functor A callback functor to invoke for each component - return value determines continuation. Signature: bool(TNotNull<{const} verse::component*>) or bool({const} verse::component*)
	 * @param Flags Optional flags to control iteration behavior. If SkipValidCheck is included, the functor should not use the TNotNull signature.
	 */
	template<typename NotNullEntityType, typename VisitorType
		UE_REQUIRES(std::is_convertible_v<NotNullEntityType, TNotNull<verse::entity*>> || std::is_convertible_v<NotNullEntityType, TNotNull<const verse::entity*>>)>
	static void ForEachComponent(NotNullEntityType&& Entity, VisitorType&& Functor, EEntityIterationFlags Flags = EEntityIterationFlags::None)
	{
		static constexpr bool IsConst = std::is_const_v<std::remove_reference_t<decltype(*Entity)>>;
		using DesiredEntityType = TNotNull<std::conditional_t<IsConst, const verse::entity, verse::entity>*>;
		using DesiredComponentType = TNotNull<std::conditional_t<IsConst, const verse::component, verse::component>*>;
		using NullableComponentType = std::conditional_t<IsConst, const verse::component, verse::component>*;
		using DesiredVisitorType = TFunctionRef<bool(std::conditional_t<!std::is_invocable_r_v<bool, VisitorType, NullableComponentType>, DesiredComponentType, NullableComponentType>)>;
		ForEachComponentInternal(DesiredEntityType(Forward<NotNullEntityType>(Entity)), DesiredVisitorType(Forward<VisitorType>(Functor)), Flags);
	}

private:
#if UE_ENABLE_NOTNULL_WRAPPER
	ENTITY_API static void ForEachComponentInternal(TNotNull<verse::entity*> Entity, TFunctionRef<bool(TNotNull<verse::component*>)> Functor, EEntityIterationFlags Flags = EEntityIterationFlags::None);
	ENTITY_API static void ForEachComponentInternal(TNotNull<const verse::entity*> Entity, TFunctionRef<bool(TNotNull<const verse::component*>)> Functor, EEntityIterationFlags Flags = EEntityIterationFlags::None);
#endif
	ENTITY_API static void ForEachComponentInternal(TNotNull<verse::entity*> Entity, TFunctionRef<bool(verse::component*)> Functor, EEntityIterationFlags Flags = EEntityIterationFlags::None);
	ENTITY_API static void ForEachComponentInternal(TNotNull<const verse::entity*> Entity, TFunctionRef<bool(const verse::component*)> Functor, EEntityIterationFlags Flags = EEntityIterationFlags::None);
};

/**
 * Utility to allow iteration of the child entities on an entity.
 * @note This is a temporary solution until we have a formal public API for iterating owned entities on an entity,
 *       and should *NOT* be exposed to non-internal/non-editor use-cases (e.g., do *NOT* expose this to Verse).
 */
struct FForEachEntityHelper
{
	/**
	 * Iterate all the owned entities that exist on the specified entity.
	 *
	 * @param Entity Non-null entity whose owned entities to iterate
	 * @param Functor A callback functor to invoke for each entity - return value determines continuation. Signature: bool(TNotNull<{const} verse::entity*>) or bool({const} verse::entity*)
	 * @param Flags Optional flags to control iteration behavior. If SkipValidCheck is included, the functor should not use the TNotNull signature.
	 */
	template<typename NotNullEntityType, typename VisitorType
		UE_REQUIRES(std::is_convertible_v<NotNullEntityType, TNotNull<verse::entity*>> || std::is_convertible_v<NotNullEntityType, TNotNull<const verse::entity*>>)>
	static void ForEachEntity(NotNullEntityType&& Entity, VisitorType&& Functor, EEntityIterationFlags Flags = EEntityIterationFlags::None)
	{
		static constexpr bool IsConst = std::is_const_v<std::remove_reference_t<decltype(*Entity)>>;
		using DesiredEntityType = TNotNull<std::conditional_t<IsConst, const verse::entity, verse::entity>*>;
		using NullableEntityType = std::conditional_t<IsConst, const verse::entity, verse::entity>*;
		using DesiredVisitorType = TFunctionRef<bool(std::conditional_t<!std::is_invocable_r_v<bool, VisitorType, NullableEntityType>, DesiredEntityType, NullableEntityType>)>;
		ForEachEntityInternal(DesiredEntityType(Forward<NotNullEntityType>(Entity)), DesiredVisitorType(Forward<VisitorType>(Functor)), Flags);
	}

	enum class EControlFlow : uint8
	{
		Stop, // Stop the visit
		StepOver, // Skip over to the next entity
		StepOut, // Stop iteration at this level and continue on the outer on the next entity
		StepInto, // Introspect the descendant entities if any
	};

	/**
	 * Iterate through the subtree of child entities and call the given Functor on each encountered entity,
	 * Will use the EControlFlow to know what the user wants to do next
	 *
	 * @param Entity Non-null entity whose owns entities to iterate
	 * @param Functor A callback functor to invoke for each entity - return value determines control flow. Signature: EControlFlow(TNotNull<{const} verse::entity*>)
	 */
	template<typename NotNullEntityType, typename VisitorType
		UE_REQUIRES(std::is_convertible_v<NotNullEntityType, TNotNull<verse::entity*>> || std::is_convertible_v<NotNullEntityType, TNotNull<const verse::entity*>>)>
	static void VisitDescendants(NotNullEntityType&& Entity, VisitorType&& Functor)
	{
		static constexpr bool IsConst = std::is_const_v<std::remove_reference_t<decltype(*Entity)>>;
		using DesiredEntityType = TNotNull<std::conditional_t<IsConst, const verse::entity, verse::entity>*>;
		using DesiredVisitorType = TFunctionRef<EControlFlow(DesiredEntityType)>;
		VisitDescendantsInternal(DesiredEntityType(Forward<NotNullEntityType>(Entity)), DesiredVisitorType(Forward<VisitorType>(Functor)));
	}

	/**
	 * Access-filtered variant of VisitDescendants for Verse-facing queries.
	 * Children that CallerPath cannot read are pruned along with their subtrees when Entity.EnforceAccessSpecifiers is on.
	 * Native bookkeeping should use the overload without a caller path, which never filters.
	 */
	template<typename NotNullEntityType, typename VisitorType
		UE_REQUIRES(std::is_convertible_v<NotNullEntityType, TNotNull<verse::entity*>> || std::is_convertible_v<NotNullEntityType, TNotNull<const verse::entity*>>)>
	static void VisitDescendants(NotNullEntityType&& Entity, VisitorType&& Functor, const UE::Core::FWeakVersePath& CallerPath)
	{
		static constexpr bool IsConst = std::is_const_v<std::remove_reference_t<decltype(*Entity)>>;
		using DesiredEntityType = TNotNull<std::conditional_t<IsConst, const verse::entity, verse::entity>*>;
		using DesiredVisitorType = TFunctionRef<EControlFlow(DesiredEntityType)>;
		VisitDescendantsInternal(DesiredEntityType(Forward<NotNullEntityType>(Entity)), DesiredVisitorType(Forward<VisitorType>(Functor)), &CallerPath);
	}

	/**
	 * Iterate through the subtree of child entities and call the given Functor on each encountered entity, continuing
	 * if the function returns true and stopping if it returns false.
	 *
	 * @param Entity Non-null entity whose owned entities to iterate
	 * @param Functor A callback functor to invoke for each entity - return value determines continuation. Signature: bool(TNotNull<{const} verse::entity*>)
	 * @param bIncludeStartingEntity Determines if the starting entity 'Entity' is included in the search or just its children
	 */
	template<typename NotNullEntityType, typename VisitorType
		UE_REQUIRES(std::is_convertible_v<NotNullEntityType, TNotNull<verse::entity*>> || std::is_convertible_v<NotNullEntityType, TNotNull<const verse::entity*>>)>
	static void ForEachEntityAndDescendants(NotNullEntityType&& Entity, VisitorType&& Functor, bool bIncludeStartingEntity = true)
	{
		static constexpr bool IsConst = std::is_const_v<std::remove_reference_t<decltype(*Entity)>>;
		using DesiredEntityType = TNotNull<std::conditional_t<IsConst, const verse::entity, verse::entity>*>;
		using DesiredVisitorType = TFunctionRef<bool(DesiredEntityType)>;
		ForEachEntityAndDescendantsInternal(DesiredEntityType(Forward<NotNullEntityType>(Entity)), DesiredVisitorType(Forward<VisitorType>(Functor)), bIncludeStartingEntity);
	}

	/**
	 * Iterate through the ancestor entities and call the given Functor on each encountered entity, continuing
	 * until the ancestor is nullptr.
	 *
	 * @param Entity Non-null entity whose ancestor entities will be iterated
	 * @param Functor A callback functor to invoke for each entity - return value determines continuation. Signature: bool(TNotNull<{const} verse::entity*>)
	 */
	template<typename NotNullEntityType, typename VisitorType
		UE_REQUIRES(std::is_convertible_v<NotNullEntityType, TNotNull<verse::entity*>> || std::is_convertible_v<NotNullEntityType, TNotNull<const verse::entity*>>)>
	static void ForEachAncestorEntity(NotNullEntityType&& Entity, VisitorType&& Functor)
	{
		static constexpr bool IsConst = std::is_const_v<std::remove_reference_t<decltype(*Entity)>>;
		using DesiredEntityType = TNotNull<std::conditional_t<IsConst, const verse::entity, verse::entity>*>;
		using DesiredVisitorType = TFunctionRef<bool(DesiredEntityType)>;
		ForEachAncestorEntityInternal(DesiredEntityType(Forward<NotNullEntityType>(Entity)), DesiredVisitorType(Forward<VisitorType>(Functor)));
	}

	/**
	 * Checks if one Entity is the ancestor of another Entity.
	 *
	 * @param Entity Entity to check if it is the descendant.
	 * @param Ancestor Entity to check if it is the ancestor.
	 * @returns True if Ancestor is the ancestor of Entity, otherwise false.
	 */
	ENTITY_API static bool IsAncestor(TNotNull<const verse::entity*> Entity, TNotNull<const verse::entity*> Ancestor);

	/**
	 * Copy out the current list of owned entity references.
	 *
	 * @param Entity Reference to the owning entity.
	 * @param OutArray - An object ptr array that will receive the current list. It will be reset and preallocated before copying.
	 * @param bSkipValidCheck - If TRUE, instances that are not valid (e.g. NULL/garbage) will be included. This may be desirable in some cases (e.g. fixup).
	 */
	ENTITY_API static void CopyOwnedEntitiesToArray(TNotNull<const verse::entity*> Entity, TArray<TObjectPtr<verse::entity>>& OutArray, bool bSkipValidCheck = false);

	/** Copies the owned entities; a null CallerPath is a native caller and never filters, a caller path filters per Entity.EnforceAccessSpecifiers. */
	ENTITY_API static void GetOwnedEntities(TNotNull<const verse::entity*> Entity, TArray<TNonNullPtr<verse::entity>>& OutEntities, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath* CallerPath = nullptr);

	/** True when every entity field from Root down to Entity is readable by CallerPath; cache-based queries use this because caches are not path aware. */
	ENTITY_API static bool IsDescendantAccessible(TNotNull<const verse::entity*> Root, const verse::entity* Entity, const UE::Core::FWeakVersePath& CallerPath);

private:
#if UE_ENABLE_NOTNULL_WRAPPER
	ENTITY_API static void ForEachEntityInternal(TNotNull<verse::entity*> Entity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<verse::entity*>)> Functor,
		EEntityIterationFlags Flags = EEntityIterationFlags::None);
	ENTITY_API static void ForEachEntityInternal(TNotNull<const verse::entity*> Entity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<const verse::entity*>)> Functor,
		EEntityIterationFlags Flags = EEntityIterationFlags::None);
#endif
	ENTITY_API static void ForEachEntityInternal(TNotNull<verse::entity*> Entity,
		TFunctionRef<bool /*bShouldContinue*/(verse::entity*)> Functor,
		EEntityIterationFlags Flags = EEntityIterationFlags::None);
	ENTITY_API static void ForEachEntityInternal(TNotNull<const verse::entity*> Entity,
		TFunctionRef<bool /*bShouldContinue*/(const verse::entity*)> Functor,
		EEntityIterationFlags Flags = EEntityIterationFlags::None);

	ENTITY_API static void VisitDescendantsInternal(TNotNull<verse::entity*> Entity,
		TFunctionRef<EControlFlow(TNotNull<verse::entity*> Entity)> Functor, const UE::Core::FWeakVersePath* CallerPath = nullptr);
	ENTITY_API static void VisitDescendantsInternal(TNotNull<const verse::entity*> Entity,
		TFunctionRef<EControlFlow(TNotNull<const verse::entity*> Entity)> Functor, const UE::Core::FWeakVersePath* CallerPath = nullptr);

	ENTITY_API static void ForEachEntityAndDescendantsInternal(TNotNull<verse::entity*> StartEntity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<verse::entity*> Entity)> Functor,
		bool bIncludeStartingEntity = true);
	ENTITY_API static void ForEachEntityAndDescendantsInternal(TNotNull<const verse::entity*> StartEntity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<const verse::entity*> Entity)> Functor,
		bool bIncludeStartingEntity = true);

	ENTITY_API static void ForEachAncestorEntityInternal(TNotNull<const verse::entity*> StartEntity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<verse::entity*> Entity)> Functor);
	ENTITY_API static void ForEachAncestorEntityInternal(TNotNull<const verse::entity*> StartEntity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<const verse::entity*> Entity)> Functor);
};

// SceneGraphAPI is the interface through which we should manipulate entities/components
// to ensure that necessary notifications are issued when called in Editor for any changes we make.
// The interface is safe to use at runtime too (mostly reverts to bare functions), but can result
// in minor performance costs in PIE, where its internal WITH_EDITOR blocks are present.
namespace UE::SceneGraphAPI
{
	/**
	 * Begin a batch operation on entities for this world. 
	 * This will freeze editor redraws and level entity notifications until the batch operation 
	 * ends.
	 *
	 * @param InWorld The world to which we begin batch operation.
	 */
	ENTITY_API void BeginBatchOperation(TNotNull<UWorld*> InWorld);

	/**
	 * End a batch operation on entities for this world. 
	 * This will issue editor redraws and nolevel entity notifications
	 *
	 * @param InWorld The world to which we end batch operation.
	 */
	ENTITY_API void EndBatchOperation(TNotNull<UWorld*> InWorld);

	struct FBatchOperationScope
	{
		ENTITY_API FBatchOperationScope(TNotNull<UWorld*> InWorld);
		ENTITY_API FBatchOperationScope(TNotNull<verse::entity*> InEntity);
		ENTITY_API ~FBatchOperationScope();
		UWorld* World = nullptr;
	};

	/**
	 * Construct a new entity of the specified type. It is possible to specify an entity as the outer for the newly constructed entity, but it will not
	 * be added to the parent's owned entities array until AddEntity is called.
	 *
	 * @param Entity The outer entity to create the entity under
	 * @param EntityClass The subclass of 'entity' representing the type of entity to create
	 * @param NamePrefix The prefix to use when creating the entity name, none will map to the class name
	 * @param NameGenerator [optional] Generator session for deterministic universally unique entity names; nullptr uses the global session generator
	 * @return reference to the created entity
	 */
	ENTITY_API TNotNull<verse::entity*> ConstructEntity(TNotNull<verse::entity*> Entity, TNotNull<TSubclassOf<verse::entity>> EntityClass, FName NamePrefix = NAME_None, const FUniversallyUniqueObjectNameGenerator* NameGenerator = nullptr);

	/**
	 * Creates a new entity of the specified type and adds it as a child of the specified entity.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @note Method fires a check if the child entity couldn't be created or added
	 * @param Entity The parent entity to add the new created child entity to
	 * @param EntityType The subclass of 'entity' representing the type of entity to create
	 * @param NamePrefix [optional] The prefix to use when creating the entity name, none will map to the class name
	 * @param NameGenerator [optional] Generator session for deterministic universally unique entity names; nullptr uses the global session generator
	 * @return reference to the created child entity
	 */
	ENTITY_API TNotNull<verse::entity*> CreateEntity(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::entity>& EntityType = TSubclassOf<verse::entity>(), FName NamePrefix = NAME_None, const FUniversallyUniqueObjectNameGenerator* NameGenerator = nullptr);

	/**
	 * Creates a new entity of the template type and adds it as a child of the specified entity.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @note Method fires a check if the child entity couldn't be created or added and will statically assert if the template type is not a subclass of 'entity'.
	 * @param Entity The parent entity to add the new created child entity to
	 * @return reference to the created child entity type-casted to the template type
	 */
	template<typename T>
	TNotNull<T*> CreateEntity(TNotNull<verse::entity*> Entity)
	{
		static_assert(std::is_base_of_v<verse::entity, T>, "Given class doesn't represent a valid entity type. Make sure to inherit from entity or one of its child-types.");

		// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
		return CastChecked<T>(CreateEntity(Entity, T::StaticClass()));
	}

	/**
	 * Adds a given entity to the specified entity.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Entity The parent entity to add the entity to
	 * @param EntityToAdd The actual entity to add
	 * @return true if then entity was successfully added, false otherwise
	 */
	ENTITY_API bool AddEntity(TNotNull<verse::entity*> Entity, TNotNull<verse::entity*> EntityToAdd);

	/**
	 * Removes a given entity from the specified parent entity.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Entity The parent entity to remove the child entity from
	 * @param EntityToRemove The actual entity to remove
	 * @param bBatchOperation Indicates to not refresh as other operations will follow
	 * @return true if entity was successfully removed, false otherwise
	 */
	ENTITY_API bool RemoveOwnedEntity(TNotNull<verse::entity*> Entity, TNotNull<verse::entity*> EntityToRemove);

	/**
	 * Construct a component of the specified type for the specified entity, it will fail if a component of that type already exists.
	 *
	 * @param Entity The entity to add the construct component for
	 * @param ComponentType The subclass of 'component' representing the type of the component to create
	 * @return pointer to the constructed component if it succeeds, nullptr otherwise (e.g., component of that type already exists)
	 */
	ENTITY_API verse::component* ConstructComponent(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType);
	/**
	 * Construct a component of the specified type for the specified entity, it will fail if a component of that type already exists.
	 *
	 * @param Entity The entity to add the construct component for
	 * @note Method will statically assert if the template type is not a subclass of 'component'.
	 * @return pointer to the constructed component if it succeeds, nullptr otherwise (e.g., component of that type already exists)
	 */
	template<typename T>
	T* ConstructComponent(TNotNull<verse::entity*> Entity)
	{
		static_assert(std::is_base_of_v<verse::component, T>, "Given class doesn't represent a valid component type. Make sure to inherit from component or one of its child-types.");

		// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
		return CastChecked<T>(ConstructComponent(Entity, T::StaticClass()), ECastCheckedType::NullAllowed);
	}
	/**
	 * Construct a component of the specified type for the specified entity, it will fail if a component of that type already exists.
	 *
	 * @param Entity The entity to add the construct component for
	 * @param ComponentType The subclass of 'component' representing the type of the component to create
	 * @note Method will statically assert if the template type is not a subclass of 'component'.
	 * @return pointer to the constructed component if it succeeds, nullptr otherwise (e.g., component of that type already exists)
	 */
	template<typename T>
	T* ConstructComponent(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType)
	{
		static_assert(std::is_base_of_v<verse::component, T>, "Given class doesn't represent a valid component type. Make sure to inherit from component or one of its child-types.");

		// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
		return CastChecked<T>(ConstructComponent(Entity, ComponentType), ECastCheckedType::NullAllowed);
	}

	/**
	 * Creates and adds a component of the specified type to the specified entity, it will fail if a component of that type already exists.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Entity The entity to add the created component to
	 * @param ComponentType The subclass of 'component' representing the type of the component to create
	 * @return pointer to the created component if it succeeds, nullptr otherwise (e.g., component of that type already exists)
	 */
	ENTITY_API verse::component* CreateComponent(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType);

	/**
	 * Creates and adds a component of the template type to this entity, it will fail if a component of that type already exists.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Entity The entity to add the created component to
	 * @note Method will statically assert if the template type is not a subclass of 'component'.
	 * @return pointer to the created component type-casted to the template type if it succeeds, nullptr otherwise (e.g., component of that type already exists)
	 */
	template<typename T>
	T* CreateComponent(TNotNull<verse::entity*> Entity)
	{
		static_assert(std::is_base_of_v<verse::component, T>, "Given class doesn't represent a valid component type. Make sure to inherit from component or one of its child-types.");

		// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
		return CastChecked<T>(CreateComponent(Entity, T::StaticClass()), ECastCheckedType::NullAllowed);
	}

	/**
	 * Creates and adds a component of the template type to this entity, it will fail if a component of that type already exists.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Entity The entity to add the created component to
	 * @param ComponentType The subclass of 'component' representing the type of the component to create
	 * @note Method will statically assert if the template type is not a subclass of 'component'.
	 * @return pointer to the created component type-casted to the template type if it succeeds, nullptr otherwise (e.g., component of that type already exists)
	 */
	template<typename T>
	T* CreateComponent(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType)
	{
		static_assert(std::is_base_of_v<verse::component, T>, "Given class doesn't represent a valid component type. Make sure to inherit from component or one of its child-types.");

		// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
		return CastChecked<T>(CreateComponent(Entity, ComponentType), ECastCheckedType::NullAllowed);
	}

	/**
	 * Adds a given component to the specified entity, it will fail if the entity cannot take it, see verse::entity::CanAddComponent.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Entity The entity to add the component to
	 * @param ComponentToAdd The component to add
	 * @return true if the component was successfully added, false otherwise
	 */
	ENTITY_API bool AddComponent(TNotNull<verse::entity*> Entity, TNotNull<verse::component*> ComponentToAdd);

	/**
	 * Retrieves the first component that inherits from the specified subclass of 'component' or will create one if it can't be found.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Entity The entity to get or create the component from
	 * @param ComponentType The subclass of 'component' representing the type of the component to retrieve or create
	 * @return a none null pointer to the created component if it succeeded
	 */
	ENTITY_API verse::component* GetOrCreateComponentByType(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType);

	/**
	 * Retrieves the first component that inherits from the template type or will create one if it can't be found.
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @note Method will statically assert if the template type is not a subclass of 'component'.
	 * @param Entity The entity to get or create the component from
	 * @return type-casted pointer to the component if creation succeeded
	 */
	template<typename T>
	T* GetOrCreateComponentByType(TNotNull<verse::entity*> Entity)
	{
		static_assert(std::is_base_of_v<verse::component, T>, "Given class doesn't represent a valid component type. Make sure to inherit from component or one of its child-types.");

		// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
		return CastChecked<T>(GetOrCreateComponentByType(Entity, T::StaticClass()), ECastCheckedType::NullAllowed);
	}

	/**
	 * Retrieves the first component that inherits from the specified subclass of 'component' or will create a transient one if it can't be found.
	 *
	 * @param Entity The entity to get or create the component from
	 * @param ComponentType The subclass of 'component' representing the type of the component to retrieve or create
	 * @return pointer to the component
	 */
	ENTITY_API verse::component* GetOrCreateTransientComponentByType(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType);

	/**
	 * Retrieves the first component that inherits from the specified subclass of 'component' or will create a transient one if it can't be found.
	 *
	 * @note Method will statically assert if the template type is not a subclass of 'component'.
	 * @param Entity The entity to get or create the component from
	 * @return type-casted reference to the component if possible
	 */
	template<typename T>
	T* GetOrCreateTransientComponentByType(TNotNull<verse::entity*> Entity)
	{
		static_assert(std::is_base_of_v<verse::component, T>, "Given class doesn't represent a valid component type. Make sure to inherit from component or one of its child-types.");

		// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
		return CastChecked<T>(GetOrCreateTransientComponentByType(Entity, T::StaticClass()), ECastCheckedType::NullAllowed);
	}

	/**
	 * Removes a given component from the specified entity, it will fail if component can't be found.
	 * (handles all the changed events needed for the engine to recognize this change)
	 * 
	 * @param Entity The entity to remove the component from
	 * @param ComponentToRemove The actual component to remove
	 * @return true if the component was successfully removed, false otherwise (e.g., entity is not in a valid state or provided component can't be found)
	 */
	ENTITY_API bool RemoveComponent(TNotNull<verse::entity*> Entity, TNotNull<verse::component*> ComponentToRemove);

	/**
	 * TODO: This function does not MarkForGarbage the component anymore. Needs to be updated
	 * 
	 * Removes and marks as garbage a given component from the specified entity
	 * (handles all the changed events needed for the engine to recognize this change)
	 *
	 * @param Entity The entity to remove the component from
	 * @param ComponentToDestroy The actual component to remove and mark as garbage
	 * @param ReferenceCleanup optional pointer to a reference cleanup structure to batch the reference cleanup into one pass if multiple components are destroyed.
	 * @return true if the component was successfully removed and marked as garbage, false otherwise (e.g., entity is not in a valid state or provided component can't be found)
	 */
	ENTITY_API bool DestroyComponent(TNotNull<verse::entity*> Entity, TNotNull<verse::component*> ComponentToDestroy, UE::SceneGraphAPI::FScopedEntityReferenceCleanup* ReferenceCleanup = nullptr);

	/** Reason describing why or why not an entity can be added to another entity. */
	enum class EAddEntityResult
	{
		/** The operation is acceptable. */
		Ok,

		/** Failure. Child is not valid. */
		InvalidChild,

		/** Failure. Parent and child are the same entity. */
		SameEntity,
		/** Failure. The entity hierarchy would become recursive. */
		RecursiveHierarchy,
		/** Failure. The archetype hierarchy would become recursive. */
		RecursiveInheritance,

		/** Failure. Parent class is abstract. (Only for CreateEntity operation) */
		AbstractParentClass,
		/** Failure. Child class is abstract. (Only for CreateEntity operation) */
		AbstractChildClass,
	};

	/**
	 * Tests if entity 'Child' may be added to entity 'Parent'.
	 * @param Parent The entity to which Child would be added to.
	 * @param Child The entity that would be added to Parent.
	 * @returns Enum that denotes success or the reason why the operation would fail.
	 */
	ENTITY_API EAddEntityResult CanAddEntity(TNotNull<const verse::entity*> Parent, TNotNull<const verse::entity*> Child);
	/**
	 * Tests if an entity of type 'ChildClass' may be created and added to entity 'Parent'.
	 * @param Parent The entity to which the new entity would be added to.
	 * @param ChildClass The entity class that would be used to create a new child entity.
	 * @s Enum that denotes success or the reason why the operation would fail.
	 */
	ENTITY_API EAddEntityResult CanCreateEntity(TNotNull<const verse::entity*> Parent, TNotNull<TSubclassOf<verse::entity>> ChildClass);
	/**
	 * Tests if entity 'Child' may be added to a newly created entity of type 'ParentClass'.
	 * @param ParentClass The entity class that would be used to create a new parent entity.
	 * @param Child The entity that would be added to the new entity.
	 * @return Enum that denotes success or the reason why the operation would fail.
	 */
	ENTITY_API EAddEntityResult CanCreateEntity(TNotNull<TSubclassOf<verse::entity>> ParentClass, TNotNull<const verse::entity*> Child);
	/**
	 * Tests if an entity of type 'ChildClass' may be created and added to a newly created entity of type 'ParentClass'.
	 * @param ParentClass The entity class that would be used to create a new parent entity.
	 * @param ChildClass The entity class that would be used to create a new child entity.
	 * @return Enum that denotes success or the reason why the operation would fail.
	 */
	ENTITY_API EAddEntityResult CanCreateEntities(TNotNull<TSubclassOf<verse::entity>> ParentClass, TNotNull<TSubclassOf<verse::entity>> ChildClass);

	/**
	 * Gets the assets for every component on the entity and all of its children entities and preloads them and stores refs to them in the verse assets. If this runs on the server, it will skip any client-only assets. NOTE: This can return false and still call the callback! (It loaded all assets before returning from the function)
	 * @param Entity The entity that will be queried for assets.
	 * @param FinishedLoadingCallback Callback that will be called once the assets for this entity are loaded.
	 */
	ENTITY_API bool PreloadEntityNative(TNonNullPtr<const verse::entity> Entity, const verse::Assets::FPreloadAssetsAsyncDelegate& FinishedLoadingCallback);

#if WITH_AUTOMATION_WORKER
	// Special version allowing us to test server/client loading explicitly (since tests can run w/ and w/o a server)
	ENTITY_API bool PreloadEntityTest(TNonNullPtr<const verse::entity> Entity, verse::Assets::EReferencedAssetsFlags AssetFlags, const verse::Assets::FPreloadAssetsAsyncDelegate& FinishedLoadingCallback);
#endif

	/**
	 * Sets the Verse access specifier of the field that owns the given subobject, recording the
	 * property as overridden so the value persists under overridable serialization.
	 * Use for user edits only. initialization paths use UE::AccessSpecifier::SetOwningFieldAccessSpecifier.
	 *
	 * @param Subobject The subobject whose owning field's access specifier is being edited
	 * @param InSpec The access specifier to set
	 * @warning This is an API that is subject to change.  The current UObject based serialization scheme for recording
	 *  access specifier information for entity and component fields relies on saving the information to the value of the field. 
	 *  This is subject to change when fields become first-class serializable things.
	 * @warning The current API does not enforce whether setting the AccessSpecifier is legal to do so.
	 */
	UE_INTERNAL
	ENTITY_API void EditOwningFieldAccessSpecifier(TNotNull<UBaseVerseSubobject*> Subobject, const FVerseAccessSpecifier& InSpec);
} // UE::SceneGraphAPI

#if WITH_EDITOR
namespace UE::EntityOverrideHelpers
{
	ENTITY_API void CreateExternalObjectPackage(TNonNullPtr<verse::entity> ParentEntity, TNonNullPtr<verse::entity> Entity, bool bCanDirty);
	ENTITY_API void CreateExternalPackages(TNonNullPtr<verse::entity> Entity, bool bCanDirty);
	ENTITY_API void RemoveExternalPackages(TNonNullPtr<verse::entity> Entity, bool bCanDirty);
}
#endif //#if WITH_EDITOR
