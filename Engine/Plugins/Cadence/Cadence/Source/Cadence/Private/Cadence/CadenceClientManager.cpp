// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceClientManager.h"

#include "CadenceLog.h"
#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/World.h"
#include "Engine/NetConnection.h"
#include "Engine/ChildConnection.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "Net/UnrealNetwork.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PBDRigidsSolver.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadenceClientManager)

namespace
{
	int32 GCadenceTickOffsetUpdateIntervalTime = 100;
	/** Cadence tick-offset tuning (independent mirror of classic np2.*): only one system active per cadence.Enable. */
	FAutoConsoleVariableRef CVarCadenceTickOffsetUpdateIntervalTime(
		TEXT("cadence.TickOffset.UpdateIntervalTime"), GCadenceTickOffsetUpdateIntervalTime,
		TEXT("Milliseconds between client->server tick-offset syncs. 0 disables syncing."), ECVF_Default);

	int32 GCadenceProgressPublishIntervalTime = 100;
	FAutoConsoleVariableRef CVarCadenceProgressPublishIntervalTime(
		TEXT("cadence.Progress.PublishIntervalTime"), GCadenceProgressPublishIntervalTime,
		TEXT("Milliseconds between the server's progress publications to each client (ACadenceClientManager::ServerProgressFrame), which date silence for the state cache. 0 disables them. A publication is skipped when a module carried the progress to that client's connection within the interval (ACadenceClientManager::OnQueryProgressCarried)."), ECVF_Default);

	int32 GCadenceTickOffsetBufferTime = 90;
	FAutoConsoleVariableRef CVarCadenceTickOffsetBufferTime(
		TEXT("cadence.TickOffset.BufferTime"), GCadenceTickOffsetBufferTime,
		TEXT("Milliseconds of server-side buffer added to the local->server offset; with cadence.TickOffset.DynamicBuffer the ceiling of each connection's buffer, or under the variable frame the controller's own buffer if that is larger."), ECVF_Default);

	int32 GCadenceTickOffsetDynamicBuffer = 1;
	FAutoConsoleVariableRef CVarCadenceTickOffsetDynamicBuffer(
		TEXT("cadence.TickOffset.DynamicBuffer"), GCadenceTickOffsetDynamicBuffer,
		TEXT("Server: 1 (default) sizes each connection's tick offset buffer from how early its input arrives, in milliseconds between cadence.TickOffset.BufferMinTime and cadence.TickOffset.BufferTime that the handshake rounds up to whole physics steps: a late arrival adds cadence.TickOffset.BufferGrowSteps of a step, and a step every arrival had to spare for cadence.TickOffset.BufferShrinkSeconds is given back. Under the variable frame it starts from the controller's own buffer. A networked physics driver that sizes a controller's buffer wins while it does. 0 keeps the static buffer."), ECVF_Default);

	float GCadenceTickOffsetBufferMinTime = 0.0f;
	FAutoConsoleVariableRef CVarCadenceTickOffsetBufferMinTime(
		TEXT("cadence.TickOffset.BufferMinTime"), GCadenceTickOffsetBufferMinTime,
		TEXT("Server, cadence.TickOffset.DynamicBuffer: milliseconds a connection's buffer never comes down below."), ECVF_Default);

	float GCadenceTickOffsetBufferGrowSteps = 0.2f;
	FAutoConsoleVariableRef CVarCadenceTickOffsetBufferGrowSteps(
		TEXT("cadence.TickOffset.BufferGrowSteps"), GCadenceTickOffsetBufferGrowSteps,
		TEXT("Server, cadence.TickOffset.DynamicBuffer: physics steps a server frame with a late input arrival adds to the buffer: always while the buffer is under the static one, above that when the ceiling could have saved the arrival. Below 1 it takes several late arrivals to grow a whole step, and one now and then is forgiven by the arrivals in time around it; at 1 the buffer saws."), ECVF_Default);

	float GCadenceTickOffsetBufferShrinkSeconds = 30.0f;
	FAutoConsoleVariableRef CVarCadenceTickOffsetBufferShrinkSeconds(
		TEXT("cadence.TickOffset.BufferShrinkSeconds"), GCadenceTickOffsetBufferShrinkSeconds,
		TEXT("Server, cadence.TickOffset.DynamicBuffer: seconds in which every input arrival had a physics step of slack or more before the buffer gives a step back; what a late arrival added is forgiven at a step per this long. Keep it well above the few seconds the dilation takes to settle the client: at 10 the buffer saws."), ECVF_Default);

	float GCadenceTickOffsetBufferDriverGraceSeconds = 1.0f;
	FAutoConsoleVariableRef CVarCadenceTickOffsetBufferDriverGraceSeconds(
		TEXT("cadence.TickOffset.BufferDriverGraceSeconds"), GCadenceTickOffsetBufferDriverGraceSeconds,
		TEXT("Server, cadence.TickOffset.DynamicBuffer: seconds after a networked physics driver last set a controller's buffer (APlayerController::SetTickOffsetBufferTime) in which Cadence follows that buffer and writes none of its own."), ECVF_Default);

	int32 GCadenceTickOffsetCorrectionSizeTimeLimit = 2000;
	FAutoConsoleVariableRef CVarCadenceTickOffsetCorrectionSizeTimeLimit(
		TEXT("cadence.TickOffset.CorrectionSizeTimeLimit"), GCadenceTickOffsetCorrectionSizeTimeLimit,
		TEXT("Milliseconds. If the offset desyncs by more than this, snap-correct it."), ECVF_Default);

	int32 GCadenceTickOffsetCorrectionTimeLimit = 5000;
	FAutoConsoleVariableRef CVarCadenceTickOffsetCorrectionTimeLimit(
		TEXT("cadence.TickOffset.CorrectionTimeLimit"), GCadenceTickOffsetCorrectionTimeLimit,
		TEXT("Milliseconds. If the offset cannot get back in sync for this long, snap-correct it."), ECVF_Default);

