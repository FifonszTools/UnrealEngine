// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "PhysicsSceneComponent.h"

#include "Chaos/PhysicsObjectInterface.h"
#include "Containers/Array.h"
#include "Engine/HitResult.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "Entity.h"
#include "HAL/IConsoleManager.h"
#include "Logging/LogMacros.h"
#include "MeshEntityComponent.h"
#include "PhysicsEngine/PhysicsObjectExternalInterface.h"
#include "Collision/CollisionQuery.h"
#include "Physics/VersePhysicsScene.h"
#include "SimulationEntity.h"
#include "SpatialMath/Vector3.h"
#include "TransformEntityComponent.h"

#include "Component.gen.h"

#include "SceneGraph.physics_scene_component.gen.ipp"

DEFINE_LOG_CATEGORY_STATIC(LogPhysicsSceneComponent, Log, All);

namespace verse::SceneGraph
{
	TOptional<TNonNullPtr<physics_scene_component>> GetPhysicsSceneForEntity(TNonNullPtr<entity> InEntity)
	{
		physics_scene_component* PhysicsScene = physics_scene_component::GetForEntity(InEntity);
		return PhysicsScene ? TOptional<TNonNullPtr<physics_scene_component>>(PhysicsScene) : NullOpt;
	}

	void EmptyOverlapHitsGenerator(TArray<verse::overlap_hit>&)
	{
	}

	void EmptySweepHitsGenerator(TArray<verse::sweep_hit>&)
	{
	}
}

namespace verse
{
	PHYSICS_SCENE_COMPONENT_IMPL();

	namespace PhysicsSceneComponent::Private
	{
		static bool bLateRelease = true;

		static FAutoConsoleVariableRef CVarLateRelease(
			TEXT("SceneGraph.PhysicsSceneLateRelease"),
			bLateRelease,
			TEXT("Release an entity physics scene whose component missed its scene-removal notification, at world cleanup or when the component is destroyed, instead of asserting in the scene destructor."));
	}

	void physics_scene_component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(InThis, Collector);

