// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Chaos/Framework/PhysicsProxyBase.h"
#include "Components/BoxComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/ReplicatedState.h"
#include "Engine/World.h"
#include "GameFramework/Controller.h"
#include "GameFramework/PlayerController.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestActorHostFlow.h"
#include "NetPhysTestActors.h"
#include "Components/SphereComponent.h"
#include "NetPhysTestSphereBody.h"
#include "NetPhysTestFixture.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsConstraintComponent.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "NetPhysTestPawnFlowFlags.h"
#include "NetPhysTestPawnPayload.h"
#include "NetPhysTestPawnTwin.h"
#include "Physics/NetworkPhysicsSnapshot.h"
#include "Physics/PhysicsInterfaceCore.h"
#include "NetPhysTestPawnVariants.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "RewindData.h"
#include "NetPhysTestLog.h"
#include "Tests/NetTestHelpers.h"
#include "UObject/UnrealType.h"

namespace UE::NetPhysics::Tests
{

FNetPhysHostRegistry& FNetPhysHostRegistry::Get()
{
	static FNetPhysHostRegistry Registry;
	return Registry;
}

void FNetPhysHostRegistry::Register(FName Name, ENetPhysHostCapability Capabilities, TFunction<TUniquePtr<IHost>()> Factory)
{
	Unregister(Name);
	Entries.Add({ Name, Capabilities, MoveTemp(Factory) });
	++Generation;
}

void FNetPhysHostRegistry::Unregister(FName Name)
{
	const int32 NumRemoved = Entries.RemoveAll([Name](const FEntry& Entry) { return Entry.Name == Name; });
	Generation += NumRemoved > 0 ? 1 : 0;
}

TArray<FName> FNetPhysHostRegistry::GetNames() const
{
	TArray<FName> Names;
	Names.Reserve(Entries.Num());
	for (const FEntry& Entry : Entries)
	{
		Names.Add(Entry.Name);
	}
	return Names;
}

ENetPhysHostCapability FNetPhysHostRegistry::GetCapabilities(FName Name) const
{
	const FEntry* Entry = Entries.FindByPredicate([Name](const FEntry& Candidate) { return Candidate.Name == Name; });
	return Entry ? Entry->Capabilities : ENetPhysHostCapability::None;
}

TUniquePtr<IHost> FNetPhysHostRegistry::Create(FName Name) const
{
	const FEntry* Entry = Entries.FindByPredicate([Name](const FEntry& Candidate) { return Candidate.Name == Name; });
	return (Entry != nullptr && Entry->Factory) ? Entry->Factory() : nullptr;
}

void IHost::ReportUnsupported(const TCHAR* Operation) const
{
	UE_LOGF(LogNetPhysicsTests, Error, "the %ls host cannot do %ls", *GetName().ToString(), Operation);
}

FName GetActorHostName()
{
	static const FName ActorName(TEXT("Actor"));
	return ActorName;
}

namespace Private
{
	/** A struct property of the network physics component that has no public reader, found by name. */
	template<typename StructType>
	static const StructType* FindComponentStruct(const UNetworkPhysicsComponent* Component, const TCHAR* PropertyName)
	{
		const FStructProperty* Property = FindFProperty<FStructProperty>(UNetworkPhysicsComponent::StaticClass(), PropertyName);
		return Property ? Property->ContainerPtrToValuePtr<StructType>(Component) : nullptr;
	}

	static const TCHAR* GetChannelPropertyName(ENetPhysPawnChannel Channel)
	{
		switch (Channel)
		{
		case ENetPhysPawnChannel::LegacyStates: return TEXT("ReplicatedStates");
		case ENetPhysPawnChannel::LegacyRemoteInputs: return TEXT("ReplicatedRemoteInputs");
		case ENetPhysPawnChannel::LegacyOwnerInputs: return TEXT("ReplicatedOwnerInputs");
		case ENetPhysPawnChannel::LegacyClientInputs: return TEXT("ReplicateClientInputs");
		case ENetPhysPawnChannel::LegacyImportantInputs: return TEXT("ReplicatedImportantInput");
		case ENetPhysPawnChannel::LegacyImportantStates: return TEXT("ReplicatedImportantState");
		case ENetPhysPawnChannel::LegacyDeltaSourceInput: return TEXT("ReplicatedDeltaSourceInput");
		case ENetPhysPawnChannel::LegacyDeltaSourceState: return TEXT("ReplicatedDeltaSourceState");
		case ENetPhysPawnChannel::StateCollection: return TEXT("ReplicatedStateCollection");
		case ENetPhysPawnChannel::RemoteInputCollection: return TEXT("ReplicatedRemoteInputCollection");
		default: return TEXT("ReplicatedInputCollection");
		}
	}

	static bool IsCollectionChannel(ENetPhysPawnChannel Channel)
	{
		return Channel == ENetPhysPawnChannel::StateCollection || Channel == ENetPhysPawnChannel::RemoteInputCollection || Channel == ENetPhysPawnChannel::OwnerInputCollection;
	}

	static bool IsLegacyStateChannel(ENetPhysPawnChannel Channel)
	{
		return Channel == ENetPhysPawnChannel::LegacyStates || Channel == ENetPhysPawnChannel::LegacyImportantStates || Channel == ENetPhysPawnChannel::LegacyDeltaSourceState;
	}

	static float GetChannelValue(const FNetPhysTestPawnInput& Input)
	{
		return Input.Move.X;
	}

	static float GetChannelValue(const FNetPhysTestPawnState& State)
	{
		return State.Charge;
	}

	/** The written entries of a legacy history of the pawn's own data type. */
	template<typename DataType>
	static void AppendLegacyEntries(const Chaos::FBaseRewindHistory& History, TArray<FNetPhysChannelEntry>& OutEntries)
	{
		const Chaos::TDataRewindHistory<DataType>& TypedHistory = static_cast<const Chaos::TDataRewindHistory<DataType>&>(History);
		for (const DataType& Data : TypedHistory.GetDataHistoryConst())
		{
			if (Data.ServerFrame > 0)
			{
				OutEntries.Add({ Data.ServerFrame, GetChannelValue(Data) });
			}
		}
	}

	/** The written elements of a collection of the pawn's payload types. */
	static void AppendCollectionEntries(const FNetworkPhysicsDataCollection& Collection, TArray<FNetPhysChannelEntry>& OutEntries)
	{
		for (const TInstancedStruct<FNetworkPhysicsPayload>& Element : Collection.DataArray)
		{
			const FNetPhysTestPawnPayloadInput* Input = Element.GetPtr<FNetPhysTestPawnPayloadInput>();
			const FNetPhysTestPawnPayloadState* State = Element.GetPtr<FNetPhysTestPawnPayloadState>();
			if (Input != nullptr && Input->ServerFrame > 0)
			{
				OutEntries.Add({ Input->ServerFrame, Input->MoveX });
			}
			else if (State != nullptr && State->ServerFrame > 0)
			{
				OutEntries.Add({ State->ServerFrame, State->Charge });
			}
		}
	}
}

FName FNetPhysActorHost::GetName() const
{
	return GetActorHostName();
}

ENetPhysHostCapability FNetPhysActorHost::GetStaticCapabilities()
{
	return ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn | ENetPhysHostCapability::ModePerBody | ENetPhysHostCapability::ActorClass;
}

ENetPhysHostCapability FNetPhysActorHost::GetCapabilities() const
{
	return GetStaticCapabilities();
}

void FNetPhysActorHost::Initialize(FNetPhysFixture& InFixture)
{
	Fixture = &InFixture;
}

void FNetPhysActorHost::Shutdown()
{
	/** The actors go with their worlds, which the fixture destroys next. */
	ServerBodies.Reset();
	ClientBodies.Reset();
	OwnerClients.Reset();
	PawnLogs.Reset();
	ServerFloor.Reset();
	SecondBodies.Reset();
	SetPawnSnapshotTypeRegistered(false, false);
	Joints.Reset();
	Fixture = nullptr;
}

void FNetPhysActorHost::SpawnFloor(float TopZ)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr || ServerFloor.IsValid())
	{
		return;
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	const FVector Location(0.0, 0.0, TopZ - ANetPhysTestFloor::HalfThickness);
	ServerFloor = ServerWorld->SpawnActor<ANetPhysTestFloor>(Location, FRotator::ZeroRotator);
}

