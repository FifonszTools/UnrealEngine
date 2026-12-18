// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Algo/Copy.h"
#include "Component.h"
#include "Entity.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "Misc/VersePath.h"

#include "EntityTestSuite.test_component.gen.h"
#include "EntityTestSuite.test_component_2.gen.h"
#include "EntityTestSuite.derived_test_component.gen.h"
#include "EntityTestSuite.second_derived_test_component.gen.h"
#include "EntityTestSuite.lambda_test_component.gen.h"
#include "EntityTestSuite.lambda_test_component_2.gen.h"
#include "EntityTestSuite.test_prefab_component.gen.h"
#include "EntityTestSuite.test_prefab_entity.gen.h"
#include "EntityTestSuite.unset_property_component.gen.h"
#include "EntityTestSuite.property_component.gen.h"
#include "EntityTestSuite.test_entity.gen.h"
#include "EntityTestSuite.derived_test_entity.gen.h"
#include "EntityTestSuite.overridden_test_entity.gen.h"
#include "EntityTestSuite.field_access_test_entity.gen.h"
#include "EntityTestSuite.transient_test_type.gen.h"
#include "EntityTestSuite.transform_intrinsic_test_component.gen.h"

#include "Tests/NetTestHelpers.h"

#include "Net/Core/Connection/NetEnums.h"
#include "Net/ReplicatedMovementHandler.h"

#if WITH_EDITOR
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#endif

#if WITH_AUTOMATION_WORKER
#include "ReplicationEntityComponent.h"
#include "SimulationEntity.h"
#endif // WITH_AUTOMATION_WORKER

class FBoolProperty;
class UEntityPrefab;

namespace verse
{
	class transform_component;
}

namespace FEntityTestHelpers
{
	ENTITYTESTSUITE_API void RemoveTedsEntityData(verse::entity* Entity);
	bool ENTITYTESTSUITE_API ShouldDebugBreakAndReturnOnFailure();

	/** The logic field of Object named VerseFieldName in Verse, looked up by its Verse name since the UE property name is mangled. Reports an error on Test when there is none. */
	ENTITYTESTSUITE_API FBoolProperty* FindVerseLogicField(FAutomationTestBase& Test, TNotNull<UObject*> Object, const FString& VerseFieldName);

	/** Writes a replicated logic field the way a network deserialize leaves it, without running its RepNotify. */
	ENTITYTESTSUITE_API void SetReplicatedLogicField(FAutomationTestBase& Test, TNotNull<UObject*> Object, const FString& VerseFieldName, bool bValue);

	/** Runs a replicated field's RepNotify the way the replication layer does: through the function its property names. */
	ENTITYTESTSUITE_API void NotifyReplicatedLogicField(FAutomationTestBase& Test, TNotNull<UObject*> Object, const FString& VerseFieldName);

	/** Writes a local transform the way live edit leaves it on a server: into the property, marked dirty for replication, with no setter and no RepNotify. Reports an error on Test when it cannot. */
	ENTITYTESTSUITE_API void WriteLocalTransformProperty(FAutomationTestBase& Test, TNotNull<verse::transform_component*> TransformComponent, const FTransform& NewLocalTransform);

	// To avoid pulling in editor context it is usually a good idea to create a fresh text context for each test! 
	// Optionally set this world as the GWorld during the scope of the test if your situation requires it.
	struct FEntityTestContext
	{
	public:
		TObjectPtr<UWorld> TestWorld = nullptr;

	public:
		ENTITYTESTSUITE_API FEntityTestContext(EWorldType::Type TestWorldType = EWorldType::Game, bool bSetAsGWorld = false, bool bBeginPlay = true);
		ENTITYTESTSUITE_API virtual ~FEntityTestContext();

	private:
		TObjectPtr<UWorld> OldGWorld = nullptr;
	};

#if WITH_EDITOR
	/**
	 * Forces async static mesh compilation on for its lifetime and restores the previous setting on destruction, so a
	 * spec that rebuilds a mesh and inspects the in-flight compile does not depend on the editor's configuration (off,
	 * or paused for debugging). Check IsActive() and skip when the platform cannot compile asynchronously at all.
	 */
	class FScopedAsyncStaticMeshCompilation
	{
	public:
		ENTITYTESTSUITE_API FScopedAsyncStaticMeshCompilation();
		ENTITYTESTSUITE_API ~FScopedAsyncStaticMeshCompilation();

