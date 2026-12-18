// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestPawn.h"

#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Components/BoxComponent.h"
#include "Containers/Map.h"
#include "Engine/CollisionProfile.h"
#include "Engine/ReplicatedState.h"
#include "Engine/World.h"
#include "Framework/Threading.h"
#include "Misc/ScopeLock.h"
#include "Net/UnrealNetwork.h"
#include "NetPhysTestPawnPayload.h"
#include "NetPhysTestPawnSettings.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/PhysicsReplicationQuantization.h"
#include "PhysicsEngine/BodyInstance.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestPawn)

namespace UE::NetPhysics::Tests::Private
{
	static uint8 GetDataFlags(const FNetworkPhysicsData& Data)
	{
		return (Data.bReceivedData ? 1 : 0) | (Data.bDataAltered ? 2 : 0) | (Data.bImportant ? 4 : 0);
	}

	/** The physics thread half of the drive a data struct was handed; null, and the call counted, once the drive uninitialized. */
	static FNetPhysTestDriveAsync* GetDriveAsync(const UActorComponent* NetworkComponent)
	{
		const UNetPhysTestDriveComponent* Drive = static_cast<const UNetPhysTestDriveComponent*>(NetworkComponent);
		FNetPhysTestDriveAsync* Async = Drive ? Drive->GetAsync() : nullptr;
		if (Drive != nullptr && Async == nullptr)
		{
			Drive->CountCallbackAfterShutdown();
		}
		return Async;
	}

	/** Flags data the drive builds as important when its server frame is one the planted period divides. */
	static void PlantImportance(FNetworkPhysicsData& Data, const FNetPhysTestDriveAsync& Async)
	{
		const int32 Period = Async.ImportantFramePeriod.load();
		if (Period > 0)
		{
			Data.bImportant = (Data.ServerFrame % Period) == 0;
		}
	}
}

FNetPhysInputComparison CompareAppliedInputs(TConstArrayView<FNetPhysPawnCallbackRow> ServerRows, TConstArrayView<FNetPhysPawnCallbackRow> OwnerRows, int32 FromServerFrame, int32 ToServerFrame)
{
	TMap<int32, float> OwnerValueByFrame;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim)
		{
			OwnerValueByFrame.Add(Row.ServerFrame, Row.Value);
		}
	}

	FNetPhysInputComparison Comparison;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.Kind != ENetPhysPawnCallback::ApplyInput || Row.bIsResim || Row.ServerFrame < FromServerFrame || Row.ServerFrame > ToServerFrame)
		{
			continue;
		}
		++Comparison.NumServerFrames;
		Comparison.NumNotReceived += (Row.Flags & 1) == 0 ? 1 : 0;
		const float* OwnerValue = OwnerValueByFrame.Find(Row.ServerFrame);
		if (OwnerValue == nullptr)
		{
			++Comparison.NumWithoutOwnerInput;
		}
		else if (*OwnerValue == Row.Value)
		{
			++Comparison.NumEqual;
		}
		else
		{
			++Comparison.NumDifferent;
			Comparison.FirstDifferentServerFrame = Comparison.FirstDifferentServerFrame == INDEX_NONE ? Row.ServerFrame : Comparison.FirstDifferentServerFrame;
		}
	}
	return Comparison;
}

void FNetPhysTestPawnInput::ApplyData(UActorComponent* NetworkComponent) const
{
	if (FNetPhysTestDriveAsync* Async = UE::NetPhysics::Tests::Private::GetDriveAsync(NetworkComponent))
	{
		Async->Move = Move;
		Async->LogCallback(ENetPhysPawnCallback::ApplyInput, UE::NetPhysics::Tests::Private::GetDataFlags(*this), Move.X, ServerFrame, Marks);
	}
}

void FNetPhysTestPawnInput::BuildData(const UActorComponent* NetworkComponent)
{
	if (FNetPhysTestDriveAsync* Async = UE::NetPhysics::Tests::Private::GetDriveAsync(NetworkComponent))
	{
		Move = Async->Move;
		Marks = FNetPhysPawnDataMarks();
		ServerFrame += Async->GetLog().NumFramesToStampAhead.exchange(0);
		UE::NetPhysics::Tests::Private::PlantImportance(*this, *Async);
		Async->LogCallback(ENetPhysPawnCallback::BuildInput, UE::NetPhysics::Tests::Private::GetDataFlags(*this), Move.X, ServerFrame);
	}
}

