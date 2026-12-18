// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Chaos/ParticleHandle.h"
#include "Engine/World.h"
#include "Field/FieldSystemObjects.h"
#include "Field/FieldSystemTypes.h"
#include "GeometryCollection/GeometryCollectionComponent.h"
#include "GeometryCollection/GeometryCollectionSimulationTypes.h"
#include "GeometryCollectionProxyData.h"
#include "Math/UnrealMathUtility.h"
#include "NetPhysTestDestruction.h"
#include "NetPhysTestFixture.h"
#include "PhysicsEngine/PhysicsConstraintComponent.h"
#include "PhysicsProxy/GeometryCollectionPhysicsProxy.h"
#include "Tests/NetTestHelpers.h"

/** The Actor host's operations for destruction: a geometry collection, what a case does to it and reads of it, and the break events of a joint. */
namespace UE::NetPhysics::Tests
{

namespace Private
{
	/** The item a piece is known by to the collection: the pieces are the transforms other than the root, in order; no piece names the cluster as a whole. */
	static int32 GetCollectionItemIndex(const UGeometryCollectionComponent& Component, int32 PieceIndex)
	{
		const int32 RootIndex = Component.GetRootIndex();
		if (PieceIndex == INDEX_NONE)
		{
			return RootIndex;
		}
		return PieceIndex < RootIndex ? PieceIndex : PieceIndex + 1;
	}
}

FNetPhysCollectionId FNetPhysActorHost::SpawnCollection(const FNetPhysCollectionParams& Params)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return FNetPhysCollectionId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	const FTransform Transform(FQuat::Identity, Params.Location);
	ANetPhysTestCollection* Actor = ServerWorld->SpawnActorDeferred<ANetPhysTestCollection>(ANetPhysTestCollection::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Actor == nullptr)
	{
		return FNetPhysCollectionId();
	}
	FNetPhysTestCollectionSetup& Setup = Actor->Setup;
	Setup.Mode = Params.Mode;
	Setup.NumPieces = Params.NumPieces;
	Setup.PieceSize = Params.PieceSize;
	Setup.DamageThreshold = Params.DamageThreshold;
	Setup.bAnchored = Params.bAnchored;
	Setup.bEnableGravity = Params.bEnableGravity;
	Setup.bReplicates = Params.bReplicates;
	Actor->FinishSpawning(Transform);
	return FNetPhysCollectionId{ ServerCollections.Add(Actor) };
}

ANetPhysTestCollection* FNetPhysActorHost::FindCollection(FNetPhysCollectionId Collection, int32 WorldIndex) const
{
	ANetPhysTestCollection* ServerActor = ServerCollections.IsValidIndex(Collection.Index) ? ServerCollections[Collection.Index].Get() : nullptr;
	if (Fixture == nullptr || ServerActor == nullptr || WorldIndex == FNetPhysFixture::ServerWorldIndex)
	{
		return ServerActor;
	}
	const UE::Net::FTestWorlds* TestWorlds = Fixture->GetTestWorlds();
	const int32 ClientId = Fixture->GetClientId(WorldIndex - 1);
	if (TestWorlds == nullptr || ClientId == INDEX_NONE || !TestWorlds->IsServerObjectReplicated(ServerActor))
	{
		return nullptr;
	}
	ANetPhysTestCollection* ClientActor = TestWorlds->FindReplicatedObjectOnClient(ServerActor, static_cast<uint32>(ClientId));
	return (ClientActor != nullptr && ClientActor->HasActorBegunPlay()) ? ClientActor : nullptr;
}

