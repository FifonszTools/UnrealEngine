// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Cadence.SceneGraph.PredictsBudget: against the real predicts circuit breaker, a <predicts> handler of a known cost that every resim step
// re-runs crosses the per-tick budget without filling the breaker's bucket.

#include "PredictsTimeoutProbe.h"

#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestWorlds.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/CString.h"
#include "ReplicationEntityComponent.h"
#include "SimulationEntity.h"
#include "Tests/EnsureScope.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseExecution.h"
#include "VersePredictsContext.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

/** One replicated probe whose heartbeat moves its entity every frame on both sides, so a server state arrives and resims every frame, and whose handler burns a set cost per client run: what a resim charges the breaker's per-tick budget is known. */
BEGIN_DEFINE_CADENCE_SPEC(FPredictsBudgetTest, UE::Cadence::Tests::FWorldsSpecBase, "Cadence.SceneGraph.PredictsBudget", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;
	verse::entity* ServerEntity = nullptr;
	verse::predicts_timeout_probe* ServerProbe = nullptr;
	verse::predicts_timeout_probe* ClientProbe = nullptr;

	static constexpr int32 MaxSetupTicks = 300;
	/** The lag the server's states arrive with: the depth every frame's resim re-runs the handler over. */
	static constexpr uint32 LagFrames = 6;
	/** The handler's cost per client run (about 0.85 ms with the call's own overhead) and the per-tick budget: a forward run and a step per lagged frame do not fit it. */
	static constexpr int64 BurnMicroseconds = 500;
	static constexpr float BudgetSeconds = 0.005f;
	static constexpr int32 JudgedTicks = 90;

	/** What JudgedTicks frames showed: the breaker's highest bucket level and spend, whether it tripped, and the driver's counters over them. */
	struct FJudged
	{
		double HighestLevel = 0.0;
		double HighestSpentMs = 0.0;
		bool bTripped = false;
		/** The judged tick the breaker was first seen tripped on, JudgedTicks when it never was. */
		int32 TripTick = JudgedTicks;
		uint64 Resims = 0;
		uint64 ResimFrames = 0;
		/** Ticks the breaker reported as over its budget. */
		int32 TicksDropped = 0;
	};

	virtual bool SetUpWorlds() override
	{
		Fixture.LagFrames = LagFrames;
		ServerEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetString(TEXT("Verse.Predicts.ClientPerTickBudgetSeconds"), *FString::SanitizeFloat(BudgetSeconds));
		/** Every arriving state resims, so the handler re-runs for every lagged frame; the heartbeat alone drives the arrivals. */
		Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("0"));
		/** The budget log's lines in this spec's log: what the comparison script of the map runs reads. */
		Fixture.CVars.SetInt(TEXT("cadence.Debug.BudgetLog"), 1);

		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& TestWorld) { SetupNetTests.OnTestWorldCreated(TestWorld); };
		if (!Fixture.SetUp(*this, Options))
		{
			return false;
		}

		{
			/** Predicts reads GWorld to tell server from client, and the probe is a server object. */
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerEntity = FEntityAutomationAccess::CreateEntity(ServerSim);
			if (!TestNotNull(TEXT("Fixture setup: the probe entity"), ServerEntity))
			{
				return false;
			}
			/** Replicated, so the client owns the probe object a replicated <predicts> handler's Self resolves to, and a transform the state cache tracks. */
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerEntity);
			ServerEntity->CreateComponentNative<verse::transform_component>();
			ServerProbe = ServerEntity->CreateComponentNative<verse::predicts_timeout_probe>();
			if (!TestNotNull(TEXT("Fixture setup: the probe"), ServerProbe))
			{
				return false;
			}
		}
		/** The heartbeat moves the entity every frame on both sides, so a server state arrives every frame; the burn is the handler's cost on the client. */
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerProbe->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true);
			ServerProbe->SetBurnMicroseconds(verse::FExecutionContext::GetActiveContext(), BurnMicroseconds);
		});

		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %d ticks"), MaxSetupTicks), Fixture.TickUntilEngaged(MaxSetupTicks)))
		{
			return false;
		}
		const bool bClientReady = Fixture.TickUntil([this]()
		{
			FindClientProbe();
			return ClientProbe != nullptr && ReadHeartbeat(Fixture.ClientContext.World, ClientProbe) > 0;
		}, MaxSetupTicks);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has the probe and runs its <predicts> handler within %d ticks"), MaxSetupTicks), bClientReady))
		{
			return false;
		}
		/** Past the first corrections after engaging, which reach back to the entity's first frames. */
		Fixture.Tick(60);
		return true;
	}

	void TearDownWorlds()
	{
		/** Shutting the worlds down cancels the probe's subscription outside a server GWorld scope, which Predicts ensures on (see PredictsInputDispatchTest). */
		FEnsureScope IgnoreTeardownUnregisterEnsure([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		ServerEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		Fixture.TearDown();
		/** Predicts keeps per-client state with no per-world cleanup, the tripped breaker among it, so drop it or the destroyed test worlds leak. */
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

	void FindClientProbe()
	{
		if (ClientProbe != nullptr || !Fixture.TestWorld.IsValid() || ServerEntity == nullptr)
		{
			return;
		}
		verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerEntity, Fixture.ClientId));
		ClientProbe = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::predicts_timeout_probe>() : nullptr;
	}

	/** Runs Call under World's GWorld and simulation entity scope, the way a spec reaches a probe's native-callable. */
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

	bool ReadBreaker(verse::FClientCircuitBreakerState& Out) const
	{
		return verse::FPredictsContextDelegates::GetClientCircuitBreakerState.IsBound() && verse::FPredictsContextDelegates::GetClientCircuitBreakerState.Execute(Fixture.ClientContext.World, Out);
	}

	/** Ticks JudgedTicks frames, reading the breaker after each (the fixture resets its budget at the start of the next), and the driver's counters over them. */
	FJudged Judge()
	{
		FJudged Out;
		const UCadenceSubsystem* Client = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
		const uint64 ResimsBefore = Client->GetDriverStats().TotalGameThreadResims;
		const uint64 ResimFramesBefore = Client->GetDriverStats().TotalGTResimFrames;
		for (int32 Tick = 0; Tick < JudgedTicks; ++Tick)
		{
			Fixture.Tick(1);
			verse::FClientCircuitBreakerState State;
			if (ReadBreaker(State))
			{
				Out.HighestLevel = FMath::Max(Out.HighestLevel, State.Level);
				Out.HighestSpentMs = FMath::Max(Out.HighestSpentMs, State.SpentSeconds * 1000.0);
				if (State.bTripped && !Out.bTripped)
				{
					Out.TripTick = Tick;
				}
				Out.bTripped |= State.bTripped;
				Out.TicksDropped += State.bAbortedThisFrame ? 1 : 0;
			}
		}
		Out.Resims = Client->GetDriverStats().TotalGameThreadResims - ResimsBefore;
		Out.ResimFrames = Client->GetDriverStats().TotalGTResimFrames - ResimFramesBefore;
		return Out;
	}

	FString Describe(const FJudged& Judged) const
	{
		return FString::Printf(TEXT("%llu resim(s) over %llu frame(s); the breaker's bucket peaked at %.1f, its tick spend at %.2f ms, %d tick(s) over the budget%ls"),
			static_cast<unsigned long long>(Judged.Resims), static_cast<unsigned long long>(Judged.ResimFrames),
			Judged.HighestLevel, Judged.HighestSpentMs, Judged.TicksDropped,
			Judged.bTripped ? *FString::Printf(TEXT(", tripped on judged tick %d"), Judged.TripTick) : TEXT(""));
	}
END_DEFINE_CADENCE_SPEC(FPredictsBudgetTest)

void FPredictsBudgetTest::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForCadenceMode(UE::Cadence::Tests::ECadenceMode::VariableTick, [this]()
	{
		It("a non-stalling handler re-run frame by frame crosses the per-tick budget without filling the breaker's bucket", [this]()
		{
			Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 0);
			const FJudged Judged = Judge();
			AddInfo(FString::Printf(TEXT("PREDICTSBUDGET|frame by frame|%s"), *Describe(Judged)));
			TestTrue(FString::Printf(TEXT("the resims ran (%s)"), *Describe(Judged)), Judged.Resims > 0);
			TestTrue(FString::Printf(TEXT("the tick spend crossed the per-tick budget (%s)"), *Describe(Judged)), Judged.HighestSpentMs >= static_cast<double>(BudgetSeconds) * 1000.0);
			TestTrue(FString::Printf(TEXT("the breaker's bucket stayed empty and never tripped (%s)"), *Describe(Judged)), Judged.HighestLevel <= 0.0 && !Judged.bTripped);
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
