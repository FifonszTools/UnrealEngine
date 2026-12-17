// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestPawn.h"

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "EnhancedInputComponent.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "UObject/Package.h"

FCadenceTestPawnParams ACadenceTestPawn::NextParams;

namespace UE::Cadence::Tests::Private
{
	/** Transform in the summary, held stick and velocity in the opaque state: everything the predicted tick reads forward. */
	class FTestPawnStateSource : public ICadenceStateSource
	{
	public:
		explicit FTestPawnStateSource(ACadenceTestPawn* InPawn)
			: Pawn(InPawn)
		{
		}

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			const ACadenceTestPawn* Tracked = Pawn.Get();
			if (Tracked == nullptr)
			{
				return false;
			}
			OutState.X = Tracked->GetActorLocation();
			OutState.R = Tracked->GetActorQuat();
			OutState.V = OutState.R.GetForwardVector() * Tracked->Velocity;
			OutState.W = FVector::ZeroVector;
			OutState.bSleeping = false;
			return true;
		}

		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			ACadenceTestPawn* Tracked = Pawn.Get();
			USceneComponent* Root = Tracked ? Tracked->GetRootComponent() : nullptr;
			if (Root == nullptr)
			{
				return false;
			}
			Root->SetWorldLocationAndRotationNoPhysics(State.X, State.R.Rotator());
			return true;
		}

		virtual bool IsValid_GameThread() const override
		{
			return Pawn.IsValid();
		}

		virtual void SaveOpaqueState_GameThread(TArray<uint8>& OutBytes) const override
		{
			OutBytes.Reset();
			if (const ACadenceTestPawn* Tracked = Pawn.Get())
			{
				Tracked->WriteOpaque(OutBytes);
			}
		}

		virtual void LoadOpaqueState_GameThread(TConstArrayView<uint8> Bytes) override
		{
			ACadenceTestPawn* Tracked = Pawn.Get();
			double Values[3] = { 0.0, 0.0, 0.0 };
			/** A stick kept outside the state leaves the velocity alone in the bytes. */
			const int32 NumBytes = (Tracked != nullptr && Tracked->IsStickInState()) ? sizeof(Values) : sizeof(double);
			if (Tracked == nullptr || Bytes.Num() != NumBytes)
			{
				return;
			}
			FMemory::Memcpy(Values, Bytes.GetData(), NumBytes);
			if (Tracked->IsStickInState())
			{
				Tracked->HeldInput = FVector2D(Values[0], Values[1]);
				Tracked->Velocity = Values[2];
			}
			else
			{
				Tracked->Velocity = Values[0];
			}
		}

		virtual const APlayerState* GetDrivingPlayer_GameThread() const override
		{
			const ACadenceTestPawn* Tracked = Pawn.Get();
			return Tracked ? Tracked->GetPlayerState() : nullptr;
		}

		virtual FString GetDebugName() const override
		{
			return GetNameSafe(Pawn.Get());
		}

	private:
		TWeakObjectPtr<ACadenceTestPawn> Pawn;
	};

	/** A link's position in the summary: what another object's tick moves, and its own. */
	class FTestLinkStateSource : public ICadenceStateSource
	{
	public:
		FTestLinkStateSource(ACadenceTestPawn* InPawn, UCadenceTestLink* InLink)
			: Pawn(InPawn)
			, Link(InLink)
		{
		}

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			const UCadenceTestLink* Tracked = Link.Get();
			if (Tracked == nullptr)
			{
				return false;
			}
			OutState.X = Tracked->Location;
			return true;
		}

		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			UCadenceTestLink* Tracked = Link.Get();
			if (Tracked == nullptr)
			{
				return false;
			}
			Tracked->Location = State.X;
			return true;
		}

		virtual bool IsValid_GameThread() const override
		{
			return Link.IsValid();
		}

		virtual const APlayerState* GetDrivingPlayer_GameThread() const override
		{
			const ACadenceTestPawn* Owner = Pawn.Get();
			return Owner ? Owner->GetPlayerState() : nullptr;
		}

		virtual FString GetDebugName() const override
		{
			return GetNameSafe(Link.Get());
		}

	private:
		TWeakObjectPtr<ACadenceTestPawn> Pawn;
		TWeakObjectPtr<UCadenceTestLink> Link;
	};
}