		/** False when static mesh compilation stays synchronous even with the console variable forced on. */
		ENTITYTESTSUITE_API bool IsActive() const;

	private:
		FScopedCVar<int32> AsyncCompilationCVar;
	};
#endif // WITH_EDITOR

	/**
	 * A world's movement handler for its lifetime, which draws one object Offset away from the pose a spec gives it.
	 * A handler that smooths a correction out of view does the same.
	 * Puts back the handler it displaced on destruction.
	 */
	class FScopedRenderOffsetHandler final : public IReplicatedMovementHandler
	{
	public:
		explicit FScopedRenderOffsetHandler(UWorld& InWorld)
			: World(InWorld)
			, Displaced(InWorld.GetReplicatedMovementHandler())
		{
			if (Displaced != nullptr)
			{
				World.ClearReplicatedMovementHandler(Displaced);
			}
			World.SetReplicatedMovementHandler(this);
		}

		virtual ~FScopedRenderOffsetHandler() override
		{
			World.ClearReplicatedMovementHandler(this);
			if (Displaced != nullptr)
			{
				World.SetReplicatedMovementHandler(Displaced);
			}
		}

		virtual bool GetRenderTransform(const UObject* Replicated, FTransform& OutWorld) const override
		{
			if (Drawn == nullptr || Replicated != Drawn)
			{
				return false;
			}
			OutWorld = Simulated;
			OutWorld.AddToTranslation(Offset);
			return true;
		}

		/**
		 * What the handler draws away from where it is simulated, an entity's transform component.
		 * Null draws nothing away.
		 */
		const UObject* Drawn = nullptr;
		/** Where Drawn is simulated, and how far from there it is drawn. */
		FTransform Simulated = FTransform::Identity;
		FVector Offset = FVector::ZeroVector;

	private:
		UWorld& World;
		IReplicatedMovementHandler* Displaced = nullptr;
	};

	/**
	 * Registers a Verse path that stands in for a Verse caller in access tests, and unregisters it on destruction.
	 * Runtime access checks deny a caller the Verse path registry doesn't know, so the invalid handle can't stand in for one.
	 * The path is a public module no field is scoped to, so it reads what any Verse code could.
	 */
	class FScopedVerseCaller
	{
	public:
		ENTITYTESTSUITE_API FScopedVerseCaller();
		ENTITYTESTSUITE_API ~FScopedVerseCaller();
		UE_NONCOPYABLE(FScopedVerseCaller);

		const UE::Core::FWeakVersePath& GetPath() const
		{
			return CallerPath;
		}

	private:
		UE::Core::FWeakVersePath CallerPath = UE::Core::InvalidVersePathHandle;
	};

	/**
	 * Load a prefab asset file so it can be used to create entities from its template 
	 * @param PackagePath: The path where the uasset is located in
	 * @param PrefabAssetName: The name of the uasset containing the Prefab
	 */
	ENTITYTESTSUITE_API UEntityPrefab* LoadPrefabAsset(const FString& PackagePath, const FString& PrefabAssetName);
}

#if WITH_AUTOMATION_WORKER
struct FEntityAutomationAccess
{
	static EEntityNotificationState GetNotificationState(TNotNull<const verse::entity*> Entity)
	{
		return Entity->NotificationState;
	}

	static int32 GetNumOwnedEntities(TNotNull<const verse::entity*> Entity)
	{
		return Entity->OwnedEntities.Num();
	}

	static int32 GetNumEntityComponents(TNotNull<const verse::entity*> Entity)
	{
		return Entity->Components.Num();
	}

	/** The connector of the node that marks the entity net-dirty after a transform change. Connected on a server only. */
	static FUpdateConnector& GetOnTransformChangedConnector(TNotNull<verse::replication_component*> ReplicationComponent)
	{
		return ReplicationComponent->OnTransformChangedConnector;
	}

	/** Appends to the serialized component list as loading does, without the checks of the component API (null and repeats allowed). */
	static void AddSerializedComponentUnchecked(TNotNull<verse::entity*> Entity, UObject* Component)
	{
		Entity->Components.Add(Component);
	}