	float GCadenceTimeDilationAmount = 0.025f;
	FAutoConsoleVariableRef CVarCadenceTimeDilationAmount(
		TEXT("cadence.TimeDilation.Amount"), GCadenceTimeDilationAmount,
		TEXT("Per-step dilation magnitude (0.01 = 1%). 0 disables dilation."), ECVF_Default);

	float GCadenceTimeDilationEscalationDecay = 0.05f;
	FAutoConsoleVariableRef CVarCadenceTimeDilationEscalationDecay(
		TEXT("cadence.TimeDilation.EscalationDecay"), GCadenceTimeDilationEscalationDecay,
		TEXT("Per escalated dilation amount, decay by this multiplier. 0 disables."), ECVF_Default);

	float GCadenceTimeDilationEscalationDecayMax = 0.5f;
	FAutoConsoleVariableRef CVarCadenceTimeDilationEscalationDecayMax(
		TEXT("cadence.TimeDilation.EscalationDecayMax"), GCadenceTimeDilationEscalationDecayMax,
		TEXT("Max decay multiplier for escalated dilation."), ECVF_Default);

	float GCadenceTimeDilationMax = 1.25f;
	FAutoConsoleVariableRef CVarCadenceTimeDilationMax(
		TEXT("cadence.TimeDilation.Max"), GCadenceTimeDilationMax, TEXT("Max time dilation multiplier."), ECVF_Default);

	float GCadenceTimeDilationMin = 0.75f;
	FAutoConsoleVariableRef CVarCadenceTimeDilationMin(
		TEXT("cadence.TimeDilation.Min"), GCadenceTimeDilationMin, TEXT("Min time dilation multiplier."), ECVF_Default);

	int32 GCadenceDebugLogTickOffset = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogTickOffset(
		TEXT("cadence.Debug.LogTickOffset"), GCadenceDebugLogTickOffset,
		TEXT("When non-zero, logs ACadenceClientManager tick-offset handshake state (offset assigned / dilation)."),
		ECVF_Default);
}

ACadenceClientManager::ACadenceClientManager()
{
	/** Runtime-spawned, replicated to owning connection only. */
	bReplicates = true;
	bNetLoadOnClient = false;     /** Never a map-placed actor. */
	bAlwaysRelevant = false;

	/** Scopes replication via the owner filter; Iris uses bOnlyRelevantToOwner, classic net driver uses IsNetRelevantFor below. */
	bOnlyRelevantToOwner = true;
	SetReplicatingMovement(false);

	/** Ticks in TG_PrePhysics to drive the client-side handshake before physics. */
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;
}

void ACadenceClientManager::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(ACadenceClientManager, InputSubscriptions);
	DOREPLIFETIME(ACadenceClientManager, ServerProgressFrame);
}

void ACadenceClientManager::ServerAddInputSubscription(const UInputAction* Action, ETriggerEvent TriggerEventMask)
{
	if (HasAuthority())
	{
		InputSubscriptions.AddSubscription(Action, TriggerEventMask, GetWorld() ? GetWorld()->GetRealTimeSeconds() : 0.0);
	}
}

void ACadenceClientManager::FillSubscriptionIds(FCadenceNetInputBatch& Batch, double NotAddedAfterSeconds) const
{
	for (FCadenceNetInputActionWindow& Window : Batch.Windows)
	{
		Window.SubscriptionId = InputSubscriptions.FindReplicationId(Window.Action, NotAddedAfterSeconds);
	}
}

const UInputAction* ACadenceClientManager::ResolveWindowAction(const FCadenceNetInputActionWindow& Window) const
{
	return Window.SubscriptionId != INDEX_NONE ? InputSubscriptions.FindActionByReplicationId(Window.SubscriptionId) : Window.Action.Get();
}

void ACadenceClientManager::SetOwningConnection(UNetConnection* InConnection)
{
	OwningConnection = InConnection;
}

UNetConnection* ACadenceClientManager::GetOwningConnection() const
{
	return OwningConnection.Get();
}

bool ACadenceClientManager::IsNetRelevantFor(const AActor* RealViewer, const AActor* ViewTarget, const FVector& SrcLocation) const
{
	/** Classic net driver path only; Iris uses bOnlyRelevantToOwner. Resolve split-screen children to parent so one instance per connection. */
	if (const APlayerController* ViewerPC = Cast<APlayerController>(RealViewer))
	{
		UNetConnection* ViewerConnection = ViewerPC->GetNetConnection();
		if (UChildConnection* Child = Cast<UChildConnection>(ViewerConnection))
		{
			ViewerConnection = Child->GetParentConnection();
		}
		return ViewerConnection != nullptr && ViewerConnection == OwningConnection.Get();
	}
	return false;
}

void ACadenceClientManager::BeginPlay()
{
	Super::BeginPlay();

	if (UWorld* World = GetWorld())
	{
		if (UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>())
		{
			Cadence->NotifyClientManagerBeginPlay(this);

			/** A remote client engages only on the server's config, so it goes out as soon as the manager exists. */
			if (HasAuthority() && OwningConnection.IsValid())
			{
				Cadence->SendServerConfig(this);
			}
		}
	}
}

void ACadenceClientManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (UWorld* World = GetWorld())
	{
		if (UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>())
		{
			Cadence->NotifyClientManagerEndPlay(this);
		}
	}

	/** Release every claim so surviving controllers (seamless travel, manager respawn) resume their stock handshake and input replication. */
	TArray<APlayerController*> ConnectionControllers;
	GetConnectionPlayerControllers(ConnectionControllers);
	for (APlayerController* PC : ConnectionControllers)
	{
		PC->SetNetworkPhysicsTickOffsetExternallyDriven(false);
		PC->SetInputReplicatedExternally(false);
	}
	ServerRestoreControllerTickOffsetBuffer();

	Super::EndPlay(EndPlayReason);
}