FNetPhysBodyId FNetPhysActorHost::SpawnBody(const FNetPhysBodyParams& Params)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	const FTransform Transform(Params.Rotation, Params.Location);
	if (Params.Shape == ENetPhysBodyShape::Ragdoll)
	{
		return SpawnRagdollBody(Params, Transform);
	}
	if (Params.Shape == ENetPhysBodyShape::Cylinder || Params.Shape == ENetPhysBodyShape::Cone)
	{
		return SpawnMeshBody(Params, Transform);
	}
	if (Params.Shape == ENetPhysBodyShape::Sphere)
	{
		return SpawnSphereBody(Params, Transform);
	}
	UClass* BodyClass = Params.bAlwaysRelevant ? ANetPhysTestBody::StaticClass() : ANetPhysTestDistanceRelevantBody::StaticClass();
	ANetPhysTestBody* Body = ServerWorld->SpawnActorDeferred<ANetPhysTestBody>(BodyClass, Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Body == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysTestBodySetup& Setup = Body->Setup;
	Setup.Mode = Params.Mode;
	Setup.bEnableGravity = Params.bEnableGravity;
	Setup.bAllowSleep = Params.bAllowSleep;
	Setup.bSimulatePhysics = Params.bSimulatePhysics;
	Setup.bUseCCD = Params.bUseCCD;
	Setup.HalfExtent = Params.HalfExtent;
	Setup.MassKg = Params.MassKg;
	Setup.LinearDamping = Params.LinearDamping;
	Setup.AngularDamping = Params.AngularDamping;
	Setup.LocationQuantization = Params.LocationQuantization;
	Setup.VelocityQuantization = Params.VelocityQuantization;
	Setup.RotationQuantization = Params.RotationQuantization;
	Setup.bHasSettings = Params.bHasSettings;
	Setup.bHasMaterial = Params.bHasMaterial;
	Setup.Friction = Params.Friction;
	Setup.Restitution = Params.Restitution;
	Setup.bOverrideSimProxyRepMode = Params.Settings.bOverrideSimProxyRepMode;
	Setup.SimProxyRepMode = Params.Settings.SimProxyRepMode;
	Setup.bOverrideResimulationErrorPositionThreshold = Params.Settings.bOverrideResimulationErrorPositionThreshold;
	Setup.ResimulationErrorPositionThreshold = Params.Settings.ResimulationErrorPositionThreshold;
	Setup.bOverrideResimErrorInterpolationSettings = Params.Settings.bOverrideResimErrorInterpolationSettings;
	Setup.ResimErrorCorrectionDuration = Params.Settings.ResimErrorCorrectionDuration;
	if (Params.bServerOnly)
	{
		Body->SetReplicates(false);
	}
	Body->SetNetUpdateFrequency(Params.NetUpdateFrequency);
	Body->FinishSpawning(Transform);
	if (!Params.LinearVelocity.IsZero())
	{
		Body->GetBox()->SetPhysicsLinearVelocity(Params.LinearVelocity);
	}
	if (!Params.AngularVelocity.IsZero())
	{
		Body->GetBox()->SetPhysicsAngularVelocityInDegrees(Params.AngularVelocity);
	}
	OwnerClients.Add(INDEX_NONE);
	return FNetPhysBodyId{ ServerBodies.Add(Body) };
}

FNetPhysBodyId FNetPhysActorHost::SpawnSphereBody(const FNetPhysBodyParams& Params, const FTransform& Transform)
{
	ANetPhysTestSphereBody* Body = Fixture->GetServerWorld()->SpawnActorDeferred<ANetPhysTestSphereBody>(ANetPhysTestSphereBody::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Body == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysTestBodySetup& Setup = Body->Setup;
	Setup.Mode = Params.Mode;
	Setup.bEnableGravity = Params.bEnableGravity;
	Setup.bAllowSleep = Params.bAllowSleep;
	Setup.bSimulatePhysics = Params.bSimulatePhysics;
	Setup.bUseCCD = Params.bUseCCD;
	Setup.HalfExtent = Params.HalfExtent;
	Setup.MassKg = Params.MassKg;
	Setup.LinearDamping = Params.LinearDamping;
	Setup.AngularDamping = Params.AngularDamping;
	Setup.LocationQuantization = Params.LocationQuantization;
	Setup.VelocityQuantization = Params.VelocityQuantization;
	Setup.RotationQuantization = Params.RotationQuantization;
	Setup.bHasSettings = Params.bHasSettings;
	Setup.bHasMaterial = Params.bHasMaterial;
	Setup.Friction = Params.Friction;
	Setup.Restitution = Params.Restitution;
	if (Params.bServerOnly)
	{
		Body->SetReplicates(false);
	}
	Body->SetNetUpdateFrequency(Params.NetUpdateFrequency);
	Body->FinishSpawning(Transform);
	if (!Params.LinearVelocity.IsZero())
	{
		Body->GetSphere()->SetPhysicsLinearVelocity(Params.LinearVelocity);
	}
	if (!Params.AngularVelocity.IsZero())
	{
		Body->GetSphere()->SetPhysicsAngularVelocityInDegrees(Params.AngularVelocity);
	}
	OwnerClients.Add(INDEX_NONE);
	return FNetPhysBodyId{ ServerBodies.Add(Body) };
}

FNetPhysBodyId FNetPhysActorHost::SpawnPawn(const FVector& Location, int32 OwnerClient)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	const int32 ClientId = Fixture ? Fixture->GetClientId(OwnerClient) : INDEX_NONE;
	if (ServerWorld == nullptr || TestWorlds == nullptr || ClientId == INDEX_NONE)
	{
		return FNetPhysBodyId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	APlayerController* ServerController = TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId));
	ANetPhysTestPawn* Pawn = ServerWorld->SpawnActor<ANetPhysTestPawn>(Location, FRotator::ZeroRotator);
	if (ServerController == nullptr || Pawn == nullptr)
	{
		return FNetPhysBodyId();
	}
	ServerController->Possess(Pawn);
	OwnerClients.Add(OwnerClient);
	return FNetPhysBodyId{ ServerBodies.Add(Pawn) };
}