	/** Empties the serialized component list, e.g. to clean up after AddSerializedComponentUnchecked. */
	static void ResetSerializedComponentsUnchecked(TNotNull<verse::entity*> Entity)
	{
		Entity->Components.Reset();
	}

	static void NotifyInitialize(TNotNull<verse::entity*> Entity, TNotNull<UWorld*> World)
	{
		TNotNull<verse::simulation_entity*> SimulationEntity = ASimulationEntity::GetRootSimulationEntity(World);
		if (!SimulationEntity->OwnedEntities.Contains(Entity))
		{
			SimulationEntity->OwnedEntities.Emplace(Entity);
		}
		Entity->Initialize(SimulationEntity);
	}

	static void NotifyAddedToScene(TNotNull<verse::entity*> Entity, TNotNull<UWorld*> World)
	{
		Entity->AddedToScene(World);
	}

	static void NotifyBeginSimulation(TNotNull<verse::entity*> Entity)
	{
		Entity->BeginSimulation();
	}

	static void NotifyEndSimulation(TNotNull<verse::entity*> Entity)
	{
		Entity->EndSimulation();
	}

	static void NotifyRemovingFromScene(TNotNull<verse::entity*> Entity, TNotNull<UWorld*> World)
	{
		Entity->RemovingFromScene(World);
	}

	static void NotifyUninitialize(TNotNull<verse::entity*> Entity, TNotNull<UWorld*> World)
	{
		Entity->Uninitialize();
		TNotNull<verse::simulation_entity*> SimulationEntity = ASimulationEntity::GetRootSimulationEntity(World);
		if (SimulationEntity->OwnedEntities.Contains(Entity))
		{
			SimulationEntity->OwnedEntities.Remove(Entity);
		}
	}

	/** Ends the simulation's hold on Entity without uninitializing it, leaving its components initialized for the garbage collector to destroy. */
	static void ReleaseWithoutUninitialize(TNotNull<verse::entity*> Entity, TNotNull<UWorld*> World)
	{
		TNotNull<verse::simulation_entity*> SimulationEntity = ASimulationEntity::GetRootSimulationEntity(World);
		SimulationEntity->OwnedEntities.Remove(Entity);
	}

	static void Shutdown(verse::entity* Entity, TNotNull<UWorld*> World)
	{
		if (!Entity)
		{
			return;
		}

		if (verse::entity* Parent = Entity->GetParentNative())
		{
			if (Parent->GetEntities().Contains(Entity))
			{
				Entity->RemoveFromParent();
				return;
			}
		}

		switch (Entity->NotificationState)
		{
		case EEntityNotificationState::BeganSimulation:
			Entity->EndSimulation();
			// Intentional fall thru...
		case EEntityNotificationState::AddedToScene:
		case EEntityNotificationState::EndedSimulation:
			Entity->RemovingFromScene(World);
			// Intentional fall thru...
		case EEntityNotificationState::Initialized:
		case EEntityNotificationState::RemovedFromScene:
			Entity->Uninitialize();
			// Intentional fall thru...
		case EEntityNotificationState::Created:
		case EEntityNotificationState::Uninitialized:
			break;
		default:
			{
				checkf(false, TEXT("The entity is in an unhandled state for disposing."));
			}
		}
	}
	static verse::entity* ConstructEntity(verse::entity* Entity, const TSubclassOf<verse::entity> EntityType)
	{
		return (Entity) ? static_cast<verse::entity*>(UE::SceneGraphAPI::ConstructEntity(Entity, EntityType)) : nullptr;
	}

	template<typename T = verse::entity> static T* ConstructEntity(verse::entity* Entity)
	{
		return static_cast<T*>(ConstructEntity(Entity, T::StaticClass()));
	}

	static TNotNull<verse::entity*> ConstructEntity(UObject* Outer, TNotNull<TSubclassOf<verse::entity>> EntityClass, FName NamePrefix = NAME_None)
	{
		const FName NewEntityName = MakeUniversallyUniqueObjectName(Outer, NamePrefix.IsNone() ? EntityClass->GetFName() : NamePrefix);
		verse::entity* NewEntity = NewObject<verse::entity>(Outer, NotNullGet(EntityClass), NewEntityName, RF_Transactional | (Outer ? Outer->GetMaskedFlags(RF_ArchetypeObject) : RF_NoFlags));
		return NewEntity;
	}

