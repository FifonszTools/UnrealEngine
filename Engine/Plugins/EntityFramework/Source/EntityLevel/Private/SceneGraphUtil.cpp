// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SceneGraphUtil.h"

#include <SimulationEntity.h>

#include "Algo/AllOf.h"
#include "Containers/Set.h"
#include "Entity.h"
#include "EntityNameHelpers.h"
#include "EntityProxyActor.h"
#include "EntityPrefab.h"
#include "EntityTypes.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "LevelEntity.h"
#include "MeshEntityComponent.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "PhysicsEngine/BodySetup.h"
#include "TransformEntityComponent.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementSelectionColumns.h"
#include "UObject/OverriddenPropertySet.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetIdentifier.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "ActorFactories/ActorFactory.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetSelection.h" // FActorFactoryAssetProxy
#include "Containers/Array.h"
#include "Containers/Deque.h"
#include "Containers/Set.h"
#include "Editor.h" // GEditor
#include "HAL/IConsoleManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "ScopedTransaction.h"
#include "Subsystems/UnrealEditorSubsystem.h"
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
#include "UObject/InstanceDataObjectUtils.h"
#endif

DEFINE_LOG_CATEGORY(LogSceneGraph);
#define LOCTEXT_NAMESPACE "SceneGraphUtil"

#if WITH_EDITOR
static TAutoConsoleVariable<bool> CVarEnableEntityRedirectors(
	TEXT("SceneGraph.EnableEntityRedirectors"),
	true,
	TEXT("Enables redirectors being created when renaming an entity."));
#endif // WITH_EDITOR

namespace UE::SceneGraphUtilLocals
{
	// How far to travel up a hierarchy before deciding that we made a loop somehow
	constexpr int32 HIERARCHY_TRAVERSAL_SANITY_CHECK_LIMIT = 1000;

	// NOTE: We are deliberately avoiding exposing such iteration functions publicly until absolutely necessary, because we
	// hope to be able to push users towards more constrained functions that we might be able to implement using ECS-like
	// queries and processors.
	/**
	 * Travel up the entity hierarchy and call the given function on each encountered entity, continuing
	 * if the function returns true and stopping if it returns false. Includes the start entity in its iteration.
	 *
	 * @param StartEntity Should be YourEntity->GetParentEntity() if you don't want to include YourEntity in the iteration,
	 *   and YourEntity directly if you do. Can be null.
	 * @param FunctionToCall Function to call on each visited entity
	 */
	void ForEachAncestorEntity(verse::entity* StartEntity, 
		TFunctionRef<bool /*bShouldContinue*/ (TNotNull<verse::entity*> Entity)> FunctionToCall)
	{
		verse::entity* CurrentEntity = StartEntity;
		int32 IterationCount = 0;

		while (CurrentEntity != nullptr)
		{
			if (!FunctionToCall(CurrentEntity))
			{
				return;
			}

			// Advance to next entity up the hierarchy
			CurrentEntity = CurrentEntity->GetParentNative();

			if (++IterationCount > HIERARCHY_TRAVERSAL_SANITY_CHECK_LIMIT)
			{
				ensureMsgf(false, TEXT("Exceeded depth limit when traveling up entity hierarchy. Could there be a loop?"));
				return;
			}
		}
	}
	void ForEachAncestorEntity(const verse::entity* StartEntity,
		TFunctionRef<bool /*bShouldContinue*/(TNotNull<const verse::entity*> Entity)> FunctionToCall)
	{
		// The other overload doesn't make modifications of its own, and because we are enforcing FunctionToCall
		// to be const, the other overload is safe to call.
		auto CastCallback = [&FunctionToCall](TNotNull<const verse::entity*> Entity) { return FunctionToCall(Entity); };
		ForEachAncestorEntity(const_cast<verse::entity*>(StartEntity), CastCallback);
	}
	
	static TAutoConsoleVariable<int> CVarEntityExport(
	TEXT("SceneGraph.EntityExport"),
	1,
	TEXT("Restrict cut/copy/duplicate of entities\n"
	  "0 = no entities can be copied\n"
	  "1 = entities that support overridable serialization can be copied (requires OverridableSerializationLogic.Capabilities.T3D true)\n"
	  "2 = all entities can be copied"));
	
	/** Test if the given Entity Archetype is a Prefab. */
	static bool IsEntityArchetypePrefab(TNotNull<const UObject*> EntityArchetype)
	{
		// If our archetype is not the default entity, we are probably a prefab.
		return EntityArchetype != verse::entity::StaticClass()->GetDefaultObject();
	}

	/** Finds the last entity (prefab) archetype that isn't the default entity. */
	const UObject* FindLastPrefabArchetype(TNotNull<const verse::entity*> Entity)
	{
		const UObject* Current = Entity;
		while (const UObject* Next = Current->GetArchetype())
		{
			if (!IsEntityArchetypePrefab(Next))
			{
				return Current;
			}
			Current = Next;
		}
		return nullptr;
	}

	/** Finds an archetype in Object's archetype chain that has ParentArchetype as an outer. */
	const UObject* FindSubArchetype(TNotNull<const verse::entity*> Entity, TNotNull<const UObject*> ParentArchetype)
	{
		const UObject* Current = Entity;
		do
		{
			if (Current->GetOuter() == ParentArchetype)
			{
				return Current;
			}
			Current = Current->GetArchetype();
		}
		while (Current && IsEntityArchetypePrefab(Current));
		return nullptr;
	}

	template<typename VisitorType>
	static EIteration ForEachEntityInPrefabInstanceImpl(TNotNull<verse::entity*> Entity, TNotNull<const UObject*> Archetype, const VisitorType& Visitor)
	{
		EIteration Result = Visitor(Entity);
		if (Result != EIteration::Continue)
		{
			return Result;
		}
		
		FForEachEntityHelper::ForEachEntity(Entity, [&Result, &Visitor, Archetype](TNotNull<verse::entity*> SubEntity)
			{
				// Only consider entities whose archetype belong to the parent's archetype.
				if (const UObject* SubArchetype = SubEntity->GetArchetype(); SubArchetype && SubArchetype->GetOuter() == Archetype)
				{
					Result = ForEachEntityInPrefabInstanceImpl(SubEntity, SubArchetype, Visitor);
				}
				return Result == EIteration::Continue;
			}, EEntityIterationFlags::IncludePending);
		return Result;
	}
	
	/** Loops over all entities in the whole prefab instance. Only considers entities that are part of the top-most prefab hierarchy. */
	template<typename VisitorType>
	static EIteration ForEachEntityInPrefabInstance(TNotNull<verse::entity*> Root, VisitorType&& Visitor)
	{
		const UObject* Archetype = Root->GetArchetype(); // Get the first prefab archetype.
		return Archetype ? ForEachEntityInPrefabInstanceImpl(Root, Archetype, Visitor) : EIteration::Continue;
	}

	template<typename VisitorType>
	static EIteration ForEachEntityInPrefabInstanceNestedImpl(TNotNull<verse::entity*> Entity, TNotNull<const UObject*> Archetype, const VisitorType& Visitor)
	{
		EIteration Result = Visitor(Entity);
		if (Result != EIteration::Continue)
		{
			return Result;
		}
		
		FForEachEntityHelper::ForEachEntity(Entity, [&Result, &Visitor, Archetype](TNotNull<verse::entity*> SubEntity)
			{
				// Only consider entities that have an archetype in their chain that belongs to the parent's archetype.
				if (const UObject* SubArchetype = FindSubArchetype(SubEntity, Archetype))
				{
					Result = ForEachEntityInPrefabInstanceNestedImpl(SubEntity, SubArchetype, Visitor);
				}
				return Result == EIteration::Continue;
			}, EEntityIterationFlags::IncludePending);
		return Result;
	}
	
