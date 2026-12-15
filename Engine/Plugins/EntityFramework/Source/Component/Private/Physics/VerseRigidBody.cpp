// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Physics/VerseRigidBody.h"

#include "Chaos/PhysicsObjectInterface.h"
#include "Containers/Array.h"
#include "Entity.h"
#include "ExecutionManager.h"
#include "MassEngineTypes.h"
#include "EntityMassHelper.h"
#include "MeshBodyInstance.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "Physics/MassEnginePhysicsUtils.h"
#include "Physics/MassPhysicsBodyInstanceOwnership.h"
#include "Physics/PhysicsReplicationCache.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsBodyInstanceOwnerInterface.h"
#include "PhysicsEngine/PhysicsObjectExternalInterface.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "Physics/VersePhysicsScene.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphMassWorldSupport.h"
#include "TransformEntityComponent.h"

namespace verse
{
	FTransform3d GetValidRigidBodyTransform(UObject* InOwner, ECollisionEnabled::Type InCollisionEnabled, const FTransform3d& InTransform);
}

namespace UE::SceneGraphPhysics
{
	void ConfigureMeshBodyInstance(FBodyInstance& BodyInstance, const UBodySetup* BodySetup)
	{
		// The shapes define the mass properties of a mesh part, whatever its Collidable and Queryable settings, so that
		// a part without collision can be simulated with its authored mass
		BodyInstance.bComputeMassFromAllShapes = true;

		// The initial collision profile comes from the settings in the mesh editor, stored on DefaultInstance
		if (BodySetup)
		{
			if (BodySetup->DefaultInstance.GetCollisionProfileName() != UCollisionProfile::CustomCollisionProfileName)
			{
				BodyInstance.SetCollisionProfileName(BodySetup->DefaultInstance.GetCollisionProfileName());
			}
			else
			{
				BodyInstance.SetResponseToChannels(BodySetup->DefaultInstance.GetResponseToChannels());
				BodyInstance.SetObjectType(BodySetup->DefaultInstance.GetObjectType());
			}
		}

		BodyInstance.SetInstanceNotifyRBCollision(true);
	}

	void InitMeshBodyInstance(FBodyInstance& BodyInstance, UBodySetup& BodySetup, const FTransform& Transform, UObject* SourceObject,
		FPhysScene& PhysicsScene, IPhysicsBodyInstanceOwner* BodyInstanceOwner)
	{
		// Here we make sure we don't have zero scale. This still results in a body being made and placed in
		// world (very small) but is consistent with a body scaled to zero.
		const FTransform ValidatedBodyTransform = verse::GetValidRigidBodyTransform(SourceObject, BodyInstance.GetCollisionEnabled(), Transform);

		// @Todo figure out if we want to expose similar concept as mobility
		const FInitBodySpawnParams SpawnParams(
			false,		// bStaticPhysics
			false);		// bPhysicsTypeDeterminesSimulation

		BodyInstance.InitBody(&BodySetup, ValidatedBodyTransform,
			nullptr,	// PrimitiveComponent
			SourceObject,
			&PhysicsScene,
			SpawnParams,
			BodyInstanceOwner);
	}

	void BuildMeshCollisionSettingsFragment(const FCollisionResponseContainer& CollisionResponse, ECollisionEnabled::Type CollisionEnabled, bool bCanAffectNavigation,
		FMassPhysicsCollisionSettingsFragment& OutFragment)
	{
		OutFragment.CollisionResponse = CollisionResponse;
		OutFragment.CollisionType = CollisionEnabled;
		OutFragment.bCanAffectNavigation = bCanAffectNavigation;
	}
} // UE::SceneGraphPhysics

namespace verse
{
	namespace VerseRigidBody::Private
	{
		bool bEnableInitializationInMass = false;
		
		FAutoConsoleVariableRef CVarEnableBodyInstancesInitializationInMass(
			UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName,
			bEnableInitializationInMass,
			TEXT("All body instances added to the scene will be initialized by Mass processors."
				" Set before bodies are created; toggling it at runtime leaves existing bodies with stale Mass physics fragments."));

		// Escape hatch, in case honouring the authored profile regresses content that relied on entity
		// meshes occluding the interact trace. Only affects bodies whose filter data is built after the
		// change, so set it at launch rather than mid-session.
		bool bLegacyForceEntityBodiesBlockInteractTrace = false;

		FAutoConsoleVariableRef CVarLegacyForceEntityBodiesBlockInteractTrace(
			TEXT("SceneGraph.LegacyForceEntityBodiesBlockInteractTrace"),
			bLegacyForceEntityBodiesBlockInteractTrace,
			TEXT("Force every entity rigid body to block FCC_Trace_Interaction regardless of whether its entity is interactable, as builds before this change did."));

		// Logs each entity body's interaction-channel response as it is applied, so a repro log shows which
		// entity meshes occlude the interact trace and why.
		bool bLogInteractCollisionSetup = false;

		FAutoConsoleVariableRef CVarLogInteractCollisionSetup(
			TEXT("SceneGraph.LogEntityInteractCollisionSetup"),
			bLogInteractCollisionSetup,
			TEXT("Log every entity rigid body's FCC_Trace_Interaction response as it is applied, at Display."));

		// Rollback for letting dynamic entity bodies sleep. Builds before this change kept server bodies awake
		// forever, so a sleeping server body is new behaviour for clients that receive its replicated state.
		int32 DynamicPartsNeverSleep = 0;

		FAutoConsoleVariableRef CVarDynamicPartsNeverSleep(
			TEXT("SceneGraph.Physics.DynamicPartsNeverSleep"),
			DynamicPartsNeverSleep,
			TEXT("1: every entity body is set to never sleep when its physics body is created, on server and client."
				" 0: bodies sleep by their physics material. A change applies to physics bodies created after it."
				" A sleep type set through has_ue_physics_properties wins either way."));
	} // VerseRigidBody::Private

	FShouldEntityBlockInteractionTrace& GetShouldEntityBlockInteractionTraceDelegate()
	{
		static FShouldEntityBlockInteractionTrace Delegate;
		return Delegate;
	}

	constexpr double VerseRigidBodyTransformEqualityTolerance = UE_SMALL_NUMBER;