void ACadenceClientManager::GetConnectionPlayerControllers(TArray<APlayerController*>& OutControllers) const
{
	OutControllers.Reset();

	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}

	if (World->GetNetMode() == NM_Client)
	{
		/** A client has one connection, so its local controllers are exactly the controllers of this manager's connection. */
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* PC = It->Get();
			if (PC != nullptr && PC->IsLocalController())
			{
				OutControllers.Add(PC);
			}
		}
		return;
	}

	if (APlayerController* OwnerPC = Cast<APlayerController>(GetOwner()))
	{
		OutControllers.Add(OwnerPC);
	}

	if (const UNetConnection* ParentConnection = OwningConnection.Get())
	{
		for (const TObjectPtr<UChildConnection>& Child : ParentConnection->Children)
		{
			if (APlayerController* ChildPC = Cast<APlayerController>(Child ? Child->OwningActor.Get() : nullptr))
			{
				OutControllers.AddUnique(ChildPC);
			}
		}
	}
}

FCadenceProgressCarried& ACadenceClientManager::OnQueryProgressCarried()
{
	static FCadenceProgressCarried ProgressCarried;
	return ProgressCarried;
}

void ACadenceClientManager::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	/** The server publishes its progress here; the rest is the client-side handshake driver, whose server side is RPC-driven. */
	if (HasAuthority())
	{
		ServerPublishProgress(DeltaSeconds);
		ServerUpdateTickOffsetBuffer(DeltaSeconds);
		return;
	}

	const bool bCadenceRunning = UCadenceSubsystem::IsRunning(GetWorld());
	const bool bPredictionEnabled = UPhysicsSettings::Get()->PhysicsPrediction.bEnablePhysicsPrediction;

	/** The variable frame keys everything on the stock network physics tick offset, so stock netphys keeps the handshake and the dilation. */
	const bool bCadenceDrivesOffset = bCadenceRunning && bPredictionEnabled && !UCadenceSubsystem::IsVariableFrame(GetWorld());

	/** Claimed per tick for every controller of the connection (split-screen children too), released as soon as Cadence stops so the stock handshake resumes. */
	TArray<APlayerController*> ConnectionControllers;
	GetConnectionPlayerControllers(ConnectionControllers);
	for (APlayerController* PC : ConnectionControllers)
	{
		PC->SetNetworkPhysicsTickOffsetExternallyDriven(bCadenceDrivesOffset);
	}

	if (!bCadenceDrivesOffset)
	{
		return;
	}

	if (UWorld* World = GetWorld())
	{
		if (FPhysScene* PhysScene = World->GetPhysicsScene())
		{
			if (Chaos::FPhysicsSolver* Solver = PhysScene->GetSolver())
			{
				if (Solver->IsUsingFixedDt())
				{
					TickOffsetSyncCountdown += DeltaSeconds;
					CadenceUpdateServerTickOffset();
				}
			}
		}
	}
}

int32 ACadenceClientManager::GetCadenceLocalFrame() const
{
	if (UWorld* World = GetWorld())
	{
		if (FPhysScene* PhysScene = World->GetPhysicsScene())
		{
			if (Chaos::FPhysicsSolverBase* Solver = static_cast<Chaos::FPhysicsSolverBase*>(PhysScene->GetSolver()))
			{
				return Solver->GetMarshallingManager().GetInternalStep_External();
			}
		}
	}
	return INDEX_NONE;
}

bool ACadenceClientManager::GetServerFrameOffset(int32& OutOffset) const
{
	if (bServerFrameOffsetAssigned)
	{
		OutOffset = ServerFrameOffset;
		return true;
	}
	return false;
}

void ACadenceClientManager::CadenceUpdateServerTickOffset()
{
	const int32 UpdateIntervalMs = GCadenceTickOffsetUpdateIntervalTime;
	if (UpdateIntervalMs <= 0 || TickOffsetSyncCountdown < (UpdateIntervalMs * 0.001f))
	{
		return;
	}
	TickOffsetSyncCountdown = 0.0f;

	const int32 LocalFrame = GetCadenceLocalFrame();
	const int32 ServerFrame = bNetworkPhysicsTickOffsetAssigned ? (LocalFrame + NetworkPhysicsTickOffset) : INDEX_NONE;

	ServerCadenceSendLatestTimestamp(ServerFrame, LocalFrame);
}

bool ACadenceClientManager::ServerCadenceSendLatestTimestamp_Validate(int32 ClientServerFrame, int32 ClientLocalFrame)
{
	/** Frame indices must be non-negative or INDEX_NONE; arithmetic widened to int64 to guard against attacker-chosen overflow. */
	const auto IsPlausibleFrame = [](int32 Frame) { return Frame >= INDEX_NONE; };
	return IsPlausibleFrame(ClientServerFrame) && IsPlausibleFrame(ClientLocalFrame);
}