	/** Loops over all entities in the nested prefab instance. Only considers entities that are part of the bottom-most prefab hierarchy. */
	template<typename VisitorType>
	static EIteration ForEachEntityInPrefabInstanceNested(TNotNull<verse::entity*> Root, VisitorType&& Visitor)
	{
		const UObject* Archetype = FindLastPrefabArchetype(Root); // Get the last archetype before the default entity.
		return Archetype ? ForEachEntityInPrefabInstanceNestedImpl(Root, Archetype, Visitor) : EIteration::Continue;
	}
#if WITH_EDITOR
	static void SetRenderDataSelected(TNotNull<verse::entity*> Entity, bool bRenderSelected)
	{
		FForEachEntityComponentHelper::ForEachComponent(Entity,
			[bRenderSelected](TNotNull<verse::component*> Component)
		{
			Component->SetRenderAsSelected(bRenderSelected);
			return true;
		});
	}
#endif

	bool GetParentTransform_Impl(TNotNull<const verse::entity*> Entity, FTransform& OutParentTransform, FTransform (verse::transform_component::*GetTransformFunc)() const)
	{
		bool bFoundParent = false;
		ForEachAncestorEntity(Entity->GetParentNative(), [&OutParentTransform, &bFoundParent, GetTransformFunc](TNotNull<const verse::entity*> ParentEntity)
		{
			if (const verse::transform_component* ParentTransformComponent = ParentEntity->GetComponentByType<verse::transform_component>())
			{
				OutParentTransform = (ParentTransformComponent->*GetTransformFunc)();
				bFoundParent = true;

				// Stop traversing further
				return false;
			}
			return true;
		});

		return bFoundParent;
	}

	bool GetEntityTransform_Impl(TNotNull<const verse::entity*> Entity, FTransform& OutTransform, bool bFallBackToParentTransform, FTransform (verse::transform_component::*GetTransformFunc)() const)
	{
		if (const verse::transform_component* TransformComponent = Entity->GetComponentByType<verse::transform_component>())
		{
			OutTransform = (TransformComponent->*GetTransformFunc)();
			return true;
		}
		else if (bFallBackToParentTransform)
		{
			return GetParentTransform_Impl(Entity, OutTransform, GetTransformFunc);
		}

		return false;
	}
}

TArray<TObjectPtr<verse::entity>> UE::SceneGraphUtil::GetOwningPrefabsUpHierarchy(TNotNull<verse::entity*> Entity)
{
	using namespace SceneGraphUtilLocals;

	TArray<TObjectPtr<verse::entity>> ToReturn;

	ForEachAncestorEntity(Entity, [&ToReturn](TNotNull<verse::entity*> CurrentEntity)
	{
		// See if this is a prefab
		UClass* Class = CurrentEntity->GetClass();
		if (!CurrentEntity->IsRootEntity() &&
			Class != verse::entity::StaticClass() &&
			Class->IsChildOf<verse::entity>()) // verse and blueprint prefab all derive from entity
		{
			ToReturn.Add(CurrentEntity);
		}

		return true; // continue to next
	});

	return ToReturn;
}

bool UE::SceneGraphUtil::HasPrefabUpHierarchy(TNotNull<verse::entity*> Entity)
{
	using namespace SceneGraphUtilLocals;
	bool HasPrefab = false;

	ForEachAncestorEntity(Entity, [&HasPrefab](TNotNull<const verse::entity*> CurrentEntity)
	{
		// See if this is a prefab
		UClass* Class = CurrentEntity->GetClass();
		if (Class != verse::entity::StaticClass() &&
			(Class->IsChildOf(verse::entity::StaticClass()) // verse prefab
				|| Class->IsChildOf(UEntityPrefab::StaticClass()))) // blueprint prefab
		{
			HasPrefab =  true;
			return false; // we don't need to continue if we've found any prefabs
		}

		return true; // continue to next
	});

	return HasPrefab;
}

bool UE::SceneGraphUtil::GetEntityTransform(TNotNull<const verse::entity*> Entity, FTransform& OutTransform, bool bFallBackToParentTransform)
{
	return UE::SceneGraphUtilLocals::GetEntityTransform_Impl(Entity, OutTransform, bFallBackToParentTransform, &verse::transform_component::GetGlobalFTransform);
}

bool UE::SceneGraphUtil::GetParentTransform(TNotNull<const verse::entity*> Entity, FTransform& OutParentTransform)
{
	return UE::SceneGraphUtilLocals::GetParentTransform_Impl(Entity, OutParentTransform, &verse::transform_component::GetGlobalFTransform);
}

bool UE::SceneGraphUtil::GetEntityTransformDirect(TNotNull<const verse::entity*> Entity, FTransform& OutTransform, bool bFallBackToParentTransform)
{
	return UE::SceneGraphUtilLocals::GetEntityTransform_Impl(Entity, OutTransform, bFallBackToParentTransform, &verse::transform_component::GetGlobalFTransformDirect);
}

bool UE::SceneGraphUtil::GetParentTransformDirect(TNotNull<const verse::entity*> Entity, FTransform& OutParentTransform)
{
	return UE::SceneGraphUtilLocals::GetParentTransform_Impl(Entity, OutParentTransform, &verse::transform_component::GetGlobalFTransformDirect);
}

bool UE::SceneGraphUtil::GetEntityBounds(TNotNull<const verse::entity*> EntityIn, FBoxSphereBounds& OutBounds, const FGetEntityBoundsOptions& Options)
{
	FBox Box = Options.bIncludeOwnedEntities ? UE::SceneGraphAPI::GetGlobalBounds(EntityIn) : UE::SceneGraphAPI::GetSelfGlobalBounds(EntityIn);
	if (Options.bIncludeTransformComponents)
	{
		if (Options.bIncludeOwnedEntities)
		{
			UE::SceneGraphUtil::ForEachComponentInSubtreeOfType<verse::transform_component>(
				EntityIn, [&Box](TNotNull<const verse::transform_component*> Component)
			{ 
				Box += Component->GetGlobalFTransform().GetLocation();
				return true; // continue iteration
			});
		}
		else if (const verse::transform_component* TransformComponent = EntityIn->GetComponentByType<verse::transform_component>())
		{
			Box += TransformComponent->GetGlobalFTransform().GetLocation();
		}
	}

	if (Box.IsValid == 0)
	{
		// FBox leaves Min/Max uninitialized when IsValid == 0
		OutBounds = FBoxSphereBounds(ForceInitToZero);
		return false;
	}

	OutBounds = Box;
	return true;
}

bool UE::SceneGraphUtil::CanCreatePrefabFromEntity(TNotNull<const verse::entity*> Entity)
{
	// @todo: Why can't I create a prefab from an class default object?
	return !Entity->HasAnyFlags(RF_ClassDefaultObject);
}

bool UE::SceneGraphUtil::CanGroupEntities(TArrayView<const TNotNull<verse::entity*>> Entities, FText* Reason)
{
	TArray<const TNotNull<verse::entity*>> TopLevelEntities;
	return CanGroupEntities(Entities, TopLevelEntities, Reason);
}

