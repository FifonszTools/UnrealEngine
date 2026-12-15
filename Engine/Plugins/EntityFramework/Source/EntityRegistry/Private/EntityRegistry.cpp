// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityRegistry.h"

#include "Engine/World.h"
#include "Entity.h"
#include "EntityRegistryComponent.h"
#include "EntityRegistryLogging.h"
#include "GameFramework/Actor.h"
#include "SimulationEntity.h"
#include "UObject/Object.h"
#include "UObject/UObjectBaseUtility.h"

#include "EntityRegistry.gen.h"
#include "EntityRegistry.gen.ipp"

#include UE_INLINE_GENERATED_CPP_BY_NAME(EntityRegistry)

IMPLEMENT_MODULE(FDefaultModuleImpl, EntityRegistry)

namespace EntityRegistry
{
	// A null caller path is a native caller and is never filtered; a Verse caller path filters per Entity.EnforceAccessSpecifiers.
	static bool ShouldFilterAccess(const UE::Core::FWeakVersePath* CallerPath)
	{
		return CallerPath && verse::CVarEnforceAccessSpecifiers.GetValueOnAnyThread();
	}

	// Collects the components of ComponentTypeClass that CallerPath may read through the entity's access-filtered component list.
	static void AppendAccessibleComponentsOfType(TNonNullPtr<verse::entity> Entity, UClass* ComponentTypeClass, const UE::Core::FWeakVersePath& CallerPath, TArray<TNonNullPtr<verse::component>>& OutResults)
	{
		TArray<TNonNullPtr<verse::component>> Components;
		Entity->GetComponents(Components, EEntityIterationFlags::IncludePending, CallerPath);
		for (const TNonNullPtr<verse::component>& Component : Components)
		{
			if (Component->IsA(ComponentTypeClass))
			{
				OutResults.Emplace(Component);
			}
		}
	}

	static bool HasAccessibleComponentOfType(TNonNullPtr<verse::entity> Entity, UClass* ComponentTypeClass, const UE::Core::FWeakVersePath& CallerPath)
	{
		TArray<TNonNullPtr<verse::component>> Components;
		AppendAccessibleComponentsOfType(Entity, ComponentTypeClass, CallerPath, Components);
		return Components.Num() > 0;
	}

	// First component of ComponentTypeClass on the entity that CallerPath may read, or null when every match is hidden.
	static verse::component* FindFirstAccessibleComponentOfType(TNonNullPtr<verse::entity> Entity, UClass* ComponentTypeClass, const UE::Core::FWeakVersePath& CallerPath)
	{
		TArray<TNonNullPtr<verse::component>> Components;
		Entity->GetComponents(Components, EEntityIterationFlags::IncludePending, CallerPath);
		for (const TNonNullPtr<verse::component>& Component : Components)
		{
			if (Component->IsA(ComponentTypeClass))
			{
				return Component;
			}
		}
		return nullptr;
	}

