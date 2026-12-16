// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsTimeoutProbe.h"

#include "Cadence/CadenceClientManager.h"
#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestWorlds.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "IVersePredictsModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/CString.h"
#include "Misc/ScopeExit.h"
#include "Net/ReplicatedMovementHandler.h"
#include "PhysicsReplicationEntityComponent.h"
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

/** A change a client's <predicts> code makes that the server never makes is taken back to the state the server is known to hold once it has gone unconfirmed for its time limit: in the history for a source a resim recomputes, at the head for one it plays back; state in sync is never touched. */
BEGIN_DEFINE_CADENCE_SPEC(FMispredictTimeoutTest, UE::Cadence::Tests::FWorldsSpecBase, "Cadence.SceneGraph.MispredictTimeout", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	/** Three replicated probe entities: the clock keeps a heartbeat var changing on the server, the silent and the moving one change only on the client when told to. */
	verse::entity* ServerClockEntity = nullptr;
	verse::entity* ServerSilentEntity = nullptr;
	verse::entity* ServerMoverEntity = nullptr;
	/** An entity no setup step moves: the client has heard at most the transform it spawned with. */
	verse::entity* ServerStillEntity = nullptr;
	verse::predicts_timeout_probe* ServerStill = nullptr;
	verse::predicts_timeout_probe* ClientStill = nullptr;
	verse::predicts_timeout_probe* ServerClock = nullptr;
	verse::predicts_timeout_probe* ServerSilent = nullptr;
	verse::predicts_timeout_probe* ServerMover = nullptr;
	verse::predicts_timeout_probe* ClientClock = nullptr;
	verse::predicts_timeout_probe* ClientSilent = nullptr;
	verse::predicts_timeout_probe* ClientMover = nullptr;

	/** Every correction the client's state cache reported since the worlds were set up. */
	TArray<FCadenceCorrectionReport> ClientCorrections;
	FDelegateHandle CorrectionHandle;

	/** A misprediction-timeout correction the client reported and the head it was judged at: the live slot is the one after that head. */
	struct FTimeoutLanding
	{
		const UObject* Object = nullptr;
		uint64 Landing = 0;
		uint64 Head = 0;
	};
	TArray<FTimeoutLanding> ClientTimeoutLandings;

	static constexpr int32 MaxSetupTicks = 300;
	/** Frames each side holds its packets back under Cadence. */
	static constexpr uint32 LagFrames = 4;
	/** How long the pass may take to judge a change unconfirmed: the source's lag and gap, the margin, and the clock's payload interval on top. */
	static constexpr int32 MaxCorrectionTicks = 150;
	/** Ticks a spec keeps a client-only change going past its first correction, to see the corrections that follow. */
	static constexpr int32 TicksPastFirstCorrection = 60;
	/** What the probe's MoveOnClient moves the entity by in every client run of its handler. */
	static constexpr double ProbeMoveCmPerRun = 10.0;
	/** Steps the offset-move case moves the client's network physics tick offset by: more than the server's next state is sent after the one the client took (the lag both ways plus a <predicts> send interval, about 6 steps), and well inside the history. */
	static constexpr int32 OffsetMoveSteps = 12;

	virtual bool SetUpWorlds() override
	{
		/** A source corrected by the time limit over and over is what these cases set up, and each such source warns of it once. */
		AddExpectedMessagePlain(TEXT("times in a row with no state received in between"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		Fixture.LagFrames = LagFrames;
		/** A spec that ran a fast client leaves its frame times on the fixture. */
		Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::Fixed);
		ServerClockEntity = nullptr;
		ServerSilentEntity = nullptr;
		ServerMoverEntity = nullptr;
		ServerStillEntity = nullptr;
		ServerStill = nullptr;
		ClientStill = nullptr;
		ServerClock = nullptr;
		ServerSilent = nullptr;
		ServerMover = nullptr;
		ClientClock = nullptr;
		ClientSilent = nullptr;
		ClientMover = nullptr;
		ClientCorrections.Reset();
		ClientTimeoutLandings.Reset();

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
		Fixture.CVars.SetInt(TEXT("cadence.StateCache.MispredictTimeout.Enable"), 1);
		/** CADENCE_TIMEOUT_DIAG in the environment: every arrival, misprediction-timeout correction, resim and render offset of every world in the log. */
		if (!FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_TIMEOUT_DIAG")).IsEmpty())
		{
			Fixture.CVars.SetInt(TEXT("cadence.Debug.LogStateCache"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Debug.LogGTResim"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Debug.LogRenderSmoothing"), 1);
		}

		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& TestWorld) { SetupNetTests.OnTestWorldCreated(TestWorld); };
		if (!Fixture.SetUp(*this, Options))
		{
			return false;
		}

		{
			/** Predicts reads GWorld to tell server from client, and the probes are server objects. */
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerClockEntity = CreateProbeEntity(ServerSim, ServerClock);
			ServerSilentEntity = CreateProbeEntity(ServerSim, ServerSilent);
			ServerMoverEntity = CreateProbeEntity(ServerSim, ServerMover);
			ServerStillEntity = CreateProbeEntity(ServerSim, ServerStill);
			if (!TestTrue(TEXT("Fixture setup: the four probe entities"), ServerClock != nullptr && ServerSilent != nullptr && ServerMover != nullptr && ServerStill != nullptr))
			{
				return false;
			}
		}
		/** The clock's heartbeat keeps real payloads arriving for one object: that is what dates the silence of the others. */
		CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true); });

		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %d ticks"), MaxSetupTicks), Fixture.TickUntilEngaged(MaxSetupTicks)))
		{
			return false;
		}

		CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
		{
			if (Fixture.ClientContext.World != nullptr && Report.World == Fixture.ClientContext.World)
			{
				ClientCorrections.Add(Report);
				if (Report.bTimeoutCorrected)
				{
					ClientTimeoutLandings.Add({ Report.Object, Report.LocalFrame, ClientFrame() });
				}
			}
		});

		/** Every entity must replicate, Predicts must deliver the handlers and the client must have run the clock's. */
		const bool bClientReady = Fixture.TickUntil([this]()
		{
			FindClientProbes();
			return ClientClock != nullptr && ClientSilent != nullptr && ClientMover != nullptr && ClientStill != nullptr && ReadHeartbeat(Fixture.ClientContext.World, ClientClock) > 0;
		}, MaxSetupTicks);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has the four probes and runs the clock's <predicts> handler within %d ticks"), MaxSetupTicks), bClientReady))
		{
			return false;
		}

		/** Past the first corrections after engaging, which reach back to the entities' first frames. */
		Fixture.Tick(60);
		/** Two real moves of the mover, the interval the judge needs before silence means anything, and the silent probe's first payload after tracking began: the real states a later silence is judged against. */
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerMover->NudgeServer(verse::FExecutionContext::GetActiveContext());
			ServerSilent->BumpServerOnly(verse::FExecutionContext::GetActiveContext());
		});
		Fixture.Tick(15);
		CallOn(Fixture.ServerContext.World, [this]() { ServerMover->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
		Fixture.Tick(15);
		ClientCorrections.Reset();
		ClientTimeoutLandings.Reset();
		return true;
	}

	/** Fails the test unless the cvar Name reads Value. */
	bool TestCVar(const TCHAR* Name, float Value)
	{
		const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		if (!TestNotNull(FString::Printf(TEXT("the cvar %s exists"), Name), CVar))
		{
			return false;
		}
		return TestEqual(FString::Printf(TEXT("%s as the test set it"), Name), CVar->GetFloat(), Value);
	}

	/** A replicated entity with a transform and nothing else: no <predicts> handler touches it, so no client tracks it until predicted code does. */
	static verse::entity* CreateBareEntity(verse::simulation_entity* ServerSim)
	{
		verse::entity* Entity = FEntityAutomationAccess::CreateEntity(ServerSim);
		if (Entity == nullptr)
		{
			return nullptr;
		}
		UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity);
		Entity->CreateComponentNative<verse::transform_component>();
		return Entity;
	}

	verse::entity* CreateProbeEntity(verse::simulation_entity* ServerSim, verse::predicts_timeout_probe*& OutProbe)
	{
		/** Replicated, so the client owns the probe object a replicated <predicts> handler's Self resolves to, and a transform the state cache tracks. */
		verse::entity* Entity = CreateBareEntity(ServerSim);
		if (Entity != nullptr)
		{
			OutProbe = Entity->CreateComponentNative<verse::predicts_timeout_probe>();
		}
		return Entity;
	}

	void FindClientProbes()
	{
		if (!Fixture.TestWorld.IsValid())
		{
			return;
		}
		auto Find = [this](verse::entity* ServerEntity) -> verse::predicts_timeout_probe*
		{
			verse::entity* ClientEntity = ServerEntity != nullptr ? Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerEntity, Fixture.ClientId)) : nullptr;
			return ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::predicts_timeout_probe>() : nullptr;
		};
		if (ClientClock == nullptr)
		{
			ClientClock = Find(ServerClockEntity);
		}
		if (ClientSilent == nullptr)
		{
			ClientSilent = Find(ServerSilentEntity);
		}
		if (ClientMover == nullptr)
		{
			ClientMover = Find(ServerMoverEntity);
		}
		if (ClientStill == nullptr)
		{
			ClientStill = Find(ServerStillEntity);
		}
	}

	/** Runs Call under World's GWorld and simulation entity scope, the way a spec reaches a probe's native-callable. */
	void CallOn(UWorld* World, TFunctionRef<void()> Call)
	{
		UE::Cadence::Tests::FScopedGWorld ScopedGWorld(World);
		verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(World, World->PersistentLevel);
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), Sim);
		Call();
	}

	int64 ReadClientOnly(UWorld* World, verse::predicts_timeout_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadClientOnly(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	/** Whether this stream's probe has the server-only var: where it has not, the helpers below do nothing and the case that needs the var is not defined. */
	template <typename ProbeType>
	static constexpr bool bProbeHasServerOnlyVar = requires(ProbeType* Probe) { Probe->BumpServerOnly(verse::FExecutionContext::GetActiveContext()); Probe->ReadServerOnly(verse::FExecutionContext::GetActiveContext()); };

	template <typename ProbeType>
	int64 ReadServerOnly(UWorld* World, ProbeType* Probe)
	{
		int64 Value = 0;
		if constexpr (bProbeHasServerOnlyVar<ProbeType>)
		{
			CallOn(World, [Probe, &Value]() { Value = Probe->ReadServerOnly(verse::FExecutionContext::GetActiveContext()).Get(0); });
		}
		return Value;
	}

	template <typename ProbeType>
	void BumpServerOnly(UWorld* World, ProbeType* Probe)
	{
		if constexpr (bProbeHasServerOnlyVar<ProbeType>)
		{
			CallOn(World, [Probe]() { Probe->BumpServerOnly(verse::FExecutionContext::GetActiveContext()); });
		}
	}

	int64 ReadHeartbeat(UWorld* World, verse::predicts_timeout_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadHeartbeat(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	int64 ReadMoveRunsLeft(UWorld* World, verse::predicts_timeout_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadMoveRunsLeft(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	static double EntityX(const verse::predicts_timeout_probe* Probe)
	{
		const verse::transform_component* Transform = Probe != nullptr && Probe->GetEntity() != nullptr ? Probe->GetEntity()->GetComponentByType<verse::transform_component>() : nullptr;
		return Transform != nullptr ? Transform->GetGlobalFTransform().GetLocation().X : 0.0;
	}

	static double EntityZ(const verse::predicts_timeout_probe* Probe)
	{
		const verse::transform_component* Transform = Probe != nullptr && Probe->GetEntity() != nullptr ? Probe->GetEntity()->GetComponentByType<verse::transform_component>() : nullptr;
		return Transform != nullptr ? Transform->GetGlobalFTransform().GetLocation().Z : 0.0;
	}

	int32 NumTimeoutCorrectionsFor(const UObject* Object) const
	{
		int32 Num = 0;
		for (const FCadenceCorrectionReport& Report : ClientCorrections)
		{
			Num += (Report.bTimeoutCorrected && (Object == nullptr || Report.Object == Object)) ? 1 : 0;
		}
		return Num;
	}

	/** The slot the first misprediction-timeout correction of Object landed at, Max when none did. */
	uint64 FirstTimeoutLandingFor(const UObject* Object) const
	{
		for (const FCadenceCorrectionReport& Report : ClientCorrections)
		{
			if (Report.bTimeoutCorrected && Report.Object == Object)
			{
				return Report.LocalFrame;
			}
		}
		return TNumericLimits<uint64>::Max();
	}
	/** The frames the landing resimulated, which re-run the client's handler: from the landing to the head the correction was judged at. */
	static uint64 ResimulatedFrames(uint64 CorrectionHead, uint64 Landing)
	{
		return (CorrectionHead != TNumericLimits<uint64>::Max() && Landing != TNumericLimits<uint64>::Max() && CorrectionHead > Landing) ? CorrectionHead - Landing : 0;
	}
	uint64 ClientFrame() const
	{
		return UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
	}

	TArray<FTimeoutLanding> TimeoutLandingsFor(const UObject* Object) const
	{
		return ClientTimeoutLandings.FilterByPredicate([Object](const FTimeoutLanding& Landing) { return Landing.Object == Object; });
	}

	/** The slot each state the server sent for Object landed in, in the order the client's state cache reported them, from report FirstReport on: a misprediction-timeout correction is not one. */
	TArray<uint64> ReceivedOpaqueLandingsFor(const UObject* Object, int32 FirstReport) const
	{
		TArray<uint64> Landings;
		for (int32 Index = FirstReport; Index < ClientCorrections.Num(); ++Index)
		{
			const FCadenceCorrectionReport& Report = ClientCorrections[Index];
			if (Report.Object == Object && Report.bOpaque && !Report.bTimeoutCorrected)
			{
				Landings.Add(Report.LocalFrame);
			}
		}
		return Landings;
	}

	/** The slot each transform the server sent for Object landed in, in the order the client's state cache reported them, from report FirstReport on: a dropped arrival and a misprediction-timeout correction are not one. */
	TArray<uint64> ReceivedTransformLandingsFor(const UObject* Object, int32 FirstReport) const
	{
		TArray<uint64> Landings;
		for (int32 Index = FirstReport; Index < ClientCorrections.Num(); ++Index)
		{
			const FCadenceCorrectionReport& Report = ClientCorrections[Index];
			if (Report.Object == Object && !Report.bOpaque && !Report.bTimeoutCorrected && Report.Dropped == ECadenceDroppedArrival::None)
			{
				Landings.Add(Report.LocalFrame);
			}
		}
		return Landings;
	}

	/** Corrections that landed past the head they were judged at: in the live slot, which the drive restores into the object with nothing to resim. */
	static int32 NumLiveLandings(TConstArrayView<FTimeoutLanding> Landings)
	{
		int32 Num = 0;
		for (const FTimeoutLanding& Landing : Landings)
		{
			Num += (Landing.Landing > Landing.Head) ? 1 : 0;
		}
		return Num;
	}

	static FString DescribeLandings(TConstArrayView<FTimeoutLanding> Landings)
	{
		FString Text;
		for (int32 Index = 0; Index < Landings.Num() && Index < 16; ++Index)
		{
			Text += FString::Printf(TEXT(" [lf=%llu head=%llu]"), static_cast<unsigned long long>(Landings[Index].Landing), static_cast<unsigned long long>(Landings[Index].Head));
		}
		return Text;
	}

	/** The frames between the head a correction was judged at and the capture it landed in, the most of any: what its resim ran, less one. */
	static uint64 DeepestLanding(TConstArrayView<FTimeoutLanding> Landings)
	{
		uint64 Deepest = 0;
		for (const FTimeoutLanding& Landing : Landings)
		{
			Deepest = (Landing.Head > Landing.Landing) ? FMath::Max(Deepest, Landing.Head - Landing.Landing) : Deepest;
		}
		return Deepest;
	}

	/** The most frames between the heads of two corrections in a row: how long a change the client keeps making stood before the next correction. */
	static uint64 LongestGap(TConstArrayView<FTimeoutLanding> Landings)
	{
		uint64 Longest = 0;
		for (int32 Index = 1; Index < Landings.Num(); ++Index)
		{
			Longest = FMath::Max(Longest, Landings[Index].Head - Landings[Index - 1].Head);
		}
		return Longest;
	}

	/** An entity's simulated and drawn place along X against the server's copy, sampled at the end of client frames. */
	struct FPlaceTrace
	{
		double SimFarthest = 0.0;
		double SimEnd = 0.0;
		double DrawnEnd = 0.0;
		/** The largest step the drawn place took between two samples: a correction that shows at once is one such step. */
		double DrawnMaxStep = 0.0;
		double OffsetMax = 0.0;
		double PrevDrawn = 0.0;
		bool bHasPrev = false;
	};

	/** What is left of the translation of the render offset Object's source shows, zero when none fades; the probe entities follow the simulation entity at the origin, so their own space is the world's. */
	static FVector FadingOffset(const UCadenceStateCacheSubsystem& StateCache, const UObject* Object)
	{
		FVector Translation = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		FVector Scale = FVector::OneVector;
		StateCache.GetVisualOffset(Object, Translation, Rotation, Scale);
		return Translation;
	}

	static void SamplePlace(FPlaceTrace& Trace, const UCadenceStateCacheSubsystem& StateCache, const verse::predicts_timeout_probe* ClientProbe, double ServerX)
	{
		const FVector Offset = FadingOffset(StateCache, ClientProbe->GetEntity()->GetComponentByType<verse::transform_component>());
		const double Sim = EntityX(ClientProbe) - ServerX;
		const double Drawn = Sim + Offset.X;
		Trace.DrawnMaxStep = Trace.bHasPrev ? FMath::Max(Trace.DrawnMaxStep, FMath::Abs(Drawn - Trace.PrevDrawn)) : 0.0;
		Trace.SimFarthest = FMath::Max(Trace.SimFarthest, FMath::Abs(Sim));
		Trace.SimEnd = Sim;
		Trace.DrawnEnd = Drawn;
		Trace.OffsetMax = FMath::Max(Trace.OffsetMax, Offset.Size());
		Trace.PrevDrawn = Drawn;
		Trace.bHasPrev = true;
	}

	/** The server switches the client's move on, and off again once it shows: the frames in between move the entity in any resim, and nothing moves it after. Ticks until the entity has stood still for three ticks and returns how far from the server's copy it then stands. */
	double MakeMoveThatEnds(verse::predicts_timeout_probe* ServerProbe, const verse::predicts_timeout_probe* ClientProbe, double ServerX)
	{
		CallOn(Fixture.ServerContext.World, [ServerProbe]() { ServerProbe->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
		Fixture.TickUntil([ClientProbe, ServerX]() { return EntityX(ClientProbe) - ServerX > 25.0; }, 120);
		CallOn(Fixture.ServerContext.World, [ServerProbe]() { ServerProbe->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), false); });
		int32 TicksStill = 0;
		double StillAt = EntityX(ClientProbe) - ServerX;
		Fixture.TickUntil([ClientProbe, ServerX, &TicksStill, &StillAt]()
		{
			const double Now = EntityX(ClientProbe) - ServerX;
			TicksStill = FMath::IsNearlyEqual(Now, StillAt, 0.01) ? TicksStill + 1 : 0;
			StillAt = Now;
			return TicksStill >= 3;
		}, 60);
		return StillAt;
	}

	/** Ticks until TicksPastFirstCorrection ticks have passed since the first misprediction-timeout correction of Object in ClientTimeoutLandings, or MaxCorrectionTicks pass with none. */
	void TickPastFirstCorrectionOf(const UObject* Object)
	{
		int32 TicksPastFirst = 0;
		Fixture.TickUntil([this, Object, &TicksPastFirst]()
		{
			TicksPastFirst += ClientTimeoutLandings.ContainsByPredicate([Object](const FTimeoutLanding& Landing) { return Landing.Object == Object; }) ? 1 : 0;
			return TicksPastFirst >= TicksPastFirstCorrection;
		}, MaxCorrectionTicks + TicksPastFirstCorrection);
	}
	/** A server silent for longer than the history is heard again with states older than every capture, with resims too old to run, and over a connection whose packet history starts over: each is warned of, and none is a finding of the spec that made the silence. */
	/** The engine drops a packet when FRand() * 100 < PktLoss, and FRand() is 1 once in 32768 draws: at 100 that packet gets through. Seeded so the draws of one silence never are; CADENCE_TIMEOUT_SILENCE_SEED names another seed. */
	void SilenceServer()
	{
		static constexpr int32 SeedWithNoFullDraw = -5675;
		const FString SeedOverride = FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_TIMEOUT_SILENCE_SEED"));
		FMath::RandInit(SeedOverride.IsEmpty() ? SeedWithNoFullDraw : FCString::Atoi(*SeedOverride));
		Fixture.ServerDropChance = 1.0f;
	}
	void ExpectWarningsOfALongSilence()
	{
		AddExpectedMessagePlain(TEXT("the oldest capture held"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("the oldest the state rings can restore"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("FNetPacketNotify::Reset SequenceHistory"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	}

	FString DescribeCorrections() const
	{
		FString Text;
		for (const FCadenceCorrectionReport& Report : ClientCorrections)
		{
			Text += FString::Printf(TEXT(" [lf=%llu %s %s%s pos=%.1f]"), (unsigned long long)Report.LocalFrame, *GetNameSafe(Report.Object), Report.bOpaque ? TEXT("opaque") : TEXT("summary"), Report.bTimeoutCorrected ? TEXT(" timed out") : TEXT(""), Report.PosErrCm);
		}
		return Text;
	}

	void TearDownWorlds()
	{
		UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
		CorrectionHandle.Reset();
		/** Shutting the worlds down cancels the probes' subscriptions outside a server GWorld scope, which Predicts ensures on (see PredictsInputDispatchTest). */
		FEnsureScope IgnoreTeardownUnregisterEnsure([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		ServerClockEntity = nullptr;
		ServerSilentEntity = nullptr;
		ServerMoverEntity = nullptr;
		ServerStillEntity = nullptr;
		ServerStill = nullptr;
		ClientStill = nullptr;
		ServerClock = nullptr;
		ServerSilent = nullptr;
		ServerMover = nullptr;
		ClientClock = nullptr;
		ClientSilent = nullptr;
		ClientMover = nullptr;
		Fixture.TearDown();
		/** Predicts keeps per-client state with no per-world cleanup, so drop it or the destroyed test worlds leak. */
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

END_DEFINE_CADENCE_SPEC(FMispredictTimeoutTest)

void FMispredictTimeoutTest::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		It("state that stays in sync is never corrected", [this]()
		{
			Fixture.Tick(120);
			TestEqual(FString::Printf(TEXT("no misprediction-timeout correction in 120 frames of silence that agrees with the server:%s"), *DescribeCorrections()), NumTimeoutCorrectionsFor(nullptr), 0);
			TestTrue(TEXT("the clock's heartbeat kept arriving"), ReadHeartbeat(Fixture.ClientContext.World, ClientClock) > 0);
		});

		It("a var only the client changes is corrected once its change goes unconfirmed", [this]()
		{
			CallOn(Fixture.ServerContext.World, [this]() { ServerSilent->SetBumpOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			const bool bBumped = Fixture.TickUntil([this]() { return ReadClientOnly(Fixture.ClientContext.World, ClientSilent) > 0; }, 120);
			if (!TestTrue(TEXT("the client's handler bumped the var the server never changes within 120 frames"), bBumped))
			{
				return;
			}
			ClientCorrections.Reset();

			/** The correction restores the var and the client's runs bump it again, one per frame the landing resimulated and the next, so the restore shows as the value falling back under what it had climbed to. */
			int64 Lowest = ReadClientOnly(Fixture.ClientContext.World, ClientSilent);
			int64 Highest = Lowest;
			uint64 CorrectionHead = TNumericLimits<uint64>::Max();
			const bool bCorrected = Fixture.TickUntil([this, &Lowest, &Highest, &CorrectionHead]()
			{
				const int64 Value = ReadClientOnly(Fixture.ClientContext.World, ClientSilent);
				Highest = FMath::Max(Highest, Value);
				Lowest = NumTimeoutCorrectionsFor(ClientSilent) > 0 ? FMath::Min(Lowest, Value) : Value;
				if (CorrectionHead == TNumericLimits<uint64>::Max() && NumTimeoutCorrectionsFor(ClientSilent) > 0)
				{
					CorrectionHead = ClientFrame();
				}
				return NumTimeoutCorrectionsFor(ClientSilent) > 0;
			}, MaxCorrectionTicks);
			TestTrue(FString::Printf(TEXT("the silent probe's var was corrected by the misprediction timeout within %d frames:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected);
			Fixture.Tick(2);
			Lowest = FMath::Min(Lowest, ReadClientOnly(Fixture.ClientContext.World, ClientSilent));
			const uint64 Resimulated = ResimulatedFrames(CorrectionHead, FirstTimeoutLandingFor(ClientSilent));
			/** With the FromClientState alignment the handler runs once more: in the part of the frame that follows the instant the corrected state takes its place at. */
			const int64 BumpsAllowed = static_cast<int64>(Resimulated) + 1 + (UE::Cadence::Tests::IsAlignmentFromClientState() ? 1 : 0);
			TestTrue(FString::Printf(TEXT("the var had climbed to %lld before the correction and fell back to %lld, the server's 0 plus a bump per frame the landing resimulated and the next (%lld at most)"), (long long)Highest, (long long)Lowest, (long long)BumpsAllowed), Highest >= 3 && Lowest <= BumpsAllowed && Lowest < Highest);
			TestEqual(FString::Printf(TEXT("the clock, whose payloads keep arriving, was never timed out:%s"), *DescribeCorrections()), NumTimeoutCorrectionsFor(ClientClock), 0);
			TestEqual(TEXT("the server's copy of the var never changed"), ReadClientOnly(Fixture.ServerContext.World, ServerSilent), (int64)0);
		});

		It("a var only the client changes is corrected while the server keeps changing a var of the object that no cache records", [this]()
		{
			/** Every tick the server appends to the probe's array var: payloads keep arriving for the object and none of them holds the var the client mispredicts, so none says anything about it. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerSilent->SetBumpOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			auto AppendOnServer = [this]() { CallOn(Fixture.ServerContext.World, [this]() { ServerSilent->AppendServerLog(verse::FExecutionContext::GetActiveContext()); }); };
			const bool bBumped = Fixture.TickUntil([this, &AppendOnServer]() { AppendOnServer(); return ReadClientOnly(Fixture.ClientContext.World, ClientSilent) > 0; }, 120);
			if (!TestTrue(TEXT("the client's handler bumped the var the server never changes within 120 frames"), bBumped))
			{
				return;
			}
			ClientCorrections.Reset();
			int64 Highest = ReadClientOnly(Fixture.ClientContext.World, ClientSilent);
			const bool bCorrected = Fixture.TickUntil([this, &AppendOnServer, &Highest]()
			{
				AppendOnServer();
				Highest = FMath::Max(Highest, ReadClientOnly(Fixture.ClientContext.World, ClientSilent));
				return NumTimeoutCorrectionsFor(ClientSilent) > 0;
			}, MaxCorrectionTicks);
			AddInfo(FString::Printf(TEXT("TIMEOUT|var beside an unrecorded var|climbed to %lld, %d correction(s) in %d ticks"), (long long)Highest, NumTimeoutCorrectionsFor(ClientSilent), MaxCorrectionTicks));
			TestTrue(FString::Printf(TEXT("the silent probe's var was corrected by the misprediction timeout within %d frames while the server's array var kept changing:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected);
			TestEqual(TEXT("the server's copy of the var never changed"), ReadClientOnly(Fixture.ServerContext.World, ServerSilent), (int64)0);
		});

		It("a move only the client makes is corrected once its change goes unconfirmed", [this]()
		{
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform));
			/** The clock's transform must keep arriving: it is what dates the mover's silence. */
			const UObject* ClientClockTransform = ClientClock->GetEntity()->GetComponentByType<verse::transform_component>();
			const double ServerClockZBefore = EntityZ(ServerClock);
			const double ClientClockZBefore = EntityZ(ClientClock);
			/** Slots the client holds a received (not timed out) summary of the clock's transform in: the arrivals that date the mover's silence. */
			TSet<uint64> ClockSummaryFrames;
			Fixture.TickUntil([this, ClientStateCache, ClientClockTransform, &ClockSummaryFrames]()
			{
				const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
				for (uint64 Frame = (Head > 40) ? Head - 40 : 0; Frame <= Head; ++Frame)
				{
					FCadenceAuthoritativeSlot Slot;
					if (ClientStateCache != nullptr && ClientStateCache->ReadAuthoritativeSlot(ClientClockTransform, Frame, Slot) && Slot.bSummaryAuthoritative && !Slot.bTimeoutCorrected)
					{
						ClockSummaryFrames.Add(Frame);
					}
				}
				return false;
			}, 30);
			AddInfo(FString::Printf(TEXT("TIMEOUT|clock|server Z %.1f -> %.1f, client Z %.1f -> %.1f over 30 frames, received summaries in %d slots"), ServerClockZBefore, EntityZ(ServerClock), ClientClockZBefore, EntityZ(ClientClock), ClockSummaryFrames.Num()));
			TestTrue(TEXT("the clock's entity moves on the server"), EntityZ(ServerClock) > ServerClockZBefore + 5.0);
			TestTrue(TEXT("the client tracks the clock's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientClockTransform));
			TestTrue(TEXT("the client receives the clock's transform as stamped states"), ClockSummaryFrames.Num() > 0);
			ClientCorrections.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			FString Trajectory;
			const uint64 MoveStartFrame = ClientFrame();
			const bool bMoved = Fixture.TickUntil([this, ServerX, &Trajectory]()
			{
				Trajectory += FString::Printf(TEXT(" %.0f"), EntityX(ClientMover) - ServerX);
				return EntityX(ClientMover) - ServerX > 30.0;
			}, 120);
			AddInfo(FString::Printf(TEXT("TIMEOUT|mover|client X minus server X per frame until it moved 30 cm:%s"), *Trajectory));
			if (!TestTrue(TEXT("the client's handler moved the entity the server never moves within 120 frames"), bMoved))
			{
				return;
			}
			const double DriftPerFrame = (EntityX(ClientMover) - ServerX) / static_cast<double>(FMath::Max<uint64>(ClientFrame() - MoveStartFrame, 1));
			ClientCorrections.Reset();

			/** The nearest the entity comes back, counted from the first misprediction-timeout correction on: the samples before it only drift away. */
			double Nearest = TNumericLimits<double>::Max();
			uint64 CorrectionHead = TNumericLimits<uint64>::Max();
			Trajectory.Reset();
			const bool bCorrected = Fixture.TickUntil([this, ServerX, ClientTransform, &Nearest, &Trajectory, &CorrectionHead]()
			{
				if (Trajectory.Len() < 400)
				{
					Trajectory += FString::Printf(TEXT(" %.0f"), EntityX(ClientMover) - ServerX);
				}
				if (NumTimeoutCorrectionsFor(ClientTransform) > 0)
				{
					if (CorrectionHead == TNumericLimits<uint64>::Max())
					{
						CorrectionHead = ClientFrame();
					}
					Nearest = FMath::Min(Nearest, FMath::Abs(EntityX(ClientMover) - ServerX));
				}
				return NumTimeoutCorrectionsFor(ClientTransform) > 0;
			}, MaxCorrectionTicks);
			AddInfo(FString::Printf(TEXT("TIMEOUT|mover|client X minus server X per frame afterwards:%s"), *Trajectory));
			TestTrue(FString::Printf(TEXT("the mover's transform was corrected by the misprediction timeout within %d frames:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected);
			Fixture.Tick(2);
			Nearest = FMath::Min(Nearest, FMath::Abs(EntityX(ClientMover) - ServerX));
			/** The landing resims the frames from the newest capture the server is known past, and the client's handler moves the entity again over them. */
			const uint64 Resimulated = ResimulatedFrames(CorrectionHead, FirstTimeoutLandingFor(ClientTransform));
			const double Allowed = 12.0 + DriftPerFrame * static_cast<double>(Resimulated + 1);
			TestTrue(FString::Printf(TEXT("the entity went back to within %.1f cm of the server's position at least once (nearest %.1f cm; %.1f cm per frame over the frames the landing resimulated, plus 12)"), Allowed, Nearest, DriftPerFrame), Nearest < Allowed);
			TestTrue(FString::Printf(TEXT("the server's copy never moved (%.1f -> %.1f)"), ServerX, EntityX(ServerMover)), FMath::IsNearlyEqual(EntityX(ServerMover), ServerX, 0.01));
		});

		auto RunSilentVar = [this](TFunction<void()> OnceTheClientBumped = nullptr)
		{
			/**
			 * The clock falls silent too, so no field arrives to date the silence.
			 * The server's own frames have to: its empty payloads or its manager's progress, the input heartbeat, the tick offset ack.
			 */
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			Fixture.Tick(30);
			const int64 ClockBefore = ReadHeartbeat(Fixture.ClientContext.World, ClientClock);
			CallOn(Fixture.ServerContext.World, [this]() { ServerSilent->SetBumpOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			const bool bBumped = Fixture.TickUntil([this]() { return ReadClientOnly(Fixture.ClientContext.World, ClientSilent) > 0; }, 120);
			if (!TestTrue(TEXT("the client's handler bumped the var the server never changes within 120 frames"), bBumped))
			{
				return;
			}
			if (OnceTheClientBumped)
			{
				OnceTheClientBumped();
			}
			const UCadenceSubsystem* ClientDriver = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			const uint64 ResimFramesBefore = ClientDriver ? ClientDriver->GetDriverStats().TotalGTResimFrames : 0;
			ClientCorrections.Reset();

			/** The restore shows as the value falling back under what it had climbed to, as above. */
			int64 Lowest = ReadClientOnly(Fixture.ClientContext.World, ClientSilent);
			int64 Highest = Lowest;
			uint64 CorrectionHead = TNumericLimits<uint64>::Max();
			const bool bCorrected = Fixture.TickUntil([this, &Lowest, &Highest, &CorrectionHead]()
			{
				const int64 Value = ReadClientOnly(Fixture.ClientContext.World, ClientSilent);
				Highest = FMath::Max(Highest, Value);
				Lowest = NumTimeoutCorrectionsFor(ClientSilent) > 0 ? FMath::Min(Lowest, Value) : Value;
				if (CorrectionHead == TNumericLimits<uint64>::Max() && NumTimeoutCorrectionsFor(ClientSilent) > 0)
				{
					CorrectionHead = ClientFrame();
				}
				return NumTimeoutCorrectionsFor(ClientSilent) > 0;
			}, MaxCorrectionTicks);
			TestTrue(FString::Printf(TEXT("the silent probe's var was corrected by the misprediction timeout within %d frames with no payload arriving for anything:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected);
			Fixture.Tick(2);
			Lowest = FMath::Min(Lowest, ReadClientOnly(Fixture.ClientContext.World, ClientSilent));
			/** The resim from the landing re-runs a bump per frame after it and the next. */
			const uint64 Resimulated = ResimulatedFrames(CorrectionHead, FirstTimeoutLandingFor(ClientSilent));
			const int64 BumpsAllowed = static_cast<int64>(Resimulated) + 1;
			TestTrue(FString::Printf(TEXT("the var had climbed to %lld before the correction and fell back to %lld, the server's 0 plus a bump per frame the landing resimulated and the next (%lld at most)"), (long long)Highest, (long long)Lowest, (long long)BumpsAllowed), Highest >= 3 && Lowest <= BumpsAllowed && Lowest < Highest);
			TestEqual(TEXT("the clock stayed silent"), ReadHeartbeat(Fixture.ClientContext.World, ClientClock), ClockBefore);
			TestEqual(TEXT("the server's copy of the var never changed"), ReadClientOnly(Fixture.ServerContext.World, ServerSilent), (int64)0);
			const uint64 ResimFrames = ClientDriver ? ClientDriver->GetDriverStats().TotalGTResimFrames : 0;
			TestTrue(FString::Printf(TEXT("the misprediction-timeout correction resimulated from the newest capture the server is known past (%llu frame(s) resimulated)"), static_cast<unsigned long long>(ResimFrames - ResimFramesBefore)), ResimFrames > ResimFramesBefore);
			TestTrue(TEXT("the misprediction-timeout correction landed in the history, at or before the head it was judged at"), FirstTimeoutLandingFor(ClientSilent) <= CorrectionHead);
			{
				/** The heard clock must trail the server, never lead it: a stamp mistaken for a step or a step not yet run would both show here. */
				const UCadenceSubsystem* ServerCadence = Fixture.ServerContext.World->GetSubsystem<UCadenceSubsystem>();
				const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
				uint64 ServerProgress = ServerCadence ? ServerCadence->GetCadenceFrameNumber() : 0;
				if (ServerCadence != nullptr && UCadenceSubsystem::IsVariableFrame(Fixture.ServerContext.World))
				{
					int64 Step = 0;
					double Fraction = 0.0;
					UCadenceSubsystem::DecodeStamp(static_cast<int64>(ServerCadence->GetPhysicsStateFrame()), Step, Fraction);
					ServerProgress = static_cast<uint64>(FMath::Max<int64>(Step, 0));
				}
				const uint64 Heard = ClientCadence ? ClientCadence->GetNewestServerFrameHeard() : TNumericLimits<uint64>::Max();
				TestTrue(FString::Printf(TEXT("the client's heard server frame (%llu) trails the server's progress (%llu) by less than 90 frames"), static_cast<unsigned long long>(Heard), static_cast<unsigned long long>(ServerProgress)), Heard != TNumericLimits<uint64>::Max() && Heard <= ServerProgress && Heard + 90 >= ServerProgress);
			}
		};
		It("a var only the client changes is corrected while the server sends nothing at all", [this, RunSilentVar]()
		{
			RunSilentVar();
		});
		It("a var only the client changes is corrected while the server sends nothing at all and no input reaches the proxies", [this, RunSilentVar]()
		{
			/** No input heartbeat either, and the variable frame has no dilation ack: only the frames of its empty payloads date the silence. */
			Fixture.CVars.SetInt(TEXT("cadence.Input.ReplicateToSimProxies"), 0);
			RunSilentVar();
		});
		It("silence dated by payload frames", [this, RunSilentVar]()
		{
			/** No replicated progress, no input heartbeat and no dilation ack: only a payload's server frame says the server ran on. */
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 1);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.EmptyPayloadAfterSeconds"), 0);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Progress.PublishIntervalTime"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Input.ReplicateToSimProxies"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0);
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 1) || !TestCVar(TEXT("Verse.Predicts.EmptyPayloadAfterSeconds"), 0)
				|| !TestCVar(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 0) || !TestCVar(TEXT("cadence.Progress.PublishIntervalTime"), 0)
				|| !TestCVar(TEXT("cadence.Input.ReplicateToSimProxies"), 0) || !TestCVar(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0))
			{
				return;
			}
			RunSilentVar();
		});
		It("no heard frame while disengaged", [this]()
		{
			UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			ENTITY_TEST_NOT_NULL(TEXT("the client's Cadence subsystem"), ClientCadence);
			/** A payload's frame is read with the frame model Cadence engaged with, so one that arrives while Cadence doesn't run is not heard. */
			ClientCadence->Disengage();
			if (!TestFalse(TEXT("Cadence runs in the client world after Disengage"), UCadenceSubsystem::IsRunning(Fixture.ClientContext.World)))
			{
				return;
			}
			const uint64 PayloadFrame = static_cast<uint64>(UCadenceSubsystem::EncodeStamp(1000, 0.5));
			IVersePredictsModule::ClientOnPayloadReceived.Broadcast(Fixture.ClientContext.World, PayloadFrame);
			const uint64 Heard = ClientCadence->GetNewestServerFrameHeard();
			TestTrue(FString::Printf(TEXT("a payload frame that reached a world where Cadence does not run was heard as server frame %llu"), static_cast<unsigned long long>(Heard)), Heard == TNumericLimits<uint64>::Max());
		});
		It("silence dated by replicated progress", [this, RunSilentVar]()
		{
			/** No empty payload, no input heartbeat and no dilation ack: the manager's replicated progress is all that dates the silence. */
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Progress.PublishIntervalTime"), 100);
			Fixture.CVars.SetInt(TEXT("cadence.Input.ReplicateToSimProxies"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0);
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 0) || !TestCVar(TEXT("cadence.Progress.PublishIntervalTime"), 100)
				|| !TestCVar(TEXT("cadence.Input.ReplicateToSimProxies"), 0) || !TestCVar(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0))
			{
				return;
			}
			RunSilentVar();
		});
		It("silence dated while no payload goes", [this, RunSilentVar]()
		{
			/** Payloads carry the server's progress until the passes stop: from then on only the manager's replicated progress dates the silence. */
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 1);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.EmptyPayloadAfterSeconds"), 0);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Progress.PublishIntervalTime"), 100);
			Fixture.CVars.SetInt(TEXT("cadence.Input.ReplicateToSimProxies"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0);
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 1) || !TestCVar(TEXT("Verse.Predicts.EmptyPayloadAfterSeconds"), 0)
				|| !TestCVar(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 0) || !TestCVar(TEXT("cadence.Progress.PublishIntervalTime"), 100)
				|| !TestCVar(TEXT("cadence.Input.ReplicateToSimProxies"), 0) || !TestCVar(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0))
			{
				return;
			}
			RunSilentVar([this]()
			{
				/**
				 * The pass already queued still runs and queues the next one an hour away.
				 * No payload goes from then on, as for a client between its login and its first payload.
				 */
				Fixture.CVars.SetInt(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 3600);
				TestCVar(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 3600);
			});
		});
		It("progress carried only while payloads go", [this]()
		{
			/** CadenceSceneGraph's answer to a server manager, asked here the way a manager asks it. */
			static constexpr double WithinSeconds = 0.5;
			/** More frames than WithinSeconds holds, so a payload sent before them is older than it. */
			static constexpr int32 TicksPastWithin = 60;
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 1);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.EmptyPayloadAfterSeconds"), 0);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 0);
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 1) || !TestCVar(TEXT("Verse.Predicts.EmptyPayloadAfterSeconds"), 0)
				|| !TestCVar(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 0))
			{
				return;
			}
			const FCadenceProgressCarried& ProgressCarried = ACadenceClientManager::OnQueryProgressCarried();
			if (!TestTrue(TEXT("CadenceSceneGraph bound the query of the Cadence managers"), ProgressCarried.IsBound()))
			{
				return;
			}
			TArray<APlayerController*> Controllers;
			for (FConstPlayerControllerIterator Controller = Fixture.ServerContext.World->GetPlayerControllerIterator(); Controller; ++Controller)
			{
				if (APlayerController* Player = Controller->Get())
				{
					Controllers.Add(Player);
				}
			}
			if (!TestTrue(TEXT("the server holds a player controller for the client"), !Controllers.IsEmpty()))
			{
				return;
			}
			const auto SentPayload = [&Controllers]()
			{
				return Controllers.ContainsByPredicate([](const APlayerController* Player) { return VersePredicts().ServerSentPayloadWithin(*Player, WithinSeconds); });
			};

			Fixture.Tick(10);
			TestTrue(TEXT("a payload on every pass carries the server's progress"), ProgressCarried.Execute(Controllers, WithinSeconds));

			/** With the cvar off a payload still goes when it holds data, the clock's heartbeat here, and the manager publishes all the same. */
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 0);
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 0))
			{
				return;
			}
			Fixture.Tick(TicksPastWithin);
			TestTrue(TEXT("the clock's payloads still go with the cvar off"), SentPayload());
			TestFalse(TEXT("payloads carry the server's progress for the manager with the cvar off"), ProgressCarried.Execute(Controllers, WithinSeconds));

			/** No pass, so no payload, as for a client between its login and its first payload. */
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 1);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 3600);
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 1) || !TestCVar(TEXT("Verse.Predicts.ReplicationDelaySeconds"), 3600))
			{
				return;
			}
			Fixture.Tick(TicksPastWithin);
			TestFalse(TEXT("a payload went to the client in the last half second, with no pass running"), SentPayload());
			TestFalse(TEXT("the server's progress is carried with no payload going"), ProgressCarried.Execute(Controllers, WithinSeconds));
		});

		It("a move only the client makes is corrected while the server sends nothing at all", [this]()
		{
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			Fixture.Tick(30);
			const double ServerX = EntityX(ServerMover);
			const double ServerClockZ = EntityZ(ServerClock);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceSubsystem* ClientDriver = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			ClientCorrections.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			const uint64 MoveStartFrame = ClientFrame();
			const bool bMoved = Fixture.TickUntil([this, ServerX]() { return EntityX(ClientMover) - ServerX > 30.0; }, 120);
			if (!TestTrue(TEXT("the client's handler moved the entity the server never moves within 120 frames"), bMoved))
			{
				return;
			}
			const double DriftPerFrame = (EntityX(ClientMover) - ServerX) / static_cast<double>(FMath::Max<uint64>(ClientFrame() - MoveStartFrame, 1));
			/** Sampled once the move is under way, so only the correction's resim counts. */
			const uint64 ResimFramesBefore = ClientDriver ? ClientDriver->GetDriverStats().TotalGTResimFrames : 0;
			ClientCorrections.Reset();

			/** The nearest the entity comes back, counted from the first misprediction-timeout correction on: the samples before it only drift away. */
			double Nearest = TNumericLimits<double>::Max();
			uint64 CorrectionHead = TNumericLimits<uint64>::Max();
			const bool bCorrected = Fixture.TickUntil([this, ServerX, ClientTransform, &Nearest, &CorrectionHead]()
			{
				if (NumTimeoutCorrectionsFor(ClientTransform) > 0)
				{
					if (CorrectionHead == TNumericLimits<uint64>::Max())
					{
						CorrectionHead = ClientFrame();
					}
					Nearest = FMath::Min(Nearest, FMath::Abs(EntityX(ClientMover) - ServerX));
				}
				return NumTimeoutCorrectionsFor(ClientTransform) > 0;
			}, MaxCorrectionTicks);
			TestTrue(FString::Printf(TEXT("the mover's transform was corrected by the misprediction timeout within %d frames with no state arriving for anything:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected);
			Fixture.Tick(2);
			Nearest = FMath::Min(Nearest, FMath::Abs(EntityX(ClientMover) - ServerX));
			const uint64 Resimulated = ResimulatedFrames(CorrectionHead, FirstTimeoutLandingFor(ClientTransform));
			const double Allowed = 12.0 + DriftPerFrame * static_cast<double>(Resimulated + 1);
			TestTrue(FString::Printf(TEXT("the entity went back to within %.1f cm of the server's position at least once (nearest %.1f cm; %.1f cm per frame over the frames the landing resimulated, plus 12)"), Allowed, Nearest, DriftPerFrame), Nearest < Allowed);
			TestTrue(FString::Printf(TEXT("the server's copy never moved (%.1f -> %.1f)"), ServerX, EntityX(ServerMover)), FMath::IsNearlyEqual(EntityX(ServerMover), ServerX, 0.01));
			TestTrue(FString::Printf(TEXT("the clock's entity stayed still on the server (%.1f -> %.1f)"), ServerClockZ, EntityZ(ServerClock)), FMath::IsNearlyEqual(EntityZ(ServerClock), ServerClockZ, 0.01));
			const uint64 ResimFrames = ClientDriver ? ClientDriver->GetDriverStats().TotalGTResimFrames : 0;
			TestTrue(FString::Printf(TEXT("the misprediction-timeout correction resimulated the frame it landed at the start of (%llu frame(s) resimulated)"), static_cast<unsigned long long>(ResimFrames - ResimFramesBefore)), ResimFrames > ResimFramesBefore);
			TestTrue(TEXT("the misprediction-timeout correction landed in the history, at or before the head it was judged at"), FirstTimeoutLandingFor(ClientTransform) <= CorrectionHead);
		});

		It("a move only the client makes is corrected while the server's progress reaches the client 0.4 s behind its states, under a time limit longer than the history", [this]()
		{
			/** Nothing but the server's progress dates the silence, and the test delivers it in place of every route that carries it, 0.4 s of server time late: the server is then known that far behind the head on every frame. */
			static constexpr double LateSeconds = 0.4;
			Fixture.CVars.SetInt(TEXT("cadence.Input.ReplicateToSimProxies"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Progress.PublishIntervalTime"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 0);
			Fixture.CVars.SetString(TEXT("cadence.StateCache.MispredictTimeout.MinGapMs"), TEXT("2000"));
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 0))
			{
				return;
			}
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			TArray<TPair<double, uint64>> Produced;
			int32 NextToDeliver = 0;
			uint64 LastDelivered = TNumericLimits<uint64>::Max();
			auto DeliverLate = [this, &Produced, &NextToDeliver, &LastDelivered]()
			{
				const UCadenceSubsystem* Server = Fixture.ServerContext.World->GetSubsystem<UCadenceSubsystem>();
				uint64 Frame = Server->GetCadenceFrameNumber();
				if (UCadenceSubsystem::IsVariableFrame(Fixture.ServerContext.World))
				{
					int64 Step = 0;
					double Fraction = 0.0;
					UCadenceSubsystem::DecodeStamp(static_cast<int64>(Server->GetPhysicsStateFrame()), Step, Fraction);
					Frame = static_cast<uint64>(FMath::Max<int64>(Step, 0));
				}
				const double Now = Fixture.ServerContext.World->GetTimeSeconds();
				Produced.Emplace(Now, Frame);
				while (NextToDeliver < Produced.Num() && Produced[NextToDeliver].Key <= Now - LateSeconds)
				{
					LastDelivered = Produced[NextToDeliver++].Value;
					Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>()->NoteServerFrameHeard(LastDelivered);
				}
			};
			Fixture.TickUntil([&DeliverLate]() { DeliverLate(); return false; }, 90);
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			ClientCorrections.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			const bool bMoved = Fixture.TickUntil([this, ServerX, &DeliverLate]() { DeliverLate(); return EntityX(ClientMover) - ServerX > 30.0; }, 120);
			if (!TestTrue(TEXT("the client's handler moved the entity the server never moves within 120 frames"), bMoved))
			{
				return;
			}
			ClientCorrections.Reset();
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform, &DeliverLate]() { DeliverLate(); return NumTimeoutCorrectionsFor(ClientTransform) > 0; }, 2 * MaxCorrectionTicks);
			const uint64 NewestHeard = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>()->GetNewestServerFrameHeard();
			AddInfo(FString::Printf(TEXT("TIMEOUT|progress 0.4 s late|%d correction(s), entity %.1f cm from the server's position, newest server frame heard %llu, last delivered %llu"), NumTimeoutCorrectionsFor(ClientTransform), EntityX(ClientMover) - ServerX, static_cast<unsigned long long>(NewestHeard), static_cast<unsigned long long>(LastDelivered)));
			TestEqual(TEXT("no other route carried the server's progress: the newest server frame heard is the last one the test delivered"), NewestHeard, LastDelivered);
			TestTrue(FString::Printf(TEXT("the mover's transform was corrected by the misprediction timeout within %d frames with the server's progress delivered %.1f s late:%s"), 2 * MaxCorrectionTicks, LateSeconds, *DescribeCorrections()), bCorrected);
		});

		It("a move only the client makes is corrected early while the server's progress trails by nearly the whole history", [this]()
		{
			/** The server's progress reaches the client so late that it trails by all but a few hundredths of what the history holds: the overdue instant of any limit lies before the oldest capture, and the server is heard all the same, so the wait is cut to what the history has and the change corrected. */
			const double LateSeconds = UCadenceSubsystem::IsVariableFrame(Fixture.ClientContext.World) ? 1.8 : 0.65;
			Fixture.CVars.SetInt(TEXT("cadence.Input.ReplicateToSimProxies"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Progress.PublishIntervalTime"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 0);
			Fixture.CVars.SetString(TEXT("cadence.StateCache.MispredictTimeout.MinGapMs"), TEXT("2000"));
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 0))
			{
				return;
			}
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			TArray<TPair<double, uint64>> Produced;
			int32 NextToDeliver = 0;
			uint64 LastDelivered = TNumericLimits<uint64>::Max();
			auto DeliverLate = [this, &Produced, &NextToDeliver, &LastDelivered, LateSeconds]()
			{
				const UCadenceSubsystem* Server = Fixture.ServerContext.World->GetSubsystem<UCadenceSubsystem>();
				uint64 Frame = Server->GetCadenceFrameNumber();
				if (UCadenceSubsystem::IsVariableFrame(Fixture.ServerContext.World))
				{
					int64 Step = 0;
					double Fraction = 0.0;
					UCadenceSubsystem::DecodeStamp(static_cast<int64>(Server->GetPhysicsStateFrame()), Step, Fraction);
					Frame = static_cast<uint64>(FMath::Max<int64>(Step, 0));
				}
				const double Now = Fixture.ServerContext.World->GetTimeSeconds();
				Produced.Emplace(Now, Frame);
				while (NextToDeliver < Produced.Num() && Produced[NextToDeliver].Key <= Now - LateSeconds)
				{
					LastDelivered = Produced[NextToDeliver++].Value;
					Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>()->NoteServerFrameHeard(LastDelivered);
				}
			};
			Fixture.TickUntil([&DeliverLate]() { DeliverLate(); return false; }, 90);
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			ClientCorrections.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			const bool bMoved = Fixture.TickUntil([this, ServerX, &DeliverLate]() { DeliverLate(); return EntityX(ClientMover) - ServerX > 30.0; }, 120);
			if (!TestTrue(TEXT("the client's handler moved the entity the server never moves within 120 frames"), bMoved))
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedAtSeconds = Fixture.ClientContext.World->GetTimeSeconds();
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform, &DeliverLate]() { DeliverLate(); return NumTimeoutCorrectionsFor(ClientTransform) > 0; }, 2 * MaxCorrectionTicks);
			const uint64 NewestHeard = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>()->GetNewestServerFrameHeard();
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|progress late by nearly the history|progress %.2f s late, %d correction(s) %.2f s after the entity was 30 cm out, %d in the live slot, newest server frame heard %llu, last delivered %llu; landings:%s"), LateSeconds, NumTimeoutCorrectionsFor(ClientTransform), Fixture.ClientContext.World->GetTimeSeconds() - MovedAtSeconds, NumLiveLandings(Landings), static_cast<unsigned long long>(NewestHeard), static_cast<unsigned long long>(LastDelivered), *DescribeLandings(Landings)));
			TestEqual(TEXT("no other route carried the server's progress: the newest server frame heard is the last one the test delivered"), NewestHeard, LastDelivered);
			TestTrue(FString::Printf(TEXT("the mover's transform was corrected by the misprediction timeout within %d frames with the server's progress delivered %.1f s late:%s"), 2 * MaxCorrectionTicks, LateSeconds, *DescribeCorrections()), bCorrected);
		});

		It("a move only the client makes is corrected at the head while the server's progress trails by more than the history", [this]()
		{
			/** The server's progress reaches the client later than the history is deep: no held capture is one the server is known past, and it is heard all the same, so a change that differed at every held capture is corrected at the head. */
			const double LateSeconds = UCadenceSubsystem::IsVariableFrame(Fixture.ClientContext.World) ? 2.5 : 1.3;
			Fixture.CVars.SetInt(TEXT("cadence.Input.ReplicateToSimProxies"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Progress.PublishIntervalTime"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 0);
			Fixture.CVars.SetString(TEXT("cadence.StateCache.MispredictTimeout.MinGapMs"), TEXT("2000"));
			if (!TestCVar(TEXT("Verse.Predicts.SendEmptyPayloads"), 0))
			{
				return;
			}
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			TArray<TPair<double, uint64>> Produced;
			int32 NextToDeliver = 0;
			uint64 LastDelivered = TNumericLimits<uint64>::Max();
			auto DeliverLate = [this, &Produced, &NextToDeliver, &LastDelivered, LateSeconds]()
			{
				const UCadenceSubsystem* Server = Fixture.ServerContext.World->GetSubsystem<UCadenceSubsystem>();
				uint64 Frame = Server->GetCadenceFrameNumber();
				if (UCadenceSubsystem::IsVariableFrame(Fixture.ServerContext.World))
				{
					int64 Step = 0;
					double Fraction = 0.0;
					UCadenceSubsystem::DecodeStamp(static_cast<int64>(Server->GetPhysicsStateFrame()), Step, Fraction);
					Frame = static_cast<uint64>(FMath::Max<int64>(Step, 0));
				}
				const double Now = Fixture.ServerContext.World->GetTimeSeconds();
				Produced.Emplace(Now, Frame);
				while (NextToDeliver < Produced.Num() && Produced[NextToDeliver].Key <= Now - LateSeconds)
				{
					LastDelivered = Produced[NextToDeliver++].Value;
					Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>()->NoteServerFrameHeard(LastDelivered);
				}
			};
			Fixture.TickUntil([&DeliverLate]() { DeliverLate(); return false; }, 90);
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			ClientCorrections.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			const bool bMoved = Fixture.TickUntil([this, ServerX, &DeliverLate]() { DeliverLate(); return EntityX(ClientMover) - ServerX > 30.0; }, 120);
			if (!TestTrue(TEXT("the client's handler moved the entity the server never moves within 120 frames"), bMoved))
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedAtSeconds = Fixture.ClientContext.World->GetTimeSeconds();
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform, &DeliverLate]() { DeliverLate(); return NumTimeoutCorrectionsFor(ClientTransform) > 0; }, 2 * MaxCorrectionTicks);
			const uint64 NewestHeard = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>()->GetNewestServerFrameHeard();
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|progress later than the history|progress %.2f s late, %d correction(s) %.2f s after the entity was 30 cm out, %d in the live slot, newest server frame heard %llu, last delivered %llu; landings:%s"), LateSeconds, NumTimeoutCorrectionsFor(ClientTransform), Fixture.ClientContext.World->GetTimeSeconds() - MovedAtSeconds, NumLiveLandings(Landings), static_cast<unsigned long long>(NewestHeard), static_cast<unsigned long long>(LastDelivered), *DescribeLandings(Landings)));
			TestTrue(FString::Printf(TEXT("the correction is made at the head, the server being known only before the history:%s"), *DescribeLandings(Landings)), Landings.Num() > 0 && NumLiveLandings(Landings) == Landings.Num());
			TestEqual(TEXT("no other route carried the server's progress: the newest server frame heard is the last one the test delivered"), NewestHeard, LastDelivered);
			TestTrue(FString::Printf(TEXT("the mover's transform was corrected by the misprediction timeout within %d frames with the server's progress delivered %.1f s late:%s"), 2 * MaxCorrectionTicks, LateSeconds, *DescribeCorrections()), bCorrected);
		});

		It("on a client faster than the server, a pose the client derives again every frame is corrected in the history every time, never in the live slot", [this]()
		{
			static constexpr double HoldOffsetCm = 48.0;
			/** Several client frames to each of the server's, and shorter than the capture spacing: a frame may hold no capture of its own to land in. */
			Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableFast);
			Fixture.Tick(30);
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			const UCadenceSubsystem* ClientDriver = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientDriver != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr || ClientDriver == nullptr)
			{
				return;
			}

			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetHoldOffsetOnClient(verse::FExecutionContext::GetActiveContext(), HoldOffsetCm); });
			const bool bHeld = Fixture.TickUntil([this, ServerX]() { return EntityX(ClientMover) - ServerX > HoldOffsetCm - 1.0; }, 120);
			if (!TestTrue(TEXT("the client's handler holds the entity ahead of where the server keeps it within 120 ticks"), bHeld))
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const uint64 SnapsBefore = ClientStateCache->GetCounters().NumVisualSnaps;
			const uint64 HeadRestoresBefore = ClientDriver->GetDriverStats().TotalHeadGameThreadResims;
			const uint64 ResimFramesBefore = ClientDriver->GetDriverStats().TotalGTResimFrames;

			/** Where the entity stands at the end of each client frame against where the client's handler puts it: a correction left standing at the head shows here. */
			double FarthestFromHeld = 0.0;
			FString Trajectory;
			auto SampleHeldPose = [this, ServerX, &FarthestFromHeld, &Trajectory]()
			{
				const double FromHeld = EntityX(ClientMover) - ServerX - HoldOffsetCm;
				FarthestFromHeld = FMath::Max(FarthestFromHeld, FMath::Abs(FromHeld));
				if (!ClientTimeoutLandings.IsEmpty() && Trajectory.Len() < 400)
				{
					Trajectory += FString::Printf(TEXT(" %.0f"), FromHeld);
				}
			};
			Fixture.BeforeFastClientFrame = SampleHeldPose;
			ON_SCOPE_EXIT
			{
				Fixture.BeforeFastClientFrame = nullptr;
			};
			TickPastFirstCorrectionOf(ClientTransform);
			/** The hook runs before each client frame, so the end of the last one is sampled here. */
			SampleHeldPose();

			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			const uint64 Snaps = ClientStateCache->GetCounters().NumVisualSnaps - SnapsBefore;
			AddInfo(FString::Printf(TEXT("TIMEOUT|held|%d correction(s), %d in the live slot, %llu visual snap(s), %llu head restore(s), %llu frame(s) resimulated, farthest %.1f cm from the held pose; landings:%s; entity minus held pose per client frame from the first correction:%s"),
				Landings.Num(), NumLiveLandings(Landings), static_cast<unsigned long long>(Snaps), static_cast<unsigned long long>(ClientDriver->GetDriverStats().TotalHeadGameThreadResims - HeadRestoresBefore),
				static_cast<unsigned long long>(ClientDriver->GetDriverStats().TotalGTResimFrames - ResimFramesBefore), FarthestFromHeld, *DescribeLandings(Landings), *Trajectory));
			if (!TestTrue(FString::Printf(TEXT("the held pose was corrected by the misprediction timeout within %d ticks:%s"), MaxCorrectionTicks, *DescribeCorrections()), Landings.Num() > 0))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("the correction came again while the client kept deriving the pose (%d correction(s) over the %d ticks past the first)"), Landings.Num(), TicksPastFirstCorrection), Landings.Num() >= 3);
			TestEqual(FString::Printf(TEXT("no correction landed in the live slot:%s"), *DescribeLandings(Landings)), NumLiveLandings(Landings), 0);
			TestTrue(FString::Printf(TEXT("the entity stood where the client's handler put it at the end of every client frame (farthest %.1f cm from it)"), FarthestFromHeld), FarthestFromHeld < 1.0);
			TestEqual(TEXT("no tracked object's render offset grew past cadence.RenderSmoothing.MaxErrorCm"), static_cast<int64>(Snaps), static_cast<int64>(0));
			TestTrue(FString::Printf(TEXT("the server's copy never moved (%.1f -> %.1f)"), ServerX, EntityX(ServerMover)), FMath::IsNearlyEqual(EntityX(ServerMover), ServerX, 0.01));
		});

		It("on a client faster than the server, a move the client keeps making is corrected again and again, in the history every time", [this]()
		{
			Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableFast);
			Fixture.Tick(30);
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			const bool bMoved = Fixture.TickUntil([this, ServerX]() { return EntityX(ClientMover) - ServerX > 30.0; }, 120);
			if (!TestTrue(TEXT("the client's handler moved the entity the server never moves within 120 ticks"), bMoved))
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();

			/** At the end of each client frame that reported a correction: how far the entity stands from the server's copy, past what the frames that correction resimulated and one more moved it. */
			int32 NumSeen = 0;
			int32 NumJudged = 0;
			double FarthestPastAllowed = -TNumericLimits<double>::Max();
			FString Distances;
			auto JudgeNewLandings = [this, ServerX, ClientTransform, &NumSeen, &NumJudged, &FarthestPastAllowed, &Distances]()
			{
				for (; NumSeen < ClientTimeoutLandings.Num(); ++NumSeen)
				{
					const FTimeoutLanding& Landing = ClientTimeoutLandings[NumSeen];
					if (Landing.Object != ClientTransform)
					{
						continue;
					}
					++NumJudged;
					const uint64 FramesMoved = (Landing.Head + 2 > Landing.Landing) ? Landing.Head + 2 - Landing.Landing : 0;
					const double Distance = FMath::Abs(EntityX(ClientMover) - ServerX);
					FarthestPastAllowed = FMath::Max(FarthestPastAllowed, Distance - (12.0 + ProbeMoveCmPerRun * static_cast<double>(FramesMoved)));
					if (Distances.Len() < 400)
					{
						Distances += FString::Printf(TEXT(" %.0f/%llu"), Distance, static_cast<unsigned long long>(FramesMoved));
					}
				}
			};
			Fixture.BeforeFastClientFrame = JudgeNewLandings;
			ON_SCOPE_EXIT
			{
				Fixture.BeforeFastClientFrame = nullptr;
			};
			TickPastFirstCorrectionOf(ClientTransform);
			/** The hook runs before each client frame, so the last one's corrections are judged here. */
			JudgeNewLandings();

			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|moving|%d correction(s), %d in the live slot; landings:%s; distance from the server's copy after each correction / frames it may have moved over:%s"),
				Landings.Num(), NumLiveLandings(Landings), *DescribeLandings(Landings), *Distances));
			if (!TestTrue(FString::Printf(TEXT("the mover's transform was corrected by the misprediction timeout within %d ticks:%s"), MaxCorrectionTicks, *DescribeCorrections()), Landings.Num() > 0))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("the correction came again while the client kept moving the entity (%d correction(s) over the %d ticks past the first)"), Landings.Num(), TicksPastFirstCorrection), Landings.Num() >= 3);
			TestEqual(FString::Printf(TEXT("no correction landed in the live slot:%s"), *DescribeLandings(Landings)), NumLiveLandings(Landings), 0);
			TestEqual(TEXT("every correction was judged at the end of the client frame that reported it"), NumJudged, Landings.Num());
			TestTrue(FString::Printf(TEXT("each correction took the entity back to the server's position plus what its resimulated frames and one more moved it (farthest %.1f cm past that, plus 12)"), FarthestPastAllowed), FarthestPastAllowed <= 0.0);
			TestTrue(FString::Printf(TEXT("the server's copy never moved (%.1f -> %.1f)"), ServerX, EntityX(ServerMover)), FMath::IsNearlyEqual(EntityX(ServerMover), ServerX, 0.01));
		});

		It("a move that ended is corrected once, in the history, and fades from where it was drawn", [this]()
		{
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerMover, ClientMover, ServerX);
			if (!TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves, and stopped (%.1f cm, %d correction(s) so far)"), MovedCm, TimeoutLandingsFor(ClientTransform).Num()), MovedCm > 25.0 && TimeoutLandingsFor(ClientTransform).IsEmpty()))
			{
				return;
			}
			FPlaceTrace Trace;
			SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
			const bool bCorrected = Fixture.TickUntil([this, &Trace, ClientStateCache, ClientTransform, ServerX]()
			{
				SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
				return !TimeoutLandingsFor(ClientTransform).IsEmpty();
			}, MaxCorrectionTicks);
			for (int32 Tick = 0; Tick < 90; ++Tick)
			{
				Fixture.Tick(1);
				SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
			}
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|ended move|moved %.1f cm, %d correction(s), %d in the live slot, simulated %.1f cm and drawn %.1f cm from the server's position at the end, largest drawn step %.1f cm; landings:%s"),
				MovedCm, Landings.Num(), NumLiveLandings(Landings), Trace.SimEnd, Trace.DrawnEnd, Trace.DrawnMaxStep, *DescribeLandings(Landings)));
			TestTrue(FString::Printf(TEXT("the move was corrected by the misprediction timeout within %d ticks:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected);
			TestEqual(TEXT("one correction, since nothing moved the entity again"), Landings.Num(), 1);
			TestEqual(TEXT("it landed in the history, not in the live slot"), NumLiveLandings(Landings), 0);
			TestTrue(FString::Printf(TEXT("the entity stands at the server's position (%.1f cm from it)"), Trace.SimEnd), FMath::Abs(Trace.SimEnd) < 1.0);
			TestTrue(FString::Printf(TEXT("the drawn entity never stepped by more than a quarter of the move in one tick (%.1f of %.1f cm): the correction fades"), Trace.DrawnMaxStep, MovedCm), Trace.DrawnMaxStep < 0.25 * MovedCm);
			TestTrue(FString::Printf(TEXT("the fade ended at the server's position (drawn %.1f cm from it)"), Trace.DrawnEnd), FMath::Abs(Trace.DrawnEnd) < 1.0);
		});

		It("a move the client keeps making is corrected once per time limit and stands the lead window from the server's position", [this]()
		{
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform]() { return !TimeoutLandingsFor(ClientTransform).IsEmpty(); }, MaxCorrectionTicks + 60);
			if (!TestTrue(FString::Printf(TEXT("the move was corrected by the misprediction timeout:%s"), *DescribeCorrections()), bCorrected))
			{
				return;
			}
			const uint64 SnapsBefore = ClientStateCache->GetCounters().NumVisualSnaps;
			/** Each correction takes the entity back to the server's position at its landing, the frames from there to the head move it again, and it drifts on until the next correction a time limit later. */
			static constexpr int32 KeptTicks = 120;
			FPlaceTrace Kept;
			for (int32 Tick = 0; Tick < KeptTicks; ++Tick)
			{
				Fixture.Tick(1);
				SamplePlace(Kept, *ClientStateCache, ClientMover, ServerX);
			}
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			/** What a correction's resimulated frames and the wait for the next correction let the client's handler move the entity by, a run a frame. */
			/** In a frame run in parts a handler runs once in each part, so a frame may move it twice. */
			const double AllowedCm = 12.0 + ProbeMoveCmPerRun * (UE::Cadence::Tests::IsAlignmentFromClientState() ? 2.0 : 1.0) * static_cast<double>(DeepestLanding(Landings) + LongestGap(Landings) + 2);
			AddInfo(FString::Printf(TEXT("TIMEOUT|kept move|%d correction(s) in %d ticks, %d in the live slot, deepest landing %llu frame(s) below its head, longest gap %llu frame(s), farthest %.1f cm from the server's position at a tick's end (%.1f allowed); landings:%s"),
				Landings.Num(), KeptTicks, NumLiveLandings(Landings), static_cast<unsigned long long>(DeepestLanding(Landings)), static_cast<unsigned long long>(LongestGap(Landings)), Kept.SimFarthest, AllowedCm, *DescribeLandings(Landings)));
			TestTrue(FString::Printf(TEXT("the correction came again while the client kept moving the entity (%d correction(s) in %d ticks)"), Landings.Num(), KeptTicks), Landings.Num() >= 3);
			TestTrue(FString::Printf(TEXT("one correction per time limit, not one a tick (%d correction(s) in %d ticks)"), Landings.Num(), KeptTicks), Landings.Num() <= KeptTicks / 3);
			TestEqual(TEXT("no correction landed in the live slot"), NumLiveLandings(Landings), 0);
			TestTrue(FString::Printf(TEXT("the entity never stood further from the server's position than a correction's resimulated frames and the wait for the next one moved it (farthest %.1f cm, %.1f allowed)"), Kept.SimFarthest, AllowedCm), Kept.SimFarthest <= AllowedCm);
			/** With the FromClientState alignment, the variable frame model's, a handler runs once in each part, so a move it makes per run stands further off between corrections and the drawn offset passes its maximum, which Fixed Tick alone is held to here. */
			if (!UE::Cadence::Tests::IsAlignmentFromClientState())
			{
				TestEqual(TEXT("no tracked object's render offset grew past cadence.RenderSmoothing.MaxErrorCm"), static_cast<int64>(ClientStateCache->GetCounters().NumVisualSnaps - SnapsBefore), static_cast<int64>(0));
			}
			TestTrue(FString::Printf(TEXT("the server's copy never moved (%.1f -> %.1f)"), ServerX, EntityX(ServerMover)), FMath::IsNearlyEqual(EntityX(ServerMover), ServerX, 0.01));
		});

		It("a pose the client derives again every frame stays where the client puts it through every correction, and is corrected once the client lets go of it", [this]()
		{
			static constexpr double HoldOffsetCm = 48.0;
			static constexpr int32 HeldTicks = 150;
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetHoldOffsetOnClient(verse::FExecutionContext::GetActiveContext(), HoldOffsetCm); });
			const bool bHeld = Fixture.TickUntil([this, ServerX]() { return EntityX(ClientMover) - ServerX > HoldOffsetCm - 1.0; }, 120);
			if (!TestTrue(TEXT("the client's handler holds the entity ahead of where the server keeps it within 120 ticks"), bHeld))
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform]() { return !TimeoutLandingsFor(ClientTransform).IsEmpty(); }, MaxCorrectionTicks);
			if (!TestTrue(FString::Printf(TEXT("the held pose was corrected by the misprediction timeout within %d ticks:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected))
			{
				return;
			}
			/** The jump that put the entity at the held pose still fades when the first correction comes: it has to be gone before an offset can be laid at a correction's door. */
			Fixture.TickUntil([ClientStateCache, ClientTransform]()
			{
				const FVector Offset = FadingOffset(*ClientStateCache, ClientTransform);
				return Offset.IsNearlyZero(0.01);
			}, 60);
			const uint64 SnapsBefore = ClientStateCache->GetCounters().NumVisualSnaps;
			double FarthestFromHeld = 0.0;
			double LargestOffsetCm = 0.0;
			for (int32 Tick = 0; Tick < HeldTicks; ++Tick)
			{
				Fixture.Tick(1);
				FarthestFromHeld = FMath::Max(FarthestFromHeld, FMath::Abs(EntityX(ClientMover) - ServerX - HoldOffsetCm));
				const FVector Offset = FadingOffset(*ClientStateCache, ClientTransform);
				LargestOffsetCm = FMath::Max(LargestOffsetCm, Offset.Size());
			}
			const TArray<FTimeoutLanding> HeldLandings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|held|%d correction(s) in %d ticks, %d in the live slot, farthest %.1f cm from the held pose, largest render offset %.1f cm; landings:%s"),
				HeldLandings.Num(), HeldTicks, NumLiveLandings(HeldLandings), FarthestFromHeld, LargestOffsetCm, *DescribeLandings(HeldLandings)));
			/** Each correction's resim runs the handler again from the server's state and ends on the held pose: one per time limit, where one a frame would be 75 or 150. */
			TestTrue(FString::Printf(TEXT("the corrections kept coming, one per time limit (%d in %d ticks)"), HeldLandings.Num(), HeldTicks), HeldLandings.Num() >= 3 && HeldLandings.Num() <= HeldTicks / 3);
			TestEqual(TEXT("no correction landed in the live slot"), NumLiveLandings(HeldLandings), 0);
			TestTrue(FString::Printf(TEXT("the entity stood where the client's handler put it at the end of every tick (farthest %.1f cm from it)"), FarthestFromHeld), FarthestFromHeld < 1.0);
			TestTrue(FString::Printf(TEXT("no render offset built up over corrections that moved nothing (largest %.1f cm)"), LargestOffsetCm), LargestOffsetCm < 1.0);
			TestEqual(TEXT("no tracked object's render offset grew past cadence.RenderSmoothing.MaxErrorCm"), static_cast<int64>(ClientStateCache->GetCounters().NumVisualSnaps - SnapsBefore), static_cast<int64>(0));

			/** The client lets go: nothing puts the entity at the pose again, and the server never had it there. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->ReleaseHoldOnClient(verse::FExecutionContext::GetActiveContext()); });
			FPlaceTrace Trace;
			SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
			const bool bBack = Fixture.TickUntil([this, &Trace, ClientStateCache, ServerX]()
			{
				SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
				return FMath::Abs(Trace.SimEnd) < 1.0;
			}, MaxCorrectionTicks + 100);
			for (int32 Tick = 0; Tick < 60; ++Tick)
			{
				Fixture.Tick(1);
				SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
			}
			const TArray<FTimeoutLanding> LandingsLetGo = TimeoutLandingsFor(ClientTransform);
			TestTrue(FString::Printf(TEXT("once the client let go the entity went back to the server's position (%.1f cm from it):%s"), Trace.SimEnd, *DescribeLandings(MakeArrayView(LandingsLetGo).Right(4))), bBack && FMath::Abs(Trace.SimEnd) < 1.0);
			TestTrue(FString::Printf(TEXT("that correction faded: the drawn entity never stepped by more than a quarter of the way in one tick (%.1f of %.1f cm)"), Trace.DrawnMaxStep, HoldOffsetCm), Trace.DrawnMaxStep < 0.25 * HoldOffsetCm);
		});

		It("a change that went back by itself and is made again is given its whole time limit again", [this]()
		{
			static constexpr double HoldOffsetCm = 48.0;
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			/** The farthest and the nearest the entity stood from the server's position at a tick's end: a command reaches the client's handler a delivery lag after the server gives it, so where the entity stands is read over the ticks, not at the command. */
			double FarthestCm = 0.0;
			double NearestCm = TNumericLimits<double>::Max();
			auto SampleDistance = [this, ServerX, &FarthestCm, &NearestCm]()
			{
				const double Distance = FMath::Abs(EntityX(ClientMover) - ServerX);
				FarthestCm = FMath::Max(FarthestCm, Distance);
				NearestCm = FMath::Min(NearestCm, Distance);
			};
			/** Ticks from here to the first correction of the mover's transform, INDEX_NONE when none comes. */
			auto TicksToFirstCorrection = [this, ClientTransform, &SampleDistance]()
			{
				ClientCorrections.Reset();
				ClientTimeoutLandings.Reset();
				int32 Ticks = 0;
				const bool bCorrected = Fixture.TickUntil([this, ClientTransform, &Ticks, &SampleDistance]()
				{
					++Ticks;
					SampleDistance();
					return !TimeoutLandingsFor(ClientTransform).IsEmpty();
				}, MaxCorrectionTicks + 60);
				return bCorrected ? Ticks : INDEX_NONE;
			};
			/** The reference: how long a change the client makes once and keeps stands before its correction. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetHoldOffsetOnClient(verse::FExecutionContext::GetActiveContext(), HoldOffsetCm); });
			const int32 KeptTicks = TicksToFirstCorrection();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->ReleaseHoldOnClient(verse::FExecutionContext::GetActiveContext()); });
			const bool bBack = Fixture.TickUntil([this, ServerX]() { return FMath::Abs(EntityX(ClientMover) - ServerX) < 1.0; }, MaxCorrectionTicks + 100);
			Fixture.Tick(30);
			if (!TestTrue(FString::Printf(TEXT("a change the client keeps was corrected (after %d ticks), and once let go the entity went back to the server's position"), KeptTicks), KeptTicks != INDEX_NONE && bBack))
			{
				return;
			}

			/** The same change, which the client takes back itself after a third of that time and makes again a little later: the capture where it stood back at the server's state ends the first excursion, so the second has a time limit of its own. */
			const int32 AwayTicks = KeptTicks / 3;
			const int32 BackTicks = FMath::Max(KeptTicks / 6, 3);
			ClientTimeoutLandings.Reset();
			FarthestCm = 0.0;
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetHoldOffsetOnClient(verse::FExecutionContext::GetActiveContext(), HoldOffsetCm); });
			for (int32 Tick = 0; Tick < AwayTicks; ++Tick)
			{
				Fixture.Tick(1);
				SampleDistance();
			}
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetHoldOffsetOnClient(verse::FExecutionContext::GetActiveContext(), 0.01); });
			for (int32 Tick = 0; Tick < BackTicks; ++Tick)
			{
				Fixture.Tick(1);
				SampleDistance();
			}
			const int32 NumBeforeAgain = TimeoutLandingsFor(ClientTransform).Num();
			/** The nearest from here on: the entity stands back at the server's position once the second command has reached the client, and away again once the third has. */
			NearestCm = TNumericLimits<double>::Max();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetHoldOffsetOnClient(verse::FExecutionContext::GetActiveContext(), HoldOffsetCm); });
			const int32 AgainTicks = TicksToFirstCorrection();
			AddInfo(FString::Printf(TEXT("TIMEOUT|made again|a kept change corrected after %d ticks; away for %d ticks (%.1f cm at the farthest), back for %d ticks (%.1f cm at the nearest), %d correction(s) by then, made again and corrected after %d ticks"),
				KeptTicks, AwayTicks, FarthestCm, BackTicks, NearestCm, NumBeforeAgain, AgainTicks));
			TestTrue(FString::Printf(TEXT("the client's handler put the entity away and back (%.1f cm at the farthest, then %.1f cm at the nearest)"), FarthestCm, NearestCm), FarthestCm > HoldOffsetCm - 1.0 && NearestCm < 1.0);
			TestEqual(TEXT("no correction before the change was made again"), NumBeforeAgain, 0);
			TestTrue(FString::Printf(TEXT("the change made again was corrected no sooner than a change made once (%d ticks against %d): the first excursion did not count towards its limit"), AgainTicks, KeptTicks), AgainTicks != INDEX_NONE && AgainTicks >= KeptTicks - 3);
		});

		It("a time limit longer than the history is cut to what the history holds, and the change is still corrected", [this]()
		{
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			/** Two intervals of two seconds each: twice the history and more, which holds a second. */
			Fixture.CVars.SetString(TEXT("cadence.StateCache.MispredictTimeout.MinGapMs"), TEXT("2000"));
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerMover, ClientMover, ServerX);
			const bool bBack = Fixture.TickUntil([this, ServerX]() { return FMath::Abs(EntityX(ClientMover) - ServerX) < 1.0; }, MaxCorrectionTicks);
			Fixture.Tick(30);
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			const double EndCm = EntityX(ClientMover) - ServerX;
			AddInfo(FString::Printf(TEXT("TIMEOUT|limit past the history|moved %.1f cm, %d correction(s), %d in the live slot, entity %.1f cm from the server's position at the end; landings:%s"), MovedCm, Landings.Num(), NumLiveLandings(Landings), EndCm, *DescribeLandings(Landings)));
			TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves (%.1f cm)"), MovedCm), MovedCm > 25.0);
			TestTrue(FString::Printf(TEXT("the move was corrected within %d ticks and the entity stands at the server's position (%.1f cm from it):%s"), MaxCorrectionTicks, EndCm, *DescribeCorrections()), bBack && FMath::Abs(EndCm) < 1.0 && !Landings.IsEmpty());
			TestEqual(TEXT("it landed in the history, not in the live slot"), NumLiveLandings(Landings), 0);
		});