void ACadenceClientManager::ServerCadenceSendLatestTimestamp_Implementation(int32 ClientServerFrame, int32 ClientLocalFrame)
{
	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}

	/** Solver's fixed timestep (may differ from project setting). */
	float AsyncFixedTimeStepSize = UPhysicsSettings::Get()->AsyncFixedTimeStepSize;
	if (FPhysScene* PhysScene = World->GetPhysicsScene())
	{
		if (Chaos::FPhysicsSolver* Solver = PhysScene->GetSolver())
		{
			AsyncFixedTimeStepSize = Solver->GetFixedDeltaTime();
		}
	}
	if (FMath::IsNearlyZero(AsyncFixedTimeStepSize))
	{
		return;
	}

	/** Server's current frame plus configured buffer. */
	const int32 ServerLocalFrame = GetCadenceLocalFrame();
	const int32 BufferTickSize = FMath::CeilToInt((GetServerTickOffsetBufferTimeMs() * 0.001f) / AsyncFixedTimeStepSize);
	const int32 ActualServerFrame = ServerLocalFrame + BufferTickSize;

	/** Per-connection offset for input replication: client frame F maps to server frame F + Offset. Widened to int64 to guard against attacker-chosen overflow. */
	if (ClientLocalFrame != INDEX_NONE)
	{
		const int64 WideOffset = (int64)ActualServerFrame - (int64)ClientLocalFrame;
		if (WideOffset >= (int64)MIN_int32 && WideOffset <= (int64)MAX_int32)
		{
			ServerFrameOffset = (int32)WideOffset;
			bServerFrameOffsetAssigned = true;
		}
	}

	const int32 PredictedServerFrame = ClientServerFrame;

	/** The client has no offset yet but a snap is already on its way (Reliable): wait for it rather than answer every Unreliable claim with another. */
	if (PredictedServerFrame == INDEX_NONE && bNetworkPhysicsTickOffsetAssigned)
	{
		return;
	}

	const float CurrentTime = World->GetTimeSeconds();

	/** Widened to int64 before Abs to guard against overflow; saturated afterward for threshold comparison. */
	const int64 WideTimestampDiff = FMath::Abs((int64)PredictedServerFrame - (int64)ActualServerFrame);
	const int32 TimestampDiff = (int32)FMath::Min<int64>(WideTimestampDiff, (int64)MAX_int32);
	const float TimestampTimeDiff = TimestampDiff * AsyncFixedTimeStepSize;
	NetworkPhysicsTickOffsetDesyncAccumulatedTime = (TimestampDiff == 0) ? CurrentTime : NetworkPhysicsTickOffsetDesyncAccumulatedTime;

	/** What we send to the client: predicted frame unless we snap-correct. */
	int32 SentServerFrame = PredictedServerFrame;
	const bool bWantsSnap = !bNetworkPhysicsTickOffsetAssigned
		|| TimestampTimeDiff > (GCadenceTickOffsetCorrectionSizeTimeLimit * 0.001f)
		|| CurrentTime - NetworkPhysicsTickOffsetDesyncAccumulatedTime > (GCadenceTickOffsetCorrectionTimeLimit * 0.001f);

	/** Every reliable snap is rate-limited, the first included, so an Unreliable RPC can never buy a Reliable one at a rate the client picks. */
	bool bMaySnap = bWantsSnap;
	if (bWantsSnap && bTimestampSnapSent)
	{
		const float MinSnapInterval = FMath::Max(GCadenceTickOffsetUpdateIntervalTime * 0.001f, 0.1f);
		if (CurrentTime - LastTimestampSnapTime < MinSnapInterval)
		{
			bMaySnap = false;
		}
	}

	if (bMaySnap)
	{
		SentServerFrame = ActualServerFrame;
		NetworkPhysicsTickOffsetDesyncAccumulatedTime = CurrentTime;
		LastTimestampSnapTime = CurrentTime;
		bTimestampSnapSent = true;

		/** Assigned when the snap is SENT, never from the client's claim. */
		bNetworkPhysicsTickOffsetAssigned = true;
		ClientCadenceSetupTimestamp(ActualServerFrame, ClientLocalFrame);
	}

	/** Dilate the client to keep the buffer in check; only a client that reported an offset has a buffer to measure. */
	if (bNetworkPhysicsTickOffsetAssigned && PredictedServerFrame != INDEX_NONE)
	{
		const int32 CurrentFrameBufferOffset = SentServerFrame - ActualServerFrame;

		const float TimeDilationDecay = FMath::Clamp(
			1.0f - (GCadenceTimeDilationEscalationDecay * FMath::Abs(CurrentFrameBufferOffset)),
			GCadenceTimeDilationEscalationDecayMax, 1.0f);
		float CalculatedTimeDilation = 1.0f + ((GCadenceTimeDilationAmount * -CurrentFrameBufferOffset) * TimeDilationDecay);
		CalculatedTimeDilation = FMath::Clamp(CalculatedTimeDilation,
			GCadenceTimeDilationMin, GCadenceTimeDilationMax);

		ClientCadenceAckTimeDilation(CalculatedTimeDilation, ServerLocalFrame);

		if (GCadenceDebugLogTickOffset != 0)
		{
			/** Server-side dilation loop: input is buffer error (Offset==0 means on target), output is Dilation multiplier; ServerFrame is the join key with client's ack. */
			UE_CADENCE_LOG(Log, "ClientManager %ls [server %ls, owner %ls] BufferTarget=%d ServerFrame=%d Predicted=%d Actual=%d Offset=%d -> Dilation=%.4f",
				*GetName(), *CadenceWorldTag(GetWorld()), *GetNameSafe(GetOwner()),
				BufferTickSize, ServerLocalFrame, PredictedServerFrame, ActualServerFrame, CurrentFrameBufferOffset,
				CalculatedTimeDilation);
		}
	}
}

void ACadenceClientManager::ClientCadenceSetupTimestamp_Implementation(int32 ServerFrame, int32 LocalFrame)
{
	bNetworkPhysicsTickOffsetAssigned = true;
	NetworkPhysicsTickOffset = ServerFrame - LocalFrame;

	double AssignedTime = 0.0;
	if (UWorld* World = GetWorld())
	{
		AssignedTime = World->GetTimeSeconds();
		NetworkPhysicsTickOffsetLastAssignedTime = AssignedTime;

		/** Publish offset to subsystem (Cadence-aware code) and controller (classic PC consumers). */
		if (UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>())
		{
			Cadence->SetClientTickOffset(NetworkPhysicsTickOffset, true, AssignedTime);
		}
	}

	/** Publish only; claim is maintained per-tick in Tick(), and never under the variable frame, whose offset is stock netphys's. */
	if (APlayerController* OwnerPC = Cast<APlayerController>(GetOwner()); OwnerPC != nullptr && !UCadenceSubsystem::IsVariableFrame(GetWorld()))
	{
		OwnerPC->SetNetworkPhysicsTickOffset(NetworkPhysicsTickOffset, true, AssignedTime);
	}

	if (GCadenceDebugLogTickOffset != 0)
	{
		UE_CADENCE_LOG(Log, "ClientManager %ls offset assigned: LocalFrame=%d ServerFrame=%d Offset=%d",
			*GetName(), LocalFrame, ServerFrame, NetworkPhysicsTickOffset);
	}
}

