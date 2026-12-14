// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Physics/MassEnginePhysicsUtils.h"

#include "Chaos/ChaosUserEntity.h"
#include "Mass/Commands.h"
#include "Mass/ExecutionContext.h"
#include "MassEnginePhysicsNotifications.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsBodyInstanceOwnerInterface.h"
#include "PhysicsEngine/PhysicsObjectExternalInterface.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"

// BH-RULE: Per-shape collision overrides come only from owners that never defer to Mass with async body creation on.

namespace UE::MassEngine::Physics
{
namespace Private
{
	/** Index of the entry an "empty, one shared or one per body" array holds for BodyIndex, INDEX_NONE when it is empty. */
	int32 GetPerBodyEntryIndex(const int32 NumEntries, const int32 BodyIndex)
	{
		return NumEntries == 0 ? INDEX_NONE : NumEntries == 1 ? 0 : BodyIndex;
	}

	bool IsPerBodyArraySizeValid(const int32 NumEntries, const int32 NumBodies)
	{
		return NumEntries <= 1 || NumEntries == NumBodies;
	}

	Chaos::FPhysicsObject* GetPhysicsObject(const FBodyInstance* Body)
	{
		const Chaos::FSingleParticlePhysicsProxy* Proxy = Body != nullptr ? Body->GetPhysicsActor() : nullptr;
		return Proxy != nullptr ? Proxy->GetPhysicsObject() : nullptr;
	}

	/** One init helper, so one physics write lock, for the whole batch; a null owner or source object falls back to what the helper derives from Params. */
	void InitializeBodies(FPhysScene& PhysScene
		, const TNotNull<UBodySetup*> BodySetup
		, const FBodyInstancesInitializationParams& Params
		, TArray<FBodyInstance*>& Bodies
		, TArray<FTransform>& Transforms
		, const TConstArrayView<IPhysicsBodyInstanceOwner*> Owners
		, const TConstArrayView<UObject*> SourceObjects)
	{
		// The helper keeps a reference to the spawn params until InitBodies returns.
		if (Params.bDynamic)
		{
			const FInitBodySpawnParams SpawnParams(/*bStaticPhysics*/false, /*bPhysicsTypeDeterminesSimulation*/false);
			constexpr bool bCompileStatic = false;
			FInitBodiesHelper<bCompileStatic> InitBodiesHelper(Bodies, Transforms, BodySetup, Params.PrimitiveComponent, &PhysScene, SpawnParams, SpawnParams.Aggregate, Params.BodyInstanceOwner);
			InitBodiesHelper.PerBodyOwners = Owners;
			InitBodiesHelper.PerBodySourceObjects = SourceObjects;
			InitBodiesHelper.InitBodies();
		}
		else
		{
			const FInitBodySpawnParams SpawnParams(/*bStaticPhysics*/true, /*bPhysicsTypeDeterminesSimulation*/false);
			constexpr bool bCompileStatic = true;
			FInitBodiesHelper<bCompileStatic> InitBodiesHelper(Bodies, Transforms, BodySetup, Params.PrimitiveComponent, &PhysScene, SpawnParams, FPhysicsAggregateHandle(), Params.BodyInstanceOwner);
			InitBodiesHelper.PerBodyOwners = Owners;
			InitBodiesHelper.PerBodySourceObjects = SourceObjects;
			InitBodiesHelper.InitBodies();
		}
	}