ACadenceTestPawn::ACadenceTestPawn()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(false);
	SetNetUpdateFrequency(100.0f);

	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);
	Links[0] = CreateDefaultSubobject<UCadenceTestLink>(TEXT("Link0"));
	Links[1] = CreateDefaultSubobject<UCadenceTestLink>(TEXT("Link1"));

	PredictedTick.bCanEverTick = true;
	PredictedTick.bStartWithTickEnabled = false;
	PredictedTick.Pawn = this;

	Params = NextParams;
}

const UInputAction* ACadenceTestPawn::GetMoveAction()
{
	static const FName ActionName(TEXT("IA_CadenceTestsMove"));
	UPackage* Package = CreatePackage(TEXT("/Temp/CadenceTests"));
	Package->SetFlags(RF_Transient);
	if (UInputAction* Existing = FindObject<UInputAction>(Package, *ActionName.ToString()))
	{
		return Existing;
	}
	UInputAction* Action = NewObject<UInputAction>(Package, ActionName, RF_Public | RF_Standalone | RF_Transient);
	Action->ValueType = EInputActionValueType::Axis2D;
	/** Name-stable for networking, so Cadence Input can reference it in a packet; server and client of a spec share it. */
	Action->SetFlags(RF_WasLoaded);
	Action->AddToRoot();
	return Action;
}

const UInputAction* ACadenceTestPawn::GetButtonAction()
{
	static const FName ActionName(TEXT("IA_CadenceTestsButton"));
	UPackage* Package = CreatePackage(TEXT("/Temp/CadenceTests"));
	Package->SetFlags(RF_Transient);
	if (UInputAction* Existing = FindObject<UInputAction>(Package, *ActionName.ToString()))
	{
		return Existing;
	}
	UInputAction* Action = NewObject<UInputAction>(Package, ActionName, RF_Public | RF_Standalone | RF_Transient);
	Action->ValueType = EInputActionValueType::Boolean;
	Action->SetFlags(RF_WasLoaded);
	Action->AddToRoot();
	return Action;
}

void ACadenceTestPawn::WriteOpaque(TArray<uint8>& OutBytes) const
{
	if (!IsStickInState())
	{
		OutBytes.SetNumUninitialized(sizeof(double));
		FMemory::Memcpy(OutBytes.GetData(), &Velocity, sizeof(double));
		return;
	}
	const double Values[3] = { HeldInput.X, HeldInput.Y, Velocity };
	OutBytes.SetNumUninitialized(sizeof(Values));
	FMemory::Memcpy(OutBytes.GetData(), Values, sizeof(Values));
}

void ACadenceTestPawn::IntegrateModel(const FCadenceTestPawnParams& InParams, const FVector2D& Stick, float DeltaTime, double& InOutVelocity, FVector& InOutLocation, FQuat& InOutRotation)
{
	if (InParams.Model == ECadenceTestPawnModel::Linear)
	{
		const FVector Direction = InOutRotation.GetForwardVector() * Stick.X + InOutRotation.GetRightVector() * Stick.Y;
		InOutVelocity = Stick.X * InParams.MaxSpeed;
		InOutLocation += Direction * (InParams.MaxSpeed * DeltaTime);
		return;
	}

	const double Throttle = FMath::Clamp(Stick.X, -1.0, 1.0);
	const double Steer = FMath::Clamp(Stick.Y, -1.0, 1.0);
	double NewVelocity = InOutVelocity + Throttle * InParams.Acceleration * DeltaTime;
	NewVelocity *= FMath::Max(0.0, 1.0 - InParams.Drag * DeltaTime);
	NewVelocity = FMath::Clamp(NewVelocity, -InParams.MaxReverseSpeed, InParams.MaxSpeed);
	if (Throttle == 0.0 && FMath::Abs(NewVelocity) < InParams.StopSpeed)
	{
		NewVelocity = 0.0;
	}
	InOutVelocity = NewVelocity;
	if (InOutVelocity != 0.0)
	{
		const double TurnRadius = InParams.MinTurnRadius + InParams.TurnRadiusPerSpeed * FMath::Abs(InOutVelocity);
		const double YawDelta = Steer * InOutVelocity / TurnRadius * DeltaTime;
		InOutRotation = InOutRotation * FQuat(FVector::UpVector, YawDelta);
		InOutLocation += InOutRotation.GetForwardVector() * (InOutVelocity * DeltaTime);
	}
}

