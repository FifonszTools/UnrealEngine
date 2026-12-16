// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsDeltaTimeProbe.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestWorlds.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "IVersePredictsModule.h"
#include "Math/NumericLimits.h"
#include "Misc/AutomationTest.h"
#include "Net/ReplicatedMovementHandler.h"
#include "ReplicationEntityComponent.h"
#include "SimulationEntity.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseExecution.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

/** <predicts> floats a handler integrates by DeltaTime on both sides alike: the server's landing is judged against the prediction after alignment to the slot's instant, so a confirming landing skips the resim, while a change only the server makes still resims. */
BEGIN_DEFINE_CADENCE_SPEC(FPredictsDeltaTimeVarsTest, UE::Cadence::Tests::FSpecBase, "Cadence.SceneGraph.DeltaTimeVars", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	/** Two replicated probe entities: the parked one never writes its transform, the moving one writes it from its vars every run. */
	verse::entity* ServerParkedEntity = nullptr;
	verse::entity* ServerMovingEntity = nullptr;
	verse::predicts_deltatime_probe* ServerParked = nullptr;
	verse::predicts_deltatime_probe* ServerMoving = nullptr;
	verse::predicts_deltatime_probe* ClientParked = nullptr;
	verse::predicts_deltatime_probe* ClientMoving = nullptr;

	/** Every correction and resim the client reported since the worlds were set up. */
	TArray<FCadenceCorrectionReport> ClientCorrections;
	TArray<FCadenceResimReport> ClientResims;
	FDelegateHandle CorrectionHandle;
	FDelegateHandle ResimHandle;
	FDelegateHandle FieldsReceivedHandle;

	/** The newest stamp a <predicts> payload reached the client with, and the newest client frame a payload's vars landed in. */
	uint64 NewestPayloadStamp = 0;
	uint64 NewestVarsLandingFrame = 0;

	static constexpr int32 MaxSetupTicks = 300;
	/** Frames each side holds its packets back under Cadence, so a landing rewinds several frames. */
	static constexpr uint32 LagFrames = 4;
	/** Frames past the first landings after the vars start integrating, which reach back to the start. */
	static constexpr int32 WarmUpFrames = 60;
	/** Frames a case measures: about 2.5 s of 16 ms frames, two or three wraps of the probe's timer. */
	static constexpr int32 MeasuredFrames = 150;
	/** Frames every resimulated step folds in the coalesced case: fewer than a landing's lag back, so the next landings fall in captures a step passed over. */
	static constexpr int32 FoldedGroupFrames = 4;
	/** Seconds the moving entity moves before it rests, so the client predicted its transform within the history a later state lands in. */
	static constexpr double MovingSeconds = 1.0;
	/** Seconds of server time a state has to reach the client and settle: several times the fixture's lag. */
	static constexpr double SettleWithinSeconds = 1.0;
	/** How far the resting entity is raised, on the axis the probe's handler leaves alone. */
	static constexpr double RaisedCm = 500.0;
	/** Server steps a late replicated transform is behind the newest payload. */
	static constexpr int32 LateSteps = 2;

	/** What the client's resims did over a measured window. */
	struct FWindow
	{
		int32 Resimulated = 0;
		int32 Skipped = 0;
		int32 ResimulatedFrames = 0;
		int32 OpaqueLandings = 0;
		int32 Wraps = 0;
		int32 CapturesInterpolated = 0;
	};

	/** FoldGroupFrames above 0 folds that many recorded frames into every resimulated step (cadence.Resim.Coalescing.ForceGroupFrames); InterpolatedOpaque at 0 or above sets cadence.Resim.Coalescing.InterpolatedOpaque. */
	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode, const TCHAR* FractionTolerance, bool bMoveEntity = false, int32 FoldGroupFrames = 0, int32 InterpolatedOpaque = -1)
	{
		ServerParkedEntity = nullptr;
		ServerMovingEntity = nullptr;
		ServerParked = nullptr;
		ServerMoving = nullptr;
		ClientParked = nullptr;
		ClientMoving = nullptr;
		ClientCorrections.Reset();
		ClientResims.Reset();
		NewestPayloadStamp = 0;
		NewestVarsLandingFrame = 0;

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
		if (FractionTolerance != nullptr)
		{
			Fixture.CVars.SetString(TEXT("cadence.Resim.SkipVarFractionTolerance"), FractionTolerance);
		}
		/** CADENCE_VERSE_DIAG in the environment: every landing, judge and resim of every world in the log. */
		if (!FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_VERSE_DIAG")).IsEmpty())
		{
			Fixture.CVars.SetInt(TEXT("cadence.Debug.LogStateCache"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Debug.LogGTResim"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.SceneGraph.LogPredictsVarCorrections"), 1);
		}
		Fixture.LagFrames = LagFrames;
		Fixture.FrameTimes.Reset(Mode);

		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& TestWorld) { SetupNetTests.OnTestWorldCreated(TestWorld); };
		if (!Fixture.SetUp(*this, Options))
		{
			return false;
		}
		/** Set once the worlds exist: the fixture's variable tick turns coalescing off on the way. */
		if (FoldGroupFrames > 0)
		{
			Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), FoldGroupFrames);
			/** A resim waiting out the guard on a slow machine merges landings, which the counts here would read as skips. */
			Fixture.CVars.SetInt(TEXT("cadence.Resim.GuardFromPerformanceCollapse"), 0);
		}
		if (InterpolatedOpaque >= 0)
		{
			Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.InterpolatedOpaque"), InterpolatedOpaque);
		}

		{
			/** Predicts reads GWorld to tell server from client, and the probes are server objects. */
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerParkedEntity = CreateProbeEntity(ServerSim, ServerParked);
			ServerMovingEntity = CreateProbeEntity(ServerSim, ServerMoving);
			if (!TestTrue(TEXT("Fixture setup: the two probe entities"), ServerParked != nullptr && ServerMoving != nullptr))
			{
				return false;
			}
		}
		/** A moving entity's transform also replicates on its own, a frame ahead of the payload, so its landings sit at two slots per frame: a case kept out of the parked ones. */
		CallOn(Fixture.ServerContext.World, [this, bMoveEntity]() { ServerMoving->SetMoveEntity(verse::FExecutionContext::GetActiveContext(), bMoveEntity); });

		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %d ticks"), MaxSetupTicks), Fixture.TickUntilEngaged(MaxSetupTicks)))
		{
			return false;
		}

		CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
		{
			if (Fixture.ClientContext.World != nullptr && Report.World == Fixture.ClientContext.World)
			{
				ClientCorrections.Add(Report);
				if (Report.bOpaque && Report.Dropped == ECadenceDroppedArrival::None)
				{
					NewestVarsLandingFrame = FMath::Max(NewestVarsLandingFrame, Report.LocalFrame);
				}
			}
		});
		ResimHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
		{
			if (Fixture.ClientContext.World != nullptr && Report.World == Fixture.ClientContext.World)
			{
				ClientResims.Add(Report);
			}
		});
		FieldsReceivedHandle = IVersePredictsModule::ClientOnFieldsReceived.AddLambda([this](const UObject* WorldContext, UObject& /*Object*/, TArrayView<FPredictsReceivedField> /*Fields*/, uint64 ServerFrame)
		{
			if (WorldContext != nullptr && Fixture.ClientContext.World != nullptr && WorldContext->GetWorld() == Fixture.ClientContext.World)
			{
				NewestPayloadStamp = FMath::Max(NewestPayloadStamp, ServerFrame);
			}
		});

		/** Both entities must replicate and Predicts must deliver the handlers before the vars start integrating. */
		const bool bClientReady = Fixture.TickUntil([this]()
		{
			FindClientProbes();
			return ClientParked != nullptr && ClientMoving != nullptr;
		}, MaxSetupTicks);
		return TestTrue(FString::Printf(TEXT("Fixture setup: the client has the two probes within %d ticks"), MaxSetupTicks), bClientReady);
	}

	verse::entity* CreateProbeEntity(verse::simulation_entity* ServerSim, verse::predicts_deltatime_probe*& OutProbe)
	{
		verse::entity* Entity = FEntityAutomationAccess::CreateEntity(ServerSim);
		if (Entity == nullptr)
		{
			return nullptr;
		}
		/** Replicated, so the client owns the probe object a replicated <predicts> handler's Self resolves to, and a transform the state cache tracks. */
		UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity);
		Entity->CreateComponentNative<verse::transform_component>();
		OutProbe = Entity->CreateComponentNative<verse::predicts_deltatime_probe>();
		return Entity;
	}

	void FindClientProbes()
	{
		if (!Fixture.TestWorld.IsValid())
		{
			return;
		}
		auto Find = [this](verse::entity* ServerEntity) -> verse::predicts_deltatime_probe*
		{
			verse::entity* ClientEntity = ServerEntity != nullptr ? Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerEntity, Fixture.ClientId)) : nullptr;
			return ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::predicts_deltatime_probe>() : nullptr;
		};
		if (ClientParked == nullptr)
		{
			ClientParked = Find(ServerParkedEntity);
		}
		if (ClientMoving == nullptr)
		{
			ClientMoving = Find(ServerMovingEntity);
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

	double ReadOn(UWorld* World, TFunctionRef<double()> Read)
	{
		double Value = 0.0;
		CallOn(World, [&Value, &Read]() { Value = Read(); });
		return Value;
	}

	double Travel(UWorld* World, verse::predicts_deltatime_probe* Probe) { return ReadOn(World, [Probe]() { return Probe->ReadTravel(verse::FExecutionContext::GetActiveContext()).Get(0.0); }); }
	int32 Wraps(UWorld* World, verse::predicts_deltatime_probe* Probe) { return static_cast<int32>(ReadOn(World, [Probe]() { return static_cast<double>(Probe->ReadWraps(verse::FExecutionContext::GetActiveContext()).Get(0)); })); }
	double StructTravel(UWorld* World, verse::predicts_deltatime_probe* Probe) { return ReadOn(World, [Probe]() { return Probe->ReadStructTravelForward(verse::FExecutionContext::GetActiveContext()).Get(0.0); }); }
	double Timer(UWorld* World, verse::predicts_deltatime_probe* Probe) { return ReadOn(World, [Probe]() { return Probe->ReadTimer(verse::FExecutionContext::GetActiveContext()).Get(0.0); }); }

	const UCadenceSubsystem* ClientDriver() const
	{
		return Fixture.ClientContext.World != nullptr ? Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	}

	/** Seconds the server world has simulated: the waits of the resting-entity cases are written against it, since ticks and frames differ between the two sides. */
	double ServerSeconds() const
	{
		return Fixture.ServerContext.World->GetTimeSeconds();
	}

	/** A bound on the ticks Seconds can take at the shortest frames, so a stalled clock ends a wait instead of hanging it. */
	static int32 MaxTicksFor(double Seconds)
	{
		return static_cast<int32>(Seconds / UE::Cadence::Tests::FFrameTimes::MinSeconds) + 60;
	}

	void TickForSeconds(double Seconds)
	{
		const double Until = ServerSeconds() + Seconds;
		for (int32 Guard = MaxTicksFor(Seconds); ServerSeconds() < Until && Guard > 0; --Guard)
		{
			Fixture.Tick();
		}
	}

	/** Ticks until Predicate holds, giving up once MaxSeconds of server time passed. Returns the predicate's last value. */
	bool TickUntilWithin(TFunctionRef<bool()> Predicate, double MaxSeconds)
	{
		const double Until = ServerSeconds() + MaxSeconds;
		for (int32 Guard = MaxTicksFor(MaxSeconds); Guard > 0 && !Predicate() && ServerSeconds() < Until; --Guard)
		{
			Fixture.Tick();
		}
		return Predicate();
	}

	static verse::transform_component* TransformOf(const verse::predicts_deltatime_probe* Probe)
	{
		verse::entity* Entity = Probe != nullptr ? Probe->GetEntity() : nullptr;
		return Entity != nullptr ? Entity->GetComponentByType<verse::transform_component>() : nullptr;
	}

	/** Moves the entity for MovingSeconds, so the client predicts its transform, then stops the moves on the server and waits for the client's entity to rest where the server's did. The vars keep integrating, so the payload keeps coming. */
	bool MoveThenRest()
	{
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerParked->SetIntegrate(verse::FExecutionContext::GetActiveContext(), true);
			ServerMoving->SetIntegrate(verse::FExecutionContext::GetActiveContext(), true);
		});
		TickForSeconds(MovingSeconds);
		CallOn(Fixture.ServerContext.World, [this]() { ServerMoving->SetMoveEntity(verse::FExecutionContext::GetActiveContext(), false); });

		const verse::transform_component* ServerTransform = TransformOf(ServerMoving);
		const verse::transform_component* ClientTransform = TransformOf(ClientMoving);
		if (!TestTrue(TEXT("both sides have the moving entity's transform"), ServerTransform != nullptr && ClientTransform != nullptr))
		{
			return false;
		}
		const auto ApartCm = [ServerTransform, ClientTransform]()
		{
			return FVector::Dist(ClientTransform->GetLocalFTransform().GetLocation(), ServerTransform->GetLocalFTransform().GetLocation());
		};
		const bool bRested = TickUntilWithin([&ApartCm]() { return ApartCm() < 1.0; }, SettleWithinSeconds);
		return TestTrue(FString::Printf(TEXT("the client's entity came to rest where the server's did within %.1f s (%.1f cm apart)"), SettleWithinSeconds, ApartCm()), bRested);
	}

	/** Whether the client's state cache judged a state of Stamp for Object against a prediction since the reports were last reset: a source nothing predicted reports none. */
	bool JudgedAgainstPrediction(const UObject* Object, int32 Stamp) const
	{
		return ClientCorrections.ContainsByPredicate([Object, Stamp](const FCadenceCorrectionReport& Report)
		{
			return Report.Object == Object && Report.ServerFrame == Stamp && !Report.bOpaque && Report.Dropped == ECadenceDroppedArrival::None;
		});
	}

	/** Whether a resim replayed from a frame the client judged the state of Stamp for Object at, since the reports were last reset: the resim that state asked for, and no other object's. */
	bool ResimStartedAtStateOf(const UObject* Object, int32 Stamp) const
	{
		for (const FCadenceCorrectionReport& Report : ClientCorrections)
		{
			if (Report.Object == Object && Report.ServerFrame == Stamp && !Report.bOpaque && !Report.bTimeoutCorrected && Report.Dropped == ECadenceDroppedArrival::None
				&& ClientResims.ContainsByPredicate([&Report](const FCadenceResimReport& Resim) { return !Resim.bSkipped && Resim.RewindFrame == Report.LocalFrame; }))
			{
				return true;
			}
		}
		return false;
	}

	/** Raises the resting entity on the server from the spec, outside any handler, so replication is the move's only channel: the payload carries no copy of it. Returns the move's stamp. */
	int32 RaiseServerEntityOutsideHandler(verse::transform_component* ServerTransform, double& OutRaisedUp)
	{
		const FTransform Resting = ServerTransform->GetLocalFTransform();
		OutRaisedUp = Resting.GetLocation().Z + RaisedCm;
		ClientCorrections.Reset();
		ClientResims.Reset();
		CallOn(Fixture.ServerContext.World, [ServerTransform, &Resting]()
		{
			ServerTransform->SetLocalFTransform(FTransform(Resting.GetRotation(), Resting.GetLocation() + FVector(0.0, 0.0, RaisedCm), Resting.GetScale3D()));
		});
		const IReplicatedMovementHandler* ServerHandler = Fixture.ServerContext.World->GetReplicatedMovementHandler();
		return ServerHandler != nullptr ? ServerHandler->GetCurrentReplicatedServerFrame() : INDEX_NONE;
	}

	/** Starts the vars integrating on the server, the frame-length-dependent ones and the struct var too when asked, lets the first landings settle, then measures MeasuredFrames frames. */
	bool RunWindow(FWindow& OutWindow, bool bSecondOrder = false, bool bIntegrateStruct = false)
	{
		CallOn(Fixture.ServerContext.World, [this, bSecondOrder, bIntegrateStruct]()
		{
			ServerParked->SetSecondOrder(verse::FExecutionContext::GetActiveContext(), bSecondOrder);
			ServerMoving->SetSecondOrder(verse::FExecutionContext::GetActiveContext(), bSecondOrder);
			ServerParked->SetIntegrateStruct(verse::FExecutionContext::GetActiveContext(), bIntegrateStruct);
			ServerMoving->SetIntegrateStruct(verse::FExecutionContext::GetActiveContext(), bIntegrateStruct);
			ServerParked->SetIntegrate(verse::FExecutionContext::GetActiveContext(), true);
			ServerMoving->SetIntegrate(verse::FExecutionContext::GetActiveContext(), true);
		});
		Fixture.Tick(WarmUpFrames);
		return MeasureWindow(MeasuredFrames, OutWindow);
	}

	bool MeasureWindow(int32 Frames, FWindow& OutWindow)
	{
		const UCadenceSubsystem* Driver = ClientDriver();
		if (!TestNotNull(TEXT("the client's Cadence driver"), Driver))
		{
			return false;
		}
		const uint64 ResimulatedBefore = Driver->GetDriverStats().TotalGameThreadResims;
		const uint64 SkippedBefore = Driver->GetDriverStats().TotalSkippedGameThreadResims;
		const uint64 FramesBefore = Driver->GetDriverStats().TotalGTResimFrames;
		const uint64 InterpolatedBefore = Driver->GetDriverStats().TotalCapturesInterpolated;
		const int32 WrapsBefore = FMath::Max(Wraps(Fixture.ClientContext.World, ClientParked), Wraps(Fixture.ClientContext.World, ClientMoving));
		ClientCorrections.Reset();
		ClientResims.Reset();
		Fixture.Tick(Frames);
		OutWindow.Resimulated = static_cast<int32>(Driver->GetDriverStats().TotalGameThreadResims - ResimulatedBefore);
		OutWindow.Skipped = static_cast<int32>(Driver->GetDriverStats().TotalSkippedGameThreadResims - SkippedBefore);
		OutWindow.ResimulatedFrames = static_cast<int32>(Driver->GetDriverStats().TotalGTResimFrames - FramesBefore);
		OutWindow.CapturesInterpolated = static_cast<int32>(Driver->GetDriverStats().TotalCapturesInterpolated - InterpolatedBefore);
		OutWindow.Wraps = FMath::Max(Wraps(Fixture.ClientContext.World, ClientParked), Wraps(Fixture.ClientContext.World, ClientMoving)) - WrapsBefore;
		for (const FCadenceCorrectionReport& Report : ClientCorrections)
		{
			OutWindow.OpaqueLandings += (Report.bOpaque && (Report.Object == ClientParked || Report.Object == ClientMoving)) ? 1 : 0;
		}
		return true;
	}

	FString Describe(const FWindow& Window) const
	{
		return FString::Printf(TEXT("%d resim(s) replayed %d frame(s), %d skipped, %d opaque landing(s), %d wrap(s), %d capture(s) interpolated"), Window.Resimulated, Window.ResimulatedFrames, Window.Skipped, Window.OpaqueLandings, Window.Wraps, Window.CapturesInterpolated);
	}

	/** The integrating vars confirm the prediction at every landing but the one after a wrap, which each side times on its own clock, and the first after they started. */
	void ExpectConfirmed(const FWindow& Window)
	{
		AddInfo(FString::Printf(TEXT("CADENCEWINDOW|%s"), *Describe(Window)));
		TestTrue(FString::Printf(TEXT("the landings compared the vars (%s)"), *Describe(Window)), Window.OpaqueLandings > 0);
		TestTrue(FString::Printf(TEXT("at most a resim per wrap plus one replayed (%s)"), *Describe(Window)), Window.Resimulated <= Window.Wraps + 1);
		TestTrue(FString::Printf(TEXT("the confirming landings skipped their resims (%s)"), *Describe(Window)), Window.Skipped > 0);
		TestTrue(FString::Printf(TEXT("the client's wraps follow the server's (parked %d vs %d, moving %d vs %d)"),
			Wraps(Fixture.ClientContext.World, ClientParked), Wraps(Fixture.ServerContext.World, ServerParked), Wraps(Fixture.ClientContext.World, ClientMoving), Wraps(Fixture.ServerContext.World, ServerMoving)),
			FMath::Abs(Wraps(Fixture.ClientContext.World, ClientParked) - Wraps(Fixture.ServerContext.World, ServerParked)) <= 1
			&& FMath::Abs(Wraps(Fixture.ClientContext.World, ClientMoving) - Wraps(Fixture.ServerContext.World, ServerMoving)) <= 1);
	}

	void TearDownWorlds()
	{
		UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
		UE::Cadence::Reports::OnResim().Remove(ResimHandle);
		IVersePredictsModule::ClientOnFieldsReceived.Remove(FieldsReceivedHandle);
		CorrectionHandle.Reset();
		ResimHandle.Reset();
		FieldsReceivedHandle.Reset();
		ServerParkedEntity = nullptr;
		ServerMovingEntity = nullptr;
		ServerParked = nullptr;
		ServerMoving = nullptr;
		ClientParked = nullptr;
		ClientMoving = nullptr;
		Fixture.TearDown();
		/** Predicts keeps per-client state with no per-world cleanup, so drop it or the destroyed test worlds leak. */
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

END_DEFINE_CADENCE_SPEC(FPredictsDeltaTimeVarsTest)

void FPredictsDeltaTimeVarsTest::Define()
{
	using namespace UE::Cadence::Tests;

	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForCadenceMode(ECadenceMode::FixedTick, [this]()
	{
		It("integrating vars never resim under the fixed tick, where both sides step the same deltas", [this]()
		{
			FWindow Window;
			if (!SetUpWorlds(FFrameTimes::EMode::Fixed, nullptr) || !RunWindow(Window))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("the landings compared the vars (%s)"), *Describe(Window)), Window.OpaqueLandings > 0);
			TestTrue(FString::Printf(TEXT("no resim replayed (%s)"), *Describe(Window)), Window.Resimulated == 0);
		});
	});

	DefineForCadenceMode(ECadenceMode::VariableTick, [this]()
	{
		const TPair<FFrameTimes::EMode, const TCHAR*> Modes[] =
		{
			{ FFrameTimes::EMode::VariableIndependent, TEXT("independent frame times") },
			{ FFrameTimes::EMode::VariableFast, TEXT("2 to 5 ms client frames") },
			{ FFrameTimes::EMode::VariableSlow, TEXT("50 to 100 ms client frames") },
		};
		for (const TPair<FFrameTimes::EMode, const TCHAR*>& Mode : Modes)
		{
			const FFrameTimes::EMode FrameMode = Mode.Key;
			It(FString::Printf(TEXT("integrating vars confirm the prediction and skip the resim under %s"), Mode.Value), [this, FrameMode]()
			{
				FWindow Window;
				if (!SetUpWorlds(FrameMode, nullptr) || !RunWindow(Window))
				{
					return;
				}
				ExpectConfirmed(Window);
			});
		}

		It("a struct var's floats integrate by DeltaTime and confirm the prediction as float vars do", [this]()
		{
			FWindow Window;
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, nullptr) || !RunWindow(Window, /*bSecondOrder*/ false, /*bIntegrateStruct*/ true))
			{
				return;
			}
			const double ClientStructTravel = StructTravel(Fixture.ClientContext.World, ClientParked);
			TestTrue(FString::Printf(TEXT("the struct's float integrated on the client (%.1f, the server's %.1f)"), ClientStructTravel, StructTravel(Fixture.ServerContext.World, ServerParked)), ClientStructTravel > 450.0);
			ExpectConfirmed(Window);
		});

		It("a change only the server makes resims once and the client takes it", [this]()
		{
			FWindow Window;
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, nullptr) || !RunWindow(Window))
			{
				return;
			}
			/** The client runs ahead of the server by its lead, so the two distances differ by a steady amount the bump then moves by 100. */
			const double LeadBefore = Travel(Fixture.ClientContext.World, ClientParked) - Travel(Fixture.ServerContext.World, ServerParked);
			CallOn(Fixture.ServerContext.World, [this]() { ServerParked->ServerBump(verse::FExecutionContext::GetActiveContext()); });
			FWindow After;
			if (!MeasureWindow(60, After))
			{
				return;
			}
			const double LeadAfter = Travel(Fixture.ClientContext.World, ClientParked) - Travel(Fixture.ServerContext.World, ServerParked);
			TestTrue(FString::Printf(TEXT("the bump resimulated (%s)"), *Describe(After)), After.Resimulated >= 1);
			TestTrue(FString::Printf(TEXT("the client took the server's 100 (lead %.1f before, %.1f after)"), LeadBefore, LeadAfter), FMath::Abs(LeadAfter - LeadBefore) <= 30.0);
		});

		It("vars whose integration depends on the frame length confirm the prediction at most landings and correct at the rest", [this]()
		{
			FWindow Window;
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, nullptr) || !RunWindow(Window, /*bSecondOrder*/ true))
			{
				return;
			}
			/** A 30 Hz server and a faster client integrate a turning path or a decay differently, so these drift apart and need a correction now and then; the aligned judge still skips most landings. */
			TestTrue(FString::Printf(TEXT("the landings compared the vars (%s)"), *Describe(Window)), Window.OpaqueLandings > 0);
			TestTrue(FString::Printf(TEXT("fewer than half the landings resimulated (%s)"), *Describe(Window)), Window.Resimulated * 2 < Window.OpaqueLandings);
			TestTrue(FString::Printf(TEXT("the confirming landings skipped their resims (%s)"), *Describe(Window)), Window.Skipped > 0);
		});

		It("with cadence.Resim.SkipVarFractionTolerance 0 the frame-length-dependent vars resim at nearly every landing", [this]()
		{
			FWindow Window;
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, TEXT("0")) || !RunWindow(Window, /*bSecondOrder*/ true))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("the exact compare rejects the aligned frame-length-dependent vars (%s)"), *Describe(Window)), Window.Resimulated > Window.Wraps + 1);
		});

		It("moving entity confirms at default judge", [this]()
		{
			FWindow Window;
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, nullptr, /*bMoveEntity*/ true) || !RunWindow(Window))
			{
				return;
			}
			/** The transform replicates a frame ahead of the vars it was written from: judged with them, in their slot, the confirming landings skip. */
			ExpectConfirmed(Window);
		});

		It("moving entity confirms under slow frames", [this]()
		{
			FWindow Window;
			if (!SetUpWorlds(FFrameTimes::EMode::VariableSlow, nullptr, /*bMoveEntity*/ true) || !RunWindow(Window))
			{
				return;
			}
			/** A client frame takes in the payloads of several server frames, in two captures: each transform is queued with the payload of its own frame, so its resim starts where its vars' does and the default judge skips. */
			ExpectConfirmed(Window);
		});

		It("late replicated transform resims from payload", [this]()
		{
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, nullptr, /*bMoveEntity*/ true) || !MoveThenRest())
			{
				return;
			}
			/** Long enough for the stamp below to be newer than the entity's last move, short enough for its transform to still be the replay's to recompute. */
			TickForSeconds(0.15);
			UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("the client has a Cadence state cache"), StateCache);
			verse::transform_component* ClientTransform = TransformOf(ClientMoving);
			ENTITY_TEST_NOT_NULL(TEXT("the client's entity has a transform"), ClientTransform);

			/** A stamp behind the newest payload's, in a slot of its own before the one that payload landed in. */
			int64 PayloadStep = 0;
			double PayloadFraction = 0.0;
			UCadenceSubsystem::DecodeStamp(static_cast<int64>(NewestPayloadStamp), PayloadStep, PayloadFraction);
			const int32 LateStamp = static_cast<int32>(UCadenceSubsystem::EncodeStamp(PayloadStep - LateSteps, PayloadFraction));
			const uint64 PayloadFrame = NewestVarsLandingFrame;
			uint64 LateFrame = 0;
			if (!TestTrue(FString::Printf(TEXT("the stamp %d, %d steps behind the newest payload's %llu, maps to a client frame before the one that payload landed in (%llu)"), LateStamp, LateSteps, static_cast<unsigned long long>(NewestPayloadStamp), static_cast<unsigned long long>(PayloadFrame)),
				NewestPayloadStamp > 0 && StateCache->MapServerFrameToLocal(LateStamp, LateFrame) && LateFrame < PayloadFrame))
			{
				return;
			}

			const FTransform Resting = ClientTransform->GetLocalFTransform();
			const FVector Raised = Resting.GetLocation() + FVector(0.0, 0.0, RaisedCm);
			const FVector Scale = Resting.GetScale3D();
			ClientCorrections.Reset();
			ClientResims.Reset();
			bool bTaken = false;
			{
				UE::Cadence::Tests::FScopedGWorld ClientGWorld(Fixture.ClientContext.World);
				bTaken = StateCache->TryConsumeAuthoritativeState(ClientTransform, LateStamp, Raised, Resting.GetRotation(), &Scale, nullptr, nullptr, nullptr);
			}
			if (!TestTrue(FString::Printf(TEXT("the state cache took a replicated transform of stamp %d"), LateStamp), bTaken))
			{
				return;
			}
			const bool bRaised = TickUntilWithin([ClientTransform, &Raised]() { return FMath::IsNearlyEqual(ClientTransform->GetLocalFTransform().GetLocation().Z, Raised.Z, 1.0); }, SettleWithinSeconds);
			TestTrue(FString::Printf(TEXT("the client's entity took the server's transform within %.1f s (up %.1f, the server's %.1f)"), SettleWithinSeconds, ClientTransform->GetLocalFTransform().GetLocation().Z, Raised.Z), bRaised);
			TestTrue(FString::Printf(TEXT("the client judged the transform, stamp %d, against its prediction: it was still the replay's to recompute"), LateStamp), JudgedAgainstPrediction(ClientTransform, LateStamp));

			uint64 EarliestRewind = TNumericLimits<uint64>::Max();
			bool bResimulated = false;
			for (const FCadenceResimReport& Resim : ClientResims)
			{
				EarliestRewind = FMath::Min(EarliestRewind, Resim.RewindFrame);
				bResimulated |= !Resim.bSkipped;
			}
			TestTrue(TEXT("a resim applied the transform"), bResimulated);
			TestTrue(FString::Printf(TEXT("no resim rewound before the slot the newest payload landed in (earliest rewind %llu, the payload's slot %llu, the transform's own slot %llu)"),
				static_cast<unsigned long long>(EarliestRewind), static_cast<unsigned long long>(PayloadFrame), static_cast<unsigned long long>(LateFrame)),
				EarliestRewind != TNumericLimits<uint64>::Max() && EarliestRewind >= PayloadFrame);
		});

		It("move outside a handler lands", [this]()
		{
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, nullptr, /*bMoveEntity*/ true) || !MoveThenRest())
			{
				return;
			}
			verse::transform_component* ServerTransform = TransformOf(ServerMoving);
			verse::transform_component* ClientTransform = TransformOf(ClientMoving);
			ENTITY_TEST_NOT_NULL(TEXT("the server's entity has a transform"), ServerTransform);
			ENTITY_TEST_NOT_NULL(TEXT("the client's entity has a transform"), ClientTransform);

			/** Away from a wrap of the probe's timer, whose resim would otherwise carry the move with it: the resim asserted below is the move's own. */
			const bool bMidTimer = TickUntilWithin([this]()
			{
				const double ServerTimer = Timer(Fixture.ServerContext.World, ServerMoving);
				return ServerTimer > 0.3 && ServerTimer < 0.7;
			}, 2.0);
			if (!TestTrue(TEXT("the probe's timer came mid-way between two wraps within 2.0 s"), bMidTimer))
			{
				return;
			}
			const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("the client has a Cadence state cache"), StateCache);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			double RaisedUp = 0.0;
			const int32 MoveStamp = RaiseServerEntityOutsideHandler(ServerTransform, RaisedUp);

			const bool bRaised = TickUntilWithin([ClientTransform, RaisedUp]() { return FMath::IsNearlyEqual(ClientTransform->GetLocalFTransform().GetLocation().Z, RaisedUp, 1.0); }, SettleWithinSeconds);
			TestTrue(FString::Printf(TEXT("the client's entity took the server's move within %.1f s (up %.1f, the server's %.1f)"), SettleWithinSeconds, ClientTransform->GetLocalFTransform().GetLocation().Z, RaisedUp), bRaised);
			const uint64 AwaitingAfter = StateCache->GetCounters().NumReplicationAwaitingPayload;
			TestTrue(FString::Printf(TEXT("the move waited for the payload stream before it landed (%llu waited before it, %llu after)"), static_cast<unsigned long long>(AwaitingBefore), static_cast<unsigned long long>(AwaitingAfter)), AwaitingAfter > AwaitingBefore);
			TestTrue(FString::Printf(TEXT("the client judged the move, stamp %d, against its prediction: its transform was still the replay's to recompute"), MoveStamp), JudgedAgainstPrediction(ClientTransform, MoveStamp));
			TestTrue(FString::Printf(TEXT("a resim replayed from the frame the move, stamp %d, was judged at, once the payload stream reached it"), MoveStamp), ResimStartedAtStateOf(ClientTransform, MoveStamp));
		});

		It("move with no payload lands", [this]()
		{
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, nullptr, /*bMoveEntity*/ true) || !MoveThenRest())
			{
				return;
			}
			verse::transform_component* ServerTransform = TransformOf(ServerMoving);
			verse::transform_component* ClientTransform = TransformOf(ClientMoving);
			ENTITY_TEST_NOT_NULL(TEXT("the server's entity has a transform"), ServerTransform);
			ENTITY_TEST_NOT_NULL(TEXT("the client's entity has a transform"), ClientTransform);
			const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("the client has a Cadence state cache"), StateCache);

			/** No var changes from here and no empty payload goes, so no payload leaves the server: the last ones are let through before the move. */
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 0);
			const IConsoleVariable* EmptyPayloadsCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.SendEmptyPayloads"));
			ENTITY_TEST_NOT_NULL(TEXT("Verse.Predicts.SendEmptyPayloads exists"), EmptyPayloadsCVar);
			if (!TestEqual(TEXT("Verse.Predicts.SendEmptyPayloads as the test set it"), EmptyPayloadsCVar->GetInt(), 0))
			{
				return;
			}
			CallOn(Fixture.ServerContext.World, [this]()
			{
				ServerParked->SetIntegrate(verse::FExecutionContext::GetActiveContext(), false);
				ServerMoving->SetIntegrate(verse::FExecutionContext::GetActiveContext(), false);
			});
			TickForSeconds(0.2);
			const uint64 PayloadStampBefore = NewestPayloadStamp;
			const uint64 QueuedAfterWaitBefore = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			double RaisedUp = 0.0;
			const int32 MoveStamp = RaiseServerEntityOutsideHandler(ServerTransform, RaisedUp);

			const bool bRaised = TickUntilWithin([ClientTransform, RaisedUp]() { return FMath::IsNearlyEqual(ClientTransform->GetLocalFTransform().GetLocation().Z, RaisedUp, 1.0); }, SettleWithinSeconds);
			TestTrue(FString::Printf(TEXT("the client's entity took the server's move within %.1f s (up %.1f, the server's %.1f)"), SettleWithinSeconds, ClientTransform->GetLocalFTransform().GetLocation().Z, RaisedUp), bRaised);
			TestTrue(FString::Printf(TEXT("no payload reached the client after the move (newest stamp %llu before, %llu after)"), static_cast<unsigned long long>(PayloadStampBefore), static_cast<unsigned long long>(NewestPayloadStamp)), NewestPayloadStamp == PayloadStampBefore);
			TestTrue(FString::Printf(TEXT("the client judged the move, stamp %d, against its prediction: its transform was still the replay's to recompute"), MoveStamp), JudgedAgainstPrediction(ClientTransform, MoveStamp));
			TestTrue(FString::Printf(TEXT("a resim replayed from the frame the move, stamp %d, was judged at, once its wait for the payload ran out"), MoveStamp), ResimStartedAtStateOf(ClientTransform, MoveStamp));
			const uint64 QueuedAfterWait = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			TestTrue(FString::Printf(TEXT("the wait running out queued the move's resim, not its landing (%llu queued after their wait before the move, %llu after)"), static_cast<unsigned long long>(QueuedAfterWaitBefore), static_cast<unsigned long long>(QueuedAfterWait)), QueuedAfterWait > QueuedAfterWaitBefore);
		});

		It("with resims folded into coalesced steps and cadence.Resim.Coalescing.InterpolatedOpaque 2, a landing in a capture a step passed over is judged against the step's starting vars: more landings resim than the wraps ask for, fewer than half", [this]()
		{
			FWindow Window;
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, nullptr, /*bMoveEntity*/ false, FoldedGroupFrames, 2) || !RunWindow(Window))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("the coalesced steps interpolated the captures they passed over (%s)"), *Describe(Window)), Window.CapturesInterpolated > 0);
			/** A landing the starting vars differ from is judged again at the server's instant, where most confirm: more resim than the wraps ask for, fewer than half the landings. */
			TestTrue(FString::Printf(TEXT("the landings judged against the starting vars resim more than the wraps ask for, at fewer than half the landings, and others are skipped (%s)"), *Describe(Window)), Window.OpaqueLandings > 0 && Window.Resimulated > Window.Wraps + 1 && Window.Resimulated * 2 < Window.OpaqueLandings && Window.Skipped > 0);
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
