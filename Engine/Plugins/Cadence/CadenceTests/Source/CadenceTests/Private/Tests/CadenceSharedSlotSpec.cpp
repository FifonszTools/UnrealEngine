// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestWorlds.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Components/SceneComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::SharedSlotSpec
{
	/** A predicted tick at constant velocity; in an alignment step it moves only when its actor is one of the step's objects. */
	struct FMoveTick : public FTickFunction
	{
		TWeakObjectPtr<AActor> Actor;
		TWeakObjectPtr<UCadenceSubsystem> Cadence;
		FVector Velocity = FVector::ZeroVector;
		FDelegateHandle ResimHandle;

		/** Forward from the tick manager, replayed from OnPredictedStep; an alignment step moves only the objects it restored. */
		void Step(float DeltaTime)
		{
			AActor* Moved = Actor.Get();
			const UCadenceSubsystem* Driver = Cadence.Get();
			if (Moved == nullptr || (Driver != nullptr && Driver->IsAlignmentStepActive() && !Driver->GetAlignmentStepObjects().Contains(Moved)))
			{
				return;
			}
			Moved->AddActorWorldOffset(Velocity * DeltaTime);
		}
		virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override
		{
			/** The forward frame steps by what the physics clock advances, as a predicted handler does. */
			const UCadenceSubsystem* Driver = Cadence.Get();
			Step((Driver != nullptr && Driver->HasForwardFrameDelta()) ? Driver->GetForwardFrameDeltaSeconds() : DeltaTime);
		}
		virtual FString DiagnosticMessage() override
		{
			return TEXT("SharedSlotSpec::FMoveTick");
		}
	};

	/** A server state for Slot: the instant Back of the way to the slot before, and the position the path had there. */
	struct FServerState
	{
		int32 ServerFrame = 0;
		FVector Location = FVector::ZeroVector;
	};
}

/** Several tracked objects whose server states share a client slot from different instants, or arrive out of order. */
BEGIN_DEFINE_SPEC(FCadenceSharedSlotSpec, "Cadence.Tests.VariableFrame.SharedSlot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Private::SharedSlotSpec::FMoveTick TickA;
	UE::Cadence::Tests::Private::SharedSlotSpec::FMoveTick TickB;
	TWeakObjectPtr<UCadenceSubsystem> ClientCadence;
	UCadenceStateCacheSubsystem* StateCache = nullptr;
	TWeakObjectPtr<AActor> ActorA;
	TWeakObjectPtr<AActor> ActorB;
	TMap<uint64, FVector> SlotsA;
	TMap<uint64, FVector> SlotsB;
	TArray<FCadenceCorrectionReport> Reports;
	const FVector Velocity = FVector(600.0, 0.0, 0.0);

	/** Independent frame times, Cadence engaged, two client-only tracked actors moving along X, 30 recorded slots. */
	bool SetUpMoving(TConstArrayView<TPair<const TCHAR*, int32>> CVars);
	AActor* SpawnMover(UWorld& World, const FVector& Location, UE::Cadence::Tests::Private::SharedSlotSpec::FMoveTick& Tick);
	void RecordSlots();

	/** False (with an error) when Slot has no stamped meta or the instant does not map back onto it. */
	bool MakeServerState(const TMap<uint64, FVector>& Slots, uint64 Slot, double Back, UE::Cadence::Tests::Private::SharedSlotSpec::FServerState& OutState);

	/** One on-path server state per object at Slot, consumed and replayed, so each source has a previous state and a velocity. */
	bool Prime(uint64 Slot);

	/**
	 * Reports on and both movers primed, then an on-path server state for A at a recent slot.
	 * False (with an error) when any of that fails.
	 */
	bool SetUpWithStateForA(uint64& OutSlot, UE::Cadence::Tests::Private::SharedSlotSpec::FServerState& OutStateA);

	/**
	 * The position X the slot holds for A.
	 * False (with an error) when it holds nothing.
	 */
	bool ReadSlotPositionXForA(uint64 Slot, double& OutX);

	/** How far each actor is from where its own path puts it after one more frame; logged with Label. */
	void MeasureOffPath(const TCHAR* Label, const FVector& BeforeA, const FVector& BeforeB, double& OutOffA, double& OutOffB);
	void ReleaseActors();
END_DEFINE_SPEC(FCadenceSharedSlotSpec)

bool FCadenceSharedSlotSpec::SetUpMoving(TConstArrayView<TPair<const TCHAR*, int32>> CVars)
{
	using namespace UE::Cadence::Tests;
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StampFractionBits"), 10);
	for (const TPair<const TCHAR*, int32>& CVar : CVars)
	{
		Fixture.CVars.SetInt(CVar.Key, CVar.Value);
	}
	Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
	if (!Fixture.SetUp(*this, FFixtureOptions()))
	{
		return false;
	}
	UWorld* ClientWorld = Fixture.ClientContext.World;
	const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
	{
		return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
	}, 300);
	StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
	ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
	if (!bEngaged || StateCache == nullptr || !ClientCadence.IsValid())
	{
		AddError(TEXT("Cadence didn't engage on the client within 300 ticks"));
		return false;
	}
	ActorA = SpawnMover(*ClientWorld, FVector(0.0, 0.0, 0.0), TickA);
	ActorB = SpawnMover(*ClientWorld, FVector(0.0, 300.0, 0.0), TickB);
	if (!ActorA.IsValid() || !ActorB.IsValid())
	{
		AddError(TEXT("Couldn't spawn and track two movers on the client"));
		return false;
	}
	for (int32 Index = 0; Index < 30; ++Index)
	{
		Fixture.Tick(1);
		RecordSlots();
	}
	return true;
}

