// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestPawnActions.h"

#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/ScopeLock.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestPawnActions)

namespace UE::NetPhysics::Tests::Private
{
	static Chaos::FPhysicsSolver* GetActionSolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}

	/** Makes one scheduled enqueue on the physics thread half it was scheduled for. */
	static void MakeScheduledEnqueue(const FNetPhysScheduledActionEnqueue& Scheduled, Chaos::FPBDRigidsSolver* Solver)
	{
		TInstancedStruct<FNetworkPhysicsActionPayload> Action = Scheduled.Action;
		switch (Scheduled.Timing)
		{
		case ENetPhysActionTiming::Delay:
			Scheduled.PhysicsThreadHalf->EnqueueScheduledActionInstance_Internal(MoveTemp(Action), Scheduled.SourceId, Scheduled.DelaySeconds, Scheduled.bReliable);
			break;
		case ENetPhysActionTiming::AtFrame:
			Scheduled.PhysicsThreadHalf->EnqueueScheduledActionInstanceAtFrame_Internal(MoveTemp(Action), Scheduled.SourceId, UE::NetworkPhysicsUtils::ServerToLocalFrame(Scheduled.AtServerFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(Solver)), Scheduled.bReliable);
			break;
		default:
			Scheduled.PhysicsThreadHalf->EnqueueImmediateActionInstance_Internal(MoveTemp(Action), Scheduled.SourceId, Scheduled.bReliable);
			break;
		}
	}

	/** Makes the enqueues scheduled for the step the solver is on, from the callback of Thread. */
	static void RunScheduledEnqueues(FNetPhysTestActionLog& Log, Chaos::FPhysicsSolverBase* SolverBase, ENetPhysActionThread Thread)
	{
		Chaos::FPBDRigidsSolver* Solver = static_cast<Chaos::FPBDRigidsSolver*>(SolverBase);
		const int32 ServerFrame = UE::NetworkPhysicsUtils::LocalToServerFrame(Solver->GetCurrentFrame(), UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(Solver));
		const bool bIsResim = SolverBase->IsResimming();

		TArray<FNetPhysScheduledActionEnqueue> Due;
		{
			FScopeLock ScopeLock(&Log.Lock);
			for (int32 Index = 0; Index < Log.Scheduled.Num(); ++Index)
			{
				FNetPhysScheduledActionEnqueue& Scheduled = Log.Scheduled[Index];
				if (Scheduled.Thread != Thread || Scheduled.PhysicsThreadHalf == nullptr)
				{
					continue;
				}
				const bool bOnThisFrame = Scheduled.OnServerFrame == INDEX_NONE || Scheduled.OnServerFrame == ServerFrame;
				const bool bForwardDue = !bIsResim && !Scheduled.bDoneForward;
				const bool bResimDue = bIsResim && Scheduled.bRepeatInResim && Scheduled.OnServerFrame != INDEX_NONE;
				if (bOnThisFrame && (bForwardDue || bResimDue))
				{
					Scheduled.bDoneForward |= !bIsResim;
					Due.Add(Scheduled);
				}
			}
		}
		for (int32 Index = 0; Index < Due.Num(); ++Index)
		{
			MakeScheduledEnqueue(Due[Index], Solver);
		}
	}
}

bool FNetPhysTestAction::IsNearlyEqual(const FNetworkPhysicsActionPayload& Other) const
{
	return FMath::Abs(Value - static_cast<const FNetPhysTestAction&>(Other).Value) <= ValueTolerance;
}

FNetPhysTestActionAsync::FNetPhysTestActionAsync(const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe>& InLog, Chaos::FConstPhysicsObjectHandle InPhysicsObject)
	: Log(InLog)
	, PhysicsObject(InPhysicsObject)
{
}

FName FNetPhysTestActionAsync::GetFNameForStatId() const
{
	static const FLazyName StaticName("FNetPhysTestActionAsync");
	return StaticName;
}