void FNetPhysTestPawnInput::InterpolateData(const FNetworkPhysicsData& MinData, const FNetworkPhysicsData& MaxData)
{
	const FNetPhysTestPawnInput& MinInput = static_cast<const FNetPhysTestPawnInput&>(MinData);
	const FNetPhysTestPawnInput& MaxInput = static_cast<const FNetPhysTestPawnInput&>(MaxData);
	const int32 FrameSpan = MaxInput.LocalFrame - MinInput.LocalFrame;
	const float Alpha = FrameSpan > 0 ? static_cast<float>(LocalFrame - MinInput.LocalFrame) / static_cast<float>(FrameSpan) : 0.5f;
	Move = FMath::Lerp(MinInput.Move, MaxInput.Move, FMath::Clamp(Alpha, 0.0f, 1.0f));
	Marks = FNetPhysPawnDataMarks();
	Marks.NumInterpolated = 1;
}

void FNetPhysTestPawnInput::MergeData(const FNetworkPhysicsData& FromData)
{
	const FNetPhysTestPawnInput& FromInput = static_cast<const FNetPhysTestPawnInput&>(FromData);
	Move = FromInput.Move.SizeSquared() > Move.SizeSquared() ? FromInput.Move : Move;
	Marks.NumMerged += 1 + FromInput.Marks.NumMerged;
}

void FNetPhysTestPawnInput::DecayData(float DecayAmount)
{
	Move *= (1.0f - DecayAmount);
	Marks.DecayAmount = DecayAmount;
}

bool FNetPhysTestPawnInput::CompareData(const FNetworkPhysicsData& PredictedData)
{
	const FNetPhysTestPawnInput& PredictedInput = static_cast<const FNetPhysTestPawnInput&>(PredictedData);
	return Move.Equals(PredictedInput.Move);
}

bool FNetPhysTestPawnInput::NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess)
{
	SerializeFrames(Ar);
	Ar << Move;
	if (Ar.IsLoading())
	{
		Marks = FNetPhysPawnDataMarks();
	}
	bOutSuccess = true;
	return true;
}

void FNetPhysTestPawnInput::ValidateData(const UActorComponent* NetworkComponent)
{
	const UNetPhysTestDriveComponent* Drive = static_cast<const UNetPhysTestDriveComponent*>(NetworkComponent);
	FNetPhysTestDriveAsync* Async = Drive ? Drive->GetAsync() : nullptr;
	if (Async == nullptr)
	{
		return;
	}
	FNetPhysPawnCallbackLog& Log = Async->GetLog();
	if (Log.bLogsLegacyValidation.load())
	{
#if PHYSICS_THREAD_CONTEXT
		const bool bIsInPhysicsStep = Chaos::IsInPhysicsThreadContext();
#else
		const bool bIsInPhysicsStep = !IsInGameThread();
#endif
		const uint8 ThreadFlag = bIsInPhysicsStep ? 0 : FNetPhysPawnCallbackRow::GameThreadFlag;
		Async->LogCallback(ENetPhysPawnCallback::ValidateInput, UE::NetPhysics::Tests::Private::GetDataFlags(*this) | ThreadFlag, Move.X, ServerFrame, Marks);
	}
	const float Clamp = Log.ValidationClamp.load();
	if (Clamp > 0.0f)
	{
		Move.X = FMath::IsFinite(Move.X) ? FMath::Clamp(Move.X, -Clamp, Clamp) : 0.0f;
		Move.Y = FMath::IsFinite(Move.Y) ? FMath::Clamp(Move.Y, -Clamp, Clamp) : 0.0f;
	}
}

void FNetPhysTestPawnState::ApplyData(UActorComponent* NetworkComponent) const
{
	if (FNetPhysTestDriveAsync* Async = UE::NetPhysics::Tests::Private::GetDriveAsync(NetworkComponent))
	{
		Async->Charge = Charge;
		Async->LogCallback(ENetPhysPawnCallback::ApplyState, UE::NetPhysics::Tests::Private::GetDataFlags(*this), Charge, ServerFrame);
	}
}

