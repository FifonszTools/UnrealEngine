// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsTimeoutProbe.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestWorlds.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "Engine/Level.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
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

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

/** A <predicts> var the server changes every frame keeps being compared and corrected on a client that hitches or runs slow, and once the client recovers; payloads older than the history are counted, stand at the head and do not end the compares for good. */
BEGIN_DEFINE_CADENCE_SPEC(FHitchRecoveryTest, UE::Cadence::Tests::FSpecBase, "Cadence.SceneGraph.HitchRecovery", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;
	verse::entity* ServerClockEntity = nullptr;
	verse::predicts_timeout_probe* ServerClock = nullptr;
	verse::predicts_timeout_probe* ClientClock = nullptr;
	/** The load: this many heartbeat entities in all, each writing a var and a transform every server frame; the first is the clock the case reads. */
	int32 NumClocks = 1;
	TArray<verse::entity*> ExtraClockEntities;
	TArray<verse::predicts_timeout_probe*> ExtraClocks;
	/** The link between the server and the client: what passed over it since the last report, and how often the server's connection had spent its send credit. */
	int32 NetSamples = 0;
	int32 NetSaturated = 0;
	int32 OutBytesAtPhase = 0;
	int32 OutPacketsAtPhase = 0;
	int32 InBytesAtPhase = 0;

	UNetConnection* ServerLink() const
	{
		const UNetDriver* Driver = Fixture.ServerContext.World ? Fixture.ServerContext.World->GetNetDriver() : nullptr;
		return (Driver && Driver->ClientConnections.Num() > 0) ? Driver->ClientConnections[0].Get() : nullptr;
	}

	UNetConnection* ClientLink() const
	{
		const UNetDriver* Driver = Fixture.ClientContext.World ? Fixture.ClientContext.World->GetNetDriver() : nullptr;
		return Driver ? Driver->ServerConnection.Get() : nullptr;
	}

	/** One sample per client frame: whether the server's connection had spent its send credit. */
	void SampleNet()
	{
		if (const UNetConnection* Server = ServerLink())
		{
			NetSamples += 1;
			NetSaturated += Server->IsNetReady() ? 0 : 1;
		}
	}

	void ResetNetPhase()
	{
		const UNetConnection* Server = ServerLink();
		const UNetConnection* Client = ClientLink();
		OutBytesAtPhase = Server ? Server->OutTotalBytes : 0;
		OutPacketsAtPhase = Server ? Server->OutTotalPackets : 0;
		InBytesAtPhase = Client ? Client->InTotalBytes : 0;
		NetSamples = 0;
		NetSaturated = 0;
	}

	/** Every correction the client's state cache reported since the last Reset. */
	TArray<FCadenceCorrectionReport> ClientCorrections;
	FDelegateHandle CorrectionHandle;
	static constexpr int32 MaxSetupTicks = 300;
	static constexpr uint32 LagFrames = 4;

	struct FPhaseCounts
	{
		int32 OpaqueCompared = 0;
		int32 OpaqueTimedOut = 0;
		int32 SummaryCompared = 0;
		int32 SummaryTimedOut = 0;
		/** How far behind the client's live slot each arrival landed, in frames: the age of the var payloads and of the transforms, apart. */
		uint64 OpaqueAgeMax = 0;
		uint64 OpaqueAgeSum = 0;
		uint64 SummaryAgeMax = 0;
		uint64 SummaryAgeSum = 0;
	};
	/** The live slot at the time each report came, kept beside it so the age is read off the arrival, not off the report list later. */
	TArray<uint64> ClientCorrectionHeads;

	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode, const TCHAR* BlockMode, const TCHAR* MaxSteps)
	{
		ServerClockEntity = nullptr;
		ServerClock = nullptr;
		ClientClock = nullptr;
		ExtraClockEntities.Reset();
		ExtraClocks.Reset();
		ClientCorrections.Reset();
		ClientCorrectionHeads.Reset();

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
		Fixture.CVars.SetString(TEXT("p.AsyncPhysicsBlockMode"), BlockMode);
		Fixture.CVars.SetString(TEXT("p.MaxPhysicsStepsPerGameTick"), MaxSteps);
		/** CADENCE_HITCH_DIAG in the environment: every arrival and resim of every world in the log. */
		if (!FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_HITCH_DIAG")).IsEmpty())
		{
			Fixture.CVars.SetInt(TEXT("cadence.Debug.LogStateCache"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Debug.LogGTResim"), 1);
		}
		Fixture.LagFrames = LagFrames;
		Fixture.FrameTimes.Reset(Mode);

		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& TestWorld) { SetupNetTests.OnTestWorldCreated(TestWorld); };
		if (!Fixture.SetUp(*this, Options))
		{
			return false;
		}
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerClockEntity = FEntityAutomationAccess::CreateEntity(ServerSim);
			if (!TestNotNull(TEXT("Fixture setup: the clock entity"), ServerClockEntity))
			{
				return false;
			}
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerClockEntity);
			ServerClockEntity->CreateComponentNative<verse::transform_component>();
			ServerClock = ServerClockEntity->CreateComponentNative<verse::predicts_timeout_probe>();
			/** The rest of the load, spread out so their transforms do not share a position. */
			for (int32 Index = 1; Index < NumClocks; ++Index)
			{
				verse::entity* Entity = FEntityAutomationAccess::CreateEntity(ServerSim);
				if (Entity == nullptr)
				{
					continue;
				}
				UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity);
				Entity->CreateComponentNative<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, 200.0 * Index, 0.0)));
				ExtraClockEntities.Add(Entity);
				ExtraClocks.Add(Entity->CreateComponentNative<verse::predicts_timeout_probe>());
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
		CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
		{
			if (Fixture.ClientContext.World != nullptr && Report.World == Fixture.ClientContext.World)
			{
				ClientCorrections.Add(Report);
				ClientCorrectionHeads.Add(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1);
			}
		});
		const bool bClientReady = Fixture.TickUntil([this]()
		{
			if (ClientClock == nullptr && Fixture.TestWorld.IsValid())
			{
				verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerClockEntity, Fixture.ClientId));
				ClientClock = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::predicts_timeout_probe>() : nullptr;
			}
			return ClientClock != nullptr && ReadHeartbeat(Fixture.ClientContext.World, ClientClock) > 0;
		}, MaxSetupTicks);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has the clock and runs its <predicts> handler within %d ticks"), MaxSetupTicks), bClientReady))
		{
			return false;
		}
		Fixture.Tick(60);
		ClientCorrections.Reset();
		ResetNetPhase();
		return true;
	}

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

	static double EntityZ(const verse::predicts_timeout_probe* Probe)
	{
		const verse::transform_component* Transform = Probe != nullptr && Probe->GetEntity() != nullptr ? Probe->GetEntity()->GetComponentByType<verse::transform_component>() : nullptr;
		return Transform != nullptr ? Transform->GetGlobalFTransform().GetLocation().Z : 0.0;
	}

	/** The corrections since the last Reset, by channel and by whether a compare or a head stomp made them, with how far behind the live slot each landed. */
	FPhaseCounts Count() const
	{
		FPhaseCounts Counts;
		for (int32 Index = 0; Index < ClientCorrections.Num(); ++Index)
		{
			const FCadenceCorrectionReport& Report = ClientCorrections[Index];
			const uint64 Head = ClientCorrectionHeads.IsValidIndex(Index) ? ClientCorrectionHeads[Index] : Report.LocalFrame;
			const uint64 Age = (Head > Report.LocalFrame) ? Head - Report.LocalFrame : 0;
			if (Report.bOpaque)
			{
				(Report.bTimeoutCorrected ? Counts.OpaqueTimedOut : Counts.OpaqueCompared) += 1;
				Counts.OpaqueAgeMax = FMath::Max(Counts.OpaqueAgeMax, Age);
				Counts.OpaqueAgeSum += Age;
			}
			else
			{
				(Report.bTimeoutCorrected ? Counts.SummaryTimedOut : Counts.SummaryCompared) += 1;
				Counts.SummaryAgeMax = FMath::Max(Counts.SummaryAgeMax, Age);
				Counts.SummaryAgeSum += Age;
			}
		}
		return Counts;
	}

	/** One HITCH record per phase for the run log: what the client did with the server's payloads while the phase ran. */
	FPhaseCounts Report(const TCHAR* Phase, int32 Ticks)
	{
		const FPhaseCounts Counts = Count();
		const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
		const int64 ServerBeat = ReadHeartbeat(Fixture.ServerContext.World, ServerClock);
		const int64 ClientBeat = ReadHeartbeat(Fixture.ClientContext.World, ClientClock);
		const int32 NumOpaque = Counts.OpaqueCompared + Counts.OpaqueTimedOut;
		const int32 NumSummary = Counts.SummaryCompared + Counts.SummaryTimedOut;
		const UNetConnection* Server = ServerLink();
		const UNetConnection* Client = ClientLink();
		const int32 OutBytes = Server ? Server->OutTotalBytes - OutBytesAtPhase : 0;
		const int32 OutPackets = Server ? Server->OutTotalPackets - OutPacketsAtPhase : 0;
		const int32 InBytes = Client ? Client->InTotalBytes - InBytesAtPhase : 0;
		AddInfo(FString::Printf(TEXT("HITCH|phase=%s|ticks=%d|clocks=%d|opaqueCompared=%d|opaqueTimedOut=%d|summaryCompared=%d|summaryTimedOut=%d|agedOut=%llu|opaqueAgeMax=%llu|opaqueAgeMean=%.1f|summaryAgeMax=%llu|summaryAgeMean=%.1f|serverBeat=%lld|clientBeat=%lld|serverZ=%.0f|clientZ=%.0f|offsetMoves=%llu|lf=%llu|link=%d|outKB=%.1f|outPkts=%d|inKB=%.1f|sat=%d/%d"),
			Phase, Ticks, NumClocks, Counts.OpaqueCompared, Counts.OpaqueTimedOut, Counts.SummaryCompared, Counts.SummaryTimedOut,
			Cache ? static_cast<unsigned long long>(Cache->GetCounters().NumPastHistoryArrivals) : 0ull,
			static_cast<unsigned long long>(Counts.OpaqueAgeMax), (NumOpaque > 0) ? static_cast<double>(Counts.OpaqueAgeSum) / NumOpaque : 0.0,
			static_cast<unsigned long long>(Counts.SummaryAgeMax), (NumSummary > 0) ? static_cast<double>(Counts.SummaryAgeSum) / NumSummary : 0.0,
			static_cast<long long>(ServerBeat), static_cast<long long>(ClientBeat), EntityZ(ServerClock), EntityZ(ClientClock),
			Cadence ? static_cast<unsigned long long>(Cadence->GetDriverStats().TotalOffsetMoves) : 0ull, Cadence ? static_cast<unsigned long long>(Cadence->GetCadenceFrameNumber()) : 0ull,
			Server ? Server->CurrentNetSpeed : 0, OutBytes / 1024.0, OutPackets, InBytes / 1024.0, NetSaturated, NetSamples));
		ClientCorrections.Reset();
		ClientCorrectionHeads.Reset();
		ResetNetPhase();
		return Counts;
	}

	void TearDownWorlds()
	{
		UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
		CorrectionHandle.Reset();
		FEnsureScope IgnoreTeardownUnregisterEnsure([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		ServerClockEntity = nullptr;
		ServerClock = nullptr;
		ClientClock = nullptr;
		ExtraClockEntities.Reset();
		ExtraClocks.Reset();
		NumClocks = 1;
		UE::Cadence::Tests::FFrameTimes::ConstantSlowOverrideSeconds = 0.0f;
		Fixture.TearDown();
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

	void TickSampled(int32 Ticks)
	{
		for (int32 Tick = 0; Tick < Ticks; ++Tick)
		{
			Fixture.Tick(1);
			SampleNet();
		}
	}

	/** A stream of payloads older than the history, from a hold-back deeper than it: every one is counted and the first warned about, the head takes them, and once the hold-back is back inside the history the compares resume within a history's worth of frames. */
	void RunLateStream(int32 LateLagFrames)
	{
		using namespace UE::Cadence::Tests;
		if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, TEXT("2"), TEXT("3")))
		{
			return;
		}
		AddExpectedMessage(TEXT("the oldest capture held"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0, false);
		/** The hold-back overruns the packet sequence history, and the tick offset sized for it moves past the input send window: both warn. */
		AddExpectedMessagePlain(TEXT("SetWaitForSequenceHistoryFlush"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		if (!TestNotNull(TEXT("the client's state cache"), Cache))
		{
			return;
		}
		const uint64 ArrivalsBefore = Cache->GetCounters().NumPastHistoryArrivals;
		Fixture.LagFrames = static_cast<uint32>(LateLagFrames);
		/** The hold-back takes LateLagFrames to show on the client; then as many again with every payload landing past the history. */
		Fixture.Tick(LateLagFrames * 2);
		const FPhaseCounts Late = Report(TEXT("late"), LateLagFrames * 2);
		const uint64 ArrivalsLate = Cache->GetCounters().NumPastHistoryArrivals - ArrivalsBefore;
		TestTrue(FString::Printf(TEXT("payloads held back %d frames landed past the history and were counted (%llu arrivals, %d head stomps, %d compares)"), LateLagFrames, static_cast<unsigned long long>(ArrivalsLate), Late.OpaqueTimedOut, Late.OpaqueCompared), ArrivalsLate > 0 && Late.OpaqueTimedOut > 0);

		/** The hold-back drops back inside the history: the queued late payloads drain first, then the tick offset, sized for the long round trip, snaps back over a few moves; the compares are judged once it has held still. */
		Fixture.LagFrames = LagFrames;
		Fixture.Tick(LateLagFrames);
		Report(TEXT("drain"), LateLagFrames);
		const UCadenceSubsystem* ClientCadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
		uint64 LastMoves = ClientCadence ? ClientCadence->GetDriverStats().TotalOffsetMoves : 0;
		int32 StillTicks = 0;
		int32 SettleTicks = 0;
		while (StillTicks < 120 && SettleTicks < 900)
		{
			Fixture.Tick(1);
			++SettleTicks;
			const uint64 Moves = ClientCadence ? ClientCadence->GetDriverStats().TotalOffsetMoves : 0;
			StillTicks = (Moves == LastMoves) ? StillTicks + 1 : 0;
			LastMoves = Moves;
		}
		Report(TEXT("settle"), SettleTicks);
		Fixture.Tick(150);
		const FPhaseCounts Resumed = Report(TEXT("resumed"), 150);
		TestTrue(FString::Printf(TEXT("the compares resumed once the payloads were back inside the history (%d compared, %d head stomps)"), Resumed.OpaqueCompared, Resumed.OpaqueTimedOut), Resumed.OpaqueCompared > 0 && Resumed.OpaqueTimedOut == 0);
		const int64 ServerBeat = ReadHeartbeat(Fixture.ServerContext.World, ServerClock);
		const int64 ClientBeat = ReadHeartbeat(Fixture.ClientContext.World, ClientClock);
		TestTrue(FString::Printf(TEXT("the client's copy of the var follows the server's again (server %lld, client %lld)"), static_cast<long long>(ServerBeat), static_cast<long long>(ClientBeat)), FMath::Abs(ServerBeat - ClientBeat) < 60);
	}

	/** The phases every case runs: the mode under test, then the client at ordinary frames; the compares must go on in both and the client's copy must follow the server's. */
	void RunCase(UE::Cadence::Tests::FFrameTimes::EMode Mode, int32 ModeTicks, const TCHAR* BlockMode, const TCHAR* MaxSteps)
	{
		using namespace UE::Cadence::Tests;
		/** A client this slow or hitching moves its tick offset past the input send window under the capped pacing, which Cadence warns of. */
		AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		if (!SetUpWorlds(Mode, BlockMode, MaxSteps))
		{
			return;
		}
		/** In two halves, so compares that stop partway through the mode show rather than hide behind the first half's. */
		const int32 HalfTicks = FMath::Max(1, ModeTicks / 2);
		for (int32 Half = 1; Half <= 2; ++Half)
		{
			Fixture.Tick(HalfTicks);
			const FString Phase = FString::Printf(TEXT("%s%d"), FFrameTimes::Name(Mode), Half);
			const FPhaseCounts Under = Report(*Phase, HalfTicks);
			TestTrue(FString::Printf(TEXT("the var kept being compared while the client ran %s (%d compared, %d timed out)"), *Phase, Under.OpaqueCompared, Under.OpaqueTimedOut), Under.OpaqueCompared > 0);
		}

		/** The recovery: ordinary frames, in two halves so a stall that sets in late still shows. */
		Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
		Fixture.Tick(150);
		const FPhaseCounts Early = Report(TEXT("recover1"), 150);
		Fixture.Tick(150);
		const FPhaseCounts Late = Report(TEXT("recover2"), 150);
		TestTrue(FString::Printf(TEXT("the var was compared again once the client recovered (%d then %d compared, %d then %d timed out)"), Early.OpaqueCompared, Late.OpaqueCompared, Early.OpaqueTimedOut, Late.OpaqueTimedOut), Early.OpaqueCompared > 0 && Late.OpaqueCompared > 0);
		TestTrue(FString::Printf(TEXT("head stomps did not take over the compares after the recovery (%d timed out against %d compared)"), Late.OpaqueTimedOut, Late.OpaqueCompared), Late.OpaqueTimedOut <= Late.OpaqueCompared);
		const int64 ServerBeat = ReadHeartbeat(Fixture.ServerContext.World, ServerClock);
		const int64 ClientBeat = ReadHeartbeat(Fixture.ClientContext.World, ClientClock);
		TestTrue(FString::Printf(TEXT("the client's copy of the var follows the server's (server %lld, client %lld)"), static_cast<long long>(ServerBeat), static_cast<long long>(ClientBeat)), FMath::Abs(ServerBeat - ClientBeat) < 60);
	}

END_DEFINE_CADENCE_SPEC(FHitchRecoveryTest)

void FHitchRecoveryTest::Define()
{
	using namespace UE::Cadence::Tests;
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForCadenceMode(ECadenceMode::VariableTick, [this]()
	{
		It("a client that hitches 400 ms every 90 frames under the capped pacing keeps its var corrections", [this]()
		{
			RunCase(FFrameTimes::EMode::HitchClient, 540, TEXT("2"), TEXT("3"));
		});
		It("a client at 120 ms frames under the capped pacing keeps its var corrections and recovers", [this]()
		{
			RunCase(FFrameTimes::EMode::ConstantSlow, 240, TEXT("2"), TEXT("3"));
		});
		It("a client that hitches 400 ms every 90 frames under the blocking pacing keeps its var corrections", [this]()
		{
			RunCase(FFrameTimes::EMode::HitchClient, 540, TEXT("1"), TEXT("3"));
		});
		It("a client at 120 ms frames under the blocking pacing keeps its var corrections and recovers", [this]()
		{
			RunCase(FFrameTimes::EMode::ConstantSlow, 240, TEXT("1"), TEXT("3"));
		});
		It("payloads held back past the history are counted and taken at the head, and the compares resume once they are back inside it", [this]()
		{
			RunLateStream(150);
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
