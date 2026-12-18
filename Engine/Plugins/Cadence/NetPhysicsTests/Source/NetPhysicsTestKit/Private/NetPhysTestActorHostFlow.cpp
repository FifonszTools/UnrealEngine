// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHostFlow.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "NetPhysTestActorHost.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawnPayload.h"
#include "NetPhysTestPawnSettings.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "RewindData.h"
#include "UObject/UnrealType.h"

/** The Actor host's readings and operations for the input and state flow of a pawn's network physics component. */
namespace UE::NetPhysics::Tests
{

namespace Private
{
	UClass* SelectSettingsPawnClass(const FNetPhysPawnParams& Params)
	{
		const bool bIsBuilt = Params.bIsPawn && Params.bSetNetAddressable && Params.Component == ENetPhysPawnComponent::DefaultSubobject
			&& Params.Registration == ENetPhysDriveRegistration::AtInitialize && Params.Model != ENetPhysPawnModel::LegacyInputOnly;
		if (!bIsBuilt)
		{
			return nullptr;
		}
		ANetPhysTestSettingsPawn::SetSettingsForNextPawns(Params.Settings);
		return Params.Model == ENetPhysPawnModel::Payload ? ANetPhysTestSettingsPayloadPawn::StaticClass() : ANetPhysTestSettingsPawn::StaticClass();
	}

	void ConfigureDriveBeforeItInitializes(UNetPhysTestDriveComponent& Drive, const FNetPhysPawnParams& Params)
	{
		if (Params.bLogLegacyValidation || Params.ValidationClamp > 0.0f)
		{
			Drive.SetValidation(Params.bLogLegacyValidation, Params.ValidationClamp);
		}
		if (Params.bRegisterExternalHandler)
		{
			Drive.SetRegistersExternalHandler(true);
		}
	}

	/** Copies the entry of one frame out of a history and reads its flags and stamp; false when the history has no entry of exactly that frame. */
	template<typename DataType>
	static bool ExtractHistoryEntry(Chaos::FBaseRewindHistory& History, int32 LocalFrame, DataType& OutData, FNetPhysPawnHistoryEntry& OutEntry)
	{
		if (!History.ExtractData(LocalFrame, /*bResetSolver*/ false, &OutData, /*bExactFrame*/ true))
		{
			return false;
		}
		OutEntry.bIsValid = true;
		OutEntry.Flags = (OutData.bReceivedData ? 1 : 0) | (OutData.bDataAltered ? 2 : 0) | (OutData.bImportant ? 4 : 0);
		OutEntry.DataServerFrame = OutData.ServerFrame;
		return true;
	}
}

FNetPhysPawnFlowStatus FNetPhysActorHost::GetPawnFlowStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	FNetPhysPawnFlowStatus Status;
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive ? Drive->GetNetworkPhysicsComponent() : nullptr;
	UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	if (NetworkPhysicsComponent == nullptr || World == nullptr)
	{
		return Status;
	}
	FNetPhysScopedGWorld WorldScope(World);
	/** The count is a replicated property without a getter, read as replication reads it. */
	if (const FUInt16Property* CountProperty = FindFProperty<FUInt16Property>(UNetworkPhysicsComponent::StaticClass(), TEXT("InputsToNetwork_Owner")))
	{
		Status.InputsToNetworkOwner = static_cast<int32>(CountProperty->GetPropertyValue_InContainer(NetworkPhysicsComponent));
	}
	const FAsyncNetworkPhysicsComponent* PhysicsThreadHalf = NetworkPhysicsComponent->GetNetworkPhysicsComponent_Internal();
	if (PhysicsThreadHalf == nullptr)
	{
		return Status;
	}
	/** A history counts in the local frames of its solver; the fixture makes them the first server frame each covers. */
	const TSharedPtr<Chaos::FBaseRewindHistory>& InputHistory = NetworkPhysicsComponent->GetInputHistory_Internal();
	const TSharedPtr<Chaos::FBaseRewindHistory>& StateHistory = NetworkPhysicsComponent->GetStateHistory_Internal();
	if (InputHistory.IsValid())
	{
		Status.InputHistorySize = InputHistory->GetHistorySize();
		const int32 LatestFrame = InputHistory->GetLatestFrame();
		Status.InputHistoryLatestServerFrame = LatestFrame >= 0 ? Fixture->LocalToServerFrame(WorldIndex, LatestFrame) : INDEX_NONE;
	}
	if (StateHistory.IsValid())
	{
		Status.StateHistorySize = StateHistory->GetHistorySize();
		const int32 LatestFrame = StateHistory->GetLatestFrame();
		Status.StateHistoryLatestServerFrame = LatestFrame >= 0 ? Fixture->LocalToServerFrame(WorldIndex, LatestFrame) : INDEX_NONE;
	}
	const int32 LatestReceivedStateFrame = PhysicsThreadHalf->GetLatestReceivedStateFrame();
	Status.LatestReceivedStateServerFrame = LatestReceivedStateFrame >= 0 ? Fixture->LocalToServerFrame(WorldIndex, LatestReceivedStateFrame) : INDEX_NONE;