void ACadenceClientManager::ClientCadenceAckTimeDilation_Implementation(float TimeDilation, int32 ServerFrame)
{
	/** Dilation modulates the accumulator's substep count, not the per-step dt; RunFixedTicks keeps MNetworkDeltaTimeScale at 1. */
	if (UWorld* World = GetWorld())
	{
		if (UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>())
		{
			Cadence->SetCurrentDilation(TimeDilation);
			/** Sent from ServerFrame, so the server had run every frame before it. */
			if (ServerFrame > 0)
			{
				Cadence->NoteServerFrameHeard(static_cast<uint64>(ServerFrame - 1));
			}
		}
	}

	if (GCadenceDebugLogTickOffset != 0)
	{
		/** World-tagged to disambiguate identical manager names across clients; ServerFrame matches the server log's join key. */
		UE_CADENCE_LOG(Log, "ClientManager %ls [%ls] dilation ack: %.4f (ServerFrame %d)",
			*GetName(), *CadenceWorldTag(GetWorld()), TimeDilation, ServerFrame);
	}
}

void ACadenceClientManager::ClientCadenceConfig_Implementation(int32 InProtocolVersion, double FixedDeltaTime, double HistoryDepthSeconds, int32 EffectiveServerFrame, int32 StampFractionBits, bool bSubStepInput)
{
	/** A listen server's own manager runs Client RPCs locally; the server's config is its own. */
	UWorld* World = GetWorld();
	if (World == nullptr || World->GetNetMode() != NM_Client)
	{
		return;
	}

	if (UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>())
	{
		Cadence->ReceiveServerConfig(InProtocolVersion, FixedDeltaTime, HistoryDepthSeconds, EffectiveServerFrame, StampFractionBits, bSubStepInput);
	}
}

APlayerController* ACadenceClientManager::ResolveOwnedPlayerController(int32 SourcePlayerId) const
{
	APlayerController* OwnerPC = Cast<APlayerController>(GetOwner());
	if (OwnerPC == nullptr)
	{
		return nullptr;
	}

	/** Unassigned id = no registered PlayerState yet; fall back to owning controller (correct for single local player, safe for split-screen). */
	if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId))
	{
		return OwnerPC;
	}

	if (const APlayerState* OwnerPS = OwnerPC->PlayerState)
	{
		if (OwnerPS->GetPlayerId() == SourcePlayerId)
		{
			return OwnerPC;
		}
	}

	/** Split-screen: resolve via connection children to avoid forgery of players on other connections. */
	UNetConnection* ParentConnection = OwningConnection.Get();
	if (ParentConnection == nullptr)
	{
		return nullptr;
	}

	/** OwningActor is the connection's controlling actor; no dedicated PlayerController member, so Cast is necessary. */
	for (const TObjectPtr<UChildConnection>& Child : ParentConnection->Children)
	{
		APlayerController* ChildPC = Cast<APlayerController>(Child ? Child->OwningActor.Get() : nullptr);
		const APlayerState* ChildPS = ChildPC ? ChildPC->PlayerState.Get() : nullptr;
		if (ChildPS && ChildPS->GetPlayerId() == SourcePlayerId)
		{
			return ChildPC;
		}
	}

	return nullptr;
}

bool ACadenceClientManager::ServerReceiveCadenceInput_Validate(int32 /*SourcePlayerId*/, const FCadenceNetInputBatch& Batch)
{
	/** Reject only what the wire format could not have carried; unresolved actions and an invalid SourcePlayerId are handled gracefully in _Implementation. */
	return Batch.IsWithinWireLimits();
}

void ACadenceClientManager::ServerReceiveCadenceInput_Implementation(int32 SourcePlayerId, const FCadenceNetInputBatch& Batch)
{
	if (Batch.Windows.IsEmpty())
	{
		return;
	}

	UCadenceInputSubsystem* InputSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	if (InputSubsystem != nullptr)
	{
		++InputSubsystem->NetStats.BatchesReceived;
		InputSubsystem->NetStats.EntriesReceived += Batch.NumEntries();
	}

	/** Resolve claimed source against actual players on this connection: manager serves whole connection, not one PC, so must validate split-screen routing. */
	APlayerController* PC = ResolveOwnedPlayerController(SourcePlayerId);
	if (PC == nullptr)
	{
		if (UCadenceInputSubsystem::LogsInput())
		{
			UE_CADENCE_LOG(Warning, "[server] reject input batch: claimed source pid=%d is not a player on this connection", SourcePlayerId);
		}
		return;
	}

	/** A bad window is skipped on its own: the rest of the batch is still valid input. */
	for (const FCadenceNetInputActionWindow& Window : Batch.Windows)
	{
		/** Runtime-created actions have no network identity and arrive null, as does an ID this connection never subscribed. */
		const UInputAction* InputAction = ResolveWindowAction(Window);
		if (InputAction == nullptr)
		{
			if (InputSubsystem != nullptr)
			{
				++InputSubsystem->NetStats.WindowsRejectedUnknownId;
			}
			continue;
		}
		ServerReceiveInputWindow(PC, SourcePlayerId, InputAction, Window.Entries);
	}

	/** The batch is read whole first, so one forward carries every action it changed. */
	UCadenceInputSubsystem::ForwardAcceptedInput(PC, SourcePlayerId);
}