	static verse::entity* CreateEntity(verse::entity* Entity, const TSubclassOf<verse::entity> EntityType)
	{
		return (Entity) ? static_cast<verse::entity*>(UE::SceneGraphAPI::CreateEntity(Entity, EntityType)) : nullptr;
	}

	template<typename T = verse::entity> static T* CreateEntity(verse::entity* Entity)
	{
		return static_cast<T*>(CreateEntity(Entity, T::StaticClass()));
	}

	static bool AddEntity(verse::entity* Entity, verse::entity* EntityToAdd)
	{
		return (Entity && EntityToAdd) ? UE::SceneGraphAPI::AddEntity(Entity, EntityToAdd) : false;
	}

	static bool RemoveEntity(verse::entity* Entity, verse::entity* EntityToRemove)
	{
		return (Entity && EntityToRemove) ? UE::SceneGraphAPI::RemoveOwnedEntity(Entity, EntityToRemove) : false;
	}

	static bool RemoveEntities(verse::entity* Entity, TArrayView<verse::entity* const> EntitiesToRemove)
	{
		if (!Entity || EntitiesToRemove.IsEmpty())
		{
			return false;
		}

		TArray<TNotNull<verse::entity*>> Entities;
		Entities.Reserve(EntitiesToRemove.Num());
		Algo::CopyIf(EntitiesToRemove, Entities, [](verse::entity* Entity) { return Entity != nullptr; });

		if (Entities.IsEmpty())
		{
			return false;
		}

		// Note that this function is not using UE::SceneGraphAPI since there is no matching function that
		// handles a list of entities. So it is used only for testing batch removal in case it gets eventually exposed.
		return Entity->RemoveEntitiesInternal(Entities) != verse::entity::EOperationResult::Failed;
	}

	static verse::component* ConstructComponent(verse::entity* Entity, const TSubclassOf<verse::component> ComponentType)
	{
		return (Entity) ? UE::SceneGraphAPI::ConstructComponent(Entity, ComponentType) : nullptr;
	}

	template<typename T> static T* ConstructComponent(verse::entity* Entity)
	{
		return static_cast<T*>(ConstructComponent(Entity, T::StaticClass()));
	}

	static verse::component* CreateComponent(verse::entity* Entity, const TSubclassOf<verse::component> ComponentType)
	{
		return (Entity) ? UE::SceneGraphAPI::CreateComponent(Entity, ComponentType) : nullptr;
	}

	template<typename T> static T* CreateComponent(verse::entity* Entity)
	{
		return static_cast<T*>(CreateComponent(Entity, T::StaticClass()));
	}

	static bool RemoveComponent(verse::entity* Entity, verse::component* ComponentToRemove)
	{
		return (Entity && ComponentToRemove) ? UE::SceneGraphAPI::RemoveComponent(Entity, ComponentToRemove) : false;
	}

	static bool RemoveComponents(verse::entity* Entity, TArrayView<verse::component* const> ComponentsToRemove)
	{
		if (!Entity || ComponentsToRemove.IsEmpty())
		{
			return false;
		}

		TArray<TNotNull<verse::component*>> Components;
		Components.Reserve(ComponentsToRemove.Num());
		Algo::CopyIf(ComponentsToRemove, Components, [](verse::component* Component) { return Component != nullptr; });

		if (Components.IsEmpty())
		{
			return false;
		}

		// Note that this function is not using UE::SceneGraphAPI since there is no matching function that
		// handles a list of components. So it is used only for testing batch removal in case it gets eventually exposed.
		return Entity->RemoveComponentsInternal(Components) != verse::entity::EOperationResult::Failed;
	}

	// -----------------------------------------------------------------------
	// Low-level helpers for packing / serialization unit tests.
	// These bypass the full entity lifecycle and operate directly on the
	// serialized data arrays — use only in tests that verify structural
	// correctness rather than entity behaviour.
	// -----------------------------------------------------------------------

	/** Directly append Child to Parent's OwnedEntities without triggering lifecycle. */
	static void AddOwnedEntityDirect(TNotNull<verse::entity*> Parent, TNotNull<verse::entity*> Child)
	{
		Parent->OwnedEntities.Emplace(Child);
	}