	static void TraverseDescendants(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<verse::entity>)> PerEntityFunctor, TFunctionRef<void(TNonNullPtr<IEntityRegistryQueryHelper>)> PerEntityRegistryFunctor, const UE::Core::FWeakVersePath* CallerPath)
	{
		if (CallerPath)
		{
			TraverseDescendantEntityHierarchy(InEntity, PerEntityFunctor, PerEntityRegistryFunctor, *CallerPath);
		}
		else
		{
			TraverseDescendantEntityHierarchy(InEntity, PerEntityFunctor, PerEntityRegistryFunctor);
		}
	}

	static TArray<TNonNullPtr<verse::entity>> FindDescendantEntitiesImpl(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::entity> EntityType, const UE::Core::FWeakVersePath* CallerPath)
	{
		TArray<TNonNullPtr<verse::entity>> Results;

		// Users seems to have found a way to pass in a null for the entity type, let's shield the code
		if (EntityType.IsNullUnsafeDoNotUse())
		{
			ENTITYREGISTRY_SERVER_ONLY_LOGF(Error, "Invalid EntityType(null) passed in to %s from entity:(%ls)", __FUNCTION__, *InEntity->GetName());
			return Results;
		}

		UClass* EntityTypeClass = EntityType.AsUEClassChecked();

		const bool bFilterAccess = ShouldFilterAccess(CallerPath);
		auto PerEntityRegistryFunctor = [&Results, &EntityTypeClass, &InEntity, CallerPath, bFilterAccess](TNonNullPtr<IEntityRegistryQueryHelper> EntityRegistryQueryHelper) {
			for (const TNonNullPtr<verse::entity>& Entity : EntityRegistryQueryHelper->FindEntities(EntityTypeClass))
			{
				if (!bFilterAccess || FForEachEntityHelper::IsDescendantAccessible(InEntity, Entity, *CallerPath))
				{
					Results.Emplace(Entity);
				}
			}
			};

		auto PerEntityFunctor = [&Results, &EntityTypeClass](TNonNullPtr<verse::entity> Entity) {
			if (Entity->IsA(EntityTypeClass))
			{
				Results.Emplace(Entity);
			}
			};

		TraverseDescendants(InEntity, PerEntityFunctor, PerEntityRegistryFunctor, CallerPath);

		return Results;
	}

	static TArray<TNonNullPtr<verse::entity>> FindDescendantEntitiesWithComponentImpl(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType, const UE::Core::FWeakVersePath* CallerPath)
	{
		TArray<TNonNullPtr<verse::entity>> Results;

		// Users seems to have found a way to pass in a null for the component type, let's shield the code
		if (ComponentType.IsNullUnsafeDoNotUse())
		{
			ENTITYREGISTRY_SERVER_ONLY_LOGF(Error, "Invalid ComponentType(null) passed in to %s from entity:(%ls)", __FUNCTION__, *InEntity->GetName());
			return Results;
		}

		UClass* ComponentTypeClass = ComponentType.AsUEClassChecked();

		const bool bFilterAccess = ShouldFilterAccess(CallerPath);
		auto PerEntityRegistryFunctor = [&Results, &ComponentTypeClass, &InEntity, CallerPath, bFilterAccess](TNonNullPtr<IEntityRegistryQueryHelper> EntityRegistryQueryHelper) {
			for (const TNonNullPtr<verse::entity>& Entity : EntityRegistryQueryHelper->FindEntitiesWithComponent(ComponentTypeClass))
			{
				if (!bFilterAccess || (FForEachEntityHelper::IsDescendantAccessible(InEntity, Entity, *CallerPath) && HasAccessibleComponentOfType(Entity, ComponentTypeClass, *CallerPath)))
				{
					Results.Emplace(Entity);
				}
			}
			};

		auto PerEntityFunctor = [&Results, &ComponentTypeClass, CallerPath, bFilterAccess](TNonNullPtr<verse::entity> Entity) {
			if (bFilterAccess ? HasAccessibleComponentOfType(Entity, ComponentTypeClass, *CallerPath) : Entity->HasComponentOfType(ComponentTypeClass))
			{
				Results.Emplace(Entity);
			}
			};

		TraverseDescendants(InEntity, PerEntityFunctor, PerEntityRegistryFunctor, CallerPath);

		return Results;
	}

	static TArray<TNonNullPtr<verse::component>> FindDescendantComponentsImpl(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType, const UE::Core::FWeakVersePath* CallerPath)
	{
		TArray<TNonNullPtr<verse::component>> Results;

		// Users seems to have found a way to pass in a null for the component type, let's shield the code
		if (ComponentType.IsNullUnsafeDoNotUse())
		{
			ENTITYREGISTRY_SERVER_ONLY_LOGF(Error, "Invalid ComponentType(null) passed in to %s from entity:(%ls)", __FUNCTION__, *InEntity->GetName());
			return Results;
		}

		UClass* ComponentTypeClass = ComponentType.AsUEClassChecked();

		const bool bFilterAccess = ShouldFilterAccess(CallerPath);
		// A base component query caches every component of each entity, while a subtype query caches one per entity.
		const bool bSingleMatchPerEntity = ComponentTypeClass != verse::component::StaticClass();
		auto PerEntityRegistryFunctor = [&Results, &ComponentTypeClass, &InEntity, CallerPath, bFilterAccess, bSingleMatchPerEntity](TNonNullPtr<IEntityRegistryQueryHelper> EntityRegistryQueryHelper) {
			for (const TNonNullPtr<verse::component>& Component : EntityRegistryQueryHelper->FindComponents(ComponentTypeClass))
			{
				if (!bFilterAccess)
				{
					Results.Emplace(Component);
					continue;
				}

				verse::entity* Entity = Component->GetEntity();
				if (!Entity || !FForEachEntityHelper::IsDescendantAccessible(InEntity, Entity, *CallerPath))
				{
					continue;
				}

				if (Component->IsDirectlyAccessible(*CallerPath))
				{
					Results.Emplace(Component);
				}
				else if (bSingleMatchPerEntity)
				{
					// The cached match is hidden, so look for a visible sibling of the queried type before dropping the entity.
					if (verse::component* Visible = FindFirstAccessibleComponentOfType(Entity, ComponentTypeClass, *CallerPath))
					{
						Results.Emplace(Visible);
					}
				}
			}
			};

		auto PerEntityFunctor = [&Results, &ComponentTypeClass, CallerPath, bFilterAccess](TNonNullPtr<verse::entity> Entity) {
			// A subtype query yields one component per entity on every path, so the filtered form takes the first visible match like the cache does.
			if (bFilterAccess && ComponentTypeClass == verse::component::StaticClass())
			{
				AppendAccessibleComponentsOfType(Entity, ComponentTypeClass, *CallerPath, Results);
			}
			else if (bFilterAccess)
			{
				if (verse::component* Component = FindFirstAccessibleComponentOfType(Entity, ComponentTypeClass, *CallerPath))
				{
					Results.Emplace(Component);
				}
			}
			else if (ComponentTypeClass == verse::component::StaticClass())
			{
				Entity->GetComponents(Results);
			}
			else if (verse::component* Component = Entity->GetComponentByType(ComponentTypeClass))
			{
				Results.Emplace(Component);
			}
			};

		TraverseDescendants(InEntity, PerEntityFunctor, PerEntityRegistryFunctor, CallerPath);

		return Results;
	}

	TArray<TNonNullPtr<verse::entity>> FindDescendantEntities(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::entity> EntityType)
	{
		return FindDescendantEntitiesImpl(InEntity, EntityType, nullptr);
	}

	TArray<TNonNullPtr<verse::entity>> FindDescendantEntities(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::entity> EntityType, const UE::Core::FWeakVersePath& CallerPath)
	{
		return FindDescendantEntitiesImpl(InEntity, EntityType, &CallerPath);
	}

	TArray<TNonNullPtr<verse::entity>> FindDescendantEntitiesWithComponent(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
	{
		return FindDescendantEntitiesWithComponentImpl(InEntity, ComponentType, nullptr);
	}

	TArray<TNonNullPtr<verse::entity>> FindDescendantEntitiesWithComponent(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType, const UE::Core::FWeakVersePath& CallerPath)
	{
		return FindDescendantEntitiesWithComponentImpl(InEntity, ComponentType, &CallerPath);
	}

	TArray<TNonNullPtr<verse::component>> FindDescendantComponents(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
	{
		return FindDescendantComponentsImpl(InEntity, ComponentType, nullptr);
	}

	TArray<TNonNullPtr<verse::component>> FindDescendantComponents(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType, const UE::Core::FWeakVersePath& CallerPath)
	{
		return FindDescendantComponentsImpl(InEntity, ComponentType, &CallerPath);
	}

	TArray<TNonNullPtr<verse::entity>> FindAncestorEntities(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::entity> EntityType)
	{
		TArray<TNonNullPtr<verse::entity>> Results;

		// Users seems to have found a way to pass in a null for the entity type, let's shield the code
		if (EntityType.IsNullUnsafeDoNotUse())
		{
			ENTITYREGISTRY_SERVER_ONLY_LOGF(Error, "Invalid EntityType(null) passed in to %s from entity:(%ls)", __FUNCTION__, *InEntity->GetName());
			return Results;
		}

		UClass* EntityTypeClass = EntityType.AsUEClassChecked();

		auto PerEntityFunctor = [&Results, &EntityTypeClass](TNonNullPtr<verse::entity> Entity) {
			if (Entity->IsA(EntityTypeClass))
			{
				Results.Emplace(Entity);
			}
			};

		TraverseAncestorEntityHierarchy(InEntity, PerEntityFunctor);

		return Results;
	}

	static TArray<TNonNullPtr<verse::entity>> FindAncestorEntitiesWithComponentImpl(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType, const UE::Core::FWeakVersePath* CallerPath)
	{
		TArray<TNonNullPtr<verse::entity>> Results;

		// Users seems to have found a way to pass in a null for the component type, let's shield the code
		if (ComponentType.IsNullUnsafeDoNotUse())
		{
			ENTITYREGISTRY_SERVER_ONLY_LOGF(Error, "Invalid ComponentType(null) passed in to %s from entity:(%ls)", __FUNCTION__, *InEntity->GetName());
			return Results;
		}

		UClass* ComponentTypeClass = ComponentType.AsUEClassChecked();

		// GetParent is intentionally unfiltered, so an ancestor is always observable and only its component fields are checked.
		const bool bFilterAccess = ShouldFilterAccess(CallerPath);
		auto PerEntityFunctor = [&Results, &ComponentTypeClass, CallerPath, bFilterAccess](TNonNullPtr<verse::entity> Entity) {
			if (bFilterAccess ? HasAccessibleComponentOfType(Entity, ComponentTypeClass, *CallerPath) : Entity->HasComponentOfType(ComponentTypeClass))
			{
				Results.Emplace(Entity);
			}
			};

		TraverseAncestorEntityHierarchy(InEntity, PerEntityFunctor);

		return Results;
	}

	TArray<TNonNullPtr<verse::entity>> FindAncestorEntitiesWithComponent(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
	{
		return FindAncestorEntitiesWithComponentImpl(InEntity, ComponentType, nullptr);
	}

	TArray<TNonNullPtr<verse::entity>> FindAncestorEntitiesWithComponent(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType, const UE::Core::FWeakVersePath& CallerPath)
	{
		return FindAncestorEntitiesWithComponentImpl(InEntity, ComponentType, &CallerPath);
	}

	static TArray<TNonNullPtr<verse::component>> FindAncestorComponentsImpl(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType, const UE::Core::FWeakVersePath* CallerPath)
	{
		TArray<TNonNullPtr<verse::component>> Results;

		// Users seems to have found a way to pass in a null for the component type, let's shield the code
		if (ComponentType.IsNullUnsafeDoNotUse())
		{
			ENTITYREGISTRY_SERVER_ONLY_LOGF(Error, "Invalid ComponentType(null) passed in to %s from entity:(%ls)", __FUNCTION__, *InEntity->GetName());
			return Results;
		}

		UClass* ComponentTypeClass = ComponentType.AsUEClassChecked();

		// GetParent is intentionally unfiltered, so an ancestor is always observable and only its component fields are checked.
		const bool bFilterAccess = ShouldFilterAccess(CallerPath);
		auto PerEntityFunctor = [&Results, &ComponentTypeClass, CallerPath, bFilterAccess](TNonNullPtr<verse::entity> Entity) {
			// A subtype query yields one component per entity on every path, so the filtered form takes the first visible match like the cache does.
			if (bFilterAccess && ComponentTypeClass == verse::component::StaticClass())
			{
				AppendAccessibleComponentsOfType(Entity, ComponentTypeClass, *CallerPath, Results);
			}
			else if (bFilterAccess)
			{
				if (verse::component* Component = FindFirstAccessibleComponentOfType(Entity, ComponentTypeClass, *CallerPath))
				{
					Results.Emplace(Component);
				}
			}
			else if (ComponentTypeClass == verse::component::StaticClass())
			{
				Entity->GetComponents(Results);
			}
			else if (verse::component* Component = Entity->GetComponentByType(ComponentTypeClass))
			{
				Results.Emplace(Component);
			}
			};

		TraverseAncestorEntityHierarchy(InEntity, PerEntityFunctor);

		return Results;
	}

	TArray<TNonNullPtr<verse::component>> FindAncestorComponents(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
	{
		return FindAncestorComponentsImpl(InEntity, ComponentType, nullptr);
	}

	TArray<TNonNullPtr<verse::component>> FindAncestorComponents(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType, const UE::Core::FWeakVersePath& CallerPath)
	{
		return FindAncestorComponentsImpl(InEntity, ComponentType, &CallerPath);
	}

	// Shared traversal body; TryVisitRegistry is forwarded by the friend overloads because the registry hook is private.
	static void TraverseDescendantsImpl(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<verse::entity>)> PerEntityFunctor, TFunctionRef<FForEachEntityHelper::EControlFlow(TNonNullPtr<verse::entity>)> TryVisitRegistry, const UE::Core::FWeakVersePath* CallerPath)
	{
		// Verse code can legitimately hold an entity reference across the entity's destruction (e.g. across
		// a task suspension point). A query rooted at a garbage entity must yield no results; iterating its
		// serialized data would trip the garbage-object cast checks in FEntitySerializedDataAccess.
		if (!IsValid(InEntity.Get()))
		{
			ENTITYREGISTRY_LOGF(Verbose, "Skipping descendant traversal of garbage entity (%ls)", *GetFullNameSafe(InEntity.Get()));
			return;
		}

		PerEntityFunctor(InEntity);
		if (TryVisitRegistry(InEntity) != FForEachEntityHelper::EControlFlow::StepInto)
		{
			return;
		}

		auto Visitor = [&PerEntityFunctor, &TryVisitRegistry](TNonNullPtr<verse::entity> ChildEntity) {
			PerEntityFunctor(ChildEntity);
			return TryVisitRegistry(ChildEntity);
			};

		if (CallerPath)
		{
			FForEachEntityHelper::VisitDescendants(InEntity, Visitor, *CallerPath);
		}
		else
		{
			FForEachEntityHelper::VisitDescendants(InEntity, Visitor);
		}
	}

	void TraverseDescendantEntityHierarchy(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<verse::entity>)> PerEntityFunctor, TFunctionRef<void(TNonNullPtr<IEntityRegistryQueryHelper>)> PerEntityRegistryFunctor)
	{
		TraverseDescendantsImpl(InEntity, PerEntityFunctor, [&PerEntityRegistryFunctor](TNonNullPtr<verse::entity> Entity) {
			return UEntityRegistry::TryVisitDescendantEntityRegistryComponents(Entity, PerEntityRegistryFunctor);
			}, nullptr);
	}

	void TraverseDescendantEntityHierarchy(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<verse::entity>)> PerEntityFunctor, TFunctionRef<void(TNonNullPtr<IEntityRegistryQueryHelper>)> PerEntityRegistryFunctor, const UE::Core::FWeakVersePath& CallerPath)
	{
		TraverseDescendantsImpl(InEntity, PerEntityFunctor, [&PerEntityRegistryFunctor](TNonNullPtr<verse::entity> Entity) {
			return UEntityRegistry::TryVisitDescendantEntityRegistryComponents(Entity, PerEntityRegistryFunctor);
			}, &CallerPath);
	}

	void TraverseAncestorEntityHierarchy(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<verse::entity>)> PerEntityFunctor)
	{
		// See TraverseDescendantEntityHierarchy: queries rooted at a garbage entity must yield no results.
		if (!IsValid(InEntity.Get()))
		{
			ENTITYREGISTRY_LOGF(Verbose, "Skipping ancestor traversal of garbage entity (%ls)", *GetFullNameSafe(InEntity.Get()));
			return;
		}

		if (InEntity->GetParent().IsSet())
		{
			FForEachEntityHelper::ForEachAncestorEntity(InEntity, [&PerEntityFunctor](TNonNullPtr<verse::entity> AncestorEntity) {
				PerEntityFunctor(AncestorEntity);
				return AncestorEntity->GetParent().IsSet();
				});
		}
	}