UClass* FNetPhysActorHost::SelectPawnClass(const FNetPhysPawnParams& Params)
{
	if (Params.Actions.bEnabled)
	{
		return SelectActionPawnClass(Params);
	}
	const bool bPayload = Params.Model == ENetPhysPawnModel::Payload;
	if (Params.bHasFlowFlags)
	{
		const bool bIsBuilt = Params.Component == ENetPhysPawnComponent::DefaultSubobject && Params.Registration == ENetPhysDriveRegistration::AtInitialize && Params.Model == ENetPhysPawnModel::Legacy
			&& Params.bSetNetAddressable && Params.bIsPawn && !Params.bHasSettings && !Params.bHasSecondBody;
		if (bIsBuilt)
		{
			/** Held process-wide from here on: every machine's copy of the pawn reads them before its components register. */
			ANetPhysTestFlowFlagsPawn::SetFlowFlagsForNextPawns(Params.FlowFlags);
		}
		return bIsBuilt ? ANetPhysTestFlowFlagsPawn::StaticClass() : nullptr;
	}
	if (Params.bHasSecondBody)
	{
		const bool bIsBuilt = Params.Component == ENetPhysPawnComponent::DefaultSubobject && Params.Registration == ENetPhysDriveRegistration::AtInitialize && Params.Model != ENetPhysPawnModel::LegacyInputOnly && Params.bSetNetAddressable && Params.bIsPawn && !Params.bHasSettings;
		return !bIsBuilt ? nullptr : (bPayload ? ANetPhysTestTwinPayloadPawn::StaticClass() : ANetPhysTestTwinPawn::StaticClass());
	}
	if (Params.bHasSettings)
	{
		/** The settings are held process-wide from here on: every machine's copy of the pawn reads them before its components register. */
		return Private::SelectSettingsPawnClass(Params);
	}
	if (Params.Component == ENetPhysPawnComponent::None)
	{
		return ANetPhysTestBarePawn::StaticClass();
	}
	if (Params.Model == ENetPhysPawnModel::LegacyInputOnly)
	{
		const bool bIsBuilt = Params.Component == ENetPhysPawnComponent::DefaultSubobject && Params.Registration == ENetPhysDriveRegistration::AtInitialize;
		return bIsBuilt ? ANetPhysTestInputOnlyPawn::StaticClass() : nullptr;
	}
	if (Params.Component == ENetPhysPawnComponent::AddedAtInitialize)
	{
		if (Params.Registration != ENetPhysDriveRegistration::AtInitialize)
		{
			return nullptr;
		}
		return bPayload ? ANetPhysTestRuntimePayloadPawn::StaticClass() : ANetPhysTestRuntimePawn::StaticClass();
	}
	if (!Params.bSetNetAddressable)
	{
		if (Params.Registration != ENetPhysDriveRegistration::AtInitialize)
		{
			return nullptr;
		}
		return bPayload ? ANetPhysTestUnflaggedPayloadPawn::StaticClass() : ANetPhysTestUnflaggedPawn::StaticClass();
	}
	switch (Params.Registration)
	{
	case ENetPhysDriveRegistration::AtInitialize: return bPayload ? ANetPhysTestPayloadPawn::StaticClass() : ANetPhysTestPawn::StaticClass();
	case ENetPhysDriveRegistration::AtRegister: return bPayload ? ANetPhysTestEarlyPayloadPawn::StaticClass() : ANetPhysTestEarlyPawn::StaticClass();
	default: return ANetPhysTestUnregisteredPawn::StaticClass();
	}
}

FNetPhysBodyId FNetPhysActorHost::SpawnPawn(const FNetPhysPawnParams& Params)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	const int32 ClientId = (Fixture != nullptr && Params.OwnerClient != INDEX_NONE) ? Fixture->GetClientId(Params.OwnerClient) : INDEX_NONE;
	UClass* PawnClass = SelectPawnClass(Params);
	if (ServerWorld == nullptr || TestWorlds == nullptr || PawnClass == nullptr || (Params.OwnerClient != INDEX_NONE && ClientId == INDEX_NONE))
	{
		return FNetPhysBodyId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	if (!Params.bIsPawn)
	{
		return Params.Actions.bEnabled ? SpawnActionActor(Params) : SpawnDrivenActor(Params);
	}
	APlayerController* ServerController = ClientId != INDEX_NONE ? TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId)) : nullptr;
	const FTransform Transform(FQuat::Identity, Params.Location);
	ANetPhysTestPawn* Pawn = ServerWorld->SpawnActorDeferred<ANetPhysTestPawn>(PawnClass, Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Pawn == nullptr || (ClientId != INDEX_NONE && ServerController == nullptr))
	{
		return FNetPhysBodyId();
	}
	Private::ConfigureDriveBeforeItInitializes(*Pawn->GetDrive(), Params);
	Pawn->Setup.bSetCompareFlags = Params.bSetCompareFlags;
	Pawn->Setup.bCompareInput = Params.bCompareInput;
	Pawn->Setup.bCompareState = Params.bCompareState;
	Pawn->Setup.bCompareStateIncludeSimProxies = Params.bCompareStateIncludeSimProxies;
	Pawn->Setup.bRaiseQuantization = Params.bRaiseQuantization;
	Pawn->SetNetUpdateFrequency(Params.NetUpdateFrequency);
	if (Params.Actions.bEnabled)
	{
		PrepareActionPawn(*Pawn, Params);
	}
	Pawn->FinishSpawning(Transform);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Pawn->GetDrive()->GetNetworkPhysicsComponent();
	if (Params.bServerRelaysLocalInputs && NetworkPhysicsComponent != nullptr)
	{
		NetworkPhysicsComponent->SetIsRelayingLocalInputs(true);
	}
	if (ServerController != nullptr)
	{
		ServerController->Possess(Pawn);
	}
	OwnerClients.Add(Params.OwnerClient);
	const int32 PawnIndex = ServerBodies.Add(Pawn);
	if (Params.bHasSecondBody)
	{
		OwnerClients.Add(Params.OwnerClient);
		SecondBodies.Add(PawnIndex, ServerBodies.Add(Pawn));
	}
	return FNetPhysBodyId{ PawnIndex };
}

FNetPhysBodyId FNetPhysActorHost::GetPawnSecondBody(FNetPhysBodyId Pawn) const
{
	const int32* SecondIndex = SecondBodies.Find(Pawn.Index);
	return SecondIndex ? FNetPhysBodyId{ *SecondIndex } : FNetPhysBodyId();
}

bool FNetPhysActorHost::IsSecondBody(FNetPhysBodyId Body) const
{
	return SecondBodies.FindKey(Body.Index) != nullptr;
}

void FNetPhysActorHost::SetPawnSnapshotTypeRegistered(bool bRegistered, bool bReplicateMovement)
{
	if (bRegistered == bSnapshotTypeRegistered)
	{
		return;
	}
	const FString StatesTypeName = FNetPhysTestPawnState::StaticStruct()->GetName();
	const FString InputsTypeName = FNetPhysTestPawnInput::StaticStruct()->GetName();
	if (bRegistered)
	{
		UE::NetworkPhysics::RegisterSnapshotDataType(StatesTypeName, InputsTypeName, MakeUnique<TNetworkPhysicsDataHelper<FNetPhysTestPawnState, /*bLegacyData*/ true>>(),
			MakeUnique<TNetworkPhysicsDataHelper<FNetPhysTestPawnInput, /*bLegacyData*/ true>>(), nullptr, bReplicateMovement);
	}
	else
	{
		UE::NetworkPhysics::UnregisterSnapshotDataType(StatesTypeName, InputsTypeName);
	}
	bSnapshotTypeRegistered = bRegistered;
}

void FNetPhysActorHost::PossessPawn(FNetPhysBodyId Pawn, int32 OwnerClient)
{
	ANetPhysTestPawn* ServerPawn = FindPawn(Pawn, FNetPhysFixture::ServerWorldIndex);
	UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	if (ServerPawn == nullptr || TestWorlds == nullptr || !OwnerClients.IsValidIndex(Pawn.Index))
	{
		return;
	}
	FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
	const int32 ClientId = OwnerClient != INDEX_NONE ? Fixture->GetClientId(OwnerClient) : INDEX_NONE;
	APlayerController* NewController = ClientId != INDEX_NONE ? TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId)) : nullptr;
	if (AController* OldController = ServerPawn->GetController())
	{
		OldController->UnPossess();
	}
	if (NewController != nullptr)
	{
		NewController->Possess(ServerPawn);
	}
	OwnerClients[Pawn.Index] = NewController != nullptr ? OwnerClient : INDEX_NONE;
}