void ACadenceTestPawn::FPredictedTick::ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
{
	if (ACadenceTestPawn* Ticked = Pawn.Get())
	{
		/** The forward frame steps by what the physics clock advances, as a predicted handler does; a replay passes its own delta. */
		const UCadenceSubsystem* Cadence = Ticked->EnrolledWith.Get();
		Ticked->ResimStep((Cadence != nullptr && Cadence->HasForwardFrameDelta()) ? Cadence->GetForwardFrameDeltaSeconds() : DeltaTime);
		/** Fixed Tick fires no OnForwardFrameComplete, so while Cadence runs the frame's state goes out from the tick that made it. */
		if (UCadenceSubsystem::GetActiveFor(Ticked->GetWorld()) != nullptr && !UCadenceSubsystem::IsVariableFrame(Ticked->GetWorld()))
		{
			Ticked->PushServerState();
		}
	}
}

void ACadenceTestPawn::ResimStep(float DeltaTime)
{
	/** During an alignment step only the step's objects move, as an entity's predicted handler does: the pawn's tick and each link's are handlers of their own. */
	const UCadenceSubsystem* Cadence = EnrolledWith.Get();
	const bool bAlignmentStep = Cadence != nullptr && Cadence->IsAlignmentStepActive();
	if (!bAlignmentStep || Cadence->GetAlignmentStepObjects().Contains(this))
	{
		Integrate(DeltaTime);
	}
	for (int32 Index = 0; Params.bChain && Index < FCadenceTestPawnParams::NumLinks; ++Index)
	{
		if (!bAlignmentStep || Cadence->GetAlignmentStepObjects().Contains(Links[Index].Get()))
		{
			StepLink(Index, DeltaTime);
		}
	}
}

void ACadenceTestPawn::StepLink(int32 Index, float DeltaTime)
{
	UCadenceTestLink* Link = Links[Index].Get();
	if (Link == nullptr)
	{
		return;
	}
	Link->Location += Params.LinkDrift[Index] * DeltaTime;
	/** Link 0's tick places link 1 as well, from where link 0 stands: a handler that writes another object's state from its own. */
	if (UCadenceTestLink* Next = (Index == 0) ? Links[1].Get() : nullptr)
	{
		Next->Location.X = Link->Location.X * Params.ChainFollow;
		Next->Location.Y = Link->Location.Y * Params.ChainFollow;
	}
}

FString ACadenceTestPawn::FPredictedTick::DiagnosticMessage()
{
	return TEXT("ACadenceTestPawn::PredictedTick");
}

void ACadenceTestPawn::BeginPlay()
{
	Super::BeginPlay();
	EnsureEnrolled();
}

void ACadenceTestPawn::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	Unenroll();
	Super::EndPlay(EndPlayReason);
}

void ACadenceTestPawn::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	EnsureEnrolled();
}

void ACadenceTestPawn::Integrate(float DeltaTime)
{
	FVector Location = GetActorLocation();
	FQuat Rotation = GetActorQuat();
	const FVector LocationBefore = Location;
	IntegrateModel(Params, HeldInput, DeltaTime, Velocity, Location, Rotation);
	if (USceneComponent* Root = Params.bMovesSelf ? GetRootComponent() : nullptr)
	{
		Root->SetWorldLocationAndRotationNoPhysics(Location, Rotation.Rotator());
	}
	/** The pawn's tick moves link 0 too, by the move the stick gave: a manager's handler moving another object. */
	if (UCadenceTestLink* Link = Params.bChain ? Links[0].Get() : nullptr)
	{
		Link->Location += (Location - LocationBefore) * Params.ChainDrag;
	}
	/** A stick the tick consumes: the next tick integrates nothing unless an input event comes first. */
	if (Params.Stick == ECadenceTestPawnStick::ZeroedInState || Params.Stick == ECadenceTestPawnStick::ZeroedOutsideState)
	{
		HeldInput = FVector2D::ZeroVector;
	}
	++NumPredictedTicks;
	if (Trace)
	{
		Trace(*this, TEXT("Tick"), DeltaTime);
	}
}