void FNetPhysTestPawnState::BuildData(const UActorComponent* NetworkComponent)
{
	if (FNetPhysTestDriveAsync* Async = UE::NetPhysics::Tests::Private::GetDriveAsync(NetworkComponent))
	{
		Charge = Async->Charge;
		bComparesCharge = Async->GetLog().bStateComparesCharge.load();
		UE::NetPhysics::Tests::Private::PlantImportance(*this, *Async);
		Async->LogCallback(ENetPhysPawnCallback::BuildState, UE::NetPhysics::Tests::Private::GetDataFlags(*this), Charge, ServerFrame);
	}
}

bool FNetPhysTestPawnState::NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess)
{
	SerializeFrames(Ar);
	Ar << Charge;
	bOutSuccess = true;
	return true;
}

bool FNetPhysTestPawnState::CompareData(const FNetworkPhysicsData& PredictedData)
{
	const FNetPhysTestPawnState& PredictedState = static_cast<const FNetPhysTestPawnState&>(PredictedData);
	return !PredictedState.bComparesCharge || FMath::IsNearlyEqual(Charge, PredictedState.Charge);
}

void UNetPhysTestDriveComponent::SetValidation(bool bLogLegacyValidation, float ClampLimit)
{
	const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> Log = GetOrCreateCallbackLog();
	Log->bLogsLegacyValidation.store(bLogLegacyValidation);
	Log->ValidationClamp.store(ClampLimit);
}

void UNetPhysTestDriveComponent::StampNextInputAhead(int32 NumFrames)
{
	GetOrCreateCallbackLog()->NumFramesToStampAhead.store(NumFrames);
}

void UNetPhysTestDriveComponent::SetStateComparesCharge(bool bInStateComparesCharge)
{
	GetOrCreateCallbackLog()->bStateComparesCharge.store(bInStateComparesCharge);
}

UNetPhysTestDriveComponent::UNetPhysTestDriveComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	PrimaryComponentTick.bCanEverTick = true;
	bWantsInitializeComponent = true;
	bAutoActivate = true;
	SetIsReplicatedByDefault(true);

	/** Optional: the class of an actor whose drive adds the component at runtime, or never, tells its initializer not to create it. */
	NetworkPhysicsComponent = CreateOptionalDefaultSubobject<UNetworkPhysicsComponent>(TEXT("NetworkPhysicsComponent"));
	if (NetworkPhysicsComponent != nullptr)
	{
		NetworkPhysicsComponent->SetNetAddressable();
		NetworkPhysicsComponent->SetIsReplicated(true);
	}
}

TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> UNetPhysTestDriveComponent::GetOrCreateCallbackLog()
{
	if (!CallbackLog.IsValid())
	{
		const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> NewLog = MakeShared<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>();
		CallbackLog = NewLog;
		PayloadHandler = MakeShared<FNetPhysTestDrivePayloadHandler, ESPMode::ThreadSafe>(NewLog);
	}
	return CallbackLog.ToSharedRef();
}

void UNetPhysTestDriveComponent::OnRegister()
{
	Super::OnRegister();

	const UWorld* World = GetWorld();
	if (Registration == ENetPhysDriveRegistration::AtRegister && !bHasRegisteredAtRegister && World != nullptr && World->IsGameWorld())
	{
		bHasRegisteredAtRegister = true;
		RegisterDataHistory(Model);
	}
}

void UNetPhysTestDriveComponent::InitializeComponent()
{
	Super::InitializeComponent();

	const AActor* Owner = GetOwner();
	UPrimitiveComponent* Root = DrivenBody ? DrivenBody.Get() : (Owner ? Cast<UPrimitiveComponent>(Owner->GetRootComponent()) : nullptr);
	const UWorld* World = GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
	if (Root == nullptr || Solver == nullptr)
	{
		return;
	}
	const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> NewLog = GetOrCreateCallbackLog();
	Async = Solver->CreateAndRegisterSimCallbackObject_External<FNetPhysTestDriveAsync>(NewLog, Root->GetPhysicsObjectByName(NAME_None));
	PayloadHandler->SetAsync(Async);
	if (bAddComponentAtInitialize)
	{
		AddNetworkPhysicsComponent(/*bRegisterDataFirst*/ false, Model);
	}
	if (NetworkPhysicsComponent != nullptr && Registration == ENetPhysDriveRegistration::AtInitialize)
	{
		/** Before the network physics component begins play: a registration after that reaches its physics thread half without the component to call. */
		RegisterDataHistory(Model);
	}
	if (DrivenBody != nullptr && NetworkPhysicsComponent != nullptr)
	{
		/** The component takes the actor's root by itself; a drive for another body names it. */
		NetworkPhysicsComponent->SetPhysicsObject(DrivenBody->GetPhysicsObjectByName(NAME_None));
	}
}