bool UE::SceneGraphUtil::CanGroupEntities(TArrayView<const TNotNull<verse::entity*>> Entities, TArray<const TNotNull<verse::entity*>>& OutTopLevelEntities, FText* Reason)
{
#if WITH_EDITOR

	if (Entities.IsEmpty())
	{
		if (Reason)
		{
			*Reason = LOCTEXT("CanGroup_EmptyList", "Entities list should not be empty");
		}
		return false;
	}

	OutTopLevelEntities.Reset();
	OutTopLevelEntities.Reserve(Entities.Num());

	TSet<TNotNull<verse::entity*>> SelectedEntities;
	SelectedEntities.Reserve(Entities.Num());
	for (TNotNull<verse::entity*> Entity : Entities)
	{
		SelectedEntities.Add(Entity);
	}

	// Entities are required to be added to the same World
	const verse::entity* LastEntity = nullptr;
	const UWorld* LastWorld = nullptr;
	const verse::entity* OutermostParent = nullptr;
	for(TNotNull<verse::entity*> Entity : Entities)
	{
		if (!IsValid(Entity))
		{
			if (Reason)
			{
				*Reason = LOCTEXT("CanGroup_InvalidEntity", "Entity should not be NULL");
			}
			return false;
		}

		if (Entity->HasAnyFlags(RF_ClassDefaultObject)) // CanGroupEntities should catch all conditions preventing prefab creation
		{
			if (Reason)
			{
				*Reason = LOCTEXT("CanGroup_CDO", "CDO was unexpected in Entities list");
			}
			return false;
		}

		if (Entity->IsA<verse::level_entity>())
		{
			if (Reason)
			{
				*Reason = LOCTEXT("CanGroup_LevelEntity", "The level entity cannot be grouped");
			}
			return false;
		}

		UWorld* EntityWorld = Entity->GetWorld();
		if (!EntityWorld)
		{
			if (Reason)
			{
				*Reason = FText::Format(LOCTEXT("CanGroup_NoWorld", "Entity '%s' should be added to World"), FText::FromString(Entity->GetName()));
			}
			return false;
		}

		if (LastWorld && (LastWorld != EntityWorld))
		{
			if (Reason)
			{
				*Reason = FText::Format(LOCTEXT("CanGroup_WorldMismatch", "Entities '%s' and '%s' should be added to the same World(was '%s' and '%s')"), 
					FText::FromString(Entity->GetName()), FText::FromString(LastEntity->GetName()),
					FText::FromString(EntityWorld->GetName()), FText::FromString(LastWorld->GetName()));
			}
			return false;
		}
		
		if (Entity->IsRootEntity())
		{
			if (OutermostParent)
			{
				if (Reason)
				{
					*Reason = LOCTEXT("CanGroup_RootParentMismatch", "The highest-level selected entities should be siblings at the root");
				}
				return false;
			}
			OutTopLevelEntities.Add(Entity);
		}
		// Get the parent entity and check if it is an outermost parent (Root entity or not already in selected array.
		// If the outermost parent is set and does not match the current entity's parent, the group is invalid.
		else if (verse::entity* ParentEntity = Entity->GetParentNative(); ParentEntity && ( ParentEntity->IsRootEntity() || !SelectedEntities.Contains(ParentEntity) ))
		{
			if(!OutermostParent && OutTopLevelEntities.IsEmpty())
			{
				OutermostParent = ParentEntity;
				OutTopLevelEntities.Add(Entity);
			}
			else
			{
				if (OutermostParent == ParentEntity)
				{
					OutTopLevelEntities.Add(Entity);
				}
				else
				{
					if (Reason)
					{
						*Reason = LOCTEXT("CanGroup_ParentMismatch", "The highest-level selected entities should be children of the same parent Entity (or at the root)");
					}
					return false;
				}
			}
		}

		// Check if it can be reparented to a new entity (group root).
		if (!CanParentInstance(verse::entity::StaticClass(), Entity, Reason))
		{
			return false;
		}

		LastWorld = EntityWorld;
		LastEntity = Entity;
	}

	return !OutTopLevelEntities.IsEmpty();
#else
	ensureMsgf(false,TEXT("NYI"));
	return false;
#endif // WITH_EDITOR
}

bool UE::SceneGraphUtil::CanCreatePrefabFromEntities(TArrayView<const TNotNull<verse::entity*>> Entities)
{
	if (!CanGroupEntities(Entities))
	{
		return false;
	}

	// Create Prefab for a single entity renames it, so we make sure the entity can be renamed
	if (Entities.Num() == 1)
	{
		if (const verse::entity* Entity = Entities[0])
		{
			if (!CanRenameEntity(Entity))
			{
				return false;
			}
		}
	}

	return true;
}

#if WITH_EDITORONLY_DATA
// Reinternalize all owned entities since we use reinstanciation + copy properties and this will not reinternalize properly during prefab creation
static void ReinternalizeOwnedEntities(TNotNull<verse::entity*> Entity)
{
	// Not recorded: undo would restore the setting without its external packages and RF_HasDynamicImports.
	TGuardValue<ITransaction*> NoUndo(GUndo, nullptr);
	FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [](TNotNull<verse::entity*> Descendant)
	{
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Descendant, false);
		return true;
	});
}
#endif

verse::entity* UE::SceneGraphUtil::CreatePrefabFromEntity(TNotNull<verse::entity*> Entity, TNotNull<UEntityPrefab*> Prefab)
{
	UWorld* World = Entity->GetWorld();
	if (!ensureMsgf(World, TEXT("World was NULL on an Entity in ConvertEntityToPrefab"))) // CanGroupEntities should catch all conditions preventing prefab creation
	{
		UE_LOGF(LogEntityLevel, Error, "World was NULL on an Entity in ConvertEntityToPrefab");
		return nullptr;
	}

#if WITH_EDITORONLY_DATA
	ReinternalizeOwnedEntities(Entity);
#endif

	TNotNull<ALevelEntity*> Level = ALevelEntity::GetLevelEntityActorChecked(Entity);
	verse::entity* Result = Level->CreatePrefabFromEntity(Entity, Prefab);

	return Result;
}

verse::entity* UE::SceneGraphUtil::CreatePrefabFromEntities(TArrayView<const TNotNull<verse::entity*>> Entities, TNotNull<UEntityPrefab*> Prefab)
{
	FText Reason;
	TArray<const TNotNull<verse::entity*>> TopLevelEntities;
	if (!UE::SceneGraphUtil::CanGroupEntities(Entities, TopLevelEntities, &Reason))  
	{
		UE_LOGF(LogEntityLevel, Error, "%ls", *Reason.ToString());
		return nullptr;
	}

	if (!ensureMsgf(!TopLevelEntities.IsEmpty(), TEXT("GroupEntities failed even though CanGroupEntities succeeded.")))
	{
		return nullptr;
	}

#if WITH_EDITORONLY_DATA
	// Before grouping: an entity that grouping records with the setting still on would get it back on undo.
	for (TNotNull<verse::entity*> TopLevelEntity : TopLevelEntities)
	{
		ReinternalizeOwnedEntities(TopLevelEntity);
	}
#endif

	verse::entity* Entity = TopLevelEntities.Num() > 1 ? GroupEntities(TopLevelEntities) : static_cast<verse::entity*>(TopLevelEntities[0]);

	if (!ensureMsgf(Entity, TEXT("GroupEntities failed even though CanGroupEntities succeeded.")))
	{
		return nullptr;
	}

	return CreatePrefabFromEntity(Entity, Prefab);
}