void FNetPhysTestActionAsync::ProcessInputs_Internal(int32 PhysicsStep)
{
	UE::NetPhysics::Tests::Private::RunScheduledEnqueues(*Log, GetSolver(), ENetPhysActionThread::PhysicsProcessInputs);
}

void FNetPhysTestActionAsync::FirstPreResimStep_Internal(int32 PhysicsStep)
{
	FScopeLock ScopeLock(&Log->Lock);
	++Log->NumResims;
}

void FNetPhysTestActionAsync::OnPreSimulate_Internal()
{
	UE::NetPhysics::Tests::Private::RunScheduledEnqueues(*Log, GetSolver(), ENetPhysActionThread::PhysicsPreSimulate);
}

void FNetPhysTestActionAsync::ApplyAction(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance)
{
	Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver());
	FNetPhysActionRow Row;
	const bool bIsTestAction = UNetPhysTestActionComponent::ReadAction(ActionInstance, Row);
	Row.LocalFrame = RigidsSolver->GetCurrentFrame();
	Row.ServerFrame = UE::NetworkPhysicsUtils::LocalToServerFrame(Row.LocalFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver));
	Row.bIsResim = GetSolver()->IsResimming();
	{
		FScopeLock ScopeLock(&Log->Lock);
		Row.Pass = Row.bIsResim ? Log->NumResims : 0;
		Log->Applied.Add(Row);
	}

	if (const FNetPhysTestRespawnAction* Respawn = ActionInstance.GetPtr<FNetPhysTestRespawnAction>())
	{
		Chaos::FWritePhysicsObjectInterface_Internal RespawnInterface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		if (Chaos::FPBDRigidParticleHandle* Particle = RespawnInterface.GetRigidParticle(PhysicsObject))
		{
			RigidsSolver->GetEvolution()->SetParticleTransform(Particle, Respawn->Location, Particle->GetR(), /*bIsTeleport*/ true);
			Particle->SetV(Chaos::FVec3(0.0));
			Particle->SetW(Chaos::FVec3(0.0));
		}
		return;
	}
	const FNetPhysTestAction* Action = (bIsTestAction && Row.Type != ENetPhysActionType::Bare) ? ActionInstance.GetPtr<FNetPhysTestAction>() : nullptr;
	if (Action == nullptr || Action->Kick == 0.0f)
	{
		return;
	}
	Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
	if (Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(Action->bKicksOtherBody ? OtherPhysicsObject.load() : PhysicsObject))
	{
		Particle->SetV(Particle->GetV() + Chaos::FVec3(Action->Kick, 0.0, 0.0));
	}
}

FNetPhysTestActionContactAsync::FNetPhysTestActionContactAsync(const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe>& InLog)
	: Log(InLog)
{
}

FName FNetPhysTestActionContactAsync::GetFNameForStatId() const
{
	static const FLazyName StaticName("FNetPhysTestActionContactAsync");
	return StaticName;
}

void FNetPhysTestActionContactAsync::OnPreSimulate_Internal()
{
}

void FNetPhysTestActionContactAsync::OnContactModification_Internal(Chaos::FCollisionContactModifier& Modifier)
{
	UE::NetPhysics::Tests::Private::RunScheduledEnqueues(*Log, GetSolver(), ENetPhysActionThread::PhysicsContactModification);
}

FNetPhysTestActionHandler::FNetPhysTestActionHandler(const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe>& InLog)
	: Log(InLog)
	, Async(nullptr)
	, bIsShutDown(false)
{
}

void FNetPhysTestActionHandler::SetAsync(FNetPhysTestActionAsync* InAsync)
{
	Async.store(InAsync);
}

void FNetPhysTestActionHandler::Shutdown()
{
	bIsShutDown.store(true);
	Async.store(nullptr);
}