void UNetPhysTestDriveComponent::AddNetworkPhysicsComponent(bool bRegisterDataFirst, ENetPhysPawnModel InModel)
{
	AActor* Owner = GetOwner();
	if (Owner == nullptr || NetworkPhysicsComponent != nullptr)
	{
		return;
	}
	NetworkPhysicsComponent = NewObject<UNetworkPhysicsComponent>(Owner, TEXT("NetPhysTest_NetworkPhysicsComponent"), RF_Transient);
	/** Not a default subobject, so the stable name has to be declared for the component to replicate. */
	NetworkPhysicsComponent->SetNetAddressable();
	NetworkPhysicsComponent->SetIsReplicated(true);
	if (bRegisterDataFirst)
	{
		RegisterDataHistory(InModel);
	}
	NetworkPhysicsComponent->RegisterComponent();
	if (!NetworkPhysicsComponent->HasBeenInitialized())
	{
		NetworkPhysicsComponent->InitializeComponent();
	}
	NetworkPhysicsComponent->Activate(/*bReset*/ true);
}

void UNetPhysTestDriveComponent::RegisterDataHistory(ENetPhysPawnModel InModel)
{
	if (NetworkPhysicsComponent == nullptr)
	{
		return;
	}
	Model = InModel;
	if (InModel == ENetPhysPawnModel::Payload)
	{
		const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> Log = GetOrCreateCallbackLog();
		if (bRegistersExternalHandler && !PayloadExternalHandler.IsValid())
		{
			PayloadExternalHandler = MakeShared<FNetPhysTestDrivePayloadExternalHandler, ESPMode::ThreadSafe>(Log, this);
		}
		NetworkPhysicsComponent->CreateDataHistory<FNetPhysTestPawnPayloadInput, FNetPhysTestPawnPayloadState>(PayloadHandler.Get(), bRegistersExternalHandler ? PayloadExternalHandler.Get() : nullptr);
	}
	else if (InModel == ENetPhysPawnModel::LegacyInputOnly)
	{
		NetworkPhysicsComponent->CreateInputHistory<FNetPhysTestPawnInput>(this);
	}
	else
	{
		NetworkPhysicsComponent->CreateDataHistory<FNetPhysTestPawnTraits>(this);
	}
}

void UNetPhysTestDriveComponent::RegisterDataWithoutConsumer(UNetworkPhysicsComponent& Component, ENetPhysPawnModel InModel)
{
	if (InModel == ENetPhysPawnModel::Payload)
	{
		Component.CreateDataHistory<FNetPhysTestPawnPayloadInput, FNetPhysTestPawnPayloadState>(static_cast<TNetworkPhysicsInputState_Internal<FNetPhysTestPawnPayloadInput, FNetPhysTestPawnPayloadState>*>(nullptr));
	}
	else if (InModel == ENetPhysPawnModel::LegacyInputOnly)
	{
		Component.CreateInputHistory<FNetPhysTestPawnInput>(static_cast<UActorComponent*>(nullptr));
	}
	else
	{
		Component.CreateDataHistory<FNetPhysTestPawnTraits>(static_cast<UActorComponent*>(nullptr));
	}
}

void UNetPhysTestDriveComponent::RegisterOtherLegacyData()
{
	if (NetworkPhysicsComponent != nullptr)
	{
		Model = ENetPhysPawnModel::Legacy;
		NetworkPhysicsComponent->CreateDataHistory<FNetPhysTestPawnOtherTraits>(this);
	}
}