AActor* FCadenceSharedSlotSpec::SpawnMover(UWorld& World, const FVector& Location, UE::Cadence::Tests::Private::SharedSlotSpec::FMoveTick& Tick)
{
	AActor* Actor = World.SpawnActor<AActor>();
	USceneComponent* Root = Actor ? NewObject<USceneComponent>(Actor, TEXT("Root")) : nullptr;
	if (Root == nullptr)
	{
		return nullptr;
	}
	Actor->SetRootComponent(Root);
	Root->RegisterComponent();
	Actor->SetActorLocation(Location);
	if (StateCache->RegisterActorSource(Actor) == INDEX_NONE)
	{
		return nullptr;
	}
	Tick.Actor = Actor;
	Tick.Cadence = ClientCadence;
	Tick.Velocity = Velocity;
	Tick.bCanEverTick = true;
	Tick.bStartWithTickEnabled = true;
	Tick.RegisterTickFunction(World.PersistentLevel);
	Tick.ResimHandle = ClientCadence->OnPredictedStep().AddRaw(&Tick, &UE::Cadence::Tests::Private::SharedSlotSpec::FMoveTick::Step);
	return Actor;
}

void FCadenceSharedSlotSpec::RecordSlots()
{
	/** Slot N + 1 holds the state frame N ended with. */
	const uint64 Slot = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
	SlotsA.Add(Slot, ActorA->GetActorLocation());
	SlotsB.Add(Slot, ActorB->GetActorLocation());
}

