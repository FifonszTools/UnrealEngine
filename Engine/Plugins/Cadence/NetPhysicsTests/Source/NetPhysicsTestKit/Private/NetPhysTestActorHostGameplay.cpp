// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObject.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "HAL/CriticalSection.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestGameplayActors.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestPawnActions.h"
#include "NetPhysTestPlatform.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "PhysicsEngine/PhysicsConstraintComponent.h"
#include "Tests/NetTestHelpers.h"

/** The Actor host's operations for gameplay on a pawn's actions and on the server frame: action effects, carrying, a force volume, a platform start and impulses a client sends. */
namespace UE::NetPhysics::Tests
{

/** Gives the actions of one pawn in one world their effects: the handler the network physics component calls, which forwards to the pawn's own handler first, and what the carry callback reads. */
struct FNetPhysGameplayRig final : public INetworkPhysicsActionHandler_Internal
{
	/** An effect with its bodies as the physics thread of the rig's world knows them. */
	struct FEffect
	{
		int32 Tag = 0;
		ENetPhysActionEffect Kind = ENetPhysActionEffect::Blast;
		TArray<Chaos::FConstPhysicsObjectHandle> Bodies;
		FVector Center = FVector::ZeroVector;
		Chaos::FConstPhysicsObjectHandle CenterBody = nullptr;
		float Radius = 0.0f;
		float Strength = 0.0f;
		FVector Velocity = FVector::ZeroVector;
	};

	virtual void ApplyAction_Internal(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance) override;

	/** Puts the held body at its place beside the pawn while the pawn's state says it holds one. */
	void Carry(Chaos::FPBDRigidsSolver& Solver);

	bool IsHolding() const
	{
		return Drive != nullptr && Drive->Charge <= 0.5f * HeldCharge;
	}

	/** The charge of the pawn's state while it holds a body: the one custom value its state carries, far below what driving builds up. */
	static constexpr float HeldCharge = -1000.0f;