static bool IsEntityRegisterable(const TNonNullPtr<verse::entity> InEntity)
{
	if (!InEntity->IsInValidState())
	{
		return false;
	}

	verse::entity* Owner = InEntity->GetParentNative();
	if (!IsValid(Owner) || !Owner->IsInValidState())
	{
		return false;
	}

	return true;
}

} // namespace EntityRegistry

bool UEntityRegistry::ShouldCreateSubsystem(UObject* Outer) const
{
	if (!Super::ShouldCreateSubsystem(Outer))
	{
		return false;
	}

	const UWorld* World = Outer->GetWorld();
	if (World == nullptr)
	{
		return false;
	}

	// Never create for a client only instance
	const ENetMode Mode = World->GetNetMode();
	return Mode < NM_Client;
}

TArray<TNonNullPtr<verse::entity>> UEntityRegistry::FindDescendantEntities(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::entity> EntityType) const
{
	return EntityRegistry::FindDescendantEntities(InEntity, EntityType);
}

TArray<TNonNullPtr<verse::entity>> UEntityRegistry::FindDescendantEntitiesWithComponent(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType) const
{
	return EntityRegistry::FindDescendantEntitiesWithComponent(InEntity, ComponentType);
}

TArray<TNonNullPtr<verse::component>> UEntityRegistry::FindDescendantComponents(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType) const
{
	return EntityRegistry::FindDescendantComponents(InEntity, ComponentType);
}