	// Remove any zero scales from the transform to be valid for physics. A physics body with collision disabled
	// (NoCollision) can also be created, for example for a dynamic mesh part, so its scale is also adjusted, but
	// without a warning: a zero scale is a valid way to hide a mesh that has no collision.
	FTransform3d GetValidRigidBodyTransform(UObject* InOwner, ECollisionEnabled::Type InCollisionEnabled, const FTransform3d& InTransform)
	{
		const FVector& Scale = InTransform.GetScale3D();
		if (FMath::IsNearlyZero(Scale.X) || FMath::IsNearlyZero(Scale.Y) || FMath::IsNearlyZero(Scale.Z))
		{
			const FVector NewScale = FVector(
				FMath::IsNearlyZero(Scale.X) ? UE_KINDA_SMALL_NUMBER : Scale.X,
				FMath::IsNearlyZero(Scale.Y) ? UE_KINDA_SMALL_NUMBER : Scale.Y,
				FMath::IsNearlyZero(Scale.Z) ? UE_KINDA_SMALL_NUMBER : Scale.Z);

			UE_CLOGF(InCollisionEnabled != ECollisionEnabled::NoCollision, LogPhysics, Warning,
				"`%ls` scale contains zeroes which is not supported when collision is enabled. "
				"Adjusting Scale: %ls -> %ls",
				*GetNameSafe(InOwner), *Scale.ToString(), *NewScale.ToString());

			return FTransform3d(InTransform.GetRotation(), InTransform.GetLocation(), NewScale);
		}

		return InTransform;
	}

	bool ExtractIsCollidable(ECollisionEnabled::Type CollisionEnabled)
	{
		// TODO: Probe support
		switch (CollisionEnabled)
		{
		case ECollisionEnabled::PhysicsOnly:
			return true;
		case ECollisionEnabled::QueryAndPhysics:
			return true;
		}
		return false;
	}

	bool ExtractIsQueryable(ECollisionEnabled::Type CollisionEnabled)
	{
		switch (CollisionEnabled)
		{
		case ECollisionEnabled::QueryOnly:
			return true;
		case ECollisionEnabled::QueryAndPhysics:
			return true;
		case ECollisionEnabled::QueryAndProbe:
			return true;
		}
		return false;
	}

	// TODO: Probe support
	ECollisionEnabled::Type MakeCollisionEnabled(bool bIsCollidable, bool bIsQueryable)
	{
		if (bIsCollidable && bIsQueryable)
		{
			return ECollisionEnabled::QueryAndPhysics;
		}
		if (bIsCollidable && !bIsQueryable)
		{
			return ECollisionEnabled::PhysicsOnly;
		}
		if (!bIsCollidable && bIsQueryable)
		{
			return ECollisionEnabled::QueryOnly;
		}
		return ECollisionEnabled::NoCollision;
	}

	void FVerseRigidBody::ApplyInteractionTraceResponse()
	{
		// Interactable entities are forced onto the interaction channel, since interactable_component does
		// not require content to author collision for it.
		//
		// Everything else keeps what its profile authored: stock profiles leave custom trace channels at
		// the default from DefaultChannelResponses, ECR_Ignore for FCC_Trace_Interaction, while the Fort*
		// profiles that list the channel still block it.
		//
		// This used to force ECR_Block on every entity body. An entity hit carries no AActor so nothing can
		// filter it out, and the reticle sweep stops on the first result it keeps - so a non-interactable
		// entity shell hid any interactable actor inside it.
		const FShouldEntityBlockInteractionTrace& ShouldBlockDelegate = GetShouldEntityBlockInteractionTraceDelegate();

		const bool bIsInteractable = (Owner != nullptr) && ShouldBlockDelegate.IsBound() && ShouldBlockDelegate.Execute(*Owner);
		const bool bForceBlock = bIsInteractable || VerseRigidBody::Private::bLegacyForceEntityBodiesBlockInteractTrace;

		const ECollisionResponse InteractionResponse = bForceBlock ? ECR_Block : AuthoredInteractionResponse;

		// SetResponseToChannel rebuilds the body's query filter data, so this is safe on a live body.
		GetBodyInstance().SetResponseToChannel(ECC_GameTraceChannel1 /*FCC_Trace_Interaction*/, InteractionResponse);

		UE_CLOGF(VerseRigidBody::Private::bLogInteractCollisionSetup, LogPhysics, Display,
			"[InteractDiag] entity body owner='%ls' entity='%ls' FCC_Trace_Interaction=%ls (authored=%ls, interactable=%d) profile='%ls' collisionEnabled=%ls",
			*GetNameSafe(Owner),
			*GetNameSafe((Owner != nullptr) ? Owner->GetEntity() : nullptr),
			*UEnum::GetValueAsString(InteractionResponse),
			*UEnum::GetValueAsString(AuthoredInteractionResponse),
			bIsInteractable ? 1 : 0,
			*GetBodyInstance().GetCollisionProfileName().ToString(),
			*UEnum::GetValueAsString(GetBodyInstance().GetCollisionEnabled()));
	}

	void UpdateCollisionSettingsFragment(FVerseRigidBody& VerseRigidBody)
	{
		// Deliberately not gated on SceneGraph.Mass.BodyInstancesInitialization.Enabled:
		// navigation relevance (MassEngineNavigationProcessors) reads this fragment regardless of which path initializes the body instance.
		verse::entity* Entity = VerseRigidBody.GetOwner()->GetEntity();

		FMassPhysicsCollisionSettingsFragment CollisionSettingsFragment;
		UE::SceneGraphPhysics::BuildMeshCollisionSettingsFragment(VerseRigidBody.GetCollisionResponseToChannels(), VerseRigidBody.GetCollisionEnabled(),
			VerseRigidBody.GetCanAffectNavigation(), CollisionSettingsFragment);

		UE_LOGF(LogMassEngine, Verbose, "Updating collision settings for '%ls' with collision type '%ls', can affect navigation '%s'"
			, *GetNameSafe(VerseRigidBody.GetOwner()->GetEntity())
			, *UEnum::GetValueAsString(CollisionSettingsFragment.CollisionType)
			, CollisionSettingsFragment.bCanAffectNavigation ? "true" : "false");

		// A silent swap that replaces a value reaches no observer, so consumers learn about the new value from the signal.
		// A swap on an entity that lacks the fragment adds it, which notifies the add observers as well.
		// The bridge raises it where the swap runs and changed the value, which a write made while Mass is processing only knows at the flush.
		UE::SceneGraphAPI::Mass::SwapConstFragmentToShare(Entity, FInstancedStruct::Make(MoveTemp(CollisionSettingsFragment))
			, UE::SceneGraphAPI::Mass::IgnoreChangedResult, EMassSharedFragmentSwapNotification::Silent, UE::Mass::Signals::CollisionSettingsChanged);
	}