verse::entity* UE::SceneGraphUtil::GroupEntities(TArrayView<const TNotNull<verse::entity*>> Entities)
{
	FText Reason;
	TArray<const TNotNull<verse::entity*>> TopLevelEntities;
	if (!UE::SceneGraphUtil::CanGroupEntities(Entities, TopLevelEntities, &Reason))  
	{
		UE_LOGF(LogEntityLevel, Error, "%ls", *Reason.ToString());
		return nullptr;
	}

	UWorld* World = Entities[0]->GetWorld();
	if (!ensureMsgf(World, TEXT("World was NULL on an Entity in GroupEntities")))
	{
		UE_LOGF(LogEntityLevel, Error, "World was NULL on an Entity in GroupEntities");
		return nullptr;
	}

	// Validate all entities are in the same Level
	ALevelEntity* Level = nullptr;
	for (TNotNull<verse::entity*> Entity : Entities)
	{
		if (!Level)
		{
			Level = ALevelEntity::GetLevelEntityActorChecked(Entity);
		}
		else
		{
			if (!ensureMsgf(Level == ALevelEntity::GetLevelEntityActor(Entity), TEXT("Entity in GroupEntities must all belong to the same level")))
			{
				UE_LOGF(LogEntityLevel, Error, "Entity in GroupEntities must all belong to the same level");
			}
		}
	}
	checkf(Level, TEXT("Entity in GroupEntities must all belong to the same level"));
	
#if WITH_EDITOR
	FScopedTransaction CreatePrefabTransaction(LOCTEXT("GroupEntities", "Group Entities"));
#endif // WITH_EDITOR

	return Level->GroupEntities(TopLevelEntities);
}

UE::SceneGraphUtil::EPrefabType UE::SceneGraphUtil::GetPrefabType(TSubclassOf<verse::entity> EntityClass)
{
#if WITH_EDITOR
	if (EntityClass.Get() && EntityClass.Get()->IsChildOf(verse::entity::StaticClass()))
	{
		// If ClassGeneratedBy != null then it means it is a class generated by a blueprint otherwise it is a native compiled-in class
		if (EntityClass.Get()->ClassGeneratedBy)
		{
			return EntityClass->HasAnyClassFlags(CLASS_CompiledFromBlueprint)
				? EPrefabType::BluePrint
				: EPrefabType::Verse;
		}

		// Cooked prefabs lose ClassGeneratedBy along with their stripped Blueprint
		if (Cast<UBlueprintGeneratedClass>(EntityClass.Get()) && !EntityClass->HasAnyClassFlags(CLASS_NewerVersionExists))
		{
			return EPrefabType::BluePrint;
		}
	}
#else
	ensureMsgf(false, TEXT("NYI"));
#endif
	return EPrefabType::NotPrefab;
}

#if WITH_EDITOR
static UEntityPrefab* GetPrefabNoHierarchy(TNotNull<const verse::entity*> Entity, bool bSearchNested)
{
	// Find CDO in the archetype chain.
	while (!Entity->HasAnyFlags(RF_ClassDefaultObject))
	{
		if (!bSearchNested)
		{
			return nullptr;
		}
		
		const verse::entity* Archetype = Cast<const verse::entity>(Entity->GetArchetype());
		if (!Archetype)
		{
			return nullptr;
		}
		
		Entity = Archetype;
	}

	// Get the entity prefab if there is any.
	const UClass* EntityClass = Entity->GetClass();
	return EntityClass ? Cast<UEntityPrefab>(EntityClass->ClassGeneratedBy) : nullptr;
}
#endif // WITH_EDITOR

UEntityPrefab* UE::SceneGraphUtil::GetPrefab(TNotNull<const verse::entity*> Entity, bool bSearchNested)
{
#if WITH_EDITOR
	bool bIsInstance = !Entity->HasAnyFlags(RF_ArchetypeObject);
	const verse::entity* Archetype = bIsInstance ? Cast<const verse::entity>(Entity->GetArchetype()) : NotNullGet(Entity);
	while (Archetype)
	{
		if (UEntityPrefab* Prefab = GetPrefabNoHierarchy(Archetype, bSearchNested))
		{
			return Prefab;
		}

		// Go up the archetype hierarchy if possible.
		Archetype = Archetype->GetParentNative();
	}
	return nullptr;
#else
	ensureMsgf(false,TEXT("NYI"));
	return nullptr;
#endif // WITH_EDITOR
}

bool UE::SceneGraphUtil::IsReferencedBy(const FAssetIdentifier& SearchFor, const FAssetIdentifier& SearchIn)
{
#if WITH_EDITOR
	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
	TArray<FAssetIdentifier> Dependencies;
	TDeque<FAssetIdentifier> RemainingDependencies;
	TSet<FAssetIdentifier> CompletedDependencies;

	auto GetDependencies = [&AssetRegistry, &Dependencies, &RemainingDependencies](const FAssetIdentifier& Asset)
	{
		Dependencies.Reset();
		if (AssetRegistry.GetDependencies(FAssetIdentifier(Asset.PackageName), Dependencies))
		{
			for (FAssetIdentifier& Dependency : Dependencies)
			{
				RemainingDependencies.EmplaceLast(Dependency);
			}
		}
	};
	GetDependencies(SearchIn);
	
	while (!RemainingDependencies.IsEmpty())
	{
		FAssetIdentifier Current = RemainingDependencies.First();
		RemainingDependencies.PopFirst();
		if (CompletedDependencies.Find(Current) == nullptr)
		{
			if (Current.PackageName != SearchFor.PackageName)
			{
				CompletedDependencies.Add(Current);
				GetDependencies(Current);
			}
			else
			{
				return true;
			}
		}
	}
	return false;
#else
	return false;
#endif
}

bool UE::SceneGraphUtil::PrefabIsReferencedBy(TNotNull<const UClass*> SearchFor, TNotNull<const UClass*> SearchIn)
{
#if WITH_EDITOR
	if (verse::entity* DefaultPrefab = SearchIn->GetDefaultObject<verse::entity>())
	{
		TDeque<TNotNull<verse::entity*>> RemainingDependencies;
		TSet<TNotNull<verse::entity*>> CompletedDependencies;

		auto QueueChildren = [&RemainingDependencies](TNotNull<verse::entity*> ChildEntity)
		{
			TArray<TNonNullPtr<verse::entity>> SubChildEntities;
			ChildEntity->GetEntities(SubChildEntities);
			for (TNonNullPtr<verse::entity>& SubChildEntity : SubChildEntities)
			{
				RemainingDependencies.EmplaceLast(SubChildEntity.Get());
			}
		};

		QueueChildren(DefaultPrefab);
		while (!RemainingDependencies.IsEmpty())
		{
			TNotNull<verse::entity*> Current = RemainingDependencies.First();
			RemainingDependencies.PopFirst();
			if (CompletedDependencies.Find(Current) == nullptr)
			{
				if (Current->GetClass() != SearchFor)
				{
					CompletedDependencies.Add(Current);
					QueueChildren(Current);
				}
				else
				{
					return true;
				}
			}
		}
	}
	return false;
#else
	return false;
#endif
}

