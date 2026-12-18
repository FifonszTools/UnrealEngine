// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshEntityComponent.h"

#include "Algo/AnyOf.h"
#include "Assets/AssetTypes.h"
#include "Assets/MeshPartValidator.h"
#include "Assets/VerseMeshReflection.h"
#include "AutoRTFM.h"
#include "Chaos/PhysicsObjectInterface.h"
#include "Components/ComponentInterfaces.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/SkinnedAssetCommon.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "MeshLightingChannels.h"
#include "MeshMassVisualization.h"
#include "MetaData/MeshMaterialSlots.h"
#include "Entity.h"
#include "EntityReplicationUtil.h"
#include "EntityTypedElementSupport.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "Materials/MaterialInterface.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "MeshEntityComponentBaseImpl.h"
#include "MeshEntityComponentImpl.h"
#include "MeshEntityComponentPhysicsImpl.h"
#include "MeshEntityComponentImplementations.h"
#include "MeshPart.h"
#include "MeshPartPhysicsAssociation.h"
#include "NaniteSceneProxy.h"
#include "Net/Core/PushModel/PushModel.h"
#include "Net/ReplicatedMovementHandler.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsReplicationEntityComponent.h"
#include "ReplicationEntityComponent.h"
#include "RigidBodyComponent.h"
#include "Physics/VerseRigidBody.h"
#include "Physics/VersePhysicsScene.h"
#include "Scalability.h"
#include "RenderingAvailable.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "StaticMeshResources.h"
#include "TransformEntityComponent.h"
#include "UObject/OverridableManager.h"
#include "UObject/UObjectIterator.h"
#include "UObject/VerseValueProperty.h"
#include "VerseEvent.h"
#include "MeshEntityComponentBaseImpl.h"
#include "MeshEntityComponentImpl.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "Chaos/PhysicsObjectInterface.h"
#include "MeshPartPhysicsAssociation.h"
#include "MeshPart.h"
#include "Assets/MeshPartAssetUserData.h"
#include "Assets/MeshPartValidator.h"
#include "VersePredicts.h"
#include "VerseVM/VVMNames.h"

#include "SceneGraph.detail_mode.gen.ipp"
#include "SceneGraph.mesh_component.gen.ipp"

DEFINE_LOG_CATEGORY_STATIC(LogMeshEntityComponent, Log, All);

namespace verse {
	// ----------------------------------------------------------------
	//	mesh_component
	// ----------------------------------------------------------------

	MESH_COMPONENT_IMPL()

		namespace mesh_component_cvars {
		TAutoConsoleVariable<bool> UpdateOverlapConnectorWhenSubscriptionChanges(
			TEXT("mesh_component.OverlapUpdateConnector.UpdateOnOverlapSubscriptionChanged"),
			true,
			TEXT(""),
			ECVF_Default);
	}

	static TMap<FName, mesh_component::FImplementationFactory> GMeshEntityComponentImplementationsMap;
	static TMap<FName, mesh_component::FPhysicsImplementationFactory> GMeshEntityComponentPhysicsImplementationsMap;
#if WITH_EDITOR
	static TMap<FName, mesh_component::FEditorDestroyHandler> GMeshEntityComponentEditorDestroyHandlersMap;
#endif // WITH_EDITOR

	namespace
	{
		/** Physics of a mesh_component whose asset type registered none: its rigid body. */
		struct FMeshEntityComponentPhysicsImpl_RigidBody final : public FMeshEntityComponentPhysicsImpl
		{
			FMeshEntityComponentPhysicsImpl_RigidBody(mesh_component& InOwner, TObjectPtr<rigid_body>& InRigidBody)
				: FMeshEntityComponentPhysicsImpl(InOwner)
				, RigidBody(InRigidBody)
			{
			}

			virtual void AddToPhysicsScene(const FTransform& InTransform) override
			{
				if (IsValid(RigidBody))
				{
					RigidBody->AddToPhysicsScene(InTransform);
				}
			}

			virtual void RemoveFromPhysicsScene() override
			{
				if (IsValid(RigidBody))
				{
					RigidBody->RemoveFromPhysicsScene();
				}
			}

			virtual void SetTransform(const FTransform& InTransform) override
			{
				if (IsValid(RigidBody))
				{
					RigidBody->SetTransform(InTransform);
				}
			}

			virtual void SetIsCollidable(bool bInCollidable) override
			{
				if (IsValid(RigidBody))
				{
					RigidBody->SetIsCollidable(bInCollidable);
				}
			}

			virtual void SetIsQueryable(bool bInQueryable) override
			{
				if (IsValid(RigidBody))
				{
					RigidBody->SetIsQueryable(bInQueryable);
				}
			}

			virtual void SetCanAffectNavigation(bool bInCanAffectNavigation) override
			{
				if (IsValid(RigidBody))
				{
					// Applies the value to the body and re-evaluates navigation relevance so the navmesh updates at runtime.
					RigidBody->SetCanAffectNavigation(bInCanAffectNavigation);
				}
			}

			virtual IPhysicsBodyInstanceOwner* ResolvePhysicsBodyInstanceOwner(Chaos::FConstPhysicsObjectHandle PhysicsObject) override
			{
				return RigidBody;
			}

			/** The owning component's RigidBodyImpl, which every initialization recreates. */
			TObjectPtr<rigid_body>& RigidBody;
		};
	}

	FDelegateHandle mesh_component::OnScalabilityChangedHandle;
	static mesh_component::FMaterialSlotClassResolver GMaterialSlotClassResolver;

	void mesh_component::SetMaterialSlotClassResolver(FMaterialSlotClassResolver InResolver)
	{
		checkf(!GMaterialSlotClassResolver.IsBound() || !InResolver.IsBound(), TEXT("The material slot class resolver is already bound; clear it before binding another owner"));
		GMaterialSlotClassResolver = MoveTemp(InResolver);
	}

	template<typename TFunc>
	static void ForEachMaterialProperty(verse::mesh_component* InComponent, TFunc&& Visitor)
	{
		// Map from the mesh_component generated material fields to the material slots. Walks only the generated classes derived
		// from the native mesh_component (from the component's class up to the first native-bound class), which is where slot fields
		// are declared; see UE::SceneGraph::MeshMaterialSlots::IsSlotField.
		UVerseClass* CurrentClass = Cast<UVerseClass>(InComponent->GetClass());
		while (CurrentClass != nullptr && !CurrentClass->IsNativeBound())
		{
			for (TFieldIterator<FProperty> It(CurrentClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
			{
				FProperty* Property = *It;
				if (Property && UE::SceneGraph::MeshMaterialSlots::IsSlotField(*Property))
				{
					Visitor(CastField<FObjectProperty>(Property));
				}
			}
			CurrentClass = Cast<UVerseClass>(CurrentClass->GetSuperClass());
		}
	}

	mesh_component::mesh_component()
		: CollidableInternal(true)
		, QueryableInternal(true)
		, CanAffectNavigationInternal(true)
	{
		// Hack to patch the class definition to correctly reference the native interface, this should get moved to code generation
		_Verse_Private___::FInteropUtils::BindObjectToNativeInterface<mesh_component, IPhysicsBodyInstanceOwnerResolver>(this);
	}

	// Defined here (where FMeshEntityComponentBaseImpl is a complete type) so the TUniquePtr Impl member
	// can be destroyed; see the declaration in MeshEntityComponent.h.
	mesh_component::~mesh_component() = default;

	void mesh_component::OnInitializedInternal()
	{
		Super::OnInitializedInternal();

		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::OnInitializedInternal);

		// TODO: This could be moved to any sort of global or world subsystem
		// Also OnScalabilitySettingsChanged is not always called when detail mode changes, ScalabilityCVarsSinkCallback should have a delegate
		if (!OnScalabilityChangedHandle.IsValid())
		{
			OnScalabilityChangedHandle = Scalability::OnScalabilitySettingsChanged.AddStatic(&mesh_component::OnScalabilitySettingsChanged);
		}

		TransformComponent = UE::SceneGraphAPI::GetOrCreateComponentByType<transform_component>(Entity);
		checkf(TransformComponent.IsValid(), TEXT("This mesh component is expecting a transform component"));

		// The runtime custom primitive data is never saved: seed it from the defaults (or, on a client, what the server replicated)
		// before the implementation reads it.
		InitializeCustomPrimitiveData();

#if WITH_VERSE_ASSET_PATH_CHECKS
		RegisterAsMeshSnapshotConsumer();
#endif // WITH_VERSE_ASSET_PATH_CHECKS
#if WITH_EDITOR
		BindMeshAssetRedirected();
#endif // WITH_EDITOR

		// If impl is not set, we need to determine the factory from our asset reference
		const FImplementationFactory* ImplFactory = nullptr;
		FName SelectedImplKey;
		if (UObject* MeshAsset = GetUEAsset())
		{
			SelectedImplKey = MeshAsset->GetClass()->GetFName();
			ImplFactory = FindDefaultImplementationFactory(SelectedImplKey);
		}

		if (ImplFactory && bWantsImplementation.Get())
		{
			// When re-initializing in the editor Impl is preserved. Creating a new one
			// would throw away editor state, such as highlighting while dragging a mesh around.
			// Only initialize on first loadup or if the selected implementation type changes.
			if (!Impl || ImplFactoryKey != SelectedImplKey)
			{
				// Tear down any previous impl (drains render resources) before replacing it synchronously.
				DestroyImplSafely();
				Impl = (*ImplFactory)(*this);
				ImplFactoryKey = SelectedImplKey;
			}
		}
		else
		{
			// Might be re-initialized with no factory or bWantsImplementation disabled now.
			// Ensure that we clear the existing Impl if there was one before.
			DestroyImplSafely();
			ImplFactoryKey = NAME_None;
		}

		if (Impl)
		{
			Impl->OnInitialized();
		}

		// Once the impl is initialized, refresh our material cache.
		RefreshMaterialCache();

#if WITH_VERSE_ASSET_PATH_CHECKS
		// A re-initialization can find the cache unchanged, in which case the refresh above did not register it.
		RegisterAsMaterialSnapshotConsumer();
#endif // WITH_VERSE_ASSET_PATH_CHECKS
		BindMaterialPathReplicated();

		if (Impl)
		{
			Impl->PrecachePSOs();
		}

		// Create associated Mass fragment
		if (Impl)
		{
			Impl->InitializeMass(GetEntityChecked());
		}

		// NOTE: Might be re-initialized, in which case we can reuse the body, and bWantsImplementation may have changed
		// in which case we may need to destroy the body.
		if (bWantsImplementation.Get())
		{
			if (!RigidBodyImpl)
			{
				// NOTE: adds a mass fragment so this must come after the mass_component creation
				RigidBodyImpl = NewObject<verse::rigid_body>(GetEntity(), NAME_None, RF_Transient);
				RigidBodyImpl->InitPhysics(this);
			}
			RigidBodyImpl->SetIsStrictlyStatic(!HasMeshParts());
			RigidBodyImpl->SetIsCollidable(CollidableInternal.Get());
			RigidBodyImpl->SetIsQueryable(QueryableInternal.Get());
			// Pushes the authored value onto the body; the collision settings fragment picks it up during body setup.
			RigidBodyImpl->SetCanAffectNavigation(CanAffectNavigationInternal.Get());
			RigidBodyImpl->SetOnCollisionCallback([this](FVerseRigidBody* InRigidBody, const Chaos::FCollisionEventData& InCollisionEventData) { OnCollision(InRigidBody, InCollisionEventData); });
		}
		else
		{
			RigidBodyImpl = nullptr;
		}

		// Kept across editor re-initialization like Impl; the asset type picks it, and without one the rigid body above is the physics.
		// The rigid body fallback is keyed NAME_None rather than by asset type, so a factory registered after it was chosen is picked up
		// on the next initialization.
		if (bWantsImplementation.Get())
		{
			const FPhysicsImplementationFactory* PhysicsImplFactory = GMeshEntityComponentPhysicsImplementationsMap.Find(SelectedImplKey);
			const FName PhysicsImplKey = PhysicsImplFactory ? SelectedImplKey : NAME_None;
			if (!PhysicsImpl || PhysicsImplFactoryKey != PhysicsImplKey)
			{
				PhysicsImpl = PhysicsImplFactory ? (*PhysicsImplFactory)(*this) : MakeUnique<FMeshEntityComponentPhysicsImpl_RigidBody>(*this, RigidBodyImpl);
				PhysicsImplFactoryKey = PhysicsImplKey;
			}
		}
		else
		{
			PhysicsImpl.Reset();
			PhysicsImplFactoryKey = NAME_None;
		}

		InitMeshParts();
	}

	void mesh_component::OnUninitializingInternal()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::OnUninitializingInternal);
		UnregisterMeshChangedConnector();

#if WITH_VERSE_ASSET_PATH_CHECKS
		UnregisterAsMeshSnapshotConsumer();
		UnregisterAsMaterialSnapshotConsumer();
#endif // WITH_VERSE_ASSET_PATH_CHECKS
#if WITH_EDITOR
		UnbindMeshAssetRedirected();
#endif // WITH_EDITOR
		UnbindMaterialPathReplicated();