void FNetPhysActorHost::SetPawnMoveInputInWorld(FNetPhysBodyId Pawn, int32 WorldIndex, const FVector2D& MoveInput)
{
	if (UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex))
	{
		Drive->SetMoveInput(MoveInput);
	}
}

void FNetPhysActorHost::ApplyPawnOperation(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnOperation Operation)
{
	UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	if (Drive == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	switch (Operation)
	{
	case ENetPhysPawnOperation::RegisterOtherLegacyData: Drive->RegisterOtherLegacyData(); return;
	case ENetPhysPawnOperation::FaultFeedInputOnEveryRole: Drive->SetFeedsInputOnEveryRole(true); return;
	case ENetPhysPawnOperation::FaultReadInputInResim: Drive->SetReadsInputInResim(true); return;
	case ENetPhysPawnOperation::FlagEveryFourthFrameImportant: Drive->SetImportantFramePeriod(4); return;
	case ENetPhysPawnOperation::RegisterLegacyData: Drive->RegisterDataHistory(ENetPhysPawnModel::Legacy); return;
	case ENetPhysPawnOperation::RegisterPayloadData: Drive->RegisterDataHistory(ENetPhysPawnModel::Payload); return;
	case ENetPhysPawnOperation::AddComponent: Drive->AddNetworkPhysicsComponent(/*bRegisterDataFirst*/ false, ENetPhysPawnModel::Legacy); return;
	case ENetPhysPawnOperation::AddComponentWithLegacyData: Drive->AddNetworkPhysicsComponent(/*bRegisterDataFirst*/ true, ENetPhysPawnModel::Legacy); return;
	case ENetPhysPawnOperation::AddComponentWithPayloadData: Drive->AddNetworkPhysicsComponent(/*bRegisterDataFirst*/ true, ENetPhysPawnModel::Payload); return;
	default: break;
	}
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive->GetNetworkPhysicsComponent();
	if (NetworkPhysicsComponent == nullptr)
	{
		return;
	}
	switch (Operation)
	{
	case ENetPhysPawnOperation::StartRelayingLocalInputs: NetworkPhysicsComponent->SetIsRelayingLocalInputs(true); break;
	case ENetPhysPawnOperation::StopRelayingLocalInputs: NetworkPhysicsComponent->SetIsRelayingLocalInputs(false); break;
	case ENetPhysPawnOperation::StopRelayingLocalInputsDeferred: NetworkPhysicsComponent->StopRelayingLocalInputsDeferred(); break;
	case ENetPhysPawnOperation::ReregisterComponent:
		NetworkPhysicsComponent->UnregisterComponent();
		NetworkPhysicsComponent->RegisterComponent();
		break;
	case ENetPhysPawnOperation::RemoveDataHistory: NetworkPhysicsComponent->RemoveDataHistory(); break;
	case ENetPhysPawnOperation::AddDataHistory: NetworkPhysicsComponent->AddDataHistory(); break;
	default: break;
	}
}

void FNetPhysActorHost::SetPawnPhysicsObject(FNetPhysBodyId Pawn, int32 WorldIndex, FNetPhysBodyId Body)
{
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive ? Drive->GetNetworkPhysicsComponent() : nullptr;
	Chaos::FConstPhysicsObjectHandle PhysicsObject = GetPhysicsObject(Body, WorldIndex);
	if (NetworkPhysicsComponent != nullptr && PhysicsObject != nullptr)
	{
		NetworkPhysicsComponent->SetPhysicsObject(PhysicsObject);
	}
}

FNetPhysPawnStatus FNetPhysActorHost::GetPawnStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	FNetPhysPawnStatus Status;
	if (!Pawn.IsValid() || WorldIndex < 0)
	{
		return Status;
	}
	PawnLogs.SetNum(FMath::Max(PawnLogs.Num(), WorldIndex + 1));
	TArray<TSharedPtr<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>>& KnownLogs = PawnLogs[WorldIndex];
	KnownLogs.SetNum(FMath::Max(KnownLogs.Num(), Pawn.Index + 1));
	if (const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex))
	{
		Status.bExists = true;
		Status.LocalRole = Drive->GetOwner()->GetLocalRole();
		if (Drive->GetCallbackLog().IsValid())
		{
			KnownLogs[Pawn.Index] = Drive->GetCallbackLog();
		}
		if (UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive->GetNetworkPhysicsComponent())
		{
			FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
			Status.bHasComponent = true;
			Status.bIsLocallyControlled = NetworkPhysicsComponent->IsLocallyControlled();
			Status.bIsRelayingLocalInputs = NetworkPhysicsComponent->GetIsRelayingLocalInputs();
			if (const FAsyncNetworkPhysicsComponent* PhysicsThreadHalf = NetworkPhysicsComponent->GetNetworkPhysicsComponent_Internal())
			{
				Status.bHasPhysicsThreadHalf = true;
				Status.bPhysicsThreadIsLocallyControlled = PhysicsThreadHalf->IsLocallyControlled();
				Status.bPhysicsThreadIsServer = PhysicsThreadHalf->IsServer();
				Status.PhysicsThreadNetRole = PhysicsThreadHalf->GetNetRole();
				Status.PhysicsThreadMode = PhysicsThreadHalf->GetPhysicsReplicationMode();
				const TSharedPtr<Chaos::FBaseRewindHistory>& InputHistory = NetworkPhysicsComponent->GetInputHistory_Internal();
				const TSharedPtr<Chaos::FBaseRewindHistory>& StateHistory = NetworkPhysicsComponent->GetStateHistory_Internal();
				Status.bHasInputHistory = InputHistory.IsValid();
				Status.bHasStateHistory = StateHistory.IsValid();
				Status.InputHistorySize = InputHistory.IsValid() ? InputHistory->GetHistorySize() : 0;
				Status.InputHistoryId = static_cast<uint64>(reinterpret_cast<UPTRINT>(InputHistory.Get()));
			}
			const FNetworkPhysicsRewindDataStateProxy* States = Private::FindComponentStruct<FNetworkPhysicsRewindDataStateProxy>(NetworkPhysicsComponent, TEXT("ReplicatedStates"));
			const FNetworkPhysicsRewindDataRemoteInputProxy* RemoteInputs = Private::FindComponentStruct<FNetworkPhysicsRewindDataRemoteInputProxy>(NetworkPhysicsComponent, TEXT("ReplicatedRemoteInputs"));
			const FNetworkPhysicsDataCollection* StateCollection = Private::FindComponentStruct<FNetworkPhysicsDataCollection>(NetworkPhysicsComponent, TEXT("ReplicatedStateCollection"));
			const FNetworkPhysicsDataCollection* RemoteInputCollection = Private::FindComponentStruct<FNetworkPhysicsDataCollection>(NetworkPhysicsComponent, TEXT("ReplicatedRemoteInputCollection"));
			Status.bHoldsLegacyStates = States != nullptr && States->History.IsValid() && States->History->GetLatestFrame() > 0;
			Status.bHoldsLegacyRemoteInputs = RemoteInputs != nullptr && RemoteInputs->History.IsValid() && RemoteInputs->History->GetLatestFrame() > 0;
			Status.NumStateCollectionElements = StateCollection ? StateCollection->DataArray.Num() : 0;
			Status.NumRemoteInputCollectionElements = RemoteInputCollection ? RemoteInputCollection->DataArray.Num() : 0;
		}
	}
	if (const TSharedPtr<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>& Log = KnownLogs[Pawn.Index])
	{
		FScopeLock ScopeLock(&Log->Lock);
		Status.NumCallbackRows = Log->Rows.Num();
		Status.NumCallbacksAfterShutdown = Log->NumCallbacksAfterShutdown;
	}
	return Status;
}