TArray<TNonNullPtr<verse::entity>> UEntityRegistry::FindAncestorEntities(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::entity> EntityType) const
{
	return EntityRegistry::FindAncestorEntities(InEntity, EntityType);
}

TArray<TNonNullPtr<verse::entity>> UEntityRegistry::FindAncestorEntitiesWithComponent(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType) const
{
	return EntityRegistry::FindAncestorEntitiesWithComponent(InEntity, ComponentType);
}

TArray<TNonNullPtr<verse::component>> UEntityRegistry::FindAncestorComponents(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType) const
{
	return EntityRegistry::FindAncestorComponents(InEntity, ComponentType);
}

void UEntityRegistry::TraverseDescendantEntityHierarchy(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<verse::entity>)> PerEntityFunctor, TFunctionRef<void(TNonNullPtr<IEntityRegistryQueryHelper>)> PerEntityRegistryFunctor) const
{
	EntityRegistry::TraverseDescendantEntityHierarchy(InEntity, PerEntityFunctor, PerEntityRegistryFunctor);
}

void UEntityRegistry::TraverseDescendantEntityHierarchy(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<verse::entity>)> PerEntityFunctor, TFunctionRef<void(TNonNullPtr<IEntityRegistryQueryHelper>)> PerEntityRegistryFunctor, const UE::Core::FWeakVersePath& CallerPath) const
{
	EntityRegistry::TraverseDescendantEntityHierarchy(InEntity, PerEntityFunctor, PerEntityRegistryFunctor, CallerPath);
}