		if (Impl)
		{
			Impl->OnUninitializing();
		}

		check(!IsValid(RigidBodyImpl) || !RigidBodyImpl->IsInScene());
		RigidBodyImpl = nullptr;

		TransformComponent.Reset();

		Super::OnUninitializingInternal();
	}

	void mesh_component::OnAddedToSceneInternal()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::OnAddedToSceneInternal);
		Super::OnAddedToSceneInternal();

		// The rigid-body push, gated on the transform-changed connector's signal, runs in its own stand-alone graph
		// so UWorldExecutionSubsystem::FlushPhysicsTransforms can run it on demand ahead of the PrePhysicsTransformUpdated window
		FUpdateDependencies Deps;
		Deps.SignaledBy.Add(TransformComponent->GetTransformChangedConnector());
		UpdatePhysicsTransformConnector = UWorldExecutionSubsystem::GetPhysicsTransformUpdateOrGlobal(GetWorld()).RegisterObject(this, &mesh_component::UpdatePhysicsTransform, Deps);
		// The node is placed only at the next Execute: until then a query's flush cannot reach it, so the flush runs the push itself
		UWorldExecutionSubsystem::AddPendingPhysicsTransformPush(GetWorld(), UpdatePhysicsTransformConnector,
			[WeakThis = MakeWeakObjectPtr(this)]()
			{
				if (mesh_component* This = WeakThis.Get())
				{
					This->PushPhysicsTransform();
				}
			});

		if (Impl)
		{
			RefreshMaterialCache();
			// An unchanged cache does not come back through OnMaterialsChanged, and the component may have had no world when it initialized.
			BindMaterialPathReplicated();
			if (UE::SceneGraph::MeshVisualization::ShouldAddToWorld(*this))
			{
				Impl->AddToWorld();

				// Update cached bounds
				RefreshCachedLocalBounds();
			}
		}

		if (Enabled.Get() && PhysicsImpl)
		{
			PhysicsImpl->AddToPhysicsScene(GetTransform());
		}

		// rigid_body_component drives the component's rigid body, which a registered physics implementation never puts in the scene.
		if (!PhysicsImplFactoryKey.IsNone() && !bWarnedUnsupportedRigidBodyComponent && IsValid(Entity.Get()) && Entity->GetComponentByType<rigid_body_component>() != nullptr)
		{
			bWarnedUnsupportedRigidBodyComponent = true;
			UE_LOGF(LogMeshEntityComponent, Warning, "mesh_component '%ls' is not driven by the rigid_body_component of its entity: the physics of its asset '%ls' is not a rigid body.", *GetPathName(), *GetPathNameSafe(GetUEAsset()));
		}
	}

	void mesh_component::OnRemovingFromSceneInternal()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::OnRemovingFromSceneInternal);
		// Only signal when the entity stays in the scene, so removing whole entities stays cheap.
		if (Entity->IsRemovingComponent())
		{
			SignalMeshChanged();
		}

		if (UpdatePhysicsTransformConnector.IsConnected())
		{
			UWorldExecutionSubsystem::RemovePendingPhysicsTransformPush(GetWorld(), UpdatePhysicsTransformConnector);
			FExecutionManager::Get().Unregister(UpdatePhysicsTransformConnector);
		}

		if (PhysicsImpl)
		{
			PhysicsImpl->RemoveFromPhysicsScene();
		}

		if (Impl)
		{
			RefreshCachedLocalBounds();
			Impl->RemoveFromWorld();
		}

		Super::OnRemovingFromSceneInternal();
	}

	void mesh_component::OnBeginSimulation()
	{
		Super::OnBeginSimulation();

		if (UE::Net::EntityReplicationUtil::IsServerWorld(Entity))
		{
			// Replicate "this" to predicts clients, but only once one of these events has a <predicts> subscriber.
			VersePredicts().ServerAddEventTriggers(Entity->GetWorld(), this, {
				EntityEnteredEvent.Get().GetObject(),
				EntityExitedEvent.Get().GetObject(),
			});
		}

		if (material::IsRootObjectReplicationEnabled() && UE::Net::EntityReplicationUtil::IsServerWorld(Entity))
		{
			replication_component* RepComp = Entity->GetComponentByType<replication_component>();
			if (RepComp && RepComp->IsReplicationEnabled())
			{
				for (const TObjectPtr<verse::material>& Material : Materials)
				{
					if (Material)
					{
						Material->CreateReplicationLink(Entity);
					}
				}
			}
		}
	}

	void mesh_component::OnEndSimulation()
	{
		Super::OnEndSimulation();

		if (material::IsRootObjectReplicationEnabled() && UE::Net::EntityReplicationUtil::IsServerWorld(Entity))
		{
			replication_component* RepComp = Entity->GetComponentByType<replication_component>();
			if (RepComp && RepComp->IsReplicationEnabled())
			{
				for (const TObjectPtr<verse::material>& Material : Materials)
				{
					if (Material)
					{
						Material->RemoveReplicationLink(Entity);
					}
				}
			}
		}
	}

	void mesh_component::OnBeginSimulationInternal()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::OnBeginSimulationInternal);
		Super::OnBeginSimulationInternal();

		// Do the initial setup of the overlap connector
		SetupOverlapConnector();

		SetupUnsupportedCollisionEventsWarning();

		if (Impl)
		{
			Impl->BeginSimulation();
		}

		ForEachMeshPart([this](verse::mesh_part& MeshPart, const FProperty&)
		{
			MeshPart.OnBeginSimulationInternal();
			return EVisitResult::Continue;
		});

#if WITH_SERVER_CODE
		// Initial state for setting dynamic-ness
		// Do it here because this is the first place we have a "valid" IsDynamic value
		// Primarily used for the PhysicsReplicationComponent
		if (FVerseRigidBody* Body = GetVerseRigidBody())
		{
			UpdateIsDynamic(Body->GetIsDynamic());
		}
#endif
	}

	void mesh_component::UpdateIsDynamic(bool IsDynamic)
	{
#if WITH_SERVER_CODE
		verse::physics_replication_component* PhysRepComponent = nullptr;
		if (IsValid(Entity.Get()))
		{
			PhysRepComponent = Entity->GetComponentByType<verse::physics_replication_component>();
			if (PhysRepComponent)
			{
				PhysRepComponent->UpdateIsDynamic(IsDynamic);
			}
			else if (IsDynamic)
			{
				// Not in a scene yet: a component created now could not register its per-frame gather, and its
				// begin-simulation would see the dynamic flag already recorded and skip it. OnBeginSimulationInternal
				// creates it from the body's dynamic state once the world exists.
				if (GetWorld() == nullptr)
				{
					return;
				}

				physics_replication_component* PhysRepComp = NewObject<physics_replication_component>(Entity, NAME_None, RF_NoFlags);
				Entity->AddComponents({ PhysRepComp });
			}
		}
#endif
	}

	void mesh_component::OnEndSimulationInternal()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::OnEndSimulationInternal);
		if (Impl)
		{
			Impl->EndSimulation();
		}

		ForEachMeshPart([this](verse::mesh_part& MeshPart, const FProperty&)
		{
			MeshPart.OnEndSimulationInternal();
			return EVisitResult::Continue;
		});

		// Drive cleanup off whether the handles were actually installed, NOT off a fresh read of
		// UpdateOverlapConnectorWhenSubscriptionChanges. That cvar is ECVF_Default (runtime-toggleable): if it
		// was true at OnBeginSimulationInternal()/OnPredictsClientSetObjectID() but false here, gating cleanup on
		// it would leak the installed listeners with their handles never Reset, and a late listener-change or
		// func-cell registration could re-register OverlapUpdateConnector after we unregister it below.
		{
			TNonNullPtr<subscribable_event_intrnl> LocalEntityEnteredEvent = GetEntityEnteredEvent();
			TNonNullPtr<subscribable_event_intrnl> LocalEntityExitedEvent = GetEntityExitedEvent();

			// Server path: stop listening to the events' ListenersChanged delegate.
			if (EntityEnteredOverlapListenerHandle.IsValid())
			{
				LocalEntityEnteredEvent->RemoveListenersChangedCallback(EntityEnteredOverlapListenerHandle);
				EntityEnteredOverlapListenerHandle.Reset();
			}
			if (EntityExitedOverlapListenerHandle.IsValid())
			{
				LocalEntityExitedEvent->RemoveListenersChangedCallback(EntityExitedOverlapListenerHandle);
				EntityExitedOverlapListenerHandle.Reset();
			}

			// Client path: stop listening to <predicts> func-cell registrations. These are reaped when the
			// event sub-objects are garbage-collected, but GC can lag well behind EndSimulation; without an
			// explicit removal a late-arriving func-cell registration would call SetupOverlapConnector() and
			// re-register OverlapUpdateConnector after we unregister it below. Remove them symmetrically.
			if (EntityEnteredFuncRegisteredHandle.IsValid())
			{
				VersePredicts().ClientRemovePredictsFuncRegistrationListener(LocalEntityEnteredEvent, EntityEnteredFuncRegisteredHandle);
				EntityEnteredFuncRegisteredHandle.Reset();
			}
			if (EntityExitedFuncRegisteredHandle.IsValid())
			{
				VersePredicts().ClientRemovePredictsFuncRegistrationListener(LocalEntityExitedEvent, EntityExitedFuncRegisteredHandle);
				EntityExitedFuncRegisteredHandle.Reset();
			}
		}

		if (OverlapUpdateConnector.IsConnected())
		{
			FExecutionManager::Get().Unregister(OverlapUpdateConnector);
		}

		const TStaticArray<subscribable_event_intrnl*, 3> CollisionEvents = GetCollisionEvents();
		for (int32 EventIndex = 0; EventIndex < CollisionEvents.Num(); ++EventIndex)
		{
			if (CollisionEventListenerHandles[EventIndex].IsValid())
			{
				if (CollisionEvents[EventIndex] != nullptr)
				{
					CollisionEvents[EventIndex]->RemoveListenersChangedCallback(CollisionEventListenerHandles[EventIndex]);
				}
				CollisionEventListenerHandles[EventIndex].Reset();
			}
		}

		Super::OnEndSimulationInternal();
	}

	void mesh_component::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
	{
		Super::GetResourceSizeEx(CumulativeResourceSize);

		CumulativeResourceSize.AddDedicatedSystemMemoryBytes(Materials.GetAllocatedSize() + 
			CollisionEventDispatcher.GetAllocatedSize() + 
			OnMaterialsChangedEvent.GetAllocatedSize() + 
			OnEnabledChangedEvent.GetAllocatedSize());

		if (Impl)
		{
			Impl->GetResourceSizeEx(CumulativeResourceSize);
		}
		// TODO add rigid body as well once that is not a UObject
	}

	void mesh_component::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
	{
		Super::GetLifetimeReplicatedProps(OutLifetimeProps);

		UE::Net::EntityReplicationUtil::MakeLifetimePropertiesPushBased(*this, *StaticClass(), OutLifetimeProps);
	}

	void mesh_component::OnPredictsClientSetObjectID()
	{
		Super::OnPredictsClientSetObjectID();

		// On a client, overlap subscriptions arrive as replicated <predicts> func cells rather than through
		// event::SubscribeInternal, so the event's ListenersChanged delegate never fires here. Listen for the
		// func-cell registrations directly so the overlap update connector can be (re)connected once something
		// is subscribed on the client.
		// NOTE: ClientAddPredictsFuncRegistrationListener only notifies on registration (add); there is currently
		// no symmetric client-side notification when the last subscriber's func cell is unregistered/invalidated,
		// so the connector will not be torn down on the client when subscriptions go away. Pending a VersePredicts
		// change, client-side gating only connects-on-first-subscriber. See SetupOverlapConnector.
		// The handles are registered and Reset() as a pair, so gating on EntityEnteredFuncRegisteredHandle is sufficient.
		if (mesh_component_cvars::UpdateOverlapConnectorWhenSubscriptionChanges.GetValueOnGameThread()
			&& !EntityEnteredFuncRegisteredHandle.IsValid())
		{
			auto OnOverlapFuncRegisteredLambda = [WeakThis = MakeWeakObjectPtr(this)](const FPredictsFuncRegistration&)
			{
				if (mesh_component* Mesh = WeakThis.Get())
				{
					Mesh->SetupOverlapConnector();
				}
			};

			TNonNullPtr<subscribable_event_intrnl> LocalEntityEnteredEvent = GetEntityEnteredEvent();
			TNonNullPtr<subscribable_event_intrnl> LocalEntityExitedEvent = GetEntityExitedEvent();
			// These are removed symmetrically in OnEndSimulationInternal(); relying on GC of the event sub-objects
			// to reap them would leave a window after EndSimulation where a late func-cell registration could
			// re-register OverlapUpdateConnector via SetupOverlapConnector().
			EntityEnteredFuncRegisteredHandle = VersePredicts().ClientAddPredictsFuncRegistrationListener(
				LocalEntityEnteredEvent, FClientOnPredictsFuncRegistered::CreateLambda(OnOverlapFuncRegisteredLambda));
			EntityExitedFuncRegisteredHandle = VersePredicts().ClientAddPredictsFuncRegistrationListener(
				LocalEntityExitedEvent, FClientOnPredictsFuncRegistered::CreateLambda(OnOverlapFuncRegisteredLambda));
		}
	}

	IPhysicsBodyInstanceOwner* mesh_component::ResolvePhysicsBodyInstanceOwner(Chaos::FConstPhysicsObjectHandle PhysicsObject)
	{
		// The answer is final, null included: a registered implementation keeps the rigid body out of the physics scene.
		if (PhysicsImpl)
		{
			return PhysicsImpl->ResolvePhysicsBodyInstanceOwner(PhysicsObject);
		}
		return RigidBodyImpl;
	}

	TNonNullPtr<rigid_body> mesh_component::GetRigidBody()
	{
		return RigidBodyImpl.Get();
	}

	UObject* mesh_component::GetUEAsset() const
	{
		if (Mesh.Get().IsInitialized())
		{
			return Mesh.Get()->Get<UObject>();
		}

		return nullptr;
	}

	UMaterialInterface* mesh_component::GetUEMaterial(int32 Index) const
	{
		if (Materials.IsValidIndex(Index) && Materials[Index])
		{
			return Materials[Index]->GetMaterialInterface();
		}
		return nullptr;
	}

	void mesh_component::GetUEMaterials(TArray<TObjectPtr<UMaterialInterface>>& OutMaterials) const
	{
		OutMaterials.Reset(Materials.Num());

		for (const TObjectPtr<verse::material>& Material : Materials)
		{
			OutMaterials.Emplace(Material ? Material->GetMaterialInterface() : nullptr);
		}
	}

	verse::material* mesh_component::GetMaterial(int32 Index) const
	{
		return Materials.IsValidIndex(Index) ? Materials[Index].Get() : nullptr;
	}

	TArray<TNonNullPtr<verse::material>> mesh_component::GetMaterials() const
	{
		TArray<TNonNullPtr<verse::material>> Result;
		Result.Reserve(Materials.Num());

		ForEachMaterialProperty(const_cast<mesh_component*>(this),
			[this, &Result](const FObjectProperty* MaterialProperty)
			{
				if (MaterialProperty == nullptr)
				{
					return;
				}

				if (material* Material = Cast<material>(MaterialProperty->GetObjectPropertyValue_InContainer(this)))
				{
					Result.Emplace(Material);
				}
			}
		);

		return Result;
	}

	UBodySetup* mesh_component::GetBodySetup()
	{
		if (Impl)
		{
			return Impl->GetBodySetup();
		}

		return nullptr;
	}

	void mesh_component::UpdatePhysicsTransform(float DeltaTime)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::UpdatePhysicsTransform);

		PushPhysicsTransform();
	}

	void mesh_component::PushPhysicsTransform()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::PushPhysicsTransform);
		if (PhysicsImpl)
		{
			PhysicsImpl->SetTransform(GetTransform());
		}
	}

	void mesh_component::Enable()
	{
		if (!Enabled.Get())
		{
			Enabled = true;
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &Enabled);
			OnEnableChanged();
		}
	}

	void mesh_component::Disable()
	{
		if (Enabled.Get())
		{
			Enabled = false;
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &Enabled);
			OnEnableChanged();
		}
	}

	TOptional<EVerseTrue> mesh_component::IsEnabled()
	{
		return Enabled.Get() ? TOptional<EVerseTrue>{EVerseTrue::Value} : TOptional<EVerseTrue>{};
	}

	TOptional<EVerseTrue> mesh_component::IsEnabledPredicts()
	{
		return IsEnabled();
	}