UEntityPrefab* UE::SceneGraphUtil::CreatePrefabOfType(const TSubclassOf<verse::entity> PrefabBaseType, FStringView ClassName, const FString& PackagePath, FText* OutErrorMessage)
{
#if WITH_EDITOR
	if (OutErrorMessage)
	{
		*OutErrorMessage = FText::GetEmpty();
	}

	// A prefab is an entity class, so its name follows the entity naming rules. Checked here, rather than only in the
	// Create New Prefab dialog, so that scripts, tools and importers that create prefabs get the same rule.
	// The name is part of PackagePath too, so an illegal name can't be cleaned up here; the caller has to choose another.
	FText NameError;
	if (!UE::EntityNameHelpers::IsValidEntityName(ClassName, &NameError))
	{
		UE_LOGF(LogEntityLevel, Warning, "Can't create prefab '%ls': %ls", *FString(ClassName), *NameError.ToString());
		if (OutErrorMessage)
		{
			*OutErrorMessage = MoveTemp(NameError);
		}
		return nullptr;
	}

	const TArray<FString> OtherPrefabObjects = UEntityPrefab::FindOtherPrefabObjectsInPackage(FName(*PackagePath), FName(ClassName));
	if (!OtherPrefabObjects.IsEmpty())
	{
		const FText Message = FText::Format(
			LOCTEXT("PrefabPackageOccupied", "Cannot create prefab '{0}' in package '{1}': it already contains prefab object '{2}'. If that object belongs to a prefab deleted or renamed in this session, restart the editor; otherwise choose a different name."),
			FText::FromStringView(ClassName), FText::AsCultureInvariant(PackagePath), FText::AsCultureInvariant(OtherPrefabObjects[0]));
		UE_LOGF(LogSceneGraph, Error, "%ls", *Message.ToString());
		if (OutErrorMessage)
		{
			*OutErrorMessage = Message;
		}
		return nullptr;
	}

	UEntityPrefab* Prefab = nullptr;
	UPackage* Package = CreatePackage(*PackagePath);
	if (Package)
	{
		Prefab = Cast<UEntityPrefab>(FKismetEditorUtilities::CreateBlueprint(PrefabBaseType, Package, FName(ClassName), BPTYPE_Normal));
		if (Prefab)
		{
			// Make sure other systems(e.g. Content Browser) are aware of the newly created asset 
			FAssetRegistryModule::AssetCreated(Prefab);

			// Indicate that this package needs to be saved 
			Package->MarkPackageDirty();
		}
	}
	return Prefab;
#else
	ensureMsgf(false, TEXT("NYI"));
	return nullptr;
#endif // WITH_EDITOR
}

UEntityPrefab* UE::SceneGraphUtil::CreateEmptyPrefab(FStringView ClassName, const FString& PackagePath, FText* OutErrorMessage)
{
	return CreatePrefabOfType(verse::entity::StaticClass(), ClassName, PackagePath, OutErrorMessage);
}

bool UE::SceneGraphUtil::CanRenameEntity(TNotNull<const verse::entity*> Entity)
{
	// Disallow renaming of CDOs.
	if (Entity->HasAnyFlags(RF_ClassDefaultObject))
	{
		return false;
	}

	if (Entity->IsA<verse::level_entity>())
	{
		return false;
	}

	// Transient entities (e.g. the prefab edit-in-place wrapper) are never saved, so a rename would be silently lost.
	if (Entity->HasAnyFlags(RF_Transient))
	{
		return false;
	}

	// Disallow renaming entities that belong to a prefab for now.
	const UObject* Archetype = Entity->GetArchetype();
	checkf(Archetype != nullptr, TEXT("Expected a valid Archetype."));
	return Archetype->HasAnyFlags(RF_ClassDefaultObject);
}

bool UE::SceneGraphUtil::RenameEntity(TNotNull<verse::entity*> Entity, const FString& NewName, FText* OutErrorMessage)
{
	if (OutErrorMessage)
	{
		*OutErrorMessage = FText::GetEmpty();
	}

	// Callers append the entity's uniquifying suffix, which would let e.g. a lone "_" through as "__<id>", so check the
	// part before it: the name that was chosen.
	FStringView ChosenName = NewName;
	UE::EntityNameHelpers::FUniversallyUniqueObjectNameResult SuffixResult;
	if (UE::EntityNameHelpers::IsUniversallyUniqueObjectName(Entity->GetFName(), &SuffixResult))
	{
		const FString CurrentName = Entity->GetName();
		const FStringView Suffix = FStringView(CurrentName).RightChop(SuffixResult.SuffixIndex);
		if (ChosenName.EndsWith(Suffix, ESearchCase::CaseSensitive))
		{
			ChosenName.LeftChopInline(Suffix.Len());
		}
	}

	if (!UE::EntityNameHelpers::IsValidEntityName(ChosenName, OutErrorMessage))
	{
		return false;
	}

	if (Entity->Rename(*NewName, nullptr, REN_Test | REN_DontCreateRedirectors))
	{
		UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(Entity);

#if WITH_EDITOR
		const FScopedTransaction Transaction(LOCTEXT("RenameEntityTransaction", "Rename Entity"));
		Entity->Rename(*NewName, nullptr, CVarEnableEntityRedirectors->GetBool() ? 0 : REN_DontCreateRedirectors);
#else
		Entity->Rename(*NewName, nullptr, REN_DontCreateRedirectors);
#endif // WITH_EDITOR
		return true;
	}
	return false;
}

namespace UE::SceneGraphUtilLocals::DuplicationHelpers
{

static bool TestValid(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	if (!IsValidChecked(Entity))
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanDuplicate_Invalid", "Entity is not valid.");
		}
		return false;
	}
	return true;
}

static bool TestNotRootEntity(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	if (Entity->IsRootEntity())
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanDuplicate_RootEntity", "Root entities cannot be duplicated.");
		}
		return false;
	}
	return true;
}

static bool TestNotClassDefault(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	if (Entity->HasAnyFlags(RF_ClassDefaultObject))
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanDuplicate_ClassDefault", "Class default entities, such as a prefab's root entity, cannot be duplicated.");
		}
		return false;
	}
	return true;
}

static bool TestNotDerived(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	if (UE::SceneGraphUtil::IsPrefabInstanceDescendant(Entity))
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanDuplicate_Derived", "Duplication of derived children is not yet implemented.");
		}
		return false;
	}
	return true;
}

static bool TestHasDestination(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	bool bHasDestination = Entity->GetLevel() != nullptr;
#if WITH_EDITOR
	const verse::entity* ParentEntity = Entity->GetParentNative();
	bHasDestination = bHasDestination || (IsValid(ParentEntity) && !ParentEntity->IsRootEntity() && UE::SceneGraphUtil::IsAuthoringEntityData(Entity));
#endif // WITH_EDITOR
	if (!bHasDestination)
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanDuplicate_NoDestination", "Entity belongs to no level and has no parent it can be duplicated under.");
		}
		return false;
	}
	return true;
}

}

bool UE::SceneGraphUtil::CanDuplicateEntity(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	using namespace SceneGraphUtilLocals;
	return DuplicationHelpers::TestValid(Entity, OutError)
		&& DuplicationHelpers::TestNotRootEntity(Entity, OutError)
		&& DuplicationHelpers::TestNotClassDefault(Entity, OutError)
		&& DuplicationHelpers::TestNotDerived(Entity, OutError)
		&& DuplicationHelpers::TestHasDestination(Entity, OutError);
}

verse::entity* UE::SceneGraphUtil::DuplicateEntity(TNotNull<const verse::entity*> InEntity, FName NameOverride)
{
	FText Reason;
	if (!CanDuplicateEntity(InEntity, &Reason))
	{
		UE_LOGF(LogEntityLevel, Error, "Cannot duplicate %ls: %ls", *InEntity->GetPathName(), *Reason.ToString());
		return nullptr;
	}

	return ALevelEntity::DuplicateEntityAsSibling(InEntity, NameOverride);
}

