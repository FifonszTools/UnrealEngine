// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestWorlds.h"

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Components/SceneComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::AlignEverySlotSpec
{
	/** A predicted tick that moves its actor at a constant velocity, so where it should be at any instant is known; forward from the tick manager, replayed from OnPredictedStep. */
	struct FMoveTick : public FTickFunction
	{
		TWeakObjectPtr<AActor> Actor;
		TWeakObjectPtr<UCadenceSubsystem> Cadence;
		FVector Velocity = FVector::ZeroVector;
		FDelegateHandle ResimHandle;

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
			return TEXT("AlignEverySlotSpec::FMoveTick");
		}
	};
}

/** A resim through several slots holding server state aligns each. */
BEGIN_DEFINE_SPEC(FCadenceAlignEverySlotSpec, "Cadence.Tests.VariableFrame.AlignEverySlot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Private::AlignEverySlotSpec::FMoveTick MoveTick;
	TWeakObjectPtr<UCadenceSubsystem> ClientCadence;
END_DEFINE_SPEC(FCadenceAlignEverySlotSpec)

void FCadenceAlignEverySlotSpec::Define()
{
	using namespace UE::Cadence::Tests::Private::AlignEverySlotSpec;

	AfterEach([this]()
	{
		if (UCadenceSubsystem* Cadence = ClientCadence.Get())
		{
			Cadence->OnPredictedStep().Remove(MoveTick.ResimHandle);
		}
		if (MoveTick.IsTickFunctionRegistered())
		{
			MoveTick.UnRegisterTickFunction();
		}
		MoveTick.Actor.Reset();
		MoveTick.Cadence.Reset();
		ClientCadence.Reset();
		Fixture.TearDown();
	});

	It("keeps a moving object on its path when two server states land in one client frame", [this]()
	{
		/** The skip would return to the head before the replay reaches the later slot, which is what this case exercises. */
		Fixture.CVars.SetInt(TEXT("cadence.Resim.SkipWithinCm"), 0);
		Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableIndependent);
		if (!Fixture.SetUp(*this, UE::Cadence::Tests::FFixtureOptions()))
		{
			return;
		}
		UWorld* ClientWorld = Fixture.ClientContext.World;
		const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
		}, 300);
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
		if (!bEngaged || StateCache == nullptr)
		{
			AddError(TEXT("Cadence didn't engage on the client within 300 ticks"));
			return;
		}

		/** Client only: an actor the client tracks and moves at 600 cm/s in a predicted tick. */
		AActor* Actor = ClientWorld->SpawnActor<AActor>();
		USceneComponent* Root = Actor ? NewObject<USceneComponent>(Actor, TEXT("Root")) : nullptr;
		if (Root == nullptr)
		{
			AddError(TEXT("Couldn't spawn an actor on the client"));
			return;
		}
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		if (StateCache->RegisterActorSource(Actor) == INDEX_NONE)
		{
			AddError(TEXT("Couldn't track the actor on the client"));
			return;
		}
		const FVector Velocity(600.0, 0.0, 0.0);
		MoveTick.Actor = Actor;
		MoveTick.Velocity = Velocity;
		MoveTick.bCanEverTick = true;
		MoveTick.bStartWithTickEnabled = true;
		MoveTick.RegisterTickFunction(ClientWorld->PersistentLevel);
		ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
		MoveTick.Cadence = ClientCadence;
		MoveTick.ResimHandle = ClientCadence->OnPredictedStep().AddRaw(&MoveTick, &FMoveTick::Step);

		/** Slot N + 1 holds the state frame N ended with. */
		TMap<uint64, FVector> SlotLocations;
		for (int32 Index = 0; Index < 30; ++Index)
		{
			Fixture.Tick(1);
			SlotLocations.Add(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, Actor->GetActorLocation());
		}

		/** Two recent slots each get a server state from halfway between the slot and the one before it, exactly on the path. */
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
		const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld);
		const auto InstantInSteps = [StepSeconds](const FCadenceFrameMeta& Meta) { return static_cast<double>(Meta.ServerStamp) + Meta.CarrySeconds / StepSeconds; };
		struct FServerState
		{
			int32 ServerFrame = 0;
			FVector Location;
		};
		TArray<FServerState> ServerStates;
		for (const uint64 Slot : { Head - 4, Head - 1 })
		{
			const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Slot);
			const FCadenceFrameMeta* Previous = StateCache->FindFrameMeta(Slot - 1);
			const FVector* SlotLocation = SlotLocations.Find(Slot);
			if (StepSeconds <= 0.0 || Meta == nullptr || Previous == nullptr || SlotLocation == nullptr || Meta->ServerStamp == INDEX_NONE || Previous->ServerStamp == INDEX_NONE)
			{
				AddError(FString::Printf(TEXT("No stamped client slots at %llu and the one before"), static_cast<unsigned long long>(Slot)));
				return;
			}
			const double SlotInstant = InstantInSteps(*Meta);
			const double Halfway = SlotInstant - 0.5 * (SlotInstant - InstantInSteps(*Previous));
			const int64 Encoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(Halfway), Halfway - FMath::FloorToDouble(Halfway));
			int64 ServerStep = 0;
			double ServerFraction = 0.0;
			UCadenceSubsystem::DecodeStamp(Encoded, ServerStep, ServerFraction);
			uint64 Mapped = 0;
			if (!StateCache->MapServerFrameToLocal(Encoded, Mapped) || Mapped != Slot)
			{
				AddError(FString::Printf(TEXT("Server frame %lld maps to slot %llu, not %llu"), Encoded, static_cast<unsigned long long>(Mapped), static_cast<unsigned long long>(Slot)));
				return;
			}
			const double LeadSeconds = (SlotInstant - (static_cast<double>(ServerStep) + ServerFraction)) * StepSeconds;
			ServerStates.Add({ static_cast<int32>(Encoded), *SlotLocation - Velocity * LeadSeconds });
		}

		/** Both land before the next client frame, as when jitter bunches packets. */
		const FVector Before = Actor->GetActorLocation();
		for (const FServerState& State : ServerStates)
		{
			StateCache->TryConsumeAuthoritativeState(Actor, State.ServerFrame, State.Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
		}
		Fixture.Tick(1);

		/** Every server state was on the path, so the replay must end where the prediction would have. */
		const FVector Expected = Before + Velocity * ClientWorld->GetDeltaSeconds();
		TestEqual(TEXT("The object stays on its path after the resim (cm)"), Actor->GetActorLocation().X, Expected.X, 0.5);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