FNetPhysCollectionState FNetPhysActorHost::GetCollectionState(FNetPhysCollectionId Collection, int32 WorldIndex) const
{
	FNetPhysCollectionState State;
	const ANetPhysTestCollection* Actor = FindCollection(Collection, WorldIndex);
	UGeometryCollectionComponent* Component = Actor ? Actor->GetCollection() : nullptr;
	if (Component == nullptr)
	{
		return State;
	}
	State.bExists = true;
	State.bHasPhysicsState = Component->HasValidPhysicsState();
	State.NumBreakEvents = Actor->NumBreakEvents;
	FGeometryDynamicCollection* DynamicCollection = Component->GetDynamicCollection();
	const int32 RootIndex = Component->GetRootIndex();
	if (DynamicCollection == nullptr || RootIndex == INDEX_NONE)
	{
		return State;
	}
	const FGeometryCollectionDynamicStateFacade Facade(*DynamicCollection);
	const TArray<FTransform> Transforms = Component->GetCurrentTransforms();
	const FTransform ComponentToWorld = Component->GetComponentTransform();
	const int32 NumTransforms = FMath::Min(DynamicCollection->GetNumTransforms(), Transforms.Num());
	if (!Facade.IsValid() || RootIndex >= NumTransforms)
	{
		return State;
	}
	State.bRootBroken = Component->IsRootBroken();
	State.bRootActive = Facade.IsActive(RootIndex);
	State.bRootSleeping = Facade.IsSleeping(RootIndex);
	State.RootTransform = Component->GetRootCurrentTransform();
	State.Pieces.Reserve(NumTransforms - 1);
	for (int32 TransformIndex = 0; TransformIndex < NumTransforms; ++TransformIndex)
	{
		if (TransformIndex == RootIndex)
		{
			continue;
		}
		FNetPhysCollectionPiece& Piece = State.Pieces.AddDefaulted_GetRef();
		Piece.Transform = Transforms[TransformIndex] * ComponentToWorld;
		Piece.bReleased = !DynamicCollection->GetHasParent(TransformIndex);
		Piece.bActive = Facade.IsActive(TransformIndex);
		Piece.bInInternalCluster = Facade.HasInternalClusterParent(TransformIndex);
		Piece.bSleeping = Facade.IsSleeping(TransformIndex);
	}
	return State;
}

FNetPhysCollectionPhysicsState FNetPhysActorHost::GetCollectionPhysicsState(FNetPhysCollectionId Collection, int32 WorldIndex) const
{
	FNetPhysCollectionPhysicsState State;
	const ANetPhysTestCollection* Actor = FindCollection(Collection, WorldIndex);
	const UGeometryCollectionComponent* Component = Actor ? Actor->GetCollection() : nullptr;
	const FGeometryCollectionPhysicsProxy* Proxy = Component ? Component->GetPhysicsProxy() : nullptr;
	/** Between two ticks no physics step of the world runs, so the physics thread half can be read from here. */
	const Chaos::FPBDRigidClusteredParticleHandle* Root = (Proxy != nullptr && Proxy->IsInitializedOnPhysicsThread()) ? Proxy->GetInitialRootHandle_Internal() : nullptr;
	if (Root == nullptr)
	{
		return State;
	}
	State.bValid = true;
	State.bRootDisabled = Root->Disabled();
	State.NumRootContacts = Root->ParticleCollisions().Num();
	return State;
}

void FNetPhysActorHost::ApplyCollectionStrain(FNetPhysCollectionId Collection, int32 WorldIndex, const FVector& Location, float Radius, float Strain)
{
	const ANetPhysTestCollection* Actor = FindCollection(Collection, WorldIndex);
	if (UGeometryCollectionComponent* Component = Actor ? Actor->GetCollection() : nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Component->ApplyExternalStrain(Component->GetRootIndex(), Location, Radius, /*PropagationDepth*/ 0, /*PropagationFactor*/ 1.0f, Strain);
	}
}

void FNetPhysActorHost::ApplyCollectionLinearVelocity(FNetPhysCollectionId Collection, int32 WorldIndex, int32 PieceIndex, const FVector& Velocity)
{
	const ANetPhysTestCollection* Actor = FindCollection(Collection, WorldIndex);
	if (UGeometryCollectionComponent* Component = Actor ? Actor->GetCollection() : nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Component->ApplyLinearVelocity(Private::GetCollectionItemIndex(*Component, PieceIndex), Velocity);
	}
}

void FNetPhysActorHost::ApplyCollectionAngularVelocity(FNetPhysCollectionId Collection, int32 WorldIndex, int32 PieceIndex, const FVector& DegreesPerSecond)
{
	const ANetPhysTestCollection* Actor = FindCollection(Collection, WorldIndex);
	if (UGeometryCollectionComponent* Component = Actor ? Actor->GetCollection() : nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Component->ApplyAngularVelocity(Private::GetCollectionItemIndex(*Component, PieceIndex), FMath::DegreesToRadians(DegreesPerSecond));
	}
}