TArray<FNetPhysChannelEntry> FNetPhysActorHost::GetPawnChannelEntries(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnChannel Channel) const
{
	TArray<FNetPhysChannelEntry> Entries;
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	const UNetworkPhysicsComponent* Component = Drive ? Drive->GetNetworkPhysicsComponent() : nullptr;
	if (Component == nullptr)
	{
		return Entries;
	}
	if (Private::IsCollectionChannel(Channel))
	{
		if (const FNetworkPhysicsDataCollection* Collection = Private::FindComponentStruct<FNetworkPhysicsDataCollection>(Component, Private::GetChannelPropertyName(Channel)))
		{
			Private::AppendCollectionEntries(*Collection, Entries);
		}
		return Entries;
	}
	/** A legacy history holds the data type its registration named: the pawn's own, unless the drive is on the payload model and has none. */
	const FNetworkPhysicsRewindDataProxy* Proxy = Private::FindComponentStruct<FNetworkPhysicsRewindDataProxy>(Component, Private::GetChannelPropertyName(Channel));
	const Chaos::FBaseRewindHistory* History = Proxy ? Proxy->History.Get() : nullptr;
	if (History == nullptr || Drive->GetModel() == ENetPhysPawnModel::Payload)
	{
		return Entries;
	}
	if (Private::IsLegacyStateChannel(Channel))
	{
		Private::AppendLegacyEntries<FNetPhysTestPawnState>(*History, Entries);
	}
	else
	{
		Private::AppendLegacyEntries<FNetPhysTestPawnInput>(*History, Entries);
	}
	return Entries;
}

int32 FNetPhysActorHost::GetPawnChannelSize(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnChannel Channel) const
{
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	const UNetworkPhysicsComponent* Component = Drive ? Drive->GetNetworkPhysicsComponent() : nullptr;
	if (Component == nullptr)
	{
		return 0;
	}
	if (Private::IsCollectionChannel(Channel))
	{
		const FNetworkPhysicsDataCollection* Collection = Private::FindComponentStruct<FNetworkPhysicsDataCollection>(Component, Private::GetChannelPropertyName(Channel));
		return Collection ? Collection->DataArray.Num() : 0;
	}
	const FNetworkPhysicsRewindDataProxy* Proxy = Private::FindComponentStruct<FNetworkPhysicsRewindDataProxy>(Component, Private::GetChannelPropertyName(Channel));
	return (Proxy != nullptr && Proxy->History.IsValid()) ? Proxy->History->GetHistorySize() : 0;
}

FNetPhysPawnTransportStatus FNetPhysActorHost::GetPawnTransportStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	FNetPhysPawnTransportStatus Status;
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	const UNetworkPhysicsComponent* Component = Drive ? Drive->GetNetworkPhysicsComponent() : nullptr;
	if (Component == nullptr)
	{
		return Status;
	}
	Status.bHasComponent = true;
	Status.bIsInSnapshot = Component->IsInNetworkPhysicsSnapshot();
	const FNetworkPhysicsRewindDataDeltaSourceInputProxy* SourceInput = Private::FindComponentStruct<FNetworkPhysicsRewindDataDeltaSourceInputProxy>(Component, TEXT("ReplicatedDeltaSourceInput"));
	const FNetworkPhysicsRewindDataDeltaSourceStateProxy* SourceState = Private::FindComponentStruct<FNetworkPhysicsRewindDataDeltaSourceStateProxy>(Component, TEXT("ReplicatedDeltaSourceState"));
	Status.DeltaSourceInputIndex = SourceInput ? static_cast<int32>(SourceInput->Index) : INDEX_NONE;
	Status.DeltaSourceStateIndex = SourceState ? static_cast<int32>(SourceState->Index) : INDEX_NONE;
	const FUInt16Property* InputsToNetworkOwner = FindFProperty<FUInt16Property>(UNetworkPhysicsComponent::StaticClass(), TEXT("InputsToNetwork_Owner"));
	Status.InputsToNetworkOwner = InputsToNetworkOwner ? static_cast<int32>(InputsToNetworkOwner->GetPropertyValue_InContainer(Component)) : 0;
	return Status;
}

ANetPhysTestPawn* FNetPhysActorHost::FindPawn(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	return Cast<ANetPhysTestPawn>(FindBody(Pawn, WorldIndex));
}

bool FNetPhysActorHost::IsPawnControlledByOwner(FNetPhysBodyId Pawn) const
{
	if (!OwnerClients.IsValidIndex(Pawn.Index) || OwnerClients[Pawn.Index] == INDEX_NONE)
	{
		return false;
	}
	const ANetPhysTestPawn* OwnerPawn = FindPawn(Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClients[Pawn.Index]));
	return OwnerPawn != nullptr && OwnerPawn->IsLocallyControlled();
}

void FNetPhysActorHost::SetPawnMoveInput(FNetPhysBodyId Pawn, const FVector2D& MoveInput)
{
	if (!OwnerClients.IsValidIndex(Pawn.Index) || OwnerClients[Pawn.Index] == INDEX_NONE)
	{
		return;
	}
	if (const ANetPhysTestPawn* OwnerPawn = FindPawn(Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClients[Pawn.Index])))
	{
		OwnerPawn->GetDrive()->SetMoveInput(MoveInput);
	}
}

TArray<FNetPhysPawnCallbackRow> FNetPhysActorHost::GetPawnCallbackRows(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	return Drive ? Drive->CopyCallbackRows() : TArray<FNetPhysPawnCallbackRow>();
}

int32 FNetPhysActorHost::GetPawnNumFirstResimSteps(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	const UNetPhysTestDriveComponent* Drive = FindDrive(Pawn, WorldIndex);
	return Drive ? Drive->GetNumFirstResimSteps() : 0;
}

UNetPhysTestDriveComponent* FNetPhysActorHost::FindDrive(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	const AActor* Actor = FindBody(Pawn, WorldIndex);
	if (const ANetPhysTestTwinPawn* TwinPawn = Cast<ANetPhysTestTwinPawn>(Actor))
	{
		return IsSecondBody(Pawn) ? TwinPawn->GetSecondDrive() : TwinPawn->GetDrive();
	}
	return Actor ? Actor->FindComponentByClass<UNetPhysTestDriveComponent>() : nullptr;
}

FNetPhysBodyId FNetPhysActorHost::SpawnDrivenActor(const FNetPhysPawnParams& Params)
{
	UWorld* ServerWorld = Fixture->GetServerWorld();
	UE::Net::FTestWorlds* TestWorlds = Fixture->GetTestWorlds();
	if (Params.Component != ENetPhysPawnComponent::DefaultSubobject || Params.Registration != ENetPhysDriveRegistration::AtInitialize || Params.Model == ENetPhysPawnModel::LegacyInputOnly)
	{
		return FNetPhysBodyId();
	}
	const int32 ClientId = Params.OwnerClient != INDEX_NONE ? Fixture->GetClientId(Params.OwnerClient) : INDEX_NONE;
	AActor* Owner = FindBody(Params.OwnerBody, FNetPhysFixture::ServerWorldIndex);
	if (Owner == nullptr && ClientId != INDEX_NONE)
	{
		Owner = TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId));
	}
	UClass* ActorClass = Params.Model == ENetPhysPawnModel::Payload ? ANetPhysTestDrivenPayloadActor::StaticClass() : ANetPhysTestDrivenActor::StaticClass();
	const FTransform Transform(FQuat::Identity, Params.Location);
	ANetPhysTestDrivenActor* Actor = ServerWorld->SpawnActorDeferred<ANetPhysTestDrivenActor>(ActorClass, Transform, Owner, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Actor == nullptr)
	{
		return FNetPhysBodyId();
	}
	Actor->FinishSpawning(Transform);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Actor->GetDrive()->GetNetworkPhysicsComponent();
	if (Params.bServerRelaysLocalInputs && NetworkPhysicsComponent != nullptr)
	{
		NetworkPhysicsComponent->SetIsRelayingLocalInputs(true);
	}
	OwnerClients.Add(Params.OwnerClient);
	return FNetPhysBodyId{ ServerBodies.Add(Actor) };
}