#if 0 /** Calls predicts_timeout_probe members this stream does not have yet */
		It("a var only the client changes is corrected while a move the server confirms stays where it is drawn", [this]()
		{
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			/** Two real payloads of the mover's vars, the interval the judge needs before a silence means anything. */
			for (int32 Index = 0; Index < 2; ++Index)
			{
				CallOn(Fixture.ServerContext.World, [this]() { ServerMover->BumpServerOnly(verse::FExecutionContext::GetActiveContext()); });
				Fixture.Tick(15);
			}
			/** The move both sides make, settled: the resim that brings its first payload in moves the entity by the client's whole lead at once. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnBoth(verse::FExecutionContext::GetActiveContext(), true); });
			Fixture.Tick(120);
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double LeadZ = EntityZ(ClientMover) - EntityZ(ServerMover);
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetBumpOnClient(verse::FExecutionContext::GetActiveContext(), true); });

			double OffsetMax = 0.0;
			double LeadFarthest = 0.0;
			auto SampleMove = [this, ClientStateCache, ClientTransform, LeadZ, &OffsetMax, &LeadFarthest]()
			{
				const FVector Offset = FadingOffset(*ClientStateCache, ClientTransform);
				OffsetMax = FMath::Max(OffsetMax, Offset.Size());
				LeadFarthest = FMath::Max(LeadFarthest, FMath::Abs(EntityZ(ClientMover) - EntityZ(ServerMover) - LeadZ));
			};
			const UObject* ClientProbe = ClientMover;
			const bool bCorrected = Fixture.TickUntil([this, ClientProbe, &SampleMove]()
			{
				SampleMove();
				return !TimeoutLandingsFor(ClientProbe).IsEmpty();
			}, MaxCorrectionTicks + 60);
			/** Longer than the var channel's time limit, which its few payloads so far put near its ceiling: the correction has to come again within it. */
			static constexpr int32 KeptTicks = 150;
			int64 HighestAfter = 0;
			for (int32 Tick = 0; Tick < KeptTicks; ++Tick)
			{
				Fixture.Tick(1);
				SampleMove();
				HighestAfter = FMath::Max(HighestAfter, ReadClientOnly(Fixture.ClientContext.World, ClientMover));
			}
			const TArray<FTimeoutLanding> VarLandings = TimeoutLandingsFor(ClientProbe);
			/** A bump for each frame a correction's resim ran and for each frame until the next correction. */
			/** In a frame run in parts a handler runs once in each part, so a frame may bump it twice. */
			const int64 AllowedBumps = (UE::Cadence::Tests::IsAlignmentFromClientState() ? 2 : 1) * static_cast<int64>(DeepestLanding(VarLandings) + LongestGap(VarLandings) + 2);
			AddInfo(FString::Printf(TEXT("TIMEOUT|var beside a move|%d var correction(s), %d transform correction(s), var at most %lld after the first (%lld allowed), render offset at most %.2f cm, lead on the server's copy moved by at most %.1f cm (%.1f cm)"),
				VarLandings.Num(), TimeoutLandingsFor(ClientTransform).Num(), static_cast<long long>(HighestAfter), static_cast<long long>(AllowedBumps), OffsetMax, LeadFarthest, LeadZ));
			TestTrue(FString::Printf(TEXT("the var was corrected by the misprediction timeout:%s"), *DescribeCorrections()), bCorrected);
			TestTrue(FString::Printf(TEXT("the correction came again while the client kept changing the var (%d in %d ticks)"), VarLandings.Num(), KeptTicks), VarLandings.Num() >= 2);
			TestTrue(FString::Printf(TEXT("the var never stood further from the server's 0 than a correction's resimulated frames and the wait for the next one bumped it (%lld at most, %lld allowed)"), static_cast<long long>(HighestAfter), static_cast<long long>(AllowedBumps)), HighestAfter <= AllowedBumps);
			TestEqual(TEXT("the transform, which the server confirms, was never timed out"), TimeoutLandingsFor(ClientTransform).Num(), 0);
			/** The move is a centimetre a run: an offset of that size is the move's own alignment to a server state, not the var's correction. */
			TestTrue(FString::Printf(TEXT("the entity's render offset stayed within two of its own steps while its var was corrected (%.2f cm at most)"), OffsetMax), OffsetMax <= 2.0);
			TestTrue(FString::Printf(TEXT("the entity kept its lead on the server's copy (%.1f cm, moved by %.1f cm at most)"), LeadZ, LeadFarthest), LeadFarthest <= 3.0);
			TestEqual(TEXT("the server's copy of the var never changed"), ReadClientOnly(Fixture.ServerContext.World, ServerMover), (int64)0);
		});