void FNetPhysTestActionHandler::ApplyAction_Internal(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance)
{
	if (bIsShutDown.load())
	{
		FScopeLock ScopeLock(&Log->Lock);
		++Log->NumAppliesAfterShutdown;
		return;
	}
	if (FNetPhysTestActionAsync* CurrentAsync = Async.load())
	{
		CurrentAsync->ApplyAction(ActionInstance);
	}
}

UNetPhysTestActionComponent::UNetPhysTestActionComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	PrimaryComponentTick.bCanEverTick = true;
	/** After the network was read and before the physics of the frame takes the game thread's input. */
	PrimaryComponentTick.TickGroup = TG_PrePhysics;
	bWantsInitializeComponent = true;
	bAutoActivate = true;
}

UNetworkPhysicsComponent* UNetPhysTestActionComponent::FindNetworkPhysicsComponent() const
{
	const AActor* Owner = GetOwner();
	if (Owner == nullptr)
	{
		return nullptr;
	}
	const UNetPhysTestDriveComponent* Drive = Owner->FindComponentByClass<UNetPhysTestDriveComponent>();
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive ? Drive->GetNetworkPhysicsComponent() : nullptr;
	return NetworkPhysicsComponent ? NetworkPhysicsComponent : Owner->FindComponentByClass<UNetworkPhysicsComponent>();
}

void UNetPhysTestActionComponent::InitializeComponent()
{
	Super::InitializeComponent();

	const AActor* Owner = GetOwner();
	const UPrimitiveComponent* Root = Owner ? Cast<UPrimitiveComponent>(Owner->GetRootComponent()) : nullptr;
	const UWorld* World = GetWorld();
	Chaos::FPhysicsSolver* Solver = UE::NetPhysics::Tests::Private::GetActionSolver(World);
	if (Root == nullptr || Solver == nullptr || World == nullptr || !World->IsGameWorld())
	{
		return;
	}
	const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe> NewLog = MakeShared<FNetPhysTestActionLog, ESPMode::ThreadSafe>();
	Log = NewLog;
	Handler = MakeShared<FNetPhysTestActionHandler, ESPMode::ThreadSafe>(NewLog);
	Async = Solver->CreateAndRegisterSimCallbackObject_External<FNetPhysTestActionAsync>(NewLog, Root->GetPhysicsObjectByName(NAME_None));
	Handler->SetAsync(Async);
	SetHandlerEnabled(true);
}

void UNetPhysTestActionComponent::UninitializeComponent()
{
	Super::UninitializeComponent();

	Chaos::FPhysicsSolver* Solver = UE::NetPhysics::Tests::Private::GetActionSolver(GetWorld());
	if (Handler.IsValid())
	{
		Handler->Shutdown();
	}
	if (Log.IsValid())
	{
		FScopeLock ScopeLock(&Log->Lock);
		Log->Scheduled.Reset();
	}
	if (Solver != nullptr && Async != nullptr)
	{
		Solver->UnregisterAndFreeSimCallbackObject_External(Async);
	}
	if (Solver != nullptr && ContactAsync != nullptr)
	{
		Solver->UnregisterAndFreeSimCallbackObject_External(ContactAsync);
	}
	Async = nullptr;
	ContactAsync = nullptr;
}

void UNetPhysTestActionComponent::SetHandlerEnabled(bool bEnabled)
{
	UNetworkPhysicsComponent* NetworkPhysicsComponent = FindNetworkPhysicsComponent();
	if (NetworkPhysicsComponent != nullptr && Handler.IsValid())
	{
		NetworkPhysicsComponent->SetActionHandler(bEnabled ? Handler.Get() : nullptr);
	}
}

void UNetPhysTestActionComponent::SetOtherPhysicsObject(Chaos::FConstPhysicsObjectHandle InPhysicsObject)
{
	if (Async != nullptr)
	{
		Async->OtherPhysicsObject.store(InPhysicsObject);
	}
}

void UNetPhysTestActionComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	SampleReceivedActions();
}