FNetPhysBodyId FNetPhysActorHost::SpawnMeshBody(const FNetPhysBodyParams& Params, const FTransform& Transform)
{
	ANetPhysTestMeshBody* Body = Fixture->GetServerWorld()->SpawnActorDeferred<ANetPhysTestMeshBody>(ANetPhysTestMeshBody::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Body == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysTestBodySetup& Setup = Body->Setup;
	Setup.MeshShape = Params.Shape == ENetPhysBodyShape::Cone ? ENetPhysTestMeshShape::Cone : ENetPhysTestMeshShape::Cylinder;
	Setup.Mode = Params.Mode;
	Setup.bEnableGravity = Params.bEnableGravity;
	Setup.bAllowSleep = Params.bAllowSleep;
	Setup.bSimulatePhysics = Params.bSimulatePhysics;
	Setup.bUseCCD = Params.bUseCCD;
	Setup.HalfExtent = Params.HalfExtent;
	Setup.MassKg = Params.MassKg;
	Setup.LinearDamping = Params.LinearDamping;
	Setup.AngularDamping = Params.AngularDamping;
	Setup.LocationQuantization = Params.LocationQuantization;
	Setup.VelocityQuantization = Params.VelocityQuantization;
	Setup.RotationQuantization = Params.RotationQuantization;
	Setup.bHasMaterial = Params.bHasMaterial;
	Setup.Friction = Params.Friction;
	Setup.Restitution = Params.Restitution;
	if (Params.bServerOnly)
	{
		Body->SetReplicates(false);
	}
	Body->SetNetUpdateFrequency(Params.NetUpdateFrequency);
	Body->FinishSpawning(Transform);
	if (!Params.LinearVelocity.IsZero())
	{
		Body->GetMesh()->SetPhysicsLinearVelocity(Params.LinearVelocity);
	}
	if (!Params.AngularVelocity.IsZero())
	{
		Body->GetMesh()->SetPhysicsAngularVelocityInDegrees(Params.AngularVelocity);
	}
	OwnerClients.Add(INDEX_NONE);
	return FNetPhysBodyId{ ServerBodies.Add(Body) };
}

FNetPhysBodyId FNetPhysActorHost::SpawnRagdollBody(const FNetPhysBodyParams& Params, const FTransform& Transform)
{
	ANetPhysTestRagdollBody* Body = Fixture->GetServerWorld()->SpawnActorDeferred<ANetPhysTestRagdollBody>(ANetPhysTestRagdollBody::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Body == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysTestBodySetup& Setup = Body->Setup;
	Setup.Mode = Params.Mode;
	Setup.bEnableGravity = Params.bEnableGravity;
	Setup.bSimulatePhysics = Params.bSimulatePhysics;
	Setup.bUseCCD = Params.bUseCCD;
	Setup.LocationQuantization = Params.LocationQuantization;
	Setup.VelocityQuantization = Params.VelocityQuantization;
	Setup.RotationQuantization = Params.RotationQuantization;
	if (Params.bServerOnly)
	{
		Body->SetReplicates(false);
	}
	Body->SetNetUpdateFrequency(Params.NetUpdateFrequency);
	Body->FinishSpawning(Transform);
	if (!Params.LinearVelocity.IsZero())
	{
		Body->GetMesh()->SetAllPhysicsLinearVelocity(Params.LinearVelocity);
	}
	OwnerClients.Add(INDEX_NONE);
	return FNetPhysBodyId{ ServerBodies.Add(Body) };
}

int32 FNetPhysActorHost::AddJoint(int32 WorldIndex, const FNetPhysJointParams& Params)
{
	AActor* Owner = FindBody(Params.Body, WorldIndex);
	UPrimitiveComponent* Root = FindRoot(Params.Body, WorldIndex);
	UPrimitiveComponent* OtherRoot = Params.OtherBody.IsValid() ? FindRoot(Params.OtherBody, WorldIndex) : nullptr;
	if (Owner == nullptr || Root == nullptr || (Params.OtherBody.IsValid() && OtherRoot == nullptr))
	{
		return INDEX_NONE;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	UPhysicsConstraintComponent* Joint = NewObject<UPhysicsConstraintComponent>(Owner);
	Joint->SetWorldLocation(Params.Location);
	Joint->SetDisableCollision(true);
	Joint->SetLinearXLimit(Params.bDriveAlongX ? LCM_Free : LCM_Locked, 0.0f);
	Joint->SetLinearYLimit(LCM_Locked, 0.0f);
	Joint->SetLinearZLimit(LCM_Locked, 0.0f);
	Joint->SetAngularSwing1Limit(ACM_Locked, 0.0f);
	Joint->SetAngularSwing2Limit(ACM_Locked, 0.0f);
	Joint->SetAngularTwistLimit(ACM_Locked, 0.0f);
	if (Params.LinearBreakForce > 0.0f)
	{
		Joint->SetLinearBreakable(true, Params.LinearBreakForce);
	}
	if (Params.bDriveAlongX)
	{
		Joint->SetLinearPositionDrive(true, false, false);
		Joint->SetLinearVelocityDrive(true, false, false);
		Joint->SetLinearDriveAccelerationMode(true);
		Joint->SetLinearDriveParams(Params.DriveStiffness, Params.DriveDamping, 0.0f);
		Joint->SetLinearPositionTarget(FVector(Params.DriveOffset, 0.0, 0.0));
	}
	Joint->RegisterComponent();
	Joint->SetConstrainedComponents(Root, NAME_None, OtherRoot, NAME_None);
	Joints.SetNum(FMath::Max(Joints.Num(), WorldIndex + 1));
	return Joints[WorldIndex].Add(Joint);
}

bool FNetPhysActorHost::IsJointBroken(int32 WorldIndex, int32 JointIndex) const
{
	UPhysicsConstraintComponent* Joint = (Joints.IsValidIndex(WorldIndex) && Joints[WorldIndex].IsValidIndex(JointIndex)) ? Joints[WorldIndex][JointIndex].Get() : nullptr;
	return Joint != nullptr && Joint->IsBroken();
}

void FNetPhysActorHost::SpawnTerrain(ENetPhysTerrain Kind, const FVector& Location)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	const FTransform Transform(FQuat::Identity, Location);
	ANetPhysTestTerrain* Terrain = ServerWorld->SpawnActorDeferred<ANetPhysTestTerrain>(ANetPhysTestTerrain::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Terrain != nullptr)
	{
		Terrain->Kind = Kind == ENetPhysTerrain::HeightField ? ENetPhysTestTerrainKind::HeightField : ENetPhysTestTerrainKind::TriangleMesh;
		Terrain->FinishSpawning(Transform);
	}
}

double FNetPhysActorHost::GetTerrainHeight(double OffsetX, double OffsetY) const
{
	return ANetPhysTestTerrain::GetSurfaceHeight(OffsetX, OffsetY);
}

void FNetPhysActorHost::PushBody(FNetPhysBodyId Body, int32 WorldIndex, const FNetPhysBodyPush& Push)
{
	UPrimitiveComponent* Root = FindRoot(Body, WorldIndex);
	if (Root == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	switch (Push.Kind)
	{
	case ENetPhysBodyPush::Force: Root->AddForce(Push.Vector, NAME_None, /*bAccelChange*/ true); break;
	case ENetPhysBodyPush::Impulse:
		if (USkeletalMeshComponent* Ragdoll = Cast<USkeletalMeshComponent>(Root))
		{
			/** Every body of a ragdoll takes the change, so its joints are not what carries it over. */
			Ragdoll->SetAllPhysicsLinearVelocity(Push.Vector, /*bAddToCurrent*/ true);
		}
		else
		{
			Root->AddImpulse(Push.Vector, NAME_None, /*bVelChange*/ true);
		}
		break;
	case ENetPhysBodyPush::RadialForce: Root->AddRadialForce(Push.Origin, Push.Radius, Push.Strength, RIF_Linear, /*bAccelChange*/ true); break;
	case ENetPhysBodyPush::RadialImpulse: Root->AddRadialImpulse(Push.Origin, Push.Radius, Push.Strength, RIF_Linear, /*bVelChange*/ true); break;
	case ENetPhysBodyPush::Torque: Root->AddTorqueInDegrees(Push.Vector, NAME_None, /*bAccelChange*/ true); break;
	case ENetPhysBodyPush::AngularImpulse: Root->AddAngularImpulseInDegrees(Push.Vector, NAME_None, /*bVelChange*/ true); break;
	default: break;
	}
}

void FNetPhysActorHost::SetBodyAngularVelocity(FNetPhysBodyId Body, int32 WorldIndex, const FVector& DegreesPerSecond)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->SetPhysicsAngularVelocityInDegrees(DegreesPerSecond);
	}
}

int32 FNetPhysActorHost::NumBodies() const
{
	return ServerBodies.Num();
}

float FNetPhysActorHost::GetBodyHalfHeight() const
{
	return ANetPhysTestBody::HalfExtent;
}

float FNetPhysActorHost::GetBodyRelevancyDistance() const
{
	return ANetPhysTestDistanceRelevantBody::RelevancyDistance;
}

AActor* FNetPhysActorHost::FindBody(FNetPhysBodyId Body, int32 WorldIndex) const
{
	AActor* ServerBody = ServerBodies.IsValidIndex(Body.Index) ? ServerBodies[Body.Index].Get() : nullptr;
	if (Fixture == nullptr || !Body.IsValid() || WorldIndex == FNetPhysFixture::ServerWorldIndex)
	{
		return ServerBody;
	}
	/** A client's copy is found through the server's; once the server's is gone the copy found last stands in until the client destroys it too. */
	ClientBodies.SetNum(FMath::Max(ClientBodies.Num(), WorldIndex + 1));
	TArray<TWeakObjectPtr<AActor>>& KnownBodies = ClientBodies[WorldIndex];
	KnownBodies.SetNum(FMath::Max(KnownBodies.Num(), Body.Index + 1));
	if (ServerBody == nullptr)
	{
		return KnownBodies[Body.Index].Get();
	}
	const UE::Net::FTestWorlds* TestWorlds = Fixture->GetTestWorlds();
	const int32 ClientId = Fixture->GetClientId(WorldIndex - 1);
	if (TestWorlds == nullptr || ClientId == INDEX_NONE || !TestWorlds->IsServerObjectReplicated(ServerBody))
	{
		return nullptr;
	}
	/** A client that lost its connection has no net driver to look the copy up with. */
	const UWorld* ClientWorld = Fixture->GetWorld(WorldIndex);
	if (ClientWorld == nullptr || ClientWorld->GetNetDriver() == nullptr)
	{
		return nullptr;
	}
	AActor* ClientBody = TestWorlds->FindReplicatedObjectOnClient(ServerBody, static_cast<uint32>(ClientId));
	if (ClientBody == nullptr || !ClientBody->HasActorBegunPlay())
	{
		return nullptr;
	}
	KnownBodies[Body.Index] = ClientBody;
	return ClientBody;
}

Chaos::FConstPhysicsObjectHandle FNetPhysActorHost::GetPhysicsObject(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const UPrimitiveComponent* Root = FindRoot(Body, WorldIndex);
	return Root ? Root->GetPhysicsObjectByName(NAME_None) : nullptr;
}

UPrimitiveComponent* FNetPhysActorHost::FindRoot(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const AActor* Actor = FindBody(Body, WorldIndex);
	if (const ANetPhysTestTwinPawn* TwinPawn = IsSecondBody(Body) ? Cast<ANetPhysTestTwinPawn>(Actor) : nullptr)
	{
		return TwinPawn->GetSecondBox();
	}
	return Actor ? Cast<UPrimitiveComponent>(Actor->GetRootComponent()) : nullptr;
}

void FNetPhysActorHost::SetBodyMode(FNetPhysBodyId Body, int32 WorldIndex, EPhysicsReplicationMode Mode)
{
	if (AActor* Actor = FindBody(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Actor->SetPhysicsReplicationMode(Mode);
	}
}

void FNetPhysActorHost::TeleportBody(FNetPhysBodyId Body, const FVector& Location, const FQuat& Rotation, ENetPhysTeleport Teleport)
{
	if (AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex))
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
		const ETeleportType TeleportType = Teleport == ENetPhysTeleport::TeleportPhysics ? ETeleportType::TeleportPhysics : (Teleport == ENetPhysTeleport::ResetPhysics ? ETeleportType::ResetPhysics : ETeleportType::None);
		Actor->SetActorLocationAndRotation(Location, Rotation, /*bSweep*/ false, nullptr, TeleportType);
	}
}