void ACadenceClientManager::ServerReceiveInputWindow(APlayerController* PC, int32 SourcePlayerId, const UInputAction* Action, const TArray<FCadenceNetInputEntry>& Entries)
{
	UCadenceInputSubsystem* InputSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UCadenceInputSubsystem>() : nullptr;

	/** Server's client->server delta; not used for placement (client tags each entry) but shown as diagnostic cross-check. */
	int32 Offset = 0;
	GetServerFrameOffset(Offset);

	/** The server's current frame in the wire's domain, the physics step under the variable frame: the reference for the frame-stamp bound check and the logged lead. */
	const UCadenceSubsystem* Cadence = GetWorld() ? GetWorld()->GetSubsystem<UCadenceSubsystem>() : nullptr;
	const uint64 ServerNow = Cadence ? UCadenceSubsystem::GetCadenceServerFrameNumber(GetWorld()) : 0;
	const bool bLog = UCadenceInputSubsystem::LogsInput();

	if (bLog)
	{
		/** Log only active batches to tie diagnostic to real input; RPC arrival is proved and offset assignment shown. */
		bool bBatchActive = false;
		for (const FCadenceNetInputEntry& Entry : Entries)
		{
			if (Entry.TriggerEventMask != 0 || !Entry.Value.IsNearlyZero())
			{
				bBatchActive = true;
				break;
			}
		}
		if (bBatchActive)
		{
			/** Client tagged each entry with target server frame; lead is buffer depth; handshakeOffset is diagnostic only. */
			const FCadenceNetInputEntry& Newest = Entries.Last();
			UE_CADENCE_LOG(Log, "[server] recv input %ls pid=%d x%d sf=%u serverNow=%llu lead=%lld (handshakeOffset=%d)",
				*Action->GetName(), SourcePlayerId, Entries.Num(), Newest.Frame, ServerNow,
				static_cast<int64>(Newest.Frame) - static_cast<int64>(ServerNow), Offset);
		}
	}

	/** No valid server frame yet: nothing can bound the stamps, and nothing applies them before the frame exists. */
	if (ServerNow == 0)
	{
		return;
	}

	TOptional<uint64> NewestAcceptedFrame;
	for (const FCadenceNetInputEntry& ReceivedEntry : Entries)
	{
		/** Security: bound frame stamp (exclusive, so the oldest and newest accepted stamps never share a ring slot) before it can poison other clients' sim-proxies via the fan-out. */
		const int64 Lead = static_cast<int64>(ReceivedEntry.Frame) - static_cast<int64>(ServerNow);
		const int64 MaxLead = InputSubsystem ? InputSubsystem->GetMaxInputFrameLead() : UE::Cadence::MaxInputFrameLead;
		/** A stamp older than the rings hold is a stalled client's input: sanitised like any other, its edges still reach the game through a path that stores nothing at the stamp. */
		const bool bTakesOverAge = Lead <= -MaxLead && UCadenceInputSubsystem::TakesOverAgeServerInput();
		if (Lead >= MaxLead || (Lead <= -MaxLead && !bTakesOverAge))
		{
			if (InputSubsystem != nullptr)
			{
				++InputSubsystem->NetStats.EntriesRejectedStamp;
			}
			if (bLog)
			{
				UE_CADENCE_LOG(Warning, "[server] reject input %ls sf=%u serverNow=%llu lead=%lld (not inside +/-%lld)",
					*Action->GetName(), ReceivedEntry.Frame, ServerNow, Lead, MaxLead);
			}
			continue;
		}

		FCadenceNetInputEntry Entry = ReceivedEntry;
		if (!UCadenceInputSubsystem::SanitizeReceivedInput(*Action, Entry))
		{
			if (InputSubsystem != nullptr)
			{
				++InputSubsystem->NetStats.EntriesRejectedSanitize;
			}
			if (bLog)
			{
				UE_CADENCE_LOG(Warning, "[server] reject input %ls sf=%u: non-finite value or implausible elapsed time",
					*Action->GetName(), ReceivedEntry.Frame);
			}
			continue;
		}

		if (bTakesOverAge)
		{
			UCadenceInputSubsystem::IngestOverAgeServerInput(PC, Action, static_cast<uint64>(Entry.Frame), Entry);
			continue;
		}

		/** Entry.Frame IS the target server frame (client resolved it); slot directly without offset. */
		UCadenceInputSubsystem::IngestReplicatedServerInput(PC, Action, static_cast<uint64>(Entry.Frame), Entry);
		NewestAcceptedFrame = static_cast<uint64>(Entry.Frame);
	}

	/** The window's newest entry is the frame the client just ran: under the variable frame several client frames share a step, and each one's arrival is a slack sample. */
	const APlayerState* PS = PC->PlayerState;
	if (InputSubsystem != nullptr && PS != nullptr && NewestAcceptedFrame.IsSet())
	{
		InputSubsystem->NoteServerInputWindowHead(PS->GetPlayerId(), Action, NewestAcceptedFrame.GetValue());
	}
}

void ACadenceClientManager::ClientReceiveCadenceInput_Implementation(int32 SourcePlayerId, const FCadenceNetInputBatch& Batch)
{
	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}

	if (UCadenceInputSubsystem* InputSubsystem = World->GetSubsystem<UCadenceInputSubsystem>())
	{
		++InputSubsystem->NetStats.FanOutBatchesReceived;
		InputSubsystem->NetStats.FanOutEntriesReceived += Batch.NumEntries();
	}

	for (const FCadenceNetInputActionWindow& Window : Batch.Windows)
	{
		const UInputAction* Action = ResolveWindowAction(Window);
		if (Action == nullptr)
		{
			continue;
		}
		for (const FCadenceNetInputEntry& Entry : Window.Entries)
		{
			/** Entry.Frame is the server fixed frame; route by SourcePlayerId: own player -> reconcile prediction, other -> sim-proxy. */
			UCadenceInputSubsystem::IngestReplicatedClientInput(World, SourcePlayerId, Action, static_cast<uint64>(Entry.Frame), Entry);
		}
	}
}