	/** Directly append Component to Entity's Components without triggering lifecycle. */
	static void AddComponentDirect(TNotNull<verse::entity*> Entity, TNotNull<verse::component*> Component)
	{
		Entity->Components.Emplace(Component);
	}

	/** Return the number of elements in Entity's Components array. */
	static int32 GetComponentsNum(TNotNull<const verse::entity*> Entity)
	{
		return Entity->Components.Num();
	}

};
#endif // WITH_AUTOMATION_WORKER

// Replication tests use the PIE workflow so they can only be run with editor code
#if WITH_EDITOR

/** Struct that automatically sets up the replication worlds so they can execute scene graph code */
struct FSetupEntityNetTests
{
	ENTITYTESTSUITE_API FSetupEntityNetTests();

	/** Use this constructor to setup a test running Iris */
	ENTITYTESTSUITE_API FSetupEntityNetTests(EReplicationSystem RepSystem);

	ENTITYTESTSUITE_API ~FSetupEntityNetTests();

	/** Must be called before starting the unit test */
	ENTITYTESTSUITE_API void BeforeEach();
	
	/** Must be called after ending the unit test */
	ENTITYTESTSUITE_API void AfterEach();

	ENTITYTESTSUITE_API void SetReplicationSystem(EReplicationSystem RepSystem);

	/** Call this after instantiating the FTestWorlds framework */
	ENTITYTESTSUITE_API void OnTestWorldCreated(UE::Net::FTestWorlds& TestWorld);

	/** Set a functor that gets called everytime a client loads a map */
	void SetClientPostLoadMapFunctor(TFunction<void(UWorld* NewClientWorld, int32 NewClientId)> InPostLoadMapFunctor)
	{
		PostLoadMapFunctor = InPostLoadMapFunctor;
	}

	/** Add a CVar that will get automatically reverted back to its initial state on destruction */
	ENTITYTESTSUITE_API void AddTempCVar(const TCHAR* CVar, int32 Value);

	TFunction<void(UWorld* NewClientWorld, int32 NewClientId)> PostLoadMapFunctor;

	TArray<TUniquePtr<UE::Net::FScopedCVarOverrideInt>> TempCVars;

	FDelegateHandle OnPostLoadMapHandle;

private:

	UE::Net::FTestWorlds* TestWorldPtr = nullptr;
};
#endif //WITH_EDITOR

namespace verse {

class test_component : public component
{
	TEST_COMPONENT_BODY()
};

class test_component_2 : public component
{
	TEST_COMPONENT_2_BODY()
};

class derived_test_component : public test_component
{
	DERIVED_TEST_COMPONENT_BODY()
};

class second_derived_test_component : public test_component
{
	SECOND_DERIVED_TEST_COMPONENT_BODY()
};

class lambda_test_component : public component
{
	LAMBDA_TEST_COMPONENT_BODY()

protected:
	virtual void OnInitializedInternal() override
	{
		Super::OnInitializedInternal();
		if (OnInitializedFunc)
		{
			OnInitializedFunc();
		}
	}

	virtual void OnUninitializingInternal() override
	{
		Super::OnUninitializingInternal();
		if (OnUninitializingFunc)
		{
			OnUninitializingFunc();
		}
	}

	virtual void OnAddedToSceneInternal() override
	{
		Super::OnAddedToSceneInternal();
		if (OnAddedToSceneFunc)
		{
			OnAddedToSceneFunc();
		}
	}

	virtual void OnRemovingFromSceneInternal() override
	{
		Super::OnRemovingFromSceneInternal();
		if (OnRemovingFromSceneFunc)
		{
			OnRemovingFromSceneFunc();
		}
	}

	virtual void OnBeginSimulationInternal() override
	{
		Super::OnBeginSimulationInternal();
		if (OnBeginSimulationFunc)
		{
			OnBeginSimulationFunc();
		}
	}

	virtual void OnEndSimulationInternal() override
	{
		Super::OnEndSimulationInternal();
		if (OnEndSimulationFunc)
		{
			OnEndSimulationFunc();
		}
	}

	virtual void OnSimulateInternal()
	{
		if (OnSimulateFunc)
		{
			OnSimulateFunc();
		}
	}