void UNetPhysTestDriveComponent::SetReadsInputInResim(bool bInReadsInputInResim)
{
	if (Async != nullptr)
	{
		Async->bReadsInputInResim.store(bInReadsInputInResim);
	}
}

void UNetPhysTestDriveComponent::SetImportantFramePeriod(int32 Period)
{
	if (Async != nullptr)
	{
		Async->ImportantFramePeriod.store(Period);
	}
}

bool UNetPhysTestDriveComponent::IsFeedingInput() const
{
	if (NetworkPhysicsComponent != nullptr)
	{
		return NetworkPhysicsComponent->IsLocallyControlled();
	}
	const APawn* Pawn = Cast<APawn>(GetOwner());
	return Pawn != nullptr && Pawn->IsLocallyControlled();
}

void UNetPhysTestDriveComponent::CountCallbackAfterShutdown() const
{
	if (CallbackLog.IsValid())
	{
		FScopeLock ScopeLock(&CallbackLog->Lock);
		++CallbackLog->NumCallbacksAfterShutdown;
	}
}

void UNetPhysTestDriveComponent::UninitializeComponent()
{
	Super::UninitializeComponent();

	const UWorld* World = GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
	if (PayloadHandler.IsValid())
	{
		PayloadHandler->Shutdown();
	}
	if (Async != nullptr && Solver != nullptr)
	{
		Solver->UnregisterAndFreeSimCallbackObject_External(Async);
	}
	Async = nullptr;
}

void UNetPhysTestDriveComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	/** A drive that fed once keeps writing after it lost control: the physics thread would go on reading the last input it was given otherwise. */
	const bool bFeedsInput = bFeedsInputOnEveryRole || IsFeedingInput();
	if (Async == nullptr || (!bFeedsInput && !bHasFedInput))
	{
		return;
	}
	bHasFedInput = true;
	if (FNetPhysTestDriveAsyncInput* Input = Async->GetProducerInputData_External())
	{
		Input->Move = bFeedsInput ? FVector2f(MoveInput) : FVector2f::ZeroVector;
		Input->bIsLocallyControlled = bFeedsInput;
	}
}

TArray<FNetPhysPawnCallbackRow> UNetPhysTestDriveComponent::CopyCallbackRows() const
{
	if (!CallbackLog.IsValid())
	{
		return TArray<FNetPhysPawnCallbackRow>();
	}
	FScopeLock ScopeLock(&CallbackLog->Lock);
	return CallbackLog->Rows;
}

int32 UNetPhysTestDriveComponent::GetNumFirstResimSteps() const
{
	if (!CallbackLog.IsValid())
	{
		return 0;
	}
	FScopeLock ScopeLock(&CallbackLog->Lock);
	return CallbackLog->NumFirstResimSteps;
}

int32 UNetPhysTestDriveComponent::GetNumCallbacksAfterShutdown() const
{
	if (!CallbackLog.IsValid())
	{
		return 0;
	}
	FScopeLock ScopeLock(&CallbackLog->Lock);
	return CallbackLog->NumCallbacksAfterShutdown;
}

ANetPhysTestPawn::ANetPhysTestPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Box = CreateDefaultSubobject<UBoxComponent>(TEXT("Box"));
	RootComponent = Box;
	Box->InitBoxExtent(FVector(HalfExtent));
	Box->BodyInstance.SetMassOverride(MassKg, true);
	Box->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Box->SetSimulatePhysics(true);
	Box->BodyInstance.SleepFamily = ESleepFamily::Custom;
	Box->BodyInstance.CustomSleepThresholdMultiplier = 0.0f;

	Drive = CreateDefaultSubobject<UNetPhysTestDriveComponent>(TEXT("Drive"));
}

void ANetPhysTestPawn::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestPawn, Setup);
}