#endif

		It("a move that ends while the server is silent waits where it stopped, and is corrected once the server is heard again", [this]()
		{
			/** Long enough that the move still runs when its first correction lands and when the server goes silent. */
			static constexpr int64 MoveRuns = 90;
			static constexpr int64 RunsLeftWhenSilent = 12;
			static constexpr int32 MaxMoveTicks = 4 * static_cast<int32>(MoveRuns);
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveRunsOnClient(verse::FExecutionContext::GetActiveContext(), MoveRuns); });
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform]() { return !TimeoutLandingsFor(ClientTransform).IsEmpty(); }, MaxCorrectionTicks);
			const int64 RunsLeftAtFirst = ReadMoveRunsLeft(Fixture.ClientContext.World, ClientMover);
			if (!TestTrue(FString::Printf(TEXT("the move was corrected by the misprediction timeout while it still ran (%lld run(s) left):%s"), static_cast<long long>(RunsLeftAtFirst), *DescribeCorrections()), bCorrected && RunsLeftAtFirst > RunsLeftWhenSilent))
			{
				return;
			}
			/** Counted from the first correction on: with two intervals waited that one comes late enough for a move of ten centimetres a run to stand past cadence.RenderSmoothing.MaxErrorCm on its own, which no later correction may. */
			Fixture.Tick(2);
			const uint64 SnapsBefore = ClientStateCache->GetCounters().NumVisualSnaps;
			const bool bReady = Fixture.TickUntil([this]() { return ReadMoveRunsLeft(Fixture.ClientContext.World, ClientMover) <= RunsLeftWhenSilent; }, MaxMoveTicks);
			const int64 RunsLeftAtSilence = ReadMoveRunsLeft(Fixture.ClientContext.World, ClientMover);
			if (!TestTrue(FString::Printf(TEXT("the server goes silent with the entity %.1f cm from its position and %lld run(s) of the move left:%s"), EntityX(ClientMover) - ServerX, static_cast<long long>(RunsLeftAtSilence), *DescribeLandings(TimeoutLandingsFor(ClientTransform))), bReady && RunsLeftAtSilence > 2))
			{
				return;
			}

			/** Nothing the server sends arrives from here on, so nothing says how far the server has run: a correction lands at the newest capture the server is known past, and with that standing still no further one lands. */
			SilenceServer();
			ON_SCOPE_EXIT
			{
				Fixture.ServerDropChance = 0.0f;
			};
			const int32 LandingsWhenSilent = TimeoutLandingsFor(ClientTransform).Num();
			Fixture.TickUntil([this]() { return ReadMoveRunsLeft(Fixture.ClientContext.World, ClientMover) == 0; }, MaxMoveTicks);
			Fixture.Tick(10);
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			const double SilentCm = EntityX(ClientMover) - ServerX;
			const int64 RunsLeftSilent = ReadMoveRunsLeft(Fixture.ClientContext.World, ClientMover);
			AddInfo(FString::Printf(TEXT("TIMEOUT|move ending in silence|%d correction(s), %d of them in the silence, %d in the live slot, entity %.1f cm from the server's position with %lld run(s) left; last landings:%s"),
				Landings.Num(), Landings.Num() - LandingsWhenSilent, NumLiveLandings(Landings), SilentCm, static_cast<long long>(RunsLeftSilent), *DescribeLandings(MakeArrayView(Landings).Right(4))));
			TestTrue(FString::Printf(TEXT("the move ended while the server was silent (%lld run(s) left, the entity %.1f cm from the server's position)"), static_cast<long long>(RunsLeftSilent), SilentCm), RunsLeftSilent == 0);
			TestTrue(FString::Printf(TEXT("no correction is made on a server nothing is heard of: at most the ones whose landing the last packets under way still dated (%d of %d in the silence)"), Landings.Num() - LandingsWhenSilent, Landings.Num()), Landings.Num() - LandingsWhenSilent <= 2);
			TestEqual(FString::Printf(TEXT("no correction landed in the live slot:%s"), *DescribeLandings(MakeArrayView(Landings).Right(4))), NumLiveLandings(Landings), 0);
			TestEqual(TEXT("no tracked object's render offset grew past cadence.RenderSmoothing.MaxErrorCm"), static_cast<int64>(ClientStateCache->GetCounters().NumVisualSnaps - SnapsBefore), static_cast<int64>(0));

			/** The server is heard again: its progress dates the change, and the entity goes back. */
			Fixture.ServerDropChance = 0.0f;
			Fixture.Tick(MaxCorrectionTicks);
			const double HeardAgainCm = EntityX(ClientMover) - ServerX;
			TestTrue(FString::Printf(TEXT("the entity stands at the server's position once the server is heard again (%.1f cm from it):%s"), HeardAgainCm, *DescribeLandings(MakeArrayView(TimeoutLandingsFor(ClientTransform)).Right(4))), FMath::Abs(HeardAgainCm) < 1.0);
			TestTrue(FString::Printf(TEXT("the server's copy never moved (%.1f -> %.1f)"), ServerX, EntityX(ServerMover)), FMath::IsNearlyEqual(EntityX(ServerMover), ServerX, 0.01));
		});

		It("a correction that falls due once a server silent for longer than the history is heard again is made at the head, and holds", [this]()
		{
			/** Longer than the history under either tick model. */
			static constexpr int32 SilentTicks = 300;
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerMover, ClientMover, ServerX);
			if (!TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves, and stopped (%.1f cm, %d correction(s) so far)"), MovedCm, TimeoutLandingsFor(ClientTransform).Num()), MovedCm > 25.0 && TimeoutLandingsFor(ClientTransform).IsEmpty()))
			{
				return;
			}
			/** Nothing the server sends arrives, so nothing dates the change under the variable tick: it falls due once the server is heard again, the entity's last predicted write by then older than the history. */
			ExpectWarningsOfALongSilence();
			SilenceServer();
			ON_SCOPE_EXIT
			{
				Fixture.ServerDropChance = 0.0f;
			};
			FPlaceTrace Trace;
			SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
			for (int32 Tick = 0; Tick < SilentTicks; ++Tick)
			{
				Fixture.Tick(1);
				SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
			}
			const int32 LandingsInSilence = TimeoutLandingsFor(ClientTransform).Num();
			Fixture.ServerDropChance = 0.0f;
			const bool bBack = Fixture.TickUntil([this, &Trace, ClientStateCache, ServerX]()
			{
				SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
				return FMath::Abs(Trace.SimEnd) < 1.0;
			}, MaxCorrectionTicks);
			for (int32 Tick = 0; Tick < 90; ++Tick)
			{
				Fixture.Tick(1);
				SamplePlace(Trace, *ClientStateCache, ClientMover, ServerX);
			}
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|after a long silence|moved %.1f cm, %d correction(s), %d of them in the silence, %d in the live slot, simulated %.1f cm and drawn %.1f cm from the server's position at the end, largest drawn step %.1f cm; landings:%s"),
				MovedCm, Landings.Num(), LandingsInSilence, NumLiveLandings(Landings), Trace.SimEnd, Trace.DrawnEnd, Trace.DrawnMaxStep, *DescribeLandings(Landings)));
			TestTrue(FString::Printf(TEXT("the entity went back to the server's position within %d ticks of the server being heard again (%.1f cm from it):%s"), MaxCorrectionTicks, Trace.SimEnd, *DescribeCorrections()), bBack);
			TestTrue(FString::Printf(TEXT("it stayed there (%.1f cm from it at the end)"), Trace.SimEnd), FMath::Abs(Trace.SimEnd) < 1.0);
			if (LandingsInSilence == 0)
			{
				/** No predicted write of the entity is left in the history, so a resim plays it back and its correction lands where such a source takes any state: at the head. */
				TestTrue(FString::Printf(TEXT("the correction landed in the live slot:%s"), *DescribeLandings(Landings)), NumLiveLandings(Landings) > 0);
			}
			else
			{
				/** The move is a few frames from its time limit when the silence starts, and the packets still under way then can carry the server's progress past it, by a frame or two of how far ahead of the server the client runs: the move is then corrected as any other, once, in the history. */
				TestTrue(FString::Printf(TEXT("the one correction the last packets before the silence dated was made in the history:%s"), *DescribeLandings(Landings)), Landings.Num() == 1 && NumLiveLandings(Landings) == 0);
			}
			TestTrue(FString::Printf(TEXT("the drawn entity never stepped by more than a quarter of the move in one tick (%.1f of %.1f cm): the correction fades"), Trace.DrawnMaxStep, MovedCm), Trace.DrawnMaxStep < 0.25 * MovedCm);
			TestTrue(FString::Printf(TEXT("the fade ended at the server's position (drawn %.1f cm from it)"), Trace.DrawnEnd), FMath::Abs(Trace.DrawnEnd) < 1.0);

			/** The entity is played back, not recomputed: a real move is the stock path's to apply at the head, with no prediction to compare it with. */
			ClientCorrections.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
			Fixture.Tick(30);
			const int32 NumCompared = ClientCorrections.FilterByPredicate([ClientTransform](const FCadenceCorrectionReport& Report) { return Report.Object == ClientTransform && !Report.bOpaque && !Report.bTimeoutCorrected && Report.Dropped == ECadenceDroppedArrival::None; }).Num();
			const double FromServerCm = FVector::Dist(ClientMover->GetEntity()->GetComponentByType<verse::transform_component>()->GetGlobalFTransform().GetLocation(), ServerMover->GetEntity()->GetComponentByType<verse::transform_component>()->GetGlobalFTransform().GetLocation());
			AddInfo(FString::Printf(TEXT("TIMEOUT|after a long silence, a real move|entity %.2f cm from the server's copy, %d state(s) compared with a prediction"), FromServerCm, NumCompared));
			TestTrue(FString::Printf(TEXT("the entity follows a real move the server makes after the correction (%.2f cm from the server's copy)"), FromServerCm), FromServerCm < 0.1);
			TestEqual(TEXT("that move was applied at the head, not compared with a prediction"), NumCompared, 0);
		});

		It("an entity the server never moves is corrected back to where the server left it", [this]()
		{
			const double ServerX = EntityX(ServerStill);
			const UObject* ClientTransform = ClientStill->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client has a state cache"), ClientStateCache != nullptr) || ClientStateCache == nullptr)
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			/** The server has sent nothing for this entity since the client began predicting it, and never does: what the client goes back to is the state the entity held before predicted code first wrote it. The corrections may start while the client still moves it. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerStill->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			double MovedCm = 0.0;
			Fixture.TickUntil([this, ServerX, &MovedCm]()
			{
				MovedCm = FMath::Max(MovedCm, EntityX(ClientStill) - ServerX);
				return MovedCm > 25.0;
			}, 60);
			CallOn(Fixture.ServerContext.World, [this]() { ServerStill->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), false); });
			if (!TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves (%.1f cm at the farthest)"), MovedCm), MovedCm >= 0.9 * ProbeMoveCmPerRun))
			{
				return;
			}
			FPlaceTrace Trace;
			SamplePlace(Trace, *ClientStateCache, ClientStill, ServerX);
			Fixture.Tick(30);
			const bool bBack = Fixture.TickUntil([this, &Trace, ClientStateCache, ServerX]()
			{
				SamplePlace(Trace, *ClientStateCache, ClientStill, ServerX);
				return FMath::Abs(Trace.SimEnd) < 1.0;
			}, MaxCorrectionTicks);
			for (int32 Tick = 0; Tick < 60; ++Tick)
			{
				Fixture.Tick(1);
				SamplePlace(Trace, *ClientStateCache, ClientStill, ServerX);
			}
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|never moved by the server|moved %.1f cm at the farthest, %d correction(s), %d in the live slot, simulated %.1f cm and drawn %.1f cm from the server's position at the end; landings:%s"),
				MovedCm, Landings.Num(), NumLiveLandings(Landings), Trace.SimEnd, Trace.DrawnEnd, *DescribeLandings(MakeArrayView(Landings).Left(8))));
			TestTrue(FString::Printf(TEXT("the entity went back to where the server left it within %d ticks (%.1f cm from it):%s"), MaxCorrectionTicks, Trace.SimEnd, *DescribeCorrections()), bBack);
			TestTrue(FString::Printf(TEXT("it stayed there (%.1f cm from it at the end)"), Trace.SimEnd), FMath::Abs(Trace.SimEnd) < 1.0);
			TestTrue(FString::Printf(TEXT("the misprediction timeout corrected it (%d correction(s))"), Landings.Num()), Landings.Num() > 0);
			TestEqual(TEXT("no correction landed in the live slot"), NumLiveLandings(Landings), 0);
			TestTrue(FString::Printf(TEXT("the fade ended at the server's position (drawn %.1f cm from it)"), Trace.DrawnEnd), FMath::Abs(Trace.DrawnEnd) < 1.0);
			TestTrue(FString::Printf(TEXT("the server's copy never moved (%.1f -> %.1f)"), ServerX, EntityX(ServerStill)), FMath::IsNearlyEqual(EntityX(ServerStill), ServerX, 0.01));
		});

		It("an entity the client did not track is corrected back to where the server left it once a predicted write moves it", [this]()
		{
			static constexpr double PushedCm = 40.0;
			/** The gap of a channel never heard at the floor, so its limit stays inside this fixture's history whatever its lag: the case is about the seed, and the longer gap has its own case below. */
			Fixture.CVars.SetString(TEXT("cadence.StateCache.MispredictTimeout.UnheardGapMs"), TEXT("50"));
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			IReplicatedMovementHandler* ClientHandler = Fixture.ClientContext.World->GetReplicatedMovementHandler();
			if (!TestTrue(TEXT("the client has a state cache and a movement handler"), ClientStateCache != nullptr && ClientHandler != nullptr) || ClientStateCache == nullptr || ClientHandler == nullptr)
			{
				return;
			}
			/** A cube the server spawns and never moves, with no probe on it. */
			verse::entity* ServerCube = nullptr;
			{
				UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
				verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
				ServerCube = (ServerSim != nullptr) ? CreateBareEntity(ServerSim) : nullptr;
			}
			if (!TestNotNull(TEXT("the server made the cube"), ServerCube) || ServerCube == nullptr)
			{
				return;
			}
			verse::transform_component* ClientTransform = nullptr;
			const bool bReplicated = Fixture.TickUntil([this, ServerCube, &ClientTransform]()
			{
				const verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerCube, Fixture.ClientId));
				ClientTransform = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::transform_component>() : nullptr;
				return ClientTransform != nullptr;
			}, MaxSetupTicks);
			Fixture.Tick(30);
			if (!TestTrue(TEXT("the cube replicated to the client, which does not track it"), bReplicated && ClientTransform != nullptr && !ClientStateCache->IsTracked(ClientTransform)) || ClientTransform == nullptr)
			{
				return;
			}
			const FVector ServerAt = ServerCube->GetComponentByType<verse::transform_component>()->GetGlobalFTransform().GetLocation();
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			/** What a predicted write does, in its order: the movement handler hears of the write before it lands, which is what gets the cube tracked, and then the transform moves. The server never makes this move, and has sent nothing for the cube since it spawned. */
			ClientHandler->TrackPredictedState(ClientTransform, IReplicatedMovementHandler::EPredictedAccess::Write);
			FTransform Pushed = ClientTransform->GetLocalFTransformUntracked();
			Pushed.AddToTranslation(FVector(PushedCm, 0.0, 0.0));
			ClientTransform->SetLocalFTransform(Pushed);
			Fixture.Tick(2);
			const double MovedCm = FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt);
			const bool bTracked = ClientStateCache->IsTracked(ClientTransform);
			const bool bBack = Fixture.TickUntil([ClientTransform, &ServerAt]()
			{
				return FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt) < 0.1;
			}, MaxCorrectionTicks);
			Fixture.Tick(30);
			const double EndCm = FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt);
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|untracked cube|pushed %.1f cm, tracked after the write: %d, %d correction(s), %d in the live slot, entity %.2f cm from the server's copy at the end; landings:%s"),
				MovedCm, bTracked ? 1 : 0, Landings.Num(), NumLiveLandings(Landings), EndCm, *DescribeLandings(Landings)));
			TestTrue(FString::Printf(TEXT("the write moved the cube and got it tracked (%.1f cm)"), MovedCm), MovedCm > PushedCm - 1.0 && bTracked);
			TestTrue(FString::Printf(TEXT("the misprediction timeout corrected it (%d correction(s)):%s"), Landings.Num(), *DescribeCorrections()), Landings.Num() > 0);
			TestTrue(FString::Printf(TEXT("the cube went back to where the server left it, the state it held before the write, and stays there (%.2f cm from the server's copy)"), EndCm), bBack && EndCm < 0.1);
			TestEqual(TEXT("no correction landed in the live slot"), NumLiveLandings(Landings), 0);
		});

		It("a right prediction on an entity the server never spoke of is left alone when the server makes the same move 0.5 s later", [this]()
		{
			static constexpr double PushedCm = 40.0;
			static constexpr double LateSeconds = 0.5;
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			IReplicatedMovementHandler* ClientHandler = Fixture.ClientContext.World->GetReplicatedMovementHandler();
			if (!TestTrue(TEXT("the client has a state cache and a movement handler"), ClientStateCache != nullptr && ClientHandler != nullptr) || ClientStateCache == nullptr || ClientHandler == nullptr)
			{
				return;
			}
			/** A cube the server spawns and never moves, with no probe on it. */
			verse::entity* ServerCube = nullptr;
			{
				UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
				verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
				ServerCube = (ServerSim != nullptr) ? CreateBareEntity(ServerSim) : nullptr;
			}
			if (!TestNotNull(TEXT("the server made the cube"), ServerCube) || ServerCube == nullptr)
			{
				return;
			}
			verse::transform_component* ClientTransform = nullptr;
			const bool bReplicated = Fixture.TickUntil([this, ServerCube, &ClientTransform]()
			{
				const verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerCube, Fixture.ClientId));
				ClientTransform = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::transform_component>() : nullptr;
				return ClientTransform != nullptr;
			}, MaxSetupTicks);
			Fixture.Tick(30);
			if (!TestTrue(TEXT("the cube replicated to the client, which does not track it"), bReplicated && ClientTransform != nullptr && !ClientStateCache->IsTracked(ClientTransform)) || ClientTransform == nullptr)
			{
				return;
			}
			const FVector ServerAt = ServerCube->GetComponentByType<verse::transform_component>()->GetGlobalFTransform().GetLocation();
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			/** What a predicted write does, in its order: the movement handler hears of the write before it lands, which is what gets the cube tracked, and then the transform moves. The server never makes this move, and has sent nothing for the cube since it spawned. */
			ClientHandler->TrackPredictedState(ClientTransform, IReplicatedMovementHandler::EPredictedAccess::Write);
			FTransform Pushed = ClientTransform->GetLocalFTransformUntracked();
			Pushed.AddToTranslation(FVector(PushedCm, 0.0, 0.0));
			ClientTransform->SetLocalFTransform(Pushed);
			/** The server makes the same move half a second later, as a confirmation held up by a lost packet arrives: the client was right all along. */
			const double PushedAtSeconds = Fixture.ServerContext.World->GetTimeSeconds();
			double FirstLandingAfterSeconds = -1.0;
			Fixture.TickUntil([this, PushedAtSeconds, ClientTransform, &FirstLandingAfterSeconds]()
			{
				const double Since = Fixture.ServerContext.World->GetTimeSeconds() - PushedAtSeconds;
				FirstLandingAfterSeconds = (FirstLandingAfterSeconds < 0.0 && !TimeoutLandingsFor(ClientTransform).IsEmpty()) ? Since : FirstLandingAfterSeconds;
				return Since >= LateSeconds;
			}, 400);
			const int32 LandingsBeforeServerMove = TimeoutLandingsFor(ClientTransform).Num();
			const double MovedCm = FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt);
			const bool bTracked = ClientStateCache->IsTracked(ClientTransform);
			CallOn(Fixture.ServerContext.World, [ServerCube]()
			{
				verse::transform_component* ServerTransform = ServerCube->GetComponentByType<verse::transform_component>();
				FTransform ServerPushed = ServerTransform->GetLocalFTransformUntracked();
				ServerPushed.AddToTranslation(FVector(PushedCm, 0.0, 0.0));
				ServerTransform->SetLocalFTransform(ServerPushed);
			});
			Fixture.Tick(60);
			const double EndCm = FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt + FVector(PushedCm, 0.0, 0.0));
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|right prediction, confirmed late|the server moved %.2f s after the client, pushed %.1f cm, tracked after the write: %d, %d correction(s) before the server's move (the first %.2f s after the write) and %d in all, entity %.2f cm from the server's copy at the end; landings:%s"),
				LateSeconds, MovedCm, bTracked ? 1 : 0, LandingsBeforeServerMove, FirstLandingAfterSeconds, Landings.Num(), EndCm, *DescribeLandings(Landings)));
			TestTrue(FString::Printf(TEXT("the write moved the cube and got it tracked, and nothing took it back before the server's move (%.1f cm then)"), MovedCm), bTracked && MovedCm > PushedCm - 1.0);
			TestEqual(FString::Printf(TEXT("the misprediction timeout did not take the right prediction back before the server's move arrived:%s"), *DescribeCorrections()), Landings.Num(), 0);
			TestTrue(FString::Printf(TEXT("the cube is where the server moved it (%.2f cm from the server's copy)"), EndCm), EndCm < 0.1);
		});

		It("an entity the server was still moving when the client began tracking it is corrected back to where those moves left it", [this]()
		{
			static constexpr int64 Runs = 6;
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestNotNull(TEXT("the client has a state cache"), ClientStateCache))
			{
				return;
			}
			/** A fifth probe, made now: the server moves it a centimetre a tick until the client has tracked its transform for two ticks, so the last moves are still on their way when the tracking begins. */
			verse::predicts_timeout_probe* ServerLate = nullptr;
			verse::entity* ServerLateEntity = nullptr;
			{
				UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
				verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
				ServerLateEntity = (ServerSim != nullptr) ? CreateProbeEntity(ServerSim, ServerLate) : nullptr;
			}
			if (!TestTrue(TEXT("the server made a fifth probe entity"), ServerLateEntity != nullptr && ServerLate != nullptr) || ServerLateEntity == nullptr || ServerLate == nullptr)
			{
				return;
			}
			const verse::transform_component* ServerTransform = ServerLateEntity->GetComponentByType<verse::transform_component>();
			const FVector ServerBefore = ServerTransform->GetGlobalFTransform().GetLocation();
			verse::predicts_timeout_probe* ClientLate = nullptr;
			const verse::transform_component* ClientTransform = nullptr;
			int32 TicksTracked = 0;
			int32 NumMoves = 0;
			const bool bTracked = Fixture.TickUntil([this, ClientStateCache, ServerLate, ServerLateEntity, &ClientLate, &ClientTransform, &TicksTracked, &NumMoves]()
			{
				if (ClientLate == nullptr)
				{
					verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerLateEntity, Fixture.ClientId));
					ClientLate = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::predicts_timeout_probe>() : nullptr;
					ClientTransform = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::transform_component>() : nullptr;
				}
				TicksTracked += (ClientTransform != nullptr && ClientStateCache->IsTracked(ClientTransform)) ? 1 : 0;
				if (TicksTracked >= 2)
				{
					return true;
				}
				CallOn(Fixture.ServerContext.World, [ServerLate]() { ServerLate->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
				++NumMoves;
				return false;
			}, MaxSetupTicks);
			if (!TestTrue(FString::Printf(TEXT("the client began tracking the new entity's transform while the server was moving it (%d moves)"), NumMoves), bTracked && ClientLate != nullptr && NumMoves >= 4) || ClientLate == nullptr || ClientTransform == nullptr)
			{
				return;
			}
			/** Every move has arrived and the stock path applied it: the client's copy stands where the server's does. */
			Fixture.Tick(20);
			const FVector ServerAt = ServerTransform->GetGlobalFTransform().GetLocation();
			const double ArrivedCm = FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt);
			if (!TestTrue(FString::Printf(TEXT("the client's copy stands where the server's moves left it before the client moves it (%.2f cm from the server's copy, which moved %.1f cm)"), ArrivedCm, FVector::Dist(ServerAt, ServerBefore)), ArrivedCm < 0.1 && FVector::Dist(ServerAt, ServerBefore) > 3.0))
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			/** Now the client alone moves it, for a few runs: a change the server never confirms. */
			CallOn(Fixture.ServerContext.World, [ServerLate]() { ServerLate->SetMoveRunsOnClient(verse::FExecutionContext::GetActiveContext(), Runs); });
			double MovedCm = 0.0;
			const bool bBack = Fixture.TickUntil([this, ClientLate, ClientTransform, &ServerAt, &MovedCm]()
			{
				MovedCm = FMath::Max(MovedCm, EntityX(ClientLate) - ServerAt.X);
				return MovedCm >= 0.9 * ProbeMoveCmPerRun && ReadMoveRunsLeft(Fixture.ClientContext.World, ClientLate) == 0 && !TimeoutLandingsFor(ClientTransform).IsEmpty()
					&& FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt) < 0.1;
			}, 120 + MaxCorrectionTicks);
			Fixture.Tick(30);
			const FVector ClientAt = ClientTransform->GetGlobalFTransform().GetLocation();
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|moved by the server while tracking began|the server moved it %.1f cm in %d moves, the client %.1f cm at the farthest, %d correction(s), entity %.2f cm from the server's copy at the end; landings:%s"),
				FVector::Dist(ServerAt, ServerBefore), NumMoves, MovedCm, Landings.Num(), FVector::Dist(ClientAt, ServerAt), *DescribeLandings(MakeArrayView(Landings).Left(8))));
			TestTrue(FString::Printf(TEXT("the client's handler moved the entity (%.1f cm at the farthest)"), MovedCm), MovedCm >= 0.9 * ProbeMoveCmPerRun);
			TestTrue(FString::Printf(TEXT("the misprediction timeout corrected it (%d correction(s)):%s"), Landings.Num(), *DescribeCorrections()), Landings.Num() > 0);
			TestTrue(FString::Printf(TEXT("the entity went back to where the server's own moves left it and stays there (%.2f cm from the server's copy): the states the server sent while the tracking began replaced the one the client held then"), FVector::Dist(ClientAt, ServerAt)), bBack && FVector::Dist(ClientAt, ServerAt) < 0.1);
			TestTrue(FString::Printf(TEXT("the server's copy stayed where its moves left it (%.2f cm)"), FVector::Dist(ServerTransform->GetGlobalFTransform().GetLocation(), ServerAt)), FVector::Dist(ServerTransform->GetGlobalFTransform().GetLocation(), ServerAt) < 0.01);
		});