void ACadenceTestPawn::PushServerState()
{
	/** No client gets replicated movement for the pawn, so the server pawn hands each the frame's state after the step. */
	const UCadenceSubsystem* Cadence = EnrolledWith.Get();
	if (!HasAuthority() || !Params.bPushToOwner || Cadence == nullptr || Cadence->IsResimulatingFrame(GetWorld()))
	{
		return;
	}
	const int32 PushFrame = NumPushFrames++;
	/** Each link's position goes out on its own period, stamped like the pawn's state, so the states of objects that move each other reach a client in different frames. */
	for (int32 Index = 0; Params.bChain && Index < FCadenceTestPawnParams::NumLinks; ++Index)
	{
		const UCadenceTestLink* Link = Links[Index].Get();
		if (Link != nullptr && PushFrame >= Params.LinkPushPhase[Index] && ((PushFrame - Params.LinkPushPhase[Index]) % FMath::Max(Params.LinkPushEveryFrames[Index], 1)) == 0)
		{
			const int32 LinkFrame = Cadence->GetReplicatedStateFrame(this);
			ClientReceiveLinkState(Index, Link->Location, LinkFrame);
			if (Params.bPushToProxies)
			{
				MulticastReceiveLinkState(Index, Link->Location, LinkFrame);
			}
		}
	}
	if ((PushFrame % FMath::Max(Params.PushEveryFrames, 1)) != 0)
	{
		return;
	}
	TArray<uint8> Opaque;
	if (Params.bPushOpaque)
	{
		WriteOpaque(Opaque);
	}
	/** Dirty-only replication: a frame that left nothing changed is not sent, so a pawn that stopped goes silent. */
	if (Params.bPushOnlyWhileMoving)
	{
		if (bHasPushed && LastPushedLocation.Equals(GetActorLocation(), 0.001) && LastPushedRotation.Equals(GetActorQuat(), 1e-6f) && LastPushedOpaque == Opaque)
		{
			return;
		}
		bHasPushed = true;
		LastPushedLocation = GetActorLocation();
		LastPushedRotation = GetActorQuat();
		LastPushedOpaque = Opaque;
	}
	const int32 StateFrame = Cadence->GetReplicatedStateFrame(this);
	ClientReceiveState(GetActorLocation(), GetActorQuat(), StateFrame, Opaque);
	if (Params.bPushToProxies)
	{
		MulticastReceiveProxyState(GetActorLocation(), GetActorQuat(), StateFrame, Opaque);
	}
}

void ACadenceTestPawn::ClientReceiveState_Implementation(FVector Location, FQuat Rotation, int32 ServerFrame, const TArray<uint8>& Opaque)
{
	ConsumeServerState(Location, Rotation, ServerFrame, Opaque);
}

void ACadenceTestPawn::MulticastReceiveProxyState_Implementation(FVector Location, FQuat Rotation, int32 ServerFrame, const TArray<uint8>& Opaque)
{
	/** The owner took the same state from its own push; the server wrote it. */
	if (GetLocalRole() != ROLE_SimulatedProxy)
	{
		return;
	}
	ConsumeServerState(Location, Rotation, ServerFrame, Opaque);
}