void FNetPhysActorHost::SetBodyLinearVelocity(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Velocity)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->SetPhysicsLinearVelocity(Velocity);
	}
}

void FNetPhysActorHost::AddBodyImpulse(FNetPhysBodyId Body, int32 WorldIndex, const FVector& VelocityChange)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->AddImpulse(VelocityChange, NAME_None, /*bVelChange*/ true);
	}
}

void FNetPhysActorHost::SetBodySimulatePhysics(FNetPhysBodyId Body, int32 WorldIndex, bool bSimulate)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->SetSimulatePhysics(bSimulate);
	}
}

void FNetPhysActorHost::SetBodyCollisionEnabled(FNetPhysBodyId Body, int32 WorldIndex, bool bEnabled)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->SetCollisionEnabled(bEnabled ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);
	}
}

void FNetPhysActorHost::PutBodyToSleep(FNetPhysBodyId Body, int32 WorldIndex)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->PutRigidBodyToSleep();
	}
}

void FNetPhysActorHost::SetBodyNeverSleeps(FNetPhysBodyId Body, int32 WorldIndex, bool bNeverSleeps)
{
	UPrimitiveComponent* Root = FindRoot(Body, WorldIndex);
	const FBodyInstance* BodyInstance = Root ? Root->GetBodyInstance() : nullptr;
	if (BodyInstance != nullptr && BodyInstance->IsValidBodyInstance())
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		FPhysicsCommand::ExecuteWrite(BodyInstance->GetPhysicsActor(), [bNeverSleeps](const FPhysicsActorHandle& Actor)
		{
			Actor->GetGameThreadAPI().SetSleepType(bNeverSleeps ? Chaos::ESleepType::NeverSleep : Chaos::ESleepType::MaterialSleep);
		});
	}
}

void FNetPhysActorHost::SetBodyReplicatesMovement(FNetPhysBodyId Body, bool bReplicates)
{
	if (AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex))
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
		Actor->SetReplicateMovement(bReplicates);
	}
}

void FNetPhysActorHost::DestroyBody(FNetPhysBodyId Body)
{
	if (AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex))
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
		Actor->Destroy();
	}
}