void FNetPhysActorHost::ApplyCollectionField(FNetPhysCollectionId Collection, int32 WorldIndex, const FNetPhysCollectionField& Field)
{
	ANetPhysTestCollection* Actor = FindCollection(Collection, WorldIndex);
	UGeometryCollectionComponent* Component = Actor ? Actor->GetCollection() : nullptr;
	if (Component == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	/** The field nodes are read when the field is applied and not kept: the collection takes a copy of what they evaluate to. */
	switch (Field.Kind)
	{
	case ENetPhysCollectionField::UniformVelocity:
	{
		UUniformVector* Uniform = NewObject<UUniformVector>(Actor);
		Uniform->SetUniformVector(static_cast<float>(Field.Vector.Size()), Field.Vector.GetSafeNormal());
		Component->ApplyPhysicsField(true, EGeometryCollectionPhysicsTypeEnum::Chaos_LinearVelocity, nullptr, Uniform);
		break;
	}
	case ENetPhysCollectionField::RadialVelocity:
	{
		URadialVector* Radial = NewObject<URadialVector>(Actor);
		Radial->SetRadialVector(Field.Magnitude, Field.Center);
		Component->ApplyPhysicsField(true, EGeometryCollectionPhysicsTypeEnum::Chaos_LinearVelocity, nullptr, Radial);
		break;
	}
	case ENetPhysCollectionField::NoiseVelocity:
	{
		UUniformVector* Uniform = NewObject<UUniformVector>(Actor);
		Uniform->SetUniformVector(static_cast<float>(Field.Vector.Size()), Field.Vector.GetSafeNormal());
		UNoiseField* Noise = NewObject<UNoiseField>(Actor);
		Noise->SetNoiseField(0.0f, 1.0f, FTransform(FQuat::Identity, FVector::ZeroVector, FVector(Field.NoiseSize)));
		UOperatorField* Product = NewObject<UOperatorField>(Actor);
		Product->SetOperatorField(1.0f, Uniform, Noise, EFieldOperationType::Field_Multiply);
		Component->ApplyPhysicsField(true, EGeometryCollectionPhysicsTypeEnum::Chaos_LinearVelocity, nullptr, Product);
		break;
	}
	case ENetPhysCollectionField::SleepingThreshold:
	{
		UUniformScalar* Threshold = NewObject<UUniformScalar>(Actor);
		Threshold->SetUniformScalar(Field.Magnitude);
		Component->ApplyPhysicsField(true, EGeometryCollectionPhysicsTypeEnum::Chaos_SleepingThreshold, nullptr, Threshold);
		break;
	}
	case ENetPhysCollectionField::DisableThreshold:
	{
		UUniformScalar* Threshold = NewObject<UUniformScalar>(Actor);
		Threshold->SetUniformScalar(Field.Magnitude);
		Component->ApplyPhysicsField(true, EGeometryCollectionPhysicsTypeEnum::Chaos_DisableThreshold, nullptr, Threshold);
		break;
	}
	default: break;
	}
}

void FNetPhysActorHost::StartCountingJointBreaks(int32 WorldIndex, int32 JointIndex)
{
	UPhysicsConstraintComponent* Joint = (Joints.IsValidIndex(WorldIndex) && Joints[WorldIndex].IsValidIndex(JointIndex)) ? Joints[WorldIndex][JointIndex].Get() : nullptr;
	AActor* Owner = Joint ? Joint->GetOwner() : nullptr;
	if (Owner == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	JointBreakCounters.SetNum(FMath::Max(JointBreakCounters.Num(), WorldIndex + 1));
	JointBreakCounters[WorldIndex].SetNum(FMath::Max(JointBreakCounters[WorldIndex].Num(), JointIndex + 1));
	if (!JointBreakCounters[WorldIndex][JointIndex].IsValid())
	{
		UNetPhysTestJointBreakCounter* Counter = NewObject<UNetPhysTestJointBreakCounter>(Owner);
		Counter->RegisterComponent();
		Joint->OnConstraintBroken.AddUniqueDynamic(Counter, &UNetPhysTestJointBreakCounter::HandleJointBroken);
		JointBreakCounters[WorldIndex][JointIndex] = Counter;
	}
}

int32 FNetPhysActorHost::GetNumJointBreakEvents(int32 WorldIndex, int32 JointIndex) const
{
	const UNetPhysTestJointBreakCounter* Counter = (JointBreakCounters.IsValidIndex(WorldIndex) && JointBreakCounters[WorldIndex].IsValidIndex(JointIndex)) ? JointBreakCounters[WorldIndex][JointIndex].Get() : nullptr;
	return Counter ? Counter->NumBreaks : 0;
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