bool UE::SceneGraphUtil::IsEntityOwnedBy(TNotNull<const verse::entity*> Entity, TNotNull<const verse::entity*> PossibleParent)
{
	for (const verse::entity* Candidate = Entity; Candidate; Candidate = Candidate->GetParentNative())
	{
		if (Candidate == PossibleParent)
		{
			return true;
		}
	}
	return false;
}

namespace UE::SceneGraphUtilLocals
{
// Templatized so it works with either TNotNull<verse::entity*> and TNotNull<const verse::entity*>
template <typename EntityPtrType>
void SplitByHasOwnerInList(
	TArrayView<const TNotNull<EntityPtrType>> InputToSplit,
	TArrayView<const TNotNull<EntityPtrType>> ListToCheck,
	TArray<TNotNull<EntityPtrType>>* OutHasOwnerInSet,
	TArray<TNotNull<EntityPtrType>>* OutNoOwnerInSet,
	bool bIncludeSelfAsOwner)
{
	if (!OutHasOwnerInSet && !OutNoOwnerInSet)
	{
		// nothing to do
		return;
	}
	if (OutHasOwnerInSet)
	{
		OutHasOwnerInSet->Reset();
	}
	if (OutNoOwnerInSet)
	{
		OutNoOwnerInSet->Reset();
	}

	if (ListToCheck.IsEmpty())
	{
		if (OutNoOwnerInSet)
		{
			*OutNoOwnerInSet = InputToSplit;
		}
		return;
	}
	// If we're given the same list for both, we expect that we're looking for top-level elements,
	//  so we shouldn't be counting ourselves.
	if (InputToSplit.GetData() == ListToCheck.GetData() && InputToSplit.Num() == ListToCheck.Num()
		&& !ensure(!bIncludeSelfAsOwner))
	{
		// If we are counting ourselves with the same input for some reason, then everything is included
		if (OutHasOwnerInSet)
		{
			*OutHasOwnerInSet = InputToSplit;
		}
		return;
	}

	TSet<TNotNull<EntityPtrType>> KnownIncluded;
	TSet<TNotNull<EntityPtrType>> KnownExcluded;
	KnownIncluded.Append(ListToCheck);

	for (TNotNull<EntityPtrType> Entity : InputToSplit)
	{
		bool bIncluded = false;
		TArray<TNotNull<EntityPtrType>> TraversedEntities;
		// Shouldn't theoretically need this, and could use a set to detect loops if we were actually worried. But paranoid.
		int32 SanityCheckCount = 0, SanityCheckLimit = 5000;

		for (EntityPtrType CurrentEntity = bIncludeSelfAsOwner ? NotNullGet(Entity) : Entity->GetParentNative();
			CurrentEntity && ensure(SanityCheckCount++ <= SanityCheckLimit);
			CurrentEntity = CurrentEntity->GetParentNative())
		{
			if (KnownIncluded.Contains(CurrentEntity))
			{
				bIncluded = true;
				break;
			}
			else if (KnownExcluded.Contains(CurrentEntity))
			{
				break;
			}
			TraversedEntities.Add(CurrentEntity);
		}

		if (bIncluded)
		{
			KnownIncluded.Append(TraversedEntities);
			if (OutHasOwnerInSet)
			{
				OutHasOwnerInSet->Add(Entity);
			}
		}
		else
		{
			KnownExcluded.Append(TraversedEntities);
			if (OutNoOwnerInSet)
			{
				OutNoOwnerInSet->Add(Entity);
			}
		}
	}
}
}//end UE::SceneGraphUtilLocals

void UE::SceneGraphUtil::SplitByHasOwnerInList(
	TConstArrayView<TNotNull<const verse::entity*>> InputToSplit,
	TConstArrayView<TNotNull<const verse::entity*>> ListToCheck,
	TArray<TNotNull<const verse::entity*>>* OutHasOwnerInSet,
	TArray<TNotNull<const verse::entity*>>* OutNoOwnerInSet,
	bool bIncludeSelfAsOwner)
{
	UE::SceneGraphUtilLocals::SplitByHasOwnerInList(InputToSplit, ListToCheck, OutHasOwnerInSet, OutNoOwnerInSet, bIncludeSelfAsOwner);
}
void UE::SceneGraphUtil::SplitByHasOwnerInList(
	TConstArrayView<TNotNull<verse::entity*>> InputToSplit,
	TConstArrayView<TNotNull<verse::entity*>> ListToCheck,
	TArray<TNotNull<verse::entity*>>* OutHasOwnerInSet,
	TArray<TNotNull<verse::entity*>>* OutNoOwnerInSet,
	bool bIncludeSelfAsOwner)
{
	UE::SceneGraphUtilLocals::SplitByHasOwnerInList(InputToSplit, ListToCheck, OutHasOwnerInSet, OutNoOwnerInSet, bIncludeSelfAsOwner);
}

bool UE::SceneGraphUtil::IsPrefabRoot(TNotNull<const verse::entity*> Entity)
{
	return Entity->HasAnyFlags(RF_ClassDefaultObject);
}

bool UE::SceneGraphUtil::IsPrefabRootNested(TNotNull<const verse::entity*> Entity)
{
	const UObject* Current = Entity;
	do
	{
		if (Current->HasAnyFlags(RF_ClassDefaultObject))
		{
			return true;
		}
		Current = Current->GetArchetype();
	}
	while (Current && SceneGraphUtilLocals::IsEntityArchetypePrefab(Current));
	return false;
}

bool UE::SceneGraphUtil::IsPrefabInstance(TNotNull<const verse::entity*> Entity)
{
	UObject* Archetype = Entity->GetArchetype();
	checkf(Archetype != nullptr, TEXT("Expected entity to have a valid archetype!"));
	return SceneGraphUtilLocals::IsEntityArchetypePrefab(Archetype);
}

bool UE::SceneGraphUtil::IsPrefabInstanceRoot(TNotNull<const verse::entity*> Entity)
{
	UObject* Archetype = Entity->GetArchetype();
	checkf(Archetype != nullptr, TEXT("Expected entity to have a valid archetype!"));
	return Archetype->HasAnyFlags(RF_ClassDefaultObject) && SceneGraphUtilLocals::IsEntityArchetypePrefab(Archetype);
}

bool UE::SceneGraphUtil::IsPrefabInstanceRootNested(TNotNull<const verse::entity*> Entity)
{
	return !IsPrefabRoot(Entity) && IsPrefabRootNested(Entity); 
}

bool UE::SceneGraphUtil::IsPrefabInstanceDescendant(TNotNull<const verse::entity*> Entity)
{
	UObject* Archetype = Entity->GetArchetype();
	checkf(Archetype != nullptr, TEXT("Expected entity to have a valid archetype!"));
	return !Archetype->HasAnyFlags(RF_ClassDefaultObject) && SceneGraphUtilLocals::IsEntityArchetypePrefab(Archetype);
}

verse::entity* UE::SceneGraphUtil::FindPrefabRoot(TNotNull<verse::entity*> Entity)
{
	verse::entity* Current = Entity;
	while (Current && Current->HasAnyFlags(RF_ArchetypeObject) && !Current->IsRootEntity())
	{
		if (Current->HasAnyFlags(RF_ClassDefaultObject))
		{
			return Current;
		}
		Current = Current->GetParentNative();
	}
	return nullptr;
}