		physics_scene_component* Component = (physics_scene_component*)InThis;
		if(Component != nullptr)
		{
			Component->QueryConvertor.AddReferencedObjects(Collector);

			if (Component->PhysicsScene.IsValid())
			{
				Component->PhysicsScene->AddReferencedObjects(Component, Collector);
			}
		}
	}

	physics_scene_component* physics_scene_component::GetForEntity(TNotNull<entity*> InEntity)
	{
		physics_scene_component* PhysicsScene = nullptr;

		if (simulation_entity* SimulationEntity = ASimulationEntity::GetSimulationEntity(InEntity))
		{
			if (SimulationEntity->HasAnyFlags(RF_ClassDefaultObject))
			{
				return nullptr;
			}

			PhysicsScene = SimulationEntity->GetComponentByType<physics_scene_component>();
			ensureMsgf(PhysicsScene, TEXT("simulation_entity did not have physics_scene_component. This may indicate a missing DefaultComponentClassNames .ini entry"));
		}

		return PhysicsScene;
	}

	physics_scene_component::physics_scene_component()
	{
	}

	physics_scene_component::~physics_scene_component()
	{
		ensureMsgf(!PhysicsScene.IsValid(), TEXT("physics_scene_component missing call to OnUninitializing. Perhaps GC'd while still registered?"));
	}

	void physics_scene_component::BeginDestroy()
	{
		FWorldDelegates::OnPostWorldCleanup.Remove(PostWorldCleanupHandle);
		PostWorldCleanupHandle.Reset();

		if (PhysicsScene.IsValid() && PhysicsSceneComponent::Private::bLateRelease)
		{
			UE_LOGF(LogPhysicsSceneComponent, Warning, "%ls is being destroyed while still in its scene; releasing its physics scene late", *GetPathName());
			PhysicsScene->ReleaseOnOwnerDestroy();
			PhysicsScene.Reset();
		}

		Super::BeginDestroy();
	}

	void physics_scene_component::OnInitializedInternal()
	{
		ensureMsgf(!PhysicsScene.IsValid(), TEXT("physics_scene_component already initialized"));

		Super::OnInitializedInternal();
	}

	void physics_scene_component::OnUninitializingInternal()
	{
		ensureMsgf(!PhysicsScene.IsValid(), TEXT("physics_scene_component missing call to OnRemovingFromScene. Perhaps GC'd while still registered?"));

		Super::OnUninitializingInternal();
	}

	FHitPlaceholders physics_scene_component::GetHitPlaceholders() const
	{
		return FHitPlaceholders{ DummyVolume, MeshPartCache };
	}

	ICollisionQueryActorConvertor* physics_scene_component::GetQueryConvertor()
	{
		return QueryConvertor.GetInterface();
	}

	void physics_scene_component::SetQueryConvertor(const TScriptInterface<ICollisionQueryActorConvertor>& InQueryConvertor)
	{
		QueryConvertor = InQueryConvertor;
		if (PhysicsScene.IsValid())
		{
			PhysicsScene->SetQueryConvertor(GetQueryConvertor());
		}
	}

	void physics_scene_component::OnAddedToSceneInternal()
	{
		Super::OnAddedToSceneInternal();

		if (ensure(!PhysicsScene.IsValid()))
		{
			PhysicsScene = MakeShared<FVersePhysicsScene>(GetWorld(), DummyVolume, MeshPartCache);

			// HACK: get a query converter from the simulation entity of our parent if we don't have
			//		 one. (this happens on clients under certain conditions.)
			//
			// TODO: the real fix should probably involve the client explicitly calling
			//		 ConfigureSimulationEntityForPhysics for replicated sim entities, mirroring what
			//		 the server does in FortSimulationLifetimeComponent
			if (!GetQueryConvertor())
			{
				if (entity* ParentEntity = GetEntity())
				{
					if (simulation_entity* OuterSim = ASimulationEntity::GetOuterSimulationEntity(ParentEntity))
					{
						if (physics_scene_component* ParentPhysScene = OuterSim->GetComponentByType<physics_scene_component>())
						{
							if (ICollisionQueryActorConvertor* ParentConvertor = ParentPhysScene->GetQueryConvertor())
							{
								QueryConvertor = ParentPhysScene->QueryConvertor;
							}
						}
					}
				}
			}

			PhysicsScene->SetQueryConvertor(GetQueryConvertor());

			PhysicsScene->OnAddedToScene();

			PostWorldCleanupHandle = FWorldDelegates::OnPostWorldCleanup.AddUObject(this, &physics_scene_component::OnPostWorldCleanup);
		}
	}

	void physics_scene_component::OnRemovingFromSceneInternal()
	{
		// Already released when the world was cleaned up before this notification arrived
		if (PhysicsScene.IsValid())
		{
			ReleasePhysicsScene();
		}

		Super::OnRemovingFromSceneInternal();
	}

	void physics_scene_component::ReleasePhysicsScene()
	{
		FWorldDelegates::OnPostWorldCleanup.Remove(PostWorldCleanupHandle);
		PostWorldCleanupHandle.Reset();

		PhysicsScene->OnRemovingFromScene();
		PhysicsScene.Reset();
	}

	void physics_scene_component::OnPostWorldCleanup(UWorld* InWorld, bool bSessionEnded, bool bCleanupResources)
	{
		// Releases the scene when no removal notification reached this component before its world was cleaned up.
		if (!bCleanupResources || !PhysicsScene.IsValid() || PhysicsScene->GetWorld() != InWorld || !PhysicsSceneComponent::Private::bLateRelease)
		{
			return;
		}

		UE_LOGF(LogPhysicsSceneComponent, Warning, "%ls missed its scene-removal notification before %ls was cleaned up; releasing its physics scene late", *GetPathName(), *InWorld->GetName());
		ReleasePhysicsScene();
	}

#if WITH_EDITOR
	void physics_scene_component::OnTearDownForReInstantiation(TNotNull<UWorld*> InWorld)
	{
		if (PhysicsScene.IsValid())
		{
			PhysicsScene->OnTearDownForReInstantiation();
		}

		Super::OnTearDownForReInstantiation(InWorld);
	}