	virtual void OnSimulateCancelledInternal()
	{
		if (OnSimulateCancelledFunc)
		{
			OnSimulateCancelledFunc();
		}
	}

public:

	TFunction<void()> OnInitializedFunc;
	TFunction<void()> OnAddedToSceneFunc;
	TFunction<void()> OnBeginSimulationFunc;
	TFunction<void()> OnSimulateFunc;
	TFunction<void()> OnSimulateCancelledFunc;
	TFunction<void()> OnEndSimulationFunc;
	TFunction<void()> OnRemovingFromSceneFunc;
	TFunction<void()> OnUninitializingFunc;
};

class lambda_test_component_2 : public component
{
	LAMBDA_TEST_COMPONENT_2_BODY()

protected:
	virtual void OnInitializedInternal() override
	{
		Super::OnInitializedInternal();
		if (OnInitializedFunc)
		{
			OnInitializedFunc();
		}
	}

	virtual void OnUninitializingInternal() override
	{
		Super::OnUninitializingInternal();
		if (OnUninitializingFunc)
		{
			OnUninitializingFunc();
		}
	}

	virtual void OnAddedToSceneInternal() override
	{
		Super::OnAddedToSceneInternal();
		if (OnAddedToSceneFunc)
		{
			OnAddedToSceneFunc();
		}
	}

	virtual void OnRemovingFromSceneInternal() override
	{
		Super::OnRemovingFromSceneInternal();
		if (OnRemovingFromSceneFunc)
		{
			OnRemovingFromSceneFunc();
		}
	}

	virtual void OnBeginSimulationInternal() override
	{
		Super::OnBeginSimulationInternal();
		if (OnBeginSimulationFunc)
		{
			OnBeginSimulationFunc();
		}
	}

	virtual void OnEndSimulationInternal() override
	{
		Super::OnEndSimulationInternal();
		if (OnEndSimulationFunc)
		{
			OnEndSimulationFunc();
		}
	}

	virtual void OnSimulateInternal()
	{
		if (OnSimulateFunc)
		{
			OnSimulateFunc();
		}
	}

	virtual void OnSimulateCancelledInternal()
	{
		if (OnSimulateCancelledFunc)
		{
			OnSimulateCancelledFunc();
		}
	}

public:

	TFunction<void()> OnInitializedFunc;
	TFunction<void()> OnAddedToSceneFunc;
	TFunction<void()> OnBeginSimulationFunc;
	TFunction<void()> OnSimulateFunc;
	TFunction<void()> OnSimulateCancelledFunc;
	TFunction<void()> OnEndSimulationFunc;
	TFunction<void()> OnRemovingFromSceneFunc;
	TFunction<void()> OnUninitializingFunc;
};

class test_prefab_component : public component
{
	TEST_PREFAB_COMPONENT_BODY()
public:
	TVal<int64> TestInt;
};

class test_prefab_entity : public entity
{
	TEST_PREFAB_ENTITY_BODY()
public:
	TVal<int64> TestInt;
};

class unset_property_component : public component
{
	UNSET_PROPERTY_COMPONENT_BODY()
public:
	TVal<int64> RequiredInt;
};

class property_component : public component
{
	PROPERTY_COMPONENT_BODY()

public:
	TVal<int64> Integer;
	TVal<string> String;
};
	
class test_entity : public entity
{
	TEST_ENTITY_DEF()

public:
	test_entity();

	TVal<TNonNullPtr<entity>> Child{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
	TVal<TOptional<TNonNullPtr<entity>>> OptChild;
	TVal<TOptional<TNonNullPtr<entity>>> OptChild_2;

	TVal<TNonNullPtr<test_component>> TestComponent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
	TVal<TOptional<TNonNullPtr<test_component_2>>> OptTestComponent2;
	TVal<TOptional<TNonNullPtr<test_component_2>>> OptTestComponent2_2;
};

class derived_test_entity : public test_entity
{
	DERIVED_TEST_ENTITY_DEF()

public:
	derived_test_entity();