#if 0 /** Calls predicts_timeout_probe members this stream does not have yet */
		It("a var the server changes while the cache takes no states is left as the server set it", [this]()
		{
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const int64 Before = ReadServerOnly(Fixture.ClientContext.World, ClientStill);
			/** With the switch off the stock path applies the server's payloads and the cache lands none: the still probe's baseline is a seed, and has to follow them all the same. */
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 0);
			CallOn(Fixture.ServerContext.World, [this]() { ServerStill->BumpServerOnly(verse::FExecutionContext::GetActiveContext()); });
			const bool bArrived = Fixture.TickUntil([this, Before]() { return ReadServerOnly(Fixture.ClientContext.World, ClientStill) == Before + 1; }, 60);
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 1);
			Fixture.Tick(MaxCorrectionTicks);
			const int64 After = ReadServerOnly(Fixture.ClientContext.World, ClientStill);
			AddInfo(FString::Printf(TEXT("TIMEOUT|var changed while the cache took no states|%lld -> %lld on the client, %d correction(s)"), static_cast<long long>(Before), static_cast<long long>(After), NumTimeoutCorrectionsFor(ClientStill)));
			TestTrue(TEXT("the server's change reached the client through the stock path within 60 ticks"), bArrived);
			/** A correction may well be made: a resim from a frame before the stock path's write takes the value off the object, and the timeout, judging against the value the server set, puts it back. What may not happen is the value the client held before coming back for good. */
			TestEqual(FString::Printf(TEXT("the client still holds the value the server set, after %d correction(s)"), NumTimeoutCorrectionsFor(ClientStill)), After, Before + 1);
		});