	FPhysScene* PhysScene = World->GetPhysicsScene();
	Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
	const Chaos::FRewindData* RewindData = Solver ? Solver->GetRewindData() : nullptr;
	Chaos::FConstPhysicsObjectHandle PhysicsObject = GetPhysicsObject(Pawn, WorldIndex);
	if (RewindData != nullptr && PhysicsObject != nullptr)
	{
		Chaos::FReadPhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetRead();
		if (Chaos::FGeometryParticleHandle* Particle = Interface.GetParticle(PhysicsObject))
		{
			const int32 TargetFrame = RewindData->GetLatestReceivedTargetStateFrame(*Particle);
			Status.RewindTargetServerFrame = TargetFrame >= 0 ? Fixture->LocalToServerFrame(WorldIndex, TargetFrame) : INDEX_NONE;
		}
	}
	return Status;
}

FNetPhysPawnHistoryEntry FNetPhysActorHost::GetPawnHistoryEntry(FNetPhysBodyId Pawn, int32 WorldIndex, bool bStateHistory, int32 ServerFrame) const
{
	FNetPhysPawnHistoryEntry Entry;
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive ? Drive->GetNetworkPhysicsComponent() : nullptr;
	UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	if (NetworkPhysicsComponent == nullptr || World == nullptr || NetworkPhysicsComponent->GetNetworkPhysicsComponent_Internal() == nullptr)
	{
		return Entry;
	}
	FNetPhysScopedGWorld WorldScope(World);
	const int32 LocalFrame = Fixture->ServerToLocalFrame(WorldIndex, ServerFrame);
	const TSharedPtr<Chaos::FBaseRewindHistory>& History = bStateHistory ? NetworkPhysicsComponent->GetStateHistory_Internal() : NetworkPhysicsComponent->GetInputHistory_Internal();
	if (!History.IsValid() || LocalFrame < 0 || !History->HasValidData(LocalFrame))
	{
		return Entry;
	}
	const bool bPayload = Drive->GetModel() == ENetPhysPawnModel::Payload;
	if (bStateHistory && bPayload)
	{
		FNetPhysTestPawnPayloadState State;
		Entry.Value = Private::ExtractHistoryEntry(*History, LocalFrame, State, Entry) ? State.Charge : 0.0f;
	}
	else if (bStateHistory)
	{
		FNetPhysTestPawnState State;
		Entry.Value = Private::ExtractHistoryEntry(*History, LocalFrame, State, Entry) ? State.Charge : 0.0f;
	}
	else if (bPayload)
	{
		FNetPhysTestPawnPayloadInput Input;
		Entry.Value = Private::ExtractHistoryEntry(*History, LocalFrame, Input, Entry) ? Input.MoveX : 0.0f;
	}
	else
	{
		FNetPhysTestPawnInput Input;
		Entry.Value = Private::ExtractHistoryEntry(*History, LocalFrame, Input, Entry) ? Input.Move.X : 0.0f;
	}
	return Entry;
}

void FNetPhysActorHost::SetPawnCompareFlags(FNetPhysBodyId Pawn, int32 WorldIndex, bool bCompareInput, bool bCompareState, bool bCompareStateIncludeSimProxies)
{
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	if (UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive ? Drive->GetNetworkPhysicsComponent() : nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		NetworkPhysicsComponent->SetCompareStateToTriggerRewind(bCompareState, bCompareStateIncludeSimProxies);
		NetworkPhysicsComponent->SetCompareInputToTriggerRewind(bCompareInput);
	}
}

void FNetPhysActorHost::SetPawnStateComparesCharge(FNetPhysBodyId Pawn, int32 WorldIndex, bool bCompares)
{
	if (UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex))
	{
		Drive->SetStateComparesCharge(bCompares);
	}
}

void FNetPhysActorHost::SetPawnCharge(FNetPhysBodyId Pawn, int32 WorldIndex, float Charge)
{
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	FNetPhysTestDriveAsync* Async = Drive ? Drive->GetAsync() : nullptr;
	const UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
	if (Async == nullptr || Solver == nullptr)
	{
		return;
	}
	/** On the physics thread before the next step, where the drive's own callbacks read and write the charge. */
	Solver->EnqueueCommandImmediate([Async, Charge]()
	{
		Async->Charge = Charge;
	});
}

void FNetPhysActorHost::StampNextPawnInputAhead(FNetPhysBodyId Pawn, int32 WorldIndex, int32 NumFrames)
{
	if (UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex))
	{
		Drive->StampNextInputAhead(NumFrames);
	}
}

void FNetPhysActorHost::PossessPawnByLocalPlayer(FNetPhysBodyId Pawn)
{
	ANetPhysTestPawn* LocalPawn = FindPawn(Pawn, FNetPhysFixture::ServerWorldIndex);
	APlayerController* LocalController = (Fixture != nullptr && Fixture->IsStandalone()) ? Fixture->GetLocalPlayerController(FNetPhysFixture::ServerWorldIndex) : nullptr;
	if (LocalPawn == nullptr || LocalController == nullptr)
	{
		UE_LOGF(LogNetPhysicsTests, Error, "There is no standalone world with a local player for the pawn to be possessed by");
		return;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetServerWorld());
	LocalController->Possess(LocalPawn);
}

void FNetPhysActorHost::DestroyPawnDrive(FNetPhysBodyId Pawn, int32 WorldIndex)
{
	if (UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex))
	{
		const UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive->GetNetworkPhysicsComponent();
		if (NetworkPhysicsComponent != nullptr && NetworkPhysicsComponent->GetOuter() == Drive)
		{
			/** A component created inside the drive stops replicating with it, and its next input message stops the editor on an assertion of the replication system. */
			UE_LOGF(LogNetPhysicsTests, Error, "The drive of this pawn is the outer of its network physics component and is not destroyed: build the pawn with the component added at initialize");
			return;
		}
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Drive->DestroyComponent();
	}
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