	TVal<TNonNullPtr<entity>> ChildInDerived{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
	TVal<TOptional<TNonNullPtr<entity>>> OptChildInDerived;
	TVal<TOptional<TNonNullPtr<entity>>> OptChildInDerived_2;

	TVal<TNonNullPtr<test_component>> TestComponentInDerived{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
	TVal<TOptional<TNonNullPtr<test_component_2>>> OptTestComponent2InDerived;
	TVal<TOptional<TNonNullPtr<test_component_2>>> OptTestComponent2InDerived_2;
};

class overridden_test_entity : public test_entity
{
	OVERRIDDEN_TEST_ENTITY_DEF()
public:
	overridden_test_entity();
};

class field_access_test_entity : public entity
{
	FIELD_ACCESS_TEST_ENTITY_DEF()
public:
	field_access_test_entity();

	TVal<TNonNullPtr<test_component>> PublicComponent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
	TVal<TNonNullPtr<test_component_2>> HiddenComponent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
	TVal<TNonNullPtr<property_component>> InternalComponent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
	TVal<TNonNullPtr<test_prefab_component>> ScopedComponent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
};

class transient_test_type : public UObject
{
	TRANSIENT_TEST_TYPE_BODY()
};

class transform_intrinsic_test_component : public component
{
	TRANSFORM_INTRINSIC_TEST_COMPONENT_BODY()
};

} // verse

#define ENTITY_TEST_EXPRESSION(What, Expression)                          \
	if (!(Expression))                                                    \
	{                                                                     \
		if (FEntityTestHelpers::ShouldDebugBreakAndReturnOnFailure())     \
		{                                                                 \
			UE_DEBUG_BREAK();                                             \
		}                                                                 \
		FAutomationTestFramework::Get().GetCurrentTest()->AddError(What); \
		return;                                                           \
	}

#define ENTITY_TEST_NOT_NULL(What, Expression) ENTITY_TEST_EXPRESSION(What TEXT(": " #Expression " != nullptr"), (Expression) != nullptr)
#define ENTITY_TEST_NULL(What, Expression) ENTITY_TEST_EXPRESSION(What TEXT(": " #Expression " == nullptr"), (Expression) == nullptr)
#define ENTITY_TEST_TRUE(What, Expression) ENTITY_TEST_EXPRESSION(What TEXT(": (" #Expression ")"), (Expression))
#define ENTITY_TEST_FALSE(What, Expression) ENTITY_TEST_EXPRESSION(What TEXT(": !(" #Expression ")"), !(Expression))
#define ENTITY_TEST_EQUAL(What, TestExpression, ExpectedExpression) ENTITY_TEST_EXPRESSION(What TEXT(": ((" #TestExpression ") == (" #ExpectedExpression "))"), (TestExpression) == (ExpectedExpression))
#define ENTITY_TEST_NEARLYEQUAL(What, TestExpression, ExpectedExpression) ENTITY_TEST_EXPRESSION(What TEXT(": ((" #TestExpression ") == (" #ExpectedExpression "))"), FMath::IsNearlyEqual(TestExpression, ExpectedExpression))
#define ENTITY_TEST_NOT_EQUAL(What, TestExpression, ExpectedExpression) ENTITY_TEST_EXPRESSION(What TEXT(": ((" #TestExpression ") != (" #ExpectedExpression "))"), (TestExpression) != (ExpectedExpression))
#define ENTITY_TEST_LARGER_THAN(What, TestExpression, ExpectedExpression) ENTITY_TEST_EXPRESSION(What TEXT(": ((" #TestExpression ") > (" #ExpectedExpression "))"), (TestExpression) > (ExpectedExpression))
#define ENTITY_TEST_SMALLER_THAN(What, TestExpression, ExpectedExpression) ENTITY_TEST_EXPRESSION(What TEXT(": ((" #TestExpression ") < (" #ExpectedExpression "))"), (TestExpression) < (ExpectedExpression))
#define ENTITY_TEST_LARGER_THAN_OR_EQUAL(What, TestExpression, ExpectedExpression) ENTITY_TEST_EXPRESSION(What TEXT(": ((" #TestExpression ") >= (" #ExpectedExpression "))"), (TestExpression) >= (ExpectedExpression))
#define ENTITY_TEST_SMALLER_THAN_OR_EQUAL(What, TestExpression, ExpectedExpression) ENTITY_TEST_EXPRESSION(What TEXT(": ((" #TestExpression ") <= (" #ExpectedExpression "))"), (TestExpression) <= (ExpectedExpression))

#define ENTITY_REQUIRES(Expression) if (Expression) {} else { return; }