#endif

		It("an entity the server moves while the cache takes no states is corrected back to where that move left it", [this]()
		{
			const verse::transform_component* ServerTransform = ServerStill->GetEntity()->GetComponentByType<verse::transform_component>();
			const verse::transform_component* ClientTransform = ClientStill->GetEntity()->GetComponentByType<verse::transform_component>();
			const FVector ServerBefore = ServerTransform->GetGlobalFTransform().GetLocation();
			/** With the switch off the stock path applies the server's moves and the cache lands none: the entity's baseline is a seed, and has to follow them all the same. */
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 0);
			for (int32 Move = 0; Move < 3; ++Move)
			{
				CallOn(Fixture.ServerContext.World, [this]() { ServerStill->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
				Fixture.Tick(1);
			}
			const bool bArrived = Fixture.TickUntil([ClientTransform, ServerTransform]()
			{
				return FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerTransform->GetGlobalFTransform().GetLocation()) < 0.01;
			}, 60);
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 1);
			const FVector ServerAt = ServerTransform->GetGlobalFTransform().GetLocation();
			if (!TestTrue(FString::Printf(TEXT("the server's moves reached the client through the stock path within 60 ticks (%.1f cm)"), FVector::Dist(ServerAt, ServerBefore)), bArrived && FVector::Dist(ServerAt, ServerBefore) > 2.5))
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			/** Now the client alone moves it: a change the server never confirms. The corrections may start while it still moves. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerStill->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), true); });
			double MovedCm = 0.0;
			Fixture.TickUntil([this, &ServerAt, &MovedCm]()
			{
				MovedCm = FMath::Max(MovedCm, EntityX(ClientStill) - ServerAt.X);
				return MovedCm > 25.0;
			}, 60);
			CallOn(Fixture.ServerContext.World, [this]() { ServerStill->SetMoveOnClient(verse::FExecutionContext::GetActiveContext(), false); });
			const bool bBack = Fixture.TickUntil([this, ClientTransform, &ServerAt]()
			{
				return !TimeoutLandingsFor(ClientTransform).IsEmpty() && FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt) < 0.1;
			}, 60 + MaxCorrectionTicks);
			Fixture.Tick(30);
			const FVector ClientAt = ClientTransform->GetGlobalFTransform().GetLocation();
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|moved while the cache took no states|the server moved it %.1f cm, the client %.1f cm, %d correction(s), entity %.2f cm from the server's copy at the end"),
				FVector::Dist(ServerAt, ServerBefore), MovedCm, Landings.Num(), FVector::Dist(ClientAt, ServerAt)));
			TestTrue(FString::Printf(TEXT("the client's handler moved the entity (%.1f cm at the farthest)"), MovedCm), MovedCm >= 0.9 * ProbeMoveCmPerRun);
			TestTrue(FString::Printf(TEXT("the misprediction timeout corrected it (%d correction(s)):%s"), Landings.Num(), *DescribeCorrections()), Landings.Num() > 0);
			TestTrue(FString::Printf(TEXT("the entity went back to where the server's moves left it and stays there (%.2f cm from the server's copy), not to where it stood before them"), FVector::Dist(ClientAt, ServerAt)), bBack && FVector::Dist(ClientAt, ServerAt) < 0.1);
		});

		It("an entity whose transform replication is off is never corrected: the server would say nothing of it whatever happened to it", [this]()
		{
			const double ServerX = EntityX(ServerStill);
			verse::transform_component* ServerTransform = ServerStill->GetEntity()->GetComponentByType<verse::transform_component>();
			verse::transform_component* ClientTransform = ClientStill->GetEntity()->GetComponentByType<verse::transform_component>();
			/** Switched off on both sides, as a system that drives a transform itself does it: a client cannot see the server's switch. */
			ServerTransform->DisableTransformReplication();
			ClientTransform->DisableTransformReplication();
			Fixture.Tick(10);
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerStill, ClientStill, ServerX);
			Fixture.Tick(MaxCorrectionTicks);
			const double AwayCm = EntityX(ClientStill) - ServerX;
			AddInfo(FString::Printf(TEXT("TIMEOUT|replication off|moved %.1f cm, %d correction(s), entity %.1f cm from the server's position at the end"), MovedCm, TimeoutLandingsFor(ClientTransform).Num(), AwayCm));
			TestTrue(FString::Printf(TEXT("the client's handler moved the entity (%.1f cm)"), MovedCm), MovedCm > 25.0);
			TestEqual(FString::Printf(TEXT("no misprediction-timeout correction:%s"), *DescribeCorrections()), TimeoutLandingsFor(ClientTransform).Num(), 0);
			TestTrue(FString::Printf(TEXT("the entity stays where the client put it (%.1f cm from the server's position)"), AwayCm), AwayCm > 25.0);
		});

		It("an entity whose transform replication the server alone switched off is corrected all the same: a client cannot see the server's switch", [this]()
		{
			const double ServerX = EntityX(ServerStill);
			verse::transform_component* ServerTransform = ServerStill->GetEntity()->GetComponentByType<verse::transform_component>();
			verse::transform_component* ClientTransform = ClientStill->GetEntity()->GetComponentByType<verse::transform_component>();
			/** The known limit, kept visible: the production callers of the server-only switch are the physics replication component, whose entities are not tracked (the case below), and fort_npc_component::SpawnInteropActor. */
			ServerTransform->DisableTransformReplication();
			Fixture.Tick(10);
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerStill, ClientStill, ServerX);
			Fixture.Tick(MaxCorrectionTicks);
			const double AwayCm = EntityX(ClientStill) - ServerX;
			AddInfo(FString::Printf(TEXT("TIMEOUT|replication off on the server alone|moved %.1f cm, %d correction(s), entity %.1f cm from the server's position at the end"), MovedCm, TimeoutLandingsFor(ClientTransform).Num(), AwayCm));
			TestTrue(FString::Printf(TEXT("the misprediction timeout takes the entity back, as it does for any transform the server is silent about:%s"), *DescribeCorrections()), TimeoutLandingsFor(ClientTransform).Num() > 0);
			TestTrue(FString::Printf(TEXT("and the entity is back at the server's position (%.1f cm from it)"), AwayCm), FMath::Abs(AwayCm) < 1.0);
		});

		It("an entity with a physics replication component is not tracked and never corrected: its body is the physics resim's", [this]()
		{
			const double ServerX = EntityX(ServerStill);
			verse::transform_component* ServerTransform = ServerStill->GetEntity()->GetComponentByType<verse::transform_component>();
			verse::transform_component* ClientTransform = ClientStill->GetEntity()->GetComponentByType<verse::transform_component>();
			/** As a mesh that turns dynamic gets it, on both sides; the server's then switches the transform's replication off, which the client's copy cannot see. */
			for (verse::predicts_timeout_probe* Probe : { ServerStill, ClientStill })
			{
				verse::entity* Entity = Probe->GetEntity();
				Entity->AddComponents({ NewObject<verse::physics_replication_component>(Entity, NAME_None, RF_NoFlags) });
			}
			ServerTransform->DisableTransformReplication();
			const UCadenceStateCacheSubsystem* ClientStateCache = Fixture.ClientContext.World->GetSubsystem<UCadenceStateCacheSubsystem>();
			const bool bUntracked = Fixture.TickUntil([ClientStateCache, ClientTransform]() { return ClientStateCache != nullptr && !ClientStateCache->IsTracked(ClientTransform); }, 400);
			if (!TestTrue(TEXT("the client stops tracking the transform of an entity with a physics replication component within 400 frames"), bUntracked))
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerStill, ClientStill, ServerX);
			Fixture.Tick(MaxCorrectionTicks);
			const double AwayCm = EntityX(ClientStill) - ServerX;
			AddInfo(FString::Printf(TEXT("TIMEOUT|physics replication component|moved %.1f cm, %d correction(s), entity %.1f cm from the server's position at the end"), MovedCm, TimeoutLandingsFor(ClientTransform).Num(), AwayCm));
			TestTrue(FString::Printf(TEXT("the client's handler moved the entity (%.1f cm)"), MovedCm), MovedCm > 25.0);
			TestTrue(TEXT("the transform is still not tracked after the predicted move"), !ClientStateCache->IsTracked(ClientTransform));
			TestEqual(FString::Printf(TEXT("no misprediction-timeout correction:%s"), *DescribeCorrections()), TimeoutLandingsFor(ClientTransform).Num(), 0);
			TestTrue(FString::Printf(TEXT("the entity stays where the client put it (%.1f cm from the server's position)"), AwayCm), AwayCm > 25.0);
		});

		It("a var only the client changes is corrected on an object the server has sent nothing for since the client began predicting it", [this]()
		{
			/** No payload asks for it: the still probe's client runs change the var of their own accord, so the cache has heard nothing of the probe since it began tracking it, and what the client goes back to is what the payloads before that carried. */
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			verse::predicts_timeout_probe::UnaskedBumper = ClientStill;
			ON_SCOPE_EXIT
			{
				verse::predicts_timeout_probe::UnaskedBumper = nullptr;
			};
			const bool bBumped = Fixture.TickUntil([this]() { return ReadClientOnly(Fixture.ClientContext.World, ClientStill) > 0; }, 120);
			if (!TestTrue(TEXT("the client's handler bumped the var the server never changes within 120 frames"), bBumped))
			{
				return;
			}
			int64 HighestBefore = 0;
			const bool bCorrected = Fixture.TickUntil([this, &HighestBefore]()
			{
				if (NumTimeoutCorrectionsFor(ClientStill) > 0)
				{
					return true;
				}
				HighestBefore = FMath::Max(HighestBefore, ReadClientOnly(Fixture.ClientContext.World, ClientStill));
				return false;
			}, MaxCorrectionTicks);
			if (!TestTrue(FString::Printf(TEXT("the var was corrected by the misprediction timeout within %d ticks:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected))
			{
				return;
			}
			/** From the first correction on the var is held: each correction takes it back to the server's value and a bump for each frame its resim ran, and it climbs on until the next one a time limit later. */
			Fixture.Tick(2);
			int64 HighestAfter = 0;
			for (int32 Tick = 0; Tick < 60; ++Tick)
			{
				Fixture.Tick(1);
				HighestAfter = FMath::Max(HighestAfter, ReadClientOnly(Fixture.ClientContext.World, ClientStill));
			}
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientStill);
			/** In a frame run in parts a handler runs once in each part, so a frame may bump it twice. */
			const int64 AllowedBumps = (UE::Cadence::Tests::IsAlignmentFromClientState() ? 2 : 1) * static_cast<int64>(DeepestLanding(Landings) + LongestGap(Landings) + 2);
			AddInfo(FString::Printf(TEXT("TIMEOUT|var, nothing sent|climbed to %lld before the first correction, at most %lld after it (%lld allowed), %d correction(s):%s"), static_cast<long long>(HighestBefore), static_cast<long long>(HighestAfter), static_cast<long long>(AllowedBumps), Landings.Num(), *DescribeLandings(Landings)));
			TestTrue(FString::Printf(TEXT("the correction came again while the client kept changing the var (%d correction(s))"), Landings.Num()), Landings.Num() >= 2);
			TestTrue(FString::Printf(TEXT("the var had climbed to %lld before the first correction and never stood further from the server's 0 afterwards than a correction's resimulated frames and the wait for the next one bumped it (%lld at most, %lld allowed)"), static_cast<long long>(HighestBefore), static_cast<long long>(HighestAfter), static_cast<long long>(AllowedBumps)), HighestBefore >= 3 && HighestAfter <= AllowedBumps);
			TestEqual(TEXT("the server's copy of the var never changed"), ReadClientOnly(Fixture.ServerContext.World, ServerStill), static_cast<int64>(0));
		});
	});

	/** The variable tick alone: cadence.Resim.ForceSkip defers its game-thread drive, and only there does a change wait for the server to be heard again. */
	DefineForCadenceMode(UE::Cadence::Tests::ECadenceMode::VariableTick, [this]()
	{
		auto RunDeferred = [this](bool bSilentFirst, int32 DeferredTicks, bool bLandsLive, bool bNeverHeard = false, bool bSilentWhileDeferred = false)
		{
			static constexpr int32 SilentTicks = 300;
			/** The mover heard two states of the server's in the setup; the still probe heard none, and its last real state is the one kept from before the first predicted write. */
			verse::predicts_timeout_probe* ServerProbe = bNeverHeard ? ServerStill : ServerMover;
			const verse::predicts_timeout_probe* ClientProbe = bNeverHeard ? ClientStill : ClientMover;
			const double ServerX = EntityX(ServerProbe);
			const UObject* ClientTransform = ClientProbe->GetEntity()->GetComponentByType<verse::transform_component>();
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the entity's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerProbe, ClientProbe, ServerX);
			if (!TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves, and stopped (%.1f cm, %d correction(s) so far)"), MovedCm, TimeoutLandingsFor(ClientTransform).Num()), MovedCm > 25.0 && TimeoutLandingsFor(ClientTransform).IsEmpty()))
			{
				return;
			}
			ON_SCOPE_EXIT
			{
				Fixture.ServerDropChance = 0.0f;
			};
			if (bSilentFirst || bSilentWhileDeferred)
			{
				ExpectWarningsOfALongSilence();
			}
			if (bSilentFirst)
			{
				/** The change falls due only once the server is heard again, the move by then older than the history. */
				SilenceServer();
				Fixture.Tick(SilentTicks);
				Fixture.ServerDropChance = 0.0f;
			}
			/** Every drive is held back, as the resim guard or the frame budget hold one back: the correction is judged and lands, and no resim applies it yet. */
			Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 1);
			FPlaceTrace Trace;
			SamplePlace(Trace, *ClientStateCache, ClientProbe, ServerX);
			for (int32 Tick = 0; Tick < DeferredTicks; ++Tick)
			{
				/** The correction has landed by then; from here nothing is heard from the server until the drives run again, so nothing dates the change a second time while it waits. */
				if (bSilentWhileDeferred && Tick == 40)
				{
					SilenceServer();
				}
				Fixture.Tick(1);
				SamplePlace(Trace, *ClientStateCache, ClientProbe, ServerX);
			}
			const int32 LandingsDeferred = TimeoutLandingsFor(ClientTransform).Num();
			const double DeferredCm = Trace.SimEnd;
			Fixture.ServerDropChance = 0.0f;
			Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 0);
			if (!TestTrue(FString::Printf(TEXT("the correction landed while every drive was deferred (%d correction(s), the entity %.1f cm away)"), LandingsDeferred, DeferredCm), LandingsDeferred > 0))
			{
				return;
			}
			/** A correction in the history leaves the entity away until a drive runs; one in the live slot shows at once when nothing else waits for a drive. */
			if (!bLandsLive && !TestTrue(FString::Printf(TEXT("the entity still stood away while every drive was deferred (%.1f cm)"), DeferredCm), FMath::Abs(DeferredCm) > 5.0))
			{
				return;
			}
			int32 TicksToBack = 0;
			const bool bBack = Fixture.TickUntil([&Trace, ClientStateCache, ClientProbe, ServerX, &TicksToBack]()
			{
				++TicksToBack;
				SamplePlace(Trace, *ClientStateCache, ClientProbe, ServerX);
				return FMath::Abs(Trace.SimEnd) < 1.0;
			}, MaxCorrectionTicks);
			for (int32 Tick = 0; Tick < 90; ++Tick)
			{
				Fixture.Tick(1);
				SamplePlace(Trace, *ClientStateCache, ClientProbe, ServerX);
			}
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientTransform);
			AddInfo(FString::Printf(TEXT("TIMEOUT|drive deferred|%smoved %.1f cm, %d correction(s), %d of them while deferred, %d in the live slot, back %d tick(s) after the drives ran again, simulated %.1f cm and drawn %.1f cm from the server's position at the end, largest drawn step %.1f cm"),
				bSilentFirst ? TEXT("server silent first, ") : TEXT(""), MovedCm, Landings.Num(), LandingsDeferred, NumLiveLandings(Landings), TicksToBack, Trace.SimEnd, Trace.DrawnEnd, Trace.DrawnMaxStep));
			TestTrue(FString::Printf(TEXT("the entity went back to the server's position once a drive ran (%.1f cm from it):%s"), Trace.SimEnd, *DescribeCorrections()), bBack);
			/** The correction that waited is the one applied: a later one would take another time limit to fall due. */
			TestTrue(FString::Printf(TEXT("it was back %d tick(s) after the drives ran again, sooner than another correction could fall due"), TicksToBack), bLandsLive || TicksToBack <= 4);
			TestTrue(FString::Printf(TEXT("it stayed there (%.1f cm from it at the end)"), Trace.SimEnd), FMath::Abs(Trace.SimEnd) < 1.0);
			if (bLandsLive)
			{
				TestTrue(FString::Printf(TEXT("a correction landed in the live slot, where a source a resim plays back takes it (%d of %d)"), NumLiveLandings(Landings), Landings.Num()), NumLiveLandings(Landings) > 0);
			}
			else
			{
				TestEqual(TEXT("no correction landed in the live slot"), NumLiveLandings(Landings), 0);
				TestTrue(FString::Printf(TEXT("the drawn entity never stepped by more than a quarter of the move in one tick (%.1f of %.1f cm): the correction fades"), Trace.DrawnMaxStep, MovedCm), Trace.DrawnMaxStep < 0.25 * MovedCm);
			}
		};
		It("a correction whose drive is deferred holds once a drive runs", [RunDeferred]()
		{
			RunDeferred(false, 40, false);
		});
		It("a correction of an entity whose last predicted write left the history is made at the head, and holds through deferred drives", [RunDeferred]()
		{
			RunDeferred(true, 40, true);
		});
		It("a correction whose drive is deferred for longer than the history is made again at the head, and holds", [RunDeferred]()
		{
			RunDeferred(false, 330, true);
		});
		It("a correction of an entity the server never moved, deferred for longer than the history, is made again at the head, and holds", [RunDeferred]()
		{
			RunDeferred(false, 330, true, /*bNeverHeard*/ true);
		});
		It("a correction of an entity the server never moved, deferred for longer than the history while the server is silent, is made again once the server is heard, and holds", [RunDeferred]()
		{
			RunDeferred(false, 330, true, /*bNeverHeard*/ true, /*bSilentWhileDeferred*/ true);
		});
		It("an entity whose last server state arrived older than the history is still corrected when the client alone moves it afterwards", [this]()
		{
			static constexpr int32 FramesBack = 200;
			const double ServerX = EntityX(ServerMover);
			const verse::transform_component* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			AddExpectedMessage(TEXT("the oldest capture held"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0, false);
			/** Long enough for the frame the late state names to be newer than the mover's last real state and older than every capture held. */
			Fixture.Tick(FramesBack + 60);
			FCadenceSourceState Standing;
			const FCadenceFrameMeta* Meta = ClientStateCache->FindFrameMeta(ClientFrame() - FramesBack);
			const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the head's capture and the clock of a frame older than every capture are held"), ClientStateCache->ReadCapturedState(ClientTransform, ClientFrame(), Standing) && Meta != nullptr && Meta->ServerStamp != INDEX_NONE && StepSeconds > 0.0) || Meta == nullptr)
			{
				return;
			}
			/** The server's transform of that old instant arrives only now, and it is where the entity stands: the head takes it and nothing moves. */
			const uint64 PastHistoryBefore = ClientStateCache->GetCounters().NumPastHistoryArrivals;
			const int64 Stamp = UCadenceSubsystem::EncodeStamp(Meta->ServerStamp, Meta->CarrySeconds / StepSeconds);
			ClientStateCache->TryConsumeAuthoritativeState(ClientTransform, static_cast<int32>(Stamp), Standing.Summary.X, Standing.Summary.R, &Standing.Summary.S, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("the late state was older than the history and the head took it"), ClientStateCache->GetCounters().NumPastHistoryArrivals > PastHistoryBefore))
			{
				return;
			}
			Fixture.Tick(10);
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerMover, ClientMover, ServerX);
			const bool bBack = Fixture.TickUntil([this, ClientTransform, ServerX]() { return !TimeoutLandingsFor(ClientTransform).IsEmpty() && FMath::Abs(EntityX(ClientMover) - ServerX) < 1.0; }, MaxCorrectionTicks);
			Fixture.Tick(30);
			const double EndCm = EntityX(ClientMover) - ServerX;
			AddInfo(FString::Printf(TEXT("TIMEOUT|after a state older than the history|moved %.1f cm, %d correction(s), entity %.1f cm from the server's position at the end"), MovedCm, TimeoutLandingsFor(ClientTransform).Num(), EndCm));
			TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves (%.1f cm)"), MovedCm), MovedCm > 25.0);
			TestTrue(FString::Printf(TEXT("the misprediction timeout corrected it within %d ticks, the late state's age left out of the source's delivery lag (%d correction(s)):%s"), MaxCorrectionTicks, TimeoutLandingsFor(ClientTransform).Num(), *DescribeCorrections()), bBack);
			TestTrue(FString::Printf(TEXT("it stayed at the server's position (%.1f cm from it at the end)"), EndCm), FMath::Abs(EndCm) < 1.0);
		});
		It("a real state that lands while a correction waits for its drive moves the entity from there, and is not lost", [this]()
		{
			const double ServerX = EntityX(ServerMover);
			const verse::transform_component* ServerTransform = ServerMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const verse::transform_component* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerMover, ClientMover, ServerX);
			if (!TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves, and stopped (%.1f cm, %d correction(s) so far)"), MovedCm, TimeoutLandingsFor(ClientTransform).Num()), MovedCm > 25.0 && TimeoutLandingsFor(ClientTransform).IsEmpty()))
			{
				return;
			}
			/** Every drive is held back from here: the correction lands in the history and waits. */
			Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 1);
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform]() { return !TimeoutLandingsFor(ClientTransform).IsEmpty(); }, MaxCorrectionTicks);
			if (!TestTrue(FString::Printf(TEXT("the move was corrected by the misprediction timeout within %d ticks:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected))
			{
				return;
			}
			const uint64 CorrectionSlot = TimeoutLandingsFor(ClientTransform)[0].Landing;

			/** The server moves the entity now: its state lands while the correction still waits, withdraws it, and is claimed as for any source the resim recomputes. */
			ClientCorrections.Reset();
			CallOn(Fixture.ServerContext.World, [this]() { ServerMover->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
			Fixture.Tick(30);
			uint64 RealSlot = TNumericLimits<uint64>::Max();
			for (const FCadenceCorrectionReport& Report : ClientCorrections) //-V1078
			{
				if (Report.Object == ClientTransform && !Report.bOpaque && !Report.bTimeoutCorrected && Report.Dropped == ECadenceDroppedArrival::None)
				{
					RealSlot = FMath::Min(RealSlot, Report.LocalFrame);
				}
			}
			const double WaitingCm = EntityX(ClientMover) - ServerX;
			if (!TestTrue(FString::Printf(TEXT("the server's move landed while the correction waited for a drive (the move at lf=%lld, the correction at lf=%llu, the entity %.1f cm away):%s"),
				(RealSlot != TNumericLimits<uint64>::Max()) ? static_cast<long long>(RealSlot) : -1ll, static_cast<unsigned long long>(CorrectionSlot), WaitingCm, *DescribeCorrections()), RealSlot != TNumericLimits<uint64>::Max() && FMath::Abs(WaitingCm) > 5.0))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 0);
			Fixture.Tick(30);
			const FVector ServerAt = ServerTransform->GetGlobalFTransform().GetLocation();
			const FVector ClientAt = ClientTransform->GetGlobalFTransform().GetLocation();
			AddInfo(FString::Printf(TEXT("TIMEOUT|real state beside a waiting correction|correction at lf=%llu, the server's move at lf=%llu, entity %.1f cm away while both waited and %.2f cm from the server's copy once a drive ran"),
				static_cast<unsigned long long>(CorrectionSlot), static_cast<unsigned long long>(RealSlot), WaitingCm, FVector::Dist(ClientAt, ServerAt)));
			TestTrue(FString::Printf(TEXT("once a drive ran the entity stands where the server moved it (%.2f cm from the server's copy)"), FVector::Dist(ClientAt, ServerAt)), FVector::Dist(ClientAt, ServerAt) < 0.1);
		});
		It("a correction that waits behind an earlier state of the entity's other channel is applied all the same", [this]()
		{
			const double ServerX = EntityX(ServerMover);
			const UObject* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			/** Nothing else may wait for a drive: another object's state at another frame makes the drive resimulate whatever this entity's target says. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			Fixture.Tick(30);
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerMover, ClientMover, ServerX);
			if (!TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves, and stopped (%.1f cm, %d correction(s) so far)"), MovedCm, TimeoutLandingsFor(ClientTransform).Num()), MovedCm > 25.0 && TimeoutLandingsFor(ClientTransform).IsEmpty()))
			{
				return;
			}
			/** Every drive is held back from here: the correction lands and waits. */
			Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 1);
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform]() { return !TimeoutLandingsFor(ClientTransform).IsEmpty(); }, MaxCorrectionTicks);
			if (!TestTrue(FString::Printf(TEXT("the move was corrected by the misprediction timeout within %d ticks:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected))
			{
				return;
			}
			const uint64 CorrectionSlot = TimeoutLandingsFor(ClientTransform)[0].Landing;
			/** A state of the entity's other channel at an earlier frame, the very bytes the client recorded there: it agrees with the prediction, so on its own it leaves a drive nothing to resimulate. */
			const uint64 EarlierSlot = CorrectionSlot - 2;
			TArray<uint8> Recorded;
			ClientStateCache->ReadOpaqueState(ClientTransform, EarlierSlot, Recorded);
			const bool bTaken = ClientStateCache->TryConsumeAuthoritativeOpaqueState(ClientTransform, EarlierSlot, Recorded);
			Fixture.Tick(2);
			const double WaitingCm = EntityX(ClientMover) - ServerX;
			if (!TestTrue(FString::Printf(TEXT("the cache took the earlier state while the correction waited, the entity still away (%.1f cm)"), WaitingCm), bTaken && FMath::Abs(WaitingCm) > 5.0))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 0);
			Fixture.Tick(30);
			const double EndCm = EntityX(ClientMover) - ServerX;
			AddInfo(FString::Printf(TEXT("TIMEOUT|correction behind the other channel|correction at lf=%llu, the other channel's state at lf=%llu, entity %.1f cm away while both waited and %.1f cm once a drive ran"),
				static_cast<unsigned long long>(CorrectionSlot), static_cast<unsigned long long>(EarlierSlot), WaitingCm, EndCm));
			TestTrue(FString::Printf(TEXT("once a drive ran the entity stands at the server's position (%.1f cm from it): the correction was resimulated, not skipped with the state that agreed"), EndCm), FMath::Abs(EndCm) < 1.0);
		});
		It("a late state that agrees with the prediction at its own frame still takes the correction made before it off the object", [this]()
		{
			UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestNotNull(TEXT("the client has a state cache"), ClientStateCache))
			{
				return;
			}
			/** Nothing else may wait for a drive: another object's state at another frame makes the drive resimulate whatever the late state's target says. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			Fixture.Tick(30);
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			/** The still probe's client runs change its var of their own accord until the first correction, so every capture a resim can start from holds a changed var; then they leave it alone. */
			verse::predicts_timeout_probe::UnaskedBumper = ClientStill;
			ON_SCOPE_EXIT
			{
				verse::predicts_timeout_probe::UnaskedBumper = nullptr;
			};
			const bool bFirst = Fixture.TickUntil([this]() { return NumTimeoutCorrectionsFor(ClientStill) > 0; }, 120 + MaxCorrectionTicks);
			verse::predicts_timeout_probe::UnaskedBumper = nullptr;
			/** Left alone, the var is corrected to the server's 0 and rests there. */
			int32 TicksAtRest = 0;
			const bool bAtRest = bFirst && Fixture.TickUntil([this, &TicksAtRest]()
			{
				TicksAtRest = (ReadClientOnly(Fixture.ClientContext.World, ClientStill) == 0) ? TicksAtRest + 1 : 0;
				return TicksAtRest >= 3;
			}, MaxCorrectionTicks);
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientStill);
			if (!TestTrue(FString::Printf(TEXT("the var the client changed and left was corrected to the server's 0 and rests there (%d correction(s)):%s"), Landings.Num(), *DescribeCorrections()), bAtRest && !Landings.IsEmpty()))
			{
				return;
			}
			const uint64 CorrectionSlot = Landings.Last().Landing;
			/** The server's state of an earlier frame arrives only now, the very bytes the client recorded there: the server had made the change too, and its state was late. It agrees with the prediction at its own frame, so the aligned compare finds nothing to resimulate there. */
			const uint64 EarlierSlot = CorrectionSlot - 2;
			TArray<uint8> Recorded;
			const bool bRecorded = ClientStateCache->ReadOpaqueState(ClientStill, EarlierSlot, Recorded);
			const bool bTaken = bRecorded && ClientStateCache->TryConsumeAuthoritativeOpaqueState(ClientStill, EarlierSlot, Recorded);
			Fixture.Tick(2);
			const int64 After = ReadClientOnly(Fixture.ClientContext.World, ClientStill);
			TArray<uint8> Now;
			const bool bRead = ClientStateCache->ReadOpaqueState(ClientStill, ClientFrame(), Now);
			AddInfo(FString::Printf(TEXT("TIMEOUT|late state that agrees|%d correction(s), the last at lf=%llu, the late state at lf=%llu, the var at %lld two ticks after it"),
				Landings.Num(), static_cast<unsigned long long>(CorrectionSlot), static_cast<unsigned long long>(EarlierSlot), static_cast<long long>(After)));
			TestTrue(TEXT("the cache took the late state"), bTaken);
			TestTrue(FString::Printf(TEXT("two ticks after the late state the var is off the server's old 0 again (%lld) and the object's vars are the ones that state confirmed: the correction made before it was resimulated off the object, not left on it because the state agreed with the prediction"), static_cast<long long>(After)), After > 0 && bRead && Now == Recorded);
		});
		It("two late states that agree with the prediction still take a correction off the object when the drive they wait for is deferred", [this]()
		{
			UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestNotNull(TEXT("the client has a state cache"), ClientStateCache))
			{
				return;
			}
			/** Nothing else may wait for a drive: another object's state at another frame makes the drive resimulate whatever the late states' target says. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			Fixture.Tick(30);
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			/** As the spec before this one: the still probe's client runs change its var until the first correction, then leave it alone, and it comes to rest at the server's 0. */
			verse::predicts_timeout_probe::UnaskedBumper = ClientStill;
			ON_SCOPE_EXIT
			{
				verse::predicts_timeout_probe::UnaskedBumper = nullptr;
			};
			const bool bFirst = Fixture.TickUntil([this]() { return NumTimeoutCorrectionsFor(ClientStill) > 0; }, 120 + MaxCorrectionTicks);
			verse::predicts_timeout_probe::UnaskedBumper = nullptr;
			int32 TicksAtRest = 0;
			const bool bAtRest = bFirst && Fixture.TickUntil([this, &TicksAtRest]()
			{
				TicksAtRest = (ReadClientOnly(Fixture.ClientContext.World, ClientStill) == 0) ? TicksAtRest + 1 : 0;
				return TicksAtRest >= 3;
			}, MaxCorrectionTicks);
			const TArray<FTimeoutLanding> Landings = TimeoutLandingsFor(ClientStill);
			if (!TestTrue(FString::Printf(TEXT("the var the client changed and left was corrected to the server's 0 and rests there (%d correction(s)):%s"), Landings.Num(), *DescribeCorrections()), bAtRest && !Landings.IsEmpty()))
			{
				return;
			}
			const uint64 CorrectionSlot = Landings.Last().Landing;
			/** Every drive is held back from here. Two states of earlier frames arrive, each the very bytes the client recorded there: the first takes the correction back, the second merges onto its target, and the wait moves that target to the newer of the two. */
			Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 1);
			const uint64 OlderSlot = CorrectionSlot - 4;
			const uint64 NewerSlot = CorrectionSlot - 2;
			TArray<uint8> RecordedOlder;
			TArray<uint8> RecordedNewer;
			const bool bRecorded = ClientStateCache->ReadOpaqueState(ClientStill, OlderSlot, RecordedOlder) && ClientStateCache->ReadOpaqueState(ClientStill, NewerSlot, RecordedNewer);
			const bool bTaken = bRecorded && ClientStateCache->TryConsumeAuthoritativeOpaqueState(ClientStill, OlderSlot, RecordedOlder) && ClientStateCache->TryConsumeAuthoritativeOpaqueState(ClientStill, NewerSlot, RecordedNewer);
			Fixture.Tick(3);
			Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 0);
			Fixture.Tick(3);
			const int64 After = ReadClientOnly(Fixture.ClientContext.World, ClientStill);
			TArray<uint8> Now;
			const bool bRead = ClientStateCache->ReadOpaqueState(ClientStill, ClientFrame(), Now);
			AddInfo(FString::Printf(TEXT("TIMEOUT|two late states, drive deferred|%d correction(s), the last at lf=%llu, the late states at lf=%llu and lf=%llu, the var at %lld once a drive ran"),
				Landings.Num(), static_cast<unsigned long long>(CorrectionSlot), static_cast<unsigned long long>(OlderSlot), static_cast<unsigned long long>(NewerSlot), static_cast<long long>(After)));
			TestTrue(TEXT("the cache took both late states"), bTaken);
			TestTrue(FString::Printf(TEXT("once a drive ran the var is off the server's old 0 again (%lld) and the object's vars are the ones the newer state confirmed: the correction was resimulated off the object, though the wait moved the target to a state that agrees with the prediction"), static_cast<long long>(After)), After > 0 && bRead && Now == RecordedNewer);
		});
		It("a real transform that lands in a correction's own slot and agrees with what the client predicted there takes the correction off the entity", [this]()
		{
			const double ServerX = EntityX(ServerMover);
			const verse::transform_component* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)) || ClientStateCache == nullptr)
			{
				return;
			}
			/** Nothing else may wait for a drive: another object's state at another frame makes the drive resimulate whatever this entity's target says. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerClock->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), false); });
			Fixture.Tick(30);
			ClientCorrections.Reset();
			ClientTimeoutLandings.Reset();
			const double MovedCm = MakeMoveThatEnds(ServerMover, ClientMover, ServerX);
			if (!TestTrue(FString::Printf(TEXT("the client's handler moved the entity the server never moves, and stopped (%.1f cm, %d correction(s) so far)"), MovedCm, TimeoutLandingsFor(ClientTransform).Num()), MovedCm > 25.0 && TimeoutLandingsFor(ClientTransform).IsEmpty()))
			{
				return;
			}
			const bool bCorrected = Fixture.TickUntil([this, ClientTransform, ServerX]() { return !TimeoutLandingsFor(ClientTransform).IsEmpty() && FMath::Abs(EntityX(ClientMover) - ServerX) < 1.0; }, MaxCorrectionTicks);
			Fixture.Tick(2);
			if (!TestTrue(FString::Printf(TEXT("the move was corrected by the misprediction timeout within %d ticks:%s"), MaxCorrectionTicks, *DescribeCorrections()), bCorrected))
			{
				return;
			}
			const uint64 CorrectionSlot = TimeoutLandingsFor(ClientTransform).Last().Landing;
			/** The pose the client had predicted for the correction's slot is the one the capture before it holds, the move having ended; the slot's own clock is the instant the late transform is stamped with. */
			FCadenceSourceState Predicted;
			const FCadenceFrameMeta* Meta = ClientStateCache->FindFrameMeta(CorrectionSlot);
			const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(Fixture.ClientContext.World);
			if (!TestTrue(TEXT("the capture before the correction's slot and that slot's clock are held"), ClientStateCache->ReadCapturedState(ClientTransform, CorrectionSlot - 1, Predicted) && Meta != nullptr && Meta->ServerStamp != INDEX_NONE && StepSeconds > 0.0) || Meta == nullptr)
			{
				return;
			}
			/** The server's transform of that instant arrives only now, and it is the pose the client predicted: the server had made the move too. It lands in the correction's own slot, so it clears no correction after it, and it agrees with the prediction kept there from before the correction. */
			ClientCorrections.Reset();
			const int64 Stamp = UCadenceSubsystem::EncodeStamp(Meta->ServerStamp, Meta->CarrySeconds / StepSeconds);
			const bool bTaken = ClientStateCache->TryConsumeAuthoritativeState(ClientTransform, static_cast<int32>(Stamp), Predicted.Summary.X, Predicted.Summary.R, &Predicted.Summary.S, nullptr, nullptr, nullptr);
			uint64 RealSlot = TNumericLimits<uint64>::Max();
			for (const FCadenceCorrectionReport& Report : ClientCorrections) //-V1078
			{
				if (Report.Object == ClientTransform && !Report.bOpaque && !Report.bTimeoutCorrected && Report.Dropped == ECadenceDroppedArrival::None)
				{
					RealSlot = FMath::Min(RealSlot, Report.LocalFrame);
				}
			}
			Fixture.Tick(3);
			const double EndCm = EntityX(ClientMover) - ServerX;
			AddInfo(FString::Printf(TEXT("TIMEOUT|real transform in the correction's own slot|correction at lf=%llu, the late transform at lf=%lld, moved %.1f cm, entity %.1f cm from the server's copy three ticks after it"),
				static_cast<unsigned long long>(CorrectionSlot), (RealSlot != TNumericLimits<uint64>::Max()) ? static_cast<long long>(RealSlot) : -1ll, MovedCm, EndCm));
			TestTrue(FString::Printf(TEXT("the cache took the late transform into the correction's own slot (lf=%lld, the correction at lf=%llu)"), (RealSlot != TNumericLimits<uint64>::Max()) ? static_cast<long long>(RealSlot) : -1ll, static_cast<unsigned long long>(CorrectionSlot)), bTaken && RealSlot == CorrectionSlot);
			TestTrue(FString::Printf(TEXT("three ticks later the entity stands where that transform put it (%.1f of %.1f cm): the correction was resimulated off it, not left on it because the transform agreed with the prediction kept from before the correction"), EndCm, MovedCm), FMath::Abs(EndCm - MovedCm) < 1.0);
		});
	});

	/** Variable tick only: a move of the tick offset shifts the held frame clocks but leaves landed states in their slots, so the server's next state can map before the last one, and the client must still end on it. */
	DefineForCadenceMode(UE::Cadence::Tests::ECadenceMode::VariableTick, [this]()
	{
		if constexpr (bProbeHasServerOnlyVar<verse::predicts_timeout_probe>)
		{
			It("the server's newest state of a var stays the client's when it lands before an older one after the tick offset moved", [this]()
			{
				APlayerController* ClientController = Fixture.ClientContext.World->GetFirstPlayerController();
				CADENCE_TEST_NOT_NULL(TEXT("The client's player controller"), ClientController);
				const UCadenceSubsystem* ClientDriver = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
				CADENCE_TEST_NOT_NULL(TEXT("The client's Cadence"), ClientDriver);
				/** The move is past the input send window on purpose, which Cadence warns of. */
				AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

				/** One state the client takes, then a move of the offset by more steps than the server sends its next state apart from it, then that next state, and no more. */
				const int64 Landed = ReadServerOnly(Fixture.ServerContext.World, ServerSilent) + 1;
				BumpServerOnly(Fixture.ServerContext.World, ServerSilent);
				const bool bLanded = Fixture.TickUntil([this, Landed]() { return ReadServerOnly(Fixture.ClientContext.World, ClientSilent) == Landed; }, MaxSetupTicks);
				if (!TestTrue(FString::Printf(TEXT("the client took the server's var %lld"), static_cast<long long>(Landed)), bLanded))
				{
					return;
				}
				const uint64 MovesBefore = ClientDriver->GetDriverStats().TotalOffsetMoves;
				const int32 ReportsBeforeMove = ClientCorrections.Num();
				const int32 TimeoutsBeforeMove = TimeoutLandingsFor(ClientSilent).Num();
				const TArray<uint64> OlderLandings = ReceivedOpaqueLandingsFor(ClientSilent, 0);
				ClientController->SetNetworkPhysicsTickOffset(ClientController->GetNetworkPhysicsTickOffset() + OffsetMoveSteps, true, ClientController->GetNetworkPhysicsTickOffsetLastAssignedTime());
				BumpServerOnly(Fixture.ServerContext.World, ServerSilent);
				const int64 Newest = ReadServerOnly(Fixture.ServerContext.World, ServerSilent);
				Fixture.Tick(MaxCorrectionTicks);

				const TArray<uint64> NewerLandings = ReceivedOpaqueLandingsFor(ClientSilent, ReportsBeforeMove);
				const int64 OlderSlot = OlderLandings.IsEmpty() ? INDEX_NONE : static_cast<int64>(OlderLandings.Last());
				const int64 NewerSlot = NewerLandings.IsEmpty() ? INDEX_NONE : static_cast<int64>(NewerLandings[0]);
				const int64 Ended = ReadServerOnly(Fixture.ClientContext.World, ClientSilent);
				AddInfo(FString::Printf(TEXT("OFFSET|newer state before an older one|%llu offset move(s), the largest %d step(s); state %lld landed at lf=%lld before the move, state %lld at lf=%lld after it; the client ends on %lld"),
					static_cast<unsigned long long>(ClientDriver->GetDriverStats().TotalOffsetMoves - MovesBefore), ClientDriver->GetDriverStats().MaxOffsetMoveSteps,
					static_cast<long long>(Landed), static_cast<long long>(OlderSlot), static_cast<long long>(Newest), static_cast<long long>(NewerSlot), static_cast<long long>(Ended)));
				TestTrue(FString::Printf(TEXT("the client's Cadence saw the offset move by %d steps"), OffsetMoveSteps), ClientDriver->GetDriverStats().TotalOffsetMoves > MovesBefore && ClientDriver->GetDriverStats().MaxOffsetMoveSteps >= OffsetMoveSteps);
				TestFalse(TEXT("the server's newest state reached the client's state cache after the move"), NewerLandings.IsEmpty());
				/** The case is only the one it names while the move puts the newer state first; a change that lands it elsewhere has to restate this, not pass by missing it. */
				TestTrue(FString::Printf(TEXT("the newer state landed in an earlier slot than the older one (lf=%lld before lf=%lld)"), static_cast<long long>(NewerSlot), static_cast<long long>(OlderSlot)), NewerSlot != INDEX_NONE && OlderSlot != INDEX_NONE && NewerSlot < OlderSlot);
				TestEqual(TEXT("the client's copy of the var ends on the server's newest state"), Ended, Newest);
				/** The resim has to leave the newest state there by itself: a misprediction timeout that put it back would hide a resim that replayed the older one. */
				TestEqual(TEXT("misprediction timeouts the var needed after the move"), TimeoutLandingsFor(ClientSilent).Num() - TimeoutsBeforeMove, 0);
			});
		}

		/** For a transform only replication carries, and for one that also travels with a <predicts> payload and so waits for the payload stream and lands in its slots. */
		const auto DefineNewestPositionWins = [this](bool bTravelsWithPayload)
		{
			It(bTravelsWithPayload ? "the server's newest position of an entity whose transform travels with a <predicts> payload stays the client's when it lands before an older one after the tick offset moved" : "the server's newest position of an entity stays the client's when it lands before an older one after the tick offset moved", [this, bTravelsWithPayload]()
			{
				APlayerController* ClientController = Fixture.ClientContext.World->GetFirstPlayerController();
				CADENCE_TEST_NOT_NULL(TEXT("The client's player controller"), ClientController);
				const UCadenceSubsystem* ClientDriver = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
				CADENCE_TEST_NOT_NULL(TEXT("The client's Cadence"), ClientDriver);
				const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
				const verse::transform_component* ServerTransform = ServerMover->GetEntity()->GetComponentByType<verse::transform_component>();
				const verse::transform_component* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
				if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)))
				{
					return;
				}
				/** The move is past the input send window on purpose, which Cadence warns of. */
				AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

				/** A predicted move first, which makes the transform the replay's so the server's moves land against a prediction; it ends well before the frames those land in. */
				static constexpr int32 TicksPastOwnMove = 20;
				if (bTravelsWithPayload)
				{
					/** Made by both sides from the handler, its transform reaches the client in the payload too: from here on a replicated transform of the entity waits for the payload stream. */
					CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnBoth(verse::FExecutionContext::GetActiveContext(), true); });
					Fixture.Tick(40);
					CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnBoth(verse::FExecutionContext::GetActiveContext(), false); });
				}
				else
				{
					MakeMoveThatEnds(ServerMover, ClientMover, EntityX(ServerMover));
				}
				Fixture.Tick(TicksPastOwnMove);

				/** One move of the server's the client takes, then a move of the offset by more steps than the server makes its next move apart from it, then that next move, and no more. */
				CallOn(Fixture.ServerContext.World, [this]() { ServerMover->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
				const FVector OlderAt = ServerTransform->GetGlobalFTransform().GetLocation();
				const bool bLanded = Fixture.TickUntil([ClientTransform, OlderAt]() { return FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), OlderAt) < 0.01; }, MaxSetupTicks);
				if (!TestTrue(TEXT("the client took the server's first move"), bLanded))
				{
					return;
				}
				const uint64 MovesBefore = ClientDriver->GetDriverStats().TotalOffsetMoves;
				const int32 ReportsBeforeMove = ClientCorrections.Num();
				const int32 TimeoutsBeforeMove = TimeoutLandingsFor(ClientTransform).Num();
				const TArray<uint64> OlderLandings = ReceivedTransformLandingsFor(ClientTransform, 0);
				ClientController->SetNetworkPhysicsTickOffset(ClientController->GetNetworkPhysicsTickOffset() + OffsetMoveSteps, true, ClientController->GetNetworkPhysicsTickOffsetLastAssignedTime());
				CallOn(Fixture.ServerContext.World, [this]() { ServerMover->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
				const FVector NewestAt = ServerTransform->GetGlobalFTransform().GetLocation();
				Fixture.Tick(MaxCorrectionTicks);

				const TArray<uint64> NewerLandings = ReceivedTransformLandingsFor(ClientTransform, ReportsBeforeMove);
				const int64 OlderSlot = OlderLandings.IsEmpty() ? INDEX_NONE : static_cast<int64>(OlderLandings.Last());
				const int64 NewerSlot = NewerLandings.IsEmpty() ? INDEX_NONE : static_cast<int64>(NewerLandings[0]);
				const double EndedCm = FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), NewestAt);
				AddInfo(FString::Printf(TEXT("OFFSET|newer transform before an older one|travels with a payload: %d|%llu offset move(s), the largest %d step(s); the first move landed at lf=%lld before the offset moved, the second, %.1f cm on, at lf=%lld after it; the client ends %.2f cm from the server's newest position"),
					bTravelsWithPayload ? 1 : 0, static_cast<unsigned long long>(ClientDriver->GetDriverStats().TotalOffsetMoves - MovesBefore), ClientDriver->GetDriverStats().MaxOffsetMoveSteps,
					static_cast<long long>(OlderSlot), FVector::Dist(NewestAt, OlderAt), static_cast<long long>(NewerSlot), EndedCm));
				TestTrue(FString::Printf(TEXT("the client's Cadence saw the offset move by %d steps"), OffsetMoveSteps), ClientDriver->GetDriverStats().TotalOffsetMoves > MovesBefore && ClientDriver->GetDriverStats().MaxOffsetMoveSteps >= OffsetMoveSteps);
				TestTrue(FString::Printf(TEXT("the server's two moves are apart (%.1f cm)"), FVector::Dist(NewestAt, OlderAt)), FVector::Dist(NewestAt, OlderAt) > 0.5);
				TestFalse(TEXT("the server's newest position reached the client's state cache after the move"), NewerLandings.IsEmpty());
				/** The case is only the one it names while the move puts the newer position first; a change that lands it elsewhere has to restate this, not pass by missing it. */
				TestTrue(FString::Printf(TEXT("the newer position landed in an earlier slot than the older one (lf=%lld before lf=%lld)"), static_cast<long long>(NewerSlot), static_cast<long long>(OlderSlot)), NewerSlot != INDEX_NONE && OlderSlot != INDEX_NONE && NewerSlot < OlderSlot);
				TestTrue(FString::Printf(TEXT("the client's entity ends on the server's newest position (%.2f cm from it)"), EndedCm), EndedCm < 0.1);
				/** The resim has to leave the newest position there by itself: a misprediction timeout that put it back would hide a resim that replayed the older one. */
				TestEqual(TEXT("misprediction timeouts the transform needed after the move"), TimeoutLandingsFor(ClientTransform).Num() - TimeoutsBeforeMove, 0);
			});
		};
		DefineNewestPositionWins(/*bTravelsWithPayload*/ false);
		DefineNewestPositionWins(/*bTravelsWithPayload*/ true);

		It("the server's newest position of an entity stays the client's when it matches the prediction in the earlier slot it lands in after the tick offset moved", [this]()
		{
			APlayerController* ClientController = Fixture.ClientContext.World->GetFirstPlayerController();
			CADENCE_TEST_NOT_NULL(TEXT("The client's player controller"), ClientController);
			const UCadenceSubsystem* ClientDriver = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
			CADENCE_TEST_NOT_NULL(TEXT("The client's Cadence"), ClientDriver);
			const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			verse::transform_component* ServerTransform = ServerMover->GetEntity()->GetComponentByType<verse::transform_component>();
			const verse::transform_component* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
			if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)))
			{
				return;
			}
			AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			/** Only a state past the thresholds resims by itself here: the newer state, which matches its slot's prediction, starts none of its own. */
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.ResimAlways"), 0);

			static constexpr int32 TicksPastOwnMove = 20;
			static constexpr double PushedCm = 40.0;
			MakeMoveThatEnds(ServerMover, ClientMover, EntityX(ServerMover));
			Fixture.Tick(TicksPastOwnMove);
			/** Where the client's own move left its copy: what its captures of these frames predict. */
			const FVector PredictedAt = ClientTransform->GetGlobalFTransform().GetLocation();

			/** The server moves the entity elsewhere and the client takes that; the offset moves; then the server puts the entity exactly where the client had predicted it. */
			CallOn(Fixture.ServerContext.World, [ServerTransform]()
			{
				FTransform Pushed = ServerTransform->GetLocalFTransformUntracked();
				Pushed.AddToTranslation(FVector(0.0, PushedCm, 0.0));
				ServerTransform->SetLocalFTransform(Pushed);
			});
			const FVector OlderAt = ServerTransform->GetGlobalFTransform().GetLocation();
			const bool bLanded = Fixture.TickUntil([ClientTransform, OlderAt]() { return FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), OlderAt) < 0.01; }, MaxSetupTicks);
			if (!TestTrue(TEXT("the client took the server's first move"), bLanded))
			{
				return;
			}
			const uint64 MovesBefore = ClientDriver->GetDriverStats().TotalOffsetMoves;
			const int32 ReportsBeforeMove = ClientCorrections.Num();
			const int32 TimeoutsBeforeMove = TimeoutLandingsFor(ClientTransform).Num();
			const TArray<uint64> OlderLandings = ReceivedTransformLandingsFor(ClientTransform, 0);
			ClientController->SetNetworkPhysicsTickOffset(ClientController->GetNetworkPhysicsTickOffset() + OffsetMoveSteps, true, ClientController->GetNetworkPhysicsTickOffsetLastAssignedTime());
			CallOn(Fixture.ServerContext.World, [ServerTransform, PredictedAt]()
			{
				FTransform Back = ServerTransform->GetLocalFTransformUntracked();
				Back.SetTranslation(PredictedAt);
				ServerTransform->SetLocalFTransform(Back);
			});
			const FVector NewestAt = ServerTransform->GetGlobalFTransform().GetLocation();
			Fixture.Tick(MaxCorrectionTicks);

			const TArray<uint64> NewerLandings = ReceivedTransformLandingsFor(ClientTransform, ReportsBeforeMove);
			const int64 OlderSlot = OlderLandings.IsEmpty() ? INDEX_NONE : static_cast<int64>(OlderLandings.Last());
			const int64 NewerSlot = NewerLandings.IsEmpty() ? INDEX_NONE : static_cast<int64>(NewerLandings[0]);
			/** How far the newer state stood from the prediction of the slot it landed in: the first report of it after the move. */
			double NewerErrCm = -1.0;
			for (int32 Index = ReportsBeforeMove; Index < ClientCorrections.Num() && NewerErrCm < 0.0; ++Index)
			{
				const FCadenceCorrectionReport& Report = ClientCorrections[Index];
				NewerErrCm = (Report.Object == ClientTransform && !Report.bOpaque && !Report.bTimeoutCorrected && Report.Dropped == ECadenceDroppedArrival::None) ? Report.PosErrCm : NewerErrCm;
			}
			const double EndedCm = FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), NewestAt);
			AddInfo(FString::Printf(TEXT("OFFSET|newer transform that matches its slot|%llu offset move(s); the first move landed at lf=%lld before the offset moved, the second at lf=%lld after it, %.3f cm from that slot's prediction; the client ends %.2f cm from the server's newest position"),
				static_cast<unsigned long long>(ClientDriver->GetDriverStats().TotalOffsetMoves - MovesBefore), static_cast<long long>(OlderSlot), static_cast<long long>(NewerSlot), NewerErrCm, EndedCm));
			TestTrue(FString::Printf(TEXT("the server put the entity where the client had predicted it (%.2f cm from it), away from its first move (%.1f cm)"), FVector::Dist(NewestAt, PredictedAt), FVector::Dist(NewestAt, OlderAt)), FVector::Dist(NewestAt, PredictedAt) < 0.01 && FVector::Dist(NewestAt, OlderAt) > 1.0);
			TestTrue(FString::Printf(TEXT("the newer position landed in an earlier slot than the older one (lf=%lld before lf=%lld)"), static_cast<long long>(NewerSlot), static_cast<long long>(OlderSlot)), NewerSlot != INDEX_NONE && OlderSlot != INDEX_NONE && NewerSlot < OlderSlot);
			/** The case is only the one it names while the newer state matches: one that differed would resim by itself. */
			TestTrue(FString::Printf(TEXT("the newer position matched the prediction of the slot it landed in (%.3f cm from it)"), NewerErrCm), NewerErrCm >= 0.0 && NewerErrCm < 0.01);
			TestTrue(FString::Printf(TEXT("the client's entity ends on the server's newest position (%.2f cm from it)"), EndedCm), EndedCm < 0.1);
			TestEqual(TEXT("misprediction timeouts the transform needed after the move"), TimeoutLandingsFor(ClientTransform).Num() - TimeoutsBeforeMove, 0);
		});

		/** With and without the move of the offset: the case without it is what the one with it is held against. */
		const auto DefineConfirmedMoveStops = [this](bool bMovesOffset)
		{
			It(bMovesOffset ? "an entity both sides move from a <predicts> handler stops where it does with no move of the tick offset when the offset moves as the move stops" : "an entity both sides move from a <predicts> handler stops its lead from the server's position", [this, bMovesOffset]()
			{
				APlayerController* ClientController = Fixture.ClientContext.World->GetFirstPlayerController();
				CADENCE_TEST_NOT_NULL(TEXT("The client's player controller"), ClientController);
				const UCadenceSubsystem* ClientDriver = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
				CADENCE_TEST_NOT_NULL(TEXT("The client's Cadence"), ClientDriver);
				const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
				const verse::transform_component* ServerTransform = ServerMover->GetEntity()->GetComponentByType<verse::transform_component>();
				const verse::transform_component* ClientTransform = ClientMover->GetEntity()->GetComponentByType<verse::transform_component>();
				if (!TestTrue(TEXT("the client tracks the mover's transform"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientTransform)))
				{
					return;
				}
				AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
				const int32 OffsetSteps = bMovesOffset ? OffsetMoveSteps : 0;

				/** The transform travels with the vars of the handler that writes it here: its last states before the stop were sent under the old offset and the ones after under the new. */
				const FVector StartedAt = ServerTransform->GetGlobalFTransform().GetLocation();
				CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnBoth(verse::FExecutionContext::GetActiveContext(), true); });
				Fixture.Tick(60);
				const uint64 MovesBefore = ClientDriver->GetDriverStats().TotalOffsetMoves;
				const int32 TimeoutsBeforeMove = TimeoutLandingsFor(ClientTransform).Num();
				if (bMovesOffset)
				{
					ClientController->SetNetworkPhysicsTickOffset(ClientController->GetNetworkPhysicsTickOffset() + OffsetSteps, true, ClientController->GetNetworkPhysicsTickOffsetLastAssignedTime());
				}
				CallOn(Fixture.ServerContext.World, [this]() { ServerMover->SetMoveOnBoth(verse::FExecutionContext::GetActiveContext(), false); });
				Fixture.Tick(MaxCorrectionTicks);

				const FVector ServerAt = ServerTransform->GetGlobalFTransform().GetLocation();
				const double EndedCm = FVector::Dist(ClientTransform->GetGlobalFTransform().GetLocation(), ServerAt);
				const int32 TimeoutsAfterMove = TimeoutLandingsFor(ClientTransform).Num() - TimeoutsBeforeMove;
				AddInfo(FString::Printf(TEXT("OFFSET|a confirmed move stops|%llu offset move(s), the largest %d step(s); the server moved the entity %.1f cm; the client ends %.2f cm from the server's position (%.2f cm along X) after %d misprediction timeout(s)"),
					static_cast<unsigned long long>(ClientDriver->GetDriverStats().TotalOffsetMoves - MovesBefore), ClientDriver->GetDriverStats().MaxOffsetMoveSteps, FVector::Dist(ServerAt, StartedAt), EndedCm, EntityX(ClientMover) - EntityX(ServerMover), TimeoutsAfterMove));
				TestTrue(FString::Printf(TEXT("the client's Cadence saw the offset move by %d steps"), OffsetSteps), !bMovesOffset || (ClientDriver->GetDriverStats().TotalOffsetMoves > MovesBefore && ClientDriver->GetDriverStats().MaxOffsetMoveSteps >= OffsetSteps));
				TestTrue(FString::Printf(TEXT("the server moved the entity (%.1f cm)"), FVector::Dist(ServerAt, StartedAt)), FVector::Dist(ServerAt, StartedAt) > ProbeMoveCmPerRun);
				/** The client's copy stands its lead ahead when a move both sides make stops in this fixture, whether the offset moved or not: a state replayed out of order leaves it further off. */
				static constexpr double StoppedLeadCm = 2.0;
				TestTrue(FString::Printf(TEXT("the client's entity ends no further from the server's position than it does with no move of the offset (%.2f cm, against %.1f cm)"), EndedCm, StoppedLeadCm), EndedCm < StoppedLeadCm + 0.1);
				TestEqual(TEXT("misprediction timeouts the transform needed after the move"), TimeoutsAfterMove, 0);
			});
		};
		DefineConfirmedMoveStops(/*bMovesOffset*/ false);
		DefineConfirmedMoveStops(/*bMovesOffset*/ true);
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