#if WITH_EDITOR

	void mesh_component::SetRenderAsSelected(bool bInSelected)
	{
		if (Impl)
		{
			Impl->SetRenderAsSelected(bInSelected);
		}
	}

	void mesh_component::SetLevelInstanceEditingState(bool bLevelInstanceEditingState)
	{
		if (Impl)
		{
			Impl->SetLevelInstanceEditingState(bLevelInstanceEditingState);
		}
	}

	void mesh_component::SetHiddenInEditor(bool bHidden)
	{
		if (Impl)
		{
			Impl->SetHiddenInEditor(bHidden);
		}
	}

#endif // WITH_EDITOR

	void mesh_component::GetBoundedGlobalBox(FBoundedBox& OutBoundedBox) const
	{
		/** The simulated pose, not the drawn one: a render-only offset or override must not reach gameplay or <predicts> code; without one the cached bounds already are the simulated pose. */
		const FMeshEntityComponentImpl* RenderImpl = GetImplementationAs<FMeshEntityComponentImpl>();
		if (RenderImpl != nullptr && HasRenderPoseOverride() && Impl->IsAddedToWorld())
		{
			OutBoundedBox = FBoundedBox::FromFBox(RenderImpl->ComputeBounds(GetTransform()).GetBox());
			return;
		}
		// From the current transform rather than the render proxy's world bounds (Impl->GetBounds()), which only follow a transform change on the next render proxy update
		const FBox LocalBox = (Impl && Impl->IsAddedToWorld()) ? Impl->GetLocalBounds().GetBox() : FBoundedBox::ToFBox(CachedLocalBounds.Get());
		OutBoundedBox = FBoundedBox::FromFBox(LocalBox.IsValid ? LocalBox.TransformBy(GetTransform()) : LocalBox);
	}

	void mesh_component::GetBoundedGlobalBoxPredicts(FBoundedBox& OutBoundedBox) const
	{
		GetBoundedGlobalBox(OutBoundedBox);
	}

	void mesh_component::GetBoundedLocalBox(FBoundedBox& OutBoundedBox) const
	{
		OutBoundedBox = CanQueryImplLocalBounds() ? FBoundedBox::FromFBox(Impl->GetLocalBounds().GetBox()) : CachedLocalBounds.Get();
	}

	bool mesh_component::CanQueryImplLocalBounds() const
	{
		return Impl && Impl->IsAddedToWorld();
	}

	void mesh_component::RefreshCachedLocalBounds()
	{
		if (CanQueryImplLocalBounds())
		{
			// Only write when changed (with tolerance: recomputed bounds differ from saved ones in the last bits).
			// Each write sends property override events in the editor, and an exit usually finds the bounds its entry cached.
			const FBox LocalBox = Impl->GetLocalBounds().GetBox();
			if (!FBoundedBox::ToFBox(CachedLocalBounds.Get()).Equals(LocalBox))
			{
				CachedLocalBounds.Init(FBoundedBox::FromFBox(LocalBox), this);
				// The mesh's shape changed
				SignalMeshChanged();
			}
		}
	}

	void mesh_component::GetBoundedLocalBoxPredicts(FBoundedBox& OutBoundedBox) const
	{
		GetBoundedLocalBox(OutBoundedBox);
	}

	void mesh_component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(InThis, Collector);

		mesh_component* MeshComponent = (mesh_component*)InThis;
		check(MeshComponent);
		if (MeshComponent->Impl)
		{
			MeshComponent->Impl->AddReferencedObjects(Collector);
		}
		Collector.AddReferencedObject(MeshComponent->RigidBodyImpl, MeshComponent);
		MeshComponent->CollisionEventDispatcher.AddReferencedObjects(Collector, MeshComponent);

		// A material set on a slot with no generated Verse field is reachable only through this cache.
		Collector.AddReferencedObjects(MeshComponent->Materials, MeshComponent);
	}

#if WITH_EDITOR
	void mesh_component::OnTearDownForReInstantiation(TNotNull<UWorld*> InWorld)
	{
		UnregisterMeshChangedConnector();

		Super::OnTearDownForReInstantiation(InWorld);
	}
#endif

	bool mesh_component::IsBodyPending() const
	{
		const FVerseRigidBody* RigidBody = GetVerseRigidBody();
		return RigidBody && RigidBody->IsInScene() && RigidBody->GetCollisionEnabled() != ECollisionEnabled::NoCollision
			&& RigidBody->GetBodySetup() && !RigidBody->GetBodyInstance().IsValidBodyInstance();
	}

	const FUpdateConnector& mesh_component::GetMeshChangedConnector() const
	{
		if (!MeshChangedConnector.IsConnected())
		{
			if (ensureMsgf(!HasAnyFlags(RF_BeginDestroyed), TEXT("Creating a connector on the mesh component after it was destroyed is not allowed")))
			{
				MeshChangedConnector = FExecutionManager::Get().RegisterSyncNode(TEXT("MeshChanged"), /*bSignalable*/ true, FUpdateDependencies());
			}
		}
		return MeshChangedConnector;
	}

	void mesh_component::SignalMeshChanged()
	{
		// Not connected: nothing has asked to hear about this mesh
		if (MeshChangedConnector.IsConnected())
		{
			FExecutionManager::Get().Signal(MeshChangedConnector);
		}
	}

	void mesh_component::UnregisterMeshChangedConnector()
	{
		if (MeshChangedConnector.IsConnected())
		{
			if (FExecutionManager* ExecutionManager = FExecutionManager::TryGet())
			{
				ExecutionManager->Unregister(MeshChangedConnector);
			}
		}
	}

	void mesh_component::BeginDestroy()
	{
		if (!IsEngineExitRequested())
		{
			// Registered on first use, so it may still be connected if the mesh was never uninitialized
			UnregisterMeshChangedConnector();
		}

#if WITH_VERSE_ASSET_PATH_CHECKS
		UnregisterAsMaterialSnapshotConsumer();
#endif // WITH_VERSE_ASSET_PATH_CHECKS
#if WITH_EDITOR
		UnbindMeshAssetRedirected();
#endif // WITH_EDITOR

		// Drain the impl's render resources before tearing down the owning component.
		if (Impl)
		{
			Impl->OnOwnerBeginDestroy();
		}
		Super::BeginDestroy();
	}

	bool mesh_component::IsReadyForFinishDestroy()
	{
		const bool bSuperReady = Super::IsReadyForFinishDestroy();
		const bool bImplReady = !Impl || Impl->IsReadyForOwnerFinishDestroy();
		return bSuperReady && bImplReady;
	}

	void mesh_component::FinishDestroy()
	{
		if (Impl)
		{
			Impl->OnOwnerFinishDestroy();
		}
		Super::FinishDestroy();
	}

	void mesh_component::DestroyImplSafely()
	{
		if (!Impl)
		{
			return;
		}

		// The impl is a plain struct destroyed synchronously here (the old UObject deferred to GC). Tear it
		// down while it is still fully-typed so the virtual RemoveFromWorld() dispatches to the derived
		// override (skinned/static render-state + mesh-object teardown, modifier-stack back-pointer clear),
		// then drain the rendering thread so the enqueued scene-proxy removal completes before the impl's
		// inline scene data is freed. Without this drain, freeing the impl after RemovePrimitive() races the
		// render thread (use-after-free).
		if (Impl->IsAddedToWorld())
		{
			// Asks the registered resolvers rather than the impl type: an impl from another module can own primitives without being an FMeshEntityComponentImpl.
			const bool bHasRenderProxy = TComponentInterfaceProvider<IPrimitiveComponent>::Provides(this) != nullptr;
			RefreshCachedLocalBounds();
			Impl->RemoveFromWorld();
			if (bHasRenderProxy)
			{
				FlushRenderingCommands();
			}
		}
		Impl.Reset();
	}

	void mesh_component::SetWantsImplementation(bool bWants)
	{
		bWantsImplementation = bWants;
		UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &bWantsImplementation);
	}

	void mesh_component::RelinkMaterialReplication(material* OldMaterial, material* NewMaterial)
	{
		if (IsSimulating() && UE::Net::EntityReplicationUtil::IsServerWorld(Entity))
		{
			replication_component* RepComp = Entity->GetOrCreateComponentByType<replication_component>();
			if (RepComp && RepComp->IsReplicationEnabled())
			{
				if (OldMaterial)
				{
					OldMaterial->RemoveReplicationLink(Entity);
				}

				if (NewMaterial)
				{
					NewMaterial->CreateReplicationLink(Entity);
				}
			}
		}
	}

	void mesh_component::SetMaterial(const TObjectPtr<material>& InMaterial, int32 Index)
	{
		if (!IsValid(InMaterial) || !Materials.IsValidIndex(Index))
		{
			return;
		}

		material* OldMaterial = Materials[Index].Get();
		if (OldMaterial == InMaterial.Get())
		{
			return;
		}

		// Locate the Verse field for this slot, can be nullptr if we didn't generate a field (i.e. bad name, etc)
		FObjectProperty* SlotProperty = nullptr;
		if (Impl)
		{
			ForEachMaterialProperty(
				this,
				[this, Index, &SlotProperty](const FObjectProperty* MaterialProperty)
				{
					if (SlotProperty != nullptr || MaterialProperty == nullptr || !Impl)
					{
						return;
					}

					if (Impl->GetMaterialSlotIndex(Verse::Names::UEPropToVerseFName(MaterialProperty->GetFName())) == Index)
					{
						SlotProperty = const_cast<FObjectProperty*>(MaterialProperty);
					}
				}
			);
		}

		RelinkMaterialReplication(OldMaterial, InMaterial);

		OnMaterialsChanging();
		Materials[Index] = InMaterial;

		if (SlotProperty)
		{
			SlotProperty->SetObjectPropertyValue_InContainer(this, InMaterial);
			MARK_PROPERTY_DIRTY(this, SlotProperty);
		}

		OnMaterialsChanged();
	}