void ACadenceTestPawn::ConsumeServerState(const FVector& Location, const FQuat& Rotation, int32 ServerFrame, const TArray<uint8>& Opaque)
{
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(GetWorld());
	if (StateCache == nullptr)
	{
		return;
	}
	const FVector Scale = GetActorScale3D();
	if (!StateCache->TryConsumeAuthoritativeState(this, ServerFrame, Location, Rotation, &Scale, nullptr, nullptr, nullptr))
	{
		/** A state the cache declines is the caller's to apply, as the stock path applies one; the stick and velocity stay the pawn's own. */
		if (USceneComponent* Root = GetRootComponent())
		{
			Root->SetWorldLocationAndRotationNoPhysics(Location, Rotation.Rotator());
		}
		return;
	}
	/** The same slot as the summary, so a rewind restores position, rotation, stick and velocity from one instant. */
	/** Claimed covers an older state dropped as well, so the bytes follow only the summary that landed in the slot. */
	uint64 LocalFrame = 0;
	FCadenceAuthoritativeSlot Slot;
	if (!Opaque.IsEmpty() && StateCache->MapServerFrameToLocal(ServerFrame, LocalFrame) && StateCache->ReadAuthoritativeSlot(this, LocalFrame, Slot)
		&& Slot.bSummaryAuthoritative && Slot.AuthoritativeStamp == ServerFrame)
	{
		StateCache->TryConsumeAuthoritativeOpaqueState(this, LocalFrame, Opaque);
	}
}

void ACadenceTestPawn::ClientReceiveLinkState_Implementation(int32 LinkIndex, FVector Location, int32 ServerFrame)
{
	ConsumeLinkState(LinkIndex, Location, ServerFrame);
}

void ACadenceTestPawn::MulticastReceiveLinkState_Implementation(int32 LinkIndex, FVector Location, int32 ServerFrame)
{
	/** The owner took the same state from its own push; the server wrote it. */
	if (GetLocalRole() == ROLE_SimulatedProxy)
	{
		ConsumeLinkState(LinkIndex, Location, ServerFrame);
	}
}

void ACadenceTestPawn::ConsumeLinkState(int32 LinkIndex, const FVector& Location, int32 ServerFrame)
{
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(GetWorld());
	if (UCadenceTestLink* Link = (StateCache != nullptr) ? GetLink(LinkIndex) : nullptr)
	{
		/** A state the cache declines is the caller's to apply, as the stock path applies one. */
		if (!StateCache->TryConsumeAuthoritativeState(Link, ServerFrame, Location, FQuat::Identity, &FVector::OneVector, nullptr, nullptr, nullptr))
		{
			Link->Location = Location;
		}
	}
}

void ACadenceTestPawn::HandleMove(const FInputActionInstance& Instance)
{
	if (HasAuthority() && Params.bServerIgnoresInput)
	{
		return;
	}
	const FVector Value = Instance.GetValue().Get<FVector>();
	HeldInput = FVector2D(Value.X, Value.Y);
	++NumInputEvents;
	if (Trace)
	{
		Trace(*this, TEXT("Move"), 0.0f);
	}
}

void ACadenceTestPawn::HandleMoveStopped(const FInputActionInstance& Instance)
{
	if (HasAuthority() && Params.bServerIgnoresInput)
	{
		return;
	}
	HeldInput = FVector2D::ZeroVector;
	++NumInputEvents;
	if (Trace)
	{
		Trace(*this, TEXT("Stop"), 0.0f);
	}
}

void ACadenceTestPawn::HandleButton(const FInputActionInstance& Instance)
{
	++NumButtonEvents;
	if (Trace)
	{
		Trace(*this, TEXT("Button"), 0.0f);
	}
}

void ACadenceTestPawn::HandleButtonStarted(const FInputActionInstance& Instance)
{
	++NumButtonStarts;
	if (Params.ButtonStartStep != 0.0)
	{
		SetActorLocation(GetActorLocation() + FVector(Params.ButtonStartStep, 0.0, 0.0));
	}
}

void ACadenceTestPawn::HandleButtonCompleted(const FInputActionInstance& Instance)
{
	++NumButtonEnds;
}