void UNetPhysTestActionComponent::SampleReceivedActions()
{
	UNetworkPhysicsComponent* NetworkPhysicsComponent = FindNetworkPhysicsComponent();
	FAsyncNetworkPhysicsComponent* PhysicsThreadHalf = NetworkPhysicsComponent ? NetworkPhysicsComponent->GetNetworkPhysicsComponent_Internal() : nullptr;
	Chaos::FPhysicsSolver* Solver = UE::NetPhysics::Tests::Private::GetActionSolver(GetWorld());
	if (PhysicsThreadHalf == nullptr || Solver == nullptr || !Log.IsValid())
	{
		return;
	}
	/** What the receive functions of the component put into its game thread input since the physics last took that input. */
	const FAsyncNetworkPhysicsComponentInput* Input = PhysicsThreadHalf->GetProducerInputData_External();
	const int32 Timestamp = Solver->GetMarshallingManager().GetExternalTimestamp_External();
	if (Input == nullptr)
	{
		return;
	}
	const bool bSameInput = Input == LastSampledInput && Timestamp == LastSampledTimestamp;
	const int32 FirstNew = bSameInput ? FMath::Min(NumSampled, Input->ReplicatedActionData.Num()) : 0;
	const int32 LocalFrame = Solver->GetMarshallingManager().GetInternalStep_External();
	const int32 ServerFrame = UE::NetworkPhysicsUtils::LocalToServerFrame(LocalFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_External(GetWorld()));
	for (int32 Index = FirstNew; Index < Input->ReplicatedActionData.Num(); ++Index)
	{
		FNetPhysActionRow Row;
		ReadAction(Input->ReplicatedActionData[Index], Row);
		Row.LocalFrame = LocalFrame;
		Row.ServerFrame = ServerFrame;
		FScopeLock ScopeLock(&Log->Lock);
		Log->Received.Add(Row);
	}
	LastSampledInput = Input;
	LastSampledTimestamp = Timestamp;
	NumSampled = Input->ReplicatedActionData.Num();
}

TInstancedStruct<FNetworkPhysicsActionPayload> UNetPhysTestActionComponent::MakeAction(const FNetPhysActionRequest& Request, int32 Index)
{
	const float Value = Request.Value + static_cast<float>(Index) * Request.ValueStep;
	const int32 Tag = Request.Tag + Index;
	if (Request.Type == ENetPhysActionType::Bare)
	{
		FNetPhysTestBareAction Bare;
		Bare.Style = static_cast<uint8>(Request.Style);
		Bare.Value = Value;
		Bare.Tag = Tag;
		return TInstancedStruct<FNetworkPhysicsActionPayload>::Make<FNetPhysTestBareAction>(Bare);
	}
	if (Request.Type == ENetPhysActionType::Respawn)
	{
		FNetPhysTestRespawnAction Respawn;
		Respawn.Style = static_cast<uint8>(Request.Style);
		Respawn.Value = Value;
		Respawn.Tag = Tag;
		Respawn.bReplays = Request.bReplays;
		Respawn.Location = Request.RespawnLocation;
		return TInstancedStruct<FNetworkPhysicsActionPayload>::Make<FNetPhysTestRespawnAction>(Respawn);
	}
	FNetPhysTestDerivedAction Action;
	Action.Style = static_cast<uint8>(Request.Style);
	Action.Value = Value;
	Action.Kick = Request.Kick;
	Action.Tag = Tag;
	Action.bReplays = Request.bReplays;
	Action.bKicksOtherBody = Request.bKicksOtherBody;
	Action.Extra = Request.Extra;
	Action.Unreflected = Request.Unreflected;
	if (Request.Type == ENetPhysActionType::Derived)
	{
		return TInstancedStruct<FNetworkPhysicsActionPayload>::Make<FNetPhysTestDerivedAction>(Action);
	}
	return TInstancedStruct<FNetworkPhysicsActionPayload>::Make<FNetPhysTestAction>(static_cast<const FNetPhysTestAction&>(Action));
}