	/** Sets the user defined entities on the bodies this call initialized; BodyIndices maps each back to its slot in Params. A kept or skipped body keeps its own. */
	void SetUserDefinedEntities(FPhysScene& PhysScene, const FBodyInstancesInitializationParams& Params, const TConstArrayView<FBodyInstance*> InitializedBodies, const TConstArrayView<int32> BodyIndices)
	{
		const TConstArrayView<FChaosUserDefinedEntity*> UserDefinedEntities = Params.UserDefinedEntities;
		if (UserDefinedEntities.Num() == 1)
		{
			if (UserDefinedEntities[0] == nullptr)
			{
				return;
			}
			TArray<Chaos::FPhysicsObject*> PhysicsObjects;
			PhysicsObjects.Reserve(InitializedBodies.Num());
			for (const FBodyInstance* Body : InitializedBodies)
			{
				if (Chaos::FPhysicsObject* PhysicsObject = GetPhysicsObject(Body))
				{
					PhysicsObjects.Add(PhysicsObject);
				}
			}
			if (PhysicsObjects.Num() > 0)
			{
				FPhysicsObjectExternalInterface::LockWrite(PhysicsObjects)->SetUserDefinedEntity(PhysicsObjects, UserDefinedEntities[0]);
			}
		}
		else if (UserDefinedEntities.Num() > 1)
		{
			TArray<TPair<Chaos::FPhysicsObject*, FChaosUserDefinedEntity*>> EntitiesToSet;
			EntitiesToSet.Reserve(InitializedBodies.Num());
			for (int32 Index = 0; Index < InitializedBodies.Num(); ++Index)
			{
				FChaosUserDefinedEntity* UserDefinedEntity = UserDefinedEntities[BodyIndices[Index]];
				Chaos::FPhysicsObject* PhysicsObject = UserDefinedEntity != nullptr ? GetPhysicsObject(InitializedBodies[Index]) : nullptr;
				if (PhysicsObject != nullptr)
				{
					EntitiesToSet.Emplace(PhysicsObject, UserDefinedEntity);
				}
			}
			if (EntitiesToSet.Num() > 0)
			{
				FLockedWritePhysicsObjectExternalInterface Interface = FPhysicsObjectExternalInterface::LockWrite(&PhysScene);
				for (const TPair<Chaos::FPhysicsObject*, FChaosUserDefinedEntity*>& EntityToSet : EntitiesToSet)
				{
					Interface->SetUserDefinedEntity({EntityToSet.Key}, EntityToSet.Value);
				}
			}
		}
	}
} // namespace Private

int32 InitializeBodyInstances(FPhysScene& PhysScene, const TNotNull<UBodySetup*> BodySetup, const FBodyInstancesInitializationParams& Params)
{
	using namespace Private;

	const int32 NumBodies = Params.Bodies.Num();
	if (!ensureMsgf(Params.Transforms.Num() == NumBodies, TEXT("Expecting one transform per body, got %d for %d bodies"), Params.Transforms.Num(), NumBodies)
		|| !ensureMsgf(IsPerBodyArraySizeValid(Params.Ownerships.Num(), NumBodies), TEXT("Expecting zero, one or %d ownerships, got %d"), NumBodies, Params.Ownerships.Num())
		|| !ensureMsgf(IsPerBodyArraySizeValid(Params.UserDefinedEntities.Num(), NumBodies), TEXT("Expecting zero, one or %d user defined entities, got %d"), NumBodies, Params.UserDefinedEntities.Num())
		|| !ensureMsgf(Params.OutResults.IsEmpty() || Params.OutResults.Num() == NumBodies, TEXT("Expecting zero or %d results, got %d"), NumBodies, Params.OutResults.Num()))
	{
		return 0;
	}

	auto SetResult = [&Params](const int32 BodyIndex, const EMassPhysicsBodyInstanceInitializationResult Result)
		{
			if (!Params.OutResults.IsEmpty())
			{
				Params.OutResults[BodyIndex] = Result;
			}
		};

	// Parallel over the accepted bodies; BodyIndices maps each back to its slot in Params.Bodies.
	TArray<FBodyInstance*> BodiesToInitialize;
	TArray<FTransform> TransformsToInitialize;
	TArray<IPhysicsBodyInstanceOwner*> Owners;
	TArray<UObject*> SourceObjects;
	TArray<int32> BodyIndices;
	BodiesToInitialize.Reserve(NumBodies);
	TransformsToInitialize.Reserve(NumBodies);
	Owners.Reserve(NumBodies);
	SourceObjects.Reserve(NumBodies);
	BodyIndices.Reserve(NumBodies);

	for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
	{
		SetResult(BodyIndex, EMassPhysicsBodyInstanceInitializationResult::Skipped);

		FBodyInstance* Body = Params.Bodies[BodyIndex];
		if (Body == nullptr)
		{
			continue;
		}

		const int32 OwnershipIndex = GetPerBodyEntryIndex(Params.Ownerships.Num(), BodyIndex);
		const FMassPhysicsBodyInstanceOwnership* Ownership = OwnershipIndex != INDEX_NONE ? &Params.Ownerships[OwnershipIndex] : nullptr;
		if (Ownership != nullptr && Ownership->IsStale())
		{
			continue;
		}

		if (Body->IsValidBodyInstance())
		{
			// An owner that writes its changes to the live body asks for no second initialization; terminating here would free a body it still uses.
			if (!ensureMsgf(!Params.bKeepInitializedBodies, TEXT("Body %d has a physics actor already and its owner manages it; kept as it is"), BodyIndex))
			{
				continue;
			}
			// Reinitializing with different settings requires cleaning up the existing body, its user defined entity included.
			TermBodyInstances({Body});
		}

		if (Params.bAssignInstanceBodyIndex)
		{
			Body->InstanceBodyIndex = BodyIndex;
		}

		const FTransform& InstanceTransform = Params.Transforms[BodyIndex];
		if (!Body->ValidateTransform(InstanceTransform, TEXT("Mass body initialization skipped that instance"), BodySetup))
		{
			SetResult(BodyIndex, EMassPhysicsBodyInstanceInitializationResult::InvalidTransform);
			continue;
		}

#if WITH_EDITOR
		// A designer may edit the body setup meanwhile: off the game thread the caller seeded the override, as FastGeo does.
		if (IsInGameThread())
#endif
		{
			if (!Body->GetOverrideWalkableSlopeOnInstance())
			{
				Body->SetWalkableSlopeOverride(BodySetup->WalkableSlopeOverride, /*bNewOverideSetting*/false);
			}
		}

		// A body without a component takes its own owner's source object, as the helper does for its shared owner.
		IPhysicsBodyInstanceOwner* Owner = Ownership != nullptr ? Ownership->Owner : nullptr;
		UObject* SourceObject = Ownership != nullptr ? Ownership->SourceObject : nullptr;
		if (SourceObject == nullptr && Owner != nullptr && Params.PrimitiveComponent == nullptr)
		{
			SourceObject = Owner->GetSourceObject();
		}

		BodiesToInitialize.Add(Body);
		TransformsToInitialize.Add(InstanceTransform);
		Owners.Add(Owner);
		SourceObjects.Add(SourceObject);
		BodyIndices.Add(BodyIndex);
	}

	if (BodiesToInitialize.IsEmpty())
	{
		return 0;
	}

	// The helper drops the bodies it could not create from its arrays, so it gets copies; the results below need the full list.
	TArray<FBodyInstance*> HelperBodies = BodiesToInitialize;
	TArray<FTransform> HelperTransforms = TransformsToInitialize;
	InitializeBodies(PhysScene, BodySetup, Params, HelperBodies, HelperTransforms, Owners, SourceObjects); // -BH

	SetUserDefinedEntities(PhysScene, Params, BodiesToInitialize, BodyIndices);

	int32 NumInitializedBodies = 0;
	for (int32 Index = 0; Index < BodiesToInitialize.Num(); ++Index)
	{
		const bool bCreated = BodiesToInitialize[Index]->GetPhysicsActor() != nullptr;
		NumInitializedBodies += bCreated ? 1 : 0;
		SetResult(BodyIndices[Index], bCreated ? EMassPhysicsBodyInstanceInitializationResult::Created : EMassPhysicsBodyInstanceInitializationResult::NotCreated);
	}
	return NumInitializedBodies;
}

void TermBodyInstances(const TConstArrayView<FBodyInstance*> Bodies)
{
	using namespace Private;

	TArray<Chaos::FPhysicsObject*> PhysicsObjects;
	PhysicsObjects.Reserve(Bodies.Num());
	for (const FBodyInstance* Body : Bodies)
	{
		if (Chaos::FPhysicsObject* PhysicsObject = GetPhysicsObject(Body))
		{
			PhysicsObjects.Add(PhysicsObject);
		}
	}
	if (PhysicsObjects.Num() > 0)
	{
		FPhysicsObjectExternalInterface::LockWrite(PhysicsObjects)->SetUserDefinedEntity(PhysicsObjects, nullptr);
	}

	for (FBodyInstance* Body : Bodies)
	{
		if (Body != nullptr && Body->IsValidBodyInstance())
		{
			Body->TermBody();
		}
	}
}

void NotifyBodyInstanceOwners(const TConstArrayView<FBodyInstanceInitializationNotification> Notifications)
{
	check(IsInGameThread());
	for (const FBodyInstanceInitializationNotification& Notification : Notifications)
	{
		FBodyInstance* Body = Notification.BodyInstance.Get();
		if (Body == nullptr)
		{
			continue;
		}
		// A report made off the game thread can name an owner that was dying there, see FMassPhysicsBodyInstanceOwnership::IsStale.
		const bool bReported = !Notification.Ownership.IsStale() && Notification.Ownership.OnInitialized.ExecuteIfBound(*Body, Notification.Result);
		if (!bReported && Body->IsValidBodyInstance())
		{
			// The owner went away, or was gone before the report was made; nothing else terminates the body it asked for.
			TermBodyInstances({Body});
		}
	}
}

void NotifyBodyInstanceOwners(FMassExecutionContext& Context, TArray<FBodyInstanceInitializationNotification>&& Notifications)
{
	if (Notifications.IsEmpty())
	{
		return;
	}
	if (IsInGameThread())
	{
		NotifyBodyInstanceOwners(Notifications);
		return;
	}
	// The flush runs on the game thread once every processor is done.
	Context.Defer().PushCommand<FMassDeferredSetCommand>(
		[Notifications = MoveTemp(Notifications)](FMassEntityManager&)
		{
			NotifyBodyInstanceOwners(Notifications);
		});
}

} // namespace UE::MassEngine::Physics
