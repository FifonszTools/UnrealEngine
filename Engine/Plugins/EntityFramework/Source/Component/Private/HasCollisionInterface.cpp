// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HasCollisionInterface.h"

#include "Component.gen.h"
#include "SceneGraph.has_collision.gen.ipp"
#include "SceneGraph.has_collision_impl.gen.ipp"

#include "AutoRTFM.h"
#include "Chaos/ChaosEngineInterface.h"
#include "Chaos/PhysicalMaterials.h"
#include "Engine/EngineTypes.h"
#include "Engine/OverlapResult.h"
#include "EventsData.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "Listenable.h"
#include "MeshEntityComponent.h"
#include "MeshPart.h"
#include "MeshPartPhysicsAssociation.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsObjectExternalInterface.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "SceneGraphNetAPI.h"
#include "Collision/CollisionMaterial.h"
#include "Collision/CollisionChannel.h"
#include "Collision/CollisionVolume.h"
#include "Physics/VerseRigidBody.h"
#include "Physics/VersePhysicsScene.h"
#include "VerseEvent.h"

namespace verse
{
	HAS_COLLISION_IMPL_IMPL();

	bool has_collision_impl::IsInitialized() const
	{
		return ensure(Owner.Get().IsInitialized() && Owner->Owner.Get().IsInitialized()) && bInitialized;
	}

	void has_collision_impl::OnInitializedInternal()
	{
		bInitialized = true;

		// Mark ourself as a replicated object
		mesh_component* MeshComponent = Owner->Owner;
		if (TVal<TNonNullPtr<entity>> Entity = MeshComponent->Entity)
		{
			UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(MeshComponent, this);
		}

		// Create physics callbacks with underlying bodies
		// NOTE: Actually just one callback with one underlying body... more detail on why below...
		for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(Owner))
		{
			if (FVerseRigidBody* Body = PerRigidBody.RigidBody)
			{
				TWeakObjectPtr ThisWeak = MakeWeakObjectPtr(this);
				Body->AddOnCollisionCallback([ThisWeak](FVerseRigidBody* RigidBody, const Chaos::FCollisionEventData& CollisionEventData)
					{
						if (TStrongObjectPtr<has_collision_impl> ThisStrong = ThisWeak.Pin())
						{
							ThisStrong->OnCollisionCallback(RigidBody, CollisionEventData);
						}
					});

				// NOTE: Every object callback gets called every frame - we only need one per part, so
				// we hook into the first body callback that we have.
				//
				// TODO: Once we have proper "exit" callbacks from Chaos, we can fix this. The changes
				// we'll need to make are to have a callback per-body, and we'll be able to stop tracking
				// the list of parts and components we're touching.
				break;
			}
		}
	
		if (bPendingIsCollidableRep)
		{
			bPendingIsCollidableRep = false;
			OnRep_IsCollidableInternal();
		}