bool UNetPhysTestActionComponent::ReadAction(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance, FNetPhysActionRow& OutRow)
{
	const UScriptStruct* Struct = ActionInstance.GetScriptStruct();
	OutRow.Type = ENetPhysActionType::Unknown;
	if (Struct == nullptr)
	{
		return false;
	}
	const FNetworkPhysicsActionPayload& Payload = ActionInstance.Get<FNetworkPhysicsActionPayload>();
	OutRow.ActionId = Payload.ActionId;
	OutRow.SourceId = Payload.SourceId;
	OutRow.DataServerFrame = Payload.ServerFrame;
	OutRow.Style = static_cast<uint8>(Payload.GetAuthorStyle());
	if (const FNetPhysTestAction* Action = ActionInstance.GetPtr<FNetPhysTestAction>())
	{
		OutRow.Type = ENetPhysActionType::Plain;
		OutRow.Value = Action->Value;
		OutRow.Tag = Action->Tag;
		OutRow.bReplays = Action->bReplays;
		if (const FNetPhysTestDerivedAction* Derived = ActionInstance.GetPtr<FNetPhysTestDerivedAction>())
		{
			OutRow.Type = ENetPhysActionType::Derived;
			OutRow.Extra = Derived->Extra;
			OutRow.Unreflected = Derived->Unreflected;
		}
		return true;
	}
	if (const FNetPhysTestBareAction* Bare = ActionInstance.GetPtr<FNetPhysTestBareAction>())
	{
		OutRow.Type = ENetPhysActionType::Bare;
		OutRow.Value = Bare->Value;
		OutRow.Tag = Bare->Tag;
		return true;
	}
	return false;
}

void UNetPhysTestActionComponent::Enqueue(const FNetPhysActionRequest& Request, const UObject* SourceObject)
{
	UNetworkPhysicsComponent* NetworkPhysicsComponent = FindNetworkPhysicsComponent();
	const UWorld* World = GetWorld();
	if (NetworkPhysicsComponent == nullptr || World == nullptr || !Log.IsValid())
	{
		return;
	}
	const bool bUsesObject = Request.Source != ENetPhysActionSource::Id;

	if (Request.Thread != ENetPhysActionThread::Game)
	{
		Chaos::FPhysicsSolver* Solver = UE::NetPhysics::Tests::Private::GetActionSolver(World);
		if (Request.Thread == ENetPhysActionThread::PhysicsContactModification && ContactAsync == nullptr && Solver != nullptr)
		{
			ContactAsync = Solver->CreateAndRegisterSimCallbackObject_External<FNetPhysTestActionContactAsync>(Log.ToSharedRef());
		}
		/** The physics thread functions take a source id alone, so an object source is resolved here, as game code would. */
		const uint32 SourceId = bUsesObject ? UE::NetworkPhysicsUtils::GetNetworkStableHash_External(SourceObject) : Request.SourceId;
		for (int32 Index = 0; Index < Request.Count; ++Index)
		{
			FNetPhysScheduledActionEnqueue Scheduled;
			Scheduled.Action = MakeAction(Request, Index);
			Scheduled.PhysicsThreadHalf = NetworkPhysicsComponent->GetNetworkPhysicsComponent_Internal();
			Scheduled.Thread = Request.Thread;
			Scheduled.Timing = Request.Timing;
			Scheduled.DelaySeconds = Request.DelaySeconds;
			Scheduled.AtServerFrame = Request.AtServerFrame;
			Scheduled.OnServerFrame = Request.OnServerFrame;
			Scheduled.bRepeatInResim = Request.bRepeatInResim;
			Scheduled.SourceId = SourceId;
			Scheduled.bReliable = Request.bReliable;
			FScopeLock ScopeLock(&Log->Lock);
			Log->Scheduled.Add(MoveTemp(Scheduled));
		}
		return;
	}

	const int32 LocalFrame = UE::NetworkPhysicsUtils::ServerToLocalFrame(Request.AtServerFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_External(World));
	for (int32 Index = 0; Index < Request.Count; ++Index)
	{
		TInstancedStruct<FNetworkPhysicsActionPayload> Action = MakeAction(Request, Index);
		switch (Request.Timing)
		{
		case ENetPhysActionTiming::Delay:
			if (bUsesObject)
			{
				NetworkPhysicsComponent->EnqueueScheduledActionInstance_External(MoveTemp(Action), SourceObject, Request.DelaySeconds, Request.bReliable);
			}
			else
			{
				NetworkPhysicsComponent->EnqueueScheduledActionInstance_External(MoveTemp(Action), Request.SourceId, Request.DelaySeconds, Request.bReliable);
			}
			break;
		case ENetPhysActionTiming::AtFrame:
			if (bUsesObject)
			{
				NetworkPhysicsComponent->EnqueueScheduledActionInstanceAtFrame_External(MoveTemp(Action), SourceObject, LocalFrame, Request.bReliable);
			}
			else
			{
				NetworkPhysicsComponent->EnqueueScheduledActionInstanceAtFrame_External(MoveTemp(Action), Request.SourceId, LocalFrame, Request.bReliable);
			}
			break;
		default:
			if (bUsesObject)
			{
				NetworkPhysicsComponent->EnqueueImmediateActionInstance_External(MoveTemp(Action), SourceObject, Request.bReliable);
			}
			else
			{
				NetworkPhysicsComponent->EnqueueImmediateActionInstance_External(MoveTemp(Action), Request.SourceId, Request.bReliable);
			}
			break;
		}
	}
}