	FCriticalSection Lock;
	TArray<FEffect> Effects;
	Chaos::FConstPhysicsObjectHandle HeldObject = nullptr;
	FVector HoldOffset = FVector::ZeroVector;
	TSharedPtr<FNetPhysTestActionHandler, ESPMode::ThreadSafe> Inner;
	FNetPhysTestDriveAsync* Drive = nullptr;
	Chaos::FConstPhysicsObjectHandle PawnObject = nullptr;
};

namespace Private
{
	/** The simulated particle of a body; null for no body. */
	static Chaos::FPBDRigidParticleHandle* FindRigidParticle(Chaos::FWritePhysicsObjectInterface_Internal& Interface, Chaos::FConstPhysicsObjectHandle PhysicsObject)
	{
		return PhysicsObject != nullptr ? Interface.GetRigidParticle(PhysicsObject) : nullptr;
	}
}

void FNetPhysGameplayRig::ApplyAction_Internal(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance)
{
	if (Inner.IsValid())
	{
		Inner->ApplyAction_Internal(ActionInstance);
	}
	const FNetPhysTestAction* Action = ActionInstance.GetPtr<FNetPhysTestAction>();
	if (Action == nullptr)
	{
		return;
	}
	FEffect Effect;
	Chaos::FConstPhysicsObjectHandle Held = nullptr;
	bool bHasEffect = false;
	{
		FScopeLock ScopeLock(&Lock);
		for (int32 EffectIndex = 0; EffectIndex < Effects.Num() && !bHasEffect; ++EffectIndex)
		{
			if (Effects[EffectIndex].Tag == Action->Tag)
			{
				Effect = Effects[EffectIndex];
				bHasEffect = true;
			}
		}
		Held = HeldObject;
	}
	if (!bHasEffect)
	{
		return;
	}
	Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
	if (Effect.Kind == ENetPhysActionEffect::Grab)
	{
		if (Drive != nullptr)
		{
			Drive->Charge = HeldCharge;
		}
		return;
	}
	if (Effect.Kind == ENetPhysActionEffect::Throw)
	{
		const bool bWasHolding = IsHolding();
		if (Drive != nullptr)
		{
			Drive->Charge = 0.0f;
		}
		const Chaos::FPBDRigidParticleHandle* PawnParticle = Private::FindRigidParticle(Interface, PawnObject);
		Chaos::FPBDRigidParticleHandle* HeldParticle = Private::FindRigidParticle(Interface, Held);
		if (bWasHolding && PawnParticle != nullptr && HeldParticle != nullptr)
		{
			HeldParticle->SetV(PawnParticle->GetV() + Effect.Velocity);
		}
		return;
	}
	FVector Center = Effect.Center;
	if (const Chaos::FPBDRigidParticleHandle* CenterParticle = Private::FindRigidParticle(Interface, Effect.CenterBody))
	{
		Center = CenterParticle->GetX();
	}
	for (int32 BodyIndex = 0; BodyIndex < Effect.Bodies.Num(); ++BodyIndex)
	{
		Chaos::FPBDRigidParticleHandle* Particle = Private::FindRigidParticle(Interface, Effect.Bodies[BodyIndex]);
		if (Particle == nullptr || !Particle->IsDynamic())
		{
			continue;
		}
		const FVector Away = Particle->GetX() - Center;
		const double Distance = Away.Size();
		if (Distance > UE_KINDA_SMALL_NUMBER && Distance < static_cast<double>(Effect.Radius))
		{
			Particle->SetV(Particle->GetV() + (Away / Distance) * (static_cast<double>(Effect.Strength) * (1.0 - Distance / static_cast<double>(Effect.Radius))));
		}
	}
}

void FNetPhysGameplayRig::Carry(Chaos::FPBDRigidsSolver& Solver)
{
	if (!IsHolding())
	{
		return;
	}
	Chaos::FConstPhysicsObjectHandle Held = nullptr;
	FVector Offset = FVector::ZeroVector;
	{
		FScopeLock ScopeLock(&Lock);
		Held = HeldObject;
		Offset = HoldOffset;
	}
	Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
	const Chaos::FPBDRigidParticleHandle* PawnParticle = Private::FindRigidParticle(Interface, PawnObject);
	Chaos::FPBDRigidParticleHandle* HeldParticle = Private::FindRigidParticle(Interface, Held);
	if (PawnParticle == nullptr || HeldParticle == nullptr || !HeldParticle->IsDynamic())
	{
		return;
	}
	Solver.GetEvolution()->SetParticleTransform(HeldParticle, PawnParticle->GetX() + Offset, HeldParticle->GetR(), /*bIsTeleport*/ true);
	HeldParticle->SetV(PawnParticle->GetV());
	HeldParticle->SetW(Chaos::FVec3(0.0));
}

namespace Private
{
	/** Runs the carry of one rig before every step, resimulated steps included. */
	class FNetPhysGameplayCarryAsync : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, Chaos::ESimCallbackOptions::Presimulate>
	{
	public:
		explicit FNetPhysGameplayCarryAsync(const TSharedRef<FNetPhysGameplayRig, ESPMode::ThreadSafe>& InRig)
			: Rig(InRig)
		{
		}

		virtual FName GetFNameForStatId() const override
		{
			static const FLazyName StaticName("FNetPhysGameplayCarryAsync");
			return StaticName;
		}

	private:
		virtual void OnPreSimulate_Internal() override
		{
			Rig->Carry(*static_cast<Chaos::FPBDRigidsSolver*>(GetSolver()));
		}

		const TSharedRef<FNetPhysGameplayRig, ESPMode::ThreadSafe> Rig;
	};

	/** A force volume in one world: pushes the bodies inside it before every step, resimulated steps included, as the server frame of the step says. */
	class FNetPhysForceVolumeAsync : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, Chaos::ESimCallbackOptions::Presimulate>
	{
	public:
		FNetPhysForceVolumeAsync(const FNetPhysForceVolumeParams& InParams, const TArray<Chaos::FConstPhysicsObjectHandle>& InBodies)
			: Params(InParams)
			, Bodies(InBodies)
		{
		}

		virtual FName GetFNameForStatId() const override
		{
			static const FLazyName StaticName("FNetPhysForceVolumeAsync");
			return StaticName;
		}