void ANetPhysTestPawn::BeginPlay()
{
	/** Before the components begin play: the network physics component hands the mode to its physics thread half then and not again. */
	SetPhysicsReplicationMode(EPhysicsReplicationMode::Resimulation);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Drive->GetNetworkPhysicsComponent();
	if (Setup.bSetCompareFlags && NetworkPhysicsComponent != nullptr)
	{
		NetworkPhysicsComponent->SetCompareStateToTriggerRewind(Setup.bCompareState, Setup.bCompareStateIncludeSimProxies);
		NetworkPhysicsComponent->SetCompareInputToTriggerRewind(Setup.bCompareInput);
	}
	if (Setup.bRaiseQuantization)
	{
		FRepMovement& Movement = GetReplicatedMovement_Mutable();
		Movement.LocationQuantizationLevel = EVectorQuantization::RoundTwoDecimals;
		Movement.VelocityQuantizationLevel = EVectorQuantization::RoundTwoDecimals;
		Movement.RotationQuantizationLevel = ERotatorQuantization::ShortComponents;
		/** The engine registers a body for per-step quantization when its physics state is created, which was before the pawn knew its levels. */
		UE::PhysicsReplicationQuantization::NotifyComponentPhysicsState(Box, /*bRegister*/ true);
	}
	Super::BeginPlay();
}

FNetPhysTestDriveAsync::FNetPhysTestDriveAsync(const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>& InCallbackLog, Chaos::FConstPhysicsObjectHandle InPhysicsObject)
	: CallbackLog(InCallbackLog)
	, PhysicsObject(InPhysicsObject)
{
}

FName FNetPhysTestDriveAsync::GetFNameForStatId() const
{
	static const FLazyName StaticName("FNetPhysTestDriveAsync");
	return StaticName;
}

void FNetPhysTestDriveAsync::ProcessInputs_Internal(int32 PhysicsStep)
{
	/** A resimulated step takes its move from the input history, through ApplyData. */
	const FNetPhysTestDriveAsyncInput* Input = GetConsumerInput_Internal();
	if (Input != nullptr && Input->bIsLocallyControlled && (!GetSolver()->IsResimming() || bReadsInputInResim.load()))
	{
		Move = Input->Move;
	}
	LogCallback(ENetPhysPawnCallback::ProcessInputs, 0, Move.X);
}

void FNetPhysTestDriveAsync::FirstPreResimStep_Internal(int32 PhysicsStep)
{
	++NumResims;
	FScopeLock ScopeLock(&CallbackLog->Lock);
	++CallbackLog->NumFirstResimSteps;
}

void FNetPhysTestDriveAsync::OnPreSimulate_Internal()
{
	LogCallback(ENetPhysPawnCallback::Simulate, 0, Move.X);

	Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
	Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(PhysicsObject);
	if (Particle == nullptr || !Particle->IsDynamic())
	{
		return;
	}
	/** The charge changes the force by a thousandth at most: enough to show in the state rows, too little to diverge past a resimulation threshold. */
	const float ChargeScale = 1.0f + 0.001f * (Charge / MaxCharge);
	/** A move that is not finite is what a hostile client can send: it drives nothing. */
	if (!Move.IsNearlyZero() && FMath::IsFinite(Move.X) && FMath::IsFinite(Move.Y))
	{
		Particle->AddForce(Chaos::FVec3(Move.X, Move.Y, 0.0) * DriveAcceleration * ChargeScale * Particle->M());
		Charge = FMath::Min(Charge + 1.0f, MaxCharge);
	}
}

void FNetPhysTestDriveAsync::LogCallback(ENetPhysPawnCallback Kind, uint8 Flags, float Value, int32 DataServerFrame, const FNetPhysPawnDataMarks& Marks)
{
	Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver());
	FNetPhysPawnCallbackRow Row;
	Row.Kind = Kind;
	Row.LocalFrame = RigidsSolver->GetCurrentFrame();
	/** A row the game thread logs is a validation on the server, whose frames are server frames; the tick offset is the physics thread's to read. */
	const bool bOnGameThread = (Flags & FNetPhysPawnCallbackRow::GameThreadFlag) != 0;
	Row.ServerFrame = bOnGameThread ? Row.LocalFrame : UE::NetworkPhysicsUtils::LocalToServerFrame(Row.LocalFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver));
	Row.bIsResim = GetSolver()->IsResimming();
	Row.Pass = Row.bIsResim ? NumResims : 0;
	Row.Flags = Flags;
	Row.Value = Value;
	Row.DataServerFrame = DataServerFrame == INDEX_NONE ? Row.ServerFrame : DataServerFrame;
	Row.Marks = Marks;

	FScopeLock ScopeLock(&CallbackLog->Lock);
	CallbackLog->Rows.Add(Row);
}