void ACadenceClientManager::ServerPublishProgress(float DeltaSeconds)
{
	const int32 UpdateIntervalMs = GCadenceProgressPublishIntervalTime;
	ServerProgressCountdown += DeltaSeconds;
	if (UpdateIntervalMs <= 0 || ServerProgressCountdown < (UpdateIntervalMs * 0.001f))
	{
		return;
	}
	ServerProgressCountdown = 0.0f;

	const FCadenceProgressCarried& ProgressCarried = OnQueryProgressCarried();
	if (ProgressCarried.IsBound())
	{
		TArray<APlayerController*> ConnectionControllers;
		GetConnectionPlayerControllers(ConnectionControllers);
		if (ProgressCarried.Execute(ConnectionControllers, UpdateIntervalMs * 0.001))
		{
			return;
		}
	}

	const UWorld* World = GetWorld();
	const UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	if (Cadence == nullptr || !UCadenceSubsystem::IsRunning(World))
	{
		return;
	}
	/** Steps under the variable frame (the physics state frame is a stamp, which the state cache encodes again when it maps the heard frame), frames under the fixed tick; every state at or below it exists. */
	uint64 Produced = Cadence->GetCadenceFrameNumber();
	if (UCadenceSubsystem::IsVariableFrame(World))
	{
		int64 Step = 0;
		double Fraction = 0.0;
		UCadenceSubsystem::DecodeStamp(static_cast<int64>(Cadence->GetPhysicsStateFrame()), Step, Fraction);
		Produced = static_cast<uint64>(FMath::Max<int64>(Step, 0));
	}
	ServerProgressFrame = Produced;
}

float ACadenceClientManager::GetServerTickOffsetBufferTimeMs() const
{
	return TickOffsetBufferTimeMs.IsSet() ? TickOffsetBufferTimeMs.GetValue() : static_cast<float>(GCadenceTickOffsetBufferTime);
}

void ACadenceClientManager::ServerRestoreControllerTickOffsetBuffer()
{
	if (ControllerTickOffsetBufferBeforeSizing.IsEmpty())
	{
		return;
	}
	TArray<APlayerController*> Controllers;
	GetConnectionPlayerControllers(Controllers);
	for (APlayerController* PC : Controllers)
	{
		/** A networked physics driver that sizes the buffer now keeps its own value. */
		const float* BufferBeforeSizing = ControllerTickOffsetBufferBeforeSizing.Find(PC);
		if (BufferBeforeSizing != nullptr && !PC->HasNetworkPhysicsTickOffsetBufferDriver(GCadenceTickOffsetBufferDriverGraceSeconds))
		{
			PC->SetTickOffsetBufferTimeExternal(*BufferBeforeSizing);
		}
	}
	ControllerTickOffsetBufferBeforeSizing.Reset();
}