#endif

	void physics_scene_component::FindShapeOverlaps(TNonNullPtr<verse::collision_volume> QueryShape, FVTransform const& QueryTransform, TArray<verse::overlap_hit>& OutHits) const
	{
		// OutHits is pure output (not in-out) and must be initialized.
		// NOTE: When called from a verse loop, the output array is reused and not emptied
		OutHits.Reset();

		if (!PhysicsScene.IsValid())
		{
			return;
		}

		FOverlapHitFunctor HitCollector =
			[&OutHits](const overlap_hit& Hit)
			{
				OutHits.Add(Hit);
			};

		PhysicsScene->OverlapShape(QueryShape, VerseSpatialMath::GetFTransform(QueryTransform), HitCollector);
	}

	void physics_scene_component::FindShapeOverlapsPredicts(TNonNullPtr<verse::collision_volume> QueryShape, FVTransform const& QueryTransform, TArray<verse::overlap_hit>& OutHits) const
	{
		FindShapeOverlaps(QueryShape, QueryTransform, OutHits);
	}

	void physics_scene_component::FindShapeSweepHits(TNonNullPtr<verse::collision_volume> QueryShape, FVTransform const& QueryTransform, FVVector3 const& QueryTraceVector, TArray<verse::sweep_hit>& OutHits) const
	{
		// OutHits is pure output (not in-out) and must be initialized.
		// NOTE: When called from a verse loop, the output array is reused and not emptied
		OutHits.Reset();

		if (!PhysicsScene.IsValid())
		{
			return;
		}

		FSweepHitFunctor HitCollector =
			[&OutHits](const sweep_hit& Hit)
			{
				OutHits.Add(Hit);
			};

		PhysicsScene->TraceShape(QueryShape, VerseSpatialMath::GetFTransform(QueryTransform), VerseSpatialMath::ToFVector(QueryTraceVector), HitCollector);
	}

	void physics_scene_component::FindShapeSweepHitsPredicts(TNonNullPtr<verse::collision_volume> QueryShape, FVTransform const& QueryTransform, FVVector3 const& QueryTraceVector, TArray<verse::sweep_hit>& OutHits) const
	{
		FindShapeSweepHits(QueryShape, QueryTransform, QueryTraceVector, OutHits);
	}

	void physics_scene_component::FindEntityOverlaps(TNonNullPtr<verse::entity> QueryEntity, FVTransform const& QueryTransform, TArray<verse::overlap_hit>& OutHits) const
	{
		// OutHits is pure output (not in-out) and must be initialized.
		// NOTE: When called from a verse loop, the output array is reused and not emptied
		OutHits.Reset();

		if (!PhysicsScene.IsValid())
		{
			return;
		}

		if (transform_component* QueryTransformComponent = QueryEntity->GetComponentByType<transform_component>())
		{
			if (mesh_component* QueryComponent = QueryEntity->GetComponentByType<mesh_component>())
			{
				FOverlapHitFunctor HitCollector =
					[&OutHits](const overlap_hit& Hit)
					{
						OutHits.Emplace(Hit);
					};

				PhysicsScene->OverlapRigidBody(QueryComponent->GetVerseRigidBody(), VerseSpatialMath::GetFTransform(QueryTransform), QueryTransformComponent->GetGlobalFTransform(), HitCollector);
			}
		}
	}

	void physics_scene_component::FindEntityOverlapsPredicts(TNonNullPtr<verse::entity> QueryEntity, FVTransform const& QueryTransform, TArray<verse::overlap_hit>& OutHits) const
	{
		FindEntityOverlaps(QueryEntity, QueryTransform, OutHits);
	}

	void physics_scene_component::FindEntitySweepHits(TNonNullPtr<verse::entity> QueryEntity, FVTransform const& QueryTransform, FVVector3 const& QueryTraceVector, TArray<verse::sweep_hit>& OutHits) const
	{
		// OutHits is pure output (not in-out) and must be initialized.
		// NOTE: When called from a verse loop, the output array is reused and not emptied
		OutHits.Reset();

		if (transform_component* QueryTransformComponent = QueryEntity->GetComponentByType<transform_component>())
		{
			if (mesh_component* QueryComponent = QueryEntity->GetComponentByType<mesh_component>())
			{
				FSweepHitFunctor HitCollector =
					[&OutHits](const sweep_hit& Hit)
					{
						OutHits.Emplace(Hit);
					};

				PhysicsScene->TraceRigidBody(QueryComponent->GetVerseRigidBody(), VerseSpatialMath::GetFTransform(QueryTransform), VerseSpatialMath::ToFVector(QueryTraceVector), QueryTransformComponent->GetGlobalFTransform(), HitCollector);
			}
		}
	}

}