void UEntityRegistry::TraverseAncestorEntityHierarchy(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<verse::entity>)> PerEntityFunctor) const
{
	EntityRegistry::TraverseAncestorEntityHierarchy(InEntity, PerEntityFunctor);
}

namespace EntityRegistry_SendUtils
{
	// The entity_registry_component whose OnReceive cache governs a send from InEntity.
	const verse::entity_registry_component* FindGoverningRegistryComponent(TNonNullPtr<verse::entity> InEntity, const verse::entity_registry_component* InEntityRegistryComponent)
	{
		// In cases where we are sending from a simulation_entity, we want to use the registry on the sim entity itself.
		// Otherwise, we will get the registry that the sim entity is a part of, which might not include what is under the
		// provided simulation entity.
		if (!InEntityRegistryComponent || InEntity->IsA<verse::simulation_entity>())
		{
			return InEntity->GetComponentByType<verse::entity_registry_component>();
		}
		return InEntityRegistryComponent;
	}

	// The checks a send traversal uses to skip entities and components that cannot receive the event. They run once per
	// visited entity and component, so the weak pointer is resolved once per check: OnReceive calls made during the send
	// can destroy the registry component.
	struct FOnReceiveChecks
	{
		FOnReceiveChecks(TNonNullPtr<verse::entity> InEntity, const verse::entity_registry_component* InEntityRegistryComponent)
			: WeakEntityRegistryComponent(FindGoverningRegistryComponent(InEntity, InEntityRegistryComponent))
		{
		}

