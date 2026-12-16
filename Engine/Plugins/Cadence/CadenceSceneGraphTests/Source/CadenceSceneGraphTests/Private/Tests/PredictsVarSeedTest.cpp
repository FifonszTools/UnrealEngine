// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsTimeoutProbe.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Cadence/CadenceVisualDebugger.h"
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

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

/** SOL-10480: a <predicts> var the server wrote once, before the client tracked the object, and never writes again must not be corrected to the client's own early guess for the rest of the session once the client's prediction agrees with the server. */
BEGIN_DEFINE_CADENCE_SPEC(FPredictsVarSeedTest, UE::Cadence::Tests::FWorldsSpecBase, "Cadence.SceneGraph.PredictsVarSeed", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	/** One replicated probe entity: its heartbeat keeps payloads arriving, its lookup var is written on change alone. */
	verse::entity* ServerProbeEntity = nullptr;
	verse::predicts_timeout_probe* ServerProbe = nullptr;
	verse::predicts_timeout_probe* ClientProbe = nullptr;

	/** Every correction the client's state cache reported since the worlds were set up. */
	TArray<FCadenceCorrectionReport> ClientCorrections;
	FDelegateHandle CorrectionHandle;

	static constexpr int32 MaxSetupTicks = 300;
	static constexpr uint32 LagFrames = 4;

	virtual bool SetUpWorlds() override
	{
		Fixture.LagFrames = LagFrames;
		ServerProbeEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ClientCorrections.Reset();
		verse::predicts_timeout_probe::bClientSeesTarget = false;

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
		/** Every mispredicted var by name in the log, for a failure's diagnosis. */
		Fixture.CVars.SetInt(TEXT("cadence.SceneGraph.LogPredictsVarCorrections"), 1);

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
			ServerProbeEntity = FEntityAutomationAccess::CreateEntity(ServerSim);
			if (!TestNotNull(TEXT("Fixture setup: the probe entity"), ServerProbeEntity))
			{
				return false;
			}
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerProbeEntity);
			ServerProbeEntity->CreateComponentNative<verse::transform_component>();
			ServerProbe = ServerProbeEntity->CreateComponentNative<verse::predicts_timeout_probe>();
			if (!TestNotNull(TEXT("Fixture setup: the probe"), ServerProbe))
			{
				return false;
			}
		}
		/** Both set before the first replication: the server's first run writes the lookup var once, in the state the client receives before it tracks the probe. */
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerProbe->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true);
			ServerProbe->SetLookupOn(verse::FExecutionContext::GetActiveContext(), true);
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
			}
		});

		const bool bClientReady = Fixture.TickUntil([this]()
		{
			FindClientProbe();
			return ClientProbe != nullptr && ReadHeartbeat(Fixture.ClientContext.World, ClientProbe) > 0;
		}, MaxSetupTicks);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has the probe and runs its <predicts> handler within %d ticks"), MaxSetupTicks), bClientReady))
		{
			return false;
		}
		return true;
	}

	void FindClientProbe()
	{
		if (ClientProbe != nullptr || !Fixture.TestWorld.IsValid() || ServerProbeEntity == nullptr)
		{
			return;
		}
		verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerProbeEntity, Fixture.ClientId));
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

	int64 ReadLookup(UWorld* World, verse::predicts_timeout_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadLookupOnChange(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	/** The lookup var as the client's cache holds it FramesBack frames before the newest capture: the landed server state where a payload landed, the prediction elsewhere; false when no capture decodes there. */
	bool ReadCapturedLookup(uint64 FramesBack, int64& OutValue) const
	{
		const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		const uint64 NewestFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
		TArray<uint8> Capture;
		TArray<FCadenceVDPredictsVar> Vars;
		if (ClientStateCache == nullptr || ClientProbe == nullptr || FramesBack > NewestFrame || !ClientStateCache->ReadRecordedOpaqueState(ClientProbe, NewestFrame - FramesBack, Capture) || Capture.IsEmpty() || !UE::Cadence::VD::DecodePredictsVars(*ClientProbe, Capture, Vars))
		{
			return false;
		}
		const FCadenceVDPredictsVar* Var = Vars.FindByPredicate([](const FCadenceVDPredictsVar& Candidate) { return Candidate.Name == TEXT("LookupOnChange"); });
		if (Var == nullptr || Var->Kind != ECadenceVDPredictsVarKind::Int)
		{
			return false;
		}
		OutValue = Var->IntValue;
		return true;
	}

	int32 NumOpaqueCorrectionsFor(const UObject* Object) const
	{
		int32 Num = 0;
		for (const FCadenceCorrectionReport& Report : ClientCorrections)
		{
			Num += (Report.bOpaque && !Report.bOpaqueMatched && Report.Object == Object) ? 1 : 0;
		}
		return Num;
	}

	FString DescribeCorrections() const
	{
		FString Text;
		for (const FCadenceCorrectionReport& Report : ClientCorrections)
		{
			Text += FString::Printf(TEXT(" [lf=%llu %s %s%s]"), (unsigned long long)Report.LocalFrame, *GetNameSafe(Report.Object), Report.bOpaque ? TEXT("opaque") : TEXT("summary"), Report.bTimeoutCorrected ? TEXT(" timeout") : TEXT(""));
		}
		return Text;
	}

	void TearDownWorlds()
	{
		verse::predicts_timeout_probe::bClientSeesTarget = false;
		UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
		CorrectionHandle.Reset();
		/** Shutting the worlds down cancels the probe's subscription outside a server GWorld scope, which Predicts ensures on (see PredictsInputDispatchTest). */
		FEnsureScope IgnoreTeardownUnregisterEnsure([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		ServerProbeEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		Fixture.TearDown();
		/** Predicts keeps per-client state with no per-world cleanup, so drop it or the destroyed test worlds leak. */
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

END_DEFINE_CADENCE_SPEC(FPredictsVarSeedTest)

void FPredictsVarSeedTest::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		It("a var the server wrote once before the client tracked the object is not corrected to the client's early guess once the client agrees", [this]()
		{
			/** The server saw the target from its first run; the client, told it does not, wrote its own 0 over the 1 it received before tracking began. */
			TestEqual(TEXT("the server's lookup var is 1"), ReadLookup(Fixture.ServerContext.World, ServerProbe), static_cast<int64>(1));
			const bool bGuessedWrong = Fixture.TickUntil([this]() { return ReadLookup(Fixture.ClientContext.World, ClientProbe) == 0; }, 120);
			if (!TestTrue(TEXT("the client's handler wrote 0 while it did not see the target"), bGuessedWrong))
			{
				return;
			}
			/** Payloads for the heartbeat keep landing while the client's guess stands: whatever the cache seeds the var it never received from, it seeds it now. */
			Fixture.Tick(40);

			/** The client sees the target: its prediction becomes the server's 1 and stays there. */
			verse::predicts_timeout_probe::bClientSeesTarget = true;
			const bool bAgreed = Fixture.TickUntil([this]() { return ReadLookup(Fixture.ClientContext.World, ClientProbe) == 1; }, 120);
			if (!TestTrue(TEXT("the client's handler wrote 1 once it saw the target"), bAgreed))
			{
				return;
			}
			Fixture.Tick(10);
			ClientCorrections.Reset();

			/** Under the bug the landed server state holds the client's early 0 for the var and every payload corrects the client's 1 to it, which the resim's handler puts back: the live value reads 1 either way, the captures do not. */
			bool bHeldOne = true;
			int64 Lowest = 1;
			int64 LowestCaptured = 1;
			int32 NumCaptured = 0;
			for (int32 Tick = 0; Tick < 120; ++Tick)
			{
				Fixture.Tick(1);
				const int64 Value = ReadLookup(Fixture.ClientContext.World, ClientProbe);
				Lowest = FMath::Min(Lowest, Value);
				bHeldOne = bHeldOne && Value == 1;
				for (uint64 FramesBack = 0; FramesBack <= LagFrames + 2; ++FramesBack)
				{
					int64 Captured = 1;
					if (ReadCapturedLookup(FramesBack, Captured))
					{
						++NumCaptured;
						LowestCaptured = FMath::Min(LowestCaptured, Captured);
					}
				}
			}
			TestTrue(FString::Printf(TEXT("the client's lookup var held the server's 1 for 120 frames (lowest read %lld)"), (long long)Lowest), bHeldOne);
#if WITH_CHAOS_VISUAL_DEBUGGER
			TestTrue(FString::Printf(TEXT("every capture of the lookup var in those frames, landed server state or prediction, read the server's 1 (lowest %lld over %d captures)"), (long long)LowestCaptured, NumCaptured), NumCaptured > 0 && LowestCaptured == 1);
#endif
			/** A faster client runs the heartbeat's handler more often than the server, so its var mispredicts every payload there; the count means something under the fixed tick alone. */
			if (!UCadenceSubsystem::IsVariableFrame(Fixture.ClientContext.World))
			{
				TestEqual(FString::Printf(TEXT("no opaque correction of the probe in those frames, the server's value being what the client predicts:%s"), *DescribeCorrections()), NumOpaqueCorrectionsFor(ClientProbe), 0);
			}
			TestEqual(TEXT("the server's lookup var is still 1"), ReadLookup(Fixture.ServerContext.World, ServerProbe), static_cast<int64>(1));
			TestTrue(TEXT("the heartbeat kept arriving"), ReadHeartbeat(Fixture.ClientContext.World, ClientProbe) > 0);
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
