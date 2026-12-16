// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Cadence.Perf.SceneGraph: the client's cost per phase with E heartbeat entities, each with a <predicts> handler the server and the client run every frame.

#include "PredictsTimeoutProbe.h"

#include "Cadence/CadenceSubsystem.h"
#include "CadencePerfMeter.h"
#include "CadenceTestWorlds.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Misc/AutomationTest.h"
#include "ReplicationEntityComponent.h"
#include "SimulationEntity.h"
#include "Tests/EnsureScope.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseExecution.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

/** The scene graph flow under load: E entities whose <predicts> handler writes a var and moves the entity every server frame, so every frame the client receives E transforms and E var payloads and resims E handlers per resimulated frame; nothing is judged, compare_perf.py judges two runs. */
BEGIN_DEFINE_SPEC(FSceneGraphPerfSpec, "Cadence.Perf.SceneGraph", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Perf::FMeter Meter;
	UE::Cadence::Tests::Perf::FBudget Budget;
	FString Prefix;
	FSetupEntityNetTests SetupNetTests;
	verse::entity* ServerClockEntity = nullptr;
	verse::predicts_timeout_probe* ServerClock = nullptr;
	verse::predicts_timeout_probe* ClientClock = nullptr;
	TArray<verse::predicts_timeout_probe*> ExtraClocks;
	static constexpr int32 MaxSetupTicks = 300;

	void CallOn(UWorld* World, TFunctionRef<void()> Call)
	{
		UE::Cadence::Tests::FScopedGWorld ScopedGWorld(World);
		verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(World, World->PersistentLevel);
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), Sim);
		Call();
	}

	int64 ReadHeartbeat(UWorld* World, verse::predicts_timeout_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadHeartbeat(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	/** Worlds under Mode with NumEntities heartbeat entities on the server, Cadence engaged on both sides and the client running the first one's handler; false with an error when it cannot. */
	bool SetUpWorlds(const UE::Cadence::Tests::Perf::FRunMode& Mode, int32 NumEntities)
	{
		using namespace UE::Cadence::Tests;
		ServerClockEntity = nullptr;
		ServerClock = nullptr;
		ClientClock = nullptr;
		ExtraClocks.Reset();

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.LagFrames = 3;
		Fixture.FrameTimes.Reset(Mode.FrameMode);

		FFixtureOptions Options;
		Options.CadenceMode = Mode.CadenceMode;
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& TestWorld) { SetupNetTests.OnTestWorldCreated(TestWorld); };
		if (!Fixture.SetUp(*this, Options))
		{
			return false;
		}
		{
			FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			for (int32 Index = 0; Index < NumEntities; ++Index)
			{
				verse::entity* Entity = FEntityAutomationAccess::CreateEntity(ServerSim);
				if (!TestNotNull(TEXT("Fixture setup: a heartbeat entity"), Entity))
				{
					return false;
				}
				UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity);
				/** Spread out so their transforms do not share a position. */
				Entity->CreateComponentNative<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, 200.0 * Index, 0.0)));
				verse::predicts_timeout_probe* Clock = Entity->CreateComponentNative<verse::predicts_timeout_probe>();
				if (Index == 0)
				{
					ServerClockEntity = Entity;
					ServerClock = Clock;
				}
				else
				{
					ExtraClocks.Add(Clock);
				}
			}
		}
		/** The heartbeat: a var and a transform the server changes every frame, which the client predicts at its own frame rate, so every payload corrects. */
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true);
			for (verse::predicts_timeout_probe* Extra : ExtraClocks)
			{
				Extra->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true);
			}
		});

		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %d ticks"), MaxSetupTicks), Fixture.TickUntilEngaged(MaxSetupTicks)))
		{
			return false;
		}
		const bool bClientReady = Fixture.TickUntil([this]()
		{
			if (ClientClock == nullptr && Fixture.TestWorld.IsValid())
			{
				verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerClockEntity, Fixture.ClientId));
				ClientClock = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::predicts_timeout_probe>() : nullptr;
			}
			return ClientClock != nullptr && ReadHeartbeat(Fixture.ClientContext.World, ClientClock) > 0;
		}, MaxSetupTicks);
		return TestTrue(FString::Printf(TEXT("Fixture setup: the client has the first entity and runs its <predicts> handler within %d ticks"), MaxSetupTicks), bClientReady);
	}

	void TearDownWorlds()
	{
		FEnsureScope IgnoreTeardownUnregisterEnsure([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		ServerClockEntity = nullptr;
		ServerClock = nullptr;
		ClientClock = nullptr;
		ExtraClocks.Reset();
		Fixture.TearDown();
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

	/** The warm-up, then the measured windows, then the CPU and memory records. */
	void RunWindows()
	{
		using namespace UE::Cadence::Tests::Perf;
		Fixture.Tick(Budget.Warmup);
		TArray<const UCadenceSubsystem*> Cadences;
		for (int32 Repeat = 0; Repeat < Budget.Repeats; ++Repeat)
		{
			GatherCadences(Fixture, Cadences);
			Meter.BeginWindow(Cadences);
			for (int32 Index = 0; Index < Budget.Frames; ++Index)
			{
				Fixture.Tick(1);
				GatherCadences(Fixture, Cadences);
				Meter.Sample(Cadences);
			}
			GatherCadences(Fixture, Cadences);
			Meter.EndWindow(Cadences);
		}
		Meter.Report(*this, Prefix);
		GatherCadences(Fixture, Cadences);
		ReportMemory(*this, Prefix, Cadences);
	}
END_DEFINE_SPEC(FSceneGraphPerfSpec)

void FSceneGraphPerfSpec::Define()
{
	using namespace UE::Cadence::Tests::Perf;

	AfterEach([this]()
	{
		TearDownWorlds();
	});

	for (const FRunMode& Mode : RunModes())
	{
		Describe(Mode.Name, [this, &Mode]()
		{
			/** The coalescing variants: off (the default), forced on every resim, and on at the default budget, which only a resim longer than its frame meets. */
			enum class ECoalescing : uint8 { Off, Forced, Budgeted };
			/** The ladder stops short of the payload channel: Iris writes one object's reliable RPC attachments once per tick, so 100 entities' per-frame payloads outrun it in every mode (states hundreds of frames late under the fixed tick, one object's queue past net.ReliableRPCQueueSize; SOL-10438 is the channel's own fix) and the heavier rungs return when it carries them. */
			constexpr int32 TopRung = 20;
			for (const int32 NumEntities : { 10, TopRung })
			{
				for (const ECoalescing Coalescing : { ECoalescing::Off, ECoalescing::Forced, ECoalescing::Budgeted })
				{
				/** The lower rung runs plain only; the coalescing variants run at the top rung under the variable frame, whose game-thread resim they belong to (the fixed tick's cvar does nothing). */
				if (Coalescing != ECoalescing::Off && (NumEntities < TopRung || Mode.CadenceMode != UE::Cadence::Tests::ECadenceMode::VariableTick))
				{
					continue;
				}
				const TCHAR* Scenario = (Coalescing == ECoalescing::Forced) ? TEXT("HeartbeatCoalesced") : ((Coalescing == ECoalescing::Budgeted) ? TEXT("HeartbeatBudgeted") : TEXT("Heartbeat"));
				It(*FString::Printf(TEXT("Heartbeat entities, E=%d%s: a var and a transform per entity per server frame"), NumEntities, (Coalescing == ECoalescing::Forced) ? TEXT(", every resim forced to coalesce") : ((Coalescing == ECoalescing::Budgeted) ? TEXT(", coalescing sized by the frame's own time (the multiplier budget)") : TEXT(""))), [this, &Mode, NumEntities, Coalescing, Scenario]()
				{
					Budget = FBudget::Get();
					Meter = FMeter();
					Prefix = FString::Printf(TEXT("spec=SceneGraph|scenario=%s|mode=%s|axis=E:%d"), Scenario, Mode.Name, NumEntities);
					if (!SetUpWorlds(Mode, NumEntities))
					{
						return;
					}
					if (Coalescing != ECoalescing::Off)
					{
						Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
					}
					/** The fixture turns the frame budgets off and a headless run is not real time, so the budgeted variant sizes its groups from the frame's own time under cadence.Resim.Coalescing.BudgetMultiplier (1), never from a wall clock. */
					/** A budget no resim meets: every resim past the accurate head coalesces at the largest group, which is what the forced variant measures. */
					if (Coalescing == ECoalescing::Forced)
					{
						Fixture.CVars.SetString(TEXT("cadence.Resim.Coalescing.BudgetMultiplier"), TEXT("0.000001"));
					}
					RunWindows();
					const int64 ServerBeat = ReadHeartbeat(Fixture.ServerContext.World, ServerClock);
					const int64 ClientBeat = ReadHeartbeat(Fixture.ClientContext.World, ClientClock);
					AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|side=client|stat=HeartbeatLag|value=%lld"), *Prefix, static_cast<long long>(ServerBeat - ClientBeat)));
				});
				}
			}
		});
	}
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