#if WITH_EDITOR
	void mesh_component::SetMaterialsFromUEMeshComponent(const UMeshComponent* InMeshComponent)
	{
		if (!InMeshComponent || !Impl)
		{
			return;
		}

		// Build a slot -> FObjectProperty index once for this call so we can write through to Verse fields
		TArray<FObjectProperty*> SlotProperties;
		SlotProperties.SetNumZeroed(Materials.Num());
		ForEachMaterialProperty(
			this,
			[this, &SlotProperties](const FObjectProperty* MaterialProperty)
			{
				if (MaterialProperty == nullptr || !Impl)
				{
					return;
				}

				const int32 SlotIndex = Impl->GetMaterialSlotIndex(Verse::Names::UEPropToVerseFName(MaterialProperty->GetFName()));
				if (SlotProperties.IsValidIndex(SlotIndex))
				{
					SlotProperties[SlotIndex] = const_cast<FObjectProperty*>(MaterialProperty);
				}
			}
		);

		const int32 NumSlots = FMath::Min(InMeshComponent->GetNumMaterials(), Materials.Num());

		bool bAnySlotWritten = false;
		for (int32 Idx = 0; Idx < NumSlots; ++Idx)
		{
			UMaterialInterface* SourceMaterial = InMeshComponent->GetMaterial(Idx);
			if (!IsValid(SourceMaterial))
			{
				continue;
			}

			verse::material* NewMaterial = NewObject<verse::material>(this, NAME_None, RF_Transactional | RF_Public);
			NewMaterial->SetAssetPath(SourceMaterial->GetPathName());

			if (!bAnySlotWritten)
			{
				OnMaterialsChanging();
			}
			Materials[Idx] = NewMaterial;

			if (FObjectProperty* SlotProperty = SlotProperties[Idx])
			{
				SlotProperty->SetObjectPropertyValue_InContainer(this, NewMaterial);
				MARK_PROPERTY_DIRTY(this, SlotProperty);
			}

			bAnySlotWritten = true;
		}

		if (bAnySlotWritten)
		{
			OnMaterialsChanged();
		}
	}