void FNetPhysActorHost::SetBodyLodFocal(FNetPhysBodyId Body, int32 WorldIndex, bool bFocal)
{
	if (const AActor* Actor = FindBody(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		if (bFocal)
		{
			Actor->RegisterAsFocalPointInPhysicsReplicationLOD();
		}
		else
		{
			Actor->UnregisterAsFocalPointInPhysicsReplicationLOD();
		}
	}
}

void FNetPhysActorHost::AddBodyLodFocalSettings(FNetPhysBodyId Body, int32 WorldIndex)
{
	AActor* Actor = FindBody(Body, WorldIndex);
	/** The engine's settings structs cannot be built outside their module, so the asset is filled in through its properties. */
	const FStructProperty* SettingsProperty = FindFProperty<FStructProperty>(UNetworkPhysicsSettingsDataAsset::StaticClass(), TEXT("Settings"));
	const FStructProperty* GeneralProperty = SettingsProperty ? FindFProperty<FStructProperty>(SettingsProperty->Struct, TEXT("GeneralSettings")) : nullptr;
	const FBoolProperty* FocalProperty = GeneralProperty ? FindFProperty<FBoolProperty>(GeneralProperty->Struct, TEXT("bFocalParticleInPhysicsReplicationLOD")) : nullptr;
	if (Actor == nullptr || FocalProperty == nullptr)
	{
		UE_LOGF(LogNetPhysicsTests, Error, "The body is not in world %d, or the focal particle property of the network physics settings data asset was not found by name", WorldIndex);
		return;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	UNetworkPhysicsSettingsDataAsset* Asset = NewObject<UNetworkPhysicsSettingsDataAsset>(Actor);
	void* General = GeneralProperty->ContainerPtrToValuePtr<void>(SettingsProperty->ContainerPtrToValuePtr<void>(Asset));
	FocalProperty->SetPropertyValue_InContainer(General, true);
	UNetworkPhysicsSettingsComponent* SettingsComponent = NewObject<UNetworkPhysicsSettingsComponent>(Actor);
	SettingsComponent->SettingsDataAsset = Asset;
	SettingsComponent->RegisterComponent();
}

bool FNetPhysActorHost::DoesBodyExist(FNetPhysBodyId Body, int32 WorldIndex) const
{
	return IsValid(FindBody(Body, WorldIndex));
}

bool FNetPhysActorHost::GetStatus(FNetPhysBodyId Body, int32 ClientIndex, FNetPhysBodyStatus& OutStatus) const
{
	const AActor* Actor = FindBody(Body, FNetPhysFixture::GetClientWorldIndex(ClientIndex));
	if (Actor == nullptr)
	{
		return false;
	}
	const FNetworkPhysicsReplicationState State = UNetworkPhysicsSettingsComponent::GetPhysicsReplicationState(Actor);
	OutStatus.bHasReplicationTarget = State.bHasReplicationTarget;
	OutStatus.RequestedMode = State.RequestedMode;
	OutStatus.EffectiveMode = State.EffectiveMode;
	OutStatus.FallbackReason = State.FallbackReason;
	OutStatus.LastResult = State.LastResult;
	return true;
}

bool FNetPhysActorHost::GetReceivedMovement(FNetPhysBodyId Body, int32 ClientIndex, FNetPhysReceivedMovement& OutMovement) const
{
	const AActor* Actor = FindBody(Body, FNetPhysFixture::GetClientWorldIndex(ClientIndex));
	if (Actor == nullptr)
	{
		return false;
	}
	const FRepMovement& Movement = Actor->GetReplicatedMovement();
	OutMovement.ServerFrame = Movement.ServerFrame;
	OutMovement.Location = Movement.Location;
	OutMovement.Rotation = Movement.Rotation.Quaternion();
	OutMovement.LinearVelocity = Movement.LinearVelocity;
	OutMovement.TeleportSeq = Movement.TeleportSeq;
	OutMovement.bRepPhysics = Movement.bRepPhysics;
	OutMovement.bSleeping = Movement.bSimulatedPhysicSleep;
	return true;
}

bool FNetPhysActorHost::GetServerMovement(FNetPhysBodyId Body, FNetPhysReceivedMovement& OutMovement) const
{
	const AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex);
	if (Actor == nullptr)
	{
		return false;
	}
	const FRepMovement& Movement = Actor->GetReplicatedMovement();
	OutMovement.ServerFrame = Movement.ServerFrame;
	OutMovement.Location = Movement.Location;
	OutMovement.Rotation = Movement.Rotation.Quaternion();
	OutMovement.LinearVelocity = Movement.LinearVelocity;
	OutMovement.TeleportSeq = Movement.TeleportSeq;
	OutMovement.bRepPhysics = Movement.bRepPhysics;
	OutMovement.bSleeping = Movement.bSimulatedPhysicSleep;
	return true;
}

void FNetPhysActorHost::SubmitBodyTarget(FNetPhysBodyId Body, int32 ClientIndex, const FNetPhysReceivedMovement& State)
{
	const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		FRigidBodyState RigidBodyState;
		RigidBodyState.Position = State.Location;
		RigidBodyState.Quaternion = State.Rotation;
		RigidBodyState.LinVel = State.LinearVelocity;
		RigidBodyState.AngVel = FVector::ZeroVector;
		RigidBodyState.Flags = ERigidBodyFlags::NeedsUpdate;
		if (State.bRepPhysics)
		{
			RigidBodyState.Flags |= ERigidBodyFlags::RepPhysics;
		}
		if (State.bSleeping)
		{
			RigidBodyState.Flags |= ERigidBodyFlags::Sleeping;
		}
		RigidBodyState.TeleportSeq = State.TeleportSeq;
		Root->SetRigidBodyReplicatedTarget(RigidBodyState, NAME_None, State.ServerFrame, INDEX_NONE);
	}
}

void FNetPhysActorHost::SetBodyDormant(FNetPhysBodyId Body, bool bDormant)
{
	if (AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex))
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
		Actor->SetNetDormancy(bDormant ? DORM_DormantAll : DORM_Awake);
	}
}

void FNetPhysActorHost::SetBodyAutonomousProxy(FNetPhysBodyId Body, bool bAutonomous)
{
	if (AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex))
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
		Actor->SetAutonomousProxy(bAutonomous);
	}
}

bool FNetPhysActorHost::IsBodyAutonomousProxy(FNetPhysBodyId Body, int32 ClientIndex) const
{
	const AActor* Actor = FindBody(Body, FNetPhysFixture::GetClientWorldIndex(ClientIndex));
	return Actor != nullptr && Actor->GetLocalRole() == ROLE_AutonomousProxy;
}

void FNetPhysActorHost::SetBodyReplicatePhysicsToAutonomousProxy(FNetPhysBodyId Body, int32 WorldIndex, bool bReplicate)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		Root->bReplicatePhysicsToAutonomousProxy = bReplicate;
	}
}

bool FNetPhysActorHost::GetRenderedPose(FNetPhysBodyId Body, int32 WorldIndex, FNetPhysRenderedPose& OutPose) const
{
	const UPrimitiveComponent* Root = FindRoot(Body, WorldIndex);
	if (Root == nullptr)
	{
		return false;
	}
	OutPose = FNetPhysRenderedPose();
	OutPose.Position = Root->GetComponentLocation();
	OutPose.Rotation = Root->GetComponentQuat();
	const FBodyInstance* BodyInstance = Root->GetBodyInstance();
	const FPhysicsActorHandle Proxy = BodyInstance ? BodyInstance->GetPhysicsActor() : nullptr;
	if (const FProxyInterpolationBase* Interpolation = Proxy ? Proxy->GetInterpolationData() : nullptr)
	{
		OutPose.ErrorOffsetAtTickStart = Interpolation->GetErrorX(0.0f);
		OutPose.ErrorOffsetAtTickEnd = Interpolation->GetErrorX(1.0f);
		OutPose.ErrorAngleAtTickEnd = FMath::RadiansToDegrees(Interpolation->GetErrorR(1.0f).GetAngle());
		OutPose.bIsErrorSmoothing = Interpolation->IsErrorSmoothing();
	}
	return true;
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