		if (bPendingCollisionMaterialRep)
		{
			bPendingCollisionMaterialRep = false;
			OnRep_CollisionMaterialInternal();
		}
	}

	void has_collision_impl::OnBeginSimulationInternal()
	{
		// With SceneGraph.Mass.BodyInstancesInitialization.Enabled, Mass creates the physics body in a later phase of this frame.
		// The material snapshot reads the shapes, so the begin-simulation state waits for the last body to get its physics body:
		// the owning mesh_part calls OnNoPhysicsBodyPending then.
		bBeginSimulationStateApplied = false;
		if (IsInitialized() && Owner->IsPhysicsBodyPending())
		{
			return;
		}

		ApplyBeginSimulationState();
	}

	void has_collision_impl::OnNoPhysicsBodyPending()
	{
		if (!bBeginSimulationStateApplied)
		{
			ApplyBeginSimulationState();
			return;
		}
		ReplayPendingPhysicsActorWrites();
	}

	// BH-RULE: ReplayPendingPhysicsActorWrites replays pending-flagged writes only; a body re-created in simulation starts from the default material.
	void has_collision_impl::ReplayPendingPhysicsActorWrites()
	{
		// Safe in closed: physics scene lock is FPhysSceneLockTransactionallySafe (Engine/Source/Runtime/Experimental/Chaos/Public/Framework/Threading.h)
		if (bPendingCollisionMaterialPhysicsActor)
		{
			bPendingCollisionMaterialPhysicsActor = false;
			OnRep_CollisionMaterialInternal();
		}
	}

	void has_collision_impl::ApplyBeginSimulationState()
	{
		bBeginSimulationStateApplied = true;

		// The physics actor should be valid by now, so we need to set some values before the gets.
		ReplayPendingPhysicsActorWrites();

		IsCollidableInternal.Set(GetCollidableImpl(), this);

		// Still pending here means the replay above found no physics actor. The creator's material stays where the part
		// replays it on the body it gets next; elsewhere the default replaces it, as before.
		if (!bPendingCollisionMaterialPhysicsActor || !Owner->ReplaysPendingPhysicsWrites())
		{
			collision_material CollisionMaterial;
			GetCollisionMaterialImpl(CollisionMaterial);
			CollisionMaterialInternal.Set(CollisionMaterial, this);
		}

		// BH-RULE: Overlap polling is registered at begin simulation for every part, collidable or not; FindOverlaps does nothing without listeners.
		// TODO: Only do this if overlaps enabled. To make that change, we'll need callbacks to know when
		// the overlap setting has changed so we can unregister or re-register.
		// OnRep_IsCollidableInternal may have registered it already, before simulation began or while the physics body was
		// pending in Mass; a second registration would leak the first, which OnEndSimulationInternal never unregisters.
		if (!OverlapUpdateConnector.IsConnected()) // -BH
		{
			OverlapUpdateConnector = FExecutionManager::Get().RegisterObject(this, &has_collision_impl::FindOverlaps, FUpdateDependencies());
		}
	}

	void has_collision_impl::OnEndSimulationInternal()
	{
		bBeginSimulationStateApplied = false;
		FExecutionManager::Get().Unregister(OverlapUpdateConnector);
		ResetTrackedContacts();
	}

	bool has_collision_impl::IsSupportedForNetworking() const
	{
		return true;
	}

	void has_collision_impl::FindOverlaps(float)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(has_collision_impl::FindOverlaps);

		using namespace Chaos;

		TNotNull<subscribable_event_intrnl*> OverlapEnteredEvent = CastChecked<subscribable_event_intrnl>(OverlapEnteredEventImpl.Get().GetObject().Get());
		TNotNull<subscribable_event_intrnl*> OverlapExitedEvent = CastChecked<subscribable_event_intrnl>(OverlapExitedEventImpl.Get().GetObject().Get());

		// Avoid doing any scene queries if there are no listeners
		if (!OverlapEnteredEvent->HasListeners() && !OverlapExitedEvent->HasListeners())
		{
			OldOverlaps.Empty();
			return;
		}

		// Collect new overlaps since the last call to this function.
		//
		// NOTE: This section is just inside a lambda rather than a scope so that we can "early exit"
		// with "return", without creating too many embedded scopes.
		TMap<mesh_part_handle_data, overlap_hit, FDefaultSetAllocator, TMeshPartHandleDataIdentityKeyFuncs<overlap_hit>> NewOverlaps;
		NewOverlaps.Reserve(OldOverlaps.Num());
		[&]()
		{
			if (!IsInitialized())
			{
				return;
			}

			mesh_part* MeshPart = Owner;
			mesh_component* MeshComponent = MeshPart->Owner;

			// TODO: Note this won't make sense anymore with multi-body
			// We're going to use this rigid body to get the scene and extract the trace channel
			FVerseRigidBody* BaseRigidBody = MeshComponent->GetVerseRigidBody();
			if (!BaseRigidBody)
			{
				return;
			}

			FVersePhysicsScene* Scene = BaseRigidBody->GetPhysicsScene();
			if (!Scene)
			{
				return;
			}

			// I'm not sure if this HAS to be non-null
			ICollisionQueryActorConvertor* QueryConverter = Scene->GetQueryConvertor();
			const FHitPlaceholders HitPlaceholders = Scene->GetHitPlaceholders();

			UWorld* World = MeshComponent->GetWorld();
			if (!World)
			{
				return;
			}

			// Flush pending scene-graph transform pushes so the query sees moves made earlier this frame
			UWorldExecutionSubsystem::FlushPhysicsTransforms(World);

			//
			// NOTE: The following is adapted from FVersePhysicsScene::OverlapRigidBody,
			// with changes which allow it to use specific shapes from various bodies
			//
			// It should probably be a function in that class, but I didn't want to directly
			// expose chaos shape proxies to that public api just yet.
			//

			// TODO: Use ImplicitObject and go straight to Chaos query API

			// For each body in the mesh part...
			for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(MeshPart))
			{
				FVerseRigidBody* Body = PerRigidBody.RigidBody;
				if (!Body)
				{
					continue;
				}

				// A body with collision disabled still exists so that it can be simulated, but its shapes take part in
				// no queries
				if (Body->GetCollisionEnabled() == ECollisionEnabled::NoCollision)
				{
					continue;
				}

				// Get the physics object(s) for this body... really there's just one. the api limits you to plural.
				TArray<Chaos::FPhysicsObject*> PhysicsObjects = Body->GetAllPhysicsObjects();

				// There should exactly one physics object
				if (PhysicsObjects.Num() == 0)
				{
					continue;
				}

				FLockedReadPhysicsObjectExternalInterface Interface = FPhysicsObjectExternalInterface::LockRead(PhysicsObjects);
				Chaos::FPhysicsObject* PhysicsObject = PhysicsObjects[0];

				// TODO: we need to get the trace channel and responses per shape when supported
				const ECollisionChannel TraceChannel = Body->GetCollisionChannel();
				FCollisionQueryParams QueryParams;
				QueryParams.bFindInitialOverlaps = true;
				QueryParams.bIgnoreBlocks = false;
				QueryParams.bIgnoreTouches = false;
				QueryParams.bTraceComplex = false;
				QueryParams.bReturnPhysicalMaterial = true;
				QueryParams.IgnoreMask = 0;
				QueryParams.TraceTag = NAME_None;

				FCollisionResponseParams ResponseParams = Body->GetCollisionResponseToChannels();

				FCollisionObjectQueryParams ObjectParams = FCollisionObjectQueryParams::DefaultObjectQueryParam;
				AddIgnoreActorsToQueryParamsFromShapes(Interface->GetAllThreadShapes(PhysicsObjects), QueryParams);

				// Build list of relevant shapes for this body
				TArray<Chaos::FShapeInstanceProxy*> Shapes = Interface->GetAllThreadShapes({ &PhysicsObject, 1 });
				if (!PerRigidBody.ShapeIndices)
				{
					continue;
				}
				for (int32 ShapeIndex : *PerRigidBody.ShapeIndices)
				{
					if (!Shapes.IsValidIndex(ShapeIndex))
					{
						continue;
					}

					Chaos::FShapeInstanceProxy* Shape = Shapes[ShapeIndex];
					if (!Shape)
					{
						continue;
					}

					// Assume objects in the same component are not intended to be swept against each other
					const FTransform ComponentToQuery = MeshComponent->GetTransform();
					FTransform WorldToComponent = MeshComponent->GetTransform();
					WorldToComponent.SetScale3D(FVector::One());
					WorldToComponent = WorldToComponent.Inverse();

					const FTransform ObjectToWorld = Interface->GetTransform(PhysicsObject);
					const FTransform ObjectToQuery = ComponentToQuery * WorldToComponent * ObjectToWorld;

					if (!Shape->GetQueryEnabled())
					{
						continue;
					}

					FPhysicsShapeHandle ShapeRef{ Shape, nullptr };
					FPhysicsGeometryCollection GeomCollection = FPhysicsInterface::GetGeometryCollection(ShapeRef);
					if (!ShapeRef.GetGeometry().IsConvex())
					{
						continue;	//we skip complex shapes - should this respect ComplexAsSimple?
					}

					TArray<FOverlapResult> ShapeHits;
					FPhysicsInterface::GeomOverlapMulti(World, GeomCollection, ObjectToQuery.GetLocation(), ObjectToQuery.GetRotation(), ShapeHits, TraceChannel, QueryParams, ResponseParams, ObjectParams);

					for (const FOverlapResult& ShapeHit : ShapeHits)
					{
						// MeshPart is the source mesh_part. Target data comes back per hit to key the enter/exit diff.
						TArray<mesh_part_handle_data, TInlineAllocator<2>> HitTargetMeshPartHandleData;
						TArray<overlap_hit, TInlineAllocator<2>> ShapeOverlapHits = FromFOverlapResult(ShapeHit, MeshComponent, MeshPart, ComponentToQuery, QueryConverter, HitPlaceholders, &HitTargetMeshPartHandleData);

						for (int32 HitIndex = 0; HitIndex < ShapeOverlapHits.Num(); ++HitIndex)
						{
							overlap_hit& OverlapHit = ShapeOverlapHits[HitIndex];
							if (!OverlapHit.TargetComponent.IsInitialized())
							{
								continue;
							}

							mesh_part_handle_data TargetMeshPartHandleData;
							if (HitTargetMeshPartHandleData.IsValidIndex(HitIndex))
							{
								TargetMeshPartHandleData = HitTargetMeshPartHandleData[HitIndex];
							}

							NewOverlaps.Add(TargetMeshPartHandleData, OverlapHit);
						}
					}
				}
			}
		}();

		// Ok! Now that we've got our hits for this frame, trigger callbacks based on what changed,
		// exactly how the rigid_body::GenerateOverlapEvents does it for whole-body overlap detection.

		// Signalling from here on, so a listener disabling collision defers its reset instead of
		// clearing OldOverlaps underneath us. Set and cleared plainly rather than with a scope guard
		// because there is no early return between here and the clear below.
		bSignallingContacts = true;

		// The identity is only a tracking key, so it is dropped again when handing hits to Verse.
		if (OverlapExitedEvent->HasListeners())
		{
			TArray<overlap_hit> EndedOverlaps;
			for (const TPair<mesh_part_handle_data, overlap_hit>& OldOverlap : OldOverlaps)
			{
				if (!NewOverlaps.Contains(OldOverlap.Key))
				{
					EndedOverlaps.Add(OldOverlap.Value);
				}
			}
			if (!EndedOverlaps.IsEmpty())
			{
				OverlapExitedEvent->Signal(FVerseValue(EndedOverlaps));
			}
		}

		if (OverlapEnteredEvent->HasListeners())
		{
			TArray<overlap_hit> StartedOverlaps;
			for (const TPair<mesh_part_handle_data, overlap_hit>& NewOverlap : NewOverlaps)
			{
				if (!OldOverlaps.Contains(NewOverlap.Key))
				{
					StartedOverlaps.Add(NewOverlap.Value);
				}
			}
			if (!StartedOverlaps.IsEmpty())
			{
				OverlapEnteredEvent->Signal(FVerseValue(StartedOverlaps));
			}
		}

		Swap(OldOverlaps, NewOverlaps);

		// Applied after the swap so that this frame's entries are dropped too. A listener that turned
		// collision off also unregistered this update, so nothing would ever retire them and
		// AddReferencedObjects would keep them rooted for the lifetime of this object.
		bSignallingContacts = false;
		if (bResetTrackedContactsPending)
		{
			ResetTrackedContacts();
		}
	}

	// Returns true if any shape in any body is physically collidable
	bool has_collision_impl::GetCollidableImpl() const
	{
		for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(Owner))
		{
			if (const FVerseRigidBody* Body = PerRigidBody.RigidBody)
			{
				if (const UBodySetup* BodySetup = Body->GetBodySetup())
				{
					const int32 ElementCount = BodySetup->AggGeom.GetElementCount();
					if (!PerRigidBody.ShapeIndices)
					{
						continue;
					}
					for (const int32 ShapeIndex : *PerRigidBody.ShapeIndices)
					{
						if (0 <= ShapeIndex && ShapeIndex < ElementCount)
						{
							const FBodyInstance& BodyInst = Body->GetBodyInstance();
							if (BodyInst.GetBodySetup() && CollisionEnabledHasPhysics(BodyInst.GetShapeCollisionEnabled(ShapeIndex)))
							{
								return true;
							}
						}
					}
				}
			}
		}

		return false;
	}

	// Sets the physical collidability of every shape of every body
	void has_collision_impl::SetCollidableImpl(bool In)
	{
		IsCollidableInternal.Set(In, this);
		OnRep_IsCollidableInternal();
	}

	void has_collision_impl::OnRep_IsCollidableInternal()
	{
		if (!IsInitialized())
		{
			bPendingIsCollidableRep = true;
			return;
		}

		for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(Owner))
		{
			if (FVerseRigidBody* Body = PerRigidBody.RigidBody)
			{
				if (const UBodySetup* BodySetup = Body->GetBodySetup())
				{
					const int32 ElementCount = BodySetup->AggGeom.GetElementCount();
					if (!PerRigidBody.ShapeIndices)
					{
						continue;
					}
					for (const int32 ShapeIndex : *PerRigidBody.ShapeIndices)
					{
						if (0 <= ShapeIndex && ShapeIndex < ElementCount)
						{
							FBodyInstance& BodyInst = Body->GetBodyInstance();
							if (BodyInst.GetBodySetup())
							{
								ECollisionEnabled::Type OldEnum = BodyInst.GetShapeCollisionEnabled(ShapeIndex);
								bool bQuery, bPhysics, bProbe;
								CollisionEnabledToFlags(OldEnum, bQuery, bPhysics, bProbe);
								BodyInst.SetShapeCollisionEnabled(ShapeIndex, CollisionEnabledFromFlags(bQuery, IsCollidableInternal.Get(), bProbe));
							}
						}
					}
				}
			}
		}

		// Update overlap connector based on collision setting
		if (IsCollidableInternal.Get() && !OverlapUpdateConnector.IsConnected())
		{
			OverlapUpdateConnector = FExecutionManager::Get().RegisterObject(this, &has_collision_impl::FindOverlaps, FUpdateDependencies());
		}
		else if (OverlapUpdateConnector.IsConnected() && !IsCollidableInternal.Get())
		{
			FExecutionManager::Get().Unregister(OverlapUpdateConnector);
			ResetTrackedContacts();
		}
	}

	void has_collision_impl::GetCollisionMaterialImpl(collision_material& Out) const
	{
		static const Chaos::FChaosPhysicsMaterial DefaultPhysicalMaterial;
		Out.InitFromChaosMaterial(DefaultPhysicalMaterial);
		
		InitCollisionMaterialFromChaosMaterial(Owner, Out);
	}

	void has_collision_impl::InitCollisionMaterialFromChaosMaterial(TObjectPtr<mesh_part> Owner, IVerseCollisionMaterial& Out)
	{
		if (IsValid(Owner) == false)
		{
			return;
		}

		// Try to populate the material with real data
		for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(Owner))
		{
			if (const FVerseRigidBody* Body = PerRigidBody.RigidBody)
			{
				FPhysicsCommand::ExecuteRead(Body->GetBodyInstance().GetPhysicsActor(), [&Out, &PerRigidBody, &Body](const FPhysicsActorHandle& Actor)
					{
						if (const UBodySetup* BodySetup = Body->GetBodySetup())
						{
							const int32 ElementCount = BodySetup->AggGeom.GetElementCount();
							if (!PerRigidBody.ShapeIndices)
							{
								return;
							}
							for (const int32 ShapeIndex : *PerRigidBody.ShapeIndices)
							{
								if (0 <= ShapeIndex && ShapeIndex < ElementCount)
								{
									const Chaos::FRigidBodyHandle_External& ChaosBody = Body->GetBodyInstance().GetPhysicsActor()->GetGameThreadAPI();
									const Chaos::FShapesArray& ShapesArray = ChaosBody.ShapesArray();
									if (ShapesArray.IsValidIndex(ShapeIndex))
									{
										if (const Chaos::FPerShapeData* PerShapeData = ShapesArray[ShapeIndex].Get())
										{
											const Chaos::FMaterialHandle& MaterialHandle = PerShapeData->GetMaterial(0);
											if (const Chaos::FChaosPhysicsMaterial* Material = MaterialHandle.Get())
											{
												Out.InitFromChaosMaterial(*Material);
											}
										}
									}
								}
							}
						}
					});
			}
		}
	}

	void has_collision_impl::SetCollisionMaterialImpl(collision_material const& In)
	{
		CollisionMaterialInternal.Set(In, this);
		OnRep_CollisionMaterialInternal();
	}

	void has_collision_impl::OnRep_CollisionMaterialInternal()
	{
		if (!IsInitialized())
		{
			bPendingCollisionMaterialRep = true;
			return;
		}

		for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(Owner))
		{
			if (FVerseRigidBody* Body = PerRigidBody.RigidBody)
			{
				Chaos::FSingleParticlePhysicsProxy* Proxy = Body->GetBodyInstance().GetPhysicsActor();
				if (Proxy == nullptr)
				{
					bPendingCollisionMaterialPhysicsActor = true;
					return;
				}
			}
		}

		ApplyChaosMaterialHandleToShapes(Owner, ChaosMaterialHandle, CollisionMaterialInternal.Get());
	}

	void has_collision_impl::ApplyChaosMaterialHandleToShapes(TObjectPtr<mesh_part> Owner, TUniquePtr<Chaos::FMaterialHandle>& ChaosMaterialHandle, const IVerseCollisionMaterial& CollisionMaterial)
	{
		if (IsValid(Owner) == false)
		{
			return;
		}

		// Assume we need to create a new material
		// Note: This assumption will change with the "Find a scheme for sharing materials between identical instances" TODO on ChaosMaterialHandle
		if (!ChaosMaterialHandle)
		{
			ChaosMaterialHandle = MakeUnique<Chaos::FMaterialHandle>(Chaos::FPhysicalMaterialManager::Get().Create());
		}

		bool bAppliedInitialCopy = false;

		// Apply to all associated shapes
		if (Chaos::FChaosPhysicsMaterial* HandleMaterial = ChaosMaterialHandle->Get())
		{
			for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(Owner))
			{
				if (FVerseRigidBody* Body = PerRigidBody.RigidBody)
				{
					FPhysicsCommand::ExecuteWrite(Body->GetBodyInstance().GetPhysicsActor(), [&](const FPhysicsActorHandle& Actor)
						{
							if (const UBodySetup* BodySetup = Body->GetBodySetup())
							{
								const int32 ElementCount = BodySetup->AggGeom.GetElementCount();
								if (!PerRigidBody.ShapeIndices)
								{
									return;
								}
								for (const int32 ShapeIndex : *PerRigidBody.ShapeIndices)
								{
									if (0 <= ShapeIndex && ShapeIndex < ElementCount)
									{
										const Chaos::FRigidBodyHandle_External& ChaosBody = Body->GetBodyInstance().GetPhysicsActor()->GetGameThreadAPI();
										const Chaos::FShapesArray& ShapesArray = ChaosBody.ShapesArray();
										if (ShapesArray.IsValidIndex(ShapeIndex))
										{
											if (Chaos::FPerShapeData* PerShapeData = ShapesArray[ShapeIndex].Get())
											{
												if (!bAppliedInitialCopy)
												{
													// Copy existing values. This is because there may be values that are not visible to Verse <public> than should remain (Verse::ue_collision_material)
													const Chaos::FMaterialHandle& ExistingMaterialHandle = PerShapeData->GetMaterial(0);

													*HandleMaterial = *ExistingMaterialHandle.Get();
													CollisionMaterial.WriteToChaosMaterial(*HandleMaterial);
													Chaos::FPhysicalMaterialManager::Get().UpdateMaterial(*ChaosMaterialHandle);

													bAppliedInitialCopy = true;
												}

												CollisionMaterial.WriteToChaosMaterial(*HandleMaterial);
												PerShapeData->SetMaterial(*ChaosMaterialHandle);
											}
										}
									}
								}
							}
						});
				}
			}
		}
	}

	// This collision callback happens once per frame, every time there is ANY collision data
	// received from the solver, even if it's empty. Not amazing, but that's how it be right now.
	void has_collision_impl::OnCollisionCallback(FVerseRigidBody* RigidBody, const Chaos::FCollisionEventData& CollisionEventData)
	{
		// Get the subscribable event ptrs
		subscribable_event_intrnl& CollisionEnteredEventSubscribable = *Cast<subscribable_event_intrnl>(CollisionEnteredEventImpl.Get().GetObject().Get());
		subscribable_event_intrnl& CollisionEventSubscribable = *Cast<subscribable_event_intrnl>(CollisionEventImpl.Get().GetObject().Get());
		subscribable_event_intrnl& CollisionExitedEventSubscribable = *Cast<subscribable_event_intrnl>(CollisionExitedEventImpl.Get().GetObject().Get());

		// Skip the per-frame collision rebuild and signal pass when no Verse code is
		// listening. Drop prior state, and have the next callback that does have listeners prime
		// itself from whatever is touching then, so a new subscriber does not get an "enter" for a
		// contact that already existed - see bPrimeCollisionStateOnNextCallback.
		if (!CollisionEnteredEventSubscribable.HasListeners() &&
			!CollisionEventSubscribable.HasListeners() &&
			!CollisionExitedEventSubscribable.HasListeners())
		{
			// CurrCollisions too: it is otherwise only cleared at the top of UpdateCurrCollisions,
			// which this path skips, so last frame's contacts would stay tracked - and rooted by
			// AddReferencedObjects - until some later frame that has listeners again.
			PrevCollisions.Reset();
			CurrCollisions.Reset();
			bPrimeCollisionStateOnNextCallback = true;
			return;
		}

		// Only the exits are built from here. A missing scene leaves the cache null, so those hits just
		// build their own handles.
		const FVersePhysicsScene* CallbackPhysicsScene = (RigidBody != nullptr) ? RigidBody->GetPhysicsScene() : nullptr;
		const FHitPlaceholders HitPlaceholders = (CallbackPhysicsScene != nullptr) ? CallbackPhysicsScene->GetHitPlaceholders() : FHitPlaceholders{};

		// Get lists of currently touching components and parts
		UpdateCurrCollisions(CollisionEventData);

		// If we just subscribed, PrevCollisions is empty. To avoid "PrevCollisions = empty, CurrCollisions = not empty -> We
		// just entered!", we have to defer a frame, as we don't have a way to ask "go back in time, were we colliding with
		// anything?" to fill PrevCollisions. Fill PrevCollisions with what information we know (CurrCollisions) and wait until next frame.
		if (bPrimeCollisionStateOnNextCallback)
		{
			bPrimeCollisionStateOnNextCallback = false;
			Swap(PrevCollisions, CurrCollisions);

			// Nobody signalled these hits, and AddReferencedObjects does not report them, so they must
			// not outlive the frame that built them - same reason as the loop after the signalling
			// passes below. Only the target identity is needed next frame.
			for (TPair<FCollisionTargetId, FCollision>& PrevCollision : PrevCollisions)
			{
				for (TPair<TObjectPtr<mesh_part>, FPartCollision>& PrevPartHits : PrevCollision.Value.MeshPartHits)
				{
					PrevPartHits.Value.Hits.Reset();
				}
			}

			// If we still have anything to track, ask the scene to re-dispatch us next frame
			// so we can fire exit events even if no collisions involve us next frame.
			if (PrevCollisions.Num() > 0 && RigidBody != nullptr)
			{
				RigidBody->NotifyHadContactThisFrame();
			}
			return;
		}

		// Signalling from here on. The loops below hold an iterator into CurrCollisions and a raw
		// FCollision* into PrevCollisions across their Signal calls, so a listener reaching
		// ResetTrackedContacts has to defer - see bSignallingContacts. Set and cleared plainly rather
		// than with a scope guard because there is no early return between here and the clear below.
		bSignallingContacts = true;

		// Run new and continuing contact callbacks
		for (TPair<FCollisionTargetId, FCollision> CurrCollision : CurrCollisions)
		{
			if (FCollision* PrevCollision = PrevCollisions.Find(CurrCollision.Key))
			{

				/*
					Thought experiment:

						// Say you've got this data:
						PrevCollision { Component A, Part A0, Part A1 }
						CurrCollision { Component A, Part A1, Part A2 }

						// Then you want to trigger these events:
						CollisionExited(Component A, Part A0)
						CollisionContinued(Component A, Part A1)
						CollisionEntered(Component A Part A2)


					Process:

						for Part in CurrCollision.Parts:
							if PrevCollision.Parts.Contains(Part):
								CollisionContinued(Part)
								PrevCollision.Parts.Remove(Part)
							else:
								EnteredCollision(Part)
						for Part in PrevCollision.Parts:
							ExitedCollision(Part)

					The null key - hits that map to no mesh_part - is just another part here, so it
					enters, continues and exits like every other one.
				*/

				for (const TPair<TObjectPtr<mesh_part>, FPartCollision>& CurrPartHits : CurrCollision.Value.MeshPartHits)
				{
					if (PrevCollision->MeshPartHits.Contains(CurrPartHits.Key))
					{
						CollisionEventSubscribable.Signal(FVerseValue(CurrPartHits.Value.Hits)); // TODO: Only send hits for Part

						// Remove the part from the prev collision - because we'll trigger "exited" events for all
						// elements that remain.
						PrevCollision->MeshPartHits.Remove(CurrPartHits.Key);
					}
					else
					{
						CollisionEnteredEventSubscribable.Signal(FVerseValue(CurrPartHits.Value.Hits)); // TODO Only send hits for Part
					}
				}

				SignalCollisionExits(CollisionExitedEventSubscribable, CurrCollision.Key, *PrevCollision, HitPlaceholders);

				// In the next phase we'll loop over all prev collisions checking for presence
				// in the curr collisions list. Rather than actually performing the check in the
				// next loop we can remove all elements that are present in both, which should
				// leave only the elements which we've just lost contact with.
				PrevCollisions.Remove(CurrCollision.Key);
			}
			else
			{
				// Run callback for new collisions
				for (const TPair<TObjectPtr<mesh_part>, FPartCollision>& CurrPartHits : CurrCollision.Value.MeshPartHits)
				{
					CollisionEnteredEventSubscribable.Signal(FVerseValue(CurrPartHits.Value.Hits)); // TODO: only send hits from Part
				}
			}
		}

		// Run lost contact callbacks.
		//
		// NOTE: Since we removed all elements which appeared in both sets, we are guaranteed that
		// any elements that remain in the prev set will be "lost" contacts.
		//
		// A sleeping pair produces no collision data, so a contact whose bodies are both still the ones that
		// entered is kept while either sleeps, as FVerseCollisionEventDispatcher does. It exits once either
		// body is gone or replaced, or once both are awake and apart. A target left asleep by a teleport or a
		// filter change exits when it wakes.
		const bool bOwnBodySleeping = (RigidBody != nullptr) && RigidBody->IsSleeping();
		for (TPair<FCollisionTargetId, FCollision>& PrevCollision : PrevCollisions)
		{
			if (CallbackPhysicsScene != nullptr)
			{
				// A source body that is gone cannot still be touching; the contact stays while any recorded one remains.
				TArray<const IPhysicsProxyBase*, TInlineAllocator<2>>& SourceProxies = PrevCollision.Value.SourceProxies;
				SourceProxies.RemoveAll([CallbackPhysicsScene](const IPhysicsProxyBase* Proxy) { return !CallbackPhysicsScene->IsValidProxy(Proxy); });

				if (!SourceProxies.IsEmpty()
					&& IsCollisionTargetUnchanged(*CallbackPhysicsScene, PrevCollision.Value.TargetProxy, PrevCollision.Key)
					&& (bOwnBodySleeping || IsCollisionTargetBodySleeping(*CallbackPhysicsScene, PrevCollision.Value.TargetProxy)))
				{
					CurrCollisions.Add(PrevCollision.Key, MoveTemp(PrevCollision.Value));
					continue;
				}
			}

			SignalCollisionExits(CollisionExitedEventSubscribable, PrevCollision.Key, PrevCollision.Value, HitPlaceholders);
		}

		// Put previous where current is. What was previous now holds only the exited contacts, which
		// nothing reads again; cleared so their targets are not kept rooted until the next callback.
		Swap(PrevCollisions, CurrCollisions);
		CurrCollisions.Reset();

		// Drop signalled hits so their handles aren't held unreported to GC; exits are rebuilt from TargetMeshPartHandleData.
		for (TPair<FCollisionTargetId, FCollision>& PrevCollision : PrevCollisions)
		{
			for (TPair<TObjectPtr<mesh_part>, FPartCollision>& PrevPartHits : PrevCollision.Value.MeshPartHits)
			{
				PrevPartHits.Value.Hits.Reset();
			}
		}

		// Applied before the re-dispatch check below, so that a listener which turned collision off
		// leaves nothing tracked and we do not ask to be called again for it.
		bSignallingContacts = false;
		if (bResetTrackedContactsPending)
		{
			ResetTrackedContacts();
		}

		// If we still have anything to track, ask the scene to re-dispatch us next frame
		// so we can fire exit events even if no collisions involve us next frame.
		if (PrevCollisions.Num() > 0 && RigidBody != nullptr)
		{
			RigidBody->NotifyHadContactThisFrame();
		}
	}

	void has_collision_impl::UpdateCurrCollisions(const Chaos::FCollisionEventData& CollisionEventData)
	{
		// Clear the current list of collisions for new population
		CurrCollisions.Reset();

		// Probably shoulnd't do it this way, but we just grab the phys scene from the first
		// body that we find.
		FVersePhysicsScene* PhysScene = nullptr;

		// Get a list of proxies for the bodies in this mesh part, and cache the phys scene
		TArray<const IPhysicsProxyBase*> Proxies;
		TSet<int32> OwnShapeIndices;
		for (const FMeshPartPhysicsAssociation::FPerBodyAccessor& PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(Owner))
		{
			if (FVerseRigidBody* Body = PerRigidBody.RigidBody)
			{
				Proxies.Add(Body->GetBodyInstance().GetPhysicsActor());

				// cache the first physscene we find
				if (PhysScene == nullptr)
				{
					PhysScene = Body->GetPhysicsScene();
				}

				if (PerRigidBody.ShapeIndices)
				{
					OwnShapeIndices.Append(*PerRigidBody.ShapeIndices);
				}
			}
		}

		// No associated shapes = no data has_collision can act upon = collision events shouldn't fire
		if (OwnShapeIndices.IsEmpty())
		{
			return;
		}

		if (!ensureMsgf(PhysScene, TEXT("Phys scene is null!")))
		{
			return;
		}

		// Iterate through collision events involving these proxies to build a list of components
		// and parts that this mesh part is currently touching.
		for (Chaos::FCollisionEventDataIterator It(MakeArrayView(Proxies), CollisionEventData); It; ++It)
		{
			const Chaos::FCollidingDataIndex CollidingDataIndex = It.GetCurrentCollidingDataIndex();
			if (CollidingDataIndex.IsValid())
			{
				const Chaos::FCollidingData& Hit = CollisionEventData.CollisionData.AllCollisionsArray[CollidingDataIndex.GetIndex()];
				const bool bSwapOrder = CollidingDataIndex.GetProxyIndex() != 0;
				const IPhysicsProxyBase* OwnProxy = bSwapOrder ? Hit.Proxy2 : Hit.Proxy1;

				// Only our own proxy has to be a Verse body. The other may be an actor's.
				if (PhysScene->IsValidProxy(OwnProxy))
				{
					const IPhysicsProxyBase* OtherProxy = bSwapOrder ? Hit.Proxy1 : Hit.Proxy2;
					const int32 OwnShapeIndex = bSwapOrder ? Hit.ShapeIndex2 : Hit.ShapeIndex1;
					const int32 OtherShapeIndex = bSwapOrder ? Hit.ShapeIndex1 : Hit.ShapeIndex2;

					// Skip contacts that aren't on one of the shapes of this mesh_part
					if (!OwnShapeIndices.Contains(OwnShapeIndex))
					{
						continue; // Collision was with this body, but different mesh_part
					}

					// Neither a scenegraph object nor an actor, so there is nothing to report or track.
					const FCollisionTarget Target = ResolveCollisionTarget(*PhysScene, OtherProxy, OtherShapeIndex);
					if (!Target.IsSet())
					{
						continue;
					}

					// Owner is the source mesh_part. One hit per target mesh_part; the target need not be a mesh.
					TArray<mesh_part_handle_data, TInlineAllocator<2>> HitTargetMeshPartHandleData;
					TArray<collision_hit, TInlineAllocator<2>> CollisionHits = FromFCollidingData(Hit, bSwapOrder, Target, PhysScene->GetHitPlaceholders(), Owner, &HitTargetMeshPartHandleData);

					// Tracked only once we know the contact produces something reportable. Adding the
					// entry first would leave an empty one behind for a contact that can never report,
					// and PrevCollisions being non-empty asks the scene to re-dispatch us every frame.
					if (CollisionHits.IsEmpty())
					{
						continue;
					}

					FCollision& CurrCollision = CurrCollisions.FindOrAdd(Target.GetId());
					CurrCollision.TargetObject = Target.GetReportedObject();
					CurrCollision.BodyOwner = Target.GetBodyOwner();
					CurrCollision.SourceProxies.AddUnique(OwnProxy);
					CurrCollision.TargetProxy = OtherProxy;

					for (int32 HitIndex = 0; HitIndex < CollisionHits.Num(); ++HitIndex)
					{
						if (!HitTargetMeshPartHandleData.IsValidIndex(HitIndex))
						{
							continue;
						}

						collision_hit& CollisionHit = CollisionHits[HitIndex];

						// File each hit under the target mesh_part it was built for. Hits whose
						// target part could not be resolved go under the null key, which is
						// diffed across frames like any other part.
						const mesh_part_handle_data& TargetMeshPartHandleData = HitTargetMeshPartHandleData[HitIndex];
						mesh_part* TargetMeshPartKey = TargetMeshPartHandleData.MeshPart.IsSet() ? TargetMeshPartHandleData.MeshPart.GetValue().Get() : nullptr;

						FPartCollision& PartCollision = CurrCollision.MeshPartHits.FindOrAdd(TargetMeshPartKey);
						PartCollision.TargetMeshPartHandleData = TargetMeshPartHandleData;
						PartCollision.Hits.Add(CollisionHit);
					}
				}
			}
		}
	}


	void has_collision_impl::ResetTrackedContacts()
	{
		// Re-entered from a Verse listener: Signal runs subscribers inline, so SetCollidable(false) or
		// removing the part from its parent lands here while the pass that is signalling still holds
		// pointers into these containers. Defer rather than free them underneath it.
		if (bSignallingContacts)
		{
			bResetTrackedContactsPending = true;
			return;
		}

		bResetTrackedContactsPending = false;
		bPrimeCollisionStateOnNextCallback = false;

		// Called when overlap or collision processing stops. Only the per-frame updates retire these
		// entries, so without this they would stay tracked - and rooted by AddReferencedObjects - for
		// this object's lifetime. Re-enabling starts from empty deliberately: a fresh subscriber should
		// see enters for what is touching, not exits for what stopped while nothing listened.
		OldOverlaps.Empty();
		CurrCollisions.Reset();
		PrevCollisions.Reset();
	}

	void has_collision_impl::SignalCollisionExits(subscribable_event_intrnl& CollisionExitedEventSubscribable, const FCollisionTargetId& TargetId, const FCollision& Collision, const FHitPlaceholders& Placeholders) const
	{
		if (!IsInitialized())
		{
			return;
		}

		mesh_part* MeshPart = Owner;
		component* SourceComponent = MeshPart->Owner;

		// Checked once rather than per part: MakeCollisionExitHit would reject every one of them.
		if (!IsValid(SourceComponent))
		{
			return;
		}

		for (const TPair<TObjectPtr<mesh_part>, FPartCollision>& PartHits : Collision.MeshPartHits)
		{
			TOptional<collision_hit> ExitHit = MakeCollisionExitHit(SourceComponent, FCollisionTargetKey{ TargetId, PartHits.Value.TargetMeshPartHandleData }, Placeholders, MeshPart);
			if (!ExitHit.IsSet())
			{
				continue;
			}

			// Signalled per part, matching the per-part enter and continue events.
			TArray<collision_hit> ExitHits;
			ExitHits.Add(MoveTemp(*ExitHit));
			CollisionExitedEventSubscribable.Signal(FVerseValue(ExitHits));
		}
	}

	void has_collision_impl::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(InThis, Collector);

		has_collision_impl* This = CastChecked<has_collision_impl>(InThis);

		TArray<TObjectPtr<UObject>> ReferencedObjects;
		ReferencedObjects.Reserve((This->OldOverlaps.Num() + This->CurrCollisions.Num() + This->PrevCollisions.Num()) * 4);

		auto AddMeshPartHandleData = [&ReferencedObjects](const mesh_part_handle_data& MeshPartHandleData)
		{
			if (MeshPartHandleData.Entity.IsSet())
			{
				ReferencedObjects.Add(MeshPartHandleData.Entity.GetValue().Get());
			}
			if (MeshPartHandleData.MeshComponent.IsSet())
			{
				ReferencedObjects.Add(MeshPartHandleData.MeshComponent.GetValue().Get());
			}
			if (MeshPartHandleData.MeshPart.IsSet())
			{
				ReferencedObjects.Add(MeshPartHandleData.MeshPart.GetValue().Get());
			}
		};

		// Retained overlap_hits own handles that exits still read; a reflected property walk reaches their
		// __VerseOnly_ members. Collisions keep no built hits, so need nothing here.
		for (TPair<mesh_part_handle_data, overlap_hit>& OldOverlap : This->OldOverlaps)
		{
			// The key's fields are all directly reachable, so it needs no reflection walk.
			AddMeshPartHandleData(OldOverlap.Key);

			Collector.AddPropertyReferences(StaticStruct<verse::overlap_hit>(), &OldOverlap.Value, This);
		}

		// The strong references in each collision cover the far object and the body's owner, which the
		// handle does not name for a non-mesh component. They are reported by reference; the weak key
		// cannot be resolved here, since an object not yet marked reachable resolves to null during
		// collection.
		for (TMap<FCollisionTargetId, FCollision>* Collisions : { &This->CurrCollisions, &This->PrevCollisions })
		{
			for (TPair<FCollisionTargetId, FCollision>& Collision : *Collisions)
			{
				Collector.AddReferencedObject(Collision.Value.TargetObject);
				Collector.AddReferencedObject(Collision.Value.BodyOwner);
				for (const TPair<TObjectPtr<mesh_part>, FPartCollision>& PartHits : Collision.Value.MeshPartHits)
				{
					if (PartHits.Key != nullptr)
					{
						ReferencedObjects.Add(PartHits.Key);
					}
					AddMeshPartHandleData(PartHits.Value.TargetMeshPartHandleData);
				}
			}
		}

		Collector.AddReferencedObjects(ReferencedObjects);
	}

} // namespace verse