verse::entity* UE::SceneGraphUtil::FindPrefabInstanceRoot(TNotNull<verse::entity*> Entity)
{
	verse::entity* CurrentEntity = Entity;
	if (UObject* CurrentArchetype = Entity->GetArchetype())
	{
		while (true)
		{
			CurrentArchetype = CurrentArchetype->GetOuter();
			CurrentEntity = CurrentEntity->GetParentNative();
			if (!CurrentArchetype || !CurrentEntity || CurrentEntity->GetArchetype() != CurrentArchetype)
			{
				break;
			}

			if (IsPrefabInstanceRoot(CurrentEntity))
			{
				return CurrentEntity;
			}
		}
	}
	return nullptr;
}

verse::entity* UE::SceneGraphUtil::FindPrefabInstanceRootNested(TNotNull<verse::entity*> Entity)
{
	verse::entity* CurrentEntity = Entity;
	if (UObject* CurrentArchetype = Entity->GetArchetype())
	{
		while (true)
		{
			CurrentArchetype = CurrentArchetype->GetOuter();
			CurrentEntity = CurrentEntity->GetParentNative();
			if (!CurrentArchetype || !CurrentEntity || CurrentEntity->GetArchetype() != CurrentArchetype)
			{
				break;
			}

			if (IsPrefabInstanceRootNested(CurrentEntity))
			{
				return CurrentEntity;
			}
		}
	}
	return nullptr;
}

EIteration UE::SceneGraphUtil::ForEachEntityInPrefabInstance(TNotNull<verse::entity*> Root, TFunction<EIteration(TNotNull<verse::entity*>)> Callback)
{
	return SceneGraphUtilLocals::ForEachEntityInPrefabInstance(Root, Callback);
}

EIteration UE::SceneGraphUtil::ForEachEntityInPrefabInstanceNested(TNotNull<verse::entity*> Root,
	TFunction<EIteration(TNotNull<verse::entity*>)> Callback)
{
	return SceneGraphUtilLocals::ForEachEntityInPrefabInstanceNested(Root, Callback);
}

void UE::SceneGraphUtil::AddChildEntityComponents(TNotNull<verse::entity*> InEntity)
{
	// We've decided to add a transform and constraint component to any child entities by default. User
	// can remove them later if they like.
	if (!InEntity->HasComponentOfType<verse::transform_component>())
	{
		UE::SceneGraphAPI::AddTransformComponent(InEntity);
	}
}

bool UE::SceneGraphUtil::CanExportEntity(TNotNull<const verse::entity*> InEntity)
{
	switch(SceneGraphUtilLocals::CVarEntityExport->GetInt())
	{
		// 0 = completely disable exporting
	case 0:
		return false;
		// 1 = enable exporting for entities that support override serialization if it is enabled, otherwise completely disable copy/paste
	case 1:
		return FOverridableSerializationLogic::HasCapabilities(FOverridableSerializationLogic::ECapabilities::T3DSerialization)
			? InEntity->GetArchetype()->HasAnyFlags(RF_ClassDefaultObject)
			: false;
		// 2 = allow copy/paste of all entities
	case 2:
		return true;

	default:
		return false;
	}
}

UE::SceneGraphUtil::FCreateEntityParams::FCreateEntityParams(const UWorld* InWorld, TSubclassOf<verse::entity> InEntityType)
	: EntityType(InEntityType)
	, Level(InWorld->PersistentLevel)
{}

TNotNull<verse::entity*> UE::SceneGraphUtil::CreateEntity(const FCreateEntityParams& InParams)
{
	TNotNull<ALevelEntity*> LevelEntity = ALevelEntity::GetOrCreateLevelEntityActor(InParams.Level);
	TNotNull<verse::entity*> NewEntity = LevelEntity->CreateEntity(InParams);

	return NewEntity;
}

namespace UE::ParentingHelpers
{

static bool TestDerivedChild(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	if (const verse::entity* Archetype = Cast<const verse::entity>(Entity->GetArchetype()))
	{
		if (!Archetype->HasAnyFlags(RF_ClassDefaultObject))
		{
			if (OutError)
			{
				*OutError = LOCTEXT("CanParent_DerivedChild", "Reparenting of derived children is not yet implemented.");
			}
			return false;
		}
	}
	return true;
}

static bool CanLevelBeParentedTo(TNotNull<const ULevel*> Level, FText* OutError)
{
	if (!IsValid(Level))
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_LevelInvalid", "Level is invalid.");
		}
		return false;
	}

#if WITH_EDITORONLY_DATA
	if (Level->bLocked)
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_LevelLocked", "Level is locked.");
		}
		return false;
	}
#endif
	return true;
}
	
static bool CanEntityBecomeParent(TNotNull<const verse::entity*> Parent, FText* OutError)
{
	if (!IsValid(Parent))
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_ParentInvalid", "Parent is not valid.");
		}
		return false;
	}
	
	if (const ULevel* ParentLevel = Parent->GetLevel())
	{
		if (!CanLevelBeParentedTo(ParentLevel, OutError))
		{
			return false;
		}
	}

	return true;
}
	
// A class derived from level_entity only ever stands in for a level's level_entity; a level prefab is not placeable.
static bool CanClassBecomeChild(TNotNull<const UClass*> ChildClass, FText* OutError)
{
	if (ChildClass->IsChildOf<verse::level_entity>())
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_LevelPrefab", "A level prefab can only replace a level's level entity.");
		}
		return false;
	}

	return true;
}

static bool CanEntityBecomeChild(TNotNull<const verse::entity*> Child, FText* OutError)
{
	if (!IsValid(Child))
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_ChildInvalid", "Child is not valid.");
		}
		return false;
	}

	if (!CanClassBecomeChild(Child->GetClass(), OutError))
	{
		return false;
	}

	if (!TestDerivedChild(Child, OutError))
	{
		return false;
	}
	
	return true;
}

static bool HandleAddEntityResult(SceneGraphAPI::EAddEntityResult Result, FText* OutError)
{
	switch (Result)
	{
	case SceneGraphAPI::EAddEntityResult::InvalidChild:
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_ChildInvalid", "Child is not valid.");
		}
		return false;
	case SceneGraphAPI::EAddEntityResult::SameEntity:
	case SceneGraphAPI::EAddEntityResult::RecursiveHierarchy:
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_RecursiveHierarchy", "Attachment would be recursive.");
		}
		return false;
	case SceneGraphAPI::EAddEntityResult::RecursiveInheritance:
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_RecursiveInheritance", "Attachment would be recursive.");
		}
		return false;
	case SceneGraphAPI::EAddEntityResult::AbstractParentClass:
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_AbstractParentClass", "Parent class is abstract.");
		}
		return false;
	case SceneGraphAPI::EAddEntityResult::AbstractChildClass:
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_AbstractChildClass", "Child class is abstract.");
		}
		return false;
	case SceneGraphAPI::EAddEntityResult::Ok:
		return true;
	default:
		// Fail closed so a newly added result can't be mistaken for success.
		if (OutError)
		{
			*OutError = LOCTEXT("CanParent_NotAllowed", "Attachment is not allowed.");
		}
		return false;
	}
}
	
}

bool UE::SceneGraphUtil::CanParent(TNotNull<const ULevel*> Level, TNotNull<const verse::entity*> Child, FText* OutError)
{
	if (ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(Level))
	{
		return CanParent(LevelEntityActor->GetLevelEntity(), Child, OutError);
	}

	if (!ParentingHelpers::CanLevelBeParentedTo(Level, OutError))
	{
		return false;
	}

	// Check if it can be parented to a potential level entity.
	if (!CanParentInstance(verse::entity::StaticClass(), Child, OutError))
	{
		return false;
	}

	return true;
}