		bool CheckEntity(TNonNullPtr<verse::entity> Entity) const
		{
			// Simulation entities never register in their own registry, so it has no OnReceive count for them.
			const verse::entity_registry_component* EntityRegistryComponent = WeakEntityRegistryComponent.Get();
			return !EntityRegistryComponent || Entity->IsA<verse::simulation_entity>() || EntityRegistryComponent->DoesEntityHaveOnReceiveComponent(Entity);
		}

		bool CheckComponent(TNonNullPtr<verse::component> Component) const
		{
			// Decided by the component's class, so this also holds for components the registry does not track, such as
			// those on the simulation entity itself.
			const verse::entity_registry_component* EntityRegistryComponent = WeakEntityRegistryComponent.Get();
			return !EntityRegistryComponent || EntityRegistryComponent->DoesComponentOverrideOnReceive(Component);
		}

		TWeakObjectPtr<const verse::entity_registry_component> WeakEntityRegistryComponent;
	};
}

bool UEntityRegistry::SendUp(TNonNullPtr<verse::entity> Entity, TInterfaceInstance<verse::scene_event> SceneEvent, const bool bOriginIsExternalSim) const
{
	const EntityRegistry_SendUtils::FOnReceiveChecks Checks(Entity, verse::entity_registry_component::FindForEntity(Entity));
	return UEntityRegistryBase::SendUp_Impl(Entity, SceneEvent,
		[&Checks](TNonNullPtr<verse::entity> CheckedEntity) { return Checks.CheckEntity(CheckedEntity); },
		[&Checks](TNonNullPtr<verse::component> CheckedComponent) { return Checks.CheckComponent(CheckedComponent); },
		bOriginIsExternalSim);
}