void ACadenceClientManager::ServerUpdateTickOffsetBuffer(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	UCadenceInputSubsystem* InputSubsystem = World ? World->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	TArray<APlayerController*> Controllers;
	GetConnectionPlayerControllers(Controllers);

	/** Read every frame, sized or not, so a sample never outlives the frame it arrived in. */
	TOptional<int32> Slack;
	bool bDriver = false;
	float DriverBufferMs = 0.0f;
	for (const APlayerController* PC : Controllers)
	{
		const APlayerState* PS = PC->GetPlayerState<APlayerState>();
		int32 PlayerSlack = 0;
		if (InputSubsystem != nullptr && PS != nullptr && InputSubsystem->ConsumeServerInputSlack(PS->GetPlayerId(), PlayerSlack))
		{
			Slack = Slack.IsSet() ? FMath::Min(Slack.GetValue(), PlayerSlack) : PlayerSlack;
		}
		if (PC->HasNetworkPhysicsTickOffsetBufferDriver(GCadenceTickOffsetBufferDriverGraceSeconds))
		{
			bDriver = true;
			DriverBufferMs = FMath::Max(DriverBufferMs, PC->GetTickOffsetBufferTime());
		}
	}

	if (Slack.IsSet())
	{
		TickOffsetSlackStats.Min = (TickOffsetSlackStats.Count == 0) ? Slack.GetValue() : FMath::Min(TickOffsetSlackStats.Min, Slack.GetValue());
		TickOffsetSlackStats.Max = (TickOffsetSlackStats.Count == 0) ? Slack.GetValue() : FMath::Max(TickOffsetSlackStats.Max, Slack.GetValue());
		TickOffsetSlackStats.Sum += Slack.GetValue();
		TickOffsetSlackStats.Late += (Slack.GetValue() < 0) ? 1 : 0;
		++TickOffsetSlackStats.Count;
	}
	/** Logged with the buffer the sample arrived under, before this frame sizes it. */
	UE_CLOGF(GCadenceDebugLogTickOffset >= 2 && Slack.IsSet(), LogCadence, Log, "TICKOFFSETSLACK|%ls|steps=%d|ms=%.2f|spare=%.2f|slack=%d", *GetName(), TickOffsetBufferSteps, GetServerTickOffsetBufferTimeMs(), TickOffsetBuffer.GetSpareSteps(), Slack.GetValue());

	const float StepSeconds = static_cast<float>(UCadenceSubsystem::GetPhysicsStepSeconds(World));
	const bool bVariableFrame = UCadenceSubsystem::IsVariableFrame(World);
	if (GCadenceTickOffsetDynamicBuffer == 0 || StepSeconds <= 0.0f || !UCadenceSubsystem::IsRunning(World))
	{
		ServerRestoreControllerTickOffsetBuffer();
		TickOffsetBuffer.Reset();
		TickOffsetBufferSteps = INDEX_NONE;
		TickOffsetBufferTimeMs.Reset();
		bTickOffsetBufferDriver = false;
		return;
	}

	/** What each controller holds with no sizing, kept to give back: its buffer before this manager first wrote it, or what a driver last left there. The largest of them is the variable frame's static buffer. */
	TOptional<float> ControllersStaticMs;
	if (bVariableFrame)
	{
		for (const APlayerController* PC : Controllers)
		{
			const float* BufferBeforeSizing = ControllerTickOffsetBufferBeforeSizing.Find(PC);
			if (BufferBeforeSizing == nullptr || PC->HasNetworkPhysicsTickOffsetBufferDriver(GCadenceTickOffsetBufferDriverGraceSeconds))
			{
				BufferBeforeSizing = &ControllerTickOffsetBufferBeforeSizing.Add(PC, PC->GetTickOffsetBufferTime());
			}
			ControllersStaticMs = FMath::Max(ControllersStaticMs.Get(0.0f), *BufferBeforeSizing);
		}

		/** Every controller of the connection has an entry now, so more entries than controllers means one of them left; a destroyed controller the connection still lists keeps its entry. */
		if (ControllerTickOffsetBufferBeforeSizing.Num() > Controllers.Num())
		{
			for (auto It = ControllerTickOffsetBufferBeforeSizing.CreateIterator(); It; ++It)
			{
				if (!Controllers.Contains(It.Key().ResolveObjectPtrEvenIfGarbage()))
				{
					It.RemoveCurrent();
				}
			}
		}
	}

	/** The fixed tick's static buffer is cadence.TickOffset.BufferTime itself; the ceiling is never under the static buffer, so turning the sizing on moves no client. */
	FCadenceTickOffsetBuffer::FSettings Settings;
	Settings.StepSeconds = StepSeconds;
	Settings.StaticMs = ControllersStaticMs.Get(static_cast<float>(GCadenceTickOffsetBufferTime));
	Settings.MinMs = GCadenceTickOffsetBufferMinTime;
	Settings.MaxMs = FMath::Max(static_cast<float>(GCadenceTickOffsetBufferTime), Settings.StaticMs);
	Settings.GrowSteps = GCadenceTickOffsetBufferGrowSteps;
	Settings.ShrinkSeconds = GCadenceTickOffsetBufferShrinkSeconds;

	if (TickOffsetBufferSteps == INDEX_NONE && bVariableFrame && !bDriver && !Controllers.IsEmpty())
	{
		TickOffsetBuffer.Follow(Settings.StaticMs);
	}

	const int32 StepsBefore = (TickOffsetBufferSteps != INDEX_NONE) ? TickOffsetBufferSteps : TickOffsetBuffer.GetSteps(Settings);
	if (bDriver)
	{
		/** The driver wins: its buffer is the connection's, its controller is not written, and the sizing continues from it when the driver leaves. */
		TickOffsetBuffer.Follow(DriverBufferMs);
	}
	else
	{
		TickOffsetBuffer.Update(Slack, DeltaSeconds, Settings);
	}
	TickOffsetBufferTimeMs = TickOffsetBuffer.GetMilliseconds(Settings);
	TickOffsetBufferSteps = TickOffsetBuffer.GetSteps(Settings);

	/** The variable frame runs the stock handshake, which reads the controller's buffer and rounds it up; the fixed tick's handshake is this manager's and does the same with GetServerTickOffsetBufferTimeMs. A driver's controller keeps what the driver wrote, and the connection's other controllers get the buffer followed from it: their handshakes dilate one client clock, so they share one target. */
	if (bVariableFrame)
	{
		for (APlayerController* PC : Controllers)
		{
			if (!PC->HasNetworkPhysicsTickOffsetBufferDriver(GCadenceTickOffsetBufferDriverGraceSeconds))
			{
				PC->SetTickOffsetBufferTimeExternal(TickOffsetBufferTimeMs.GetValue());
			}
		}
	}

	const bool bDriverChanged = bDriver != bTickOffsetBufferDriver;
	bTickOffsetBufferDriver = bDriver;
	if (TickOffsetBufferSteps != StepsBefore || bDriverChanged)
	{
		if (InputSubsystem != nullptr && !bDriver)
		{
			InputSubsystem->NetStats.TickOffsetBufferGrows += static_cast<uint64>(FMath::Max(TickOffsetBufferSteps - StepsBefore, 0));
			InputSubsystem->NetStats.TickOffsetBufferShrinks += static_cast<uint64>(FMath::Max(StepsBefore - TickOffsetBufferSteps, 0));
		}
		if (GCadenceDebugLogTickOffset != 0)
		{
			UE_CADENCE_LOG(Log, "ClientManager %ls [server %ls, owner %ls] tick offset buffer %d -> %d steps (%.1f ms, ceiling %.1f ms, slack %ls, %ls)",
				*GetName(), *CadenceWorldTag(GetWorld()), *GetNameSafe(GetOwner()), StepsBefore, TickOffsetBufferSteps, TickOffsetBufferTimeMs.GetValue(), Settings.MaxMs,
				Slack.IsSet() ? *FString::FromInt(Slack.GetValue()) : TEXT("none"), bDriver ? TEXT("networked physics driver") : TEXT("sized by input slack"));
		}
	}
}

void ACadenceClientManager::OnRep_ServerProgressFrame()
{
	UWorld* World = GetWorld();
	if (World == nullptr || World->GetNetMode() != NM_Client)
	{
		return;
	}
	if (UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>())
	{
		Cadence->NoteServerFrameHeard(ServerProgressFrame);
	}
}

void ACadenceClientManager::ClientReceiveCadenceInputHeartbeat_Implementation(const TArray<FCadenceInputHeartbeat>& Heartbeats)
{
	UWorld* World = GetWorld();
	if (World == nullptr || World->GetNetMode() != NM_Client)
	{
		return;
	}

	for (const FCadenceInputHeartbeat& Heartbeat : Heartbeats)
	{
		UCadenceInputSubsystem::IngestReplicatedInputHeartbeat(World, Heartbeat.SourcePlayerId, static_cast<uint64>(Heartbeat.ServerFrame), static_cast<uint64>(Heartbeat.AcceptedFrame));
	}
}