	private:
		virtual void OnPreSimulate_Internal() override
		{
			Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver());
			const int32 ServerFrame = RigidsSolver->GetCurrentFrame() + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver);
			const int32 NumFrames = ServerFrame - Params.StartServerFrame;
			if (NumFrames < 0 || (Params.PeriodFrames > 0 && (NumFrames % Params.PeriodFrames) >= Params.OnFrames))
			{
				return;
			}
			FVector Center = Params.Center;
			if (Params.TravelPeriodFrames > 0)
			{
				Center += Params.Travel * (0.5 * (1.0 - FMath::Cos(2.0 * UE_DOUBLE_PI * static_cast<double>(NumFrames) / static_cast<double>(Params.TravelPeriodFrames))));
			}
			Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
			for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
			{
				Chaos::FPBDRigidParticleHandle* Particle = Private::FindRigidParticle(Interface, Bodies[BodyIndex]);
				if (Particle == nullptr || !Particle->IsDynamic())
				{
					continue;
				}
				const FVector FromCenter = Particle->GetX() - Center;
				if (FMath::Abs(FromCenter.X) <= Params.HalfExtent.X && FMath::Abs(FromCenter.Y) <= Params.HalfExtent.Y && FMath::Abs(FromCenter.Z) <= Params.HalfExtent.Z)
				{
					Particle->AddForce(Params.Acceleration * Particle->M());
				}
			}
		}

		const FNetPhysForceVolumeParams Params;
		const TArray<Chaos::FConstPhysicsObjectHandle> Bodies;
	};

	static Chaos::FPhysicsSolver* GetGameplaySolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}

	/** The actor of one world that frees the sim callbacks the host registered there; spawned on first use. */
	static ANetPhysTestCallbackOwner* FindOrSpawnCallbackOwner(TArray<TWeakObjectPtr<ANetPhysTestCallbackOwner>>& Owners, UWorld* World, int32 WorldIndex)
	{
		Owners.SetNum(FMath::Max(Owners.Num(), WorldIndex + 1));
		if (!Owners[WorldIndex].IsValid())
		{
			Owners[WorldIndex] = World->SpawnActor<ANetPhysTestCallbackOwner>(FVector::ZeroVector, FRotator::ZeroRotator);
		}
		return Owners[WorldIndex].Get();
	}
}