bool FCadenceSharedSlotSpec::MakeServerState(const TMap<uint64, FVector>& Slots, uint64 Slot, double Back, UE::Cadence::Tests::Private::SharedSlotSpec::FServerState& OutState)
{
	const UWorld* ClientWorld = Fixture.ClientContext.World;
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
	const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Slot);
	const FCadenceFrameMeta* Previous = StateCache->FindFrameMeta(Slot - 1);
	const FVector* SlotLocation = Slots.Find(Slot);
	if (StepSeconds <= 0.0 || Meta == nullptr || Previous == nullptr || SlotLocation == nullptr || Meta->ServerStamp == INDEX_NONE || Previous->ServerStamp == INDEX_NONE)
	{
		AddError(FString::Printf(TEXT("No stamped client slots at %llu and the one before"), static_cast<unsigned long long>(Slot)));
		return false;
	}
	const auto InstantInSteps = [StepSeconds](const FCadenceFrameMeta& InMeta) { return static_cast<double>(InMeta.ServerStamp) + InMeta.CarrySeconds / StepSeconds; };
	const double SlotInstant = InstantInSteps(*Meta);
	const double Instant = SlotInstant - Back * (SlotInstant - InstantInSteps(*Previous));
	const int64 Encoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(Instant), Instant - FMath::FloorToDouble(Instant));
	int64 ServerStep = 0;
	double ServerFraction = 0.0;
	UCadenceSubsystem::DecodeStamp(Encoded, ServerStep, ServerFraction);
	uint64 Mapped = 0;
	if (!StateCache->MapServerFrameToLocal(Encoded, Mapped) || Mapped != Slot)
	{
		AddError(FString::Printf(TEXT("Server frame %lld maps to slot %llu, not %llu"), static_cast<long long>(Encoded), static_cast<unsigned long long>(Mapped), static_cast<unsigned long long>(Slot)));
		return false;
	}
	const double LeadSeconds = (SlotInstant - (static_cast<double>(ServerStep) + ServerFraction)) * StepSeconds;
	OutState.ServerFrame = static_cast<int32>(Encoded);
	OutState.Location = *SlotLocation - Velocity * LeadSeconds;
	return true;
}

bool FCadenceSharedSlotSpec::Prime(uint64 Slot)
{
	using namespace UE::Cadence::Tests::Private::SharedSlotSpec;
	FServerState StateA;
	FServerState StateB;
	if (!MakeServerState(SlotsA, Slot, 0.5, StateA) || !MakeServerState(SlotsB, Slot, 0.5, StateB))
	{
		return false;
	}
	StateCache->TryConsumeAuthoritativeState(ActorA.Get(), StateA.ServerFrame, StateA.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
	StateCache->TryConsumeAuthoritativeState(ActorB.Get(), StateB.ServerFrame, StateB.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
	Fixture.Tick(1);
	RecordSlots();
	return true;
}

bool FCadenceSharedSlotSpec::SetUpWithStateForA(uint64& OutSlot, UE::Cadence::Tests::Private::SharedSlotSpec::FServerState& OutStateA)
{
	const TPair<const TCHAR*, int32> CVars[] =
	{
		{ TEXT("cadence.Resim.SkipWithinCm"), 0 }, { TEXT("cadence.Debug.Reports"), 1 }
	};
	if (!SetUpMoving(CVars) || !Prime(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) - 5))
	{
		return false;
	}
	OutSlot = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) - 2;
	return MakeServerState(SlotsA, OutSlot, 0.5, OutStateA);
}

bool FCadenceSharedSlotSpec::ReadSlotPositionXForA(uint64 Slot, double& OutX)
{
	FCadenceSourceState Landed;
	if (!StateCache->ReadCapturedState(ActorA.Get(), Slot, Landed))
	{
		AddError(TEXT("No captured state at the slot"));
		return false;
	}
	OutX = Landed.Summary.X.X;
	return true;
}

void FCadenceSharedSlotSpec::MeasureOffPath(const TCHAR* Label, const FVector& BeforeA, const FVector& BeforeB, double& OutOffA, double& OutOffB)
{
	const double Dt = Fixture.ClientContext.World->GetDeltaSeconds();
	OutOffA = ActorA->GetActorLocation().X - (BeforeA.X + Velocity.X * Dt);
	OutOffB = ActorB->GetActorLocation().X - (BeforeB.X + Velocity.X * Dt);
	AddInfo(FString::Printf(TEXT("SHAREDSLOT|%s|offA=%.3f|offB=%.3f"), Label, OutOffA, OutOffB));
}