	void FVerseRigidBody::AddReferencedObjects(UObject* InOwner, FReferenceCollector& Collector)
	{
		if (FBodyInstance* BodyInstance = SharedBodyInstance.Get())
		{
			Collector.AddPropertyReferences(FBodyInstance::StaticStruct(), BodyInstance, InOwner);
		}
	}

	void FVerseRigidBody::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
	{
		CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FVerseRigidBody));
		if (SharedBodyInstance.IsValid())
		{
			// This appears to never be shared with other instances, modify if that changes
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FBodyInstance) + TSharedPtr<FBodyInstance>::GetReferenceControllerSize());
			SharedBodyInstance->GetBodyInstanceResourceSizeEx(CumulativeResourceSize);
		}
		if (ChaosUserData.IsValid())
		{
			// This appears to never be shared with other instances
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FEntityComponentChaosData) + TSharedPtr<FEntityComponentChaosData>::GetReferenceControllerSize());
		}
	}

	FVerseRigidBodySharedPtr FVerseRigidBody::Make(TNotNull<component*> InOwner, TWeakObjectPtr<UBodySetup> BodySetup, IPhysicsBodyInstanceOwner* BodyInstanceOwner)
	{
		FVerseRigidBody* Body = nullptr;
		if (ensure(BodySetup.IsValid()) && ensure(BodyInstanceOwner != nullptr))
		{
			Body = new FVerseRigidBody(InOwner, MoveTemp(BodySetup), BodyInstanceOwner);
		}
		return FVerseRigidBodySharedPtr(Body);
	}

	FVerseRigidBody::FVerseRigidBody(TNotNull<component*> InOwner, TWeakObjectPtr<UBodySetup> InBodySetup, IPhysicsBodyInstanceOwner* InBodyInstanceOwner)
		: Owner(InOwner)
		, PhysicsScene()
		, SharedBodyInstance(MakeShared<FBodyInstance>())
		, BodySetup(MoveTemp(InBodySetup))
		, BodyInstanceOwner(InBodyInstanceOwner)
		, ChaosUserData(MakeShared<FEntityComponentChaosData>(InOwner))
	{
		FBodyInstance& BodyInstance = GetBodyInstance();

		// What every mesh body starts from, loaded or presented from its metadata
		UE::SceneGraphPhysics::ConfigureMeshBodyInstance(BodyInstance, BodySetup.Get());

		// Remember what content asked for before ApplyInteractionTraceResponse can override it.
		AuthoredInteractionResponse = BodyInstance.GetResponseToChannels().GetResponse(ECC_GameTraceChannel1 /*FCC_Trace_Interaction*/);
	}

	FVerseRigidBody::~FVerseRigidBody()
	{
		// We should have been removed from the scene prior to deletion
		check(!IsInScene());
		check(!GetBodyInstance().IsValidBodyInstance());
	}

	bool FVerseRigidBody::IsInScene() const
	{
		return (PhysicsScene != nullptr);
	}

	bool FVerseRigidBody::HasPhysicsBody() const
	{
		return GetBodyInstance().IsValidBodyInstance();
	}

	bool FVerseRigidBody::IsPhysicsBodyPendingInMass() const
	{
		return bPhysicsBodyPendingInMass;
	}

	bool FVerseRigidBody::MayDeferPhysicsBodyToMass(const entity* Entity)
	{
		// p.Chaos.EnableAsyncInitBody runs the initializer off the game thread: this body caches no creation inputs for that, and
		// the game thread writes to it meanwhile.
		return VerseRigidBody::Private::bEnableInitializationInMass
			&& UE::SceneGraphAPI::Mass::IsMassEnabled()
			&& UE::SceneGraphMass::DoesWorldHostMassSimulation(Entity)
			&& !FPhysScene::SupportsAsyncPhysicsStateCreation();
	}

	bool FVerseRigidBody::NeedsPhysicsBody() const
	{
		// Constraints will also need a physics body when they are supported
		return IsInScene() && ((GetCollisionEnabled() != ECollisionEnabled::NoCollision) || GetIsDynamic());
	}

	FVersePhysicsScene* FVerseRigidBody::GetPhysicsScene() const
	{
		return PhysicsScene;
	}

	void FVerseRigidBody::AddToScene(FVersePhysicsScene* InPhysicsScene, const FTransform3d& InTransform)
	{
		// TODO: Allow adding to multiple scenes
		if (IsInScene() && (PhysicsScene != InPhysicsScene))
		{
			RemoveFromScene();
		}

		if (!IsInScene() && (InPhysicsScene != nullptr))
		{
			PhysicsScene = InPhysicsScene;
			BodyTransform = InTransform;
			UpdateBodyInstance();
		}
	}

	void FVerseRigidBody::RemoveFromScene()
	{
		if (IsInScene())
		{
			TermBodyInstance();
			PhysicsScene = nullptr;
		}
	}

	ECollisionEnabled::Type FVerseRigidBody::GetCollisionEnabled() const
	{
		return GetBodyInstance().GetCollisionEnabled();
	}

	ECollisionChannel FVerseRigidBody::GetCollisionChannel() const
	{
		return GetBodyInstance().GetObjectType();
	}

	const FCollisionResponseContainer& FVerseRigidBody::GetCollisionResponseToChannels() const
	{
		return GetBodyInstance().GetResponseToChannels();
	}

	TArray<Chaos::FPhysicsObject*> FVerseRigidBody::GetAllPhysicsObjects() const
	{
		const FBodyInstance& BodyInstance = GetBodyInstance();
		if (BodyInstance.IsValidBodyInstance())
		{
			return { BodyInstance.GetPhysicsActor()->GetPhysicsObject() };
		}
		return {};
	}

	Chaos::FPhysicsObject* FVerseRigidBody::GetPhysicsObject() const
	{
		const FBodyInstance& BodyInstance = GetBodyInstance();
		return BodyInstance.IsValidBodyInstance() ? BodyInstance.GetPhysicsActor()->GetPhysicsObject() : nullptr;
	}

	bool FVerseRigidBody::OwnsPhysicsObject(const Chaos::FPhysicsObject* InPhysicsObject) const
	{
		if (InPhysicsObject == nullptr)
		{
			return false;
		}

		const FBodyInstance& BodyInstance = GetBodyInstance();
		return BodyInstance.IsValidBodyInstance() && (BodyInstance.GetPhysicsActor()->GetPhysicsObject() == InPhysicsObject);
	}

	IPhysicsProxyBase* FVerseRigidBody::GetPhysicsProxy() const
	{
		return GetBodyInstance().GetPhysicsActor();
	}

	void FVerseRigidBody::UpdateBodyInstance()
	{
		// BodyInstance should handle registration/unregistration of the physics body
		// when settings are changed to require it, but there are a couple problems:
		//	-	it only works for components
		//	-	some state/settings (e.g., transform, velocity) are stored on the 
		//		physics body and cannot be determined without asking the owning object.
		//		In addition, Chaos proxies are destroyed when unregistered.
		//
		// For now we just keep a copy of the transform, but a more general
		// solution would be better. E.g., the system should keep the physics
		// body around so it can store updated state, but can be unregistered
		// and re-registered.
		
		// The physics body is created when the body first needs physics (see NeedsPhysicsBody). It is then kept while
		// the body is in the scene, even if it stops needing physics, for two reasons:
		//	-	it may hold state that the user expects to persist (for example a center of mass or inertia that was
		//		set directly), and keeping the physics body avoids storing that state again here
		//	-	a body that was physical once will probably be physical again, so this avoids the cost of creating
		//		the physics body again
		// So a mesh part that is never physical, such as a prop without collision, never gets a physics body. A physics
		// body without collision (NoCollision) takes part in no contacts and no queries.
		// A physics body Mass has yet to create counts as had: Mass creates it from the settings on the shared body instance,
		// so a change made meanwhile is in the body it creates, and a second request would add nothing.
		// BH-RULE: SetIsDynamic re-tags a pending entity, and the batcher and initializer run in one Mass phase: a request is initialized as formed.
		const bool bHaveBody = HasPhysicsBody() || bPhysicsBodyPendingInMass;
		const bool bWantBody = IsInScene() && (bHaveBody || NeedsPhysicsBody());
		if (bWantBody && !bHaveBody)
		{
			InitBodyInstance();
		}
		else if (!bWantBody && bHaveBody)
		{
			TermBodyInstance();
		}

		if (bWantBody)
		{
			UpdateCollisionSettingsFragment(*this);
		}
	}

	void FVerseRigidBody::InitBodyInstance()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FVerseRigidBody::InitBodyInstance);

		check(PhysicsScene != nullptr);

		FBodyInstance& BodyInstance = GetBodyInstance();

		if (BodyInstance.IsValidBodyInstance())
		{
			return;
		}

		//
		// TODO: This just reuses as much code as possible for now, but could be 
		// greatly simplified if we move away from BodySetup
		//

		if ((PhysicsScene == nullptr) || (PhysicsScene->GetFPhysScene() == nullptr))
		{
			return;
		}

		UBodySetup* ResolvedBodySetup = BodySetup.Get();
		if (!IsValid(ResolvedBodySetup))
		{
			return;
		}

		// Initialization may be deferred to Mass so assigning the values now since
		// external calls must be able to access the BodySetup (e.g., GetCollidable from has_collision interface)
		BodyInstance.BodySetup = ResolvedBodySetup;

		ApplyInteractionTraceResponse();

		// Here we make sure we don't have zero scale. This still results in a body being made and placed in
		// world (very small) but is consistent with a body scaled to zero.
		const FTransform3d ValidatedBodyTransform = GetValidRigidBodyTransform(Owner, BodyInstance.GetCollisionEnabled(), BodyTransform);

		// Deferred to Mass only where the world hosts the Mass simulation, whose phases run the processor that completes the body
		// and reports it to OnMassBodyInstanceInitialized on the game thread.
		// A body whose scale had to be repaired, or whose transform FBodyInstance::ValidateTransform rejects, is created here:
		// the Mass batch initializer would reject such a transform and report it a frame later. So is a body Mass could not
		// create once: its entity stays initialized for Mass, which batches it no more.
		verse::entity* Entity = GetOwner()->GetEntity();
		if (MayDeferPhysicsBodyToMass(Entity)
			&& !bMassCouldNotCreatePhysicsBody
			&& ValidatedBodyTransform.GetScale3D() == BodyTransform.GetScale3D()
			&& FBodyInstance::ValidateTransform(ValidatedBodyTransform, GetNameSafe(Owner), ResolvedBodySetup))
		{
			// The owner and the source object reach the body before its physics actor exists, as on the direct path below: the
			// creation-time material, the proxy owner and the shape filter's owner id come from them.
			FMassPhysicsBodyInstanceFragment BodyFragment(SharedBodyInstance.ToSharedRef());
			UObject* LivenessObject = BodyInstanceOwner->GetSourceObject();
			BodyFragment.BodyInstanceOwnerObject = LivenessObject != nullptr ? LivenessObject : GetOwner();
			BodyFragment.BodyInstanceOwner = BodyInstanceOwner;
			BodyFragment.SourceObject = Owner;
			BodyFragment.OnInitialized = FMassPhysicsBodyInstanceInitializedDelegate::CreateSP(this, &FVerseRigidBody::OnMassBodyInstanceInitialized);
			BodyFragment.ChaosUserDefinedEntity = ChaosUserData;

			UE::SceneGraphAPI::Mass::AddFragmentInstance(Entity, FConstStructView::Make(BodyFragment));
			if (BodyInstance.bSimulatePhysics)
			{
				ensureMsgf(!bStrictlyStatic, TEXT("Inconsistent values: body can't be simulated if set as strictly static"));
				UE::SceneGraphAPI::Mass::AddTag<FMassPhysicsSimulatedBodyTag>(Entity);
			}
			if (!bStrictlyStatic)
			{
				UE::SceneGraphAPI::Mass::AddTag<FMassPhysicsDynamicBodyTag>(Entity);
			}
			// Collision and dynamic changes are written to the live body by this class, so Mass must not re-initialize it.
			UE::SceneGraphAPI::Mass::AddTag<FMassPhysicsBodyInstanceOwnerManagedTag>(Entity);
			bPhysicsBodyPendingInMass = true;
			return;
		}

		// Create the body.
		UE::SceneGraphPhysics::InitMeshBodyInstance(BodyInstance, *ResolvedBodySetup, ValidatedBodyTransform, Owner, *PhysicsScene->GetFPhysScene(), BodyInstanceOwner);

		if (Chaos::FSingleParticlePhysicsProxy* ProxyHandle = BodyInstance.GetPhysicsActor())
		{
			{
				TArray<Chaos::FPhysicsObjectHandle> PhysicsObjects{ ProxyHandle->GetPhysicsObject() };
				FLockedWritePhysicsObjectExternalInterface Interface = FPhysicsObjectExternalInterface::LockWrite(PhysicsObjects);
				Interface->SetUserDefinedEntity(PhysicsObjects, ChaosUserData.Get());
			}

			OnPhysicsBodyCreated();
		}
	}

	void FVerseRigidBody::OnPhysicsBodyCreated()
	{
		Chaos::FSingleParticlePhysicsProxy* ProxyHandle = GetBodyInstance().GetPhysicsActor();
		check(ProxyHandle != nullptr);
		check(PhysicsScene != nullptr);

		PhysicsScene->RegisterProxy(ProxyHandle, this);
		ApplySleepType();

		// Outside the write lock: listeners may take their own scene lock
		OnBodyEvent.Broadcast(*this, EVerseRigidBodyEvent::BodyInstanceCreated, ProxyHandle->GetPhysicsObject());
	}

	void FVerseRigidBody::OnPhysicsBodyDestroying()
	{
		Chaos::FSingleParticlePhysicsProxy* ProxyHandle = GetBodyInstance().GetPhysicsActor();
		check(ProxyHandle != nullptr);
		check(PhysicsScene != nullptr);

		{
			PhysicsScene->UnregisterProxy(ProxyHandle);

			TArray<Chaos::FPhysicsObjectHandle> PhysicsObjects{ ProxyHandle->GetPhysicsObject() };
			FLockedWritePhysicsObjectExternalInterface Interface = FPhysicsObjectExternalInterface::LockWrite(PhysicsObjects);
			Interface->SetUserDefinedEntity(PhysicsObjects, nullptr);
		}

		// Before TermBody frees the handle. Outside the write lock: listeners may take their own scene lock
		OnBodyEvent.Broadcast(*this, EVerseRigidBodyEvent::BodyInstanceDestroying, ProxyHandle->GetPhysicsObject());
	}

	void FVerseRigidBody::OnMassBodyInstanceInitialized(FBodyInstance& InBodyInstance, const EMassPhysicsBodyInstanceInitializationResult Result)
	{
		if (&InBodyInstance != SharedBodyInstance.Get())
		{
			// The body left the scene while this request was in flight, and TermBodyInstance left the instance to this report.
			UE::MassEngine::Physics::TermBodyInstances({&InBodyInstance});
			return;
		}

		bPhysicsBodyPendingInMass = false;
		UE_LOGF(LogMassEngine, Verbose, "Mass body initialization of '%ls' ended with %ls", *GetNameSafe(GetOwner()->GetEntity()), LexToString(Result));

		// Only FVersePhysicsScene::ReleaseOnOwnerDestroy leaves the scene without TermBodyInstance, once the solver is gone: nothing to do.
		if (!IsInScene())
		{
			return;
		}

		// A body that only stopped needing physics meanwhile keeps the one Mass made, as UpdateBodyInstance keeps a body once it is made.
		if (Result == EMassPhysicsBodyInstanceInitializationResult::Created && ensure(InBodyInstance.IsValidBodyInstance()))
		{
			OnPhysicsBodyCreated();
			return;
		}

		// Mass could not create the body: no mesh to batch it with, a transform it rejects, or no collision geometry. The
		// direct path creates it now from the same settings where it can, and fails as Mass did on a mesh without geometry.
		bMassCouldNotCreatePhysicsBody = true;
		InitBodyInstance();
		if (!HasPhysicsBody())
		{
			// Listeners that waited for the body stop waiting.
			OnBodyEvent.Broadcast(*this, EVerseRigidBodyEvent::BodyInstanceNotCreated, nullptr);
		}
	}

	void FVerseRigidBody::SetSleepTypeOverride(Chaos::ESleepType InSleepType)
	{
		SleepTypeOverride = InSleepType;
		ApplySleepType();
	}

	void FVerseRigidBody::ApplySleepType()
	{
		// Written through the game-thread particle so the value travels in the DynamicMisc group the game
		// thread pushes. A value written on the physics-thread handle alone is replaced by the next push of
		// that group (gravity, CCD, wake, sleep). Written once per physics body, when it is created, and again
		// only when the override changes: a sleep type written straight to the proxy by other code (Coronado's
		// SetSleepingMode) then lasts for the life of the physics body, as it did before this default existed.
		if (Chaos::FSingleParticlePhysicsProxy* Proxy = GetBodyInstance().GetPhysicsActor())
		{
			const Chaos::ESleepType DefaultSleepType = (VerseRigidBody::Private::DynamicPartsNeverSleep != 0) ? Chaos::ESleepType::NeverSleep : Chaos::ESleepType::MaterialSleep;
			Proxy->GetGameThreadAPI().SetSleepType(SleepTypeOverride.Get(DefaultSleepType));
		}
	}

	void FVerseRigidBody::TermBodyInstance()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FVerseRigidBody::TermBodyInstance);

		// Remove Mass fragments/tags unconditionally - they may have been added by InitBodyInstance's early-return path (deferred to Mass)
		// before InitBody was called, so they can exist even when IsValidBodyInstance() is false. The initialized tag too: the
		// owner-managed tag keeps UMassPhysicsBodyInstanceReInitializer from clearing it, and the batcher skips an entity that has it.
		verse::entity* Entity = GetOwner()->GetEntity();
		UE::SceneGraphAPI::Mass::RemoveElements<FMassPhysicsCollisionSettingsFragment, FMassPhysicsBodyInstanceFragment, FMassPhysicsSimulatedBodyTag, FMassPhysicsDynamicBodyTag
			, FMassPhysicsBodyInstanceOwnerManagedTag, FMassPhysicsBodyInstanceInitializedTag>(Entity);

		// BH-RULE: TermBody clears BodySetup on every terminated body and InitBodyInstance assigns it again first; the request owns the old instance.
		// A request in flight holds the instance and reports on it later; OnMassBodyInstanceInitialized terminates what it made. A
		// fresh instance with the same settings takes over here, so a request made before that report is not confused with it.
		const bool bWasPendingInMass = bPhysicsBodyPendingInMass;
		if (bWasPendingInMass)
		{
			const TSharedRef<FBodyInstance> FreshBodyInstance = MakeShared<FBodyInstance>();
			FBodyInstance::StaticStruct()->CopyScriptStruct(&FreshBodyInstance.Get(), SharedBodyInstance.Get()); // -BH
			// The reflected settings copy; the mass flag and the per-shape collision overrides, written while the body waited, are not.
			FreshBodyInstance->bComputeMassFromAllShapes = SharedBodyInstance->bComputeMassFromAllShapes;
			FreshBodyInstance->CopyShapeCollisionEnabledOverrides(*SharedBodyInstance); // -BH
			SharedBodyInstance = FreshBodyInstance; // -BH
		}
		bPhysicsBodyPendingInMass = false;
		bMassCouldNotCreatePhysicsBody = false;
		bHasExplicitInertia = false;
		if (bWasPendingInMass)
		{
			// Listeners that waited for the body stop waiting; the body it gets next starts from the entity transform.
			OnBodyEvent.Broadcast(*this, EVerseRigidBodyEvent::PendingBodyInstanceCancelled, nullptr);
		}

		FBodyInstance& BodyInstance = GetBodyInstance();

		// Always unregister the proxy from ValidProxies regardless of body instance validity.
		// If IsValidBodyInstance() is false when TermBodyInstance is called, the proxy would
		// remain in ValidProxies after its memory is freed, causing IsValidProxy() to crash
		// when collision events are dispatched on the game thread.
		if (BodyInstance.GetPhysicsActor() != nullptr)
		{
			OnPhysicsBodyDestroying();
		}

		if (BodyInstance.IsValidBodyInstance())
		{
			// We tell the BodyInstance to shut down the physics-engine data.
			BodyInstance.TermBody();
		}
	}

	void FVerseRigidBody::SetTransform(const FTransform3d& InTransform)
	{
		if (!bInPostPhysicsTick)
		{
			if (!BodyTransform.Equals(InTransform, VerseRigidBodyTransformEqualityTolerance))
			{
				FBodyInstance& BodyInstance = GetBodyInstance();
				BodyTransform = InTransform;
				BodyInstance.SetBodyTransform(BodyTransform, ETeleportType::ResetPhysics);
				BodyInstance.UpdateBodyScale(BodyTransform.GetScale3D());
			}
		}
	}

	void FVerseRigidBody::UpdateTransform(const FTransform3d& InTransform)
	{
		if (!bInPostPhysicsTick)
		{
			if (!BodyTransform.Equals(InTransform, VerseRigidBodyTransformEqualityTolerance))
			{
				FBodyInstance& BodyInstance = GetBodyInstance();
				BodyTransform = InTransform;
				BodyInstance.SetBodyTransform(BodyTransform, ETeleportType::TeleportPhysics);
				BodyInstance.UpdateBodyScale(BodyTransform.GetScale3D());
			}
		}
	}

	bool FVerseRigidBody::IsSleeping() const
	{
		const FBodyInstance& BodyInstance = GetBodyInstance();
		return IsInScene() && BodyInstance.IsInstanceSimulatingPhysics() && !BodyInstance.IsInstanceAwake();
	}

	bool FVerseRigidBody::GetIsDynamic() const
	{
		// Note that we don't return IsInstanceSimulatingPhysics since it will not return a consistent
		// value after calling SetIsDynamic if the initialization was not completed yet.
		return GetBodyInstance().bSimulatePhysics;
	}

	void FVerseRigidBody::SetIsDynamic(const bool bInIsDynamic)
	{
		const bool bWasDynamic = GetIsDynamic();

		FBodyInstance& BodyInstance = GetBodyInstance();
		BodyInstance.bStartAwake = true;
		BodyInstance.SetInstanceSimulatePhysics(bInIsDynamic);

		// Making the body dynamic creates its physics body if it has none. The simulate flag is already set, so the
		// physics body is created as dynamic.
		UpdateBodyInstance();

		UE_CLOGF(bInIsDynamic && bStrictlyStatic, LogPhysics, Log
			, "Unexpected request: body can't be simulated if set as strictly static (no mesh parts in the mesh_component; might be due to an obsolete rigid_body_component)."
			" The current implementation doesn't support that scenario so if this is needed we need to re-initialize the body instance");

		if (PhysicsScene)
		{
			verse::entity* Entity = GetOwner()->GetEntity();
			if (bInIsDynamic)
			{
				PhysicsScene->AddDynamicRigidBody(AsShared());
				UE::SceneGraphAPI::Mass::AddTag<FMassPhysicsSimulatedBodyTag>(Entity);
			}
			else
			{
				PhysicsScene->RemoveDynamicRigidBody(AsShared());
				UE::SceneGraphAPI::Mass::RemoveTag<FMassPhysicsSimulatedBodyTag>(Entity);
			}
		}

		if (GetIsDynamic() != bWasDynamic)
		{
			OnBodyEvent.Broadcast(*this, EVerseRigidBodyEvent::IsDynamicChanged, GetPhysicsObject());
		}
	}

	void FVerseRigidBody::SetIsCollidable(bool bInEnabled)
	{
		FBodyInstance& BodyInstance = GetBodyInstance();
		const ECollisionEnabled::Type CollisionEnabled = BodyInstance.GetCollisionEnabled();
		const ECollisionEnabled::Type NewCollisionEnabled = MakeCollisionEnabled(bInEnabled, ExtractIsQueryable(CollisionEnabled));
		if (CollisionEnabled != NewCollisionEnabled)
		{
			BodyInstance.SetCollisionEnabled(NewCollisionEnabled);
			UpdateBodyInstance();
		}
	}

	void FVerseRigidBody::SetIsQueryable(bool bInEnabled)
	{
		FBodyInstance& BodyInstance = GetBodyInstance();
		const ECollisionEnabled::Type CollisionEnabled = BodyInstance.GetCollisionEnabled();
		const ECollisionEnabled::Type NewCollisionEnabled = MakeCollisionEnabled(ExtractIsCollidable(CollisionEnabled), bInEnabled);
		if (CollisionEnabled != NewCollisionEnabled)
		{
			BodyInstance.SetCollisionEnabled(NewCollisionEnabled);
			UpdateBodyInstance();
		}
	}

	void FVerseRigidBody::SetIsStrictlyStatic(bool bInStrictlyStatic)
	{
		bStrictlyStatic = bInStrictlyStatic;
	}

	void FVerseRigidBody::SetCollisionProfile(ECollisionChannel InChannel, const FCollisionResponseContainer& InResponses)
	{
		FBodyInstance& BodyInstance = GetBodyInstance();
		BodyInstance.SetObjectType(InChannel);
		BodyInstance.SetResponseToChannels(InResponses);

		// The incoming responses are the newly authored intent.
		AuthoredInteractionResponse = InResponses.GetResponse(ECC_GameTraceChannel1 /*FCC_Trace_Interaction*/);

		ApplyInteractionTraceResponse();

		// UpdateBodyInstance doesn't need to be called, but we need to update our collision settings fragment
		UpdateCollisionSettingsFragment(*this);
	}

	void FVerseRigidBody::RefreshInteractionTraceResponse()
	{
		// A body outside a scene, or with collision off, has no physics body; InitBodyInstance applies the response when it
		// gets one. Refreshing it here would only give a collision settings fragment to an entity that UpdateBodyInstance
		// leaves without one, and signal a collision change nothing needs.
		if (!IsInScene() || GetCollisionEnabled() == ECollisionEnabled::NoCollision)
		{
			return;
		}

		ApplyInteractionTraceResponse();

		// The collision settings fragment mirrors the body's responses, so keep it in step.
		UpdateCollisionSettingsFragment(*this);
	}

	void FVerseRigidBody::SetCanAffectNavigation(bool bInCanAffectNavigation)
	{
		if (bCanAffectNavigation == bInCanAffectNavigation)
		{
			return;
		}

		bCanAffectNavigation = bInCanAffectNavigation;

		UpdateCollisionSettingsFragment(*this);
	}

	double FVerseRigidBody::GetMassInKg() const
	{
		return GetBodyInstance().GetBodyMass();
	}

	void FVerseRigidBody::SetMassInKg(const double NewValue)
	{
		const float NewMass = static_cast<float>(NewValue);
		if (!FMath::IsFinite(NewMass) || NewMass <= 0.0f)
		{
			return;
		}

		// Match BodyUtils::ApplyMassPropertiesModifiers's 1 g minimum so live writes and re-enabled bodies agree.
		constexpr float MinMassInKg = 0.001f;
		const float ClampedMass = FMath::Max(NewMass, MinMassInKg);

		// Store the override so re-creating the body instance (e.g. disable/re-enable) preserves it,
		// and write mass directly to the live Chaos particle so explicit SetInertia/SetLocalMassTranslation
		// writes on the particle are not clobbered by UpdateMassProperties().
		FBodyInstance& BodyInstance = GetBodyInstance();
		BodyInstance.SetMassOverride(ClampedMass, true);
		if (BodyInstance.IsValidBodyInstance())
		{
			const bool bScaleInertia = !bHasExplicitInertia;
			FPhysicsCommand::ExecuteWrite(BodyInstance.GetPhysicsActor(), [ClampedMass, bScaleInertia](const FPhysicsActorHandle& Actor) -> void
			{
				if (FPhysicsInterface::IsRigidBody(Actor))
				{
					const float OldMass = FPhysicsInterface::GetMass_AssumesLocked(Actor);
					FPhysicsInterface::SetMass_AssumesLocked(Actor, ClampedMass);
					if (bScaleInertia && OldMass > 0.0f && !FMath::IsNearlyZero(OldMass))
					{
						const float MassRatio = ClampedMass / OldMass;
						const FVector CurrentInertia = FPhysicsInterface::GetLocalInertiaTensor_AssumesLocked(Actor);
						const FVector3f ScaledInertia(
							static_cast<float>(CurrentInertia.X) * MassRatio,
							static_cast<float>(CurrentInertia.Y) * MassRatio,
							static_cast<float>(CurrentInertia.Z) * MassRatio);
						if (FMath::IsFinite(ScaledInertia.X) && FMath::IsFinite(ScaledInertia.Y) && FMath::IsFinite(ScaledInertia.Z)
							&& ScaledInertia.X > UE_SMALL_NUMBER && ScaledInertia.Y > UE_SMALL_NUMBER && ScaledInertia.Z > UE_SMALL_NUMBER)
						{
							FPhysicsInterface::SetMassSpaceInertiaTensor_AssumesLocked(Actor, FVector(ScaledInertia));
						}
					}
				}
			});
		}
	}

	FVector FVerseRigidBody::GetGlobalMassTranslation() const
	{
		return GetBodyInstance().GetCOMPosition();
	}

	void FVerseRigidBody::SetGlobalMassTranslation(const FVector NewValue)
	{
		FPhysicsCommand::ExecuteWrite(GetBodyInstance().GetPhysicsActor(), [&](const FPhysicsActorHandle& Actor)
		{
			if (FPhysicsInterface::IsRigidBody(Actor))
			{
				FTransform ComTransform = FPhysicsInterface::GetComTransform_AssumesLocked(Actor);
				const FTransform ComTransformLocal = FPhysicsInterface::GetComTransformLocal_AssumesLocked(Actor);
				ComTransform.SetTranslation(NewValue);
				const FTransform GlobalPose = ComTransformLocal.Inverse() * ComTransform;
				FPhysicsInterface::SetGlobalPose_AssumesLocked(Actor, GlobalPose);
			}
		});

		// Notify physics replication that we have forced a transform change. No-op on clients.
		if (FPhysScene* Scene = GetBodyInstance().GetPhysicsScene())
		{
			FPhysicsReplicationCache::RegisterTeleport(GetBodyInstance().GetPhysicsActor(), Scene);
		}
	}

	FVector FVerseRigidBody::GetLocalMassTranslation() const
	{
		FTransform ComTransformLocal;
		FPhysicsCommand::ExecuteRead(GetBodyInstance().GetPhysicsActor(), [&](const FPhysicsActorHandle& Actor)
		{
			if (FPhysicsInterface::IsRigidBody(Actor))
			{
				ComTransformLocal = FPhysicsInterface::GetComTransformLocal_AssumesLocked(Actor);
			}
		});
		return ComTransformLocal.GetTranslation();
	}

	void FVerseRigidBody::SetLocalMassTranslation(const FVector NewValue)
	{
		FPhysicsCommand::ExecuteWrite(GetBodyInstance().GetPhysicsActor(), [&](const FPhysicsActorHandle& Actor)
		{
			if (FPhysicsInterface::IsRigidBody(Actor))
			{
				FTransform ComTransformLocal = FPhysicsInterface::GetComTransformLocal_AssumesLocked(Actor);
				ComTransformLocal.SetTranslation(NewValue);
				FPhysicsInterface::SetComTransformLocal_AssumesLocked(Actor, ComTransformLocal);
			}
		});
	}

	FVector FVerseRigidBody::GetInertia() const
	{
		return GetBodyInstance().GetBodyInertiaTensor();
	}

	void FVerseRigidBody::SetInertia(const FVector NewValue)
	{
		FPhysicsCommand::ExecuteWrite(GetBodyInstance().GetPhysicsActor(), [this, NewValue](const FPhysicsActorHandle& Actor) -> void
		{
			if (FPhysicsInterface::IsRigidBody(Actor))
			{
				bHasExplicitInertia = true;
				FPhysicsInterface::SetLocalInertiaTensor_AssumesLocked(Actor, NewValue);
			}
		});
	}

	FQuat FVerseRigidBody::GetRotationOfMass() const
	{
		return GetBodyInstance().GetMassSpaceLocal().GetRotation();
	}

	void FVerseRigidBody::SetRotationOfMass(const FQuat NewValue)
	{
		// TODO
		ensureMsgf(false, TEXT("Unimplemented"));
	}

	FVector FVerseRigidBody::GetGlobalTranslation() const
	{
		return GetBodyInstance().GetUnrealWorldTransform().GetTranslation();
	}

	void FVerseRigidBody::SetGlobalTranslation(const FVector NewValue)
	{
		FBodyInstance& BodyInstance = GetBodyInstance();
		FTransform Transform = BodyInstance.GetUnrealWorldTransform();
		Transform.SetTranslation(NewValue);
		BodyInstance.SetBodyTransform(Transform, ETeleportType::TeleportPhysics);
	}

	FQuat FVerseRigidBody::GetGlobalRotation() const
	{
		return GetBodyInstance().GetUnrealWorldTransform().GetRotation();
	}

	void FVerseRigidBody::SetGlobalRotation(const FQuat NewValue)
	{
		FBodyInstance& BodyInstance = GetBodyInstance();
		FTransform Transform = BodyInstance.GetUnrealWorldTransform();
		Transform.SetRotation(NewValue);
		BodyInstance.SetBodyTransform(Transform, ETeleportType::TeleportPhysics);
	}

	FVector FVerseRigidBody::GetLinearVelocity() const
	{
		return GetBodyInstance().GetUnrealWorldVelocity();
	}

	void FVerseRigidBody::SetLinearVelocity(const FVector NewValue)
	{
		GetBodyInstance().SetLinearVelocity(NewValue, false);
	}

	FVector FVerseRigidBody::GetAngularVelocity() const
	{
		return GetBodyInstance().GetUnrealWorldAngularVelocityInRadians();
	}

	void FVerseRigidBody::SetAngularVelocity(const FVector NewValue)
	{
		GetBodyInstance().SetAngularVelocityInRadians(NewValue, false);
	}

	void FVerseRigidBody::SetGravityGroupIndex(const int64 NewValue)
	{
		FBodyInstance& BodyInstance = GetBodyInstance();
		const bool bGroupChanged = (BodyInstance.GravityGroupIndex != NewValue);
		BodyInstance.SetGravityGroupIndex(NewValue);

		// A sleeping body is not integrated, so a new gravity direction or strength would never move it.
		if (bGroupChanged && BodyInstance.bSimulatePhysics)
		{
			BodyInstance.WakeInstance();
		}
	}

	void FVerseRigidBody::SetMaxAngularVelocityInRadians(const double NewValue)
	{
		GetBodyInstance().SetMaxAngularVelocityInRadians(NewValue, false, true);
	}

	void FVerseRigidBody::AddLinearImpulse(const FVector& LinearImpulseVector)
	{
		GetBodyInstance().AddImpulse(LinearImpulseVector, false);
	}

	void FVerseRigidBody::AddAngularImpulse(const FVector& AngularImpulseVector)
	{
		GetBodyInstance().AddAngularImpulseInRadians(AngularImpulseVector, false);
	}

	FPhysicsActorHandle FVerseRigidBody::GetPhysicsActor()
	{
		return GetBodyInstance().GetPhysicsActor();
	}

	const UBodySetup* FVerseRigidBody::GetBodySetup() const
	{
		return BodySetup.Get();
	}

	void FVerseRigidBody::VisitOverlaps(const FTransform3d& InTransform, const FOverlapHitFunctorRef& OverlapVisitor)
	{
		if (!GetBodyInstance().IsValidBodyInstance())
		{
			return;
		}

		PhysicsScene->OverlapRigidBody(this, InTransform, InTransform,
			[&OverlapVisitor](const overlap_hit& Hit)
			{
				OverlapVisitor(Hit);
			});
	}

	void FVerseRigidBody::VisitEntityOverlaps(const FTransform3d& InTransform, const FEntityHitFunctorRef& EntityVisitor)
	{
		if (!GetBodyInstance().IsValidBodyInstance())
		{
			return;
		}

		PhysicsScene->EntityOverlapRigidBody(this, InTransform, InTransform,
			[&EntityVisitor](entity* OverlappingEntity)
			{
				EntityVisitor(OverlappingEntity);
			});
	}

	void FVerseRigidBody::OnPostPhysicsTick()
	{
		const FBodyInstance& BodyInstance = GetBodyInstance();
		if (BodyInstance.IsValidBodyInstance()
			&& IsValid(Owner)
			&& ensureMsgf(BodyInstance.bSimulatePhysics, TEXT("[%hs] should only be called on dynamic body instances"), __FUNCTION__))
		{
			if (transform_component* TransformComponent = Owner->GetEntity()->GetComponentByType<transform_component>())
			{
				TGuardValue Guard(bInPostPhysicsTick, true);

				BodyTransform = BodyInstance.GetUnrealWorldTransform();
				BodyTransform.SetScale3D(TransformComponent->GetGlobalFTransform().GetScale3D());

				TransformComponent->SetGlobalFTransform(BodyTransform);
			}
		}
	}

	FDelegateHandle FVerseRigidBody::AddOnCollisionCallback(const TFunction<void(FVerseRigidBody* RigidBody, const Chaos::FCollisionEventData&)>& InOnCollisionCallback)
	{
		return OnCollisionCallback.AddLambda(InOnCollisionCallback);
	}

	FDelegateHandle FVerseRigidBody::AddOnBodyEventCallback(const FOnVerseRigidBodyEvent::FDelegate& InDelegate)
	{
		return OnBodyEvent.Add(InDelegate);
	}

	void FVerseRigidBody::RemoveOnBodyEventCallback(FDelegateHandle InHandle)
	{
		OnBodyEvent.Remove(InHandle);
	}

	void FVerseRigidBody::SetPhysicalMaterialOverride(UPhysicalMaterial* InPhysicalMaterialOverride)
	{
		GetBodyInstance().SetPhysMaterialOverride(InPhysicalMaterialOverride);
	}

	void FVerseRigidBody::OnCollision(const Chaos::FCollisionEventData& CollisionEventData)
	{
		OnCollisionCallback.Broadcast(this, CollisionEventData);
	}

	void FVerseRigidBody::NotifyHadContactThisFrame()
	{
		if (PhysicsScene != nullptr)
		{
			PhysicsScene->NotifyBodyHadContactThisFrame(this);
		}
	}
}