bool UE::SceneGraphUtil::CanParent(TNotNull<const verse::entity*> Parent, TNotNull<const verse::entity*> Child, FText* OutError)
{
	if (Child->GetParentNative() == Parent)
	{
		return true;
	}
	
	if (!ParentingHelpers::CanEntityBecomeParent(Parent, OutError) ||
		!ParentingHelpers::CanEntityBecomeChild(Child, OutError))
	{
		return false;
	}

	SceneGraphAPI::EAddEntityResult Result = SceneGraphAPI::CanAddEntity(Parent, Child);
	return ParentingHelpers::HandleAddEntityResult(Result, OutError);
}

bool UE::SceneGraphUtil::CanParentInstance(TNotNull<const ULevel*> Level, TNotNull<TSubclassOf<verse::entity>> ChildClass, FText* OutError)
{
	if (ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(Level))
	{
		return CanParentInstance(LevelEntityActor->GetLevelEntity(), ChildClass, OutError);
	}

	if (!ParentingHelpers::CanLevelBeParentedTo(Level, OutError))
	{
		return false;
	}

	// Check if it can be parented to a potential level entity.
	if (!CanParentInstance(verse::entity::StaticClass(), ChildClass, OutError))
	{
		return false;
	}

	return true;
}

bool UE::SceneGraphUtil::CanParentInstance(TNotNull<const verse::entity*> Parent, TNotNull<TSubclassOf<verse::entity>> ChildClass, FText* OutError)
{
	if (!ParentingHelpers::CanEntityBecomeParent(Parent, OutError) ||
		!ParentingHelpers::CanClassBecomeChild(NotNullGet(ChildClass).Get(), OutError))
	{
		return false;
	}

	SceneGraphAPI::EAddEntityResult Result = SceneGraphAPI::CanCreateEntity(Parent, ChildClass);
	return ParentingHelpers::HandleAddEntityResult(Result, OutError);
}

bool UE::SceneGraphUtil::CanParentInstance(TNotNull<TSubclassOf<verse::entity>> ParentClass, TNotNull<const verse::entity*> Child, FText* OutError)
{
	if (!ParentingHelpers::CanEntityBecomeChild(Child, OutError))
	{
		return false;
	}
	
	SceneGraphAPI::EAddEntityResult Result = SceneGraphAPI::CanCreateEntity(ParentClass, Child);
	return ParentingHelpers::HandleAddEntityResult(Result, OutError);
}

bool UE::SceneGraphUtil::CanParentInstance(TNotNull<TSubclassOf<verse::entity>> ParentClass, TNotNull<TSubclassOf<verse::entity>> ChildClass, FText* OutError)
{
	if (!ParentingHelpers::CanClassBecomeChild(NotNullGet(ChildClass).Get(), OutError))
	{
		return false;
	}

	SceneGraphAPI::EAddEntityResult Result = SceneGraphAPI::CanCreateEntities(ParentClass, ChildClass);
	return ParentingHelpers::HandleAddEntityResult(Result, OutError);
}

bool UE::SceneGraphUtil::CanDeparent(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	const verse::entity* Parent = Entity->GetParentNative();
	if (!Parent)
	{
		return true;
	}

	// Derived children cannot be deparented currently.
	if (!ParentingHelpers::TestDerivedChild(Entity, OutError))
	{
		return false;
	}

	return true;
}

bool UE::SceneGraphUtil::IsTopRootEntityInWorld(TNotNull<const verse::entity*> Entity)
{
	if (!Entity->IsRootEntity() || !Entity->GetWorld())
	{
		return false;
	}
	
	const verse::entity* Parent = Entity->GetParentNative();
	if (!Parent)
	{
		return true;
	}
	
	if (Cast<verse::level_entity>(Entity))
	{
		const verse::simulation_entity* SimulationEntity = Cast<verse::simulation_entity>(Parent);
		if (SimulationEntity && !SimulationEntity->GetParentNative())
		{
			return true;
		}
	}

	return false;
}

void UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(TNotNull<verse::entity*> Entity, bool bSaveOwnedEntitiesAsExternalFiles)
{
#if WITH_EDITOR
	if (Entity->GetSaveOwnedEntitiesAsExternalFiles() != bSaveOwnedEntitiesAsExternalFiles)
	{
		Entity->Modify();
		Entity->MarkPackageDirty();

		FEditPropertyChain Chain;
		FBoolProperty* SaveOwnedEntitiesAsExternalFilesProperty = CastFieldChecked<FBoolProperty>(verse::entity::StaticClass()->FindPropertyByName(TEXT("bSaveOwnedEntitiesAsExternalFiles")));
		Chain.AddTail(SaveOwnedEntitiesAsExternalFilesProperty);
		Entity->PreEditChange(Chain);

		Entity->SetSaveOwnedEntitiesAsExternalFiles(bSaveOwnedEntitiesAsExternalFiles);

		if (bSaveOwnedEntitiesAsExternalFiles)
		{
			UE::EntityOverrideHelpers::CreateExternalPackages(Entity, true);
		}
		else
		{
			UE::EntityOverrideHelpers::RemoveExternalPackages(Entity, true);
		}

		FPropertyChangedEvent Event(SaveOwnedEntitiesAsExternalFilesProperty);
		FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
		ChangedChainEvent.ChangeType = EPropertyChangeType::ValueSet;
		Entity->PostEditChangeChainProperty(ChangedChainEvent);
	}
#else
	ensureMsgf(false,TEXT("UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles not available at runtime"));	
#endif // WITH_EDITOR
}

#if WITH_EDITOR
void UE::SceneGraphUtil::UpdateSelectionRenderData(TNotNull<verse::entity*> Entity)
{
	using namespace UE::Editor::DataStorage;

	// When setting the rendering state we need to take of three cases:
	// 1. An entity that is selected should be highlighted.
	// 2. An entity that is part of a prefab should be highlighted if its root is selected.
	// 3. An entity that is part of a prefab instance should be highlighted if its root is selected.
	
	bool bRenderSelected = false;
	if (!Entity->IsRootEntity())
	{
		const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		if (Storage && Compatibility)
		{
			auto IsSelected = [Storage, Compatibility](TNotNull<const verse::entity*> Entity)
				{
					RowHandle Row = Compatibility->FindRowWithCompatibleObjectExplicit(Entity);
					return Storage->HasColumns<FTypedElementSelectionColumn>(Row);
				};

			bRenderSelected = IsSelected(Entity); // Is the entity itself selected?
			if (!bRenderSelected && !IsPrefabRoot(Entity))
			{
				// Is any of its prefab roots selected?
				verse::entity* Current = Entity;
				do
				{
					Current = FindPrefabInstanceRootNested(Current);
					if (!Current)
					{
						break;
					}
					bRenderSelected = IsSelected(Current);
				} while (!bRenderSelected);

				if (!bRenderSelected)
				{
					// If we are part of a prefab archetype, we can try to find the CDO root.
					if (verse::entity* PrefabRoot = FindPrefabRoot(Entity))
					{
						bRenderSelected = IsSelected(PrefabRoot);
					}
				}
			}
		}
	}

	if (IsPrefabRoot(Entity) || IsPrefabRootNested(Entity))
	{
		// If we are the root of a prefab, we want to highlight all descendants.
		FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [bRenderSelected](TNotNull<verse::entity*> Entity)
			{
				SceneGraphUtilLocals::SetRenderDataSelected(Entity, bRenderSelected);
				return true;
			});
	}
	else
	{
		SceneGraphUtilLocals::SetRenderDataSelected(Entity, bRenderSelected);
	}
}
#endif

#undef LOCTEXT_NAMESPACE