void ACadenceTestPawn::EnsureEnrolled()
{
	UWorld* World = GetWorld();
	UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World);
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	APlayerState* OwningPlayerState = GetPlayerState();
	if (Cadence == nullptr || StateCache == nullptr || OwningPlayerState == nullptr)
	{
		return;
	}

	if (!EnrolledWith.IsValid())
	{
		/** A forward frame ticks in PrePhysics after the player's input; replayed frames and alignment steps come from Cadence's predicted step. */
		if (!PredictedTick.IsTickFunctionRegistered())
		{
			PredictedTick.RegisterTickFunction(GetLevel());
		}
		PredictedTick.SetTickFunctionEnable(true);
		Cadence->OrderAfterLocalInput(PredictedTick);
		PredictedStepHandle = Cadence->OnPredictedStep().AddUObject(this, &ACadenceTestPawn::ResimStep);
		StepCompleteHandle = Cadence->OnForwardFrameComplete().AddUObject(this, &ACadenceTestPawn::PushServerState);
		EnrolledWith = Cadence;
	}

	if (SourceId == INDEX_NONE && !StateCache->IsTracked(this))
	{
		SourceId = StateCache->RegisterSource(MakeShared<UE::Cadence::Tests::Private::FTestPawnStateSource>(this), this);
	}
	for (int32 Index = 0; Params.bChain && Index < FCadenceTestPawnParams::NumLinks; ++Index)
	{
		UCadenceTestLink* Link = Links[Index].Get();
		if (Link != nullptr && LinkSourceIds[Index] == INDEX_NONE && !StateCache->IsTracked(Link))
		{
			LinkSourceIds[Index] = StateCache->RegisterSource(MakeShared<UE::Cadence::Tests::Private::FTestLinkStateSource>(this, Link), Link);
		}
	}

	if (Receiver == nullptr)
	{
		Receiver = NewObject<UEnhancedInputComponent>(OwningPlayerState, NAME_None, RF_Transient);
		Receiver->RegisterComponent();
		const UInputAction* MoveAction = GetMoveAction();
		Receiver->BindAction(MoveAction, ETriggerEvent::Triggered, this, &ACadenceTestPawn::HandleMove);
		Receiver->BindAction(MoveAction, ETriggerEvent::Completed, this, &ACadenceTestPawn::HandleMoveStopped);
		Receiver->BindAction(GetButtonAction(), ETriggerEvent::Triggered, this, &ACadenceTestPawn::HandleButton);
		Receiver->BindAction(GetButtonAction(), ETriggerEvent::Started, this, &ACadenceTestPawn::HandleButtonStarted);
		Receiver->BindAction(GetButtonAction(), ETriggerEvent::Completed, this, &ACadenceTestPawn::HandleButtonCompleted);
	}

	/** Where the player is local its input stack drives the receiver; elsewhere Cadence fires the player's input into it. */
	APlayerController* PC = Cast<APlayerController>(GetController());
	if (!PushedOn.IsValid() && PC != nullptr && PC->IsLocalController())
	{
		PC->PushInputComponent(Receiver);
		PushedOn = PC;
	}
}

void ACadenceTestPawn::Unenroll()
{
	if (UCadenceSubsystem* Cadence = EnrolledWith.Get())
	{
		Cadence->RemoveInputOrdering(PredictedTick);
		Cadence->OnPredictedStep().Remove(PredictedStepHandle);
		Cadence->OnForwardFrameComplete().Remove(StepCompleteHandle);
	}
	EnrolledWith.Reset();
	if (PredictedTick.IsTickFunctionRegistered())
	{
		PredictedTick.UnRegisterTickFunction();
	}

	UCadenceStateCacheSubsystem* StateCache = GetWorld() ? GetWorld()->GetSubsystem<UCadenceStateCacheSubsystem>() : nullptr;
	for (int32* RegisteredId : { &SourceId, &LinkSourceIds[0], &LinkSourceIds[1] })
	{
		if (*RegisteredId != INDEX_NONE && StateCache != nullptr)
		{
			StateCache->UnregisterSource(*RegisteredId);
		}
		*RegisteredId = INDEX_NONE;
	}

	if (APlayerController* PC = PushedOn.Get(); PC != nullptr && Receiver != nullptr)
	{
		PC->PopInputComponent(Receiver);
	}
	PushedOn.Reset();
	if (IsValid(Receiver))
	{
		Receiver->DestroyComponent();
	}
	Receiver = nullptr;
}

ACadenceTestGameMode::ACadenceTestGameMode()
{
	DefaultPawnClass = ACadenceTestPawn::StaticClass();
	bStartPlayersAsSpectators = false;
}