void FNetPhysActorHost::SetPawnActionEffect(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionEffect& Effect)
{
	UNetPhysTestActionComponent* Actions = FindActionComponent(Pawn, WorldIndex);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Actions ? Actions->FindNetworkPhysicsComponent() : nullptr;
	UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	Chaos::FPhysicsSolver* Solver = Private::GetGameplaySolver(World);
	if (NetworkPhysicsComponent == nullptr || Solver == nullptr || !Pawn.IsValid())
	{
		UE_LOGF(LogNetPhysicsTests, Error, "An action effect needs a pawn with networked actions that exists in world %d", WorldIndex);
		return;
	}
	FNetPhysScopedGWorld WorldScope(World);
	GameplayRigs.SetNum(FMath::Max(GameplayRigs.Num(), WorldIndex + 1));
	TArray<TSharedPtr<FNetPhysGameplayRig, ESPMode::ThreadSafe>>& WorldRigs = GameplayRigs[WorldIndex];
	WorldRigs.SetNum(FMath::Max(WorldRigs.Num(), Pawn.Index + 1));
	if (!WorldRigs[Pawn.Index].IsValid())
	{
		const TSharedRef<FNetPhysGameplayRig, ESPMode::ThreadSafe> NewRig = MakeShared<FNetPhysGameplayRig, ESPMode::ThreadSafe>();
		const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
		NewRig->Inner = Actions->GetHandler();
		NewRig->Drive = Drive ? Drive->GetAsync() : nullptr;
		NewRig->PawnObject = GetPhysicsObject(Pawn, WorldIndex);
		WorldRigs[Pawn.Index] = NewRig;
		NetworkPhysicsComponent->SetActionHandler(&NewRig.Get());
		if (ANetPhysTestCallbackOwner* Owner = Private::FindOrSpawnCallbackOwner(CallbackOwners, World, WorldIndex))
		{
			Owner->Own(Solver->CreateAndRegisterSimCallbackObject_External<Private::FNetPhysGameplayCarryAsync>(NewRig));
		}
	}

	FNetPhysGameplayRig& Rig = *WorldRigs[Pawn.Index];
	FNetPhysGameplayRig::FEffect RigEffect;
	RigEffect.Tag = Effect.Tag;
	RigEffect.Kind = Effect.Kind;
	RigEffect.Center = Effect.Center;
	RigEffect.CenterBody = Effect.CenterBodyIndex != INDEX_NONE ? GetPhysicsObject(FNetPhysBodyId{ Effect.CenterBodyIndex }, WorldIndex) : nullptr;
	RigEffect.Radius = Effect.Radius;
	RigEffect.Strength = Effect.Strength;
	RigEffect.Velocity = Effect.Velocity;
	for (int32 BodyIndex = 0; BodyIndex < Effect.BodyIndices.Num(); ++BodyIndex)
	{
		RigEffect.Bodies.Add(GetPhysicsObject(FNetPhysBodyId{ Effect.BodyIndices[BodyIndex] }, WorldIndex));
	}
	FScopeLock ScopeLock(&Rig.Lock);
	if (Effect.Kind == ENetPhysActionEffect::Grab)
	{
		Rig.HeldObject = RigEffect.Bodies.Num() > 0 ? RigEffect.Bodies[0] : nullptr;
		Rig.HoldOffset = Effect.Offset;
	}
	for (int32 EffectIndex = 0; EffectIndex < Rig.Effects.Num(); ++EffectIndex)
	{
		if (Rig.Effects[EffectIndex].Tag == Effect.Tag)
		{
			Rig.Effects[EffectIndex] = MoveTemp(RigEffect);
			return;
		}
	}
	Rig.Effects.Add(MoveTemp(RigEffect));
}

void FNetPhysActorHost::RemoveJoint(int32 WorldIndex, int32 JointIndex)
{
	UPhysicsConstraintComponent* Joint = (Joints.IsValidIndex(WorldIndex) && Joints[WorldIndex].IsValidIndex(JointIndex)) ? Joints[WorldIndex][JointIndex].Get() : nullptr;
	if (Joint != nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Joint->DestroyComponent();
	}
}

void FNetPhysActorHost::AddForceVolume(const FNetPhysForceVolumeParams& Params)
{
	for (int32 WorldIndex = 0; Fixture != nullptr && WorldIndex < Fixture->NumWorlds(); ++WorldIndex)
	{
		UWorld* World = Fixture->GetWorld(WorldIndex);
		Chaos::FPhysicsSolver* Solver = Private::GetGameplaySolver(World);
		if (Solver == nullptr)
		{
			continue;
		}
		FNetPhysScopedGWorld WorldScope(World);
		TArray<Chaos::FConstPhysicsObjectHandle> Bodies;
		for (int32 BodyIndex = 0; BodyIndex < ServerBodies.Num(); ++BodyIndex)
		{
			if (Chaos::FConstPhysicsObjectHandle PhysicsObject = GetPhysicsObject(FNetPhysBodyId{ BodyIndex }, WorldIndex))
			{
				Bodies.Add(PhysicsObject);
			}
		}
		if (ANetPhysTestCallbackOwner* Owner = Private::FindOrSpawnCallbackOwner(CallbackOwners, World, WorldIndex))
		{
			Owner->Own(Solver->CreateAndRegisterSimCallbackObject_External<Private::FNetPhysForceVolumeAsync>(Params, Bodies));
		}
	}
}

void FNetPhysActorHost::StartPlatform(FNetPhysBodyId Platform, int32 StartServerFrame)
{
	if (ANetPhysTestPlatform* PlatformActor = Cast<ANetPhysTestPlatform>(FindBody(Platform, FNetPhysFixture::ServerWorldIndex)))
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
		PlatformActor->StartOnServerFrame(StartServerFrame);
	}
}