void FCadenceSharedSlotSpec::ReleaseActors()
{
	if (UCadenceSubsystem* Cadence = ClientCadence.Get())
	{
		Cadence->OnPredictedStep().Remove(TickA.ResimHandle);
		Cadence->OnPredictedStep().Remove(TickB.ResimHandle);
	}
	for (UE::Cadence::Tests::Private::SharedSlotSpec::FMoveTick* Tick : { &TickA, &TickB })
	{
		if (Tick->IsTickFunctionRegistered())
		{
			Tick->UnRegisterTickFunction();
		}
		Tick->Actor.Reset();
		Tick->Cadence.Reset();
	}
	ActorA.Reset();
	ActorB.Reset();
	ClientCadence.Reset();
	StateCache = nullptr;
	SlotsA.Reset();
	SlotsB.Reset();
	Reports.Reset();
}

void FCadenceSharedSlotSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::SharedSlotSpec;

	AfterEach([this]()
	{
		ReleaseActors();
		Fixture.TearDown();
	});

	It(TEXT("two objects whose server states land in one slot from different instants: how far each ends off its path"), [this]()
	{
		const TPair<const TCHAR*, int32> CVars[] = { { TEXT("cadence.Resim.SkipWithinCm"), 0 } };
		if (!SetUpMoving(CVars) || !Prime(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) - 5))
		{
			return;
		}
		const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
		FServerState StateA;
		FServerState StateB;
		/** A's state is from early in the frame before the slot, B's from just before the slot; both map onto the slot. */
		if (!MakeServerState(SlotsA, Head - 2, 0.9, StateA) || !MakeServerState(SlotsB, Head - 2, 0.1, StateB))
		{
			return;
		}
		const FVector BeforeA = ActorA->GetActorLocation();
		const FVector BeforeB = ActorB->GetActorLocation();
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), StateA.ServerFrame, StateA.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		StateCache->TryConsumeAuthoritativeState(ActorB.Get(), StateB.ServerFrame, StateB.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		Fixture.Tick(1);
		double OffA = 0.0;
		double OffB = 0.0;
		MeasureOffPath(TEXT("case=OneSlot"), BeforeA, BeforeB, OffA, OffB);
		/** The tick-function step moves both over the last consumed gap, so the older state stays short: measured, not asserted. */
	});

	It(TEXT("an older write behind a newer one in the same slot"), [this]()
	{
		const TPair<const TCHAR*, int32> CVars[] = { { TEXT("cadence.Resim.SkipWithinCm"), 0 }, { TEXT("cadence.Debug.Reports"), 1 } };
		if (!SetUpMoving(CVars) || !Prime(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) - 5))
		{
			return;
		}
		const uint64 Slot = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) - 2;
		FServerState Newer;
		FServerState Older;
		/** Both from the frame before the slot, the newer just before it and the older early in it, so both map onto the slot. */
		if (!MakeServerState(SlotsA, Slot, 0.1, Newer) || !MakeServerState(SlotsA, Slot, 0.9, Older))
		{
			return;
		}
		if (!TestTrue(TEXT("The newer write carries the newer stamp"), Newer.ServerFrame > Older.ServerFrame))
		{
			return;
		}
		const FDelegateHandle Handle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report) { Reports.Add(Report); });
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), Newer.ServerFrame, Newer.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		/** The older write arrives second, 500 cm off its own path: a state the compare cannot take for a repeat. */
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), Older.ServerFrame, Older.Location + FVector(500.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		UE::Cadence::Reports::OnCorrection().Remove(Handle);
		if (Reports.Num() != 2)
		{
			AddError(FString::Printf(TEXT("Expected two correction reports, got %d"), Reports.Num()));
			return;
		}
		TestTrue(TEXT("The newer write landed"), Reports[0].Dropped == ECadenceDroppedArrival::None && Reports[0].ServerFrame == Newer.ServerFrame);
		TestTrue(TEXT("The older write is dropped as older"), Reports[1].Dropped == ECadenceDroppedArrival::Older);
		TestEqual(TEXT("The dropped frame"), Reports[1].ServerFrame, Older.ServerFrame);
		FCadenceSourceState Landed;
		if (!StateCache->ReadCapturedState(ActorA.Get(), Slot, Landed))
		{
			AddError(TEXT("No captured state at the slot"));
			return;
		}
		TestEqual(TEXT("The slot keeps the newer write's position X (cm)"), Landed.Summary.X.X, Newer.Location.X, 0.01);
		TArray<UObject*> Authoritative;
		TArray<int64> Stamps;
		StateCache->GetAuthoritativeObjectsAtFrame(Slot, Authoritative, &Stamps);
		const int32 Index = Authoritative.IndexOfByKey(ActorA.Get());
		TestTrue(TEXT("The slot keeps the newer write's stamp"), Index != INDEX_NONE && Stamps.IsValidIndex(Index) && Stamps[Index] == Newer.ServerFrame);
		Fixture.Tick(1);
	});

	It(TEXT("a payload copy behind replication in one slot"), [this]()
	{
		uint64 Slot = 0;
		FServerState State;
		if (!SetUpWithStateForA(Slot, State))
		{
			return;
		}
		const FDelegateHandle Handle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report) { Reports.Add(Report); });
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), State.ServerFrame, State.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		/** The payload's copy of the same frame arrives second, 500 cm off: a state the compare cannot take for a repeat. */
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), State.ServerFrame, State.Location + FVector(500.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
			IReplicatedMovementHandler::EChannel::Payload);
		UE::Cadence::Reports::OnCorrection().Remove(Handle);
		if (Reports.Num() != 2)
		{
			AddError(FString::Printf(TEXT("Expected two correction reports, got %d"), Reports.Num()));
			return;
		}
		TestTrue(TEXT("Replication's copy landed"), Reports[0].Dropped == ECadenceDroppedArrival::None && Reports[0].ServerFrame == State.ServerFrame);
		TestTrue(TEXT("The payload's copy of the frame is dropped as older"),
			Reports[1].Dropped == ECadenceDroppedArrival::Older && Reports[1].ServerFrame == State.ServerFrame);
		double SlotX = 0.0;
		if (!ReadSlotPositionXForA(Slot, SlotX))
		{
			return;
		}
		TestEqual(TEXT("The slot keeps replication's position X (cm)"), SlotX, State.Location.X, 0.01);
		Fixture.Tick(1);
	});

	It(TEXT("a second replication state under one stamp"), [this]()
	{
		uint64 Slot = 0;
		FServerState State;
		if (!SetUpWithStateForA(Slot, State))
		{
			return;
		}
		const FDelegateHandle Handle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report) { Reports.Add(Report); });
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), State.ServerFrame, State.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		/**
		 * Two writes of one Cadence frame reach a client as two replication updates under one stamp
		 * when the server runs more engine frames than Cadence frames.
		 */
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), State.ServerFrame, State.Location + FVector(500.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		UE::Cadence::Reports::OnCorrection().Remove(Handle);
		if (Reports.Num() != 2)
		{
			AddError(FString::Printf(TEXT("Expected two correction reports, got %d"), Reports.Num()));
			return;
		}
		TestTrue(TEXT("The first state landed"), Reports[0].Dropped == ECadenceDroppedArrival::None && Reports[0].ServerFrame == State.ServerFrame);
		TestTrue(TEXT("The second state of the frame lands as well"), Reports[1].Dropped == ECadenceDroppedArrival::None && Reports[1].ServerFrame == State.ServerFrame);
		double SlotX = 0.0;
		if (!ReadSlotPositionXForA(Slot, SlotX))
		{
			return;
		}
		TestEqual(TEXT("The slot holds the second state's position X (cm)"), SlotX, State.Location.X + 500.0, 0.01);
		Fixture.Tick(1);
	});

	It(TEXT("a payload copy behind a replication repeat"), [this]()
	{
		uint64 Slot = 0;
		FServerState State;
		if (!SetUpWithStateForA(Slot, State))
		{
			return;
		}
		const FDelegateHandle Handle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report) { Reports.Add(Report); });
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), State.ServerFrame, State.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
			IReplicatedMovementHandler::EChannel::Payload);
		/** Replication repeats what the payload landed, which makes the frame replication's. */
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), State.ServerFrame, State.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), State.ServerFrame, State.Location + FVector(500.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
			IReplicatedMovementHandler::EChannel::Payload);
		UE::Cadence::Reports::OnCorrection().Remove(Handle);
		if (Reports.Num() != 3)
		{
			AddError(FString::Printf(TEXT("Expected three correction reports, got %d"), Reports.Num()));
			return;
		}
		TestTrue(TEXT("The payload's copy landed"), Reports[0].Dropped == ECadenceDroppedArrival::None && Reports[0].ServerFrame == State.ServerFrame);
		TestTrue(TEXT("Replication's copy of the same state is a repeat"), Reports[1].Dropped == ECadenceDroppedArrival::Repeat);
		TestTrue(TEXT("A later payload copy of the frame is dropped as older"),
			Reports[2].Dropped == ECadenceDroppedArrival::Older && Reports[2].ServerFrame == State.ServerFrame);
		double SlotX = 0.0;
		if (!ReadSlotPositionXForA(Slot, SlotX))
		{
			return;
		}
		TestEqual(TEXT("The slot keeps the state both channels carried, position X (cm)"), SlotX, State.Location.X, 0.01);
		Fixture.Tick(1);
	});

	It(TEXT("server states arriving out of order over two frames leave both objects on their paths"), [this]()
	{
		const TPair<const TCHAR*, int32> CVars[] = { { TEXT("cadence.Resim.SkipWithinCm"), 0 } };
		if (!SetUpMoving(CVars) || !Prime(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) - 6))
		{
			return;
		}
		const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
		FServerState A1;
		FServerState B1;
		FServerState A2;
		if (!MakeServerState(SlotsA, Head - 4, 0.5, A1) || !MakeServerState(SlotsB, Head - 4, 0.5, B1) || !MakeServerState(SlotsA, Head - 3, 0.5, A2))
		{
			return;
		}

		/** Frame 1: only A's older state. */
		FVector BeforeA = ActorA->GetActorLocation();
		FVector BeforeB = ActorB->GetActorLocation();
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), A1.ServerFrame, A1.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		Fixture.Tick(1);
		double OffA = 0.0;
		double OffB = 0.0;
		MeasureOffPath(TEXT("case=OutOfOrder1"), BeforeA, BeforeB, OffA, OffB);
		TestEqual(TEXT("A stays on its path after the first resim (cm)"), OffA, 0.0, 0.5);
		TestEqual(TEXT("B stays on its path after the first resim (cm)"), OffB, 0.0, 0.5);
		RecordSlots();

		/** Frame 2: B's state for the older slot and A's for the newer one. */
		BeforeA = ActorA->GetActorLocation();
		BeforeB = ActorB->GetActorLocation();
		StateCache->TryConsumeAuthoritativeState(ActorB.Get(), B1.ServerFrame, B1.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		StateCache->TryConsumeAuthoritativeState(ActorA.Get(), A2.ServerFrame, A2.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		Fixture.Tick(1);
		MeasureOffPath(TEXT("case=OutOfOrder2"), BeforeA, BeforeB, OffA, OffB);
		TestEqual(TEXT("A stays on its path after the second resim (cm)"), OffA, 0.0, 0.5);
		TestEqual(TEXT("B stays on its path after the second resim (cm)"), OffB, 0.0, 0.5);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