void UNetPhysTestActionComponent::SendToServer(const FNetPhysActionRequest& Request, uint16 ActionId, int32 ServerFrame)
{
	UNetworkPhysicsComponent* NetworkPhysicsComponent = FindNetworkPhysicsComponent();
	UFunction* Function = NetworkPhysicsComponent ? NetworkPhysicsComponent->FindFunction(Request.bReliable ? TEXT("ServerReceiveReliableActionCollection") : TEXT("ServerReceiveUnreliableActionCollection")) : nullptr;
	if (Function == nullptr)
	{
		return;
	}
	/** The one parameter of both calls. */
	struct FParameters
	{
		FNetworkPhysicsActionCollection ClientActionCollection;
	};
	FParameters Parameters;
	for (int32 Index = 0; Index < Request.Count; ++Index)
	{
		TInstancedStruct<FNetworkPhysicsActionPayload> Action = MakeAction(Request, Index);
		FNetworkPhysicsActionPayload& Payload = Action.GetMutable<FNetworkPhysicsActionPayload>();
		Payload.ActionId = ActionId;
		Payload.ServerFrame = ServerFrame;
		Payload.SourceId = Request.SourceId;
		Parameters.ClientActionCollection.DataArray.Add(MoveTemp(Action));
	}
	NetworkPhysicsComponent->ProcessEvent(Function, &Parameters);
}

ANetPhysTestActionPawn::ANetPhysTestActionPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Actions = CreateDefaultSubobject<UNetPhysTestActionComponent>(TEXT("Actions"));
}

ANetPhysTestActionPayloadPawn::ANetPhysTestActionPayloadPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Actions = CreateDefaultSubobject<UNetPhysTestActionComponent>(TEXT("Actions"));
}

ANetPhysTestActionOnlyPawn::ANetPhysTestActionOnlyPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Actions = CreateDefaultSubobject<UNetPhysTestActionComponent>(TEXT("Actions"));
}

ANetPhysTestActionActor::ANetPhysTestActionActor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Actions = CreateDefaultSubobject<UNetPhysTestActionComponent>(TEXT("Actions"));
}

ANetPhysTestActionOnlyActor::ANetPhysTestActionOnlyActor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Legacy, ENetPhysDriveRegistration::None, /*bInAddComponentAtInitialize*/ false);
	Actions = CreateDefaultSubobject<UNetPhysTestActionComponent>(TEXT("Actions"));
}