void FNetPhysActorHost::PrepareClientImpulses(int32 ClientIndex)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	const int32 ClientId = Fixture ? Fixture->GetClientId(ClientIndex) : INDEX_NONE;
	if (ServerWorld == nullptr || TestWorlds == nullptr || ClientId == INDEX_NONE)
	{
		return;
	}
	ClientImpulseRelays.SetNum(FMath::Max(ClientImpulseRelays.Num(), ClientIndex + 1));
	if (!ClientImpulseRelays[ClientIndex].IsValid())
	{
		FNetPhysScopedGWorld ServerGWorld(ServerWorld);
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.Owner = TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId));
		ClientImpulseRelays[ClientIndex] = ServerWorld->SpawnActor<ANetPhysTestClientImpulseRelay>(FVector::ZeroVector, FRotator::ZeroRotator, SpawnParameters);
	}
}

int32 FNetPhysActorHost::SendClientImpulse(int32 ClientIndex, FNetPhysBodyId Body, const FVector& VelocityChange)
{
	const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	const int32 ClientId = Fixture ? Fixture->GetClientId(ClientIndex) : INDEX_NONE;
	ANetPhysTestClientImpulseRelay* ServerRelayActor = ClientImpulseRelays.IsValidIndex(ClientIndex) ? ClientImpulseRelays[ClientIndex].Get() : nullptr;
	AActor* Target = FindBody(Body, WorldIndex);
	const bool bCanResolve = TestWorlds != nullptr && ClientId != INDEX_NONE && ServerRelayActor != nullptr && TestWorlds->IsServerObjectReplicated(ServerRelayActor);
	ANetPhysTestClientImpulseRelay* ClientRelay = bCanResolve ? TestWorlds->FindReplicatedObjectOnClient(ServerRelayActor, static_cast<uint32>(ClientId)) : nullptr;
	if (ClientRelay == nullptr || Target == nullptr)
	{
		UE_LOGF(LogNetPhysicsTests, Error, "Client %d has no impulse relay or no copy of the body yet: call PrepareClientImpulses before the bodies replicate", ClientIndex);
		return INDEX_NONE;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	const int32 ImpulseIndex = NumClientImpulsesSent++;
	ClientRelay->SendImpulse(Target, VelocityChange, ImpulseIndex);
	return ImpulseIndex;
}

TArray<FNetPhysClientImpulseRun> FNetPhysActorHost::GetClientImpulseRuns(int32 WorldIndex) const
{
	TArray<FNetPhysClientImpulseRun> Runs;
	const UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	for (int32 ClientIndex = 0; ClientIndex < ClientImpulseRelays.Num(); ++ClientIndex)
	{
		ANetPhysTestClientImpulseRelay* Relay = ClientImpulseRelays[ClientIndex].Get();
		if (Relay != nullptr && WorldIndex != FNetPhysFixture::ServerWorldIndex)
		{
			const int32 ClientId = Fixture ? Fixture->GetClientId(ClientIndex) : INDEX_NONE;
			const bool bCanResolve = WorldIndex == FNetPhysFixture::GetClientWorldIndex(ClientIndex) && TestWorlds != nullptr && ClientId != INDEX_NONE && TestWorlds->IsServerObjectReplicated(Relay);
			Relay = bCanResolve ? TestWorlds->FindReplicatedObjectOnClient(Relay, static_cast<uint32>(ClientId)) : nullptr;
		}
		if (Relay == nullptr)
		{
			continue;
		}
		const TArray<FNetPhysTestClientImpulseRun> RelayRuns = Relay->CopyRuns();
		for (int32 RunIndex = 0; RunIndex < RelayRuns.Num(); ++RunIndex)
		{
			FNetPhysClientImpulseRun& Run = Runs.AddDefaulted_GetRef();
			Run.ImpulseIndex = RelayRuns[RunIndex].ImpulseIndex;
			Run.LocalFrame = RelayRuns[RunIndex].LocalFrame;
			Run.ServerFrame = RelayRuns[RunIndex].ServerFrame;
			Run.NamedServerFrame = RelayRuns[RunIndex].NamedServerFrame;
			Run.bIsResim = RelayRuns[RunIndex].bIsResim;
		}
	}
	return Runs;
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