#endif //WITH_EDITOR

	void mesh_component::SetCollidable(Eaccessor, bool bInCollidable)
	{
		if (CollidableInternal.Get() != bInCollidable)
		{
			CollidableInternal.Set(bInCollidable, this);
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &CollidableInternal);

			if (PhysicsImpl)
			{
				PhysicsImpl->SetIsCollidable(bInCollidable);
			}

			// The mesh collides differently
			SignalMeshChanged();
		}
	}

	void mesh_component::SetIsVisible(Eaccessor, bool bInVisible)
	{
		if (VisibleInternal.Get() != bInVisible)
		{
			VisibleInternal.Set(bInVisible, this);
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &VisibleInternal);

			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetVisible(Eaccessor, bool bInVisible)
	{
		if (VisibleInternal.Get() != bInVisible)
		{
			VisibleInternal.Set(bInVisible, this);
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &VisibleInternal);
		}
	}

	void mesh_component::SetVisiblePredicts(const bool bInVisible)
	{
		const bool bIsPredictsClient = VersePredicts().IsClientObject(this);

		// No predicts ID: no rollback, so leave it to replication.
		UWorld* World = GetWorld();
		if (!bIsPredictsClient && World && UE::Net::EntityReplicationUtil::IsClientWorld(World))
		{
			return;
		}

		// Server never wrote the counter: seed from what this client shows.
		if (bIsPredictsClient && bVisiblePredicted.GetServerEpoch() == -1 && bVisiblePredicted.GetEpoch() == -1)
		{
			bVisiblePredicted.OnServerValueChanged(VisibleInternal.Get() ? 1 : -1);
		}

		// A repeat would restart the rollback timer and desync the version counts.
		const bool bCurrentVisible = (!bIsPredictsClient && VisibleCounterInternal.Get() == -1) ? VisibleInternal.Get() : static_cast<bool>(bVisiblePredicted);
		if (bCurrentVisible == bInVisible)
		{
			return;
		}

		if (!bVisiblePredicted.Set(bInVisible))
		{
			return;
		}

		if (!bIsPredictsClient)
		{
			VisibleCounterInternal = bVisiblePredicted.GetEpoch();
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &VisibleCounterInternal);
			SetIsVisible(Eaccessor{}, bInVisible);
			return;
		}

		if (VisibleInternal.Get() != bInVisible)
		{
			VisibleInternal.Set(bInVisible, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::ApplyServerVisible()
	{
		// The server's value: its counter, or the seed before that.
		const bool bVisible = static_cast<bool>(bVisiblePredicted);
		if (VisibleInternal.Get() != bVisible)
		{
			VisibleInternal.Set(bVisible, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetQueryable(Eaccessor, bool bInQueryable)
	{
		if (QueryableInternal.Get() != bInQueryable)
		{
			QueryableInternal.Set(bInQueryable, this);
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &QueryableInternal);

			if (PhysicsImpl)
			{
				PhysicsImpl->SetIsQueryable(bInQueryable);
			}

			SetupOverlapConnector();

			// The mesh answers queries differently
			SignalMeshChanged();
		}
	}

	void mesh_component::SetCanAffectNavigation(Eaccessor, bool bInCanAffectNavigation)
	{
		// Navigation is generated server-side only and this value is not replicated.
		CA_CONSTANT_IF(WITH_SERVER_CODE)
		{
			if (CanAffectNavigationInternal.Get() != bInCanAffectNavigation)
			{
				CanAffectNavigationInternal.Set(bInCanAffectNavigation, this);

				if (PhysicsImpl)
				{
					PhysicsImpl->SetCanAffectNavigation(bInCanAffectNavigation);
				}
			}
		}
	}

	FVerseRigidBody* mesh_component::GetVerseRigidBody()
	{
		// A registered physics implementation never puts the rigid body in the physics scene, so the rigid body does not stand for
		// the component. GetRigidBody still returns it, as Verse expects a rigid_body.
		if (IsValid(RigidBodyImpl) && PhysicsImplFactoryKey.IsNone())
		{
			return RigidBodyImpl->GetVerseRigidBody();
		}
		return nullptr;
	}

	const FVerseRigidBody* mesh_component::GetVerseRigidBody() const
	{
		if (IsValid(RigidBodyImpl) && PhysicsImplFactoryKey.IsNone())
		{
			return RigidBodyImpl->GetVerseRigidBody();
		}
		return nullptr;
	}

	FTransform mesh_component::GetTransform() const
	{
		// Resolved once: the texture streamer asks from a worker while the game thread can be clearing the pointer.
		if (const transform_component* Transform = TransformComponent.Get())
		{
			return IsInGameThread() ? Transform->GetGlobalFTransform() : Transform->GetGlobalFTransformDirect();
		}
		return FTransform();
	}

	void mesh_component::OnVisualPropertyChanged() 
	{
		if (Impl)
		{
			Impl->OnVisualPropertyChanged();
		}
	}

	void mesh_component::OnMaterialsChanging()
	{
#if WITH_VERSE_ASSET_PATH_CHECKS
		UnregisterAsMaterialSnapshotConsumer();
#endif // WITH_VERSE_ASSET_PATH_CHECKS
		UnbindMaterialPathReplicated();
	}

	void mesh_component::OnMaterialsChanged()
	{
		// Only an initialized component has a Mass entity holding the snapshot.
		if (IsInitialized())
		{
#if WITH_VERSE_ASSET_PATH_CHECKS
			RegisterAsMaterialSnapshotConsumer();
#endif // WITH_VERSE_ASSET_PATH_CHECKS
			BindMaterialPathReplicated();
		}
		OnVisualPropertyChanged();
		OnMaterialsChangedEvent.Broadcast(*this);
	}

#if WITH_EDITOR
	void mesh_component::BindMeshAssetRedirected()
	{
		UnbindMeshAssetRedirected();
		if (Mesh.Get().IsInitialized())
		{
			Mesh.Get()->AddOnAssetRedirected(FSimpleMulticastDelegate::FDelegate::CreateUObject(this, &mesh_component::OnMeshAssetRedirected));
			BoundMeshRedirect = Mesh.Get().Get();
		}
	}

	void mesh_component::UnbindMeshAssetRedirected()
	{
		if (mesh* BoundMesh = BoundMeshRedirect.GetEvenIfUnreachable())
		{
			BoundMesh->RemoveAllOnAssetRedirected(this);
		}
		BoundMeshRedirect.Reset();
	}

	void mesh_component::OnMeshAssetRedirected()
	{
		if (Impl)
		{
			Impl->OnMeshAssetRedirected();
			RefreshMaterialCache();
		}

		if (Impl && Impl->IsAddedToWorld())
		{
			RefreshCachedLocalBounds();
		}
		else
		{
			const UObject* Asset = GetUEAsset();
			const UStaticMesh* StaticMesh = Cast<UStaticMesh>(Asset);
			if (Asset == nullptr || StaticMesh != nullptr)
			{
				const FBox LocalBox = StaticMesh ? StaticMesh->GetBounds().GetBox() : FBox(FVector::ZeroVector, FVector::ZeroVector);
				if (!FBoundedBox::ToFBox(CachedLocalBounds.Get()).Equals(LocalBox))
				{
					CachedLocalBounds.Init(FBoundedBox::FromFBox(LocalBox), this);
				}
			}
		}

		SignalMeshChanged();
	}
#endif // WITH_EDITOR

	void mesh_component::BindMaterialPathReplicated()
	{
		for (const TObjectPtr<material>& Material : Materials)
		{
			if (Material && Material->CanBindToFirstReplicatedPath(this))
			{
				Material->GetOnAssetPathNameReplicated().AddUObject(this, &mesh_component::OnMaterialPathReplicated);
			}
		}
	}

	void mesh_component::UnbindMaterialPathReplicated()
	{
		for (const TObjectPtr<material>& Material : Materials)
		{
			if (Material)
			{
				Material->GetOnAssetPathNameReplicated().RemoveAll(this);
			}
		}
	}

	void mesh_component::OnMaterialPathReplicated()
	{
		if (Impl)
		{
			// The slots hold the same wrappers, so the implementation is told here that they resolve differently.
			Impl->OnVisualPropertyChanged();
		}
	}

#if WITH_VERSE_ASSET_PATH_CHECKS
	// Registered per slot, so a wrapper in several slots balances out on the matching unregister.
	void mesh_component::RegisterAsMaterialSnapshotConsumer()
	{
		UnregisterAsMaterialSnapshotConsumer();
		RegisteredMaterialSnapshots.Reserve(Materials.Num());
		for (const TObjectPtr<material>& Material : Materials)
		{
			if (Material)
			{
				Material->RegisterSnapshotConsumer();
				RegisteredMaterialSnapshots.Add(Material.Get());
			}
		}
	}

	void mesh_component::UnregisterAsMaterialSnapshotConsumer()
	{
		for (const TWeakObjectPtr<material>& Material : RegisteredMaterialSnapshots)
		{
			if (material* RegisteredMaterial = Material.GetEvenIfUnreachable())
			{
				RegisteredMaterial->UnregisterSnapshotConsumer();
			}
		}
		RegisteredMaterialSnapshots.Reset();
	}

	void mesh_component::RegisterAsMeshSnapshotConsumer()
	{
		UnregisterAsMeshSnapshotConsumer();
		if (Mesh.Get().IsInitialized())
		{
			Mesh.Get()->RegisterSnapshotConsumer();
			RegisteredMeshSnapshot = Mesh.Get().Get();
		}
	}

	void mesh_component::UnregisterAsMeshSnapshotConsumer()
	{
		if (mesh* RegisteredMesh = RegisteredMeshSnapshot.GetEvenIfUnreachable())
		{
			RegisteredMesh->UnregisterSnapshotConsumer();
		}
		RegisteredMeshSnapshot.Reset();
	}
#endif // WITH_VERSE_ASSET_PATH_CHECKS

	void mesh_component::OnRep_Enabled()
	{
		OnEnableChanged();
	}

	void mesh_component::OnRep_CollidableInternal()
	{
		if (PhysicsImpl)
		{
			PhysicsImpl->SetIsCollidable(CollidableInternal.Get());
		}

		// As SetCollidable: the mesh collides differently
		SignalMeshChanged();
	}

	void mesh_component::OnRep_QueryableInternal()
	{
		if (PhysicsImpl)
		{
			PhysicsImpl->SetIsQueryable(QueryableInternal.Get());
		}

		SetupOverlapConnector();

		// As SetQueryable: the mesh answers queries differently
		SignalMeshChanged();
	}
	
	void mesh_component::OnRep_VisibleInternal()
	{
		// Until the server writes the counter, replicated Visible is the rollback value.
		if (VisibleCounterInternal.Get() == -1 && VersePredicts().IsClientObject(this))
		{
			bVisiblePredicted.OnServerValueChanged(VisibleInternal.Get() ? 1 : -1);
		}

		// A newer client prediction keeps showing until the counter or rollback settles it.
		if (FMath::Abs(bVisiblePredicted.GetEpoch()) > FMath::Abs(bVisiblePredicted.GetServerEpoch()))
		{
			VisibleInternal.Set(static_cast<bool>(bVisiblePredicted), this);
		}

		OnVisualPropertyChanged();
	}

	void mesh_component::OnRep_VisibleCounterInternal()
	{
		const FPredictedBool::EPredictionState Prediction = bVisiblePredicted.OnServerValueChanged(VisibleCounterInternal.Get());
		if (FPredictedBool::IsCorrect(Prediction) == false)
		{
			ApplyServerVisible();
		}
	}

	FMeshEntityComponentBaseImpl* mesh_component::GetImplementationOfType(FName InTypeId)
	{
		return Impl && Impl->IsOfType(InTypeId) ? Impl.Get() : nullptr;
	}

	const FMeshEntityComponentBaseImpl* mesh_component::GetImplementationOfType(FName InTypeId) const
	{
		return Impl && Impl->IsOfType(InTypeId) ? Impl.Get() : nullptr;
	}

#if MESH_DRAW_COMMAND_STATS
	void mesh_component::SetMeshDrawCommandStatsCategory(FName InCategory)
	{
		if (Impl)
		{
			Impl->SetMeshDrawCommandStatsCategory(InCategory);
		}
	}
#endif // MESH_DRAW_COMMAND_STATS

	FCustomPrimitiveData* mesh_component::GetCustomPrimitiveDataForWrite()
	{
		return &CustomPrimitiveData;
	}

	void mesh_component::FlushCustomPrimitiveDataToScene()
	{
		if (Impl)
		{
			Impl->FlushCustomPrimitiveDataToScene();
		}
	}

	void mesh_component::SetRenderTransformOverride(const FTransform& InWorldTransform)
	{
		RenderTransformOverride = InWorldTransform;
		if (Impl)
		{
			Impl->OnRenderTransformOverrideChanged();
		}
	}

	void mesh_component::ClearRenderTransformOverride()
	{
		if (!RenderTransformOverride.IsSet())
		{
			return;
		}

		RenderTransformOverride.Reset();
		if (Impl)
		{
			Impl->OnRenderTransformOverrideChanged();
		}
	}

	bool mesh_component::HasRenderPoseOverride() const
	{
		if (RenderTransformOverride.IsSet())
		{
			return true;
		}
		// Asked of the world's movement handler, with no read of the transform: GetBoundedGlobalBox asks on every call.
		const transform_component* EntityTransform = IsInGameThread() ? TransformComponent.Get() : nullptr;
		const UWorld* World = EntityTransform != nullptr ? EntityTransform->GetWorld() : nullptr;
		const IReplicatedMovementHandler* MovementHandler = World != nullptr ? World->GetReplicatedMovementHandler() : nullptr;
		FTransform Drawn;
		return MovementHandler != nullptr && MovementHandler->GetRenderTransform(EntityTransform, Drawn);
	}

	FTransform mesh_component::GetRenderTransform() const
	{
		if (RenderTransformOverride.IsSet())
		{
			return RenderTransformOverride.GetValue();
		}
		// Off the game thread its transform as last computed, as GetTransform() answers there.
		return IsInGameThread() ? UE::SceneGraphAPI::GetRenderGlobalFTransform(GetEntityChecked()) : GetTransform();
	}

	void mesh_component::OnEnableChanged()
	{
		if (Enabled.Get() && IsInScene())
		{
			// An enable goes through the same world presence path as a detail mode change, so the detail mode gate applies to it.
			RefreshWorldPresence();
			if (PhysicsImpl)
			{
				PhysicsImpl->AddToPhysicsScene(GetTransform());
			}
		}
		else
		{
			// Physics leaves before rendering, as on scene removal.
			if (PhysicsImpl)
			{
				PhysicsImpl->RemoveFromPhysicsScene();
			}
			RefreshWorldPresence();
		}

		// The mesh's body joined or left the physics scene
		SignalMeshChanged();

		OnEnabledChangedEvent.Broadcast(*this);
	}

	void mesh_component::SetupOverlapConnector()
	{
		// Overlap updates run only during simulation; OnEndSimulationInternal() is the lifecycle teardown for
		// OverlapUpdateConnector and the overlap listener handles.
		bool bShouldUpdateOverlaps = IsSimulating() && QueryableInternal.Get();

		// If gating on nonzero subscription count is enabled via cvar, then this function might
		// be getting called on a subscription change
		if (bShouldUpdateOverlaps && mesh_component_cvars::UpdateOverlapConnectorWhenSubscriptionChanges.GetValueOnGameThread())
		{
			TNonNullPtr<subscribable_event_intrnl> LocalEntityEnteredEvent = GetEntityEnteredEvent();
			TNonNullPtr<subscribable_event_intrnl> LocalEntityExitedEvent = GetEntityExitedEvent();

			if (!EntityEnteredOverlapListenerHandle.IsValid())
			{
				// Set up the callbacks the first time this is called
				auto OverlapSubscriptionChangedLambda = [WeakThis = MakeWeakObjectPtr(this)](const event&)
				{
					if (mesh_component* Mesh = WeakThis.Get())
					{
						Mesh->SetupOverlapConnector();
					}
				};

				EntityEnteredOverlapListenerHandle = LocalEntityEnteredEvent->AddListenersChangedCallback(
					FEventListenersChanged::CreateLambda(OverlapSubscriptionChangedLambda));
				EntityExitedOverlapListenerHandle = LocalEntityExitedEvent->AddListenersChangedCallback(
					FEventListenersChanged::CreateLambda(OverlapSubscriptionChangedLambda));			
			}

			// We only need to update overlaps if we're queryable and we are listening to entered or exited events
			bShouldUpdateOverlaps = bShouldUpdateOverlaps && (LocalEntityEnteredEvent->HasListeners() || LocalEntityExitedEvent->HasListeners());
		}

		// A physics implementation that cannot report what overlaps the component would only run an empty query every frame,
		// and the events a listener waits for would never come, so the listener is told once instead.
		if (bShouldUpdateOverlaps && PhysicsImpl && !PhysicsImpl->SupportsEntityOverlapEvents())
		{
			bShouldUpdateOverlaps = false;
			const bool bHasOverlapListeners = GetEntityEnteredEvent()->HasListeners() || GetEntityExitedEvent()->HasListeners();
			if (bHasOverlapListeners && !bWarnedUnsupportedEntityOverlapEvents)
			{
				bWarnedUnsupportedEntityOverlapEvents = true;
				UE_LOGF(LogMeshEntityComponent, Warning, "mesh_component '%ls' never raises EntityEnteredEvent or EntityExitedEvent: '%ls' cannot report overlaps. Use the overlapping entity's events.", *GetPathName(), *GetPathNameSafe(GetUEAsset()));
			}
		}

		// Connect/Disconnect the overlap update connector based on bShouldUpdateOverlaps
		if (bShouldUpdateOverlaps && !OverlapUpdateConnector.IsConnected())
		{
			OverlapUpdateConnector = FExecutionManager::Get().RegisterObject(this, &mesh_component::FindOverlaps, FUpdateDependencies());
			// Need to pre-populate the OldOverlaps cache in rigid body, so we can send correctly produce from now on the entered and exited overlaps events
			if (RigidBodyImpl)
			{
				RigidBodyImpl->GenerateOverlapEvents(GetTransform(),{},{},{},{});
			}
		}

		if (!bShouldUpdateOverlaps && OverlapUpdateConnector.IsConnected())
		{
			FExecutionManager::Get().Unregister(OverlapUpdateConnector);
		}
	}

	void mesh_component::SetupUnsupportedCollisionEventsWarning()
	{
		if (!PhysicsImpl || PhysicsImpl->SupportsCollisionEvents())
		{
			return;
		}

		const TStaticArray<subscribable_event_intrnl*, 3> CollisionEvents = GetCollisionEvents();
		for (int32 EventIndex = 0; EventIndex < CollisionEvents.Num(); ++EventIndex)
		{
			if (CollisionEvents[EventIndex] != nullptr && !CollisionEventListenerHandles[EventIndex].IsValid())
			{
				CollisionEventListenerHandles[EventIndex] = CollisionEvents[EventIndex]->AddListenersChangedCallback(FEventListenersChanged::CreateWeakLambda(this, [this](const event&)
				{
					WarnCollisionEventListenersIfUnsupported();
				}));
			}
		}

		WarnCollisionEventListenersIfUnsupported();
	}

	void mesh_component::WarnCollisionEventListenersIfUnsupported()
	{
		if (bWarnedUnsupportedCollisionEvents || !PhysicsImpl || PhysicsImpl->SupportsCollisionEvents())
		{
			return;
		}

		const TStaticArray<subscribable_event_intrnl*, 3> CollisionEvents = GetCollisionEvents();
		if (Algo::AnyOf(CollisionEvents, [](const subscribable_event_intrnl* CollisionEvent) { return CollisionEvent != nullptr && CollisionEvent->HasListeners(); }))
		{
			bWarnedUnsupportedCollisionEvents = true;
			UE_LOGF(LogMeshEntityComponent, Warning, "mesh_component '%ls' never raises CollisionEnteredEvent, CollisionEvent or CollisionExitedEvent: '%ls' does not report contacts.", *GetPathName(), *GetPathNameSafe(GetUEAsset()));
		}
	}

	void mesh_component::FindOverlaps(float)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::FindOverlaps);

		if (!IsValid(RigidBodyImpl))
		{
			return;
		}

		TNonNullPtr<subscribable_event_intrnl> LocalEntityEnteredEvent = GetEntityEnteredEvent();
		TNonNullPtr<subscribable_event_intrnl> LocalEntityExitedEvent = GetEntityExitedEvent();

		// Avoid doing the overlap query if no one is waiting for the results
		if (!LocalEntityEnteredEvent->HasListeners() && !LocalEntityExitedEvent->HasListeners())
		{
			return;
		}

		RigidBodyImpl->GenerateOverlapEvents(GetTransform(),
			// Entity Entered
			[LocalEntityEnteredEvent](entity* EnteredEntity)
			{
				LocalEntityEnteredEvent->Signal(FVerseValue(TNonNullPtr<entity>(EnteredEntity)));
			},
			// Entity Exited
			[LocalEntityExitedEvent](entity* ExitedEntity)
			{
				LocalEntityExitedEvent->Signal(FVerseValue(TNonNullPtr<entity>(ExitedEntity)));
			},
			// Begin Overlap (not supported on mesh_component yet)
			{},
			// End Overlap (not supported on mesh_component yet)
			{});
	}

	void mesh_component::OnCollision(FVerseRigidBody* InRigidBody, const Chaos::FCollisionEventData& CollisionEventData)
	{
		if (RigidBodyImpl && RigidBodyImpl->IsInScene() && ensure(InRigidBody == RigidBodyImpl->GetVerseRigidBody()))
		{
			// TODO: Ideally we would pass VerseRigidBody to DispatchCollisions rather than proxies,
			// but we still need to dispatch events from UEFramework physics objects.
			const FVerseRigidBody* Body = RigidBodyImpl->GetVerseRigidBody();
			const IPhysicsProxyBase* Proxy = Body->GetPhysicsProxy();
			TArrayView<const IPhysicsProxyBase*> Proxies = MakeArrayView(&Proxy, 1);

			const bool bHasPriorContacts = CollisionEventDispatcher.DispatchCollisions(
				Body->GetPhysicsScene(),
				this,
				Proxies,
				GetCollisionEnteredEvent(),
				GetCollisionEvent(),
				GetCollisionExitedEvent(),
				CollisionEventData
			);

			if (bHasPriorContacts)
			{
				InRigidBody->NotifyHadContactThisFrame();
			}
		}
	}

	TNonNullPtr<subscribable_event_intrnl> mesh_component::GetEntityEnteredEvent()
	{
		return CastChecked<subscribable_event_intrnl>(EntityEnteredEvent.Get().GetObject().Get());
	}

	TNonNullPtr<subscribable_event_intrnl> mesh_component::GetEntityExitedEvent()
	{
		return CastChecked<subscribable_event_intrnl>(EntityExitedEvent.Get().GetObject().Get());
	}

	subscribable_event_intrnl* mesh_component::GetCollisionEnteredEvent()
	{
		return Cast<subscribable_event_intrnl>(CollisionEnteredEvent.Get().GetObject().Get());
	}

	subscribable_event_intrnl* mesh_component::GetCollisionExitedEvent()
	{
		return Cast<subscribable_event_intrnl>(CollisionExitedEvent.Get().GetObject().Get());
	}

	subscribable_event_intrnl* mesh_component::GetCollisionEvent()
	{
		return Cast<subscribable_event_intrnl>(CollisionEvent.Get().GetObject().Get());
	}

	TStaticArray<subscribable_event_intrnl*, 3> mesh_component::GetCollisionEvents()
	{
		TStaticArray<subscribable_event_intrnl*, 3> CollisionEvents;
		CollisionEvents[0] = GetCollisionEnteredEvent();
		CollisionEvents[1] = GetCollisionEvent();
		CollisionEvents[2] = GetCollisionExitedEvent();
		return CollisionEvents;
	}

	void mesh_component::OnPropertyChangedFromVerse(verse::string const& PropertyName)
	{
		const FProperty* Property = GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(FString(PropertyName)));
		if (Property == nullptr)
		{
			return;
		}

		MARK_PROPERTY_DIRTY(this, Property);

		// Native properties declared on mesh_component are dispatched here rather than through Impl->SetParameterFromProperty,
		// so all implementations stay consistent and unrelated Verse subclass vars do not trigger render-state rebuilds.
		if (Property->GetOwnerStruct() == StaticClass())
		{
			const void* Member = Property->ContainerPtrToValuePtr<void>(this);
			if (Member == &DetailMode)
			{
				// RefreshWorldPresence() is non-transactional (actor spawn/destroy, streaming, delegate broadcasts);
				// defer to commit when called inside a closed AutoRTFM transaction (runs immediately when open).
				AutoRTFM::OnCommit([WeakThis = TWeakObjectPtr<mesh_component>(this)]()
				{
					if (mesh_component* This = WeakThis.Get())
					{
						This->RefreshWorldPresence();
					}
				});
				return;
			}
			if (Member == &Enabled)
			{
				// OnEnableChanged() is non-transactional (world presence, physics scene add/remove, delegate broadcasts);
				// defer to commit when called inside a closed AutoRTFM transaction (runs immediately when open).
				AutoRTFM::OnCommit([WeakThis = TWeakObjectPtr<mesh_component>(this)]()
				{
					if (mesh_component* This = WeakThis.Get())
					{
						This->OnEnableChanged();
					}
				});
				return;
			}
			if (Member == &CollidableInternal)
			{
				OnRep_CollidableInternal();
				return;
			}
			if (Member == &QueryableInternal)
			{
				OnRep_QueryableInternal();
				return;
			}
			if (Member == &CanAffectNavigationInternal)
			{
				CA_CONSTANT_IF(WITH_SERVER_CODE)
				{
					if (PhysicsImpl)
					{
						PhysicsImpl->SetCanAffectNavigation(CanAffectNavigationInternal.Get());
					}
				}
				return;
			}
			if (Member == &CustomPrimitiveDataDefaultsInternal)
			{
				OnCustomPrimitiveDataDefaultsChanged();
				return;
			}
			if (Member == &Mesh || Member == &bWantsImplementation || Member == &CachedLocalBounds
				|| Member == &EntityEnteredEvent || Member == &EntityExitedEvent
				|| Member == &CollisionEnteredEvent || Member == &CollisionEvent || Member == &CollisionExitedEvent)
			{
				return;
			}

			// Remaining native members on mesh_component are visual properties (VisibleInternal, HiddenInGame, CastShadow, ...).
			// Verse writes to <native> vars do not emit OnPropertyChangedFromVerse, so this serves external callers such as direct property writers.
			OnVisualPropertyChanged();
			return;
		}

		if (Impl)
		{
			Impl->SetParameterFromProperty(Property);
		}
	}

	void mesh_component::RefreshMaterialCache()
	{
		TArray<TObjectPtr<material>> NewMaterials;
		if (Impl)
		{
			// A slot without a generated Verse field, such as a slot named with an invalid Verse identifier, has nothing to read back.
			// Start from the current array so a SetMaterial override on such a slot survives the refresh.
			NewMaterials = Materials;
			NewMaterials.SetNum(Impl->GetNumMaterials());
			OverlayMaterialFields(NewMaterials, false);
		}

		if (Materials != NewMaterials)
		{
			OnMaterialsChanging();
			Materials = MoveTemp(NewMaterials);
			OnMaterialsChanged();
		}

#if WITH_EDITOR
		// Create MIDs for preview worlds such as the Prefab Editor, since they use Archetypes/CDOs.
		if (const UWorld* World = GetWorld(); World && World->WorldType == EWorldType::EditorPreview)
		{
			for (const TObjectPtr<material>& Material : Materials)
			{
				if (Material)
				{
					Material->ConditionalCreateMID();
				}
			}
		}
#endif
	}

	void mesh_component::OverlayMaterialFields(TArray<TObjectPtr<material>>& InOutMaterials, bool bSkipNullFields)
	{
		const bool bResolveSlotClasses = !IsTemplate() && GMaterialSlotClassResolver.IsBound();
		ForEachMaterialProperty(this,
			[this, &InOutMaterials, bSkipNullFields, bResolveSlotClasses](const FObjectProperty* MaterialProperty)
			{
				if (MaterialProperty == nullptr || !Impl)
				{
					return;
				}

				const int32 SlotIndex = Impl->GetMaterialSlotIndex(Verse::Names::UEPropToVerseFName(MaterialProperty->GetFName()));
				if (!InOutMaterials.IsValidIndex(SlotIndex))
				{
					return;
				}

				material* FieldMaterial = Cast<material>(MaterialProperty->GetObjectPropertyValue_InContainer(this));
				if (FieldMaterial && bResolveSlotClasses)
				{
					if (UClass* NewClass = GMaterialSlotClassResolver.Execute(FieldMaterial); NewClass && NewClass != FieldMaterial->GetClass())
					{
						material* Replacement = NewObject<material>(this, NewClass, MakeUniqueObjectName(this, NewClass, TEXT("ResolvedMaterial")));
						Replacement->SetAssetPath(FieldMaterial->GetSoftObjectPtr().ToString());
						RelinkMaterialReplication(FieldMaterial, Replacement);
						MaterialProperty->SetObjectPropertyValue_InContainer(this, Replacement);
						MARK_PROPERTY_DIRTY(this, MaterialProperty);
						FieldMaterial = Replacement;
					}
				}
				if (FieldMaterial != nullptr || !bSkipNullFields)
				{
					InOutMaterials[SlotIndex] = FieldMaterial;
				}
			}
		);
	}

#if WITH_EDITOR
	void mesh_component::RemapMaterialCache(TConstArrayView<FName> OldMaterialSlotNames)
	{
		// The cache is remapped by each old slot's stable name onto that name's new unique index, so an override set
		// purely through SetMaterial, with no backing Verse field, is preserved. The Verse material fields are overlaid
		// afterwards for the slots the remap cannot carry over, such as one an undo brought back. A field that holds nothing
		// leaves its slot alone.
		TArray<TObjectPtr<material>> NewMaterials;
		if (Impl)
		{
			NewMaterials.SetNum(Impl->GetNumMaterials());

			const int32 NumOldSlots = FMath::Min(OldMaterialSlotNames.Num(), Materials.Num());
			for (int32 OldIndex = 0; OldIndex < NumOldSlots; ++OldIndex)
			{
				if (Materials[OldIndex] == nullptr)
				{
					continue;
				}

				const int32 NewIndex = Impl->GetMaterialSlotIndex(OldMaterialSlotNames[OldIndex]);
				if (NewMaterials.IsValidIndex(NewIndex))
				{
					NewMaterials[NewIndex] = Materials[OldIndex];
				}
			}

			OverlayMaterialFields(NewMaterials, true);
		}

		if (Materials != NewMaterials)
		{
			OnMaterialsChanging();
			Materials = MoveTemp(NewMaterials);
			OnMaterialsChanged();
		}
	}
#endif // WITH_EDITOR

#if WITH_EDITOR
	// ConditionalCreateMID refused the preview world materials while the process could not render.
	static UE::RenderCore::FOnRenderingAvailableRegistration GPreviewMeshComponentsRenderingAvailable(ERenderingAvailablePhase::Dependents, []()
	{
		// StaticClass falls back to UObject while the Verse class is unbound, which the iterator would downcast.
		if (mesh_component::StaticClass() == UObject::StaticClass())
		{
			return;
		}

		// Not RedoForAllObjects, which skips templates: preview worlds such as the Prefab Editor use archetypes, and
		// RefreshMaterialCache creates their MIDs too. Objects still being built off the game thread are skipped, as there.
		for (TObjectIterator<mesh_component> It(RF_ClassDefaultObject | RF_BeginDestroyed, EInternalObjectFlags::Garbage | EInternalObjectFlags::Async); It; ++It)
		{
			const UWorld* World = It->GetWorld();
			if (!World || World->WorldType != EWorldType::EditorPreview)
			{
				continue;
			}

			// The slot-aligned cache, as RefreshMaterialCache uses, so overrides on slots without a Verse field are included.
			for (const TObjectPtr<material>& Material : It->GetSlotMaterials())
			{
				if (Material)
				{
					Material->ConditionalCreateMID();
				}
			}
		}
	});
#endif

	bool mesh_component::HasMeshParts()
	{
		bool bHasMeshParts = false;
		ForEachMeshPart([&bHasMeshParts](verse::mesh_part& MeshPart, const FProperty&)
			{
				bHasMeshParts = true;
				return EVisitResult::Stop;
			});
		return bHasMeshParts;
	}

	bool mesh_component::InitMeshParts()
	{
		bool bHasMeshParts = false;
		ForEachMeshPart([this, &bHasMeshParts](verse::mesh_part& MeshPart, const FProperty& Property)
		{
			bHasMeshParts = true;
			const FName MeshPartName = *Property.GetAuthoredName();
			// Owner is set in Verse by this component's field initializer (InitializerSelf), so only check it here.
			const TNonNullPtr<mesh_component>& PartOwner = MeshPart.Owner.Get();
			const mesh_component* PartOwnerPtr = PartOwner.IsInitialized() ? PartOwner.Get() : nullptr;
			ensureMsgf(PartOwnerPtr == this, TEXT("Mesh part %s has owner %s, expected %s"),
				*GetFullNameSafe(&MeshPart), *GetFullNameSafe(PartOwnerPtr), *GetFullNameSafe(this));
			MeshPart.OnInitializedInternal(MeshPartName);
			return EVisitResult::Continue;
		});

#if !UE_BUILD_SHIPPING 
		if (UObject* AssetObject = GetUEAsset())
		{
			if (UStaticMesh* StaticMesh = Cast<UStaticMesh>(AssetObject))
			{
				if (const UMeshPartAssetUserData* UserData = StaticMesh->GetAssetUserData<UMeshPartAssetUserData>())
				{
					FMeshPartValidatorCumulative Validator(UserData);
					FText ErrorMessage;
					ensureMsgf(Validator.IsValid(&ErrorMessage), TEXT("Mesh parts invalid for mesh %s. Validation failed with error: %s"), *GetFName().ToString(), *ErrorMessage.ToString());
				}
			}
		}
#endif

		return bHasMeshParts;
	}

	// TODO: walks the class chain on every visit, though the mesh_part property set is fixed per class.
	// Per-instance caching costs memory on every mesh_component for class-identical data; per-class
	// caching needs invalidation on Verse class reinstancing or the FProperty pointers dangle. Worth
	// doing if it shows in a profile - this is on the per-hit query path via FindMeshPartsForPhysicsObject.
	void mesh_component::ForEachMeshPart(TFunctionRef<EVisitResult(verse::mesh_part&, const FProperty&)> Lambda)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(mesh_component::ForEachMeshPart);

		UVerseClass* CurrentClass = Cast<UVerseClass>(GetClass());
		while (CurrentClass != nullptr)
		{
			for (TFieldIterator<FProperty> It(CurrentClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
			{
				const FProperty* Property = *It;
				auto ExtractMeshPartPropertyValue = [this, Property] -> mesh_part* {
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
					if (const FVRestValueProperty* VerseProperty = CastField<FVRestValueProperty>(Property))
					{
						if (Verse::VClass* VerseClass = VerseProperty->Type.Get().DynamicCast<Verse::VClass>())
						{
							if (UClass* PropertyClass = VerseClass->GetUEType<UClass>())
							{
								if (PropertyClass->IsChildOf<mesh_part>())
								{
									return Cast<mesh_part>(VerseProperty->GetVersePropertyValue_InContainer<TNonNullPtr<UObject>>(this).Get());
								}
							}
						}
					}
#endif
					// Natively bound parts are plain object properties on both VMs
					if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
					{
						if (ObjectProperty->PropertyClass->IsChildOf<mesh_part>())
						{
							return Cast<mesh_part>(ObjectProperty->GetObjectPtrPropertyValue_InContainer(this));
						}
					}
					return nullptr;
				};
				if (verse::mesh_part* MeshPart = ExtractMeshPartPropertyValue())
				{
					if (Lambda(*MeshPart, *Property) == EVisitResult::Stop)
					{
						return;
					}
				}
			}
			CurrentClass = Cast<UVerseClass>(CurrentClass->GetSuperClass());
		}
	}

	TArray<TNonNullPtr<verse::mesh_part>> mesh_component::GetMeshParts() const
	{
		TArray<TNonNullPtr<verse::mesh_part>> Result;

		// Because we don't have a cached mesh_part array (like Materials does), there's not a nice way to know how many mesh_part's there are before iterating
		const_cast<mesh_component*>(this)->ForEachMeshPart([&Result](verse::mesh_part& MeshPart, const FProperty&)
		{
			Result.Add(&MeshPart);
			return EVisitResult::Continue;
		});

		return Result;
	}

	TArray<TNonNullPtr<verse::mesh_part>> mesh_component::GetMeshPartsPredicts() const
	{
		return GetMeshParts();
	}

	/////////////////////////////////////////////////////////////////////////////////
	// FN1 Internal Extensions BEGIN

	FLightingChannels mesh_component::GetLightingChannels() const
	{
		return UE::SceneGraph::MeshVisualization::MakeLightingChannels(GetAffectedByLightingChannel0(), GetAffectedByLightingChannel1(), GetAffectedByLightingChannel2());
	}

	void mesh_component::SetTranslucencySortPriority(const int64 InTranslucencySortPriority)
	{
		if (TranslucencySortPriority.Get() != InTranslucencySortPriority)
		{
			TranslucencySortPriority.Set(InTranslucencySortPriority, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetAffectDynamicIndirectLighting(const bool InAffectDynamicIndirectLighting)
	{
		if (AffectDynamicIndirectLighting.Get() != InAffectDynamicIndirectLighting)
		{
			AffectDynamicIndirectLighting.Set(InAffectDynamicIndirectLighting, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetAffectIndirectLightingWhileHidden(const bool InAffectIndirectLightingWhileHidden)
	{
		if (AffectIndirectLightingWhileHidden.Get() != InAffectIndirectLightingWhileHidden)
		{
			AffectIndirectLightingWhileHidden.Set(InAffectIndirectLightingWhileHidden, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetCastShadow(const bool InCastShadow)
	{
		if (CastShadow.Get() != InCastShadow)
		{
			CastShadow.Set(InCastShadow, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetCastShadowAsTwoSided(const bool InCastShadowAsTwoSided)
	{
		if (CastShadowAsTwoSided.Get() != InCastShadowAsTwoSided)
		{
			CastShadowAsTwoSided.Set(InCastShadowAsTwoSided, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetCastHiddenShadow(const bool InCastHiddenShadow)
	{
		if (CastHiddenShadow.Get() != InCastHiddenShadow)
		{
			CastHiddenShadow.Set(InCastHiddenShadow, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetCastFarShadow(const bool InCastFarShadow)
	{
		if (CastFarShadow.Get() != InCastFarShadow)
		{
			CastFarShadow.Set(InCastFarShadow, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetCastInsetShadow(const bool InCastInsetShadow)
	{
		if (CastInsetShadow.Get() != InCastInsetShadow)
		{
			CastInsetShadow.Set(InCastInsetShadow, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetCastContactShadow(const bool InCastContactShadow)
	{
		if (CastContactShadow.Get() != InCastContactShadow)
		{
			CastContactShadow.Set(InCastContactShadow, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetHiddenInGame(const bool InHiddenInGame)
	{
		if (HiddenInGame.Get() != InHiddenInGame)
		{
			HiddenInGame.Set(InHiddenInGame, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetNeverDistanceCull(const bool InNeverDistanceCull)
	{
		if (NeverDistanceCull.Get() != InNeverDistanceCull)
		{
			NeverDistanceCull.Set(InNeverDistanceCull, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetMaxDrawDistance(const double InMaxDrawDistance)
	{
		const double ClampedMaxDrawDistance = FMath::Max(InMaxDrawDistance, 0.0);
		if (MaxDrawDistance.Get() != ClampedMaxDrawDistance)
		{
			MaxDrawDistance.Set(ClampedMaxDrawDistance, this);
			OnVisualPropertyChanged();
		}
	}

	float mesh_component::GetMaxDrawDistance() const
	{
		// Verse writes skip the setter clamp. NaN and negative values map to 0, which sets no limit
		const double Value = MaxDrawDistance.Get();
		if (Value > 0.0)
		{
			return static_cast<float>(FMath::Min(Value, static_cast<double>(MAX_flt)));
		}
		return 0.0f;
	}

	void mesh_component::SetReceivesDecals(const bool InReceivesDecals)
	{
		if (ReceivesDecals.Get() != InReceivesDecals)
		{
			ReceivesDecals.Set(InReceivesDecals, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetRenderCustomDepth(bool InRenderCustomDepth)
	{
		if (RenderCustomDepth.Get() != InRenderCustomDepth)
		{
			RenderCustomDepth.Set(InRenderCustomDepth, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetCustomDepthStencilValue(int64 InCustomDepthStencilValue)
	{
		if (CustomDepthStencilValue.Get() != InCustomDepthStencilValue)
		{
			CustomDepthStencilValue.Set(InCustomDepthStencilValue, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetAffectedByLightingChannel0(const bool InAffectedByLightingChannel0)
	{
		if (AffectedByLightingChannel0.Get() != InAffectedByLightingChannel0)
		{
			AffectedByLightingChannel0.Set(InAffectedByLightingChannel0, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetAffectedByLightingChannel1(const bool InAffectedByLightingChannel1)
	{
		if (AffectedByLightingChannel1.Get() != InAffectedByLightingChannel1)
		{
			AffectedByLightingChannel1.Set(InAffectedByLightingChannel1, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetAffectedByLightingChannel2(const bool InAffectedByLightingChannel2)
	{
		if (AffectedByLightingChannel2.Get() != InAffectedByLightingChannel2)
		{
			AffectedByLightingChannel2.Set(InAffectedByLightingChannel2, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetVisibleInReflections(bool InVisibleInReflections)
	{
		if (VisibleInReflections.Get() != InVisibleInReflections)
		{
			VisibleInReflections.Set(InVisibleInReflections, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetVisibleInRayTracing(bool InVisibleInRayTracing)
	{
		if (VisibleInRayTracing.Get() != InVisibleInRayTracing)
		{
			VisibleInRayTracing.Set(InVisibleInRayTracing, this);
			OnVisualPropertyChanged();
		}
	}

	void mesh_component::SetEvaluateWorldPositionOffset(bool InEvaluateWorldPositionOffset)
	{
		if (EvaluateWorldPositionOffset.Get() != InEvaluateWorldPositionOffset)
		{
			EvaluateWorldPositionOffset.Set(InEvaluateWorldPositionOffset, this);
			OnVisualPropertyChanged();
		}
	}

	int32 mesh_component::GetWorldPositionOffsetDisableDistance() const
	{
		// Negative values map to 0 (no limit), and values above MAX_int32 saturate.
		return static_cast<int32>(FMath::Clamp<int64>(WorldPositionOffsetDisableDistanceInternal.Get(), 0, MAX_int32));
	}

	int64 mesh_component::GetWorldPositionOffsetDisableDistanceInternal(Eaccessor) const
	{
		return GetWorldPositionOffsetDisableDistance();
	}

	void mesh_component::SetWorldPositionOffsetDisableDistance(int64 InWorldPositionOffsetDisableDistance)
	{
		const int64 ClampedDistance = FMath::Clamp<int64>(InWorldPositionOffsetDisableDistance, 0, MAX_int32);
		const int32 PreviousDistance = GetWorldPositionOffsetDisableDistance();
		// WorldPositionOffsetDisableDistanceInternal stores the raw unclamped int64 (e.g. negative from deserialization),
		// so check it first to normalize the backing value even when the effective clamped distance did not change.
		if (WorldPositionOffsetDisableDistanceInternal.Get() != ClampedDistance)
		{
			WorldPositionOffsetDisableDistanceInternal.Set(ClampedDistance, this);
			if (PreviousDistance != static_cast<int32>(ClampedDistance))
			{
				OnVisualPropertyChanged();
			}
		}
	}

	void mesh_component::SetWorldPositionOffsetDisableDistanceInternal(Eaccessor, int64 InWorldPositionOffsetDisableDistance)
	{
		SetWorldPositionOffsetDisableDistance(InWorldPositionOffsetDisableDistance);
	}

	void mesh_component::SetDetailMode(Edetail_mode InDetailMode)
	{
		if (DetailMode.Get() != InDetailMode)
		{
			DetailMode.Set(InDetailMode, this);

			// Detail mode change is all-or-nothing add/remove, not a render-state-dirty visual tweak,
			// so we don't call OnVisualPropertyChanged here
			RefreshWorldPresence();
		}
	}

	// Writes Values into Data from DataIndex on, following UPrimitiveComponent's SetPrimitiveData: a start index outside
	// [0, NumCustomPrimitiveDataFloats) or no values writes nothing, a gap before the start is zero filled, and values past the
	// last index are dropped. Returns whether Data changed, growing included (the store's size is the Mass ISM batching signal).
	template<typename ElementType>
	static bool WriteCustomPrimitiveDataRange(TArray<ElementType>& Data, int64 DataIndex, TConstArrayView<double> Values)
	{
		constexpr int32 MaxNum = FCustomPrimitiveData::NumCustomPrimitiveDataFloats;
		if (DataIndex < 0 || DataIndex >= MaxNum || Values.IsEmpty())
		{
			return false;
		}

		const int32 Start = static_cast<int32>(DataIndex);
		const int32 NumToSet = FMath::Min(Values.Num(), MaxNum - Start);
		bool bChanged = false;
		if (Data.Num() < Start + NumToSet)
		{
			Data.SetNumZeroed(Start + NumToSet);
			bChanged = true;
		}
		for (int32 Offset = 0; Offset < NumToSet; ++Offset)
		{
			const ElementType Value = static_cast<ElementType>(Values[Offset]);
			if (Data[Start + Offset] != Value)
			{
				Data[Start + Offset] = Value;
				bChanged = true;
			}
		}
		return bChanged;
	}

	// The material a static or skinned mesh asset itself assigns to a slot, which a slot without a Verse material draws; null otherwise.
	// Custom primitive data is only looked up on static and skinned meshes: packed meshes carry per-instance data through their ISM batches.
	static UMaterialInterface* GetAssetSlotMaterial(const UObject* Asset, int32 SlotIndex)
	{
		if (const UStaticMesh* StaticMesh = Cast<UStaticMesh>(Asset))
		{
			return StaticMesh->GetMaterial(SlotIndex);
		}
		if (const USkinnedAsset* SkinnedAsset = Cast<USkinnedAsset>(Asset))
		{
			const TArray<FSkeletalMaterial>& Materials = SkinnedAsset->GetMaterials();
			return Materials.IsValidIndex(SlotIndex) ? Materials[SlotIndex].MaterialInterface.Get() : nullptr;
		}
		return nullptr;
	}

	// The primitive data index of the parameter in the first slot material that has it, as UPrimitiveComponent::GetCustomPrimitiveDataIndexFor*Parameter.
	// A slot without a Verse material (no generated Verse field and no SetMaterial) searches the material the underlying mesh asset references.
	static TOptional<int64> FindCustomPrimitiveDataIndex(const mesh_component& Component, EMaterialParameterType Type, const verse::string& ParameterName)
	{
		const FName Name(ParameterName);
		const TArray<TObjectPtr<material>>& SlotMaterials = Component.GetSlotMaterials();
		const UObject* Asset = Component.GetUEAsset();
		for (int32 SlotIndex = 0; SlotIndex < SlotMaterials.Num(); ++SlotIndex)
		{
			material* Material = SlotMaterials[SlotIndex];
			UMaterialInterface* MaterialInterface = Material ? Material->GetMaterialInterface() : nullptr;
			if (MaterialInterface == nullptr)
			{
				MaterialInterface = GetAssetSlotMaterial(Asset, SlotIndex);
			}
			FMaterialParameterMetadata ParameterMetadata;
			if (MaterialInterface && MaterialInterface->GetParameterValue(Type, FMemoryImageMaterialParameterInfo(Name), ParameterMetadata, EMaterialGetParameterValueFlags::CheckAll))
			{
				if (ParameterMetadata.PrimitiveDataIndex == INDEX_NONE)
				{
					return {};
				}
				return static_cast<int64>(ParameterMetadata.PrimitiveDataIndex);
			}
		}
		return {};
	}

	bool mesh_component::OverlayCustomPrimitiveData(TConstArrayView<double> Values)
	{
		const int32 NumValues = FMath::Min(Values.Num(), static_cast<int32>(FCustomPrimitiveData::NumCustomPrimitiveDataFloats));
		bool bChanged = false;
		if (CustomPrimitiveData.Data.Num() < NumValues)
		{
			CustomPrimitiveData.Data.SetNumZeroed(NumValues);
			bChanged = true;
		}
		for (int32 Index = 0; Index < NumValues; ++Index)
		{
			const float Value = static_cast<float>(Values[Index]);
			if (CustomPrimitiveData.Data[Index] != Value)
			{
				CustomPrimitiveData.Data[Index] = Value;
				bChanged = true;
			}
		}
		return bChanged;
	}

	void mesh_component::InitializeCustomPrimitiveData()
	{
		// Seed the replicated runtime data where it is authored. A client keeps what it received, which arrives before or after this.
		// Like UPrimitiveComponent::OnRegister, an editor re-initialization drops earlier API writes: the slots they covered become zero.
		if (!UE::Net::EntityReplicationUtil::IsClientWorld(GetEntity()))
		{
			const TArray<double>& Defaults = CustomPrimitiveDataDefaultsInternal.Get();
			const int32 NumDefaults = FMath::Min(Defaults.Num(), static_cast<int32>(FCustomPrimitiveData::NumCustomPrimitiveDataFloats));
			TArray<double> Seeded(MakeConstArrayView(Defaults).Left(NumDefaults));
			Seeded.SetNumZeroed(FMath::Max(NumDefaults, CustomPrimitiveDataInternal.Get().Num()));
			SetReplicatedCustomPrimitiveData(MoveTemp(Seeded));
		}

		// Overlay rather than reset: content that never sets custom primitive data has empty defaults, and must keep what sibling
		// components (player_primitive_data_component, gameplay overrides, unit tests) staged before this mesh initialized.
		const TArray<double> Replicated = CustomPrimitiveDataInternal.Get();
		OverlayCustomPrimitiveData(Replicated.IsEmpty() ? CustomPrimitiveDataDefaultsInternal.Get() : Replicated);
	}

	void mesh_component::SetReplicatedCustomPrimitiveData(TArray<double>&& InValues)
	{
		if (CustomPrimitiveDataInternal.Get() != InValues)
		{
			CustomPrimitiveDataInternal.Set(MoveTemp(InValues), this);
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &CustomPrimitiveDataInternal);
		}
	}

	void mesh_component::OnRep_CustomPrimitiveDataInternal()
	{
		// Only the start of the store is the server's: the rest belongs to siblings writing on this client, so it is kept.
		const bool bWasEmpty = CustomPrimitiveData.Data.IsEmpty();
		if (OverlayCustomPrimitiveData(CustomPrimitiveDataInternal.Get()))
		{
			FlushCustomPrimitiveDataToSceneOnCommit(/*bBecameNonEmpty*/ bWasEmpty && !CustomPrimitiveData.Data.IsEmpty());
		}
	}

	void mesh_component::ResetCustomPrimitiveDataToDefaults()
	{
		const TArray<double> Defaults = CustomPrimitiveDataDefaultsInternal.Get();
		const int32 NumReserved = CustomPrimitiveData.Data.Num();
		const int32 NumDefaults = FMath::Min(Defaults.Num(), static_cast<int32>(FCustomPrimitiveData::NumCustomPrimitiveDataFloats));

		CustomPrimitiveData.Data.Reset(FMath::Max(NumDefaults, NumReserved));
		for (int32 Index = 0; Index < NumDefaults; ++Index)
		{
			CustomPrimitiveData.Data.Add(static_cast<float>(Defaults[Index]));
		}
		// Unlike UPrimitiveComponent, keep the store at least as large as before: a sibling reserves slots before the entity enters the
		// scene to keep the mesh off the ISM batched path (player_primitive_data_component), and shrinking would undo that.
		if (CustomPrimitiveData.Data.Num() < NumReserved)
		{
			CustomPrimitiveData.Data.SetNumZeroed(NumReserved);
		}
	}

	void mesh_component::FlushCustomPrimitiveDataToSceneOnCommit(bool bBecameNonEmpty)
	{
		// Delivery touches Mass fragments and render state, which are non-transactional: defer to commit when called inside a closed
		// AutoRTFM transaction (runs immediately when open). The store itself is written in the transaction, so an abort restores it.
		// A store that became non-empty also rebuilds the presentation, as a defaults change does: an empty store let the mesh be
		// Mass ISM batched, where per-primitive data does not render, and the rebuild re-decides that.
		AutoRTFM::OnCommit([WeakThis = TWeakObjectPtr<mesh_component>(this), bBecameNonEmpty]()
		{
			if (mesh_component* This = WeakThis.Get())
			{
				This->FlushCustomPrimitiveDataToScene();
				if (bBecameNonEmpty)
				{
					This->OnVisualPropertyChanged();
				}
			}
		});
	}

	void mesh_component::OnCustomPrimitiveDataDefaultsChanged()
	{
		ResetCustomPrimitiveDataToDefaults();

		// Replicated runtime data is updated following a defaults reset. It keeps covering the slots it covered before, with zeroes
		// filling elements beyond the defaults. Elements never covered are left alone, to preserve sibling component writes on the client.
		const TArray<double>& Defaults = CustomPrimitiveDataDefaultsInternal.Get();
		const int32 NumDefaults = FMath::Min(Defaults.Num(), static_cast<int32>(FCustomPrimitiveData::NumCustomPrimitiveDataFloats));
		TArray<double> Replicated(MakeConstArrayView(Defaults).Left(NumDefaults));
		Replicated.SetNumZeroed(FMath::Max(NumDefaults, CustomPrimitiveDataInternal.Get().Num()));
		SetReplicatedCustomPrimitiveData(MoveTemp(Replicated));

		// As UPrimitiveComponent::SetDefaultCustomPrimitiveData marks the render state dirty, a defaults change rebuilds the presentation,
		// which also re-decides Mass ISM batching now that the store may have become non-empty.
		AutoRTFM::OnCommit([WeakThis = TWeakObjectPtr<mesh_component>(this)]()
		{
			if (mesh_component* This = WeakThis.Get())
			{
				This->FlushCustomPrimitiveDataToScene();
				This->OnVisualPropertyChanged();
			}
		});
	}

	void mesh_component::SetCustomPrimitiveDataDefaults(TConstArrayView<double> InDefaults)
	{
		TArray<double> NewDefaults(InDefaults.Left(FCustomPrimitiveData::NumCustomPrimitiveDataFloats));
		if (CustomPrimitiveDataDefaultsInternal.Get() != NewDefaults)
		{
			CustomPrimitiveDataDefaultsInternal.Set(MoveTemp(NewDefaults), this);
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &CustomPrimitiveDataDefaultsInternal);
			OnCustomPrimitiveDataDefaultsChanged();
		}
	}

	void mesh_component::SetCustomPrimitiveDataDefaultsInternal(Eaccessor, const TArray<double>& InDefaults)
	{
		SetCustomPrimitiveDataDefaults(InDefaults);
	}

	void mesh_component::SetDefaultCustomPrimitiveData(int64 DataIndex, const TArray<double>& Values)
	{
		TArray<double> Defaults = CustomPrimitiveDataDefaultsInternal.Get();
		if (WriteCustomPrimitiveDataRange(Defaults, DataIndex, Values))
		{
			CustomPrimitiveDataDefaultsInternal.Set(MoveTemp(Defaults), this);
			UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &CustomPrimitiveDataDefaultsInternal);
			OnCustomPrimitiveDataDefaultsChanged();
		}
	}

	void mesh_component::SetCustomPrimitiveData(int64 DataIndex, const TArray<double>& Values)
	{
		// The replicated runtime data takes the same range write, so clients receive it; both are written by range rather than copied,
		// so slots outside the range keep what sibling components wrote here.
		TArray<double> Replicated = CustomPrimitiveDataInternal.Get();
		if (WriteCustomPrimitiveDataRange(Replicated, DataIndex, Values))
		{
			SetReplicatedCustomPrimitiveData(MoveTemp(Replicated));
		}

		const bool bWasEmpty = CustomPrimitiveData.Data.IsEmpty();
		if (WriteCustomPrimitiveDataRange(CustomPrimitiveData.Data, DataIndex, Values))
		{
			// A write lands only for a valid index and at least one value, so the store is non-empty afterwards.
			FlushCustomPrimitiveDataToSceneOnCommit(/*bBecameNonEmpty*/ bWasEmpty);
		}
	}

	TOptional<int64> mesh_component::GetCustomPrimitiveDataIndexForScalarParameter(const verse::string& ParameterName) const
	{
		return FindCustomPrimitiveDataIndex(*this, EMaterialParameterType::Scalar, ParameterName);
	}

	TOptional<int64> mesh_component::GetCustomPrimitiveDataIndexForVectorParameter(const verse::string& ParameterName) const
	{
		return FindCustomPrimitiveDataIndex(*this, EMaterialParameterType::Vector, ParameterName);
	}

	void mesh_component::SetScalarParameterForCustomPrimitiveData(const verse::string& ParameterName, double Value)
	{
		if (const TOptional<int64> DataIndex = GetCustomPrimitiveDataIndexForScalarParameter(ParameterName))
		{
			SetCustomPrimitiveData(*DataIndex, { Value });
		}
	}

	void mesh_component::SetVectorParameterForCustomPrimitiveData(const verse::string& ParameterName, const TArray<double>& Values)
	{
		if (const TOptional<int64> DataIndex = GetCustomPrimitiveDataIndexForVectorParameter(ParameterName))
		{
			SetCustomPrimitiveData(*DataIndex, TArray<double>(MakeConstArrayView(Values).Left(4)));
		}
	}

	void mesh_component::RefreshWorldPresence()
	{
		const bool bComponentInScene = IsInScene().IsSet();
		if (!Impl || !bComponentInScene)
		{
			return;
		}

		const bool bWantImplInWorld = UE::SceneGraph::MeshVisualization::ShouldAddToWorld(*this);
		const bool bImplInWorld = Impl->IsAddedToWorld();

		if (bWantImplInWorld && !bImplInWorld)
		{
			RefreshMaterialCache();
			Impl->AddToWorld();
			RefreshCachedLocalBounds();
			// The mesh's bounds now come from the world again
			SignalMeshChanged();
		}
		else if (!bWantImplInWorld && bImplInWorld)
		{
			RefreshCachedLocalBounds();
			Impl->RemoveFromWorld();
			// The mesh's bounds now come from the cached copy
			SignalMeshChanged();
		}
		else if (bImplInWorld)
		{
			Impl->OnDetailModeChanged();
		}
	}

	void mesh_component::OnScalabilitySettingsChanged(const Scalability::FQualityLevels& /*NewLevels*/)
	{
		for (TObjectIterator<mesh_component> It; It; ++It)
		{ 
			mesh_component* Component = *It;
			if (IsValid(Component) && Component->IsInitialized())
			{
				Component->RefreshWorldPresence();
			}
		}
	}

	// FN1 Internal Extensions END
	/////////////////////////////////////////////////////////////////////////////////

	void mesh_component::RegisterDefaultImplementation(FName InAssetClassName, FImplementationFactory InFactory)
	{
		GMeshEntityComponentImplementationsMap.Add(InAssetClassName, MoveTemp(InFactory));
	}

	void mesh_component::UnregisterDefaultImplementation(FName InAssetClassName)
	{
		GMeshEntityComponentImplementationsMap.Remove(InAssetClassName);
	}

	const mesh_component::FImplementationFactory* FindDefaultImplementationFactory(FName InAssetClassName)
	{
		return GMeshEntityComponentImplementationsMap.Find(InAssetClassName);
	}

	void mesh_component::RegisterDefaultPhysicsImplementation(FName InAssetClassName, FPhysicsImplementationFactory InFactory)
	{
		GMeshEntityComponentPhysicsImplementationsMap.Add(InAssetClassName, MoveTemp(InFactory));
	}

	void mesh_component::UnregisterDefaultPhysicsImplementation(FName InAssetClassName)
	{
		GMeshEntityComponentPhysicsImplementationsMap.Remove(InAssetClassName);
	}

#if WITH_EDITOR
	void mesh_component::RegisterEditorDestroyHandler(FName InAssetClassName, FEditorDestroyHandler InHandler)
	{
		GMeshEntityComponentEditorDestroyHandlersMap.Add(InAssetClassName, MoveTemp(InHandler));
	}

	void mesh_component::UnregisterEditorDestroyHandler(FName InAssetClassName)
	{
		GMeshEntityComponentEditorDestroyHandlersMap.Remove(InAssetClassName);
	}

	void mesh_component::OnEditorDestroy()
	{
		Super::OnEditorDestroy();

		if (UObject* Asset = GetUEAsset(); IsValid(Asset))
		{
			if (const FEditorDestroyHandler* Handler = GMeshEntityComponentEditorDestroyHandlersMap.Find(Asset->GetClass()->GetFName()))
			{
				(*Handler)(*this, *Asset);
			}
		}
	}
#endif // WITH_EDITOR
} // verse

// SceneGraphAPI