bool UEntityRegistry::SendDown(TNonNullPtr<verse::entity> Entity, TInterfaceInstance<verse::scene_event> SceneEvent, const bool bOriginIsExternalSim) const
{
	const EntityRegistry_SendUtils::FOnReceiveChecks Checks(Entity, verse::entity_registry_component::FindForEntity(Entity));
	return UEntityRegistryBase::SendDown_Impl(Entity, SceneEvent,
		[&Checks](TNonNullPtr<verse::entity> CheckedEntity) { return Checks.CheckEntity(CheckedEntity); },
		[&Checks](TNonNullPtr<verse::component> CheckedComponent) { return Checks.CheckComponent(CheckedComponent); },
		bOriginIsExternalSim);
}

void UEntityRegistry::ForEachDescendantEntityRegistryComponent(TNonNullPtr<verse::entity_registry_component> StartEntityRegistryComponent, TFunctionRef<void(TNonNullPtr<IEntityRegistryQueryHelper>)> PerEntityRegistryFunctor)
{
	PerEntityRegistryFunctor(StartEntityRegistryComponent);

	const TArray<TNonNullPtr<verse::component>> DescendantEntityRegistries = StartEntityRegistryComponent->FindComponents(verse::entity_registry_component::StaticClass());

	for (verse::component* C : DescendantEntityRegistries)
	{
		TNonNullPtr<verse::entity_registry_component> DescendantEntityRegistry = CastChecked<verse::entity_registry_component>(C);
		ForEachDescendantEntityRegistryComponent(DescendantEntityRegistry, PerEntityRegistryFunctor);
	}
}

FForEachEntityHelper::EControlFlow UEntityRegistry::TryVisitDescendantEntityRegistryComponents(TNonNullPtr<verse::entity> InEntity, TFunctionRef<void(TNonNullPtr<IEntityRegistryQueryHelper>)> PerEntityRegistryFunctor)
{
	if (verse::entity_registry_component* StartEntityRegistryComponent = InEntity->GetComponentByType<verse::entity_registry_component>())
	{
		ForEachDescendantEntityRegistryComponent(StartEntityRegistryComponent, PerEntityRegistryFunctor);
		return FForEachEntityHelper::EControlFlow::StepOver;
	}

	return FForEachEntityHelper::EControlFlow::StepInto;
}

void UEntityRegistry::RegisterInternal(TNonNullPtr<verse::entity> Entity)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UEntityRegistry::RegisterEntity);
#if WITH_SERVER_CODE
	// TODO: Generalize even more so that we can have an entity registry for other entity types than simulation_entity
	// Perhaps define entity types in some ini file or explicitly add this component to root entities in the editor or something. 
	if (Entity->IsA<verse::simulation_entity>())
	{
		verse::entity_registry_component::CreateForEntity(Entity);
	}
#endif

	if (!EntityRegistry::IsEntityRegisterable(Entity))
	{
		ENTITYREGISTRY_SERVER_ONLY_LOGF(Log, "Entity %ls is not valid for registration since it either is in an invalid state or has no parent entity.", *Entity->GetName());
		return;
	}

	if (verse::entity_registry_component* EntityRegistryComponent = verse::entity_registry_component::FindForEntity(Entity))
	{
		EntityRegistryComponent->RegisterEntity(Entity);
	}
	else
	{
		ENTITYREGISTRY_SERVER_ONLY_LOGF(Warning, "Found no entity_registry_component when trying to register entity %ls.", *Entity->GetName());
	}
}

void UEntityRegistry::UnregisterInternal(TNonNullPtr<verse::entity> Entity)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UEntityRegistry::UnregisterEntity);
	if (!EntityRegistry::IsEntityRegisterable(Entity))
	{
		ENTITYREGISTRY_SERVER_ONLY_LOGF(Log, "Entity %ls is not valid for unregistration since it either is in an invalid state or has no parent entity.", *Entity->GetName());
		return;
	}

	if (verse::entity_registry_component* EntityRegistryComponent = verse::entity_registry_component::FindForEntity(Entity))
	{
		EntityRegistryComponent->UnregisterEntity(Entity);
	}
	else
	{
		ENTITYREGISTRY_SERVER_ONLY_LOGF(Warning, "Found no entity_registry_component when trying to unregister entity %ls.", *Entity->GetName());
	}
}

void UEntityRegistry::RegisterInternal(TNonNullPtr<verse::component> Component, TNonNullPtr<verse::entity> Entity)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UEntityRegistry::RegisterComponent);
	if (!EntityRegistry::IsEntityRegisterable(Entity))
	{
		ENTITYREGISTRY_SERVER_ONLY_LOGF(Log, "Entity %ls is not valid for registration since it either is in an invalid state or has no parent entity.", *Entity->GetName());
		return;
	}

	if (verse::entity_registry_component* EntityRegistryComponent = verse::entity_registry_component::FindForEntity(Entity))
	{
		EntityRegistryComponent->RegisterComponentForEntity(Component, Entity);
	}
	else
	{
		ENTITYREGISTRY_SERVER_ONLY_LOGF(Warning, "Found no entity_registry_component when trying to register component %ls for entity %ls.", *Component->GetName(), *Entity->GetName());
	}
}

void UEntityRegistry::UnregisterInternal(TNonNullPtr<verse::component> Component, TNonNullPtr<verse::entity> Entity)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UEntityRegistry::UnregisterComponent);
	if (!EntityRegistry::IsEntityRegisterable(Entity))
	{
		ENTITYREGISTRY_SERVER_ONLY_LOGF(Log, "Entity %ls is not valid for unregistration since it either is in an invalid state or has no parent entity.", *Entity->GetName());
		return;
	}

	if (verse::entity_registry_component* EntityRegistryComponent = verse::entity_registry_component::FindForEntity(Entity))
	{
		EntityRegistryComponent->UnregisterComponentForEntity(Component, Entity);
	}
	else
	{
		ENTITYREGISTRY_SERVER_ONLY_LOGF(Warning, "Found no entity_registry_component when trying to unregister component %ls for entity %ls.", *Component->GetName(), *Entity->GetName());
	}
}

namespace verse 
{

	namespace SceneGraph
	{

		TArray<TNonNullPtr<verse::entity>> operator_U_2eFindDescendantEntities_U(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::entity> EntityType)
		{
			return EntityRegistry::FindDescendantEntities(InEntity, EntityType, UE::AccessSpecifier::GetCallerVersePath());
		}

		TArray<TNonNullPtr<verse::entity>> operator_U_2eFindDescendantEntitiesWithComponent_U(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
		{
			return EntityRegistry::FindDescendantEntitiesWithComponent(InEntity, ComponentType, UE::AccessSpecifier::GetCallerVersePath());
		}

		TArray<TNonNullPtr<verse::component>> operator_U_2eFindDescendantComponents_U(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
		{
			return EntityRegistry::FindDescendantComponents(InEntity, ComponentType, UE::AccessSpecifier::GetCallerVersePath());
		}

		TArray<TNonNullPtr<verse::entity>> operator_U_2eFindAncestorEntities_U(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::entity> EntityType)
		{
			return EntityRegistry::FindAncestorEntities(InEntity, EntityType);
		}

		TArray<TNonNullPtr<verse::entity>> operator_U_2eFindAncestorEntitiesWithComponent_U(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
		{
			return EntityRegistry::FindAncestorEntitiesWithComponent(InEntity, ComponentType, UE::AccessSpecifier::GetCallerVersePath());
		}

		TArray<TNonNullPtr<verse::entity>> operator_U_2eFindAncestorEntitiesWithComponentPredicts_U(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
		{
			return EntityRegistry::FindAncestorEntitiesWithComponent(InEntity, ComponentType, UE::AccessSpecifier::GetCallerVersePath());
		}

		TArray<TNonNullPtr<verse::component>> operator_U_2eFindAncestorComponents_U(TNonNullPtr<verse::entity> InEntity, verse::castable_subtype<verse::component> ComponentType)
		{
			return EntityRegistry::FindAncestorComponents(InEntity, ComponentType, UE::AccessSpecifier::GetCallerVersePath());
		}

	} // namespace SceneGraph

} // namespace verse


